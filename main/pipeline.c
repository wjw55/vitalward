#include "pipeline.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include "diagnostics.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/task.h"
#include "processing.h"
#include "telemetry.h"

#define BUFFER_BYTES 8192
#define STATUS_RESERVE_BYTES 1024

typedef struct {
    uint32_t ppg_drops;
    uint32_t imu_drops;
    uint32_t status_drops;
    size_t min_free;
} pressure_t;

typedef enum { PPG, IMU, STATUS, HEALTH } kind_t;

typedef struct {
    int64_t posted_us;
    kind_t kind;
    bool reset;
    union {
        struct {
            uint64_t seq;
            int64_t ms;
            union {
                struct { uint32_t red, ir; } ppg;
                struct { int16_t x, y, z; } imu;
            };
        } sample;
        char text[256];
        struct {
            acquisition_state_t sensors;
            pressure_t pressure;
        } health;
    };
} record_t;

#define RECORD_SIZE(field) (offsetof(record_t, field) + sizeof(((record_t *)0)->field))
_Static_assert(sizeof(record_t) + sizeof(size_t) <= STATUS_RESERVE_BYTES, "health record must fit");

static MessageBufferHandle_t records;
// Producer-only state. Send health by value, never a pointer to live counters.
static pressure_t pressure = { .min_free = BUFFER_BYTES };
static bool reset_ppg = true;
static bool reset_imu = true;

static bool post(record_t *record, size_t bytes, size_t reserve)
{
    size_t free = xMessageBufferSpacesAvailable(records);
    if (free < pressure.min_free) {
        pressure.min_free = free;
    }
    if (free < bytes + sizeof(size_t) + reserve) {
        return false;
    }
    record->posted_us = esp_timer_get_time();
    return xMessageBufferSend(records, record, bytes, 0) == bytes;
}

void pipeline_reset_ppg(void) { reset_ppg = true; }
void pipeline_reset_imu(void) { reset_imu = true; }

void pipeline_ppg(uint64_t seq, int64_t ms, uint32_t red, uint32_t ir)
{
    record_t record = { .kind = PPG, .reset = reset_ppg,
                        .sample = { .seq = seq, .ms = ms, .ppg = {red, ir} } };
    reset_ppg = !post(&record, RECORD_SIZE(sample), STATUS_RESERVE_BYTES);
    if (reset_ppg) {
        pressure.ppg_drops++;
    }
}

void pipeline_imu(uint64_t seq, int64_t ms, int16_t x, int16_t y, int16_t z)
{
    record_t record = { .kind = IMU, .reset = reset_imu,
                        .sample = { .seq = seq, .ms = ms, .imu = {x, y, z} } };
    reset_imu = !post(&record, RECORD_SIZE(sample), STATUS_RESERVE_BYTES);
    if (reset_imu) {
        pressure.imu_drops++;
    }
}

void pipeline_status(const char *format, ...)
{
    record_t record = { .kind = STATUS };
    va_list args;
    va_start(args, format);
    int n = vsnprintf(record.text, sizeof(record.text), format, args);
    va_end(args);
    // Leave room for a cumulative report even during a warning storm.
    if (n < 0 || (size_t)n >= sizeof(record.text) ||
        !post(&record, offsetof(record_t, text) + n + 1, RECORD_SIZE(health) + sizeof(size_t))) {
        pressure.status_drops++;
    }
}

void pipeline_health(const acquisition_state_t *state)
{
    record_t record = { .kind = HEALTH, .health = { *state, pressure } };
    if (!post(&record, RECORD_SIZE(health), 0)) {
        pressure.status_drops++;
    }
}

static void report(const record_t *r, int64_t max_wait_us)
{
    const pressure_t *p = &r->health.pressure;
    const acquisition_state_t *s = &r->health.sensors;
    diagnostics_report(s);
    telemetry_printf("# rtos_stats ppg_drops=%" PRIu32 " imu_drops=%" PRIu32
                     " status_drops=%" PRIu32 " min_free_bytes=%u sample_bytes=%u"
                     " max_poll_gap_us=%" PRId64 " max_service_us=%" PRId64
                     " max_wait_us=%" PRId64 " acq_stack=%" PRIu32
                     " proc_stack=%u min_heap=%u tick_hz=%u\n",
                     p->ppg_drops, p->imu_drops, p->status_drops, (unsigned)p->min_free,
                     (unsigned)(RECORD_SIZE(sample) + sizeof(size_t)),
                     s->max_poll_gap_us, s->max_service_us, max_wait_us, s->stack_free,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL),
                     (unsigned)esp_get_minimum_free_heap_size(), (unsigned)configTICK_RATE_HZ);
}

static void processing_task(void *arg)
{
    (void)arg;
    record_t r;
    int64_t max_wait_us = 0;
    while (true) {
        if (!xMessageBufferReceive(records, &r, sizeof(r), portMAX_DELAY)) {
            continue;
        }
        int64_t wait = esp_timer_get_time() - r.posted_us;
        if (wait > max_wait_us) {
            max_wait_us = wait;
        }
        telemetry_begin_record(r.posted_us);
        switch (r.kind) {
        case PPG:
            process_ppg(r.sample.seq, r.sample.ms, r.sample.ppg.red, r.sample.ppg.ir, r.reset);
            break;
        case IMU:
            process_imu(r.sample.seq, r.sample.ms, r.sample.imu.x, r.sample.imu.y,
                        r.sample.imu.z, r.reset);
            break;
        case STATUS:
            telemetry_printf("%s", r.text);
            break;
        case HEALTH:
            report(&r, max_wait_us);
            break;
        }
    }
}

bool pipeline_start(void)
{
    records = xMessageBufferCreate(BUFFER_BYTES);
    if (records == NULL) {
        return false;
    }
    if (xTaskCreatePinnedToCore(processing_task, "processing", 6144, NULL,
                                tskIDLE_PRIORITY + 2, NULL, 1) != pdPASS) {
        vMessageBufferDelete(records);
        records = NULL;
        return false;
    }
    return true;
}
