#include "control_api.h"

#include <stdlib.h>
#include <string.h>

#include "auth_service.h"
#include "cJSON.h"
#include "control_core.h"
#include "esp_log.h"
#include "wifi_service.h"

#define API_MAX_BODY_SIZE 1024

static const char *TAG = "GyverTwinkAPI";
static control_api_save_fn save_settings;
static control_api_present_fn present_frame;

static esp_err_t send_json(httpd_req_t *request, cJSON *json) {
    char *body = cJSON_PrintUnformatted(json);
    if (body == NULL) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not serialize response");
        return ESP_FAIL;
    }
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    const esp_err_t err = httpd_resp_sendstr(request, body);
    free(body);
    return err;
}

static cJSON *read_json(httpd_req_t *request) {
    if (request->content_len <= 0 || request->content_len > API_MAX_BODY_SIZE) {
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid JSON body size");
        return NULL;
    }
    char *body = calloc((size_t)request->content_len + 1, 1);
    if (body == NULL) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return NULL;
    }
    size_t received_total = 0;
    while (received_total < (size_t)request->content_len) {
        const int received = httpd_req_recv(request, body + received_total,
                                            (size_t)request->content_len - received_total);
        if (received <= 0) {
            free(body);
            httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Request body interrupted");
            return NULL;
        }
        received_total += (size_t)received;
    }
    cJSON *json = cJSON_Parse(body);
    free(body);
    if (json == NULL) httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Malformed JSON");
    return json;
}

static esp_err_t status_handler(httpd_req_t *request) {
    if (!auth_service_require(request)) return ESP_FAIL;
    const control_state_t state = control_core_get_state();
    control_effect_config_t effect_config;
    (void)control_core_get_effect_config(state.current_effect, &effect_config);
    char id[16];
    char ip[16];
    char ap_ssid[32];
    wifi_service_get_device_id(id, sizeof(id));
    wifi_service_get_ip(ip, sizeof(ip));
    wifi_service_get_setup_ssid(ap_ssid, sizeof(ap_ssid));

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    cJSON_AddStringToObject(root, "device_id", id);
    cJSON_AddBoolToObject(root, "power", state.power != 0);
    cJSON_AddNumberToObject(root, "brightness", state.brightness);
    cJSON_AddNumberToObject(root, "led_count", state.led_count);
    cJSON_AddNumberToObject(root, "effect", state.current_effect);
    cJSON_AddNumberToObject(root, "effect_speed", effect_config.speed);
    cJSON_AddNumberToObject(root, "effect_scale", effect_config.scale);
    cJSON_AddBoolToObject(root, "effect_favorite", effect_config.favorite != 0);
    cJSON_AddBoolToObject(root, "auto_change", state.auto_change != 0);
    cJSON_AddBoolToObject(root, "random_change", state.random_change != 0);
    cJSON_AddNumberToObject(root, "period_minutes", state.period_minutes);
    cJSON_AddBoolToObject(root, "timer_enabled", state.timer_enabled != 0);
    cJSON_AddNumberToObject(root, "timer_minutes", state.timer_minutes);
    cJSON_AddBoolToObject(root, "calibration_active", state.calibration_active);
    cJSON_AddBoolToObject(root, "wifi_connected", wifi_service_is_connected());
    cJSON_AddBoolToObject(root, "setup_mode", wifi_service_is_setup_ap());
    cJSON_AddStringToObject(root, "ip", ip);
    if (wifi_service_is_setup_ap()) cJSON_AddStringToObject(root, "setup_ssid", ap_ssid);
    const esp_err_t err = send_json(request, root);
    cJSON_Delete(root);
    return err;
}

static esp_err_t effects_handler(httpd_req_t *request) {
    if (!auth_service_require(request)) return ESP_FAIL;
    cJSON *root = cJSON_CreateObject();
    cJSON *effects = cJSON_CreateArray();
    if (root == NULL || effects == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(effects);
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    cJSON_AddItemToObject(root, "effects", effects);
    for (uint8_t id = 0; id < CONTROL_EFFECT_COUNT; ++id) {
        control_effect_config_t config;
        if (!control_core_get_effect_config(id, &config)) continue;
        cJSON *effect = cJSON_CreateObject();
        if (effect == NULL) continue;
        cJSON_AddNumberToObject(effect, "id", id);
        cJSON_AddNumberToObject(effect, "speed", config.speed);
        cJSON_AddNumberToObject(effect, "scale", config.scale);
        cJSON_AddBoolToObject(effect, "favorite", config.favorite != 0);
        cJSON_AddItemToArray(effects, effect);
    }
    const esp_err_t err = send_json(request, root);
    cJSON_Delete(root);
    return err;
}

static bool read_boolean(cJSON *json, const char *name, bool *value) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, name);
    if (!cJSON_IsBool(item)) return false;
    *value = cJSON_IsTrue(item);
    return true;
}

static bool read_byte(cJSON *json, const char *name, uint8_t *value) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, name);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 || item->valuedouble > 255 ||
        item->valuedouble != (double)item->valueint) return false;
    *value = (uint8_t)item->valueint;
    return true;
}

static bool read_led_count(cJSON *json, uint16_t *value) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(json, "value");
    if (!cJSON_IsNumber(item) || item->valuedouble < 1 || item->valuedouble > CONTROL_LED_LIMIT ||
        item->valuedouble != (double)item->valueint) return false;
    *value = (uint16_t)item->valueint;
    return true;
}

