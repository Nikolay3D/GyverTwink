#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

esp_err_t ota_service_register(httpd_handle_t server);
void ota_service_confirm_running_image(void);
