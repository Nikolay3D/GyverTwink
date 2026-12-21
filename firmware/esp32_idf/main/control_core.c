#include "control_core.h"

#include <string.h>

#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LED_DEFAULT_COUNT 50
#define EFFECT_COUNT CONTROL_EFFECT_COUNT

typedef struct {
    uint16_t led_count;
    uint8_t power;
    uint8_t brightness;
    uint8_t auto_change;
    uint8_t random_change;
    uint8_t period_minutes;
    uint8_t timer_enabled;
    uint8_t timer_minutes;
} settings_t;

static settings_t settings = {
    .led_count = LED_DEFAULT_COUNT,
    .power = 1,
    .brightness = 100,
    .auto_change = 0,
    .random_change = 0,
    .period_minutes = 1,
    .timer_enabled = 0,
    .timer_minutes = 60,
};

static control_rgb_t leds[CONTROL_LED_LIMIT];
static uint8_t xy[CONTROL_LED_LIMIT][2];
static control_effect_config_t effect_config[EFFECT_COUNT];
static uint8_t current_effect;
static uint8_t forced_effect;
static bool force_active;
static bool calibration_active;
static uint64_t force_until_us;
static uint64_t next_effect_us;
static uint64_t timer_until_us;
static uint8_t min_x, max_x = 255, min_y, max_y = 255;
static uint8_t map_w = 255, map_h = 255;
static SemaphoreHandle_t core_mutex;
static bool persistence_dirty;

static void lock_core(void) {
    xSemaphoreTake(core_mutex, portMAX_DELAY);
}

static void unlock_core(void) {
    xSemaphoreGive(core_mutex);
}

static void choose_next_effect_locked(void) {
    for (int tries = 0; tries < EFFECT_COUNT; ++tries) {
        if (settings.random_change) current_effect = (uint8_t)(esp_random() % EFFECT_COUNT);
        else current_effect = (uint8_t)((current_effect + 1) % EFFECT_COUNT);
        if (effect_config[current_effect].favorite) break;
    }
    if (settings.auto_change) {
        next_effect_us = esp_timer_get_time() + (uint64_t)settings.period_minutes * 60 * 1000000;
    }
}

esp_err_t control_core_init(const device_config_t *config) {
    if (config == NULL) return ESP_ERR_INVALID_ARG;
    core_mutex = xSemaphoreCreateMutex();
    if (core_mutex == NULL) return ESP_ERR_NO_MEM;
    effect_engine_reset();
    lock_core();
    settings.led_count = config->led_count > 0 && config->led_count <= CONTROL_LED_LIMIT
                             ? config->led_count
                             : LED_DEFAULT_COUNT;
    settings.power = config->power;
    settings.brightness = config->brightness;
    settings.auto_change = config->auto_change;
    settings.random_change = config->random_change;
    settings.period_minutes = config->period_minutes ? config->period_minutes : 1;
    settings.timer_enabled = config->timer_enabled;
    settings.timer_minutes = config->timer_minutes ? config->timer_minutes : 60;
    current_effect = config->current_effect % EFFECT_COUNT;
    memcpy(effect_config, config->effects, sizeof(effect_config));
    memcpy(xy, config->xy, sizeof(xy));
    unlock_core();
    return ESP_OK;
}

void control_core_export_config(device_config_t *config) {
    if (config == NULL) return;
    lock_core();
    config->led_count = settings.led_count;
    config->power = settings.power;
    config->brightness = settings.brightness;
    config->auto_change = settings.auto_change;
    config->random_change = settings.random_change;
    config->period_minutes = settings.period_minutes;
    config->timer_enabled = settings.timer_enabled;
    config->timer_minutes = settings.timer_minutes;
    config->current_effect = current_effect;
    memcpy(config->effects, effect_config, sizeof(effect_config));
    memcpy(config->xy, xy, sizeof(xy));
    unlock_core();
}

bool control_core_take_persistence_dirty(void) {
    lock_core();
    const bool dirty = persistence_dirty;
    persistence_dirty = false;
    unlock_core();
    return dirty;
}

void control_core_start_runtime(void) {
    lock_core();
    if (settings.auto_change)
        next_effect_us = esp_timer_get_time() + (uint64_t)settings.period_minutes * 60 * 1000000;
    if (settings.timer_enabled) {
        timer_until_us = esp_timer_get_time() + (uint64_t)settings.timer_minutes * 60000000;
    }
    unlock_core();
}

