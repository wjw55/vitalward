"""Regression checks for the display-only localhost BP dashboard."""

from __future__ import annotations

import json
import shutil
import subprocess
import sys
import threading
import time
import unittest
from dataclasses import replace
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from live_bp_presentation import LiveBPPresentationEngine, PresentationSnapshot
from view_live_bp import ViewerContext
from view_live_bp_dashboard import (
    DashboardSessionController,
    create_app,
    discover_models,
)


def snapshot(**changes) -> PresentationSnapshot:
    base = PresentationSnapshot(
        mode="unavailable",
        sbp=None,
        dbp=None,
        age_s=None,
        sensor_timestamp_ms=None,
        status="Collecting clean PPG",
        current_status="Collecting clean PPG",
        reason="warming",
        current_reason="warming",
        source_status=None,
        buffer_s=10.0,
        target_s=85.0,
        accepted_windows=0,
        total_windows=0,
        clean_coverage_s=0.0,
        pulse_rate_bpm=None,
        motion="Still",
        intensity="Low",
        intensity_g=0.01,
        connection="Receiving",
        transport_connected=True,
        device="COM9",
        model_eligibility="Model pending",
        experimental_warning="",
        ppg_rate_hz=100.0,
        imu_rate_hz=100.0,
        ppg_i2c_errors=0,
        ppg_fifo_overflows=0,
        imu_i2c_errors=0,
        imu_fifo_overflows=0,
        ble_connected=None,
        ble_subscribed=None,
        ble_mtu=None,
        ble_dropped_records=None,
        ble_notify_errors=None,
        warnings=(),
        waveform_x_s=(-1.0, 0.0),
        waveform_ir=(-3.0, 3.0),
    )
    return replace(base, **changes)


