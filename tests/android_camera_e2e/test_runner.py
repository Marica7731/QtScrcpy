import importlib.util
import unittest
from pathlib import Path


SCRIPT = Path(__file__).with_name("run_camera_scene_e2e.py")
SPEC = importlib.util.spec_from_file_location("camera_e2e_runner", SCRIPT)
RUNNER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(RUNNER)


class ProbeCsvTests(unittest.TestCase):
    def test_visible_transitions_ignore_noise_but_detect_scene_changes(self):
        dark = bytes([32]) * RUNNER.GRID_BYTES
        noise = bytes([34]) * RUNNER.GRID_BYTES
        bright = bytes([200]) * RUNNER.GRID_BYTES
        self.assertEqual(RUNNER.scene_transitions([dark, noise, dark]), 0)
        self.assertEqual(RUNNER.scene_transitions([dark, bright, noise, bright]), 3)
        self.assertEqual(RUNNER.mean_luma_difference(dark, noise), 2.0)

    def test_ready_frames_and_markers_are_parsed(self):
        import base64
        frame = base64.b64encode(b"A" * RUNNER.GRID_BYTES).decode("ascii")
        sample = "\n".join([
            "R,0,640,480,1234",
            "S,streaming,1235",
            "M,baseline_start,1240",
            f"F,1241,{frame}",
            "M,baseline_end,1242",
        ])
        rows = RUNNER.parse_probe_rows(sample)

        self.assertIn(("R", "1234", "0,640,480"), rows)
        self.assertIn(("M", "baseline_start", "1240"), rows)
        self.assertEqual(sum(kind == "F" for kind, _, _ in rows), 1)
        baseline = RUNNER.phase_frames(rows, "baseline_start", "baseline_end")
        self.assertEqual(baseline, [b"A" * RUNNER.GRID_BYTES])

    def test_probe_wait_ready_predicate_accepts_camera_id_record(self):
        rows = RUNNER.parse_probe_rows("\n".join([
            "R,0,640,480,1234",
            *[f"F,{1235 + index},{'B' * RUNNER.GRID_BYTES}" for index in range(10)],
        ]))
        self.assertTrue(any(kind == "R" for kind, _, _ in rows))
        self.assertGreaterEqual(sum(kind == "F" for kind, _, _ in rows), 10)


class AdbDeviceListTests(unittest.TestCase):
    def test_ready_device_with_aligned_columns_is_detected(self):
        output = "List of devices attached\nemulator-5554          device product:sdk model:avd\n"
        self.assertTrue(RUNNER.adb_device_ready(output))

    def test_offline_or_unauthorized_device_is_not_ready(self):
        output = "List of devices attached\nemulator-5554 offline\nother unauthorized\n"
        self.assertFalse(RUNNER.adb_device_ready(output))


if __name__ == "__main__":
    unittest.main()
