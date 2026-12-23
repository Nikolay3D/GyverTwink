#include "ota_service.h"

#include <stdio.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "GyverTwinkOTA";

static esp_err_t health_handler(httpd_req_t *req) {
    const esp_app_desc_t *app = esp_app_get_description();
    char response[128];
    snprintf(response, sizeof(response), "{\"mode\":\"main\",\"version\":\"%s\"}", app->version);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, response);
}

static esp_err_t enter_recovery_handler(httpd_req_t *req) {
    const esp_partition_t *recovery_partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    if (recovery_partition == NULL || recovery_partition == esp_ota_get_running_partition()) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recovery app is unavailable");
        return ESP_FAIL;
    }

    const esp_err_t err = esp_ota_set_boot_partition(recovery_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not select recovery app: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not select recovery app");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Restarting into recovery app");
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, "Recovery mode is starting. Reconnect to the GyverTwink access point.");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

esp_err_t ota_service_register(httpd_handle_t server) {
    if (server == NULL) return ESP_ERR_INVALID_ARG;

    const httpd_uri_t recovery_uri = {
        .uri = "/api/v1/recovery",
        .method = HTTP_POST,
        .handler = enter_recovery_handler,
        .user_ctx = NULL,
    };
    esp_err_t err = httpd_register_uri_handler(server, &recovery_uri);
    if (err != ESP_OK) return err;

    const httpd_uri_t health_uri = {
        .uri = "/health",
        .method = HTTP_GET,
        .handler = health_handler,
        .user_ctx = NULL,
    };
    err = httpd_register_uri_handler(server, &health_uri);
    if (err == ESP_OK) ESP_LOGI(TAG, "HTTP recovery and health endpoints ready");
    return err;
}

void ota_service_confirm_running_image(void) {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    const esp_err_t err = esp_ota_get_state_partition(running, &state);
    if (err == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Confirming OTA image after startup");
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
    } else if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "Could not read OTA state: %s", esp_err_to_name(err));
    }
}
