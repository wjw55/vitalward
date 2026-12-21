// Drive the production task entry points cooperatively with scripted sensor reads.
// longjmp ends a run at a blocking receive or the final relative delay.
#include <assert.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "adxl345.h"
#include "max30102.h"
#include "pipeline.h"
#include "telemetry.h"

static task_fn producer, consumer;
static void *context;
static jmp_buf produced, consumed;
static int64_t now = 1000000;
static unsigned step, limit;
static bool stall, faults, retry, fail_task, fail_buffer;
static bool ppg_read_fail, ppg_read_retry, imu_read_fail, imu_read_retry;
static bool ppg_read_failed_once, imu_read_failed_once;
static unsigned char fifo[8192];
static size_t used;
static unsigned ppg_reads, imu_reads, resets, imu_resets, errors;
static unsigned ppg_sent, imu_sent;
static int64_t last_ppg = -1, last_imu = -1;

int64_t esp_timer_get_time(void) { return now; }

int xTaskCreate(task_fn fn, const char *name, unsigned stack, void *arg, unsigned priority, void *handle)
{
    (void)name; (void)handle;
    assert(stack > 0 && priority == 4);
    producer = fn;
    context = arg;
    return pdPASS;
}

int xTaskCreatePinnedToCore(task_fn fn, const char *name, unsigned stack, void *arg,
                            unsigned priority, void *handle, int core)
{
    (void)name; (void)arg; (void)handle;
    assert(stack > 0 && priority == 2 && core == 1);
    consumer = fn;
    return !fail_task;
}

MessageBufferHandle_t xMessageBufferCreate(size_t n)
{
    assert(n == sizeof(fifo));
    return fail_buffer ? NULL : fifo;
}
void vMessageBufferDelete(MessageBufferHandle_t h) { assert(h == fifo); }
size_t xMessageBufferSpacesAvailable(MessageBufferHandle_t h)
{
    assert(h == fifo);
    return sizeof(fifo) - used;
}
size_t xMessageBufferSend(MessageBufferHandle_t h, const void *src, size_t n, TickType_t wait)
{
    assert(h == fifo && wait == 0);
    if (n + sizeof(n) > sizeof(fifo) - used) {
        return 0;
    }
    memcpy(fifo + used, &n, sizeof(n));
    used += sizeof(n);
    memcpy(fifo + used, src, n);
    used += n;
    return n;
}
size_t xMessageBufferReceive(MessageBufferHandle_t h, void *dst, size_t capacity, TickType_t wait)
{
    assert(h == fifo && wait == portMAX_DELAY);
    if (!used) {
        longjmp(consumed, 1);
    }
    size_t n;
    memcpy(&n, fifo, sizeof(n));
    assert(n <= capacity && n + sizeof(n) <= used);
    memcpy(dst, fifo + sizeof(n), n);
    used -= sizeof(n) + n;
    memmove(fifo, fifo + sizeof(n) + n, used);
    return n;
}

static void drain(void)
{
    if (setjmp(consumed) == 0) {
        consumer(NULL);
    }
    assert(used == 0);
}
void vTaskDelay(TickType_t ticks)
{
    assert(ticks == 1);
    if (!stall || step >= 300) {
        drain();
    } else {
        assert(ppg_sent == 0 && imu_sent == 0);
    }
    now += 10000;
    if (++step == limit) {
        longjmp(produced, 1);
    }
}

