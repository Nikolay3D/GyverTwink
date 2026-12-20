#pragma once

#include <stdint.h>

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} effect_pixel_t;

void effect_engine_reset(void);
void effect_engine_render(uint8_t effect, uint8_t scale, uint8_t speed,
                          const uint8_t coordinates[][2], effect_pixel_t *frame,
                          uint16_t led_count);
