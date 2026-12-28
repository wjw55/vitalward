"""Observe firmware counters without feeding them into BP decisions."""

from __future__ import annotations

from dataclasses import asdict, dataclass


# Firmware reports every five seconds. Allow one missed report plus jitter.
STALE_SECONDS = 12.0
# Legacy firmware has no device clock in the report. Only estimate rates
# for a single five-second period with at most 10% arrival jitter.
REPORT_SECONDS = 5.0
MAX_JITTER_SECONDS = 0.5
# The legacy 100 Hz setup cannot reliably attribute a larger jump to
# one report. Allow 10% headroom and retain the counters without a rate.
LEGACY_MAX_WAKEUPS = 550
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
    rate_clock: str | None = None

    def dashboard_data(self, now: float) -> dict:
        """Use the original freshness deadline even in a cached snapshot."""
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
                data.update(source="stale", interrupt_hz=None, timeout_hz=None, rate_clock=None)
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
        self._min_offset_s: float | None = None
        self._delay_s: float | None = None
        self._buffered_groups: set[str] = set()
        self.source = "unavailable"
        self.rates = (None, None)
        self.rate_clock = None

    def _update_delay(self, now: float, stamp: int | None) -> None:
        # The two monotonic clocks have unrelated origins. The smallest
        # observed offset is the least delayed path seen during this boot.
        # Keep it across gaps and counter wraps, including while draining a
        # backlog. A device clock restart or a new connection starts over.
        if stamp is None:
            self._delay_s = None
            return
        offset = now - stamp / 1_000_000
        clock_restarted = self.report_us is not None and stamp < self.report_us
        if self._min_offset_s is None or clock_restarted:
            self._min_offset_s = offset
        else:
            self._min_offset_s = min(self._min_offset_s, offset)
        self._delay_s = max(0.0, offset - self._min_offset_s)

    @property
    def buffered(self) -> bool:
        return self._delay_s is not None and self._delay_s > MAX_JITTER_SECONDS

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
            # USB and RTOS diagnostics follow the wakeup report in each batch.
            # Do not reveal a delayed total when the next wakeup catches up.
            if self.buffered:
                self._buffered_groups.add(kind)
            else:
                self._buffered_groups.discard(kind)
            self._record_drops(kind, now, values, previous)
            return

        self._update_delay(now, stamp)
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
                if self.rate_clock == "receipt" and irq + timeout > LEGACY_MAX_WAKEUPS:
                    self.rate_clock = None
                    self.source = "unreliable"
                else:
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
                "estimated_delay_s": round(self._delay_s, 3) if self._delay_s is not None else None,
                "buffered": self.buffered if stamp is not None else None,
                "interrupt_hz": self.rates[0], "timeout_hz": self.rates[1],
            })

    def snapshot(self, now: float) -> AcquisitionSnapshot:
        if self.buffered:
            # Keep historical observations in the trial, never as live rates.
            measured_at = self.latest["acquisition_stats"][0] - self._delay_s
            if not 0 <= now - measured_at < STALE_SECONDS:
                return AcquisitionSnapshot("stale")
            return AcquisitionSnapshot(
                "buffered", reported_at=(("acquisition_stats", measured_at),)
            )
        times = {}
        fields = {}
        for kind, (received, values) in self.latest.items():
            when = received - (self._delay_s or 0.0) if kind == "acquisition_stats" else received
            if kind in self._buffered_groups or not 0 <= now - when < STALE_SECONDS:
                continue
            times[kind] = when
            fields.update(values)
        fields["reported_at"] = tuple(times.items())
        if "acquisition_stats" not in times:
            source = "stale" if "acquisition_stats" in self.latest else "unavailable"
            return AcquisitionSnapshot(source, **fields)
        return AcquisitionSnapshot(self.source, *self.rates, rate_clock=self.rate_clock, **fields)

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
        wake = self.latest.get("acquisition_stats")
        result["firmware_estimated_acquisition_age_s"] = (
            round(end_s - wake[0] + self._delay_s, 3)
            if wake and end_s is not None and self._delay_s is not None else None
        )
        return result