static esp_err_t command_handler(httpd_req_t *request) {
    if (!auth_service_require(request)) return ESP_FAIL;
    cJSON *root = read_json(request);
    if (root == NULL) return ESP_FAIL;
    const cJSON *name_item = cJSON_GetObjectItemCaseSensitive(root, "command");
    const cJSON *value_item = cJSON_GetObjectItemCaseSensitive(root, "value");
    if (!cJSON_IsString(name_item) || name_item->valuestring == NULL) {
        cJSON_Delete(root);
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Command is required");
        return ESP_FAIL;
    }

    const char *command = name_item->valuestring;
    bool valid = true;
    bool boolean_value;
    uint8_t byte_value;
    uint16_t led_count;
    const control_state_t state = control_core_get_state();
    if (strcmp(command, "power") == 0) {
        valid = cJSON_IsBool(value_item);
        if (valid) control_core_set_power(cJSON_IsTrue(value_item));
    } else if (strcmp(command, "brightness") == 0) {
        valid = read_byte(root, "value", &byte_value);
        if (valid) control_core_set_brightness(byte_value);
    } else if (strcmp(command, "led_count") == 0) {
        valid = read_led_count(root, &led_count);
        if (valid) control_core_set_led_count(led_count);
    } else if (strcmp(command, "effect") == 0) {
        valid = read_byte(root, "value", &byte_value) && byte_value < CONTROL_EFFECT_COUNT;
        if (valid) valid = control_core_select_effect(byte_value);
    } else if (strcmp(command, "effect_speed") == 0 || strcmp(command, "effect_scale") == 0 ||
               strcmp(command, "effect_favorite") == 0) {
        control_effect_field_t field = CONTROL_EFFECT_SPEED;
        if (strcmp(command, "effect_scale") == 0) field = CONTROL_EFFECT_SCALE;
        if (strcmp(command, "effect_favorite") == 0) field = CONTROL_EFFECT_FAVORITE;
        valid = read_byte(root, "value", &byte_value);
        if (valid) valid = control_core_set_effect_field(state.current_effect, field, byte_value);
    } else if (strcmp(command, "next_effect") == 0) {
        control_core_choose_next_effect();
    } else if (strcmp(command, "auto_change") == 0) {
        valid = read_boolean(root, "value", &boolean_value);
        if (valid) control_core_set_auto_change(boolean_value);
    } else if (strcmp(command, "random_change") == 0) {
        valid = read_boolean(root, "value", &boolean_value);
        if (valid) control_core_set_random_change(boolean_value);
    } else if (strcmp(command, "period_minutes") == 0) {
        valid = read_byte(root, "value", &byte_value);
        if (valid) control_core_set_period_minutes(byte_value);
    } else if (strcmp(command, "timer_enabled") == 0) {
        valid = read_boolean(root, "value", &boolean_value);
        if (valid) control_core_set_timer_enabled(boolean_value);
    } else if (strcmp(command, "timer_minutes") == 0) {
        valid = read_byte(root, "value", &byte_value);
        if (valid) control_core_set_timer_minutes(byte_value);
    } else {
        valid = false;
    }
    cJSON_Delete(root);

    if (!valid) {
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid command or value");
        return ESP_FAIL;
    }
    if (!control_core_get_state().power) {
        control_core_clear_frame();
        if (present_frame != NULL) present_frame(true, 255);
    }
    if (save_settings != NULL) save_settings();
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, "{\"ok\":true}");
}

static esp_err_t wifi_handler(httpd_req_t *request) {
    if (!auth_service_require(request)) return ESP_FAIL;
    cJSON *root = read_json(request);
    if (root == NULL) return ESP_FAIL;
    const cJSON *ssid_item = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    const cJSON *password_item = cJSON_GetObjectItemCaseSensitive(root, "password");
    if (!cJSON_IsString(ssid_item) || !cJSON_IsString(password_item) ||
        ssid_item->valuestring == NULL || password_item->valuestring == NULL ||
        strlen(ssid_item->valuestring) == 0 || strlen(ssid_item->valuestring) > 32 ||
        strlen(password_item->valuestring) > 63 ||
        (strlen(password_item->valuestring) > 0 && strlen(password_item->valuestring) < 8)) {
        cJSON_Delete(root);
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
        return ESP_FAIL;
    }
    const esp_err_t err = wifi_service_configure(ssid_item->valuestring, password_item->valuestring);
    cJSON_Delete(root);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not configure home Wi-Fi: %s", esp_err_to_name(err));
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save Wi-Fi settings");
        return ESP_FAIL;
    }
    httpd_resp_set_status(request, "202 Accepted");
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, "{\"ok\":true,\"status\":\"connecting\"}");
}

esp_err_t control_api_register(httpd_handle_t server,
                               control_api_save_fn save_callback,
                               control_api_present_fn present_callback) {
    if (server == NULL || save_callback == NULL || present_callback == NULL)
        return ESP_ERR_INVALID_ARG;
    save_settings = save_callback;
    present_frame = present_callback;

    const httpd_uri_t routes[] = {
        {.uri = "/api/v1/status", .method = HTTP_GET, .handler = status_handler},
        {.uri = "/api/v1/effects", .method = HTTP_GET, .handler = effects_handler},
        {.uri = "/api/v1/command", .method = HTTP_POST, .handler = command_handler},
        {.uri = "/api/v1/wifi", .method = HTTP_POST, .handler = wifi_handler},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        const esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) return err;
    }
    ESP_LOGI(TAG, "HTTP API v1 ready");
    return ESP_OK;
}
