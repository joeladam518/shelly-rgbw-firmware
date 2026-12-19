idf_component_register(
    SRCS "web_server.c"
    INCLUDE_DIRS "include"
    EMBED_TXTFILES "../../web/index.html"
    REQUIRES esp_http_server json esp_system esp_app_format config_store rgbw_engine telemetry inputs wifi_mgr mqtt_mgr ota_mgr
)
