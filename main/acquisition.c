#include "acquisition.h"

#include <inttypes.h>
#include "pipeline.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "adxl345.h"
#include "max30102.h"
#include "motion_status.h"
#include "ppg_clock.h"

_Static_assert(MAX30102_SAMPLE_PERIOD_US == PPG_CLOCK_PERIOD_US, "PPG clock period mismatch");

#define DEBUG_SIGNAL_QUALITY 0
#define SENSOR_POLL_DELAY_MS 10
#define ACQUISITION_STATS_PERIOD_MS 5000
#define SIGNAL_QUALITY_STATUS_PERIOD_MS 1000
#define SIGNAL_QUALITY_SATURATION_MARGIN 1000
#define TIMESTAMP_LAG_WARNING_STEP_US (5 * MAX30102_SAMPLE_PERIOD_US)
#define I2C_WARNING_THROTTLE_MS 1000
#define MOTION_STATUS_PERIOD_MS 1000

static acquisition_state_t state;
#if DEBUG_SIGNAL_QUALITY
static uint32_t ir_min = MAX30102_ADC_MAX_VALUE;
static uint32_t ir_max;
static uint32_t quality_sample_count;
#endif

static void print_i2c_warning_throttled(
    const char *event,
    esp_err_t result,
    int64_t now_us,
    int64_t *last_warning_time_us)
{
    if (*last_warning_time_us != 0 &&
        (now_us - *last_warning_time_us) < (I2C_WARNING_THROTTLE_MS * 1000)) {
        return;
    }

    pipeline_status("# warning event=%s error=%s i2c_errors=%" PRIu32 "\n",
           event,
           esp_err_to_name(result),
           max30102_get_i2c_error_count());
    *last_warning_time_us = now_us;
}

/* Attempt a PPG FIFO reset after a failed sample-data read. Hardware
 * consumption on the failed transaction is unknown, so queued samples are
 * discarded rather than re-read. Returns ESP_OK only when the reset
 * completed; the caller keeps ppg_reset_pending set otherwise. */
static esp_err_t ppg_attempt_fifo_reset(acquisition_state_t *s)
{
    esp_err_t result = max30102_reset_fifo();
    if (result == ESP_OK) {
        s->ppg_reset_pending = false;
        s->timestamp_initialized = false;
        s->latest_fifo_available = 0;
        s->next_timestamp_lag_warning_us = TIMESTAMP_LAG_WARNING_STEP_US;
    }
    return result;
}