@unittest.skipUnless(shutil.which("node"), "Node.js is required for the dashboard canvas regression tests")
class DashboardCanvasTests(unittest.TestCase):
    def run_canvas_case(self, case: str) -> None:
        result = subprocess.run(
            [shutil.which("node"), str(Path(__file__).with_name("test_dashboard_canvas.cjs")), case],
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_repeated_high_dpi_updates_keep_canvas_sizes_bounded(self):
        self.run_canvas_case("repeated")

    def test_width_and_pixel_ratio_changes_preserve_display_height(self):
        self.run_canvas_case("resize")

    def test_oversized_backing_buffer_does_not_become_display_height(self):
        self.run_canvas_case("oversized")

    def test_missing_or_invalid_pixel_ratio_uses_safe_default(self):
        self.run_canvas_case("ratio")

    def test_chart_markup_declares_independent_display_heights(self):
        self.run_canvas_case("markup")

    def test_acquisition_panel_distinguishes_timeout_from_missing_reports(self):
        self.run_canvas_case("acquisition")


class DashboardDiscoveryTests(unittest.TestCase):
    def test_model_discovery_filters_participant_and_reports_gate(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            for participant, eligible in (("P001", True), ("P002", False)):
                directory = root / "data" / "processed" / "bp" / "run1" / "single_subject" / participant
                directory.mkdir(parents=True)
                (directory / "model_manifest.json").write_text(
                    json.dumps(
                        {
                            "participant_id": participant,
                            "viewer_eligible": eligible,
                            "population_validated": False,
                            "calibration": {"label_group_id": "cal1", "sbp": 116, "dbp": 72},
                        }
                    ),
                    encoding="utf-8",
                )
            models = discover_models("P001", root)
            self.assertEqual(len(models), 1)
            self.assertTrue(models[0]["viewer_eligible"])
            self.assertEqual(models[0]["calibration_sbp"], 116)

    def test_invalid_participant_is_not_used_in_discovery(self):
        with self.assertRaisesRegex(ValueError, "letters"):
            discover_models("../P001")


class DashboardControllerTests(unittest.TestCase):
    def test_acquisition_rates_use_recent_deltas_and_reconnect_starts_over(self):
        engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0.0)
        clock = [0.0]
        controller = DashboardSessionController(clock=lambda: clock[0])

        def read(now, irq=None, timeout=None):
            clock[0] = now
            if irq is not None:
                engine.ingest(
                    f"# acquisition_stats interrupt_wakeups={irq} timeout_wakeups={timeout} "
                    "level_rechecks=4 coalesced_notifications=10", now,
                )
            result = engine.snapshot(now, "BLE", transport="ble", baud=115200)
            controller._publish("snapshot", result)
            return controller.state()["snapshot"]["acquisition"]

        self.assertEqual(read(0)["source"], "unavailable")
        self.assertEqual(read(1, 800, 20)["source"], "baseline")
        engine.ingest(b"# rtos_stats ppg_drops=1 imu_drops=0 status_drops=2 min_heap=300", 5)
        engine.ingest("# transport_stats usb_ready=1 usb_drops=3", 5)
        recent = read(6, 800, 270)
        self.assertEqual(recent["source"], "timeout")
        self.assertEqual((recent["interrupt_hz"], recent["timeout_hz"]), (0, 50))
        self.assertEqual((recent["usb_drops"], recent["ppg_drops"]), (3, 1))
        self.assertEqual(read(11, 1300, 270)["source"], "interrupt")
        self.assertEqual(read(16, 1790, 275)["source"], "mixed")
        self.assertEqual(read(21, 1790, 275)["source"], "no_wakeups")
        self.assertEqual(read(26, 1, 0)["source"], "reset")
        self.assertIsNone(read(26)["interrupt_hz"])
        self.assertEqual(read(31, 501, 0)["interrupt_hz"], 100)
        self.assertEqual(read(44)["source"], "stale")
        self.assertIsNone(read(44)["interrupt_wakeups"])
        self.assertEqual(read(45, 1901, 0)["source"], "baseline")
        self.assertEqual(read(45.01, 2401, 0)["source"], "baseline")
        engine.set_connected(False)
        self.assertEqual(read(46)["source"], "unavailable")
        engine.set_connected(True)
        self.assertEqual(read(50, 2901, 0)["source"], "baseline")

    def test_delayed_arrival_uses_device_clock_or_withholds_legacy_rates(self):
        for timestamped in (False, True):
            engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0)
            for received, n in ((8.9, 1), (10.0, 2)):
                engine.ingest(
                    f"# acquisition_stats interrupt_wakeups={500*n} timeout_wakeups={2*n} "
                    "level_rechecks=0 coalesced_notifications=0"
                    + (f" report_us={5_000_000*n}" if timestamped else ""), received,
                )
            health = engine.snapshot(10, "BLE", transport="ble", baud=115200).acquisition
            self.assertEqual(health.interrupt_wakeups, 1000)
            self.assertEqual(health.interrupt_hz, 100 if timestamped else None)
            self.assertEqual(health.timeout_hz, 0.4 if timestamped else None)

    def test_buffered_reports_cannot_revive_health_until_device_catches_up(self):
        engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0)
        now = 0
        controller = DashboardSessionController(clock=lambda: now)
        client = create_app(controller).test_client()

        def report(receipt, device):
            nonlocal now
            now = receipt
            engine.ingest(
                f"# acquisition_stats interrupt_wakeups={device*100} timeout_wakeups=0 "
                f"level_rechecks=0 coalesced_notifications=0 report_us={device*1_000_000}", now,
            )
            controller._publish("snapshot", engine.snapshot(now, "BLE", transport="ble", baud=115200))
            return client.get("/api/state").get_json()["snapshot"]["acquisition"]

        # Host and device clock origins differ by 100 seconds.
        report(105, 5)
        self.assertEqual(report(110, 10)["interrupt_hz"], 100)
        now = 134
        self.assertEqual(controller.state()["snapshot"]["acquisition"]["source"], "stale")
        report(135, 15)
        delayed = report(135.1, 20)
        self.assertEqual(delayed["source"], "stale")
        self.assertIsNone(delayed["interrupt_hz"])
        self.assertIsNone(delayed["interrupt_wakeups"])
        self.assertEqual(delayed["expires_in_ms"], {})
        partial = report(135.2, 25)
        self.assertEqual(partial["source"], "buffered")
        self.assertIsNone(partial["rate_clock"])
        self.assertLessEqual(partial["expires_in_ms"]["acquisition_stats"], 1801)
        engine.ingest("# rtos_stats ppg_drops=7 imu_drops=0 status_drops=0", now)
        report(135.3, 30)
        live = report(135.4, 35)
        self.assertEqual((live["rate_clock"], live["interrupt_hz"]), ("device", 100))
        self.assertIsNone(live["ppg_drops"])
        self.assertLessEqual(live["expires_in_ms"]["acquisition_stats"], 11600)
        now = 147
        self.assertEqual(controller.state()["snapshot"]["acquisition"]["source"], "stale")

        # Device restart and transport reconnection both need a new reference.
        self.assertEqual(report(150, 5)["source"], "reset")
        self.assertEqual(report(155, 10)["interrupt_hz"], 100)
        engine.set_connected(False)
        engine.set_connected(True)
        self.assertEqual(report(250, 20)["source"], "baseline")
        self.assertEqual(report(255, 25)["interrupt_hz"], 100)

    def test_legacy_rate_provenance_and_implausible_jump(self):
        engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0)

        def read(t, count):
            engine.ingest(
                f"# acquisition_stats interrupt_wakeups={count} timeout_wakeups=0 "
                "level_rechecks=0 coalesced_notifications=0", t,
            )
            return engine.acquisition.snapshot(t).dashboard_data(t)

        self.assertIsNone(read(10, 500)["rate_clock"])
        missed = read(15, 1500)
        self.assertEqual(missed["source"], "unreliable")
        self.assertEqual(missed["interrupt_wakeups"], 1500)
        self.assertIsNone(missed["interrupt_hz"])
        self.assertIsNone(missed["rate_clock"])
        live = read(20, 2000)
        self.assertEqual((live["rate_clock"], live["interrupt_hz"]), ("receipt", 100))
        self.assertIsNone(engine.acquisition.snapshot(20).dashboard_data(32)["rate_clock"])

    def test_stalled_worker_expires_cached_groups_without_changing_bp(self):
        engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0)
        for t in (5, 10):
            engine.ingest(f"# acquisition_stats interrupt_wakeups={100*t} timeout_wakeups=0 "
                          "level_rechecks=0 coalesced_notifications=0", t)
        engine.ingest("# rtos_stats ppg_drops=3 imu_drops=1 status_drops=0", 12)
        engine.ingest("# transport_stats usb_drops=2", 13)
        now = 14
        controller = DashboardSessionController(clock=lambda: now)
        cached = engine.snapshot(now, "COM9", transport="serial", baud=115200)
        controller._publish("snapshot", replace(cached, mode="current", sbp=120, dbp=78))
        first = controller.state()
        health = first["snapshot"]["acquisition"]
        self.assertEqual(health["interrupt_hz"], 100)
        self.assertEqual(health["expires_in_ms"]["acquisition_stats"], 8000)
        now = 22
        state = controller.wait_for_change(first["revision"], timeout=0)
        health = state["snapshot"]["acquisition"]
        self.assertEqual(health["source"], "stale")
        self.assertIsNone(health["interrupt_hz"])
        self.assertIsNone(health["interrupt_wakeups"])
        self.assertEqual(health["ppg_drops"], 3)
        now = 24
        health = controller.state()["snapshot"]["acquisition"]
        self.assertIsNone(health["ppg_drops"])
        self.assertEqual(health["usb_drops"], 2)
        now = 30
        final = controller.state()["snapshot"]
        self.assertIsNone(final["acquisition"]["usb_drops"])
        original = first["snapshot"]
        for key in original.keys() - {"acquisition"}:
            self.assertEqual(final[key], original[key], key)

    def test_incomplete_and_invalid_counters_cannot_refresh_health_or_change_bp(self):
        engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0.0)
        control = LiveBPPresentationEngine(engine.context, 0.0)
        for instance in (engine, control):
            instance.ingest("1,10,80000,90000", 1)
        line = ("# acquisition_stats interrupt_wakeups=500 timeout_wakeups=0 "
                "level_rechecks=0 coalesced_notifications=")
        engine.ingest(line + "0", 2)
        for invalid in ("", "-1", "nan", "1.5", "4294967296"):
            engine.ingest(line + invalid, 14)
        engine.ingest("# acquisition_stats interrupt_wakeups=999", 14)
        # The existing viewer refreshes connection age on any nonempty line.
        # Give the control identical transport activity without acquisition data.
        control.ingest("# heartbeat", 14)
        result = engine.snapshot(15, "COM9", transport="serial", baud=115200)
        self.assertEqual(result.acquisition.source, "stale")
        plain = control.snapshot(15, "COM9", transport="serial", baud=115200)
        self.assertEqual(replace(result, acquisition=plain.acquisition), plain)

    def test_ble_health_uses_the_shared_firmware_parser(self):
        engine = LiveBPPresentationEngine(ViewerContext("P001", 116, 72, {}), 0.0)
        engine.ingest(
            "# ble_stats connected=true subscribed=true mtu=247 dropped_records=0 notify_errors=0",
            1.0,
        )
        result = engine.snapshot(1.0, "BLE", transport="ble", baud=115200)
        self.assertEqual(result.ble_connected, "true")
        self.assertEqual(result.ble_mtu, 247)
        self.assertEqual(result.ble_dropped_records, 0)

    def test_history_contains_only_unique_current_estimates(self):
        controller = DashboardSessionController()
        current = snapshot(
            mode="current", sbp=121.0, dbp=77.0, sensor_timestamp_ms=85000,
            source_status="prediction_ready",
        )
        controller._publish("snapshot", current)
        controller._publish("snapshot", current)
        controller._publish("snapshot", replace(current, mode="held", age_s=4.0))
        state = controller.state()
        self.assertEqual(len(state["history"]), 1)
        self.assertEqual(state["history"][0]["sbp"], 121.0)
        controller.reset_history()
        self.assertEqual(controller.state()["history"], [])

    def test_disconnected_snapshot_reports_reconnecting(self):
        controller = DashboardSessionController()
        controller._publish("snapshot", snapshot(transport_connected=False))
        self.assertEqual(controller.state()["connection_state"], "reconnecting")

    def test_history_is_bounded(self):
        controller = DashboardSessionController()
        for index in range(505):
            controller._publish(
                "snapshot",
                snapshot(
                    mode="current", sbp=120.0, dbp=75.0,
                    sensor_timestamp_ms=index, source_status="prediction_ready",
                ),
            )
        state = controller.state()
        self.assertEqual(len(state["history"]), 500)
        self.assertEqual(state["history"][0]["sensor_timestamp_ms"], 5)

    def test_connect_owns_one_worker_and_disconnect_stops_it(self):
        entered = threading.Event()

        def worker(_args, _context, stop, publish):
            entered.set()
            publish("snapshot", snapshot())
            stop.wait(2.0)
            publish("stopped", None)

        controller = DashboardSessionController(worker=worker)
        context = ViewerContext("P001", 116, 72, {})
        payload = {
            "transport": "serial", "device": "COM9", "participant_id": "P001",
            "mode": "pending", "calibration_sbp": "116", "calibration_dbp": "72",
        }
        with patch("view_live_bp_dashboard.load_viewer_context", return_value=context):
            controller.connect(payload)
            self.assertTrue(entered.wait(1.0))
            with self.assertRaisesRegex(RuntimeError, "already active"):
                controller.connect(payload)
        controller.disconnect()
        self.assertEqual(controller.state()["connection_state"], "idle")

    def test_new_connection_clears_history(self):
        def worker(_args, _context, stop, publish):
            stop.wait(1.0)
            publish("stopped", None)

        controller = DashboardSessionController(worker=worker)
        controller._publish(
            "snapshot",
            snapshot(mode="current", sbp=120, dbp=75, sensor_timestamp_ms=1),
        )
        context = ViewerContext("P001", 116, 72, {})
        with patch("view_live_bp_dashboard.load_viewer_context", return_value=context):
            controller.connect(
                {
                    "transport": "serial", "device": "COM9", "participant_id": "P001",
                    "mode": "pending", "calibration_sbp": "116", "calibration_dbp": "72",
                }
            )
        self.assertEqual(controller.state()["history"], [])
        controller.disconnect()

    def test_incompatible_model_does_not_start_worker(self):
        called = []
        controller = DashboardSessionController(worker=lambda *_args: called.append(True))
        context = ViewerContext("P001", 0, 0, {}, model_error="wrong participant")
        with patch("view_live_bp_dashboard.load_viewer_context", return_value=context):
            with self.assertRaisesRegex(ValueError, "Model incompatible"):
                controller.connect(
                    {
                        "transport": "serial", "device": "COM9", "participant_id": "P001",
                        "mode": "model", "model_dir": "model",
                    }
                )
        self.assertEqual(called, [])


