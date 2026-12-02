"""Independent fixed-band reductions across all retained history, version 1."""
import json
import time
from datetime import datetime, timedelta, timezone
from statistics import median
try:
    from .reduction import BATCH_SIZE, consume, gap_limit, initial_state, snapshot
except ImportError:  # Direct uvicorn app:app from backend/.
    from reduction import BATCH_SIZE, consume, gap_limit, initial_state, snapshot

BANDS = (('100-75', 100, 75), ('150-100', 150, 100), ('200-150', 200, 150))
STATE_TABLE = 'reduction_bands_state_v1'
EVENT_TABLE = 'reduction_bands_attempts_v1'
LOCK = 10075201
IST = timezone(timedelta(hours=5.5))


def states_initial():
    return {key: initial_state() for key, _, _ in BANDS}


def summarize_band(key, start, target, state, events, now):
    events = list(events)
    if state['active']:
        missing = now - state['last_ts'] > gap_limit(state)
        events.append(snapshot(state['active'], 'interrupted' if missing else 'ongoing',
                               'No new readings' if missing else None))
    days = {}
    completed = []
    for event in events:
        day = datetime.fromtimestamp(event['started_ts'], IST).date().isoformat()
        group = days.setdefault(day, {'day': day, 'day_ts': datetime.fromisoformat(day).replace(tzinfo=IST).timestamp(),
                                     'completed': 0, 'ongoing': 0, 'interrupted': 0, 'values': []})
        group[event['status']] += 1
        if event['status'] == 'completed':
            group['values'].append(event['minutes'])
            completed.append(event['minutes'])
    daily = []
    for day in sorted(days):
        group = days[day]
        values = group.pop('values')
        group['median_minutes'] = median(values) if values else None
        daily.append(group)
    return {'key': key, 'start_pm25': start, 'target_pm25': target, 'attempts': events, 'daily': daily,
            'counts': {status: sum(e['status'] == status for e in events)
                       for status in ('completed', 'ongoing', 'interrupted')},
            'latest_minutes': completed[-1] if completed else None,
            'latest_daily_median_minutes': next((d['median_minutes'] for d in reversed(daily)
                                                 if d['median_minutes'] is not None), None),
            'completed_days': sum(d['completed'] > 0 for d in daily)}


def sync_reductions(conn, batch_size=BATCH_SIZE):
    """Read at most 5000 raw rows once; checkpoint every band atomically."""
    cur = conn.cursor()
    try:
        cur.execute('SELECT pg_try_advisory_xact_lock(%s)', (LOCK,))
        if not cur.fetchone()[0]:
            conn.rollback()
            return {'busy': True, 'has_more': True, 'processed': 0}
        cur.execute(f'CREATE TABLE IF NOT EXISTS {STATE_TABLE} (id INTEGER PRIMARY KEY, payload TEXT NOT NULL)')
        cur.execute(f'CREATE TABLE IF NOT EXISTS {EVENT_TABLE} (band TEXT NOT NULL, started_ts DOUBLE PRECISION NOT NULL, summary TEXT NOT NULL, PRIMARY KEY (band, started_ts))')
        cur.execute(f'SELECT payload FROM {STATE_TABLE} WHERE id = 1')
        saved = cur.fetchone()
        states = json.loads(saved[0]) if saved else states_initial()
        checkpoint = states[BANDS[0][0]]
        cur.execute('SELECT id, ts, pm2_5_atm FROM readings WHERE id > %s ORDER BY id ASC LIMIT %s',
                    (checkpoint['last_id'], min(BATCH_SIZE, max(1, batch_size))))
        rows = cur.fetchall()
        for key, start, target in BANDS:
            events = consume(states[key], rows, start=start, target=target)
            if events:
                values = ', '.join(['(%s, %s, %s)'] * len(events))
                params = tuple(v for event in events for v in (key, event['started_ts'], json.dumps(event, allow_nan=False)))
                cur.execute(f'INSERT INTO {EVENT_TABLE} VALUES {values} ON CONFLICT (band, started_ts) DO NOTHING', params)
        cur.execute(f'INSERT INTO {STATE_TABLE} VALUES (1, %s) ON CONFLICT (id) DO UPDATE SET payload = EXCLUDED.payload',
                    (json.dumps(states, allow_nan=False),))
        cur.execute('SELECT id FROM readings ORDER BY id DESC LIMIT 1')
        latest = cur.fetchone()
        conn.commit()
        return {'busy': False, 'has_more': bool(latest and latest[0] > checkpoint['last_id']),
                'processed': len(rows), 'processed_count': checkpoint['processed_count']}
    except Exception:
        conn.rollback()
        raise
    finally:
        cur.close()


def load_reduction_summary(conn, now=None):
    """Read-only snapshot. Full history is backfilled through separate bounded POSTs."""
    now = time.time() if now is None else now
    cur = conn.cursor()
    try:
        cur.execute('SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY')
        cur.execute('SELECT to_regclass(%s)', (STATE_TABLE,))
        ready = cur.fetchone()[0] is not None
        states, events = states_initial(), {key: [] for key, _, _ in BANDS}
        if ready:
            cur.execute(f'SELECT payload FROM {STATE_TABLE} WHERE id = 1')
            saved = cur.fetchone()
            if saved:
                states = json.loads(saved[0])
            cur.execute(f'SELECT band, summary FROM {EVENT_TABLE} ORDER BY started_ts ASC')
            for key, body in cur.fetchall():
                events[key].append(json.loads(body))
        cur.execute('SELECT id FROM readings ORDER BY id DESC LIMIT 1')
        latest = cur.fetchone()
        checkpoint = states[BANDS[0][0]]
        return {'version': 'bands-v1', 'timezone': 'Asia/Kolkata', 'ready': ready,
                'has_more': bool(latest and latest[0] > checkpoint['last_id']),
                'processed_count': checkpoint['processed_count'], 'ignored_count': checkpoint['ignored_count'],
                'coverage': {'first_ts': checkpoint['first_ts'], 'last_ts': checkpoint['last_ts']},
                'bands': [summarize_band(key, start, target, states[key], events[key], now)
                          for key, start, target in BANDS]}
    finally:
        cur.close()
