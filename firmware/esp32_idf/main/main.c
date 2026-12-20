#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "control_core.h"
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_http_server.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/ip4_addr.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "nvs_flash.h"

#define LED_PIN             GPIO_NUM_19
#define BUTTON_PIN          GPIO_NUM_21
#define UDP_PORT            8888
#define AP_SSID             "GyverTwink"
#define AP_PASSWORD         "12345678"
#define MAX_PACKET_SIZE     64
#define HOME_SSID_MAX       32
#define HOME_PASSWORD_MAX   63

static const char *TAG = "GyverTwink";

static uint8_t tx_bytes[CONTROL_LED_LIMIT * 3];
static control_rgb_t driver_frame[CONTROL_LED_LIMIT];
static rmt_channel_handle_t led_channel;
static rmt_encoder_handle_t led_encoder;
static esp_netif_t *ap_netif;
static SemaphoreHandle_t led_io_mutex;
static nvs_handle_t nvs_storage;
static httpd_handle_t http_server;
static char home_ssid[HOME_SSID_MAX + 1];
static char home_password[HOME_PASSWORD_MAX + 1];
static volatile bool home_wifi_connected;
static volatile bool station_configured;

static void led_show_frame(const control_rgb_t *frame, uint16_t count, uint8_t brightness) {
    if (frame == NULL) return;
    if (count > CONTROL_LED_LIMIT) count = CONTROL_LED_LIMIT;
    for (uint16_t i = 0; i < count; ++i) {
        tx_bytes[i * 3] = (uint8_t)((uint16_t)frame[i].g * brightness / 255);
        tx_bytes[i * 3 + 1] = (uint8_t)((uint16_t)frame[i].r * brightness / 255);
        tx_bytes[i * 3 + 2] = (uint8_t)((uint16_t)frame[i].b * brightness / 255);
    }
    const rmt_transmit_config_t tx_config = {.loop_count = 0};
    ESP_ERROR_CHECK(rmt_transmit(led_channel, led_encoder, tx_bytes, count * 3, &tx_config));
    ESP_ERROR_CHECK(rmt_tx_wait_all_done(led_channel, 100));
    vTaskDelay(pdMS_TO_TICKS(1)); // WS2812 reset/latch interval
}

static void led_present(bool override_brightness, uint8_t brightness_override) {
    xSemaphoreTake(led_io_mutex, portMAX_DELAY);
    uint16_t count = 0;
    uint8_t brightness = 0;
    if (control_core_copy_frame(driver_frame, CONTROL_LED_LIMIT, &count, &brightness)) {
        led_show_frame(driver_frame, count, override_brightness ? brightness_override : brightness);
    }
    xSemaphoreGive(led_io_mutex);
}

static void led_clear(void) {
    control_core_clear_frame();
    led_present(true, 255);
}

static void led_init(void) {
    const rmt_tx_channel_config_t channel_config = {
        .gpio_num = LED_PIN,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,
        .mem_block_symbols = 64,
        .trans_queue_depth = 1,
        .flags = {.init_level = 0},
    };
    ESP_ERROR_CHECK(rmt_new_tx_channel(&channel_config, &led_channel));

    const rmt_bytes_encoder_config_t encoder_config = {
        .bit0 = {.level0 = 1, .duration0 = 4, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 8, .level1 = 0, .duration1 = 5},
        .flags = {.msb_first = 1},
    };
    ESP_ERROR_CHECK(rmt_new_bytes_encoder(&encoder_config, &led_encoder));
    ESP_ERROR_CHECK(rmt_enable(led_channel));

    control_core_set_startup_test_frame();
    led_present(true, 50);
    vTaskDelay(pdMS_TO_TICKS(400));
    led_clear();
}

