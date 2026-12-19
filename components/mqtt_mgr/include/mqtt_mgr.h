#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "rgbw_engine.h"
#include "telemetry.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*mqtt_conn_cb_t)(bool connected);

esp_err_t mqtt_mgr_init(mqtt_conn_cb_t on_conn_change);
void mqtt_mgr_reconfigure(void);
void mqtt_mgr_stop(void);
bool mqtt_mgr_is_connected(void);

void mqtt_mgr_publish_light_state(const light_state_t *state);
void mqtt_mgr_publish_telemetry(const telemetry_data_t *data);
void mqtt_mgr_publish_input_state(int index, bool active, bool is_analog, uint8_t analog_pct);
void mqtt_mgr_publish_input_event(int index, const char *event_name);
void mqtt_mgr_publish_raw(const char *topic, const char *payload, bool retain);
void mqtt_mgr_publish_ha_discovery(void);

#ifdef __cplusplus
}
#endif
