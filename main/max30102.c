#include "max30102.h"

#include "driver/i2c.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MAX30102_I2C_PORT I2C_NUM_0
#define MAX30102_ADDR 0x57
#define MAX30102_I2C_TIMEOUT_MS 50

#define MAX30102_REG_INTR_STATUS_1 0x00
#define MAX30102_REG_INTR_ENABLE_1 0x02
#define MAX30102_PPG_RDY_EN 0x40
#define MAX30102_PWR_RDY 0x01
#define MAX30102_REG_FIFO_WR_PTR 0x04
#define MAX30102_REG_OVF_COUNTER 0x05
#define MAX30102_REG_FIFO_RD_PTR 0x06
#define MAX30102_REG_FIFO_DATA 0x07
#define MAX30102_REG_FIFO_CONFIG 0x08
#define MAX30102_REG_MODE_CONFIG 0x09
#define MAX30102_REG_SPO2_CONFIG 0x0A
#define MAX30102_REG_LED1_PA 0x0C
#define MAX30102_REG_LED2_PA 0x0D
#define MAX30102_REG_PART_ID 0xFF

#define MAX30102_MODE_RESET 0x40
#define MAX30102_MODE_SPO2 0x03
#define MAX30102_FIFO_AVERAGE_1 0x00
#define MAX30102_SPO2_CONFIG_100HZ_18BIT 0x27
#define MAX30102_LED_CURRENT_7_2MA 0x24
#define MAX30102_EXPECTED_PART_ID 0x15

static const struct { uint8_t reg, value; } settings[] = {
    {MAX30102_REG_FIFO_CONFIG, MAX30102_FIFO_AVERAGE_1},
    {MAX30102_REG_SPO2_CONFIG, MAX30102_SPO2_CONFIG_100HZ_18BIT},
    {MAX30102_REG_LED1_PA, MAX30102_LED_CURRENT_7_2MA},
    {MAX30102_REG_LED2_PA, MAX30102_LED_CURRENT_7_2MA},
    {MAX30102_REG_MODE_CONFIG, MAX30102_MODE_SPO2}, // Start sampling last.
};

static const char *TAG = "max30102";
static uint32_t i2c_error_count = 0;

static esp_err_t max30102_track_i2c_result(esp_err_t result)
{
    if (result != ESP_OK) {
        i2c_error_count++;
    }

    return result;
}

static esp_err_t max30102_probe_address(void)
{
    i2c_cmd_handle_t command = i2c_cmd_link_create();

    if (command == NULL) {
        return max30102_track_i2c_result(ESP_ERR_NO_MEM);
    }
    i2c_master_start(command);
    i2c_master_write_byte(command, (MAX30102_ADDR << 1) | I2C_MASTER_WRITE, true);
    i2c_master_stop(command);

    esp_err_t result = i2c_master_cmd_begin(
        MAX30102_I2C_PORT,
        command,
        pdMS_TO_TICKS(MAX30102_I2C_TIMEOUT_MS));

    i2c_cmd_link_delete(command);

    return max30102_track_i2c_result(result);
}

static esp_err_t max30102_write_register(uint8_t reg, uint8_t value)
{
    uint8_t data[] = {reg, value};

    return max30102_track_i2c_result(i2c_master_write_to_device(
        MAX30102_I2C_PORT,
        MAX30102_ADDR,
        data,
        sizeof(data),
        pdMS_TO_TICKS(MAX30102_I2C_TIMEOUT_MS)));
}

static esp_err_t max30102_read_register(uint8_t reg, uint8_t *value)
{
    return max30102_track_i2c_result(i2c_master_write_read_device(
        MAX30102_I2C_PORT,
        MAX30102_ADDR,
        &reg,
        1,
        value,
        1,
        pdMS_TO_TICKS(MAX30102_I2C_TIMEOUT_MS)));
}

bool max30102_is_connected(void)
{
    if (max30102_probe_address() != ESP_OK) {
        ESP_LOGW(TAG, "MAX30102 not found at 0x57");
        return false;
    }

    return true;
}

esp_err_t max30102_reset_fifo(void)
{
    // Runtime recovery reports errors through the acquisition pipeline.
    esp_err_t result = max30102_write_register(MAX30102_REG_FIFO_WR_PTR, 0);
    if (result == ESP_OK) {
        result = max30102_write_register(MAX30102_REG_OVF_COUNTER, 0);
    }
    if (result == ESP_OK) {
        result = max30102_write_register(MAX30102_REG_FIFO_RD_PTR, 0);
    }
    return result;
}

esp_err_t max30102_begin_reset(void)
{
    return max30102_write_register(MAX30102_REG_MODE_CONFIG, MAX30102_MODE_RESET);
}

