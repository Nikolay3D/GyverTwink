#include "wifi_service.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"

#ifndef CONFIG_GYVERTWINK_SETUP_PASSWORD
#error "Set CONFIG_GYVERTWINK_SETUP_PASSWORD in menuconfig before building"
#endif

#define AP_SSID_PREFIX "GyverTwink-"
#define HOME_SSID_MAX 32
#define HOME_PASSWORD_MAX 63
#define WIFI_FAILURES_BEFORE_SETUP_AP 4
#define AP_SHUTDOWN_DELAY_MS 2500

_Static_assert(sizeof(CONFIG_GYVERTWINK_SETUP_PASSWORD) - 1 >= 8 &&
               sizeof(CONFIG_GYVERTWINK_SETUP_PASSWORD) - 1 <= 63,
               "Setup AP password must have 8 to 63 characters");

static const char *TAG = "GyverTwinkWiFi";
static esp_netif_t *ap_netif;
static esp_netif_t *sta_netif;
static nvs_handle_t nvs_storage;
static char home_ssid[HOME_SSID_MAX + 1];
static char home_password[HOME_PASSWORD_MAX + 1];
static char device_id[13];
static char ap_ssid[32];
static char hostname[32];
static volatile bool home_wifi_connected;
static volatile bool station_configured;
static volatile bool setup_ap_active;
static volatile bool ap_shutdown_pending;
static volatile uint8_t connection_failures;

static void configure_setup_ap(void) {
    wifi_config_t config = {0};
    strlcpy((char *)config.ap.ssid, ap_ssid, sizeof(config.ap.ssid));
    strlcpy((char *)config.ap.password, CONFIG_GYVERTWINK_SETUP_PASSWORD,
            sizeof(config.ap.password));
    config.ap.ssid_len = strlen(ap_ssid);
    config.ap.channel = 1;
    config.ap.max_connection = 2;
    config.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &config));
}

static void begin_setup_ap(void) {
    if (setup_ap_active) return;
    const esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) {
        setup_ap_active = true;
        ESP_LOGW(TAG, "Setup AP enabled: SSID '%s'", ap_ssid);
    } else {
        ESP_LOGE(TAG, "Could not enable setup AP: %s", esp_err_to_name(err));
    }
}

static void ap_shutdown_task(void *arg) {
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(AP_SHUTDOWN_DELAY_MS));
    ap_shutdown_pending = false;
    if (home_wifi_connected && setup_ap_active) {
        const esp_err_t err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) {
            setup_ap_active = false;
            ESP_LOGI(TAG, "Setup AP closed; device is available on home Wi-Fi");
        } else {
            ESP_LOGW(TAG, "Could not close setup AP: %s", esp_err_to_name(err));
        }
    }
    vTaskDelete(NULL);
}

static void schedule_setup_ap_shutdown(void) {
    if (!setup_ap_active || ap_shutdown_pending) return;
    ap_shutdown_pending = true;
    if (xTaskCreate(ap_shutdown_task, "twink_ap_off", 2048, NULL, 3, NULL) != pdPASS) {
        ap_shutdown_pending = false;
        ESP_LOGE(TAG, "Could not schedule setup AP shutdown");
    }
}

static void start_mdns(void) {
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    err = mdns_hostname_set(hostname);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS hostname setup failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_instance_name_set("GyverTwink light controller");
    err = mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    if (err == ESP_OK)
        (void)mdns_service_txt_item_set("_http", "_tcp", "id", device_id);
    else
        ESP_LOGW(TAG, "mDNS HTTP service setup failed: %s", esp_err_to_name(err));
    ESP_LOGI(TAG, "mDNS ready at http://%s.local", hostname);
}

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
        ESP_LOGI(TAG, "Connecting to saved home Wi-Fi '%s'", home_ssid);
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        home_wifi_connected = false;
        if (station_configured) {
            if (connection_failures < UINT8_MAX) connection_failures++;
            ESP_LOGW(TAG, "Home Wi-Fi disconnected; retry %u", connection_failures);
            const esp_err_t err = esp_wifi_connect();
            if (err != ESP_OK) ESP_LOGW(TAG, "Wi-Fi reconnect request failed: %s", esp_err_to_name(err));
            if (connection_failures >= WIFI_FAILURES_BEFORE_SETUP_AP) begin_setup_ap();
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
        home_wifi_connected = true;
        connection_failures = 0;
        ESP_LOGI(TAG, "Connected to home Wi-Fi; IP: " IPSTR, IP2STR(&event->ip_info.ip));
        schedule_setup_ap_shutdown();
    }
}

