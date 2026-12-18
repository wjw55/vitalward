#pragma once

#include <stdbool.h>
#include <stdint.h>

void process_ppg(uint64_t seq, int64_t ms, uint32_t red, uint32_t ir, bool reset);
void process_imu(uint64_t seq, int64_t ms, int16_t x, int16_t y, int16_t z, bool reset);
