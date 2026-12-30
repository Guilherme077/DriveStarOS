idf_component_register(
    SRCS "obd_ble.c" "obd_parser.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES bt freertos esp_timer telemetry_model nvs_flash esp_hw_support
)
