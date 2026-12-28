"""Observe firmware counters without feeding them into BP decisions."""

from __future__ import annotations

from dataclasses import asdict, dataclass


# Firmware reports every five seconds. Allow one missed report plus jitter.
STALE_SECONDS = 12.0
# Legacy firmware has no device clock in the report. Only estimate rates
# for a single five-second period with at most 10% arrival jitter.
REPORT_SECONDS = 5.0
MAX_JITTER_SECONDS = 0.5
COUNTERS = {
    "acquisition_stats": ("interrupt_wakeups", "timeout_wakeups",
                          "level_rechecks", "coalesced_notifications"),
    "rtos_stats": ("ppg_drops", "imu_drops", "status_drops"),
    "transport_stats": ("usb_drops",),
}


@dataclass(frozen=True)
class AcquisitionSnapshot:
    source: str = "unavailable"
    interrupt_hz: float | None = None
    timeout_hz: float | None = None
    interrupt_wakeups: int | None = None
    timeout_wakeups: int | None = None
    level_rechecks: int | None = None
    coalesced_notifications: int | None = None
    ppg_drops: int | None = None
    imu_drops: int | None = None
    status_drops: int | None = None
    usb_drops: int | None = None
    reported_at: tuple[tuple[str, float], ...] = ()

    def dashboard_data(self, now: float) -> dict:
        """Expire each group against its original receipt, even in a cached snapshot."""
        data = asdict(self)
        remaining = {}
        for kind, received in data.pop("reported_at"):
            age = now - received
            if 0 <= age < STALE_SECONDS:
                remaining[kind] = int((STALE_SECONDS - age) * 1000)
                continue
            for key in COUNTERS[kind]:
                data[key] = None
            if kind == "acquisition_stats":
                data.update(source="stale", interrupt_hz=None, timeout_hz=None)
        data["expires_in_ms"] = remaining
        return data


class AcquisitionHealth:
    """Keep live state bounded. Only the trial collector retains a timeline."""

    def __init__(self, *, recording: bool = False):
        self.latest: dict[str, tuple[float, dict[str, int]]] = {}
        self.history = [] if recording else None
        self.drop_history = [] if recording else None
        self.observed_drops = {}
        self.report_us = None
        self.source = "unavailable"
        self.rates = (None, None)
        self.rate_clock = None

    def _record_drops(self, kind, now, values, previous):
        if self.drop_history is None:
            return
        # Only differences between comparable reports belong to the trial.
        reason = "baseline"
        delta = None
        if previous is not None:
            then, old = previous
            if any(values[k] < old[k] for k in values):
                reason = "counter_reset"
            elif not 0 < now - then <= STALE_SECONDS:
                reason = "gap"
            else:
                reason = None
                delta = {k: values[k] - old[k] for k in values}
                for k, n in delta.items():
                    self.observed_drops[k] = self.observed_drops.get(k, 0) + n
        self.drop_history.append({
            "elapsed_s": round(now, 3), "kind": kind, "counters": values,
            "delta": delta, "unknown_interval": reason,
        })

    def observe(self, kind: str, fields: dict, now: float) -> None:
        keys = COUNTERS.get(kind)
        if not keys:
            return
        # Never substitute zeros or combine partial reports.
        if any(type(fields.get(k)) is not int or not 0 <= fields[k] <= 0xFFFFFFFF
               for k in keys):
            return
        values = {k: fields[k] for k in keys}
        stamp = fields.get("report_us")
        if kind == "acquisition_stats" and "report_us" in fields:
            if type(stamp) is not int or not 0 <= stamp < 2**63:
                return
        previous = self.latest.get(kind)
        self.latest[kind] = now, values
        if kind != "acquisition_stats":
            self._record_drops(kind, now, values, previous)
            return

        prior_stamp, self.report_us = self.report_us, stamp
        self.source = "baseline"
        self.rates = (None, None)
        self.rate_clock = None
        if previous is not None:
            then, old = previous
            elapsed = now - then
            device_interval = None
            if stamp is not None and prior_stamp is not None:
                device_interval = (stamp - prior_stamp) / 1_000_000
            if (any(values[k] < old[k] for k in keys)
                    or (device_interval is not None and device_interval < 0)):
                # A reboot or wrap invalidates all deltas in this interval.
                self.source = "reset"
                self.latest.pop("rtos_stats", None)
                self.latest.pop("transport_stats", None)
            elif 0 <= elapsed <= STALE_SECONDS:
                if device_interval is not None and REPORT_SECONDS <= device_interval <= STALE_SECONDS:
                    elapsed = device_interval
                    self.rate_clock = "device"
                elif (stamp is None and prior_stamp is None
                      and abs(elapsed - REPORT_SECONDS) <= MAX_JITTER_SECONDS):
                    self.rate_clock = "receipt"
            if self.rate_clock:
                irq = values["interrupt_wakeups"] - old["interrupt_wakeups"]
                timeout = values["timeout_wakeups"] - old["timeout_wakeups"]
                self.rates = (irq / elapsed, timeout / elapsed)
                if irq and timeout:
                    self.source = "mixed"
                elif irq:
                    self.source = "interrupt"
                elif timeout:
                    self.source = "timeout"
                else:
                    self.source = "no_wakeups"

        if self.history is not None:
            self.history.append({
                "elapsed_s": round(now, 3), **values, "source": self.source,
                "report_us": stamp, "rate_clock": self.rate_clock,
                "interrupt_hz": self.rates[0], "timeout_hz": self.rates[1],
            })

    def snapshot(self, now: float) -> AcquisitionSnapshot:
        fresh = {kind: values for kind, (when, values) in self.latest.items()
                 if 0 <= now - when < STALE_SECONDS}
        fields = {k: v for values in fresh.values() for k, v in values.items()}
        fields["reported_at"] = tuple((kind, self.latest[kind][0]) for kind in fresh)
        if "acquisition_stats" not in fresh:
            source = "stale" if "acquisition_stats" in self.latest else "unavailable"
            return AcquisitionSnapshot(source, **fields)
        return AcquisitionSnapshot(self.source, *self.rates, **fields)

    def metadata(self, end_s: float | None = None) -> dict:
        # Latest values are cumulative device counters, not per-trial totals.
        result = {
            "firmware_acquisition_updates": self.history or [],
            "firmware_drop_updates": self.drop_history or [],
            "firmware_observed_drops": {
                k: self.observed_drops.get(k)
                for kind in ("rtos_stats", "transport_stats") for k in COUNTERS[kind]
            },
            "firmware_report_age_s": {},
        }
        for kind in COUNTERS:
            report = self.latest.get(kind)
            result["firmware_latest_" + kind] = report[1] if report else None
            result["firmware_report_age_s"][kind] = (
                round(end_s - report[0], 3) if report and end_s is not None else None
            )
        return result
