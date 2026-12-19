#include "config_store.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "config_store";
static const char *NVS_NAMESPACE = "rgbw_cfg";
static const char *KEY_APP_CFG = "app_cfg";
static const char *KEY_LIGHT_STATE = "light_st";

static SemaphoreHandle_t s_mutex = NULL;
static app_config_t s_config;
static char s_device_id[32];
static char s_mac_suffix[8];

static void populate_defaults(app_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->schema_version = CONFIG_SCHEMA_VERSION;
    cfg->wifi_count = 0;

    cfg->mqtt.enabled = false;
    snprintf(cfg->mqtt.host, sizeof(cfg->mqtt.host), "192.168.1.14");
    cfg->mqtt.port = 1883;
    snprintf(cfg->mqtt.base_topic, sizeof(cfg->mqtt.base_topic), "shelly_rgbw_%s", s_mac_suffix);
    cfg->mqtt.ha_discovery = true;
    snprintf(cfg->mqtt.ha_prefix, sizeof(cfg->mqtt.ha_prefix), "homeassistant");

    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        snprintf(cfg->inputs[i].name, sizeof(cfg->inputs[i].name), "Input %d", i + 1);
        cfg->inputs[i].enabled = false;
        cfg->inputs[i].mode = INPUT_MODE_SWITCH;
        cfg->inputs[i].invert = false;
        cfg->inputs[i].action = INPUT_ACTION_NONE;
    }

    /* Default I4 (GPIO 39) as a hardware Force-AP-Mode jumper */
    snprintf(cfg->inputs[3].name, sizeof(cfg->inputs[3].name), "AP Mode Jumper");
    cfg->inputs[3].enabled = true;
    cfg->inputs[3].mode = INPUT_MODE_SWITCH;
    cfg->inputs[3].invert = false;
    cfg->inputs[3].action = INPUT_ACTION_FORCE_AP_MODE;

    snprintf(cfg->device.hostname, sizeof(cfg->device.hostname), "shelly-rgbw-%s", s_mac_suffix);
    cfg->device.ap_password[0] = '\0';
    cfg->device.light_mode = LIGHT_MODE_RGBW;
    cfg->device.hf_pwm_mode = false;
    cfg->device.gamma_correction = true;
    cfg->device.default_transition_s = 1.0f;
    cfg->device.default_rainbow_transition_s = 10.0f;
    cfg->device.rainbow_keep_white = false;
    cfg->device.status_led_enabled = true;
    cfg->device.power_on_mode = POWER_ON_RESTORE_LAST;
    cfg->device.default_r = 255;
    cfg->device.default_g = 255;
    cfg->device.default_b = 255;
    cfg->device.default_w = 255;
    cfg->device.default_brightness = 255;
    cfg->device.thermal_throttle_c = 75.0f;
    cfg->device.thermal_cutoff_c = 85.0f;

    /* Hardware-confirmed Shelly Plus RGBW PM voltage factor (x10.85); calibrate current per unit */
    cfg->device.voltage_scale = 0.01085f;
    cfg->device.current_zero_mv = 0.0f;
    cfg->device.current_amps_per_mv = 0.0045f;
}

static esp_err_t write_config_locked(const app_config_t *cfg)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_blob(handle, KEY_APP_CFG, cfg, sizeof(*cfg));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

esp_err_t config_store_init(void)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_mac_suffix, sizeof(s_mac_suffix), "%02x%02x", mac[4], mac[5]);
    snprintf(s_device_id, sizeof(s_device_id), "shelly_rgbw_%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
    }

    populate_defaults(&s_config);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        app_config_t loaded;
        size_t len = sizeof(loaded);
        err = nvs_get_blob(handle, KEY_APP_CFG, &loaded, &len);
        nvs_close(handle);

        if (err == ESP_OK && len == sizeof(loaded) && loaded.schema_version == CONFIG_SCHEMA_VERSION) {
            s_config = loaded;
            ESP_LOGI(TAG, "Loaded config from NVS (wifi=%u, base_topic=%s)",
                     s_config.wifi_count, s_config.mqtt.base_topic);
            return ESP_OK;
        }
    }

    ESP_LOGW(TAG, "No valid NVS config found; saving defaults");
    return write_config_locked(&s_config);
}

void config_store_get(app_config_t *out)
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_config;
    xSemaphoreGive(s_mutex);
}

void config_store_get_device(device_config_t *out)
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_config.device;
    xSemaphoreGive(s_mutex);
}

void config_store_get_mqtt(mqtt_config_t *out)
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_config.mqtt;
    xSemaphoreGive(s_mutex);
}

bool config_store_is_mqtt_enabled(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool en = s_config.mqtt.enabled && s_config.mqtt.host[0] != '\0';
    xSemaphoreGive(s_mutex);
    return en;
}

esp_err_t config_store_save(const app_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_config = *cfg;
    s_config.schema_version = CONFIG_SCHEMA_VERSION;
    esp_err_t err = write_config_locked(&s_config);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t config_store_save_wifi(const wifi_cred_t *list, uint8_t count)
{
    if (count > MAX_WIFI_NETWORKS) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memset(s_config.wifi, 0, sizeof(s_config.wifi));
    if (count > 0 && list != NULL) {
        memcpy(s_config.wifi, list, sizeof(wifi_cred_t) * count);
    }
    s_config.wifi_count = count;
    esp_err_t err = write_config_locked(&s_config);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t config_store_save_mqtt(const mqtt_config_t *mqtt)
{
    if (mqtt == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_config.mqtt = *mqtt;
    esp_err_t err = write_config_locked(&s_config);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t config_store_save_inputs(const input_config_t inputs[NUM_EXTERNAL_INPUTS])
{
    if (inputs == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(s_config.inputs, inputs, sizeof(s_config.inputs));
    esp_err_t err = write_config_locked(&s_config);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t config_store_save_device(const device_config_t *dev)
{
    if (dev == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_config.device = *dev;
    esp_err_t err = write_config_locked(&s_config);
    xSemaphoreGive(s_mutex);
    return err;
}

esp_err_t config_store_load_light_state(light_saved_state_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    size_t len = sizeof(*out);
    err = nvs_get_blob(handle, KEY_LIGHT_STATE, out, &len);
    nvs_close(handle);

    if (err == ESP_OK && len != sizeof(*out)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return err;
}

esp_err_t config_store_save_light_state(const light_saved_state_t *state)
{
    if (state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_blob(handle, KEY_LIGHT_STATE, state, sizeof(*state));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }

    nvs_close(handle);
    return err;
}

esp_err_t config_store_factory_reset(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        nvs_erase_all(handle);
        nvs_commit(handle);
        nvs_close(handle);
    }

    populate_defaults(&s_config);
    err = write_config_locked(&s_config);
    xSemaphoreGive(s_mutex);

    ESP_LOGW(TAG, "Factory reset complete");
    return err;
}

const char *config_store_get_device_id(void)
{
    return s_device_id;
}

const char *config_store_get_mac_suffix(void)
{
    return s_mac_suffix;
}
