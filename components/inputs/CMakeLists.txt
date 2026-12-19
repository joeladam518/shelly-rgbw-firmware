idf_component_register(
    SRCS "inputs.c"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_timer esp_system config_store rgbw_engine telemetry
)
