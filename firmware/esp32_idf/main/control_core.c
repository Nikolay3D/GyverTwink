#include "control_core.h"

#include <math.h>
#include <string.h>

#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define LED_DEFAULT_COUNT 50
#define PALETTE_COUNT 11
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
static uint8_t phase;
static uint8_t previous_effect = 255;
static uint8_t fade_frames;
static uint8_t min_x, max_x = 255, min_y, max_y = 255;
static uint8_t map_w = 255, map_h = 255;
static nvs_handle_t nvs_storage;
static SemaphoreHandle_t core_mutex;

static const control_rgb_t palette_stops[PALETTE_COUNT][5] = {
    {{255, 0, 0}, {255, 255, 0}, {0, 255, 0}, {0, 0, 255}, {255, 0, 255}},
    {{255, 0, 0}, {255, 128, 0}, {255, 255, 0}, {0, 255, 80}, {0, 64, 255}},
    {{0, 0, 0}, {100, 0, 0}, {255, 35, 0}, {255, 160, 0}, {255, 255, 80}},
    {{0, 0, 80}, {110, 0, 110}, {255, 20, 70}, {255, 120, 0}, {255, 230, 100}},
    {{0, 0, 120}, {0, 90, 255}, {140, 0, 180}, {255, 20, 30}, {255, 120, 0}},
    {{70, 0, 25}, {180, 15, 15}, {255, 85, 15}, {255, 190, 60}, {255, 245, 180}},
    {{0, 20, 100}, {0, 120, 210}, {30, 210, 230}, {150, 235, 255}, {245, 255, 255}},
    {{25, 0, 70}, {100, 0, 150}, {230, 0, 90}, {255, 90, 10}, {255, 245, 20}},
    {{40, 0, 55}, {150, 0, 100}, {255, 20, 160}, {255, 130, 210}, {255, 230, 245}},
    {{0, 20, 55}, {0, 220, 220}, {25, 30, 150}, {180, 0, 220}, {255, 30, 150}},
    {{80, 0, 0}, {255, 0, 0}, {255, 90, 90}, {255, 255, 255}, {255, 0, 0}},
};

static void lock_core(void) {
    xSemaphoreTake(core_mutex, portMAX_DELAY);
}

static void unlock_core(void) {
    xSemaphoreGive(core_mutex);
}

static control_rgb_t mix(control_rgb_t a, control_rgb_t b, uint8_t amount) {
    control_rgb_t out = {
        .r = (uint8_t)(((uint16_t)a.r * (255 - amount) + (uint16_t)b.r * amount) / 255),
        .g = (uint8_t)(((uint16_t)a.g * (255 - amount) + (uint16_t)b.g * amount) / 255),
        .b = (uint8_t)(((uint16_t)a.b * (255 - amount) + (uint16_t)b.b * amount) / 255),
    };
    return out;
}

static control_rgb_t palette_color(uint8_t palette, uint8_t index) {
    if (palette == 0) {
        const uint8_t region = index / 43;
        const uint8_t offset = (index - region * 43) * 6;
        switch (region) {
            case 0: return (control_rgb_t){255, offset, 0};
            case 1: return (control_rgb_t){(uint8_t)(255 - offset), 255, 0};
            case 2: return (control_rgb_t){0, 255, offset};
            case 3: return (control_rgb_t){0, (uint8_t)(255 - offset), 255};
            case 4: return (control_rgb_t){offset, 0, 255};
            default: return (control_rgb_t){255, 0, (uint8_t)(255 - offset)};
        }
    }
    if (palette == 1) {
        const uint8_t band = index & 0x30;
        return palette_color(0, band == 0 ? 0 : (uint8_t)(band + 15));
    }
    const uint16_t scaled = (uint16_t)index * 4;
    const uint8_t stop = scaled >> 8;
    const uint8_t amount = scaled & 0xff;
    return mix(palette_stops[palette % PALETTE_COUNT][stop],
               palette_stops[palette % PALETTE_COUNT][stop + 1], amount);
}

static uint8_t noise_index(uint8_t x, uint8_t y, uint8_t t) {
    const float a = sinf((x + t) * 0.045f);
    const float b = sinf((y - t * 2) * 0.055f);
    const float c = sinf((x + y + t * 3) * 0.021f);
    float value = (a + b + c + 3.0f) * (255.0f / 6.0f);
    if (value < 0) value = 0;
    if (value > 255) value = 255;
    return (uint8_t)value;
}