esp_err_t max30102_init(void)
{
    ESP_RETURN_ON_ERROR(max30102_begin_reset(), TAG, "Reset failed");
    vTaskDelay(pdMS_TO_TICKS(MAX30102_RESET_WAIT_MS));
    // Only this pre-configuration read may ignore the cold power-on latch.
    ESP_RETURN_ON_ERROR(max30102_ack_interrupt(NULL), TAG, "Power-on status read failed");
    ESP_RETURN_ON_ERROR(max30102_configure_after_reset(), TAG, "Sensor configuration failed");
    ESP_LOGI(TAG, "MAX30102 part ID verified: 0x%02X", MAX30102_EXPECTED_PART_ID);
    return ESP_OK;
}

esp_err_t max30102_configure_after_reset(void)
{
    // Shared with runtime recovery. Leave reporting to the caller so that
    // only the processing task writes telemetry after startup.
    uint8_t part_id;
    esp_err_t result = max30102_read_register(MAX30102_REG_PART_ID, &part_id);
    if (result != ESP_OK) {
        return result;
    }
    if (part_id != MAX30102_EXPECTED_PART_ID) {
        return ESP_ERR_NOT_FOUND;
    }
    result = max30102_reset_fifo();
    for (size_t i = 0; result == ESP_OK && i < sizeof(settings) / sizeof(settings[0]); ++i) {
        result = max30102_write_register(settings[i].reg, settings[i].value);
    }
    return result;
}

esp_err_t max30102_ack_interrupt(bool *power_ready)
{
    // Reading status 1 releases INT even if there is no FIFO data to read.
    uint8_t status;
    esp_err_t result = max30102_read_register(MAX30102_REG_INTR_STATUS_1, &status);
    if (result == ESP_OK && power_ready != NULL) {
        *power_ready = (status & MAX30102_PWR_RDY) != 0;
    }
    return result;
}

esp_err_t max30102_enable_ppg_ready(void)
{
    esp_err_t result = max30102_write_register(MAX30102_REG_INTR_ENABLE_1, MAX30102_PPG_RDY_EN);
    if (result != ESP_OK) {
        return result;
    }
    // A reset before enabling INT can leave only the enable register intact.
    // Verify the entire configuration at both startup and recovery.
    result = max30102_verify_configuration();
    if (result != ESP_OK) {
        return result;
    }
    bool power_ready = false;
    result = max30102_ack_interrupt(&power_ready);
    return power_ready ? ESP_ERR_INVALID_RESPONSE : result;
}

esp_err_t max30102_verify_configuration(void)
{
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        uint8_t value;
        esp_err_t result = max30102_read_register(settings[i].reg, &value);
        if (result != ESP_OK) {
            return result;
        }
        if (value != settings[i].value) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    return max30102_verify_ppg_ready();
}

esp_err_t max30102_verify_ppg_ready(void)
{
    uint8_t enabled;
    esp_err_t result = max30102_read_register(MAX30102_REG_INTR_ENABLE_1, &enabled);
    if (result != ESP_OK) {
        return result;
    }
    return enabled == MAX30102_PPG_RDY_EN ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t max30102_get_available_samples(uint8_t *samples)
{
    uint8_t write_pointer = 0;
    uint8_t read_pointer = 0;
    esp_err_t result = max30102_read_register(MAX30102_REG_FIFO_WR_PTR, &write_pointer);

    if (result != ESP_OK) {
        return result;
    }

    result = max30102_read_register(MAX30102_REG_FIFO_RD_PTR, &read_pointer);
    if (result != ESP_OK) {
        return result;
    }

    write_pointer &= 0x1F;
    read_pointer &= 0x1F;

    if (write_pointer >= read_pointer) {
        *samples = write_pointer - read_pointer;
    } else {
        *samples = MAX30102_FIFO_DEPTH + write_pointer - read_pointer;
    }

    return ESP_OK;
}

esp_err_t max30102_read_overflow_count(uint8_t *overflow_count)
{
    uint8_t value = 0;
    esp_err_t result = max30102_read_register(MAX30102_REG_OVF_COUNTER, &value);

    if (result != ESP_OK) {
        return result;
    }

    *overflow_count = value & 0x1F;
    return ESP_OK;
}

esp_err_t max30102_read_fifo_sample(uint32_t *red, uint32_t *ir)
{
    uint8_t reg = MAX30102_REG_FIFO_DATA;
    uint8_t data[6] = {0};
    esp_err_t result = max30102_track_i2c_result(i2c_master_write_read_device(
        MAX30102_I2C_PORT,
        MAX30102_ADDR,
        &reg,
        1,
        data,
        sizeof(data),
        pdMS_TO_TICKS(MAX30102_I2C_TIMEOUT_MS)));

    if (result != ESP_OK) {
        return result;
    }

    *red = (((uint32_t)data[0] << 16) | ((uint32_t)data[1] << 8) | data[2]) & MAX30102_ADC_MAX_VALUE;
    *ir = (((uint32_t)data[3] << 16) | ((uint32_t)data[4] << 8) | data[5]) & MAX30102_ADC_MAX_VALUE;

    return ESP_OK;
}

uint32_t max30102_get_i2c_error_count(void)
{
    return i2c_error_count;
}
