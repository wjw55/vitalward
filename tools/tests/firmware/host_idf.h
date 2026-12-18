// Only the calls used by acquisition and processing. No scheduler or wall clock.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef int esp_err_t;
#define ESP_OK 0
#define CONFIG_MOTION_THRESHOLD_MG 50
#define configTICK_RATE_HZ 100
#define pdMS_TO_TICKS(ms) ((ms) / 10)
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define tskIDLE_PRIORITY 0

typedef unsigned TickType_t;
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
