idf_component_register(
    SRCS "ota_mgr.c"
    INCLUDE_DIRS "include"
    REQUIRES app_update esp_http_server esp_timer esp_system
)
