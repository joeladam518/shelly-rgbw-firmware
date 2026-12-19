#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "board_pins.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LED_PATTERN_CONNECTING = 0,
    LED_PATTERN_AP_MODE = 1,
    LED_PATTERN_MQTT_DOWN = 2,
    LED_PATTERN_HEALTHY = 3,
    LED_PATTERN_FAULT = 4,
} status_led_pattern_t;

typedef struct {
    bool active;
    uint8_t analog_pct;
} input_runtime_state_t;

typedef struct {
    void (*on_state_change)(int index, bool active, bool is_analog, uint8_t analog_pct);
    void (*on_event)(int index, const char *event_name);
    void (*on_mqtt_publish)(const char *topic, const char *payload);
    void (*on_force_ap)(void);
    void (*on_factory_reset)(void);
} inputs_callbacks_t;

esp_err_t inputs_init(const inputs_callbacks_t *cbs);
bool inputs_is_boot_ap_jumper_active(void);
void inputs_get_all_states(input_runtime_state_t out[NUM_EXTERNAL_INPUTS]);
void inputs_get_raw_pins(int *btn_level, int ext_levels[NUM_EXTERNAL_INPUTS]);
esp_err_t inputs_trigger_manual(int index);
void inputs_set_led_pattern(status_led_pattern_t pattern);
void inputs_identify_blink(void);

#ifdef __cplusplus
}
#endif
