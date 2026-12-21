#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "esp_http_server.h"
#include "nvs.h"

esp_err_t auth_service_init(nvs_handle_t storage);
const char *auth_service_token(void);
bool auth_service_require(httpd_req_t *request);
