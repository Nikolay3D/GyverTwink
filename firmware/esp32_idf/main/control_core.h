#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nvs.h"

#define CONTROL_LED_LIMIT 500
#define CONTROL_EFFECT_COUNT 22

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} control_rgb_t;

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
    bool calibration_active;
} control_state_t;

typedef struct {
    uint8_t favorite;
    uint8_t scale;
    uint8_t speed;
} control_effect_config_t;

typedef enum {
    CONTROL_EFFECT_FAVORITE,
    CONTROL_EFFECT_SCALE,
    CONTROL_EFFECT_SPEED,
} control_effect_field_t;

esp_err_t control_core_init(nvs_handle_t storage);
void control_core_start_runtime(void);

control_state_t control_core_get_state(void);
bool control_core_copy_frame(control_rgb_t *destination, size_t capacity,
                             uint16_t *led_count, uint8_t *brightness);
bool control_core_render_frame(void);

void control_core_set_led_count(uint16_t count);
void control_core_set_power(bool enabled);
bool control_core_toggle_power(void);
void control_core_set_brightness(uint8_t brightness);
bool control_core_adjust_brightness(int16_t delta);
void control_core_set_auto_change(bool enabled);
void control_core_set_random_change(bool enabled);
void control_core_set_period_minutes(uint8_t minutes);
void control_core_set_timer_enabled(bool enabled);
void control_core_set_timer_minutes(uint8_t minutes);
void control_core_choose_next_effect(void);
void control_core_cancel_effect_preview(void);

void control_core_preview_effect(uint8_t effect);
bool control_core_get_selected_effect(uint8_t *effect, control_effect_config_t *config);
void control_core_set_selected_effect_field(control_effect_field_t field, uint8_t value);

void control_core_clear_frame(void);
void control_core_set_startup_test_frame(void);
void control_core_begin_calibration(void);
bool control_core_calibration_show_led(uint16_t index, uint8_t x, uint8_t y);
void control_core_finish_calibration(void);

void control_core_save(void);
