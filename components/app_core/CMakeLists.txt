idf_component_register(
    SRCS "app_core.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos telemetry_model web_config obd_ble
)
