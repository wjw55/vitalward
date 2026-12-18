#pragma once

#include "acquisition.h"

// Start once before acquisition. All remaining calls have one producer.
bool pipeline_start(void);
void pipeline_ppg(uint64_t seq, int64_t ms, uint32_t red, uint32_t ir);
void pipeline_imu(uint64_t seq, int64_t ms, int16_t x, int16_t y, int16_t z);
void pipeline_reset_ppg(void);
void pipeline_reset_imu(void);
void pipeline_status(const char *format, ...) __attribute__((format(printf, 1, 2)));
void pipeline_health(const acquisition_state_t *state);
