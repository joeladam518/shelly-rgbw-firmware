idf_component_register(
    SRCS "rgbw_engine.c"
    INCLUDE_DIRS "include"
    REQUIRES driver esp_timer config_store
)
