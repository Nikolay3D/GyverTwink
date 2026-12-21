#pragma once

#include "device_config.h"
#include "esp_err.h"
#include "nvs.h"

esp_err_t settings_store_init(nvs_handle_t storage);
esp_err_t settings_store_load(device_config_t *config);
esp_err_t settings_store_save(const device_config_t *config);
