import json
import sqlite3
import unittest
from unittest.mock import patch
from backend.reduction import consume, initial_state, sync_reductions, load_reduction_summary


class Cursor:
    def __init__(self, conn):
        self.conn = conn
        self.cur = conn.db.cursor()
        self.special = None

    def execute(self, sql, params=()):
        self.conn.statements.append(sql)
        self.special = None
        if sql.startswith('SET TRANSACTION'):
            return
        if 'pg_try_advisory' in sql:
            self.special = [(self.conn.lock,)]
        elif 'to_regclass' in sql:
            self.cur.execute("SELECT name FROM sqlite_master WHERE type='table' AND name=?", params)
            self.special = [(self.cur.fetchone() or (None,))[0:1]]
        else:
            self.cur.execute(sql.replace('%s', '?'), params)

    def fetchone(self):
        return self.special.pop(0) if self.special else self.cur.fetchone()

    def fetchall(self):
        return self.special if self.special is not None else self.cur.fetchall()

    def close(self):
        self.cur.close()


class Connection:
    def __init__(self):
        self.db = sqlite3.connect(':memory:')
        self.db.execute('CREATE TABLE readings (id INTEGER PRIMARY KEY, ts DOUBLE PRECISION, pm2_5_atm INTEGER)')
        self.statements = []
        self.lock = True

    def cursor(self):
        return Cursor(self)

    def commit(self):
        self.db.commit()

    def rollback(self):
        self.db.rollback()


def rows(values, start=1000, interval=30):
    return [(i + 1, start + i * interval, value) for i, value in enumerate(values)]


class ReductionTests(unittest.TestCase):
    def test_threshold_noise_requires_confirmation(self):
        state = initial_state()
        events = consume(state, rows([400, 340, 360, 330, 300, 170, 180, 170, 160]))
        self.assertEqual(len(events), 1)
        self.assertAlmostEqual(events[0]['started_ts'], 1070)
        self.assertAlmostEqual(events[0]['ended_ts'], 1195)

    def test_rebound_keeps_clock_and_no_overlaps(self):
        state = initial_state()
        events = consume(state, rows([400, 300, 290, 450, 300, 200, 170, 160]))
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0]['started_ts'], 1015)
        self.assertEqual(events[0]['ended_ts'], 1175)

    def test_batch_boundary_and_fast_double_crossing(self):
        state = initial_state()
        self.assertEqual(consume(state, rows([400, 100])), [])
        events = consume(state, [(3, 1060, 90)])
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0]['started_ts'], 1005)
        self.assertEqual(events[0]['ended_ts'], 1022.5)
        json.dumps(state, allow_nan=False)

    def test_gap_interrupts_and_never_interpolates_outage(self):
        state = initial_state()
        consume(state, rows([400, 300, 290]))
        event = consume(state, [(4, 2000, 100), (5, 2030, 90)])
        self.assertEqual(event[0]['status'], 'interrupted')
        self.assertIsNone(event[0]['minutes'])
        self.assertIsNone(state['active'])

    def test_sparse_cadence_establishes_itself(self):
        state = initial_state()
        events = consume(state, rows([450]*12 + [300, 290, 170, 160], interval=900))
        self.assertEqual(len(events), 1)
        self.assertEqual(events[0]['resolution_seconds'], 900)
        self.assertEqual(events[0]['status'], 'completed')

    def test_invalid_and_duplicate_points_do_not_cross(self):
        state = initial_state()
        consume(state, [(1, 1000, 400), (2, 1000, 100), (3, 990, 100), (4, 1030, float('nan')), (5, 1060, -1)])
        self.assertEqual(state['ignored_count'], 4)
        self.assertIsNone(state['candidate'])

    def test_persisted_backfill_over_raw_api_limit_idempotent_and_readonly(self):
        conn = Connection()
        data = rows(([400, 300, 290, 170, 160] * 2201))
        conn.db.executemany('INSERT INTO readings VALUES (?,?,?)', data)
        conn.commit()
        processed = 0
        while True:
            result = sync_reductions(conn)
            self.assertLessEqual(result['processed'], 5000)
            processed += result['processed']
            if not result['has_more']:
                break
        self.assertEqual(processed, 11005)
        summary = load_reduction_summary(conn, now=data[-1][1])
        self.assertEqual(summary['counts']['completed'], 2201)
        self.assertIsNone(summary['attempts'][3]['rolling_median_minutes'])
        self.assertIsNotNone(summary['attempts'][4]['rolling_median_minutes'])
        conn.db.execute('DELETE FROM readings WHERE id < 10000')
        conn.commit()
        self.assertEqual(sync_reductions(conn)['processed'], 0)
        conn.statements = []
        again = load_reduction_summary(conn, now=data[-1][1])
        self.assertEqual(again, summary)
        self.assertTrue(all(sql.startswith(('SELECT', 'SET TRANSACTION')) for sql in conn.statements))

    def test_uninitialized_read_is_nonmutating(self):
        conn = Connection()
        result = load_reduction_summary(conn)
        self.assertFalse(result['ready'])
        self.assertEqual(conn.db.execute("SELECT count(*) FROM sqlite_master WHERE type='table'").fetchone()[0], 1)

    def test_ongoing_turns_interrupted_without_new_samples(self):
        conn = Connection()
        conn.db.executemany('INSERT INTO readings VALUES (?,?,?)', rows([400, 300, 290]))
        conn.commit()
        sync_reductions(conn)
        self.assertEqual(load_reduction_summary(conn, now=1060)['counts']['ongoing'], 1)
        result = load_reduction_summary(conn, now=2000)
        self.assertEqual(result['counts']['interrupted'], 1)
        self.assertIsNone(result['attempts'][0]['minutes'])

    def test_nonblocking_busy_lock(self):
        conn = Connection()
        conn.lock = False
        self.assertTrue(sync_reductions(conn)['busy'])
        self.assertEqual(conn.db.execute("SELECT count(*) FROM sqlite_master WHERE type='table'").fetchone()[0], 1)

    def test_background_failure_does_not_escape(self):
        import app
        with patch.object(app, 'get_db', side_effect=RuntimeError('offline')), self.assertLogs('app', level='ERROR'):
            app.update_reduction_cache()