static void save_locked(void) {
    nvs_set_u16(nvs_storage, "led_count", settings.led_count);
    nvs_set_u8(nvs_storage, "power", settings.power);
    nvs_set_u8(nvs_storage, "brightness", settings.brightness);
    nvs_set_u8(nvs_storage, "auto", settings.auto_change);
    nvs_set_u8(nvs_storage, "random", settings.random_change);
    nvs_set_u8(nvs_storage, "period", settings.period_minutes);
    nvs_set_u8(nvs_storage, "timer_on", settings.timer_enabled);
    nvs_set_u8(nvs_storage, "timer_min", settings.timer_minutes);
    nvs_set_blob(nvs_storage, "effects", effect_config, sizeof(effect_config));
    nvs_set_blob(nvs_storage, "xy", xy, sizeof(xy));
    ESP_ERROR_CHECK(nvs_commit(nvs_storage));
}

static void load_locked(void) {
    uint16_t count = LED_DEFAULT_COUNT;
    uint8_t byte_value;
    if (nvs_get_u16(nvs_storage, "led_count", &count) == ESP_OK &&
        count > 0 && count <= CONTROL_LED_LIMIT) {
        settings.led_count = count;
    }
#define LOAD_U8(key, field) do { \
        if (nvs_get_u8(nvs_storage, key, &byte_value) == ESP_OK) settings.field = byte_value; \
    } while (0)
    LOAD_U8("power", power);
    LOAD_U8("brightness", brightness);
    LOAD_U8("auto", auto_change);
    LOAD_U8("random", random_change);
    LOAD_U8("period", period_minutes);
    LOAD_U8("timer_on", timer_enabled);
    LOAD_U8("timer_min", timer_minutes);
#undef LOAD_U8

    size_t size = sizeof(effect_config);
    if (nvs_get_blob(nvs_storage, "effects", effect_config, &size) != ESP_OK ||
        size != sizeof(effect_config)) {
        for (int i = 0; i < EFFECT_COUNT; ++i) {
            effect_config[i] = (control_effect_config_t){.favorite = 1, .scale = 50, .speed = 150};
        }
    }

    size = sizeof(xy);
    if (nvs_get_blob(nvs_storage, "xy", xy, &size) != ESP_OK || size != sizeof(xy)) {
        for (uint16_t i = 0; i < CONTROL_LED_LIMIT; ++i) {
            xy[i][0] = (uint8_t)((uint32_t)i * 255 / (CONTROL_LED_LIMIT - 1));
            xy[i][1] = 128;
        }
    }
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

esp_err_t control_core_init(nvs_handle_t storage) {
    core_mutex = xSemaphoreCreateMutex();
    if (core_mutex == NULL) return ESP_ERR_NO_MEM;
    nvs_storage = storage;
    lock_core();
    load_locked();
    unlock_core();
    return ESP_OK;
}

void control_core_start_runtime(void) {
    lock_core();
    current_effect = 0;
    choose_next_effect_locked();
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

bool control_core_render_frame(void) {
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
        save_locked();
        unlock_core();
        return true;
    }
    if (!settings.power || calibration_active) {
        unlock_core();
        return false;
    }

    const uint8_t active = force_active ? forced_effect : current_effect;
    const uint8_t palette = active % PALETTE_COUNT;
    const uint8_t scale = effect_config[active].scale;
    const uint8_t speed = effect_config[active].speed;
    if (previous_effect != active) {
        previous_effect = active;
        fade_frames = 25;
    }

    for (uint16_t i = 0; i < settings.led_count; ++i) {
        uint8_t index;
        if (active < PALETTE_COUNT) {
            index = (uint8_t)(phase + ((uint16_t)xy[i][0] * scale / 100) +
                              ((uint16_t)xy[i][1] * scale / 180));
        } else {
            index = noise_index((uint8_t)(xy[i][0] * scale / 10),
                                (uint8_t)(xy[i][1] * scale / 10), phase);
        }
        const control_rgb_t next = palette_color(palette, index);
        leds[i] = fade_frames ? mix(leds[i], next, 40) : next;
    }
    if (fade_frames) --fade_frames;
    phase = (uint8_t)(phase + ((int)speed - 128) / 10);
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
    save_locked();
    memset(leds, 0, sizeof(leds));
    unlock_core();
}

void control_core_save(void) {
    lock_core();
    save_locked();
    unlock_core();
}
