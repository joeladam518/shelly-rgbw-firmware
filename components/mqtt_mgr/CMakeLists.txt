idf_component_register(
    SRCS "mqtt_mgr.c"
    INCLUDE_DIRS "include"
    REQUIRES mqtt json esp_system esp_app_format config_store rgbw_engine telemetry wifi_mgr inputs
)
