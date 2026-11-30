import copy
import json
import math
import unittest

from backend.overnight import compare_nights, load_overnight_summary, night_start, summarize_night


START = 1795539600  # Any fixed timestamp aligned to 23:00 IST below.
START = night_start(START)


def samples(initial=100, final=25):
    # Include dense observations in the exact two 15-minute boundary windows.
    return [(START + i * 30, initial + (final - initial) * i / 959)
            for i in range(960)]


class OvernightTests(unittest.TestCase):
    def test_night_crosses_midnight_in_kolkata(self):
        self.assertEqual(night_start(START + 7 * 3600), START)
        self.assertEqual(night_start(START + 24 * 3600), START + 24 * 3600)

    def test_dense_night_uses_boundary_medians_and_observed_crossing(self):
        rows = samples()
        result = summarize_night(START, rows)
        self.assertTrue(result['qualified'])
        self.assertAlmostEqual(result['coverage_hours'], 8 - 30 / 3600)
        self.assertGreater(result['reduction_pct'], 70)
        self.assertGreater(result['half_minutes'], 300)
        self.assertEqual(result['curve'][0]['percent'], 100)

    def test_eight_hour_span_is_not_eight_hour_coverage(self):
        rows = [(ts, value) for ts, value in samples()
                if ts < START + 2 * 3600 or ts > START + 6 * 3600]
        result = summarize_night(START, rows)
        self.assertFalse(result['qualified'])
        self.assertLess(result['coverage_hours'], 4)
        self.assertIn('Less than 7 hours observed', result['exclusion_reasons'])
        self.assertIsNone(result['curve'][12]['percent'])

    def test_boundary_missing_and_low_start_are_explained(self):
        result = summarize_night(START, samples()[40:])
        self.assertIn('Missing 11:00–11:15 PM readings', result['exclusion_reasons'])
        low = summarize_night(START, samples(10, 5))
        self.assertFalse(low['qualified'])
        self.assertIsNone(low['half_minutes'])

    def test_rising_night_is_kept_and_negative(self):
        result = summarize_night(START, samples(100, 150))
        self.assertTrue(result['qualified'])
        self.assertTrue(result['pollution_rose'])
        self.assertLess(result['reduction_pct'], 0)
        self.assertIsNone(result['half_minutes'])

    def test_never_halves_is_not_extrapolated(self):
        result = summarize_night(START, samples(100, 70))
        self.assertIsNone(result['half_minutes'])
        self.assertTrue(math.isfinite(result['reduction_pct']))

    def test_five_reference_nights_never_overlap_recent_five(self):
        nights = [{'date': f'2026-11-{i + 1:02}', 'qualified': True,
                   'reduction_pct': 60 if i < 5 else 20} for i in range(10)]
        reference = {'dates': [n['date'] for n in nights[:5]], 'reduction_pct': 60}
        original = copy.deepcopy(reference)
        incomplete = compare_nights(nights[:9], reference)
        self.assertEqual(incomplete['status'], 'insufficient_history')
        result = compare_nights(nights, reference)
        self.assertEqual(result['status'], 'reduced_performance')
        self.assertEqual(result['change_percentage_points'], -40)
        self.assertFalse(set(reference['dates']) & set(result['recent_dates']))
        self.assertEqual(reference, original)

    def test_all_rising_history_is_not_claimed_healthy(self):
        nights = [{'date': f'2026-11-{i + 1:02}', 'qualified': True,
                   'reduction_pct': -10} for i in range(10)]
        reference = {'dates': [n['date'] for n in nights[:5]], 'reduction_pct': -10}
        self.assertEqual(compare_nights(nights, reference)['status'], 'no_positive_reference')

    def test_empty_night_and_invalid_values(self):
        result = summarize_night(START, [(START, None), (START + 30, float('nan'))])
        self.assertFalse(result['qualified'])
        self.assertIsNone(result['reduction_pct'])
        self.assertEqual(result['coverage_hours'], 0)

    def test_snapshots_and_reference_survive_raw_retention(self):
        conn = MemoryConnection()
        for day in range(10):
            conn.readings += [(ts + day * 86400, v) for ts, v in samples()]
        now = START + 10 * 86400
        first = load_overnight_summary(conn, now)
        self.assertEqual(first['comparison']['status'], 'consistent_reduction')
        self.assertEqual(len(first['comparison']['recent_dates']), 5)
        reference = copy.deepcopy(first['comparison']['reference'])
        conn.readings = []  # Raw retention must not move the reference.
        second = load_overnight_summary(conn, now)
        self.assertEqual(second['comparison']['reference'], reference)
        self.assertEqual(len(second['nights']), 10)

    def test_current_night_never_enters_backfill(self):
        conn = MemoryConnection()
        conn.readings = samples()
        result = load_overnight_summary(conn, START + 4 * 3600)
        self.assertEqual(result['nights'], [])
        self.assertTrue(result['ongoing_night_excluded'])


class MemoryCursor:
    def __init__(self, conn):
        self.conn = conn
        self.rows = []

    def execute(self, sql, params=()):
        if 'SELECT MAX(start_ts)' in sql:
            self.rows = [(max(self.conn.saved) if self.conn.saved else None,)]
        elif 'SELECT r.ts' in sql:
            cutoff, now = params
            self.rows = sorted((ts, v) for ts, v in self.conn.readings
                               if ts >= cutoff and night_start(ts) + 28800 <= now
                               and ts < night_start(ts) + 28800
                               and night_start(ts) not in self.conn.saved)
        elif 'INSERT INTO overnight_nights_v1' in sql:
            self.conn.saved.setdefault(params[0], params[1])
        elif 'SELECT summary' in sql:
            self.rows = [(self.conn.saved[k],) for k in sorted(self.conn.saved)]
        elif 'SELECT value' in sql:
            self.rows = [(self.conn.reference,)] if self.conn.reference else []
        elif 'INSERT INTO config' in sql:
            self.conn.reference = self.conn.reference or params[1]

    def fetchone(self):
        return self.rows.pop(0) if self.rows else None

    def fetchall(self):
        result, self.rows = self.rows, []
        return result

    def fetchmany(self, count):
        result, self.rows = self.rows[:count], self.rows[count:]
        return result

    def close(self):
        pass


class MemoryConnection:
    def __init__(self):
        self.saved = {}
        self.readings = []
        self.reference = None

    def cursor(self):
        return MemoryCursor(self)

    def commit(self):
        pass


if __name__ == '__main__':
    unittest.main()