static void drain_ppg(acquisition_state_t *s)
{
    uint8_t samples = 0;
    bool skip_fifo_drain = false;

    // Finish a pending reset from a failed sample-data read before trusting
    // any overflow or pointer state.
    if (s->ppg_reset_pending) {
        esp_err_t result = ppg_attempt_fifo_reset(s);
        pipeline_status("# warning event=ppg_fifo_reset_retry action=%s i2c_errors=%" PRIu32 "\n",
                        s->ppg_reset_pending ? "fifo_reset_failed" : "fifo_reset",
                        max30102_get_i2c_error_count());
        (void)result;
        return;
    }

    // A partial reset can clear the hardware overflow flag before the last
    // register write fails. Finish that reset before trusting any pointers.
    uint8_t overflow_count = s->pending_overflow;
    esp_err_t overflow_result = overflow_count ? ESP_OK : max30102_read_overflow_count(&overflow_count);
    if (overflow_result == ESP_OK) {
        if (overflow_count > 0) {
            skip_fifo_drain = true;
            pipeline_reset_ppg();
            s->timestamp_initialized = false;
            s->latest_fifo_available = 0;
            s->next_timestamp_lag_warning_us = TIMESTAMP_LAG_WARNING_STEP_US;

            esp_err_t reset_result = max30102_reset_fifo();
            s->pending_overflow = reset_result == ESP_OK ? 0 : overflow_count;
            if (reset_result == ESP_OK) {
                s->overflow_count_total += overflow_count;
                s->overflow_recovery_count++;
                s->timestamp_resync_count++;

                pipeline_status("# warning event=fifo_overflow count=%u total=%" PRIu32 "\n",
                       (unsigned)overflow_count,
                       s->overflow_count_total);
                pipeline_status("# warning event=fifo_overflow_recovery count=%" PRIu32
                       " total=%" PRIu32 " sample_seq=%" PRIu64
                       " action=fifo_reset timestamp_cursor=fresh\n",
                       s->overflow_recovery_count,
                       s->overflow_recovery_count,
                       s->sample_seq);
            } else {
                pipeline_status("# warning event=fifo_overflow_recovery_failed count=%u total=%" PRIu32
                       " sample_seq=%" PRIu64
                       " error=%s i2c_errors=%" PRIu32 "\n",
                       (unsigned)overflow_count,
                       s->overflow_count_total,
                       s->sample_seq,
                       esp_err_to_name(reset_result),
                       max30102_get_i2c_error_count());
            }
        }
    } else {
        skip_fifo_drain = true;
        print_i2c_warning_throttled(
            "overflow_counter_read_failed",
            overflow_result,
            esp_timer_get_time(),
            &s->last_overflow_counter_warning_time_us);
    }

    if (!skip_fifo_drain) {
        esp_err_t samples_result = max30102_get_available_samples(&samples);
        if (samples_result == ESP_OK) {
            s->latest_fifo_available = samples;
        } else {
            print_i2c_warning_throttled(
                "fifo_pointer_read_failed",
                samples_result,
                esp_timer_get_time(),
                &s->last_fifo_pointer_warning_time_us);
        }
    }

    if (samples > 0 && !s->timestamp_initialized) {
        /* Timestamp the oldest queued sample, not the instant it is read.
         * FIFO depth was just observed; no serial output intervenes. */
        s->next_sample_timestamp_us = ppg_clock_oldest_us(esp_timer_get_time(), samples);
        if (s->sample_seq == 0) {
            s->acquisition_start_time_us = s->next_sample_timestamp_us;
            s->last_stats_time_us = s->acquisition_start_time_us;
        }
        s->timestamp_initialized = true;
        s->next_timestamp_lag_warning_us = TIMESTAMP_LAG_WARNING_STEP_US;
        pipeline_status("# timestamp_sync event=%s sample_seq=%" PRIu64
               " timestamp_us=%" PRId64 "\n",
               (s->sample_seq == 0) ? "initial" : "resync_after_overflow",
               s->sample_seq, s->next_sample_timestamp_us);
    } else if (samples > 0 && s->timestamp_initialized) {
        int64_t read_time_us = esp_timer_get_time();
        int64_t expected_latest_timestamp_us =
            s->next_sample_timestamp_us + ((int64_t)(samples - 1) * MAX30102_SAMPLE_PERIOD_US);
        int64_t lag_us = read_time_us - expected_latest_timestamp_us;

        if (lag_us > s->next_timestamp_lag_warning_us) {
            s->timestamp_lag_warning_count++;
            pipeline_status("# warning event=timestamp_lag sample_seq=%" PRIu64
                   " lag_us=%" PRId64 " expected_latest_us=%" PRId64
                   " read_time_us=%" PRId64 " next_sample_us=%" PRId64
                   " count=%" PRIu32 "\n",
                   s->sample_seq,
                   lag_us,
                   expected_latest_timestamp_us,
                   read_time_us,
                   s->next_sample_timestamp_us,
                   s->timestamp_lag_warning_count);

            s->next_timestamp_lag_warning_us =
                (lag_us / TIMESTAMP_LAG_WARNING_STEP_US + 1) * TIMESTAMP_LAG_WARNING_STEP_US;
        }
        // Use the time saved before warnings or data reads.
        ppg_clock_observation_t clock = ppg_clock_observe(
            s->next_sample_timestamp_us, s->last_emitted_timestamp_us, read_time_us, samples);
        s->ppg_clock_last_phase_error_us = clock.phase_error_us;
        if (clock.rejected) {
            s->ppg_clock_rejected_observations++;
            if (s->last_ppg_clock_warning_us == 0 || read_time_us - s->last_ppg_clock_warning_us >= 1000000) {
                pipeline_status("# warning event=ppg_clock_observation_rejected phase_error_us=%" PRId64
                       " count=%" PRIu32 "\n", clock.phase_error_us, s->ppg_clock_rejected_observations);
                s->last_ppg_clock_warning_us = read_time_us;
            }
        } else {
            s->next_sample_timestamp_us = clock.next_us;
            if (clock.adjustment_us != 0) {
                s->ppg_clock_adjustments++;
                s->ppg_clock_adjustment_us += clock.adjustment_us;
            }
        }
    }

    while (samples > 0) {
        uint32_t red = 0;
        uint32_t ir = 0;

        if (max30102_read_fifo_sample(&red, &ir) == ESP_OK) {

#if DEBUG_SIGNAL_QUALITY
            if (ir < ir_min) {
                ir_min = ir;
            }
            if (ir > ir_max) {
                ir_max = ir;
            }
            quality_sample_count++;
#endif

            int64_t timestamp_us = s->next_sample_timestamp_us;
            if (s->last_emitted_timestamp_us >= 0 &&
                timestamp_us < (s->last_emitted_timestamp_us + PPG_CLOCK_MIN_SPACING_US)) {
                timestamp_us = s->last_emitted_timestamp_us + PPG_CLOCK_MIN_SPACING_US;
                s->next_sample_timestamp_us = timestamp_us;
                s->timestamp_correction_count++;
                pipeline_status("# warning event=timestamp_correction sample_seq=%" PRIu64
                       " corrected_timestamp_us=%" PRId64 " count=%" PRIu32 "\n",
                       s->sample_seq,
                       timestamp_us,
                       s->timestamp_correction_count);
            }

            int64_t timestamp_ms = timestamp_us / 1000;
            pipeline_ppg(s->sample_seq, timestamp_ms, red, ir);
            s->last_emitted_timestamp_us = timestamp_us;
            s->next_sample_timestamp_us = timestamp_us + MAX30102_SAMPLE_PERIOD_US;
            s->sample_seq++;
        } else {
            pipeline_status("# warning event=fifo_read_failed i2c_errors=%" PRIu32 "\n",
                   max30102_get_i2c_error_count());
            // How much of the sample the failed transaction consumed is
            // unknown, so do not publish it or any remaining queued samples.
            // Mark the discontinuity now; the sticky pipeline reset flag
            // survives a full message buffer until a resumed sample posts.
            pipeline_reset_ppg();
            s->timestamp_initialized = false;
            s->latest_fifo_available = 0;
            s->ppg_reset_pending = true;
            esp_err_t reset_result = ppg_attempt_fifo_reset(s);
            pipeline_status("# warning event=ppg_fifo_read_recovery action=%s i2c_errors=%" PRIu32 "\n",
                            s->ppg_reset_pending ? "fifo_reset_failed" : "fifo_reset",
                            max30102_get_i2c_error_count());
            (void)reset_result;
            break;
        }

        samples--;
    }
}

