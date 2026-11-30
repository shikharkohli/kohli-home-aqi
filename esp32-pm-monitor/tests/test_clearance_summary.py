import importlib.util
import unittest
from datetime import datetime, timezone
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
APP_PATHS = (ROOT / "app.py", ROOT / "backend" / "app.py")


def load_app(path):
    spec = importlib.util.spec_from_file_location(f"clearance_{path.parent.name}", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class ClearanceDetectionTests(unittest.TestCase):
    def test_finds_interpolated_half_reduction_without_overlapping_runs(self):
        readings = [
            (0, 10),
            (60, 20),
            (120, 16),
            (180, 8),
            (240, 7),
        ]
        for path in APP_PATHS:
            with self.subTest(app=path):
                events = load_app(path)._clearance_events(readings)
                self.assertEqual(len(events), 1)
                started, ended, start_value, minutes = events[0]
                self.assertEqual((started, start_value), (60, 20))
                self.assertEqual(ended, 165)
                self.assertAlmostEqual(minutes, 1.75)

    def test_higher_peak_replaces_an_interrupted_run(self):
        readings = [(0, 10), (60, 20), (120, 24), (180, 8)]
        for path in APP_PATHS:
            with self.subTest(app=path):
                events = load_app(path)._clearance_events(readings)
                self.assertEqual(len(events), 1)
                self.assertEqual(events[0][0], 120)
                self.assertEqual(events[0][2], 24)

    def test_overnight_uses_kolkata_time_not_browser_timezone(self):
        for path in APP_PATHS:
            with self.subTest(app=path):
                module = load_app(path)
                at_11pm_ist = datetime(2026, 1, 1, 17, 30, tzinfo=timezone.utc).timestamp()
                at_8am_ist = datetime(2026, 1, 2, 2, 30, tzinfo=timezone.utc).timestamp()
                self.assertTrue(module._is_overnight(at_11pm_ist))
                self.assertFalse(module._is_overnight(at_8am_ist))

    def test_even_median_matches_dashboard_baseline_math(self):
        for path in APP_PATHS:
            with self.subTest(app=path):
                self.assertEqual(load_app(path)._median([2, 4, 8, 10]), 6)


if __name__ == "__main__":
    unittest.main()
