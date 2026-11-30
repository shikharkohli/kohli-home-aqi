"""Fixed-clock overnight PM2.5 outcomes; no purifier-control assumptions."""

import json
import math
import time
from datetime import datetime, timezone
from statistics import median

NIGHT_SECONDS = 8 * 3600
START_UTC_SECONDS = 17 * 3600 + 30 * 60  # 23:00 Asia/Kolkata
MAX_GAP = 300
MIN_COVERAGE = 7 * 3600
MIN_START = 20
REFERENCE_KEY = "overnight_reference_v1"


def night_start(ts):
    return math.floor((ts - START_UTC_SECONDS) / 86400) * 86400 + START_UTC_SECONDS


def summarize_night(start, rows):
    end = start + NIGHT_SECONDS
    rows = sorted((float(ts), float(value)) for ts, value in rows
                  if value is not None and math.isfinite(value) and value >= 0
                  and start <= ts < end)
    # Coverage is the union of short observed intervals, never the full span
    # between the first and last samples. No extrapolation across missing data.
    coverage = sum(b[0] - a[0] for a, b in zip(rows, rows[1:])
                   if 0 < b[0] - a[0] <= MAX_GAP)
    first = [v for ts, v in rows if ts < start + 900]
    last = [v for ts, v in rows if ts >= end - 900]
    initial = median(first) if first else None
    final = median(last) if last else None
    reasons = []
    if coverage < MIN_COVERAGE:
        reasons.append("Less than 7 hours observed")
    if not first:
        reasons.append("Missing 11:00–11:15 PM readings")
    if not last:
        reasons.append("Missing 6:45–7:00 AM readings")
    if initial is not None and initial < MIN_START:
        reasons.append("Starting PM2.5 below 20 µg/m³")
    half_minutes = None
    # The starting median uses the first 15 minutes. Search after that window
    # for an actually observed crossing; never interpolate across telemetry gaps.
    if initial is not None and initial >= MIN_START:
        for ts, value in rows:
            if ts >= start + 900 and value <= initial / 2:
                half_minutes = (ts - start) / 60
                break
    curve = []
    for i in range(32):
        values = [v for ts, v in rows if start + i * 900 <= ts < start + (i + 1) * 900]
        curve.append({"hour": i / 4, "percent": median(values) / initial * 100
                      if values and initial and initial >= MIN_START else None})
    return {
        "date": datetime.fromtimestamp(start + 19800, timezone.utc).date().isoformat(),
        "start_ts": start, "coverage_hours": coverage / 3600,
        "start_pm25": initial, "end_pm25": final,
        "reduction_pct": (1 - final / initial) * 100 if initial and final is not None else None,
        "half_minutes": half_minutes,
        "qualified": not reasons, "exclusion_reasons": reasons,
        "pollution_rose": initial is not None and final is not None and final > initial,
        "curve": curve,
    }


def compare_nights(nights, reference):
    qualified = [n for n in nights if n["qualified"]]
    reference_dates = reference["dates"] if reference else []
    later = [n for n in qualified if reference and n["date"] > reference_dates[-1]]
    recent = later[-5:]
    baseline = reference["reduction_pct"] if reference else None
    recent_value = median(n["reduction_pct"] for n in recent) if recent else None
    status = "insufficient_history"
    if baseline is not None and len(recent) == 5:
        if baseline <= 0:
            status = "no_positive_reference"
        elif recent_value <= 0:
            status = "no_overnight_reduction"
        elif recent_value <= baseline * 0.7:
            status = "reduced_performance"
        else:
            status = "consistent_reduction"
    return {"status": status, "qualified_count": len(qualified),
            "reference": reference, "recent_dates": [n["date"] for n in recent],
            "recent_reduction_pct": recent_value,
            "change_percentage_points": recent_value - baseline
            if recent_value is not None and baseline is not None else None}


def load_overnight_summary(conn, now=None):
    """Backfill once per completed night and freeze the first five-night reference.

    Summary snapshots intentionally outlive raw readings. Ongoing nights are
    never stored. Both API entrypoints use this same implementation.
    """
    now = time.time() if now is None else now
    cur = conn.cursor()
    reader = conn.cursor()
    try:
        # Serialize first-time schema creation and concurrent backfills.
        cur.execute("SELECT pg_advisory_xact_lock(7660321)")
        cur.execute("""CREATE TABLE IF NOT EXISTS overnight_nights_v1 (
            start_ts DOUBLE PRECISION PRIMARY KEY, summary TEXT NOT NULL)""")
        cur.execute("SELECT MAX(start_ts) FROM overnight_nights_v1")
        latest = cur.fetchone()[0]
        cutoff = latest + 86400 if latest is not None else 0
        # One pass over only unsummarized completed nights, not one query per
        # night or a million raw readings sent to the dashboard.
        reader.execute("""SELECT r.ts, r.pm2_5_atm FROM readings r
            LEFT JOIN overnight_nights_v1 n ON n.start_ts =
                FLOOR((r.ts - 63000) / 86400) * 86400 + 63000
            WHERE r.ts >= %s AND n.start_ts IS NULL
              AND r.ts < FLOOR((r.ts - 63000) / 86400) * 86400 + 91800
              AND FLOOR((r.ts - 63000) / 86400) * 86400 + 91800 <= %s
            ORDER BY r.ts ASC""", (cutoff, now))
        active = None
        samples = []

        def save(start, readings):
            cur.execute("""INSERT INTO overnight_nights_v1 VALUES (%s, %s)
                ON CONFLICT (start_ts) DO NOTHING""",
                        (start, json.dumps(summarize_night(start, readings))))

        while True:
            batch = reader.fetchmany(5000)
            if not batch:
                break
            for ts, value in batch:
                start = night_start(ts)
                if active is not None and start != active:
                    save(active, samples)
                    samples = []
                active = start
                samples.append((ts, value))
        if active is not None:
            save(active, samples)
        cur.execute("SELECT summary FROM overnight_nights_v1 ORDER BY start_ts ASC")
        nights = [json.loads(row[0]) for row in cur.fetchall()]
        # Surface completely missing nights between the first retained night
        # and the most recently completed overnight period as exclusions.
        if nights:
            indexed = {n["start_ts"]: n for n in nights}
            start = nights[0]["start_ts"]
            nights = []
            while start + NIGHT_SECONDS <= now:
                nights.append(indexed.get(start) or summarize_night(start, []))
                start += 86400
        cur.execute("SELECT value FROM config WHERE key = %s", (REFERENCE_KEY,))
        stored = cur.fetchone()
        qualified = [n for n in nights if n["qualified"]]
        if stored is None and len(qualified) >= 5:
            earliest = qualified[:5]
            reference = {"dates": [n["date"] for n in earliest],
                         "reduction_pct": median(n["reduction_pct"] for n in earliest)}
            cur.execute("""INSERT INTO config (key, value) VALUES (%s, %s)
                ON CONFLICT (key) DO NOTHING""", (REFERENCE_KEY, json.dumps(reference)))
            cur.execute("SELECT value FROM config WHERE key = %s", (REFERENCE_KEY,))
            stored = cur.fetchone()
        reference = json.loads(stored[0]) if stored else None
        conn.commit()
        return {"timezone": "Asia/Kolkata", "window": "23:00–07:00",
                "nights": nights, "comparison": compare_nights(nights, reference),
                "ongoing_night_excluded": night_start(now) <= now < night_start(now) + NIGHT_SECONDS}
    finally:
        reader.close()
        cur.close()