class DashboardApiTests(unittest.TestCase):
    def setUp(self):
        self.controller = DashboardSessionController()
        self.app = create_app(self.controller)
        self.client = self.app.test_client()

    def tearDown(self):
        self.controller.shutdown()

    def test_index_and_assets_are_bundled_locally(self):
        index = self.client.get("/")
        script = self.client.get("/assets/dashboard.js")
        self.assertEqual(index.status_code, 200)
        self.assertIn(b"Blood Pressure Dashboard", index.data)
        self.assertNotIn(b"https://", index.data)
        self.assertEqual(script.status_code, 200)
        index.close()
        script.close()

    def test_devices_and_models_endpoints(self):
        with patch(
            "view_live_bp_dashboard.discover_serial_devices",
            return_value=[{"name": "COM9", "address": "COM9", "description": "USB"}],
        ):
            response = self.client.get("/api/devices?transport=serial")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.get_json()["devices"][0]["address"], "COM9")
        self.assertEqual(self.client.get("/api/devices?transport=wifi").status_code, 400)

    def test_connect_rejects_malformed_requests(self):
        self.assertEqual(self.client.post("/api/connect", data="not json").status_code, 400)
        response = self.client.post(
            "/api/connect",
            json={
                "transport": "serial", "device": "COM9", "participant_id": "patient name",
                "mode": "pending", "calibration_sbp": 116, "calibration_dbp": 72,
            },
        )
        self.assertEqual(response.status_code, 400)
        self.assertIn("Participant ID", response.get_json()["error"])

    def test_state_and_history_reset(self):
        self.controller._publish(
            "snapshot",
            snapshot(mode="current", sbp=119, dbp=74, sensor_timestamp_ms=90000),
        )
        state = self.client.get("/api/state").get_json()
        self.assertEqual(state["snapshot"]["mode"], "current")
        self.assertEqual(len(state["history"]), 1)
        self.assertEqual(self.client.post("/api/history/reset").status_code, 200)
        self.assertEqual(self.client.get("/api/state").get_json()["history"], [])

    def test_sse_emits_complete_state(self):
        response = self.client.get("/api/events?after=-1", buffered=False)
        first = next(response.response).decode("utf-8")
        response.close()
        self.assertIn("event: state", first)
        self.assertIn('"connection_state": "idle"', first)


if __name__ == "__main__":
    unittest.main()
