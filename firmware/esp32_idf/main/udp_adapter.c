#include "udp_adapter.h"

#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "control_core.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "wifi_service.h"

#define UDP_PORT 8888
#define MAX_PACKET_SIZE 64

static const char *TAG = "GyverTwinkUDP";
static udp_frame_present_fn present_frame;
static udp_settings_save_fn save_settings;

static void send_reply(int sock, const struct sockaddr_in *peer,
                       const uint8_t *payload, size_t size) {
    uint8_t packet[16] = {'G', 'T'};
    if (size > sizeof(packet) - 2) size = sizeof(packet) - 2;
    memcpy(packet + 2, payload, size);
    sendto(sock, packet, size + 2, 0, (const struct sockaddr *)peer, sizeof(*peer));
}

static void handle_packet(int sock, const struct sockaddr_in *peer,
                          const uint8_t *packet, int length) {
    if (length < 3 || packet[0] != 'G' || packet[1] != 'T') return;
    const uint8_t command = packet[2];
    uint8_t reply[10] = {0};

    if (command == 0) {
        uint8_t mac[6] = {0};
        reply[0] = 0;
        reply[1] = wifi_service_ap_last_octet();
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
                save_settings();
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
        save_settings();
        if (!control_core_get_state().power) {
            control_core_clear_frame();
            present_frame(true, 255);
        }
        return;
    }

    if (command == 3 && length >= 4) {
        switch (packet[3]) {
            case 0:
                control_core_begin_calibration();
                present_frame(true, 255);
                break;
            case 1:
                if (length >= 8) {
                    const uint16_t index = packet[4] * 100 + packet[5];
                    if (control_core_calibration_show_led(index, packet[6], packet[7]))
                        present_frame(true, 200);
                }
                break;
            case 2:
                control_core_finish_calibration();
                present_frame(true, 255);
                save_settings();
                break;
        }
        return;
    }

    if (command == 4 && length >= 4) {
        if (packet[3] == 0 && length >= 5) {
            control_core_preview_effect(packet[4] % CONTROL_EFFECT_COUNT);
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
            save_settings();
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

void udp_adapter_start(udp_frame_present_fn frame_present_callback,
                       udp_settings_save_fn settings_save_callback) {
    if (frame_present_callback == NULL || settings_save_callback == NULL)
        ESP_ERROR_CHECK(ESP_ERR_INVALID_ARG);
    present_frame = frame_present_callback;
    save_settings = settings_save_callback;
    ESP_ERROR_CHECK(xTaskCreate(udp_task, "gyvertwink_udp", 4096, NULL, 5, NULL) == pdPASS
                        ? ESP_OK
                        : ESP_ERR_NO_MEM);
}
