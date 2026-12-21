#include "wifi_service.h"

#include <stdbool.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"

#define AP_SSID "GyverTwink"
#define AP_PASSWORD "12345678"
#define HOME_SSID_MAX 32
#define HOME_PASSWORD_MAX 63

static const char *TAG = "GyverTwinkWiFi";
static esp_netif_t *ap_netif;
static nvs_handle_t nvs_storage;
static char home_ssid[HOME_SSID_MAX + 1];
static char home_password[HOME_PASSWORD_MAX + 1];
static volatile bool home_wifi_connected;
static volatile bool station_configured;

esp_err_t wifi_service_init(nvs_handle_t storage) {
    nvs_storage = storage;
    size_t value_size = sizeof(home_ssid);
    if (nvs_get_str(nvs_storage, "wifi_ssid", home_ssid, &value_size) != ESP_OK)
        home_ssid[0] = '\0';
    value_size = sizeof(home_password);
    if (nvs_get_str(nvs_storage, "wifi_pass", home_password, &value_size) != ESP_OK)
        home_password[0] = '\0';
    station_configured = home_ssid[0] != '\0';
    return ESP_OK;
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data) {
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START && station_configured) {
        ESP_LOGI(TAG, "Connecting to home Wi-Fi '%s'", home_ssid);
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        home_wifi_connected = false;
        if (station_configured) {
            ESP_LOGW(TAG, "Home Wi-Fi disconnected; retrying");
            const esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) ESP_LOGW(TAG, "Wi-Fi reconnect request failed: %s", esp_err_to_name(err));
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
        home_wifi_connected = true;
        ESP_LOGI(TAG, "Connected to home Wi-Fi; IP: " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

static esp_err_t save_home_wifi_and_connect(const char *ssid, const char *password) {
    station_configured = false;
    home_wifi_connected = false;
    strlcpy(home_ssid, ssid, sizeof(home_ssid));
    strlcpy(home_password, password, sizeof(home_password));

    esp_err_t err = nvs_set_str(nvs_storage, "wifi_ssid", home_ssid);
    if (err != ESP_OK) return err;
    err = nvs_set_str(nvs_storage, "wifi_pass", home_password);
    if (err != ESP_OK) return err;
    err = nvs_commit(nvs_storage);
    if (err != ESP_OK) return err;

    wifi_config_t station_config = {0};
    memcpy(station_config.sta.ssid, home_ssid, strlen(home_ssid));
    memcpy(station_config.sta.password, home_password, strlen(home_password));
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) return err;
    err = esp_wifi_set_config(WIFI_IF_STA, &station_config);
    if (err != ESP_OK) return err;

    station_configured = true;
    ESP_LOGI(TAG, "Saved home Wi-Fi credentials for '%s'", home_ssid);
    return esp_wifi_connect();
}

void wifi_service_start(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ap_netif = esp_netif_create_default_wifi_ap();
    (void)esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    wifi_config_t wifi_config = {0};
    memcpy(wifi_config.ap.ssid, AP_SSID, sizeof(AP_SSID) - 1);
    memcpy(wifi_config.ap.password, AP_PASSWORD, sizeof(AP_PASSWORD) - 1);
    wifi_config.ap.ssid_len = sizeof(AP_SSID) - 1;
    wifi_config.ap.channel = 1;
    wifi_config.ap.max_connection = 4;
    wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_mode(station_configured ? WIFI_MODE_APSTA : WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    if (station_configured) {
        wifi_config_t station_config = {0};
        memcpy(station_config.sta.ssid, home_ssid, strlen(home_ssid));
        memcpy(station_config.sta.password, home_password, strlen(home_password));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &station_config));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    esp_netif_ip_info_t ip_info;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(ap_netif, &ip_info));
    ESP_LOGI(TAG, "Wi-Fi AP '%s' ready at " IPSTR, AP_SSID, IP2STR(&ip_info.ip));
    if (station_configured) ESP_LOGI(TAG, "Trying saved home Wi-Fi '%s'", home_ssid);
}

static esp_err_t wifi_config_handler(httpd_req_t *req) {
    uint8_t body[2 + HOME_SSID_MAX + HOME_PASSWORD_MAX];
    if (req->content_len < 2 || req->content_len > sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
        return ESP_FAIL;
    }

    size_t received_total = 0;
    while (received_total < req->content_len) {
        const int received = httpd_req_recv(req, (char *)body + received_total,
                                            req->content_len - received_total);
        if (received <= 0) {
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "Wi-Fi settings upload interrupted");
            return ESP_FAIL;
        }
        received_total += (size_t)received;
    }

    const size_t ssid_len = body[0];
    const size_t password_len = body[1];
    if (ssid_len == 0 || ssid_len > HOME_SSID_MAX || password_len > HOME_PASSWORD_MAX ||
        received_total != 2 + ssid_len + password_len ||
        memchr(body + 2, '\0', ssid_len) != NULL ||
        memchr(body + 2 + ssid_len, '\0', password_len) != NULL) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid SSID or password length");
        return ESP_FAIL;
    }

    char ssid[HOME_SSID_MAX + 1] = {0};
    char password[HOME_PASSWORD_MAX + 1] = {0};
    memcpy(ssid, body + 2, ssid_len);
    memcpy(password, body + 2 + ssid_len, password_len);
    const esp_err_t err = save_home_wifi_and_connect(ssid, password);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not configure home Wi-Fi: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save Wi-Fi settings");
        return ESP_FAIL;
    }

    for (int i = 0; i < 100 && !home_wifi_connected; ++i)
        vTaskDelay(pdMS_TO_TICKS(100));

    httpd_resp_set_type(req, "text/plain");
    if (home_wifi_connected) {
        httpd_resp_sendstr(req, "Connected to home Wi-Fi");
    } else {
        httpd_resp_set_status(req, "202 Accepted");
        httpd_resp_sendstr(req, "Settings saved; connection is still pending. The setup access point remains available.");
    }
    return ESP_OK;
}

esp_err_t wifi_service_register_setup_handler(httpd_handle_t server) {
    if (server == NULL) return ESP_ERR_INVALID_ARG;
    const httpd_uri_t wifi_config_uri = {
        .uri = "/wifi",
        .method = HTTP_POST,
        .handler = wifi_config_handler,
        .user_ctx = NULL,
    };
    return httpd_register_uri_handler(server, &wifi_config_uri);
}

uint8_t wifi_service_ap_last_octet(void) {
    esp_netif_ip_info_t ip_info;
    if (ap_netif != NULL && esp_netif_get_ip_info(ap_netif, &ip_info) == ESP_OK)
        return ip4_addr4(&ip_info.ip);
    return 1;
}
