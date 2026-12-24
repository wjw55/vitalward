// Only the calls used by acquisition and processing. No scheduler or wall clock.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef _MSC_VER
#define __attribute__(x)
#endif

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_INVALID_ARG -1
#define ESP_ERR_NOT_FOUND -2
#define ESP_ERR_NO_MEM -3
#define ESP_ERR_INVALID_RESPONSE -4
#define ESP_LOGW(tag, ...) ((void)(tag))
#define ESP_LOGE(tag, ...) ((void)(tag))
#define ESP_LOGI(tag, ...) ((void)(tag))
#define ESP_RETURN_ON_ERROR(expr, tag, ...) do { \
    esp_err_t err_ = (expr); if (err_ != ESP_OK) return err_; \
} while (0)
#define CONFIG_MAX30102_INT_GPIO 1
#define CONFIG_MOTION_THRESHOLD_MG 50
#define configTICK_RATE_HZ 100
#define pdMS_TO_TICKS(ms) ((ms) / 10)
#define pdPASS 1
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define tskIDLE_PRIORITY 0

typedef unsigned TickType_t;
typedef int BaseType_t;
typedef void *TaskHandle_t;
TaskHandle_t xTaskGetCurrentTaskHandle(void);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t wait);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *woken);
void portYIELD_FROM_ISR(void);

typedef struct {
    int mode, sda_io_num, scl_io_num, sda_pullup_en, scl_pullup_en, clk_flags;
    struct { unsigned clk_speed; } master;
} i2c_config_t;
#define I2C_NUM_0 0
#define I2C_MODE_MASTER 1
#define I2C_MASTER_WRITE 0
typedef void *i2c_cmd_handle_t;
#define i2c_cmd_link_create() ((void *)1)
#define i2c_cmd_link_delete(...)
#define i2c_master_start(...)
#define i2c_master_write_byte(...)
#define i2c_master_stop(...)
#define i2c_master_cmd_begin(...) ESP_OK
esp_err_t i2c_master_write_to_device(int, int, const uint8_t *, size_t, TickType_t);
esp_err_t i2c_master_write_read_device(int, int, const uint8_t *, size_t, uint8_t *, size_t, TickType_t);
esp_err_t i2c_param_config(int port, const i2c_config_t *config);
esp_err_t i2c_driver_install(int port, int mode, int rx, int tx, int flags);

typedef struct {
    uint64_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;
#define GPIO_IS_VALID_GPIO(pin) ((pin) >= 0 && (pin) <= 48)
#define GPIO_MODE_INPUT 1
#define GPIO_PULLUP_ENABLE 1
#define GPIO_PULLDOWN_DISABLE 0
#define GPIO_INTR_DISABLE 0
#define GPIO_INTR_NEGEDGE 2
esp_err_t gpio_config(const gpio_config_t *config);
esp_err_t gpio_install_isr_service(int flags);
esp_err_t gpio_set_intr_type(int pin, int type);
esp_err_t gpio_isr_handler_add(int pin, void (*handler)(void *), void *arg);
esp_err_t gpio_isr_handler_remove(int pin);
int gpio_get_level(int pin);

typedef void *MessageBufferHandle_t;
typedef void (*task_fn)(void *);
static inline const char *esp_err_to_name(int err) { (void)err; return "fake_error"; }
static inline unsigned uxTaskGetStackHighWaterMark(void *task) { (void)task; return 0; }
static inline unsigned esp_get_minimum_free_heap_size(void) { return 0; }
int64_t esp_timer_get_time(void);
void vTaskDelay(TickType_t ticks);
int xTaskCreate(task_fn fn, const char *, unsigned, void *, unsigned, void *);
int xTaskCreatePinnedToCore(task_fn fn, const char *, unsigned, void *, unsigned, void *, int);
MessageBufferHandle_t xMessageBufferCreate(size_t);
size_t xMessageBufferSpacesAvailable(MessageBufferHandle_t);
size_t xMessageBufferSend(MessageBufferHandle_t, const void *, size_t, TickType_t);
size_t xMessageBufferReceive(MessageBufferHandle_t, void *, size_t, TickType_t);
void vMessageBufferDelete(MessageBufferHandle_t);
