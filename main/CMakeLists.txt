idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_netif esp_event esp_system config_store rgbw_engine telemetry inputs wifi_mgr mqtt_mgr web_server ota_mgr
)
