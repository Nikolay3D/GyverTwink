idf_component_register(
    SRCS "main.c" "control_core.c" "effect_engine.c" "ota_service.c" "led_driver.c" "wifi_service.c" "settings_store.c" "auth_service.c" "control_api.c" "web_ui.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "web/index.html"
    REQUIRES app_update bootloader_support esp_app_format esp_driver_gpio esp_driver_rmt esp_event esp_http_server esp_netif esp_timer esp_wifi freertos lwip mdns nvs_flash
)
