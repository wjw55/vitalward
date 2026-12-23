#pragma once

#include <stdbool.h>
#include <stdint.h>

// Only acquisition mutates this state. The worker receives a copy every 5 s.
typedef struct {
    uint64_t sample_seq;
    uint64_t last_stats_sample_seq;
    uint32_t overflow_count_total;
    uint32_t overflow_recovery_count;
    uint32_t timestamp_resync_count;
    uint32_t timestamp_correction_count;
    uint32_t timestamp_lag_warning_count;
    uint32_t ppg_clock_adjustments;
    int64_t ppg_clock_adjustment_us;
    int64_t ppg_clock_last_phase_error_us;
    uint32_t ppg_clock_rejected_observations;
    int64_t last_ppg_clock_warning_us;
    uint8_t latest_fifo_available;
    int64_t ppg_empty_since_us;
    uint8_t pending_overflow;
    bool ppg_reset_pending;
    bool timestamp_initialized;
    int64_t acquisition_start_time_us;
    int64_t next_sample_timestamp_us;
    int64_t last_emitted_timestamp_us;
    int64_t last_stats_time_us;
    int64_t last_fifo_pointer_warning_time_us;
    int64_t last_overflow_counter_warning_time_us;
    int64_t next_timestamp_lag_warning_us;
    uint64_t imu_sample_seq;
    uint64_t last_stats_imu_sample_seq;
    uint32_t imu_fifo_overflow_count;
    uint32_t imu_timestamp_resync_count;
    uint32_t imu_timestamp_correction_count;
    uint32_t imu_clock_adjustment_count;
    int64_t imu_clock_adjustment_total_us;
    uint8_t latest_imu_fifo_entries;
    bool imu_reset_pending;
    bool imu_timestamp_initialized;
    int64_t next_imu_sample_timestamp_us;
    int64_t last_emitted_imu_timestamp_us;
    bool imu_enabled;
    uint32_t ppg_errors;
    uint32_t imu_errors;
    int64_t stats_now_us;
    uint32_t interrupt_wakeups;
    uint32_t timeout_wakeups;
    uint32_t level_rechecks;
    uint32_t coalesced_notifications;
    int64_t max_poll_gap_us;
    int64_t max_service_us;
    uint32_t stack_free;
} acquisition_state_t;

void acquisition_run(bool imu_enabled);
