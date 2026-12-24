// Drive the production task entry points cooperatively with scripted sensor reads.
// longjmp ends a run at a blocking receive, terminal fault or notification wait.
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
static unsigned ppg_reads, imu_reads, resets, imu_resets;
static unsigned ppg_sent, imu_sent;
static int64_t last_ppg = -1, last_imu = -1;
static bool imu, unwired, missed, during_drain, ack_error, line_low;
static const char *scenario;
static task_fn handler;
static void *handler_arg;
static unsigned pending, acks;
static bool in_isr;
static uint8_t regs[256];
static bool brownout, power_retry, late_overflow, pop_race, risk_retry;
static bool drain_reset, reset_second, lost_latch, silent_reset;
static unsigned safe_depth, first_pop_us;
static bool timeout_batch;
static unsigned power_resets, bad_pops;
static int64_t reset_started;

void app_main(void);
esp_err_t telemetry_init(void) { return ESP_OK; }
esp_err_t i2c_param_config(int port, const i2c_config_t *config)
{
    assert(port == 0 && config->master.clk_speed == 100000);
    return ESP_OK;
}
esp_err_t i2c_driver_install(int port, int mode, int rx, int tx, int flags)
{
    assert(port == 0 && mode == I2C_MODE_MASTER && !rx && !tx && !flags);
    return ESP_OK;
}
bool adxl345_is_connected(void) { return imu; }
esp_err_t adxl345_init(void) { return ESP_OK; }
esp_err_t gpio_config(const gpio_config_t *config)
{
    assert(config->pin_bit_mask == (1ULL << CONFIG_MAX30102_INT_GPIO));
    assert(config->mode == GPIO_MODE_INPUT && config->pull_up_en && !config->pull_down_en);
    return !strcmp(scenario, "gpio_fail") ? -1 : ESP_OK;
}
esp_err_t gpio_install_isr_service(int flags)
{
    assert(!flags);
    return !strcmp(scenario, "service_fail") ? -1 : ESP_OK;
}
esp_err_t gpio_set_intr_type(int pin, int type)
{
    assert(pin == CONFIG_MAX30102_INT_GPIO && type == GPIO_INTR_NEGEDGE);
    return ESP_OK;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return &producer; }
esp_err_t gpio_isr_handler_add(int pin, task_fn fn, void *arg)
{
    assert(pin == CONFIG_MAX30102_INT_GPIO && arg == &producer);
    if (!strcmp(scenario, "handler_fail")) { return -1; }
    handler = fn;
    handler_arg = arg;
    return ESP_OK;
}
esp_err_t gpio_isr_handler_remove(int pin)
{
    assert(pin == CONFIG_MAX30102_INT_GPIO);
    handler = NULL;
    return ESP_OK;
}
int gpio_get_level(int pin)
{
    assert(pin == CONFIG_MAX30102_INT_GPIO);
    return !(line_low || (missed && step < 2));
}
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *woken)
{
    assert(in_isr && task == &producer && *woken == pdFALSE);
    pending++;
    *woken = pdTRUE;
}
void portYIELD_FROM_ISR(void) { assert(in_isr); }
static void signal_ready(void)
{
    assert(handler && !unwired);
    line_low = true;
    in_isr = true;
    handler(handler_arg);
    in_isr = false;
}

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
    if (!handler && !acks && ticks == pdMS_TO_TICKS(100)) {
        return; // Cold boot only. Runtime reset must yield to IMU service.
    }
    assert(ticks == pdMS_TO_TICKS(5000) && !handler && !ppg_reads && !imu_reads);
    longjmp(produced, 2);
}
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait)
{
    assert(clear == pdTRUE && (brownout || acks == step + 1) && !in_isr);
    assert(wait == (gpio_get_level(CONFIG_MAX30102_INT_GPIO) || (missed && step == 1)
                    ? pdMS_TO_TICKS(20) : 0));
    if (!stall || step >= 300) {
        drain();
    } else {
        assert(ppg_sent == 0 && imu_sent == 0);
    }
    if (++step == limit) {
        longjmp(produced, 1);
    }
    timeout_batch = false;
    if (safe_depth && step == 5) {
        now += (safe_depth - 1) * 10000;
    }
    if (brownout && !drain_reset && step == 5) {
        memset(regs, 0, sizeof(regs));
        if (!silent_reset) {
            regs[0] = 1; // PWR_RDY is independent of the interrupt enable register.
            signal_ready();
        }
    }
    if (unwired || (missed && step <= 2) || (!pending && !regs[2])) {
        assert(!pending);
        timeout_batch = wait == 2;
        now += wait * 10000;
        return 0;
    }
    if (!pending) {
        assert(wait > 0);
        regs[0] = 0x40;
        signal_ready();
    }
    now += 10000;
    unsigned count = pending;
    pending = 0;
    return count;
}

