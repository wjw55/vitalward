#include "processing.h"

#include <inttypes.h>
#include "live_hr.h"
#include "max30102.h"
#include "motion_status.h"
#include "telemetry.h"

static live_hr_state_t live_hr_state;
static motion_status_state_t motion_state;

void process_ppg(uint64_t sample_seq, int64_t timestamp_ms, uint32_t red, uint32_t ir, bool reset)
{
    if (reset) {
        live_hr_init(&live_hr_state);
    }
    bool finger_present = ir > MAX30102_FINGER_IR_THRESHOLD;
    telemetry_ppg_sample(sample_seq, timestamp_ms, red, ir);
    live_hr_report_t hr_report = {0};
    if (live_hr_process_sample(&live_hr_state, timestamp_ms, ir, finger_present, &hr_report)) {
        if (hr_report.status == LIVE_HR_STABLE) {
            uint32_t bpm_tenths = (uint32_t)((hr_report.bpm * 10.0f) + 0.5f);
            telemetry_printf("# hr timestamp_ms=%" PRId64 " bpm=%" PRIu32 ".%" PRIu32
                   " status=%s beats=%u\n",
                   hr_report.timestamp_ms,
                   bpm_tenths / 10,
                   bpm_tenths % 10,
                   live_hr_status_name(hr_report.status),
                   (unsigned)hr_report.beats);
        } else {
            telemetry_printf("# hr timestamp_ms=%" PRId64 " bpm=na status=%s beats=%u\n",
                   hr_report.timestamp_ms,
                   live_hr_status_name(hr_report.status),
                   (unsigned)hr_report.beats);
        }
    }
}

void process_imu(uint64_t imu_sample_seq, int64_t timestamp_ms, int16_t x, int16_t y, int16_t z, bool reset)
{
    if (reset) {
        motion_status_init(&motion_state);
    }
    telemetry_imu_sample(
        imu_sample_seq,
        timestamp_ms,
        x,
        y,
        z);
    motion_status_report_t motion_report = {0};
    if (motion_status_process_sample(
            &motion_state,
            timestamp_ms,
            x,
            y,
            z,
            &motion_report)) {
        uint32_t activity_mg =
            (uint32_t)((motion_report.activity_g * 1000.0f) + 0.5f);
        uint32_t threshold_mg =
            (uint32_t)((motion_report.moving_threshold_g * 1000.0f) + 0.5f);
        telemetry_printf("# motion timestamp_ms=%" PRId64
               " status=%s activity_g=%" PRIu32 ".%03" PRIu32
               " threshold_g=%" PRIu32 ".%03" PRIu32 "\n",
               motion_report.timestamp_ms,
               motion_status_name(motion_report.status),
               activity_mg / 1000,
               activity_mg % 1000,
               threshold_mg / 1000,
               threshold_mg % 1000);
    }
}
