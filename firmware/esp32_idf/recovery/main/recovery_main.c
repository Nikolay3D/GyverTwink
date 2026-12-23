#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifndef CONFIG_GYVERTWINK_SETUP_PASSWORD
#error "Set CONFIG_GYVERTWINK_SETUP_PASSWORD in menuconfig before building recovery"
#endif

_Static_assert(sizeof(CONFIG_GYVERTWINK_SETUP_PASSWORD) - 1 >= 8 &&
               sizeof(CONFIG_GYVERTWINK_SETUP_PASSWORD) - 1 <= 63,
               "Recovery AP password must have 8 to 63 characters");

#define OTA_BUFFER_SIZE 4096

static const char *TAG = "GyverTwinkRecovery";
static httpd_handle_t http_server;
static char setup_ssid[32];

static const char recovery_page[] =
    "<!doctype html><html lang='ru'><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>GyverTwink Recovery</title>"
    "<style>body{font:18px system-ui;max-width:640px;margin:2em auto;padding:0 1em;background:#101318;color:#eef1f7}"
    "section{background:#1b2029;padding:1.2em;border-radius:12px}input,button{font:inherit;padding:.7em;margin-top:.7em;width:100%;box-sizing:border-box}"
    "button{background:#76a7ff;border:0;border-radius:8px;font-weight:700}.status{color:#a9d8b2}</style>"
    "<h1>GyverTwink</h1><section><h2>Восстановление прошивки</h2>"
    "<p>Выбери подписанный файл ESP-IDF .bin. Recovery запишет основную прошивку и перезапустит плату.</p>"
    "<input id='file' type='file' accept='.bin,application/octet-stream'>"
    "<button id='upload'>Загрузить прошивку</button><p id='status' class='status'></p></section>"
    "<script>document.getElementById('upload').onclick=async()=>{const f=document.getElementById('file').files[0];"
    "const s=document.getElementById('status');if(!f){s.textContent='Сначала выбери .bin файл.';return;}"
    "s.textContent='Загружаю '+f.name+'…';try{const r=await fetch('/ota',{method:'POST',headers:{'Content-Type':'application/octet-stream'},body:f});"
    "if(!r.ok)throw Error(await r.text());s.textContent=await r.text();}catch(e){s.textContent=e.message;}};</script></html>";

static esp_err_t index_handler(httpd_req_t *request) {
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_send(request, recovery_page, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t health_handler(httpd_req_t *request) {
    const esp_app_desc_t *app = esp_app_get_description();
    char response[128];
    snprintf(response, sizeof(response), "{\"mode\":\"recovery\",\"version\":\"%s\"}", app->version);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, response);
}

static esp_err_t ota_upload_handler(httpd_req_t *request) {
    const esp_partition_t *main_partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
    if (main_partition == NULL || main_partition == esp_ota_get_running_partition()) {
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Main partition is unavailable");
        return ESP_FAIL;
    }
    if (request->content_len <= 0 || (size_t)request->content_len > main_partition->size) {
        httpd_resp_send_err(request, HTTPD_413_CONTENT_TOO_LARGE, "Invalid firmware size");
        return ESP_FAIL;
    }

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(main_partition, (size_t)request->content_len, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start firmware update");
        return ESP_FAIL;
    }

    uint8_t buffer[OTA_BUFFER_SIZE];
    int remaining = request->content_len;
    while (remaining > 0) {
        const size_t to_read = remaining < (int)sizeof(buffer) ? (size_t)remaining : sizeof(buffer);
        const int received = httpd_req_recv(request, (char *)buffer, to_read);
        if (received <= 0) {
            ESP_LOGE(TAG, "Firmware upload was interrupted");
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Firmware upload interrupted");
            return ESP_FAIL;
        }
        err = esp_ota_write(ota_handle, buffer, (size_t)received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not write firmware");
            return ESP_FAIL;
        }
        remaining -= received;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Firmware validation failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid or unsigned ESP32 firmware");
        return ESP_FAIL;
    }
    err = esp_ota_set_boot_partition(main_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not select main firmware: %s", esp_err_to_name(err));
        httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not select main firmware");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Verified main firmware at 0x%08" PRIx32, main_partition->address);
    httpd_resp_set_type(request, "text/plain");
    httpd_resp_sendstr(request, "Подпись проверена. Перезапускаю основную прошивку.");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

static void wifi_start_recovery_ap(void) {
    uint8_t mac[6] = {0};
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    snprintf(setup_ssid, sizeof(setup_ssid), "GyverTwink-%02X%02X%02X", mac[3], mac[4], mac[5]);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_ap() ? ESP_OK : ESP_FAIL);

    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_init.nvs_enable = 0;
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));

    wifi_config_t ap_config = {0};
    strlcpy((char *)ap_config.ap.ssid, setup_ssid, sizeof(ap_config.ap.ssid));
    strlcpy((char *)ap_config.ap.password, CONFIG_GYVERTWINK_SETUP_PASSWORD,
            sizeof(ap_config.ap.password));
    ap_config.ap.ssid_len = strlen(setup_ssid);
    ap_config.ap.channel = 1;
    ap_config.ap.max_connection = 2;
    ap_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Recovery AP %s ready at 192.168.4.1", setup_ssid);
}

static void http_server_start(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    ESP_ERROR_CHECK(httpd_start(&http_server, &config));

    const httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_handler,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(http_server, &index_uri));

    const httpd_uri_t health_uri = {
        .uri = "/health",
        .method = HTTP_GET,
        .handler = health_handler,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(http_server, &health_uri));

    const httpd_uri_t ota_uri = {
        .uri = "/ota",
        .method = HTTP_POST,
        .handler = ota_upload_handler,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(http_server, &ota_uri));
}

void app_main(void) {
    wifi_start_recovery_ap();
    http_server_start();
    ESP_LOGI(TAG, "Open http://192.168.4.1 to install the main firmware");
}
