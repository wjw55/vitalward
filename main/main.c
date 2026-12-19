#include <stdio.h>

#include "acquisition.h"
#include "pipeline.h"
#include "driver/i2c.h"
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

// A BLE subscriber often arrives after boot. Repeat terminal startup faults
// from the main task while it is still the only telemetry writer.
static void startup_fault(const char *event, esp_err_t error)
{
    for (;;) {
        telemetry_printf("# warning event=%s error=%s action=acquisition_stopped\n",
                         event, esp_err_to_name(error));
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void app_main(void)
{
    esp_err_t result = telemetry_init();
    if (result != ESP_OK) {
        printf("# warning event=ble_init_failed error=%s action=usb_only\n", esp_err_to_name(result));
    }

    result = i2c_master_init();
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

    telemetry_printf("sample_seq,timestamp_ms,red,ir\n");
    if (imu_enabled) {
        telemetry_printf("imu,imu_seq,timestamp_ms,x_raw,y_raw,z_raw\n");
    }

    // Transfer status-stream ownership before the first queued sample.
    if (!pipeline_start()) {
        startup_fault("pipeline_start_failed", ESP_ERR_NO_MEM);
    }
    if (!acquisition_start(imu_enabled)) {
        for (;;) {
            pipeline_status("# warning event=acquisition_start_failed action=acquisition_stopped\n");
            vTaskDelay(pdMS_TO_TICKS(5000));
        }
    }
}