static unsigned batch_size(void)
{
    if (missed && step == 1) { return 0; }
    return (unwired && step > 0) || (missed && step == 2) ? 2 : 1;
}

// Exercise the production MAX30102 driver. Script the register bus rather
// than stubbing away status acknowledgement, overflow clearing and rearming.
esp_err_t i2c_master_write_to_device(int port, int address, const uint8_t *data,
                                     size_t length, TickType_t timeout)
{
    assert(!in_isr && !port && address == 0x57 && length == 2 && timeout);
    const uint8_t reg = data[0], value = data[1];
    if (reg == 9 && value == 0x40) {
        memset(regs, 0, sizeof(regs));
        line_low = false;
        reset_started = now;
        if (handler) {
            assert(brownout);
            power_resets++;
        } else {
            regs[0] = 1; // Initial power-on latch precedes configuration.
        }
        return ESP_OK;
    }
    if (reg == 2) {
        assert(handler && value == 0x40);
        if (!strcmp(scenario, "boot_reset")) {
            // Mode was set, the sensor reset, then the enable write succeeded.
            memset(regs, 0, sizeof(regs));
            regs[0] = 1;
        }
        if (!strcmp(scenario, "boot_lost_config")) {
            regs[12] = 0; // Even with mode and INT intact, reject a lost LED setting.
        }
        if (!strcmp(scenario, "enable_fail") || (power_retry && power_resets == 1)) {
            return -1;
        }
    }
    if (reg == 9 && value == 3 && !handler) {
        assert(!regs[0]);
        line_low = !unwired;
        regs[0] = 0x40; // A sample may already be pending at handler install.
    }
    if (reg == 4 && handler && !brownout) {
        resets++;
        if (retry) { signal_ready(); }
    }
    if (reg == 6 && resets == 1 && (retry || ppg_read_retry || risk_retry)) {
        return -1; // Partial reset after OVF_COUNTER has already been cleared.
    }
    regs[reg] = value;
    return ESP_OK;
}

