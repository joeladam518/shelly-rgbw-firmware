idf_component_register(
    SRCS "telemetry.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_adc esp_timer esp_system config_store rgbw_engine
)
