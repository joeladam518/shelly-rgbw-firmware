#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "config_store.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool on;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t w;
    uint8_t brightness;
    bool rainbow;
    float rainbow_transition_s;
    light_mode_t light_mode;
    bool aux_w_on;
    bool thermal_throttled;
    bool thermal_cutoff;
} light_state_t;

typedef struct {
    bool has_on;
    bool on;

    bool has_r;
    uint8_t r;
    bool has_g;
    uint8_t g;
    bool has_b;
    uint8_t b;
    bool has_w;
    uint8_t w;

    bool has_brightness;
    uint8_t brightness;

    bool has_rainbow;
    bool rainbow;

    bool has_rainbow_transition;
    float rainbow_transition_s;

    bool has_transition;
    float transition_s;
} light_command_t;

typedef void (*rgbw_state_cb_t)(const light_state_t *state);

esp_err_t rgbw_engine_init(rgbw_state_cb_t on_change);
void rgbw_engine_reconfigure(void);
void rgbw_engine_apply_command(const light_command_t *cmd);
void rgbw_engine_get_state(light_state_t *out);

void rgbw_engine_toggle(void);
void rgbw_engine_toggle_rainbow(void);
void rgbw_engine_cycle_rainbow_speed(void);
void rgbw_engine_step_dim(int delta);
void rgbw_engine_set_aux_w(bool on);
void rgbw_engine_set_thermal_status(bool throttled, bool cutoff);

#ifdef __cplusplus
}
#endif
