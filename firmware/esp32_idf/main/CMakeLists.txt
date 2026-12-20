idf_component_register(
    SRCS "main.c" "control_core.c" "effect_engine.c"
    INCLUDE_DIRS "."
    REQUIRES app_update esp_driver_gpio esp_driver_rmt esp_event esp_http_server esp_netif esp_timer esp_wifi freertos lwip nvs_flash
)
