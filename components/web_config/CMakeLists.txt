idf_component_register(
    SRCS "web_config.c"
    INCLUDE_DIRS "include"
    EMBED_TXTFILES "index.html"
    REQUIRES esp_common
    PRIV_REQUIRES esp_event esp_netif esp_wifi log nvs_flash esp_http_server obd_ble telemetry_model
                  app_update bootloader_support esp_timer freertos heap spi_flash
)