esp_err_t max30102_read_overflow_count(uint8_t *n)
{
    if (faults && step == 1) { errors++; return -1; }
    *n = faults && step == 2 ? 3 : 0;
    return ESP_OK;
}
esp_err_t max30102_get_available_samples(uint8_t *n)
{
    if (faults && step == 4) { errors++; return -1; }
    *n = step == 0 ? 3 : 1;
    return ESP_OK;
}
esp_err_t max30102_read_fifo_sample(uint32_t *red, uint32_t *ir)
{
    if (faults && step == 5) { errors++; return -1; }
    // Model only the acquisition policy: a failed read returns an error and
    // the fixture does not claim what hardware consumed. The next successful
    // read is the next scripted value, not a re-read of the failed sample.
    if ((ppg_read_fail || ppg_read_retry) && step == 5 && !ppg_read_failed_once) {
        ppg_read_failed_once = true;
        errors++;
        return -1;
    }
    *red = 70000 + ppg_reads++;
    *ir = 100000;
    return ESP_OK;
}
esp_err_t max30102_reset_fifo(void)
{
    resets++;
    if ((retry || ppg_read_retry) && resets == 1) { errors++; return -1; }
    return ESP_OK;
}
uint32_t max30102_get_i2c_error_count(void) { return errors; }
esp_err_t adxl345_get_fifo_entries(uint8_t *n)
{
    *n = faults && step == 2 ? 32 : 1;
    return ESP_OK;
}
esp_err_t adxl345_read_fifo_sample(int16_t *x, int16_t *y, int16_t *z)
{
    if ((imu_read_fail || imu_read_retry) && step == 5 && !imu_read_failed_once) {
        imu_read_failed_once = true;
        return -1;
    }
    imu_reads++;
    *x = -1; *y = 2; *z = 256;
    return ESP_OK;
}
esp_err_t adxl345_reset_fifo(void)
{
    imu_resets++;
    return (retry || imu_read_retry) && imu_resets == 1 ? -1 : ESP_OK;
}
uint32_t adxl345_get_i2c_error_count(void) { return 0; }

void telemetry_begin_record(int64_t posted_us) { assert(posted_us <= now); }
void telemetry_print_ble_stats(void) {}
int telemetry_printf(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int n = vprintf(format, ap);
    va_end(ap);
    return n;
}
void telemetry_ppg_sample(uint64_t seq, int64_t ms, uint32_t red, uint32_t ir)
{
    assert(ms > last_ppg && red == 70000 + seq && ir == 100000);
    last_ppg = ms;
    ppg_sent++;
    printf("%" PRIu64 ",%" PRId64 ",%" PRIu32 ",%" PRIu32 "\n", seq, ms, red, ir);
}
void telemetry_imu_sample(uint64_t seq, int64_t ms, int16_t x, int16_t y, int16_t z)
{
    assert(ms > last_imu && x == -1 && y == 2 && z == 256);
    last_imu = ms;
    imu_sent++;
    printf("imu,%" PRIu64 ",%" PRId64 ",-1,2,256\n", seq, ms);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    bool imu = strcmp(argv[1], "missing") != 0;
    stall = strcmp(argv[1], "pressure") == 0 || strcmp(argv[1], "read_pressure") == 0;
    retry = strcmp(argv[1], "retry") == 0;
    faults = retry || strcmp(argv[1], "faults") == 0;
    ppg_read_fail = strcmp(argv[1], "read_fail") == 0;
    ppg_read_retry = strcmp(argv[1], "read_retry") == 0;
    imu_read_fail = strcmp(argv[1], "imu_read_fail") == 0 || strcmp(argv[1], "read_pressure") == 0;
    imu_read_retry = strcmp(argv[1], "imu_read_retry") == 0;
    fail_buffer = true;
    assert(!pipeline_start());
    fail_buffer = false;
    fail_task = true;
    assert(!pipeline_start());
    fail_task = false;
    assert(pipeline_start() && acquisition_start(imu));
    limit = 510;
    if (setjmp(produced) == 0) {
        producer(context);
    }
    // Read-failure scenarios: the failed attempt is not a successful read,
    // and a pending-reset retry poll drains nothing. Sequence numbers
    // advance only on successful reads, so no lost-sample count is implied.
    assert(ppg_reads == limit + 2 - (faults ? 4 : 0) - retry
                        - (ppg_read_fail ? 1 : 0)
                        - (ppg_read_retry ? 2 : 0));
    assert(imu_reads == (imu ? limit - (faults ? 1 : 0) - retry
                             - (imu_read_fail ? 1 : 0)
                             - (imu_read_retry ? 2 : 0) : 0));
    if (ppg_read_fail || ppg_read_retry) {
        assert(resets == (ppg_read_retry ? 2u : 1u));
    } else {
        assert(resets == (unsigned)faults + retry);
    }
    if (imu_read_fail || imu_read_retry) {
        assert(imu_resets == (imu_read_retry ? 2u : 1u));
    } else {
        assert(imu_resets == resets);
    }
    assert(stall ? (ppg_sent < ppg_reads && imu_sent < imu_reads)
                 : (ppg_sent == ppg_reads && imu_sent == imu_reads));
    return 0;
}
