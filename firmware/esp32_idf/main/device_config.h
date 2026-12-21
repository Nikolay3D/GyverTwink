#pragma once

#include <stdint.h>

#define CONTROL_LED_LIMIT 500
#define CONTROL_EFFECT_COUNT 22

typedef struct {
    uint8_t favorite;
    uint8_t scale;
    uint8_t speed;
} control_effect_config_t;

typedef struct {
    uint16_t led_count;
    uint8_t power;
    uint8_t brightness;
    uint8_t auto_change;
    uint8_t random_change;
    uint8_t period_minutes;
    uint8_t timer_enabled;
    uint8_t timer_minutes;
    uint8_t current_effect;
    control_effect_config_t effects[CONTROL_EFFECT_COUNT];
    uint8_t xy[CONTROL_LED_LIMIT][2];
} device_config_t;
