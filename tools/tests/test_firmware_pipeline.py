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


@unittest.skipUnless(shutil.which("gcc") or shutil.which("cl"), "host C compiler required")
class FirmwareTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory()
        cls.addClassCleanup(work.cleanup)
        tmp = Path(work.name)
        (tmp / "freertos").mkdir()
        (tmp / "driver").mkdir()
        for name in ("esp_err", "esp_timer", "esp_system", "esp_check", "esp_log",
                     "sdkconfig", "driver/gpio", "driver/i2c",
                     "freertos/FreeRTOS", "freertos/task", "freertos/message_buffer"):
            (tmp / (name + ".h")).touch()
        cls.exe = tmp / "sensors.exe"
        sources = ("main", "max30102", "acquisition", "pipeline", "processing", "diagnostics",
                   "motion_status", "live_hr", "ppg_clock")
        files = [ROOT / "main" / (name + ".c") for name in sources] + [FIXTURES / "test_pipeline.c"]
        if shutil.which("gcc"):
            command = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                       "-I", tmp, "-I", ROOT / "main", "-include", FIXTURES / "host_idf.h",
                       *files, "-lm", "-o", cls.exe]
        else:
            command = ["cl", "/nologo", "/std:c11", "/O2", "/I", tmp, "/I", ROOT / "main",
                       "/FI" + str(FIXTURES / "host_idf.h"), *files, "/Fe:" + str(cls.exe)]
        subprocess.run(command, check=True, cwd=tmp)

    def replay(self, scenario):
        lines = subprocess.check_output([self.exe, scenario], text=True, timeout=10).splitlines()
        ppg = [parse_ppg_row(s) for s in lines if s[0].isdigit()]
        imu = [parse_imu_row(s) for s in lines if s.startswith("imu,") and s[4].isdigit()]
        status = [parse_firmware_status_line(s) for s in lines if s.startswith("#")]
        return ppg, imu, status

    def test_batched_fifo_and_filters(self):
        ppg, imu, events = self.replay("normal")
        self.assertEqual([r[1] for r in ppg], list(range(980, 6100, 10)))
        self.assertEqual([r[1] for r in imu], list(range(1000, 6100, 10)))
        self.assertEqual(dict(events)["motion"]["status"], "still")
        self.assertEqual(dict(events)["hr"]["status"], "warming_up")
        self.assertEqual(dict(events)["stats"]["captured_samples"], 501)
        wake = dict(events)["acquisition_stats"]
        self.assertEqual(wake["interrupt_wakeups"], 498)
        self.assertEqual(wake["timeout_wakeups"], 0)
        self.assertGreaterEqual(wake["report_us"], 5_000_000)

    def test_unwired_recovers_both_fifos_without_claiming_interrupts(self):
        ppg, imu, events = self.replay("unwired")
        self.assertEqual([r[1] for r in ppg], list(range(980, 6110, 10)))
        self.assertEqual([r[1] for r in imu], list(range(1000, 6110, 10)))
        wake = dict(events)["acquisition_stats"]
        self.assertEqual(wake["interrupt_wakeups"], 0)
        self.assertEqual(wake["timeout_wakeups"], 249)
        self.assertEqual(wake["level_rechecks"], 0)

    def test_notifications_during_both_drains_coalesce(self):
        ppg, imu, events = self.replay("during_drain")
        self.assertEqual((len(ppg), len(imu)), (512, 510))
        wake = dict(events)["acquisition_stats"]
        self.assertEqual(wake["coalesced_notifications"], 1)
        self.assertEqual(wake["interrupt_wakeups"], 498)
        self.assertEqual(wake["timeout_wakeups"], 0)

    def test_low_without_edge_rechecks_then_bounds_retry(self):
        ppg, imu, events = self.replay("missed")
        self.assertEqual((len(ppg), len(imu)), (512, 510))
        wake = dict(events)["acquisition_stats"]
        self.assertEqual(wake["level_rechecks"], 1)
        self.assertEqual(wake["timeout_wakeups"], 1)
        self.assertEqual(wake["interrupt_wakeups"], 496)

    def test_runtime_ack_error_preserves_both_drains(self):
        ppg, imu, events = self.replay("ack_error")
        self.assertIn("ppg_interrupt_ack_failed", self._warning_events(events))
        self.assertEqual((len(ppg), len(imu)), (512, 510))
        self.assertEqual(dict(events)["stats"]["i2c_errors"], 1)

    def test_interrupt_setup_failures_stop_acquisition(self):
        for case in ("gpio_fail", "service_fail", "handler_fail", "enable_fail", "ack_init_fail",
                     "boot_reset", "boot_late_reset", "boot_lost_config"):
            with self.subTest(case=case):
                ppg, imu, events = self.replay(case)
                self.assertEqual((ppg, imu), ([], []))
                fault = dict(events)["warning"]
                self.assertEqual(fault["event"], "ppg_interrupt_init_failed")
                self.assertEqual(fault["action"], "acquisition_stopped")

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
        # The 1050 ms FIFO read fails after the pointer error at 1040 ms.
        self.assertEqual(ppg[3][:2], (3, 1060))
        self.assertEqual(imu[2][:2], (2, 1040))
        warnings = [v["event"] for k, v in events if k == "warning"]
        self.assertIn("fifo_overflow_recovery_failed", warnings)
        self.assertIn("imu_fifo_reset_retry", warnings)
        self.assertEqual(dict(events)["stats"]["overflow_recoveries"], 1)
        self.assertEqual(dict(events)["imu_stats"]["fifo_overflows"], 1)

    def test_near_full_fifo_with_no_possible_loss_is_drained(self):
        # First pop at 1.7, 8 and 16 ms respectively. The last two cases
        # hit the old guard exactly. None can have lost a sample.
        for depth in (31, 30, 29):
            with self.subTest(depth=depth):
                ppg, imu, events = self.replay(f"safe_{depth}")
                self.assertEqual([r[0] for r in ppg], list(range(511 + depth)))
                self.assertEqual(len(imu), 510)
                self.assertNotIn("ppg_fifo_overflow_risk", self._warning_events(events))
                stats = dict(events)["stats"]
                self.assertEqual((stats["ovf"], stats["timestamp_resyncs"]), (0, 0))

    def test_overflow_between_counter_and_first_pop(self):
        ppg, imu, events = self.replay("late_overflow")
        self.assertEqual(ppg[7][:2], (7, 1080))
        self.assertEqual(len(imu), 510)
        self.assertEqual(dict(events)["stats"]["ovf"], 1)
        self.assertEqual(dict(events)["stats"]["overflow_recoveries"], 1)
        self.assertEqual(len(self._resync_events(events)), 1)
        self.assert_hr_reset(events, 1080)

    def assert_hr_reset(self, events, resumed_ms):
        # A sticky pipeline reset restarts the HR report clock on the first
        # accepted sample after a discontinuity.
        first_hr = next(fields for kind, fields in events if kind == "hr")
        self.assertEqual(first_hr["timestamp_ms"], resumed_ms + 1000)

    def test_pop_erases_overflow_evidence(self):
        for scenario, resumed_ms in (("pop_race", 1090), ("risk_retry", 1100)):
            with self.subTest(scenario=scenario):
                ppg, imu, events = self.replay(scenario)
                self.assertEqual(ppg[7][:2], (7, resumed_ms))
                self.assertEqual([r[0] for r in ppg], list(range(len(ppg))))
                self.assertEqual(len(imu), 510)
                warnings = self._warning_events(events)
                self.assertEqual(warnings.count("ppg_fifo_overflow_risk"), 1)
                self.assert_hr_reset(events, resumed_ms)
                self.assertEqual("ppg_fifo_reset_retry" in warnings, scenario == "risk_retry")
                self.assertEqual(dict(events)["stats"]["ovf"], 0)
                self.assertEqual(dict(events)["stats"]["timestamp_resyncs"], 1)
                self.assertEqual(len(self._resync_events(events)), 1)

    def test_power_reset_restores_ppg_and_keeps_imu_running(self):
        for scenario, resumed_ms in (("power_reset", 1160), ("power_retry", 2260),
                                      ("power_ack_fail", 1160)):
            with self.subTest(scenario=scenario):
                ppg, imu, events = self.replay(scenario)
                self.assertEqual(ppg[7][:2], (7, resumed_ms))
                self.assertEqual([r[0] for r in ppg], list(range(len(ppg))))
                self.assertEqual([r[1] for r in imu], list(range(1000, imu[-1][1] + 1, 10)))
                self.assertGreater(imu[-1][1], resumed_ms)
                warnings = self._warning_events(events)
                cause = "ppg_interrupt_config_lost" if scenario == "power_ack_fail" else "ppg_power_ready"
                self.assertEqual(warnings.count(cause), 1)
                self.assert_hr_reset(events, resumed_ms)
                self.assertEqual(warnings.count("ppg_power_recovery"), 1)
                self.assertEqual("ppg_power_recovery_failed" in warnings, scenario == "power_retry")
                self.assertEqual(dict(events)["stats"]["ovf"], 0)
                self.assertEqual(dict(events)["stats"]["timestamp_resyncs"], 1)
                self.assertGreater(dict(events)["acquisition_stats"]["interrupt_wakeups"], 300)
                self.assertEqual(len(self._resync_events(events)), 1)

    def test_power_loss_during_drain_with_and_without_latched_status(self):
        for scenario, resume_seq in (("power_drain_keep", 7), ("power_drain_clear", 7),
                                     ("power_second_pop", 8), ("power_silent", 7)):
            with self.subTest(scenario=scenario):
                ppg, imu, events = self.replay(scenario)
                self.assertEqual([r[0] for r in ppg], list(range(len(ppg))))
                self.assertTrue(all(r[2:] == (70000 + r[0], 100000) for r in ppg))
                self.assertEqual([r[1] for r in imu], list(range(1000, imu[-1][1] + 1, 10)))
                warnings = self._warning_events(events)
                cause = "ppg_stream_inactive" if scenario == "power_silent" else "ppg_interrupt_config_lost"
                self.assertEqual(warnings.count(cause), 1)
                self.assertEqual(warnings.count("ppg_power_recovery"), 1)
                self.assertEqual([e["sample_seq"] for e in self._resync_events(events)], [resume_seq])
                self.assert_hr_reset(events, ppg[resume_seq][1])
                self.assertGreater(dict(events)["acquisition_stats"]["interrupt_wakeups"], 300)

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
