#include <stdbool.h>
#include <stdint.h>

#include "control_api.h"
#include "control_core.h"
#include "led_driver.h"
#include "ota_service.h"
#include "settings_store.h"
#include "wifi_service.h"
#include "web_ui.h"
#include "driver/gpio.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#define BUTTON_PIN          GPIO_NUM_21

static const char *TAG = "GyverTwink";

static control_rgb_t driver_frame[CONTROL_LED_LIMIT];
static SemaphoreHandle_t frame_present_mutex;
static SemaphoreHandle_t settings_save_mutex;
static nvs_handle_t nvs_storage;
static httpd_handle_t http_server;
static device_config_t persistent_config;

static void led_present(bool override_brightness, uint8_t brightness_override) {
    xSemaphoreTake(frame_present_mutex, portMAX_DELAY);
    uint16_t count = 0;
    uint8_t brightness = 0;
    if (control_core_copy_frame(driver_frame, CONTROL_LED_LIMIT, &count, &brightness)) {
        led_driver_show(driver_frame, count, override_brightness ? brightness_override : brightness);
    }
    xSemaphoreGive(frame_present_mutex);
}

static void led_clear(void) {
    control_core_clear_frame();
    led_present(true, 255);
}

static void save_control_settings(void) {
    xSemaphoreTake(settings_save_mutex, portMAX_DELAY);
    control_core_export_config(&persistent_config);
    ESP_ERROR_CHECK(settings_store_save(&persistent_config));
    xSemaphoreGive(settings_save_mutex);
}

static void led_init(void) {
    led_driver_init();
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

    ESP_ERROR_CHECK(settings_store_init(nvs_storage));
    ESP_ERROR_CHECK(settings_store_load(&persistent_config));
    ESP_ERROR_CHECK(control_core_init(&persistent_config));
    ESP_ERROR_CHECK(wifi_service_init(nvs_storage));
}

static void http_server_start(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.stack_size = 8192;
    ESP_ERROR_CHECK(httpd_start(&http_server, &config));

    ESP_ERROR_CHECK(web_ui_register(http_server));
    ESP_ERROR_CHECK(control_api_register(http_server, save_control_settings, led_present));
    ESP_ERROR_CHECK(ota_service_register(http_server));
    ESP_LOGI(TAG, "HTTP control API and web UI ready on port 80");
}

static void animation_task(void *arg) {
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        if (control_core_update_frame()) led_present(false, 0);
        if (control_core_take_persistence_dirty()) save_control_settings();
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(30));
    }
}

static void button_task(void *arg) {
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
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
                if (brightness_changed) save_control_settings();
                brightness_direction = -brightness_direction;
            } else if (click_pending && now <= click_deadline) {
                click_pending = false;
                control_core_choose_next_effect();
                save_control_settings();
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
            save_control_settings();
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

        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void app_main(void) {
    frame_present_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(frame_present_mutex ? ESP_OK : ESP_ERR_NO_MEM);
    settings_save_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(settings_save_mutex ? ESP_OK : ESP_ERR_NO_MEM);
    nvs_load();
    led_init();
    wifi_service_start();
    http_server_start();
    control_core_start_runtime();
    ESP_ERROR_CHECK(xTaskCreate(animation_task, "gyvertwink_led", 4096, NULL, 4, NULL) == pdPASS
                        ? ESP_OK
                        : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(button_task, "gyvertwink_button", 3072, NULL, 4, NULL) == pdPASS
                        ? ESP_OK
                        : ESP_ERR_NO_MEM);
    ota_service_confirm_running_image();
}