static void nvs_load(void) {
    esp_err_t init_result = nvs_flash_init();
    if (init_result == ESP_ERR_NVS_NO_FREE_PAGES || init_result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    ESP_ERROR_CHECK(nvs_open("gyvertwink", NVS_READWRITE, &nvs_storage));

    size_t wifi_value_size = sizeof(home_ssid);
    if (nvs_get_str(nvs_storage, "wifi_ssid", home_ssid, &wifi_value_size) != ESP_OK)
        home_ssid[0] = '\0';
    wifi_value_size = sizeof(home_password);
    if (nvs_get_str(nvs_storage, "wifi_pass", home_password, &wifi_value_size) != ESP_OK)
        home_password[0] = '\0';
    station_configured = home_ssid[0] != '\0';

    ESP_ERROR_CHECK(control_core_init(nvs_storage));
}

static void send_reply(int sock, const struct sockaddr_in *peer, const uint8_t *payload, size_t size) {
    uint8_t packet[16] = {'G', 'T'};
    if (size > sizeof(packet) - 2) size = sizeof(packet) - 2;
    memcpy(packet + 2, payload, size);
    sendto(sock, packet, size + 2, 0, (const struct sockaddr *)peer, sizeof(*peer));
}

static void handle_packet(int sock, const struct sockaddr_in *peer, const uint8_t *packet, int length) {
    if (length < 3 || packet[0] != 'G' || packet[1] != 'T') return;
    const uint8_t command = packet[2];
    uint8_t reply[10] = {0};

    if (command == 0) {
        esp_netif_ip_info_t ip_info;
        uint8_t last_octet = 1;
        uint8_t mac[6] = {0};
        if (ap_netif && esp_netif_get_ip_info(ap_netif, &ip_info) == ESP_OK)
            last_octet = ip4_addr4(&ip_info.ip);
        reply[0] = 0;
        reply[1] = last_octet;
        if (esp_wifi_get_mac(WIFI_IF_AP, mac) == ESP_OK) {
            memcpy(reply + 2, mac, sizeof(mac));
            send_reply(sock, peer, reply, 8);
        } else {
            send_reply(sock, peer, reply, 2);
        }
        return;
    }
    if (command == 1) {
        const control_state_t state = control_core_get_state();
        reply[0] = 1;
        reply[1] = state.led_count / 100;
        reply[2] = state.led_count % 100;
        reply[3] = state.power;
        reply[4] = state.brightness;
        reply[5] = state.auto_change;
        reply[6] = state.random_change;
        reply[7] = state.period_minutes;
        reply[8] = state.timer_enabled;
        reply[9] = state.timer_minutes;
        send_reply(sock, peer, reply, 10);
        return;
    }

    if (command == 2 && length >= 4) {
        control_core_cancel_effect_preview();
        switch (packet[3]) {
            case 0:
                if (length >= 6) {
                    const uint16_t count = packet[4] * 100 + packet[5];
                    if (count > 0 && count <= CONTROL_LED_LIMIT) control_core_set_led_count(count);
                }
                break;
            case 1:
                if (length >= 5) control_core_set_power(packet[4] != 0);
                break;
            case 2:
                if (length >= 5) control_core_set_brightness(packet[4]);
                break;
            case 3:
                if (length >= 5) control_core_set_auto_change(packet[4] != 0);
                break;
            case 4:
                if (length >= 5) control_core_set_random_change(packet[4] != 0);
                break;
            case 5:
                if (length >= 5) control_core_set_period_minutes(packet[4]);
                break;
            case 6:
                control_core_choose_next_effect();
                control_core_save();
                return;
            case 7:
                if (length >= 5) control_core_set_timer_enabled(packet[4] != 0);
                break;
            case 8:
                if (length >= 5) control_core_set_timer_minutes(packet[4]);
                break;
            default:
                return;
        }
        control_core_save();
        if (!control_core_get_state().power) led_clear();
        return;
    }

    if (command == 3 && length >= 4) {
        switch (packet[3]) {
            case 0:
                control_core_begin_calibration();
                led_present(true, 255);
                break;
            case 1:
                if (length >= 8) {
                    const uint16_t index = packet[4] * 100 + packet[5];
                    if (control_core_calibration_show_led(index, packet[6], packet[7]))
                        led_present(true, 200);
                }
                break;
            case 2:
                control_core_finish_calibration();
                led_clear();
                break;
        }
        return;
    }

    if (command == 4 && length >= 4) {
        if (packet[3] == 0 && length >= 5) {
            const uint8_t effect = packet[4] % CONTROL_EFFECT_COUNT;
            control_core_preview_effect(effect);
            uint8_t selected_effect;
            control_effect_config_t config;
            if (control_core_get_selected_effect(&selected_effect, &config)) {
                (void)selected_effect;
                reply[0] = 4;
                reply[1] = config.favorite;
                reply[2] = config.scale;
                reply[3] = config.speed;
                send_reply(sock, peer, reply, 4);
            }
        } else if (length >= 5) {
            control_effect_field_t field;
            switch (packet[3]) {
                case 1: field = CONTROL_EFFECT_FAVORITE; break;
                case 2: field = CONTROL_EFFECT_SCALE; break;
                case 3: field = CONTROL_EFFECT_SPEED; break;
                default: return;
            }
            control_core_set_selected_effect_field(field, packet[4]);
            control_core_save();
        }
    }
}

static void udp_task(void *arg) {
    (void)arg;
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "UDP socket creation failed");
        vTaskDelete(NULL);
    }
    const int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    const struct timeval timeout = {.tv_sec = 0, .tv_usec = 100000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    const struct sockaddr_in local = {
        .sin_family = AF_INET,
        .sin_port = htons(UDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (const struct sockaddr *)&local, sizeof(local)) < 0) {
        ESP_LOGE(TAG, "UDP bind failed");
        close(sock);
        vTaskDelete(NULL);
    }
    ESP_LOGI(TAG, "UDP listening on port %d", UDP_PORT);

    uint8_t packet[MAX_PACKET_SIZE];
    int64_t last_packet_us = 0;
    while (true) {
        struct sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        const int length = recvfrom(sock, packet, sizeof(packet), 0,
                                    (struct sockaddr *)&peer, &peer_len);
        if (length < 0) continue;
        const int64_t now = esp_timer_get_time();
        if (now - last_packet_us < 50000) continue;
        last_packet_us = now;
        handle_packet(sock, &peer, packet, length);
    }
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
            esp_err_t err = esp_wifi_connect();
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

static void wifi_ap_start(void) {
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
        int received = httpd_req_recv(req, (char *)body + received_total,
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
    esp_err_t err = save_home_wifi_and_connect(ssid, password);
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

static esp_err_t ota_upload_handler(httpd_req_t *req) {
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

static void ota_server_start(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.stack_size = 8192;
    ESP_ERROR_CHECK(httpd_start(&http_server, &config));

    const httpd_uri_t wifi_config_uri = {
        .uri = "/wifi",
        .method = HTTP_POST,
        .handler = wifi_config_handler,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(http_server, &wifi_config_uri));

    const httpd_uri_t ota_upload_uri = {
        .uri = "/ota",
        .method = HTTP_POST,
        .handler = ota_upload_handler,
        .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(httpd_register_uri_handler(http_server, &ota_upload_uri));
    ESP_LOGI(TAG, "HTTP setup endpoint ready at http://192.168.4.1/wifi");
    ESP_LOGI(TAG, "HTTP OTA endpoint ready at http://192.168.4.1/ota");
}

static void confirm_running_ota_image(void) {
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

static void animation_task(void *arg) {
    (void)arg;
    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        if (control_core_update_frame()) led_present(false, 0);
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(30));
    }
}

static void button_task(void *arg) {
    (void)arg;
    const TickType_t debounce_ticks = pdMS_TO_TICKS(30);
    const TickType_t hold_ticks = pdMS_TO_TICKS(500);
    const TickType_t repeat_ticks = pdMS_TO_TICKS(180);
    const TickType_t double_click_ticks = pdMS_TO_TICKS(350);
    TickType_t now = xTaskGetTickCount();
    TickType_t raw_changed_at = now;
    TickType_t press_started_at = 0;
    TickType_t next_brightness_at = 0;
    TickType_t click_deadline = 0;
    int raw_level = 1;
    int stable_level = 1;
    bool hold_active = false;
    bool brightness_changed = false;
    bool click_pending = false;
    int brightness_direction = 1;

    const gpio_config_t button_config = {
        .pin_bit_mask = 1ULL << BUTTON_PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_config));
    ESP_LOGI(TAG, "GPIO%d button ready (active low)", BUTTON_PIN);

    while (true) {
        now = xTaskGetTickCount();
        const int level = gpio_get_level(BUTTON_PIN);
        if (level != raw_level) {
            raw_level = level;
            raw_changed_at = now;
        }

        if (raw_level != stable_level && now - raw_changed_at >= debounce_ticks) {
            stable_level = raw_level;
            if (stable_level == 0) {
                press_started_at = now;
                hold_active = false;
                brightness_changed = false;
            } else if (hold_active) {
                if (brightness_changed) control_core_save();
                brightness_direction = -brightness_direction;
            } else if (click_pending && now <= click_deadline) {
                click_pending = false;
                control_core_choose_next_effect();
                control_core_save();
                ESP_LOGI(TAG, "Button: next effect");
            } else {
                click_pending = true;
                click_deadline = now + double_click_ticks;
            }
        }

        if (click_pending && stable_level != 0 && now >= click_deadline) {
            click_pending = false;
            const bool power = control_core_toggle_power();
            if (!power) led_clear();
            control_core_save();
            ESP_LOGI(TAG, "Button: power %s", power ? "on" : "off");
        }

        if (stable_level == 0 && !hold_active && now - press_started_at >= hold_ticks) {
            hold_active = true;
            next_brightness_at = now;
        }

        if (stable_level == 0 && hold_active && now >= next_brightness_at) {
            brightness_changed |= control_core_adjust_brightness(brightness_direction * 30);
            next_brightness_at = now + repeat_ticks;
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void app_main(void) {
    led_io_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(led_io_mutex ? ESP_OK : ESP_ERR_NO_MEM);
    nvs_load();
    led_init();
    wifi_ap_start();
    ota_server_start();
    control_core_start_runtime();
    xTaskCreate(udp_task, "gyvertwink_udp", 4096, NULL, 5, NULL);
    xTaskCreate(animation_task, "gyvertwink_led", 4096, NULL, 4, NULL);
    xTaskCreate(button_task, "gyvertwink_button", 3072, NULL, 4, NULL);
    confirm_running_ota_image();
}
