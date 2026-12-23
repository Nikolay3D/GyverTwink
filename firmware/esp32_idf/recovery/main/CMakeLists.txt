idf_component_register(
    SRCS "recovery_main.c"
    INCLUDE_DIRS "."
    REQUIRES app_update esp_app_format esp_event esp_http_server esp_netif esp_wifi spi_flash
)