control_state_t control_core_get_state(void) {
    lock_core();
    const control_state_t state = {
        .led_count = settings.led_count,
        .power = settings.power,
        .brightness = settings.brightness,
        .auto_change = settings.auto_change,
        .random_change = settings.random_change,
        .period_minutes = settings.period_minutes,
        .timer_enabled = settings.timer_enabled,
        .timer_minutes = settings.timer_minutes,
        .current_effect = force_active ? forced_effect : current_effect,
        .calibration_active = calibration_active,
    };
    unlock_core();
    return state;
}

bool control_core_copy_frame(control_rgb_t *destination, size_t capacity,
                             uint16_t *led_count, uint8_t *brightness) {
    if (destination == NULL || led_count == NULL || brightness == NULL) return false;
    lock_core();
    const uint16_t count = settings.led_count;
    if (capacity < count) {
        unlock_core();
        return false;
    }
    memcpy(destination, leds, count * sizeof(*destination));
    *led_count = count;
    *brightness = settings.brightness;
    unlock_core();
    return true;
}

bool control_core_update_frame(void) {
    lock_core();
    const uint64_t now = esp_timer_get_time();
    if (force_active && now >= force_until_us) {
        force_active = false;
        choose_next_effect_locked();
    }
    if (settings.auto_change && now >= next_effect_us) choose_next_effect_locked();
    if (settings.timer_enabled && now >= timer_until_us) {
        settings.timer_enabled = 0;
        settings.power = 0;
        memset(leds, 0, sizeof(leds));
        persistence_dirty = true;
        unlock_core();
        return true;
    }
    if (!settings.power || calibration_active) {
        unlock_core();
        return false;
    }

    const uint8_t active = force_active ? forced_effect : current_effect;
    const uint8_t scale = effect_config[active].scale;
    const uint8_t speed = effect_config[active].speed;
    effect_engine_render(active, scale, speed, xy, leds, settings.led_count);
    unlock_core();
    return true;
}

void control_core_set_led_count(uint16_t count) {
    if (count == 0 || count > CONTROL_LED_LIMIT) return;
    lock_core();
    settings.led_count = count;
    unlock_core();
}

void control_core_set_power(bool enabled) {
    lock_core();
    settings.power = enabled;
    unlock_core();
}

bool control_core_toggle_power(void) {
    lock_core();
    settings.power = !settings.power;
    const bool enabled = settings.power;
    unlock_core();
    return enabled;
}

void control_core_set_brightness(uint8_t brightness) {
    lock_core();
    settings.brightness = brightness;
    unlock_core();
}

bool control_core_adjust_brightness(int16_t delta) {
    lock_core();
    if (!settings.power) {
        unlock_core();
        return false;
    }
    const int adjusted = settings.brightness + delta;
    const uint8_t brightness = (uint8_t)(adjusted < 0 ? 0 : adjusted > 255 ? 255 : adjusted);
    const bool changed = brightness != settings.brightness;
    settings.brightness = brightness;
    unlock_core();
    return changed;
}

void control_core_set_auto_change(bool enabled) {
    lock_core();
    settings.auto_change = enabled;
    if (enabled) {
        next_effect_us = esp_timer_get_time() + (uint64_t)settings.period_minutes * 60000000;
    }
    unlock_core();
}

void control_core_set_random_change(bool enabled) {
    lock_core();
    settings.random_change = enabled;
    unlock_core();
}

void control_core_set_period_minutes(uint8_t minutes) {
    lock_core();
    settings.period_minutes = minutes ? minutes : 1;
    if (settings.auto_change) {
        next_effect_us = esp_timer_get_time() + (uint64_t)settings.period_minutes * 60000000;
    }
    unlock_core();
}

void control_core_set_timer_enabled(bool enabled) {
    lock_core();
    settings.timer_enabled = enabled;
    timer_until_us = esp_timer_get_time() + (uint64_t)settings.timer_minutes * 60000000;
    unlock_core();
}

void control_core_set_timer_minutes(uint8_t minutes) {
    lock_core();
    settings.timer_minutes = minutes ? minutes : 1;
    if (settings.timer_enabled) {
        timer_until_us = esp_timer_get_time() + (uint64_t)settings.timer_minutes * 60000000;
    }
    unlock_core();
}