static void drain_imu(acquisition_state_t *s)
{
    // A failed second write leaves the ADXL in bypass with an empty FIFO.
    if (s->imu_reset_pending) {
        esp_err_t result = adxl345_reset_fifo();
        s->imu_reset_pending = result != ESP_OK;
        pipeline_status("# warning event=imu_fifo_reset_retry action=%s i2c_errors=%" PRIu32 "\n",
                        s->imu_reset_pending ? "fifo_reset_failed" : "fifo_reset",
                        adxl345_get_i2c_error_count());
        return;
    }
    uint8_t imu_entries = 0;
    esp_err_t imu_entries_result = adxl345_get_fifo_entries(&imu_entries);
    if (imu_entries_result != ESP_OK) {
        pipeline_status("# warning event=imu_fifo_status_failed error=%s i2c_errors=%" PRIu32 "\n",
               esp_err_to_name(imu_entries_result),
               adxl345_get_i2c_error_count());
    } else if (imu_entries >= 32) {
        // A full stream FIFO means older motion samples may already have been overwritten.
        pipeline_reset_imu();
        s->imu_fifo_overflow_count++;
        s->imu_timestamp_resync_count++;
        s->imu_timestamp_initialized = false;
        s->latest_imu_fifo_entries = 0;
        esp_err_t reset_result = adxl345_reset_fifo();
        s->imu_reset_pending = reset_result != ESP_OK;
        pipeline_status("# warning event=imu_fifo_overflow count=%" PRIu32
               " sample_seq=%" PRIu64 " action=%s\n",
               s->imu_fifo_overflow_count,
               s->imu_sample_seq,
               (reset_result == ESP_OK) ? "fifo_reset" : "fifo_reset_failed");
    } else {
        s->latest_imu_fifo_entries = imu_entries;
        if (imu_entries > 0) {
            int64_t read_time_us = esp_timer_get_time();
            int64_t observed_oldest_timestamp_us =
                read_time_us - ((int64_t)(imu_entries - 1) * ADXL345_SAMPLE_PERIOD_US);
            if (!s->imu_timestamp_initialized) {
                s->next_imu_sample_timestamp_us = observed_oldest_timestamp_us;
                s->imu_timestamp_initialized = true;
                pipeline_status("# imu_timestamp_sync event=%s sample_seq=%" PRIu64
                       " timestamp_us=%" PRId64 "\n",
                       (s->imu_sample_seq == 0) ? "initial" : "resync_after_overflow",
                       s->imu_sample_seq,
                       s->next_imu_sample_timestamp_us);
            } else {
                // Track the ADXL345's real sample clock against esp_timer. Its nominal
                // 100 Hz oscillator can differ enough to drift by seconds over a trial.
                int64_t phase_error_us = observed_oldest_timestamp_us - s->next_imu_sample_timestamp_us;
                int64_t adjustment_us = phase_error_us / 8;
                if (adjustment_us > 1000) {
                    adjustment_us = 1000;
                } else if (adjustment_us < -1000) {
                    adjustment_us = -1000;
                }
                if (adjustment_us != 0) {
                    s->next_imu_sample_timestamp_us += adjustment_us;
                    s->imu_clock_adjustment_count++;
                    s->imu_clock_adjustment_total_us += adjustment_us;
                }
            }
        }

        while (imu_entries > 0) {
            int16_t x = 0;
            int16_t y = 0;
            int16_t z = 0;
            esp_err_t imu_read_result = adxl345_read_fifo_sample(&x, &y, &z);
            if (imu_read_result != ESP_OK) {
                pipeline_status("# warning event=imu_fifo_read_failed error=%s i2c_errors=%" PRIu32 "\n",
                       esp_err_to_name(imu_read_result),
                       adxl345_get_i2c_error_count());
                // Consumption by the failed transaction is unknown, so do
                // not publish it or any remaining queued samples. The
                // sticky reset flag survives a full message buffer until a
                // resumed sample posts; a failed reset stays pending and is
                // retried at the top of the next drain.
                pipeline_reset_imu();
                s->imu_timestamp_initialized = false;
                s->latest_imu_fifo_entries = 0;
                s->imu_reset_pending = true;
                esp_err_t reset_result = adxl345_reset_fifo();
                s->imu_reset_pending = reset_result != ESP_OK;
                pipeline_status("# warning event=imu_fifo_read_recovery action=%s i2c_errors=%" PRIu32 "\n",
                               s->imu_reset_pending ? "fifo_reset_failed" : "fifo_reset",
                               adxl345_get_i2c_error_count());
                break;
            }

            int64_t timestamp_us = s->next_imu_sample_timestamp_us;
            if (s->last_emitted_imu_timestamp_us >= 0 && timestamp_us <= s->last_emitted_imu_timestamp_us) {
                timestamp_us = s->last_emitted_imu_timestamp_us + 1;
                s->next_imu_sample_timestamp_us = timestamp_us;
                s->imu_timestamp_correction_count++;
            }

            pipeline_imu(
                s->imu_sample_seq,
                timestamp_us / 1000,
                x,
                y,
                z);
            s->last_emitted_imu_timestamp_us = timestamp_us;
            s->next_imu_sample_timestamp_us = timestamp_us + ADXL345_SAMPLE_PERIOD_US;
            s->imu_sample_seq++;
            imu_entries--;
        }
    }
}

