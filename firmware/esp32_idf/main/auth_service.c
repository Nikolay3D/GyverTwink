#include "auth_service.h"

#include <string.h>

#include "bootloader_random.h"
#include "esp_log.h"
#include "esp_random.h"

#define AUTH_TOKEN_BYTES 24
#define AUTH_TOKEN_LENGTH (AUTH_TOKEN_BYTES * 2)
#define AUTH_HEADER_CAPACITY (sizeof("Bearer ") - 1 + AUTH_TOKEN_LENGTH + 1)

static const char *TAG = "GyverTwinkAuth";
static char device_token[AUTH_TOKEN_LENGTH + 1];

esp_err_t auth_service_init(nvs_handle_t storage) {
    size_t size = sizeof(device_token);
    if (nvs_get_str(storage, "api_token", device_token, &size) == ESP_OK &&
        size == sizeof(device_token) && strlen(device_token) == AUTH_TOKEN_LENGTH) {
        return ESP_OK;
    }

    static const char hex[] = "0123456789abcdef";
    uint8_t random_bytes[AUTH_TOKEN_BYTES];
    bootloader_random_enable();
    esp_fill_random(random_bytes, sizeof(random_bytes));
    bootloader_random_disable();
    for (size_t i = 0; i < sizeof(random_bytes); ++i) {
        device_token[i * 2] = hex[random_bytes[i] >> 4];
        device_token[i * 2 + 1] = hex[random_bytes[i] & 0x0F];
    }
    device_token[AUTH_TOKEN_LENGTH] = '\0';

    esp_err_t err = nvs_set_str(storage, "api_token", device_token);
    if (err != ESP_OK) return err;
    err = nvs_commit(storage);
    if (err != ESP_OK) return err;

    ESP_LOGW(TAG, "First-time setup password / API token (save securely): %s", device_token);
    return ESP_OK;
}

const char *auth_service_token(void) {
    return device_token;
}

bool auth_service_require(httpd_req_t *request) {
    if (request == NULL) return false;
    const size_t header_size = httpd_req_get_hdr_value_len(request, "Authorization");
    if (header_size != AUTH_HEADER_CAPACITY - 1) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer realm=\"GyverTwink\"");
        httpd_resp_send_err(request, HTTPD_401_UNAUTHORIZED, "Bearer token required");
        return false;
    }

    char header[AUTH_HEADER_CAPACITY];
    if (httpd_req_get_hdr_value_str(request, "Authorization", header, sizeof(header)) != ESP_OK ||
        memcmp(header, "Bearer ", sizeof("Bearer ") - 1) != 0) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer realm=\"GyverTwink\"");
        httpd_resp_send_err(request, HTTPD_401_UNAUTHORIZED, "Bearer token required");
        return false;
    }

    const char *provided = header + sizeof("Bearer ") - 1;
    uint8_t difference = 0;
    for (size_t i = 0; i < AUTH_TOKEN_LENGTH; ++i)
        difference |= (uint8_t)provided[i] ^ (uint8_t)device_token[i];
    if (difference != 0) {
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Bearer realm=\"GyverTwink\"");
        httpd_resp_send_err(request, HTTPD_401_UNAUTHORIZED, "Invalid bearer token");
        return false;
    }
    return true;
}
