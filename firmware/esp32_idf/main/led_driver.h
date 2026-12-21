#pragma once

#include <stdint.h>

#include "effect_engine.h"

void led_driver_init(void);
void led_driver_show(const effect_pixel_t *frame, uint16_t led_count, uint8_t brightness);
