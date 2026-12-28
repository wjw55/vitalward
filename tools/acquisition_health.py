"""Observe firmware counters without feeding them into BP decisions."""

from __future__ import annotations

from dataclasses import dataclass


# Firmware reports every five seconds. Allow one missed report plus jitter.
STALE_SECONDS = 12.0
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


class AcquisitionHealth:
    """Keep live state bounded. Only the trial collector retains a timeline."""

    def __init__(self, *, recording: bool = False):
        self.latest: dict[str, tuple[float, dict[str, int]]] = {}
        self.history = [] if recording else None
        self.source = "unavailable"
        self.rates = (None, None)

    def observe(self, kind: str, fields: dict, now: float) -> None:
        keys = COUNTERS.get(kind)
        if not keys:
            return
        # Never substitute zeros or combine partial reports.
        if any(type(fields.get(k)) is not int or not 0 <= fields[k] <= 0xFFFFFFFF
               for k in keys):
            return
        values = {k: fields[k] for k in keys}
        previous = self.latest.get(kind)
        self.latest[kind] = now, values
        if kind != "acquisition_stats":
            return

        self.source = "baseline"
        self.rates = (None, None)
        if previous is not None:
            then, old = previous
            elapsed = now - then
            if any(values[k] < old[k] for k in keys):
                # A reboot or wrap invalidates all deltas in this interval.
                self.source = "reset"
                self.latest.pop("rtos_stats", None)
                self.latest.pop("transport_stats", None)
            elif 1.0 <= elapsed <= STALE_SECONDS:
                # Receipt times approximate device time. Skip buffered bursts.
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
                "interrupt_hz": self.rates[0], "timeout_hz": self.rates[1],
            })

    def snapshot(self, now: float) -> AcquisitionSnapshot:
        fresh = {kind: values for kind, (when, values) in self.latest.items()
                 if 0 <= now - when <= STALE_SECONDS}
        fields = {k: v for values in fresh.values() for k, v in values.items()}
        if "acquisition_stats" not in fresh:
            source = "stale" if "acquisition_stats" in self.latest else "unavailable"
            return AcquisitionSnapshot(source, **fields)
        return AcquisitionSnapshot(self.source, *self.rates, **fields)

    def metadata(self) -> dict:
        # Latest values are cumulative device counters, not per-trial totals.
        result = {"firmware_acquisition_updates": self.history or []}
        for kind in COUNTERS:
            report = self.latest.get(kind)
            result["firmware_latest_" + kind] = report[1] if report else None
        return result