esp_err_t i2c_master_write_read_device(int port, int address, const uint8_t *reg,
                                       size_t bytes, uint8_t *data, size_t length, TickType_t timeout)
{
    assert(!in_isr && !port && address == 0x57 && bytes == 1 && timeout);
    assert(length == (*reg == 7 ? 6u : 1u));
    *data = regs[*reg];
    switch (*reg) {
    case 0xff:
        assert(!handler || now - reset_started >= 100000);
        *data = 0x15;
        break;
    case 0:
        if (!handler) {
            assert(!acks && !regs[9] && regs[0] == 1);
            regs[0] = 0;
            break;
        }
        if (!acks && !strcmp(scenario, "boot_late_reset")) {
            // Right after readback, just before the final acknowledgement.
            memset(regs, 0, sizeof(regs));
            *data = 1;
        }
        acks++;
        if (!strcmp(scenario, "ack_init_fail") || (ack_error && step == 1)) {
            return -1;
        }
        regs[0] = 0;
        line_low = false;
        if (step == 5 && !strcmp(scenario, "power_ack_fail")) {
            return -1; // Status was cleared but the read did not reach the task.
        }
        break;
    case 5:
        assert((silent_reset && !power_resets) || (regs[2] == 0x40 && regs[9] == 3));
        assert(brownout || acks == step + 1);
        if (faults && step == 1) { return -1; }
        if (faults && step == 2) { *data = 3; }
        break;
    case 4:
        if (faults && step == 4) { return -1; }
        *data = step == 0 ? 3 : batch_size();
        if (!regs[9]) { *data = 0; }
        if (safe_depth && step == 5) { *data = safe_depth; }
        if (drain_reset && step == 5) {
            *data = 3;
            if (!reset_second) {
                // WR_PTR was sampled before power loss, RD_PTR will be zero.
                memset(regs, 0, sizeof(regs));
                regs[0] = 1;
                signal_ready();
            }
        }
        if (step == 5 && late_overflow) {
            *data = 31;
            now += 20000; // Two arrivals after sampling WR_PTR. One lost.
            regs[5] = 1;
        }
        if (step == 5 && pop_race) { *data = 30; }
        break;
    case 7: {
        if (drain_reset && step == 5 && reset_second && ppg_reads == 8) {
            memset(regs, 0, sizeof(regs));
            regs[0] = 1;
            signal_ready();
        }
        if (drain_reset && !regs[9]) {
            // The transaction can succeed against reset hardware. Neither
            // a surviving latch nor one cleared by the read makes data valid.
            if (lost_latch) {
                line_low = false;
                regs[0] = 0;
            }
            bad_pops++;
            memset(data, 0, length);
            return ESP_OK;
        }
        assert(regs[2] == 0x40 && regs[9] == 3);
        if (safe_depth && step == 5) {
            now += ppg_reads == 7 ? first_pop_us : 1400;
        }
        if (faults && step == 5) { return -1; }
        if ((ppg_read_fail || ppg_read_retry) && step == 5 && !ppg_read_failed_once) {
            ppg_read_failed_once = true;
            return -1;
        }
        uint32_t red;
        if (step == 5 && pop_race) {
            now += 30000;
            regs[5] = 1; // Three arrivals during the read, one lost.
            bad_pops++;
            red = 42; // Must never reach the consumer.
        } else {
            red = 70000 + ppg_reads++;
        }
        assert(!regs[5] || pop_race);
        regs[5] = 0; // Popping a sample destroys the overflow evidence.
        data[0] = red >> 16; data[1] = red >> 8; data[2] = red;
        data[3] = 1; data[4] = 0x86; data[5] = 0xa0;
        if (during_drain && ppg_reads == 1) { signal_ready(); }
        line_low = false;
        break;
    }
    }
    return ESP_OK;
}
esp_err_t adxl345_get_fifo_entries(uint8_t *n)
{
    *n = faults && step == 2 ? 32 : (timeout_batch ? 2 : batch_size());
    return ESP_OK;
}
esp_err_t adxl345_read_fifo_sample(int16_t *x, int16_t *y, int16_t *z)
{
    if ((imu_read_fail || imu_read_retry) && step == 5 && !imu_read_failed_once) {
        imu_read_failed_once = true;
        return -1;
    }
    imu_reads++;
    if (during_drain && imu_reads == 1) { signal_ready(); }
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
    scenario = argv[1];
    imu = strcmp(scenario, "missing") != 0;
    unwired = !strcmp(scenario, "unwired");
    during_drain = !strcmp(scenario, "during_drain");
    missed = !strcmp(scenario, "missed");
    ack_error = !strcmp(scenario, "ack_error");
    power_retry = !strcmp(scenario, "power_retry");
    reset_second = !strcmp(scenario, "power_second_pop");
    lost_latch = !strcmp(scenario, "power_drain_clear") || reset_second;
    drain_reset = lost_latch || !strcmp(scenario, "power_drain_keep");
    silent_reset = !strcmp(scenario, "power_silent");
    brownout = drain_reset || silent_reset || power_retry ||
               !strcmp(scenario, "power_reset") || !strcmp(scenario, "power_ack_fail");
    if (!strcmp(scenario, "safe_31")) { safe_depth = 31; first_pop_us = 1700; }
    if (!strcmp(scenario, "safe_30")) { safe_depth = 30; first_pop_us = 8000; }
    if (!strcmp(scenario, "safe_29")) { safe_depth = 29; first_pop_us = 16000; }
    late_overflow = !strcmp(scenario, "late_overflow");
    risk_retry = !strcmp(scenario, "risk_retry");
    pop_race = risk_retry || !strcmp(scenario, "pop_race");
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
    app_main();
    limit = unwired ? 256 : 510;
    switch (setjmp(produced)) {
    case 0:
        producer(context);
        assert(false);
        break;
    case 2:
        return 0;
    }
    if (brownout) {
        assert(bad_pops == (unsigned)drain_reset);
        assert(power_resets == (power_retry ? 2u : 1u));
        assert(regs[2] == 0x40 && regs[8] == 0 && regs[9] == 3 && regs[10] == 0x27);
        assert(regs[12] == 0x24 && regs[13] == 0x24);
        assert(ppg_sent == ppg_reads && imu_sent == imu_reads);
        return 0;
    }
    assert(acks == limit);
    if (safe_depth) {
        assert(!resets && ppg_sent == limit + 1 + safe_depth);
        return 0;
    }
    if (late_overflow || pop_race) {
        assert(resets == 1u + risk_retry && bad_pops == (unsigned)pop_race);
        assert(ppg_sent == limit + 1 - risk_retry && imu_sent == limit);
        return 0;
    }
    if (unwired) {
        assert(ppg_sent == 513 && imu_sent == 511);
        return 0;
    }
    // Read-failure scenarios: the failed attempt is not a successful read,
    // and a pending-reset retry drains nothing. Sequence numbers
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
        // The faults script injects both overflow and a failed PPG data read.
        assert(resets == 2u * faults + retry);
    }
    if (imu_read_fail || imu_read_retry) {
        assert(imu_resets == (imu_read_retry ? 2u : 1u));
    } else {
        assert(imu_resets == (unsigned)faults + retry);
    }
    assert(stall ? (ppg_sent < ppg_reads && imu_sent < imu_reads)
                 : (ppg_sent == ppg_reads && imu_sent == imu_reads));
    return 0;
}