static void report_health(acquisition_state_t *s, int64_t now)
{
    s->stats_now_us = now;
    s->ppg_errors = max30102_get_i2c_error_count();
    s->imu_errors = adxl345_get_i2c_error_count();
    s->stack_free = uxTaskGetStackHighWaterMark(NULL);
    pipeline_health(s);
    s->last_stats_sample_seq = s->sample_seq;
    s->last_stats_imu_sample_seq = s->imu_sample_seq;
    s->last_stats_time_us = now;
}

static void acquisition_task(void *arg)
{
    acquisition_state_t *s = arg;
    s->last_stats_time_us = esp_timer_get_time();
    s->last_emitted_timestamp_us = -1;
    s->last_emitted_imu_timestamp_us = -1;
    s->next_timestamp_lag_warning_us = TIMESTAMP_LAG_WARNING_STEP_US;
    int64_t previous_start = 0;
    int64_t next_imu_unavailable_status_ms =
        (esp_timer_get_time() / 1000) + MOTION_STATUS_PERIOD_MS;
#if DEBUG_SIGNAL_QUALITY
    int64_t next_quality_status_ms = (esp_timer_get_time() / 1000) + SIGNAL_QUALITY_STATUS_PERIOD_MS;
#endif

    const TickType_t delay = pdMS_TO_TICKS(SENSOR_POLL_DELAY_MS);
    while (true) {
        int64_t start = esp_timer_get_time();
        if (previous_start && start - previous_start > s->max_poll_gap_us) {
            s->max_poll_gap_us = start - previous_start;
        }
        previous_start = start;
        drain_ppg(s);
        if (s->imu_enabled) {
            drain_imu(s);
        } else {
            int64_t now_ms = esp_timer_get_time() / 1000;
            if (now_ms >= next_imu_unavailable_status_ms) {
                pipeline_status("# motion timestamp_ms=%" PRId64
                       " status=%s activity_g=na threshold_g=na\n",
                       now_ms,
                       motion_status_name(MOTION_STATUS_IMU_UNAVAILABLE));
                next_imu_unavailable_status_ms = now_ms + MOTION_STATUS_PERIOD_MS;
            }
        }

#if DEBUG_SIGNAL_QUALITY
        int64_t quality_now_ms = esp_timer_get_time() / 1000;
        if (quality_now_ms >= next_quality_status_ms) {
            uint32_t ir_range = (quality_sample_count > 0) ? (ir_max - ir_min) : 0;
            const char *status = "usable";

            if (quality_sample_count == 0) {
                status = "no_samples";
            } else if (ir_max >= (MAX30102_ADC_MAX_VALUE - SIGNAL_QUALITY_SATURATION_MARGIN)) {
                status = "saturated";
            } else if (ir_max < MAX30102_FINGER_IR_THRESHOLD) {
                status = "low";
            }

            pipeline_status("# signal_quality,timestamp_ms=%" PRId64 ",ir_min=%" PRIu32
                   ",ir_max=%" PRIu32 ",ir_range=%" PRIu32 ",samples=%" PRIu32
                   ",status=%s\n",
                   quality_now_ms, ir_min, ir_max, ir_range, quality_sample_count, status);

            ir_min = MAX30102_ADC_MAX_VALUE;
            ir_max = 0;
            quality_sample_count = 0;
            next_quality_status_ms = quality_now_ms + SIGNAL_QUALITY_STATUS_PERIOD_MS;
        }
#endif

        int64_t end = esp_timer_get_time();
        if (end - start > s->max_service_us) {
            s->max_service_us = end - start;
        }
        if (end - s->last_stats_time_us >= ACQUISITION_STATS_PERIOD_MS * 1000) {
            report_health(s, end);
        }
        vTaskDelay(delay ? delay : 1);
    }
}

bool acquisition_start(bool imu_enabled)
{
    state.imu_enabled = imu_enabled;
    return xTaskCreate(acquisition_task, "acquisition", 6144, &state,
                       tskIDLE_PRIORITY + 4, NULL) == pdPASS;
}
