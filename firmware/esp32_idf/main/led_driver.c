#include "led_driver.h"

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define LED_PIN GPIO_NUM_19
#define LED_LIMIT 500
#define RMT_TX_TIMEOUT_MS 100

static const char *TAG = "GyverTwinkLED";

static uint8_t tx_bytes[LED_LIMIT * 3];
static rmt_channel_handle_t led_channel;
static rmt_encoder_handle_t led_encoder;
static SemaphoreHandle_t driver_mutex;

static esp_err_t recover_tx_channel(void) {
    esp_err_t err = rmt_disable(led_channel);
    if (err != ESP_OK) return err;

    // Disabling the channel stops an in-flight frame and puts its descriptor
    // into the completed queue. Recycle it before enabling the channel again.
    err = rmt_tx_wait_all_done(led_channel, RMT_TX_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    return rmt_enable(led_channel);
}

void led_driver_init(void) {
    driver_mutex = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(driver_mutex ? ESP_OK : ESP_ERR_NO_MEM);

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
}

void led_driver_show(const effect_pixel_t *frame, uint16_t led_count, uint8_t brightness) {
    if (frame == NULL) return;
    if (led_count > LED_LIMIT) led_count = LED_LIMIT;

    xSemaphoreTake(driver_mutex, portMAX_DELAY);
    for (uint16_t i = 0; i < led_count; ++i) {
        tx_bytes[i * 3] = (uint8_t)((uint16_t)frame[i].g * brightness / 255);
        tx_bytes[i * 3 + 1] = (uint8_t)((uint16_t)frame[i].r * brightness / 255);
        tx_bytes[i * 3 + 2] = (uint8_t)((uint16_t)frame[i].b * brightness / 255);
    }
    const rmt_transmit_config_t tx_config = {.loop_count = 0};
    esp_err_t err = rmt_transmit(led_channel, led_encoder, tx_bytes, led_count * 3, &tx_config);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(led_channel, RMT_TX_TIMEOUT_MS);
        if (err == ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "RMT frame timed out; resetting the LED channel");
            err = recover_tx_channel();
        }
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(1)); // WS2812 reset/latch interval
    } else {
        ESP_LOGE(TAG, "Could not transmit LED frame: %s", esp_err_to_name(err));
        // Keep the payload buffer unchanged until any interrupted transmission
        // has completed, so the RMT encoder never reads a reused frame buffer.
        (void)rmt_tx_wait_all_done(led_channel, -1);
    }
    xSemaphoreGive(driver_mutex);
}
