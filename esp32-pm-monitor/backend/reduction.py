"""Versioned, incremental all-hours first-passage analysis: 350 -> 175 µg/m³."""
import json
import math
import time
from statistics import median

VERSION = 1
START = 350
TARGET = 175
LOCK = 35017501
BATCH_SIZE = 5000
STATE_TABLE = "reduction350_state_v1"
EVENT_TABLE = "reduction350_attempts_v1"


def initial_state():
    return {"last_id": 0, "processed_count": 0, "ignored_count": 0,
            "first_ts": None, "last_ts": None, "previous": None,
            "intervals": [], "candidate": None, "active": None}


def gap_limit(state):
    return max(120, 2.5 * median(state["intervals"])) if state["intervals"] else 120


def crossing(a, b, threshold):
    return a[0] + (b[0] - a[0]) * (a[1] - threshold) / (a[1] - b[1])


def snapshot(active, status, reason=None):
    result = {k: v for k, v in active.items() if k != "finish_pending"}
    result.update(status=status, reason=reason, ended_ts=None, minutes=None,
                  observed_minutes=max(0, (active["last_observed_ts"] - active["started_ts"]) / 60))
    return result


def consume(state, rows, start=START, target=TARGET):
    """Mutate JSON-serializable checkpoint; emit only finalized attempts.

    Input is append-only database ID order. Duplicate/non-increasing timestamps
    and invalid PM values never create crossings. Two readings confirm each
    crossing; the timestamp remains the interpolated first crossing.
    """
    events = []
    for row_id, ts, value in rows:
        state["last_id"] = row_id
        state["processed_count"] += 1
        if not isinstance(ts, (int, float)) or not math.isfinite(ts) or ts < 0 \
                or not isinstance(value, (int, float)) or not math.isfinite(value) or value < 0:
            state["ignored_count"] += 1
            continue
        previous = state["previous"]
        if previous and ts <= previous[0]:
            state["ignored_count"] += 1
            continue
        if state["first_ts"] is None:
            state["first_ts"] = ts
        state["last_ts"] = ts
        point = [ts, value]
        if previous is None:
            state["previous"] = point
            continue
        dt = ts - previous[0]
        missing = dt > gap_limit(state)
        # Include a changed cadence in the estimate, but never long outages.
        if dt <= 1800:
            state["intervals"] = (state["intervals"] + [dt])[-10:]
        if missing:
            if state["active"]:
                events.append(snapshot(state["active"], "interrupted", "Missing readings"))
            state["active"] = state["candidate"] = None
            state["previous"] = point
            continue

        active = state["active"]
        if active is None and state["candidate"]:
            candidate = state["candidate"]
            state["candidate"] = None
            if value < start:
                active = state["active"] = candidate
        if active:
            active["last_observed_ts"] = ts
            active["resolution_seconds"] = max(active["resolution_seconds"], dt)
            if value <= target:
                if active["finish_pending"] is not None:
                    event = snapshot(active, "completed")
                    event["ended_ts"] = active["finish_pending"]
                    event["minutes"] = (event["ended_ts"] - event["started_ts"]) / 60
                    events.append(event)
                    state["active"] = None
                else:
                    active["finish_pending"] = crossing(previous, point, target)
            else:
                active["finish_pending"] = None
        elif previous[1] >= start and value < start:
            state["candidate"] = {
                "started_ts": crossing(previous, point, start),
                "last_observed_ts": ts, "resolution_seconds": dt,
                "finish_pending": crossing(previous, point, target) if value <= target else None,
            }
        state["previous"] = point
    return events


