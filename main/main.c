#include <stdio.h>

#include "acquisition.h"
#include "pipeline.h"
#include "driver/gpio.h"
#include "driver/i2c.h"
#include "sdkconfig.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "adxl345.h"
#include "max30102.h"
#include "telemetry.h"

#define I2C_MASTER_PORT I2C_NUM_0
#define I2C_MASTER_SDA_IO 5  // XIAO ESP32-S3 D4
#define I2C_MASTER_SCL_IO 6  // XIAO ESP32-S3 D5
#define I2C_MASTER_FREQ_HZ 100000

static esp_err_t i2c_master_init(void)
{
    i2c_config_t config = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
        .clk_flags = 0,
    };

    esp_err_t result = i2c_param_config(I2C_MASTER_PORT, &config);
    if (result != ESP_OK) {
        return result;
    }

    return i2c_driver_install(I2C_MASTER_PORT, config.mode, 0, 0, 0);
}

// Repeat terminal faults for late BLE subscribers before the worker takes over.
static void startup_fault(const char *event, esp_err_t error)
{
    for (;;) {
        telemetry_printf("# warning event=%s error=%s action=acquisition_stopped\n",
                         event, esp_err_to_name(error));
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

static void ppg_ready_isr(void *arg)
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR((TaskHandle_t)arg, &woken);
    if (woken) {
        portYIELD_FROM_ISR();
    }
}

static esp_err_t ppg_interrupt_init(void)
{
    const int pin = CONFIG_MAX30102_INT_GPIO;
    if (!GPIO_IS_VALID_GPIO(pin) || pin == I2C_MASTER_SDA_IO || pin == I2C_MASTER_SCL_IO) {
        return ESP_ERR_INVALID_ARG;
    }
    const gpio_config_t input = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t result = gpio_config(&input);
    if (result != ESP_OK) {
        return result;
    }
    result = gpio_install_isr_service(0);
    if (result != ESP_OK) {
        return result;
    }
    result = gpio_set_intr_type(pin, GPIO_INTR_NEGEDGE);
    if (result != ESP_OK) {
        return result;
    }
    result = gpio_isr_handler_add(pin, ppg_ready_isr, xTaskGetCurrentTaskHandle());
    if (result != ESP_OK) {
        return result;
    }
    result = max30102_enable_ppg_ready();
    if (result != ESP_OK) {
        gpio_isr_handler_remove(pin);
    }
    return result;
}

static void acquisition_task(void *arg)
{
    (void)arg;
    esp_err_t result = i2c_master_init();
    if (result != ESP_OK) {
        startup_fault("bus_init_failed", result);
    }
    if (!max30102_is_connected()) {
        startup_fault("ppg_not_detected", ESP_ERR_NOT_FOUND);
    }
    result = max30102_init();
    if (result != ESP_OK) {
        startup_fault("ppg_init_failed", result);
    }

    bool imu_enabled = adxl345_is_connected();
    if (imu_enabled) {
        esp_err_t imu_init_result = adxl345_init();
        if (imu_init_result != ESP_OK) {
            telemetry_printf("# warning event=imu_init_failed error=%s\n", esp_err_to_name(imu_init_result));
            imu_enabled = false;
        }
    } else {
        telemetry_printf("# warning event=imu_not_detected address=0x%02X action=ppg_only\n", ADXL345_I2C_ADDRESS);
    }

    result = ppg_interrupt_init();
    if (result != ESP_OK) {
        startup_fault("ppg_interrupt_init_failed", result);
    }

    telemetry_printf("sample_seq,timestamp_ms,red,ir\n");
    if (imu_enabled) {
        telemetry_printf("imu,imu_seq,timestamp_ms,x_raw,y_raw,z_raw\n");
    }

    // Transfer status-stream ownership before the first queued sample.
    if (!pipeline_start()) {
        startup_fault("pipeline_start_failed", ESP_ERR_NO_MEM);
    }
    acquisition_run(imu_enabled);
}

void app_main(void)
{
    esp_err_t result = telemetry_init();
    if (result != ESP_OK) {
        printf("# warning event=ble_init_failed error=%s action=usb_only\n", esp_err_to_name(result));
    }
    if (xTaskCreate(acquisition_task, "acquisition", 6144, NULL,
                    tskIDLE_PRIORITY + 4, NULL) != pdPASS) {
        startup_fault("acquisition_start_failed", ESP_ERR_NO_MEM);
    }
}