void control_core_choose_next_effect(void) {
    lock_core();
    choose_next_effect_locked();
    unlock_core();
}

void control_core_cancel_effect_preview(void) {
    lock_core();
    force_active = false;
    unlock_core();
}

void control_core_preview_effect(uint8_t effect) {
    lock_core();
    force_active = true;
    forced_effect = effect % EFFECT_COUNT;
    force_until_us = esp_timer_get_time() + 30000000;
    unlock_core();
}

bool control_core_get_selected_effect(uint8_t *effect, control_effect_config_t *config) {
    if (effect == NULL || config == NULL) return false;
    lock_core();
    *effect = forced_effect;
    *config = effect_config[forced_effect];
    unlock_core();
    return true;
}

void control_core_set_selected_effect_field(control_effect_field_t field, uint8_t value) {
    lock_core();
    force_active = true;
    force_until_us = esp_timer_get_time() + 30000000;
    switch (field) {
        case CONTROL_EFFECT_FAVORITE: effect_config[forced_effect].favorite = value != 0; break;
        case CONTROL_EFFECT_SCALE: effect_config[forced_effect].scale = value; break;
        case CONTROL_EFFECT_SPEED: effect_config[forced_effect].speed = value; break;
    }
    unlock_core();
}

void control_core_clear_frame(void) {
    lock_core();
    memset(leds, 0, sizeof(leds));
    unlock_core();
}

void control_core_set_startup_test_frame(void) {
    lock_core();
    memset(leds, 0, sizeof(leds));
    if (settings.led_count > 0) leds[0] = (control_rgb_t){255, 0, 0};
    if (settings.led_count > 1) leds[1] = (control_rgb_t){0, 255, 0};
    if (settings.led_count > 2) leds[2] = (control_rgb_t){0, 0, 255};
    unlock_core();
}

void control_core_begin_calibration(void) {
    lock_core();
    calibration_active = true;
    memset(leds, 0, sizeof(leds));
    unlock_core();
}

bool control_core_calibration_show_led(uint16_t index, uint8_t x, uint8_t y) {
    lock_core();
    if (index >= settings.led_count) {
        unlock_core();
        return false;
    }
    if (index > 0) {
        xy[index - 1][0] = x;
        xy[index - 1][1] = y;
    }
    memset(leds, 0, sizeof(leds));
    leds[index] = (control_rgb_t){255, 255, 255};
    unlock_core();
    return true;
}

void control_core_finish_calibration(void) {
    lock_core();
    calibration_active = false;
    min_x = min_y = 255;
    max_x = max_y = 0;
    for (uint16_t i = 0; i < settings.led_count; ++i) {
        if (xy[i][0] < min_x) min_x = xy[i][0];
        if (xy[i][0] > max_x) max_x = xy[i][0];
        if (xy[i][1] < min_y) min_y = xy[i][1];
        if (xy[i][1] > max_y) max_y = xy[i][1];
    }
    map_w = max_x - min_x;
    map_h = max_y - min_y;
    (void)map_w;
    (void)map_h;
    memset(leds, 0, sizeof(leds));
    unlock_core();
}

bool control_core_select_effect(uint8_t effect) {
    if (effect >= EFFECT_COUNT) return false;
    lock_core();
    force_active = false;
    current_effect = effect;
    if (settings.auto_change)
        next_effect_us = esp_timer_get_time() + (uint64_t)settings.period_minutes * 60 * 1000000;
    unlock_core();
    return true;
}

bool control_core_get_effect_config(uint8_t effect, control_effect_config_t *config) {
    if (effect >= EFFECT_COUNT || config == NULL) return false;
    lock_core();
    *config = effect_config[effect];
    unlock_core();
    return true;
}

bool control_core_set_effect_field(uint8_t effect, control_effect_field_t field, uint8_t value) {
    if (effect >= EFFECT_COUNT) return false;
    lock_core();
    switch (field) {
        case CONTROL_EFFECT_FAVORITE: effect_config[effect].favorite = value != 0; break;
        case CONTROL_EFFECT_SCALE: effect_config[effect].scale = value; break;
        case CONTROL_EFFECT_SPEED: effect_config[effect].speed = value; break;
        default:
            unlock_core();
            return false;
    }
    unlock_core();
    return true;
}
