#include "settings_store.h"

#include <string.h>

static nvs_handle_t nvs_storage;

esp_err_t settings_store_init(nvs_handle_t storage) {
    nvs_storage = storage;
    return ESP_OK;
}

esp_err_t settings_store_load(device_config_t *config) {
    if (config == NULL) return ESP_ERR_INVALID_ARG;

    memset(config, 0, sizeof(*config));
    config->led_count = 50;
    config->power = 1;
    config->brightness = 100;
    config->period_minutes = 1;
    config->timer_minutes = 60;
    for (int i = 0; i < CONTROL_EFFECT_COUNT; ++i) {
        config->effects[i] = (control_effect_config_t){.favorite = 1, .scale = 50, .speed = 150};
    }
    for (uint16_t i = 0; i < CONTROL_LED_LIMIT; ++i) {
        config->xy[i][0] = (uint8_t)((uint32_t)i * 255 / (CONTROL_LED_LIMIT - 1));
        config->xy[i][1] = 128;
    }

    uint16_t count = config->led_count;
    if (nvs_get_u16(nvs_storage, "led_count", &count) == ESP_OK &&
        count > 0 && count <= CONTROL_LED_LIMIT) {
        config->led_count = count;
    }

    uint8_t *settings[] = {
        &config->power, &config->brightness, &config->auto_change, &config->random_change,
        &config->period_minutes, &config->timer_enabled, &config->timer_minutes,
        &config->current_effect,
    };
    const char *keys[] = {"power", "brightness", "auto", "random", "period", "timer_on", "timer_min", "effect_id"};
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i)
        (void)nvs_get_u8(nvs_storage, keys[i], settings[i]);

    size_t size = sizeof(config->effects);
    if (nvs_get_blob(nvs_storage, "effects", config->effects, &size) != ESP_OK ||
        size != sizeof(config->effects)) {
        for (int i = 0; i < CONTROL_EFFECT_COUNT; ++i) {
            config->effects[i] = (control_effect_config_t){.favorite = 1, .scale = 50, .speed = 150};
        }
    }

    size = sizeof(config->xy);
    if (nvs_get_blob(nvs_storage, "xy", config->xy, &size) != ESP_OK || size != sizeof(config->xy)) {
        for (uint16_t i = 0; i < CONTROL_LED_LIMIT; ++i) {
            config->xy[i][0] = (uint8_t)((uint32_t)i * 255 / (CONTROL_LED_LIMIT - 1));
            config->xy[i][1] = 128;
        }
    }
    return ESP_OK;
}

esp_err_t settings_store_save(const device_config_t *config) {
    if (config == NULL) return ESP_ERR_INVALID_ARG;

    esp_err_t err = nvs_set_u16(nvs_storage, "led_count", config->led_count);
    if (err != ESP_OK) return err;
    const uint8_t values[] = {
        config->power, config->brightness, config->auto_change, config->random_change,
        config->period_minutes, config->timer_enabled, config->timer_minutes,
        config->current_effect,
    };
    const char *keys[] = {"power", "brightness", "auto", "random", "period", "timer_on", "timer_min", "effect_id"};
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        err = nvs_set_u8(nvs_storage, keys[i], values[i]);
        if (err != ESP_OK) return err;
    }
    err = nvs_set_blob(nvs_storage, "effects", config->effects, sizeof(config->effects));
    if (err != ESP_OK) return err;
    err = nvs_set_blob(nvs_storage, "xy", config->xy, sizeof(config->xy));
    if (err != ESP_OK) return err;
    return nvs_commit(nvs_storage);
}
