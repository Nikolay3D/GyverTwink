#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "nvs.h"

esp_err_t wifi_service_init(nvs_handle_t storage, const char *device_password);
void wifi_service_start(void);
esp_err_t wifi_service_configure(const char *ssid, const char *password);
bool wifi_service_is_connected(void);
bool wifi_service_is_setup_ap(void);
void wifi_service_get_ip(char *buffer, size_t capacity);
void wifi_service_get_device_id(char *buffer, size_t capacity);
void wifi_service_get_setup_ssid(char *buffer, size_t capacity);
