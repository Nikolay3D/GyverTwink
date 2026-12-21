#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"

typedef void (*control_api_save_fn)(void);
typedef void (*control_api_present_fn)(bool override_brightness, uint8_t brightness);

esp_err_t control_api_register(httpd_handle_t server,
                               control_api_save_fn save_settings,
                               control_api_present_fn present_frame);
