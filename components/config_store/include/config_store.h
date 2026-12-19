#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "board_pins.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONFIG_SCHEMA_VERSION   1

typedef struct {
    char ssid[33];
    char password[65];
} wifi_cred_t;

typedef struct {
    bool enabled;
    char host[64];
    uint16_t port;
    char username[32];
    char password[64];
    char base_topic[64];
    bool ha_discovery;
    char ha_prefix[32];
} mqtt_config_t;

typedef enum {
    INPUT_MODE_SWITCH = 0,
    INPUT_MODE_BUTTON = 1,
    INPUT_MODE_ANALOG = 2,
} input_mode_t;

typedef enum {
    INPUT_ACTION_NONE = 0,
    INPUT_ACTION_TOGGLE_LIGHT = 1,
    INPUT_ACTION_ONE_BUTTON_DIM = 2,
    INPUT_ACTION_TOGGLE_RAINBOW = 3,
    INPUT_ACTION_CYCLE_RAINBOW_SPEED = 4,
    INPUT_ACTION_MQTT_PUBLISH = 5,
    INPUT_ACTION_FORCE_AP_MODE = 6,
} input_action_t;

typedef struct {
    char name[24];
    bool enabled;
    input_mode_t mode;
    bool invert;
    input_action_t action;
    char mqtt_topic[96];
    char mqtt_payload[64];
} input_config_t;

typedef enum {
    LIGHT_MODE_RGBW = 0,
    LIGHT_MODE_RGB = 1,
    LIGHT_MODE_RGB_AUX_W = 2,
} light_mode_t;

typedef enum {
    POWER_ON_OFF = 0,
    POWER_ON_RESTORE_LAST = 1,
    POWER_ON_DEFAULT_COLOR = 2,
    POWER_ON_RAINBOW = 3,
} power_on_mode_t;

typedef struct {
    char hostname[32];
    char ap_password[32];
    light_mode_t light_mode;
    bool hf_pwm_mode;
    bool gamma_correction;
    float default_transition_s;
    float default_rainbow_transition_s;
    bool rainbow_keep_white;
    bool status_led_enabled;
    power_on_mode_t power_on_mode;
    uint8_t default_r;
    uint8_t default_g;
    uint8_t default_b;
    uint8_t default_w;
    uint8_t default_brightness;
    float thermal_throttle_c;
    float thermal_cutoff_c;
    /* ADC calibration factors (adjustable for board-to-board variance) */
    float voltage_scale;
    float current_zero_mv;
    float current_amps_per_mv;
} device_config_t;

typedef struct {
    bool on;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t w;
    uint8_t brightness;
    bool rainbow;
    float rainbow_transition_s;
    bool aux_w_on;
} light_saved_state_t;

typedef struct {
    uint32_t schema_version;
    uint8_t wifi_count;
    wifi_cred_t wifi[MAX_WIFI_NETWORKS];
    mqtt_config_t mqtt;
    input_config_t inputs[NUM_EXTERNAL_INPUTS];
    device_config_t device;
} app_config_t;

esp_err_t config_store_init(void);
void config_store_get(app_config_t *out);
void config_store_get_device(device_config_t *out);
void config_store_get_mqtt(mqtt_config_t *out);
bool config_store_is_mqtt_enabled(void);
esp_err_t config_store_save(const app_config_t *cfg);
esp_err_t config_store_save_wifi(const wifi_cred_t *list, uint8_t count);
esp_err_t config_store_save_mqtt(const mqtt_config_t *mqtt);
esp_err_t config_store_save_inputs(const input_config_t inputs[NUM_EXTERNAL_INPUTS]);
esp_err_t config_store_save_device(const device_config_t *dev);
esp_err_t config_store_load_light_state(light_saved_state_t *out);
esp_err_t config_store_save_light_state(const light_saved_state_t *state);
esp_err_t config_store_factory_reset(void);

const char *config_store_get_device_id(void);
const char *config_store_get_mac_suffix(void);

#ifdef __cplusplus
}
#endif
