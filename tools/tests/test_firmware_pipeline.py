"""Run actual acquisition/filter code with bounded fake I/O and virtual time."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
FIXTURES = ROOT / "tools/tests/firmware"
sys.path.insert(0, str(ROOT / "tools"))
from collect_ppg import parse_firmware_status_line, parse_imu_row, parse_ppg_row


@unittest.skipUnless(shutil.which("gcc"), "host GCC required for firmware integration")
class FirmwareTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        (tmp / "freertos").mkdir()
        for name in ("esp_err", "esp_timer", "esp_system", "sdkconfig",
                     "freertos/FreeRTOS", "freertos/task", "freertos/message_buffer"):
            (tmp / (name + ".h")).touch()
        cls.exe = tmp / "sensors.exe"
        sources = ("acquisition", "pipeline", "processing", "diagnostics",
                   "motion_status", "live_hr", "ppg_clock")
        subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                        "-I", tmp, "-I", ROOT / "main", "-include", FIXTURES / "host_idf.h",
                        *(ROOT / "main" / (name + ".c") for name in sources),
                        FIXTURES / "test_pipeline.c", "-lm", "-o", cls.exe], check=True)

    def replay(self, scenario):
        lines = subprocess.check_output([self.exe, scenario], text=True, timeout=10).splitlines()
        ppg = [parse_ppg_row(s) for s in lines if s[0].isdigit()]
        imu = [parse_imu_row(s) for s in lines if s.startswith("imu,")]
        status = [parse_firmware_status_line(s) for s in lines if s.startswith("#")]
        return ppg, imu, status

    def test_batched_fifo_and_filters(self):
        ppg, imu, events = self.replay("normal")
        self.assertEqual([r[1] for r in ppg], list(range(980, 6100, 10)))
        self.assertEqual([r[1] for r in imu], list(range(1000, 6100, 10)))
        self.assertEqual(dict(events)["motion"]["status"], "still")
        self.assertEqual(dict(events)["hr"]["status"], "warming_up")
        self.assertEqual(dict(events)["stats"]["captured_samples"], 501)

    def test_pressure_and_recovery(self):
        ppg, imu, events = self.replay("pressure")
        rtos = dict(events)["rtos_stats"]
        for rows, key, total in [(ppg, "ppg_drops", 512), (imu, "imu_drops", 510)]:
            gaps = [b[0] - a[0] - 1 for a, b in zip(rows, rows[1:]) if b[0] != a[0] + 1]
            self.assertEqual(gaps, [total - len(rows)])
            self.assertEqual(rtos[key], gaps[0])
            self.assertGreater(rtos[key], 0)
            self.assertEqual(rows[-1][0], total - 1)
        self.assertEqual(rtos["status_drops"], 0)
        motion = [e for k, e in events if k == "motion"]
        self.assertEqual(motion[0]["status"], "calibrating")
        self.assertEqual(motion[0]["timestamp_ms"], 5010)

    def test_overflow_skips_drain_and_resynchronizes(self):
        ppg, imu, events = self.replay("faults")
        self.assertEqual(ppg[3][:2], (3, 1030))
        self.assertEqual(imu[2][:2], (2, 1030))
        warnings = {v["event"] for k, v in events if k == "warning"}
        self.assertTrue({"overflow_counter_read_failed", "fifo_pointer_read_failed",
                         "fifo_read_failed", "fifo_overflow_recovery", "imu_fifo_overflow"} <= warnings)
        self.assertEqual(dict(events)["stats"]["ovf"], 3)
        self.assertEqual(dict(events)["stats"]["i2c_errors"], 3)
        self.assertEqual(dict(events)["imu_stats"]["fifo_overflows"], 1)

    def test_partial_resets_are_retried_before_draining(self):
        ppg, imu, events = self.replay("retry")
        self.assertEqual(ppg[3][:2], (3, 1050))
        self.assertEqual(imu[2][:2], (2, 1040))
        warnings = [v["event"] for k, v in events if k == "warning"]
        self.assertIn("fifo_overflow_recovery_failed", warnings)
        self.assertIn("imu_fifo_reset_retry", warnings)
        self.assertEqual(dict(events)["stats"]["overflow_recoveries"], 1)
        self.assertEqual(dict(events)["imu_stats"]["fifo_overflows"], 1)

    def _warning_events(self, events):
        return [v["event"] for k, v in events if k == "warning"]

    def _resync_events(self, events):
        return [v for k, v in events if k == "timestamp_sync" and v.get("event") == "resync_after_overflow"]

    def test_ppg_read_failure_resets_and_recovers(self):
        ppg, imu, events = self.replay("read_fail")
        # Only successful reads advance the sequence; no lost-sample count is
        # fabricated, so emitted PPG sequence numbers stay consecutive.
        self.assertEqual([r[0] for r in ppg], list(range(len(ppg))))
        self.assertEqual(len(ppg), 511)
        self.assertEqual([r[0] for r in imu], list(range(len(imu))))
        self.assertIn("fifo_read_failed", self._warning_events(events))
        self.assertIn("ppg_fifo_read_recovery", self._warning_events(events))
        self.assertTrue(self._resync_events(events))

    def test_imu_read_failure_resets_and_recovers(self):
        ppg, imu, events = self.replay("imu_read_fail")
        self.assertEqual([r[0] for r in imu], list(range(len(imu))))
        self.assertEqual(len(imu), 509)
        self.assertEqual(len(ppg), 512)
        self.assertIn("imu_fifo_read_failed", self._warning_events(events))
        self.assertIn("imu_fifo_read_recovery", self._warning_events(events))

    def test_ppg_read_failure_reset_retry_recovers(self):
        ppg, imu, events = self.replay("read_retry")
        self.assertEqual([r[0] for r in ppg], list(range(len(ppg))))
        self.assertEqual(len(ppg), 510)
        self.assertIn("fifo_read_failed", self._warning_events(events))
        self.assertIn("ppg_fifo_reset_retry", self._warning_events(events))
        self.assertTrue(self._resync_events(events))

    def test_imu_read_failure_reset_retry_recovers(self):
        ppg, imu, events = self.replay("imu_read_retry")
        self.assertEqual([r[0] for r in imu], list(range(len(imu))))
        self.assertEqual(len(imu), 508)
        self.assertIn("imu_fifo_read_failed", self._warning_events(events))
        self.assertIn("imu_fifo_reset_retry", self._warning_events(events))

    def test_read_failure_reset_survives_full_pipeline(self):
        # Consumer is stalled while the IMU read fails and the FIFO reset
        # succeeds. The sticky reset must survive message-buffer drops so
        # the first resumed IMU report is calibrating, not stale state.
        ppg, imu, events = self.replay("read_pressure")
        self.assertIn("imu_fifo_read_failed", self._warning_events(events))
        self.assertIn("imu_fifo_read_recovery", self._warning_events(events))
        motion = [e for k, e in events if k == "motion"]
        self.assertEqual(motion[0]["status"], "calibrating")
        self.assertTrue(imu)
        self.assertEqual(imu[-1][0], 508)

    def test_no_imu(self):
        ppg, imu, events = self.replay("missing")
        self.assertEqual(len(ppg), 512)
        self.assertEqual(imu, [])
        self.assertEqual(dict(events)["motion"]["status"], "imu_unavailable")
        self.assertNotIn("imu_stats", dict(events))