esp_err_t wifi_service_configure(const char *ssid, const char *password) {
    if (ssid == NULL || password == NULL || ssid[0] == '\0' ||
        strlen(ssid) > HOME_SSID_MAX || strlen(password) > HOME_PASSWORD_MAX)
        return ESP_ERR_INVALID_ARG;

    strlcpy(home_ssid, ssid, sizeof(home_ssid));
    strlcpy(home_password, password, sizeof(home_password));
    esp_err_t err = nvs_set_str(nvs_storage, "wifi_ssid", home_ssid);
    if (err != ESP_OK) return err;
    err = nvs_set_str(nvs_storage, "wifi_pass", home_password);
    if (err != ESP_OK) return err;
    err = nvs_commit(nvs_storage);
    if (err != ESP_OK) return err;

    wifi_config_t config = {0};
    memcpy(config.sta.ssid, home_ssid, strlen(home_ssid));
    memcpy(config.sta.password, home_password, strlen(home_password));
    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) return err;
    setup_ap_active = true;
    configure_setup_ap();
    err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (err != ESP_OK) return err;

    station_configured = true;
    home_wifi_connected = false;
    connection_failures = 0;
    ESP_LOGI(TAG, "Saved home Wi-Fi settings; connecting");
    return esp_wifi_connect();
}

void wifi_service_start(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ap_netif = esp_netif_create_default_wifi_ap();
    sta_netif = esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    uint8_t mac[6] = {0};
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
    snprintf(device_id, sizeof(device_id), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(ap_ssid, sizeof(ap_ssid), AP_SSID_PREFIX "%02X%02X%02X", mac[3], mac[4], mac[5]);
    snprintf(hostname, sizeof(hostname), "gyvertwink-%02x%02x%02x", mac[3], mac[4], mac[5]);
    configure_setup_ap();

    const wifi_mode_t mode = station_configured ? WIFI_MODE_STA : WIFI_MODE_AP;
    if (!station_configured) setup_ap_active = true;
    ESP_ERROR_CHECK(esp_wifi_set_mode(mode));
    if (station_configured) {
        wifi_config_t config = {0};
        memcpy(config.sta.ssid, home_ssid, strlen(home_ssid));
        memcpy(config.sta.password, home_password, strlen(home_password));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    start_mdns();

    if (setup_ap_active) {
        esp_netif_ip_info_t ip_info;
        if (esp_netif_get_ip_info(ap_netif, &ip_info) == ESP_OK)
            ESP_LOGW(TAG, "Setup AP '%s' ready at " IPSTR, ap_ssid, IP2STR(&ip_info.ip));
    } else {
        ESP_LOGI(TAG, "Setup AP is off; trying saved home Wi-Fi");
    }
}

bool wifi_service_is_connected(void) {
    return home_wifi_connected;
}

bool wifi_service_is_setup_ap(void) {
    return setup_ap_active;
}

void wifi_service_get_ip(char *buffer, size_t capacity) {
    if (buffer == NULL || capacity == 0) return;
    buffer[0] = '\0';
    if (!home_wifi_connected && !setup_ap_active) return;
    esp_netif_ip_info_t ip_info;
    esp_netif_t *netif = home_wifi_connected ? sta_netif : ap_netif;
    if (netif != NULL && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK)
        snprintf(buffer, capacity, IPSTR, IP2STR(&ip_info.ip));
}

void wifi_service_get_device_id(char *buffer, size_t capacity) {
    if (buffer == NULL || capacity == 0) return;
    strlcpy(buffer, device_id, capacity);
}

void wifi_service_get_setup_ssid(char *buffer, size_t capacity) {
    if (buffer == NULL || capacity == 0) return;
    strlcpy(buffer, ap_ssid, capacity);
}