class ReductionRouteTests(unittest.TestCase):
    def test_both_entrypoints_expose_readonly_summary_and_bounded_refresh(self):
        from test_deep_sleep_config import APP_PATHS, load_app
        for path in APP_PATHS:
            module = load_app(path)
            conn = Connection()
            conn.close = lambda: None
            with patch.object(module, 'get_db', return_value=conn):
                result = module.get_reduction_time_summary()
                self.assertFalse(result['ready'])
                conn.statements = []
                module.sync_reduction_time()
                self.assertTrue(all('DELETE' not in sql and 'config' not in sql for sql in conn.statements))
                conn.statements = []
                self.assertTrue(module.get_reduction_time_summary()['ready'])
                self.assertTrue(all(sql.startswith(('SELECT', 'SET TRANSACTION')) for sql in conn.statements))

    def test_upload_commits_before_analysis_is_scheduled(self):
        from test_deep_sleep_config import APP_PATHS, load_app, FakeConnection
        from fastapi import BackgroundTasks
        for path in APP_PATHS:
            module = load_app(path)
            conn = FakeConnection({'interval_sec':'30', 'deep_sleep_enabled':'0'})
            conn.commit = unittest.mock.Mock()
            tasks = BackgroundTasks()
            reading = module.Reading(**{key: 1 for key in module.Reading.model_fields})
            with patch.object(module, 'get_db', return_value=conn), patch.object(module, '_sync_recent_clearance_events'), patch.object(module, 'sync_reductions') as sync:
                response = module.post_data(reading, tasks)
                self.assertEqual(response['status'], 'ok')
                conn.commit.assert_called_once()
                sync.assert_not_called()
                self.assertEqual(len(tasks.tasks), 1)
                self.assertEqual(tasks.tasks[0].func, module.update_reduction_cache)

if __name__ == '__main__':
    unittest.main()
