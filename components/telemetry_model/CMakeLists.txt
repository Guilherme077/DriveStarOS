idf_component_register(
    SRCS "telemetry_model.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos esp_timer
)