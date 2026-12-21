#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"
#include "nvs.h"

esp_err_t wifi_service_init(nvs_handle_t storage);
void wifi_service_start(void);
esp_err_t wifi_service_register_setup_handler(httpd_handle_t server);
uint8_t wifi_service_ap_last_octet(void);
