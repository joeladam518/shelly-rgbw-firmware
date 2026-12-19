#include <stdbool.h>
#include "config_store.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "inputs.h"
#include "mqtt_mgr.h"
#include "nvs_flash.h"
#include "ota_mgr.h"
#include "rgbw_engine.h"
#include "telemetry.h"
#include "web_server.h"
#include "wifi_mgr.h"

static const char *TAG = "main";

static bool s_sta_connected = false;
static bool s_ap_active = false;
static bool s_mqtt_connected = false;
static bool s_thermal_fault = false;

static void refresh_status_led(void)
{
    if (s_thermal_fault) {
        inputs_set_led_pattern(LED_PATTERN_FAULT);
    } else if (s_ap_active) {
        inputs_set_led_pattern(LED_PATTERN_AP_MODE);
    } else if (!s_sta_connected) {
        inputs_set_led_pattern(LED_PATTERN_CONNECTING);
    } else if (config_store_is_mqtt_enabled() && !s_mqtt_connected) {
        inputs_set_led_pattern(LED_PATTERN_MQTT_DOWN);
    } else {
        inputs_set_led_pattern(LED_PATTERN_HEALTHY);
    }
}

static void on_light_change(const light_state_t *state)
{
    mqtt_mgr_publish_light_state(state);
}

static void on_telemetry_sample(const telemetry_data_t *data, bool urgent)
{
    (void)urgent;
    s_thermal_fault = data->thermal_cutoff || data->thermal_throttled;
    refresh_status_led();
    mqtt_mgr_publish_telemetry(data);
}

static void on_input_state(int index, bool active, bool is_analog, uint8_t analog_pct)
{
    mqtt_mgr_publish_input_state(index, active, is_analog, analog_pct);
}

static void on_input_event(int index, const char *event_name)
{
    mqtt_mgr_publish_input_event(index, event_name);
}

static void on_input_mqtt_pub(const char *topic, const char *payload)
{
    mqtt_mgr_publish_raw(topic, payload, false);
}

static void on_force_ap(void)
{
    wifi_mgr_start_ap();
}

static void on_factory_reset(void)
{
    config_store_factory_reset();
    esp_restart();
}

static void on_wifi_change(bool sta_connected, bool ap_active)
{
    s_sta_connected = sta_connected;
    s_ap_active = ap_active;
    refresh_status_led();

    if (sta_connected) {
        mqtt_mgr_reconfigure();
    } else {
        mqtt_mgr_stop();
    }
}

static void on_mqtt_change(bool connected)
{
    s_mqtt_connected = connected;
    refresh_status_led();
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    ESP_ERROR_CHECK(config_store_init());
    ESP_ERROR_CHECK(telemetry_init(on_telemetry_sample));
    ESP_ERROR_CHECK(rgbw_engine_init(on_light_change));
    ESP_ERROR_CHECK(mqtt_mgr_init(on_mqtt_change));

    bool boot_ap = inputs_is_boot_ap_jumper_active();
    ESP_ERROR_CHECK(wifi_mgr_init(on_wifi_change, boot_ap));

    inputs_callbacks_t in_cbs = {
        .on_state_change = on_input_state,
        .on_event = on_input_event,
        .on_mqtt_publish = on_input_mqtt_pub,
        .on_force_ap = on_force_ap,
        .on_factory_reset = on_factory_reset,
    };
    ESP_ERROR_CHECK(inputs_init(&in_cbs));

    ESP_ERROR_CHECK(web_server_start());
    ota_mgr_schedule_validation();

    ESP_LOGI(TAG, "Shelly Plus RGBW PM firmware ready (device=%s, partition=%s)",
             config_store_get_device_id(), ota_mgr_running_partition_label());
}
