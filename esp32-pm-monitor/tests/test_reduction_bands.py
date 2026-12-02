import unittest
from datetime import datetime
from backend import reduction_bands as bands
from backend.reduction import initial_state
from test_reduction import Connection, rows


class BandTests(unittest.TestCase):
    def test_full_history_all_bands_persist_beyond_raw_retention(self):
        conn = Connection()
        data = rows([250, 190, 180, 140, 130, 90, 85, 70, 60] * 1300)
        conn.db.executemany('INSERT INTO readings VALUES (?,?,?)', data)
        conn.commit()
        batches = []
        while True:
            result = bands.sync_reductions(conn)
            batches.append(result['processed'])
            if not result['has_more']:
                break
        self.assertEqual(batches, [5000, 5000, 1700])
        result = bands.load_reduction_summary(conn, now=data[-1][1])
        self.assertEqual(result['processed_count'], 11700)
        self.assertFalse(result['has_more'])
        for band in result['bands']:
            self.assertEqual(band['counts']['completed'], 1300)
            self.assertEqual(sum(d['completed'] for d in band['daily']), 1300)
            self.assertTrue(all(d['median_minutes'] is not None for d in band['daily']))
        conn.db.execute('DELETE FROM readings WHERE id < 11000')
        conn.commit()
        self.assertEqual(bands.sync_reductions(conn)['processed'], 0)
        self.assertEqual(bands.load_reduction_summary(conn, now=data[-1][1]), result)
        # New version does not rewrite the old 350 analysis tables.
        self.assertIsNone(conn.db.execute("SELECT name FROM sqlite_master WHERE name='reduction350_state_v1'").fetchone())

    def test_daily_medians_keep_bands_separate_and_use_ist_start_date(self):
        start = datetime.fromisoformat('2026-12-01T23:50:00+05:30').timestamp()
        events = [{'started_ts': start, 'status': 'completed', 'minutes': 5},
                  {'started_ts': start+300, 'status': 'completed', 'minutes': 15},
                  {'started_ts': start+1200, 'status': 'interrupted', 'minutes': None}]
        result = bands.summarize_band('100-75', 100, 75, initial_state(), events, start+2000)
        self.assertEqual(result['daily'][0]['day'], '2026-12-01')
        self.assertEqual(result['daily'][0]['median_minutes'], 10)
        self.assertEqual(result['daily'][0]['completed'], 2)
        self.assertEqual(result['daily'][1]['day'], '2026-12-02')
        self.assertIsNone(result['daily'][1]['median_minutes'])
        self.assertEqual(result['completed_days'], 1)
        other = bands.summarize_band('200-150', 200, 150, initial_state(), [], start)
        self.assertEqual(other['daily'], [])

    def test_bands_track_independent_attempts_and_resolve_gap(self):
        conn = Connection()
        conn.db.executemany('INSERT INTO readings VALUES (?,?,?)', rows([250,190,180,140,130,90,85]))
        conn.commit()
        bands.sync_reductions(conn)
        fresh = bands.load_reduction_summary(conn, now=1180)
        by_key = {b['key']: b for b in fresh['bands']}
        self.assertEqual(by_key['100-75']['counts']['ongoing'], 1)
        self.assertEqual(by_key['150-100']['counts']['completed'], 1)
        self.assertEqual(by_key['200-150']['counts']['completed'], 1)
        stale = bands.load_reduction_summary(conn, now=2000)
        self.assertEqual(stale['bands'][0]['counts']['interrupted'], 1)
        self.assertIsNone(stale['bands'][0]['daily'][0]['median_minutes'])

    def test_summary_is_readonly_and_writer_lock_is_nonblocking(self):
        conn = Connection()
        self.assertFalse(bands.load_reduction_summary(conn)['ready'])
        self.assertTrue(all(sql.startswith(('SELECT', 'SET TRANSACTION')) for sql in conn.statements))
        conn.lock = False
        self.assertTrue(bands.sync_reductions(conn)['busy'])
        conn.lock = True
        bands.sync_reductions(conn)
        conn.statements = []
        self.assertEqual(len(bands.load_reduction_summary(conn)['bands']), 3)
        self.assertTrue(all(sql.startswith(('SELECT', 'SET TRANSACTION')) for sql in conn.statements))

if __name__ == '__main__':
    unittest.main()
