#include "diagnostics.h"

#include <inttypes.h>
#include "telemetry.h"

void diagnostics_report(const acquisition_state_t *s)
{
    int64_t elapsed_us = s->stats_now_us - s->last_stats_time_us;
    uint64_t samples_since_last_status = s->sample_seq - s->last_stats_sample_seq;
    uint64_t rate_tenths_hz =
        (elapsed_us > 0) ? ((samples_since_last_status * 10000000ULL) / (uint64_t)elapsed_us) : 0;
    int64_t total_elapsed_us = s->stats_now_us - s->acquisition_start_time_us;
    uint64_t effective_rate_tenths_hz =
        (s->acquisition_start_time_us > 0 && total_elapsed_us > 0)
            ? ((s->sample_seq * 10000000ULL) / (uint64_t)total_elapsed_us)
            : 0;

    telemetry_printf("# stats samples=%" PRIu64 " captured_samples=%" PRIu64
           " rate_hz=%" PRIu64 ".%" PRIu64
           " effective_rate_hz=%" PRIu64 ".%" PRIu64
           " fifo_avail=%u ovf=%" PRIu32 " i2c_errors=%" PRIu32
           " timestamp_resyncs=%" PRIu32 " timestamp_corrections=%" PRIu32
           " timestamp_lag_warnings=%" PRIu32
           " overflow_recoveries=%" PRIu32
           " clock_adjustments=%" PRIu32 " clock_adjustment_us=%" PRId64
           " clock_phase_error_us=%" PRId64 " clock_rejected_observations=%" PRIu32 "\n",
           s->sample_seq,
           s->sample_seq,
           rate_tenths_hz / 10,
           rate_tenths_hz % 10,
           effective_rate_tenths_hz / 10,
           effective_rate_tenths_hz % 10,
           (unsigned)s->latest_fifo_available,
           s->overflow_count_total,
           s->ppg_errors,
           s->timestamp_resync_count,
           s->timestamp_correction_count,
           s->timestamp_lag_warning_count,
           s->overflow_recovery_count,
           s->ppg_clock_adjustments, s->ppg_clock_adjustment_us,
           s->ppg_clock_last_phase_error_us, s->ppg_clock_rejected_observations);

    if (s->imu_enabled) {
        uint64_t imu_samples_since_last_status = s->imu_sample_seq - s->last_stats_imu_sample_seq;
        uint64_t imu_rate_tenths_hz =
            (elapsed_us > 0) ? ((imu_samples_since_last_status * 10000000ULL) / (uint64_t)elapsed_us) : 0;
        uint64_t imu_effective_rate_tenths_hz =
            (s->acquisition_start_time_us > 0 && total_elapsed_us > 0)
                ? ((s->imu_sample_seq * 10000000ULL) / (uint64_t)total_elapsed_us)
                : 0;
        telemetry_printf("# imu_stats samples=%" PRIu64
               " rate_hz=%" PRIu64 ".%" PRIu64
               " effective_rate_hz=%" PRIu64 ".%" PRIu64
               " fifo_entries=%u fifo_overflows=%" PRIu32
               " i2c_errors=%" PRIu32
               " timestamp_resyncs=%" PRIu32
               " timestamp_corrections=%" PRIu32
               " clock_adjustments=%" PRIu32
               " clock_adjustment_us=%" PRId64 "\n",
               s->imu_sample_seq,
               imu_rate_tenths_hz / 10,
               imu_rate_tenths_hz % 10,
               imu_effective_rate_tenths_hz / 10,
               imu_effective_rate_tenths_hz % 10,
               (unsigned)s->latest_imu_fifo_entries,
               s->imu_fifo_overflow_count,
               s->imu_errors,
               s->imu_timestamp_resync_count,
               s->imu_timestamp_correction_count,
               s->imu_clock_adjustment_count,
               s->imu_clock_adjustment_total_us);
    }
    telemetry_printf("# acquisition_stats interrupt_wakeups=%" PRIu32
                     " timeout_wakeups=%" PRIu32 " level_rechecks=%" PRIu32
                     " coalesced_notifications=%" PRIu32 " report_us=%" PRId64 "\n",
                     s->interrupt_wakeups, s->timeout_wakeups, s->level_rechecks,
                     s->coalesced_notifications, s->stats_now_us);
    telemetry_print_ble_stats();
}
