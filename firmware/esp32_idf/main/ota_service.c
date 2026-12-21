#include "ota_service.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdint.h>

#include "auth_service.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "GyverTwinkOTA";

static esp_err_t health_handler(httpd_req_t *req) {
    const esp_app_desc_t *app = esp_app_get_description();
    char response[96];
    snprintf(response, sizeof(response), "GyverTwink %s", app->version);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, response);
}

static esp_err_t ota_upload_handler(httpd_req_t *req) {
    if (!auth_service_require(req)) return ESP_FAIL;

    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    if (update_partition == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition");
        return ESP_FAIL;
    }
    if (req->content_len <= 0 || (size_t)req->content_len > update_partition->size) {
        httpd_resp_send_err(req, HTTPD_413_CONTENT_TOO_LARGE, "Invalid firmware size");
        return ESP_FAIL;
    }

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_partition, (size_t)req->content_len, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start OTA");
        return ESP_FAIL;
    }

    char buffer[4096];
    int remaining = req->content_len;
    while (remaining > 0) {
        const size_t to_read = remaining < (int)sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        const int received = httpd_req_recv(req, buffer, to_read);
        if (received <= 0) {
            ESP_LOGE(TAG, "OTA upload interrupted while receiving firmware");
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "Firmware upload interrupted");
            return ESP_FAIL;
        }
        err = esp_ota_write(ota_handle, buffer, received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not write firmware");
            return ESP_FAIL;
        }
        remaining -= received;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA image validation failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid ESP32 firmware image");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not select firmware");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA image verified; restarting into partition at 0x%08" PRIx32,
             update_partition->address);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, "Firmware accepted. ESP32 is restarting.");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

esp_err_t ota_service_register(httpd_handle_t server) {
    if (server == NULL) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t ota_upload_uri = {
        .uri = "/ota",
        .method = HTTP_POST,
        .handler = ota_upload_handler,
        .user_ctx = NULL,
    };
    esp_err_t err = httpd_register_uri_handler(server, &ota_upload_uri);
    if (err != ESP_OK) return err;

    const httpd_uri_t health_uri = {
        .uri = "/health",
        .method = HTTP_GET,
        .handler = health_handler,
        .user_ctx = NULL,
    };
    err = httpd_register_uri_handler(server, &health_uri);
    if (err == ESP_OK) ESP_LOGI(TAG, "HTTP OTA and health endpoints ready");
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