def sync_reductions(conn, batch_size=BATCH_SIZE):
    """One bounded cache-update transaction, serialized across concurrent requests.

    This touches derived analysis only; it never changes readings or config.
    Readers use a separate, strictly read-only summary endpoint.
    """
    cur = conn.cursor()
    try:
        cur.execute("SELECT pg_try_advisory_xact_lock(%s)", (LOCK,))
        if not cur.fetchone()[0]:
            conn.rollback()
            return {"busy": True, "has_more": True, "processed": 0}
        cur.execute(f"CREATE TABLE IF NOT EXISTS {STATE_TABLE} (id INTEGER PRIMARY KEY, payload TEXT NOT NULL)")
        cur.execute(f"CREATE TABLE IF NOT EXISTS {EVENT_TABLE} (started_ts DOUBLE PRECISION PRIMARY KEY, summary TEXT NOT NULL)")
        cur.execute(f"SELECT payload FROM {STATE_TABLE} WHERE id = 1")
        saved = cur.fetchone()
        state = json.loads(saved[0]) if saved else initial_state()
        cur.execute("SELECT id, ts, pm2_5_atm FROM readings WHERE id > %s ORDER BY id ASC LIMIT %s",
                    (state["last_id"], min(BATCH_SIZE, max(1, batch_size))))
        rows = cur.fetchall()
        events = consume(state, rows)
        if events:
            # One round trip even for a noisy batch with many completed attempts.
            values = ", ".join(["(%s, %s)"] * len(events))
            params = tuple(value for event in events
                           for value in (event["started_ts"], json.dumps(event, allow_nan=False)))
            cur.execute(f"INSERT INTO {EVENT_TABLE} VALUES {values} ON CONFLICT (started_ts) DO NOTHING", params)
        cur.execute(f"INSERT INTO {STATE_TABLE} VALUES (1, %s) ON CONFLICT (id) DO UPDATE SET payload = EXCLUDED.payload",
                    (json.dumps(state, allow_nan=False),))
        cur.execute("SELECT id FROM readings ORDER BY id DESC LIMIT 1")
        latest = cur.fetchone()
        has_more = bool(latest and latest[0] > state["last_id"])
        conn.commit()
        return {"busy": False, "has_more": has_more, "processed": len(rows),
                "processed_count": state["processed_count"]}
    except Exception:
        conn.rollback()
        raise
    finally:
        cur.close()


def load_reduction_summary(conn, now=None):
    """Read-only, consistent snapshot; no schema creation, backfill or config writes."""
    now = time.time() if now is None else now
    cur = conn.cursor()
    try:
        cur.execute("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY")
        cur.execute("SELECT to_regclass(%s)", (STATE_TABLE,))
        ready = cur.fetchone()[0] is not None
        state = initial_state()
        events = []
        if ready:
            cur.execute(f"SELECT payload FROM {STATE_TABLE} WHERE id = 1")
            row = cur.fetchone()
            if row:
                state = json.loads(row[0])
            cur.execute(f"SELECT summary FROM {EVENT_TABLE} ORDER BY started_ts ASC")
            events = [json.loads(row[0]) for row in cur.fetchall()]
        cur.execute("SELECT id FROM readings ORDER BY id DESC LIMIT 1")
        latest = cur.fetchone()
        has_more = bool(latest and latest[0] > state["last_id"])
        if state["active"]:
            missing = now - state["last_ts"] > gap_limit(state)
            events.append(snapshot(state["active"], "interrupted" if missing else "ongoing",
                                   "No new readings" if missing else None))
        completed = []
        for event in events:
            event["rolling_median_minutes"] = None
            if event["status"] == "completed":
                completed.append(event["minutes"])
                if len(completed) >= 5:
                    event["rolling_median_minutes"] = median(completed[-5:])
        return {"version": VERSION, "start_pm25": START, "target_pm25": TARGET,
                "timezone": "Asia/Kolkata", "ready": ready, "has_more": has_more,
                "processed_count": state["processed_count"], "ignored_count": state["ignored_count"],
                "coverage": {"first_ts": state["first_ts"], "last_ts": state["last_ts"]},
                "attempts": events,
                "counts": {status: sum(e["status"] == status for e in events)
                           for status in ("completed", "ongoing", "interrupted")},
                "latest_minutes": completed[-1] if completed else None,
                "recent_median_minutes": median(completed[-5:]) if len(completed) >= 5 else None}
    finally:
        cur.close()
