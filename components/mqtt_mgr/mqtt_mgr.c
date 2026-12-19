#include "mqtt_mgr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "config_store.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "inputs.h"
#include "mqtt_client.h"
#include "wifi_mgr.h"

static const char *TAG = "mqtt_mgr";

static SemaphoreHandle_t s_mutex = NULL;
static esp_mqtt_client_handle_t s_client = NULL;
static volatile bool s_connected = false;
static mqtt_conn_cb_t s_on_conn = NULL;

static void make_topic(char *buf, size_t len, const char *base, const char *suffix)
{
    snprintf(buf, len, "%s/%s", base, suffix);
}

static void safe_publish(const char *topic, const char *payload, int qos, int retain)
{
    if (topic == NULL || topic[0] == '\0' || payload == NULL) {
        return;
    }

    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    if (s_connected && s_client != NULL) {
        esp_mqtt_client_publish(s_client, topic, payload, 0, qos, retain);
    }
    xSemaphoreGiveRecursive(s_mutex);
}

static cJSON *build_ha_device_obj(const app_config_t *cfg)
{
    wifi_status_t wst;
    wifi_mgr_get_status(&wst);
    const esp_app_desc_t *app = esp_app_get_description();

    cJSON *dev = cJSON_CreateObject();
    cJSON *ids = cJSON_CreateArray();
    cJSON_AddItemToArray(ids, cJSON_CreateString(config_store_get_device_id()));
    cJSON_AddItemToObject(dev, "identifiers", ids);
    cJSON_AddStringToObject(dev, "name", cfg->device.hostname[0] ? cfg->device.hostname : "Shelly Plus RGBW PM");
    cJSON_AddStringToObject(dev, "manufacturer", "Shelly (Custom Firmware)");
    cJSON_AddStringToObject(dev, "model", "Plus RGBW PM");
    cJSON_AddStringToObject(dev, "sw_version", app->version);

    if (wst.ip[0] != '\0') {
        char url[48];
        snprintf(url, sizeof(url), "http://%s", wst.ip);
        cJSON_AddStringToObject(dev, "configuration_url", url);
    }
    return dev;
}

static void publish_json_retained(const char *topic, cJSON *root)
{
    if (root == NULL) {
        return;
    }

    char *str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (str != NULL) {
        safe_publish(topic, str, 1, 1);
        cJSON_free(str);
    }
}

static void publish_ha_sensor(const app_config_t *cfg, const char *key, const char *name,
                              const char *val_tpl, const char *unit, const char *dev_class,
                              const char *state_class)
{
    char disc_topic[128];
    char state_topic[96];
    char avail_topic[96];
    char uid[64];

    const char *dev_id = config_store_get_device_id();
    snprintf(disc_topic, sizeof(disc_topic), "%s/sensor/%s_%s/config", cfg->mqtt.ha_prefix, dev_id, key);
    make_topic(state_topic, sizeof(state_topic), cfg->mqtt.base_topic, "telemetry");
    make_topic(avail_topic, sizeof(avail_topic), cfg->mqtt.base_topic, "availability");
    snprintf(uid, sizeof(uid), "%s_%s", dev_id, key);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", name);
    cJSON_AddStringToObject(root, "unique_id", uid);
    cJSON_AddStringToObject(root, "state_topic", state_topic);
    cJSON_AddStringToObject(root, "value_template", val_tpl);
    cJSON_AddStringToObject(root, "availability_topic", avail_topic);
    if (unit != NULL) {
        cJSON_AddStringToObject(root, "unit_of_measurement", unit);
    }
    if (dev_class != NULL) {
        cJSON_AddStringToObject(root, "device_class", dev_class);
    }
    if (state_class != NULL) {
        cJSON_AddStringToObject(root, "state_class", state_class);
    }
    cJSON_AddItemToObject(root, "device", build_ha_device_obj(cfg));
    publish_json_retained(disc_topic, root);
}

void mqtt_mgr_publish_ha_discovery(void)
{
    if (!s_connected) {
        return;
    }

    app_config_t *cfg = malloc(sizeof(app_config_t));
    if (cfg == NULL) {
        return;
    }
    config_store_get(cfg);

    if (!cfg->mqtt.ha_discovery || cfg->mqtt.ha_prefix[0] == '\0') {
        free(cfg);
        return;
    }

    const char *dev_id = config_store_get_device_id();
    const char *base = cfg->mqtt.base_topic;
    char disc_topic[128];
    char cmd_topic[96];
    char state_topic[96];
    char avail_topic[96];
    char uid[64];

    make_topic(cmd_topic, sizeof(cmd_topic), base, "light/set");
    make_topic(state_topic, sizeof(state_topic), base, "light/state");
    make_topic(avail_topic, sizeof(avail_topic), base, "availability");

    /* 1. RGBW or RGB Light entity */
    snprintf(disc_topic, sizeof(disc_topic), "%s/light/%s/config", cfg->mqtt.ha_prefix, dev_id);
    snprintf(uid, sizeof(uid), "%s_light", dev_id);

    bool is_rgbw = (cfg->device.light_mode == LIGHT_MODE_RGBW);
    cJSON *light = cJSON_CreateObject();
    cJSON_AddStringToObject(light, "name", is_rgbw ? "RGBW Strip" : "RGB Strip");
    cJSON_AddStringToObject(light, "unique_id", uid);
    cJSON_AddStringToObject(light, "schema", "json");
    cJSON_AddStringToObject(light, "command_topic", cmd_topic);
    cJSON_AddStringToObject(light, "state_topic", state_topic);
    cJSON_AddStringToObject(light, "availability_topic", avail_topic);
    cJSON_AddStringToObject(light, "payload_available", "online");
    cJSON_AddStringToObject(light, "payload_not_available", "offline");
    cJSON_AddBoolToObject(light, "brightness", true);
    cJSON_AddNumberToObject(light, "brightness_scale", 255);
    cJSON_AddBoolToObject(light, "optimistic", false);

    cJSON *modes = cJSON_CreateArray();
    cJSON_AddItemToArray(modes, cJSON_CreateString(is_rgbw ? "rgbw" : "rgb"));
    cJSON_AddItemToObject(light, "supported_color_modes", modes);

    cJSON_AddBoolToObject(light, "effect", true);
    cJSON *effects = cJSON_CreateArray();
    cJSON_AddItemToArray(effects, cJSON_CreateString("solid"));
    cJSON_AddItemToArray(effects, cJSON_CreateString("rainbow"));
    cJSON_AddItemToObject(light, "effect_list", effects);

    cJSON_AddItemToObject(light, "device", build_ha_device_obj(cfg));
    publish_json_retained(disc_topic, light);

    /* 2. Rainbow transition speed Number entity */
    snprintf(disc_topic, sizeof(disc_topic), "%s/number/%s_rainbow_speed/config", cfg->mqtt.ha_prefix, dev_id);
    snprintf(uid, sizeof(uid), "%s_rainbow_speed", dev_id);

    cJSON *num = cJSON_CreateObject();
    cJSON_AddStringToObject(num, "name", "Rainbow Transition Time");
    cJSON_AddStringToObject(num, "unique_id", uid);
    cJSON_AddStringToObject(num, "command_topic", cmd_topic);
    cJSON_AddStringToObject(num, "command_template", "{\"rainbow_transition_s\": {{ value }}}");
    cJSON_AddStringToObject(num, "state_topic", state_topic);
    cJSON_AddStringToObject(num, "value_template", "{{ value_json.rainbow_transition_s }}");
    cJSON_AddStringToObject(num, "availability_topic", avail_topic);
    cJSON_AddNumberToObject(num, "min", 0.5);
    cJSON_AddNumberToObject(num, "max", 300.0);
    cJSON_AddNumberToObject(num, "step", 0.5);
    cJSON_AddStringToObject(num, "unit_of_measurement", "s");
    cJSON_AddStringToObject(num, "mode", "slider");
    cJSON_AddStringToObject(num, "icon", "mdi:looks");
    cJSON_AddItemToObject(num, "device", build_ha_device_obj(cfg));
    publish_json_retained(disc_topic, num);

    /* 3. Telemetry sensors */
    publish_ha_sensor(cfg, "power", "Power", "{{ value_json.power_w }}", "W", "power", "measurement");
    publish_ha_sensor(cfg, "voltage", "Voltage", "{{ value_json.voltage_v }}", "V", "voltage", "measurement");
    publish_ha_sensor(cfg, "current", "Current", "{{ value_json.current_a }}", "A", "current", "measurement");
    publish_ha_sensor(cfg, "temp", "Board Temperature", "{{ value_json.temperature_c }}", "°C", "temperature", "measurement");

    /* 4. Inputs I1-I4 */
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        const input_config_t *icfg = &cfg->inputs[i];
        char in_state[96];
        snprintf(in_state, sizeof(in_state), "%s/input/%d/state", base, i + 1);
        snprintf(uid, sizeof(uid), "%s_input_%d", dev_id, i + 1);

        if (!icfg->enabled || icfg->action == INPUT_ACTION_FORCE_AP_MODE) {
            snprintf(disc_topic, sizeof(disc_topic), "%s/binary_sensor/%s_input_%d/config", cfg->mqtt.ha_prefix, dev_id, i + 1);
            safe_publish(disc_topic, "", 1, 1);
            snprintf(disc_topic, sizeof(disc_topic), "%s/sensor/%s_input_%d/config", cfg->mqtt.ha_prefix, dev_id, i + 1);
            safe_publish(disc_topic, "", 1, 1);
            continue;
        }

        if (icfg->mode == INPUT_MODE_ANALOG) {
            snprintf(disc_topic, sizeof(disc_topic), "%s/sensor/%s_input_%d/config", cfg->mqtt.ha_prefix, dev_id, i + 1);
            cJSON *sen = cJSON_CreateObject();
            cJSON_AddStringToObject(sen, "name", icfg->name);
            cJSON_AddStringToObject(sen, "unique_id", uid);
            cJSON_AddStringToObject(sen, "state_topic", in_state);
            cJSON_AddStringToObject(sen, "availability_topic", avail_topic);
            cJSON_AddStringToObject(sen, "unit_of_measurement", "%");
            cJSON_AddItemToObject(sen, "device", build_ha_device_obj(cfg));
            publish_json_retained(disc_topic, sen);
        } else {
            snprintf(disc_topic, sizeof(disc_topic), "%s/binary_sensor/%s_input_%d/config", cfg->mqtt.ha_prefix, dev_id, i + 1);
            cJSON *bin = cJSON_CreateObject();
            cJSON_AddStringToObject(bin, "name", icfg->name);
            cJSON_AddStringToObject(bin, "unique_id", uid);
            cJSON_AddStringToObject(bin, "state_topic", in_state);
            cJSON_AddStringToObject(bin, "availability_topic", avail_topic);
            cJSON_AddStringToObject(bin, "payload_on", "ON");
            cJSON_AddStringToObject(bin, "payload_off", "OFF");
            cJSON_AddItemToObject(bin, "device", build_ha_device_obj(cfg));
            publish_json_retained(disc_topic, bin);
        }
    }

    /* 5. Optional Aux W DC Switch */
    snprintf(disc_topic, sizeof(disc_topic), "%s/switch/%s_aux_w/config", cfg->mqtt.ha_prefix, dev_id);
    if (cfg->device.light_mode == LIGHT_MODE_RGB_AUX_W) {
        char aux_cmd[96];
        char aux_state[96];
        make_topic(aux_cmd, sizeof(aux_cmd), base, "aux/w/set");
        make_topic(aux_state, sizeof(aux_state), base, "aux/w/state");
        snprintf(uid, sizeof(uid), "%s_aux_w", dev_id);

        cJSON *sw = cJSON_CreateObject();
        cJSON_AddStringToObject(sw, "name", "Aux Output W");
        cJSON_AddStringToObject(sw, "unique_id", uid);
        cJSON_AddStringToObject(sw, "command_topic", aux_cmd);
        cJSON_AddStringToObject(sw, "state_topic", aux_state);
        cJSON_AddStringToObject(sw, "availability_topic", avail_topic);
        cJSON_AddStringToObject(sw, "payload_on", "ON");
        cJSON_AddStringToObject(sw, "payload_off", "OFF");
        cJSON_AddItemToObject(sw, "device", build_ha_device_obj(cfg));
        publish_json_retained(disc_topic, sw);
    } else {
        safe_publish(disc_topic, "", 1, 1);
    }

    /* 6. Restart button */
    snprintf(disc_topic, sizeof(disc_topic), "%s/button/%s_restart/config", cfg->mqtt.ha_prefix, dev_id);
    snprintf(uid, sizeof(uid), "%s_restart", dev_id);
    char sys_cmd[96];
    make_topic(sys_cmd, sizeof(sys_cmd), base, "command");

    cJSON *btn = cJSON_CreateObject();
    cJSON_AddStringToObject(btn, "name", "Restart");
    cJSON_AddStringToObject(btn, "unique_id", uid);
    cJSON_AddStringToObject(btn, "command_topic", sys_cmd);
    cJSON_AddStringToObject(btn, "payload_press", "reboot");
    cJSON_AddStringToObject(btn, "availability_topic", avail_topic);
    cJSON_AddStringToObject(btn, "device_class", "restart");
    cJSON_AddItemToObject(btn, "device", build_ha_device_obj(cfg));
    publish_json_retained(disc_topic, btn);

    ESP_LOGI(TAG, "Published Home Assistant discovery under %s/", cfg->mqtt.ha_prefix);
    free(cfg);
}

static bool parse_u8_range(const cJSON *item, uint8_t *out)
{
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    double v = item->valuedouble;
    if (v < 0.0 || v > 255.0) {
        return false;
    }
    *out = (uint8_t)(v + 0.5);
    return true;
}

static void handle_light_set(const char *data, int len)
{
    if (data == NULL || len <= 0 || len > 1024) {
        return;
    }

    char *copy = calloc(1, (size_t)len + 1);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, data, (size_t)len);

    cJSON *root = cJSON_Parse(copy);
    free(copy);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return;
    }

    light_command_t cmd = {0};

    cJSON *state = cJSON_GetObjectItem(root, "state");
    if (cJSON_IsString(state)) {
        if (strcasecmp(state->valuestring, "ON") == 0) {
            cmd.has_on = true;
            cmd.on = true;
        } else if (strcasecmp(state->valuestring, "OFF") == 0) {
            cmd.has_on = true;
            cmd.on = false;
        }
    }

    cJSON *bri = cJSON_GetObjectItem(root, "brightness");
    if (bri != NULL) {
        if (parse_u8_range(bri, &cmd.brightness)) {
            cmd.has_brightness = true;
        } else {
            cJSON_Delete(root);
            return;
        }
    }

    cJSON *color = cJSON_GetObjectItem(root, "color");
    if (cJSON_IsObject(color)) {
        cJSON *r = cJSON_GetObjectItem(color, "r");
        cJSON *g = cJSON_GetObjectItem(color, "g");
        cJSON *b = cJSON_GetObjectItem(color, "b");
        cJSON *w = cJSON_GetObjectItem(color, "w");
        if (r && parse_u8_range(r, &cmd.r)) {
            cmd.has_r = true;
        }
        if (g && parse_u8_range(g, &cmd.g)) {
            cmd.has_g = true;
        }
        if (b && parse_u8_range(b, &cmd.b)) {
            cmd.has_b = true;
        }
        if (w && parse_u8_range(w, &cmd.w)) {
            cmd.has_w = true;
        }
    }

    cJSON *wv = cJSON_GetObjectItem(root, "white_value");
    if (wv && parse_u8_range(wv, &cmd.w)) {
        cmd.has_w = true;
    }

    cJSON *eff = cJSON_GetObjectItem(root, "effect");
    if (cJSON_IsString(eff)) {
        if (strcasecmp(eff->valuestring, "rainbow") == 0) {
            cmd.has_rainbow = true;
            cmd.rainbow = true;
        } else if (strcasecmp(eff->valuestring, "solid") == 0 ||
                   strcasecmp(eff->valuestring, "none") == 0) {
            cmd.has_rainbow = true;
            cmd.rainbow = false;
        }
    }

    cJSON *rs = cJSON_GetObjectItem(root, "rainbow_transition_s");
    if (cJSON_IsNumber(rs) && rs->valuedouble >= 0.5 && rs->valuedouble <= 300.0) {
        cmd.has_rainbow_transition = true;
        cmd.rainbow_transition_s = (float)rs->valuedouble;
    }

    cJSON *tr = cJSON_GetObjectItem(root, "transition");
    if (cJSON_IsNumber(tr) && tr->valuedouble >= 0.0 && tr->valuedouble <= 30.0) {
        cmd.has_transition = true;
        cmd.transition_s = (float)tr->valuedouble;
    }

    cJSON_Delete(root);
    rgbw_engine_apply_command(&cmd);
}

static void mqtt_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)base;
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    mqtt_config_t mc;
    config_store_get_mqtt(&mc);

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED: {
            s_connected = true;
            ESP_LOGI(TAG, "MQTT connected to %s:%u (base=%s)",
                     mc.host, mc.port, mc.base_topic);

            char topic[96];
            make_topic(topic, sizeof(topic), mc.base_topic, "availability");
            esp_mqtt_client_publish(ev->client, topic, "online", 0, 1, 1);

            make_topic(topic, sizeof(topic), mc.base_topic, "light/set");
            esp_mqtt_client_subscribe(ev->client, topic, 1);

            make_topic(topic, sizeof(topic), mc.base_topic, "aux/w/set");
            esp_mqtt_client_subscribe(ev->client, topic, 1);

            make_topic(topic, sizeof(topic), mc.base_topic, "command");
            esp_mqtt_client_subscribe(ev->client, topic, 1);

            if (mc.ha_discovery && mc.ha_prefix[0] != '\0') {
                snprintf(topic, sizeof(topic), "%s/status", mc.ha_prefix);
                esp_mqtt_client_subscribe(ev->client, topic, 0);
                mqtt_mgr_publish_ha_discovery();
            }

            light_state_t ls;
            rgbw_engine_get_state(&ls);
            mqtt_mgr_publish_light_state(&ls);

            telemetry_data_t td;
            telemetry_get(&td);
            mqtt_mgr_publish_telemetry(&td);

            if (s_on_conn) {
                s_on_conn(true);
            }
            break;
        }
        case MQTT_EVENT_DISCONNECTED:
            s_connected = false;
            ESP_LOGW(TAG, "MQTT disconnected");
            if (s_on_conn) {
                s_on_conn(false);
            }
            break;
        case MQTT_EVENT_DATA: {
            char topic[128] = {0};
            int tlen = ev->topic_len < (int)sizeof(topic) - 1 ? ev->topic_len : (int)sizeof(topic) - 1;
            memcpy(topic, ev->topic, (size_t)tlen);

            char expected[128];
            make_topic(expected, sizeof(expected), mc.base_topic, "light/set");
            if (strcmp(topic, expected) == 0) {
                handle_light_set(ev->data, ev->data_len);
                break;
            }

            make_topic(expected, sizeof(expected), mc.base_topic, "aux/w/set");
            if (strcmp(topic, expected) == 0) {
                if (ev->data_len >= 2 && strncasecmp(ev->data, "ON", 2) == 0) {
                    rgbw_engine_set_aux_w(true);
                } else if (ev->data_len >= 3 && strncasecmp(ev->data, "OFF", 3) == 0) {
                    rgbw_engine_set_aux_w(false);
                }
                break;
            }

            make_topic(expected, sizeof(expected), mc.base_topic, "command");
            if (strcmp(topic, expected) == 0) {
                if (ev->data_len == 6 && strncasecmp(ev->data, "reboot", 6) == 0) {
                    esp_restart();
                } else if (ev->data_len == 8 && strncasecmp(ev->data, "identify", 8) == 0) {
                    inputs_identify_blink();
                } else if (ev->data_len == 17 && strncasecmp(ev->data, "publish_discovery", 17) == 0) {
                    mqtt_mgr_publish_ha_discovery();
                }
                break;
            }

            snprintf(expected, sizeof(expected), "%s/status", mc.ha_prefix);
            if (mc.ha_discovery && strcmp(topic, expected) == 0) {
                if (ev->data_len == 6 && strncasecmp(ev->data, "online", 6) == 0) {
                    mqtt_mgr_publish_ha_discovery();
                }
            }
            break;
        }
        default:
            break;
    }
}

static void start_client_locked(void)
{
    mqtt_config_t mc;
    config_store_get_mqtt(&mc);

    if (!mc.enabled || mc.host[0] == '\0') {
        ESP_LOGI(TAG, "MQTT disabled or broker host unset");
        return;
    }

    char uri[128];
    snprintf(uri, sizeof(uri), "mqtt://%s:%u", mc.host, mc.port ? mc.port : 1883);

    char lwt_topic[96];
    make_topic(lwt_topic, sizeof(lwt_topic), mc.base_topic, "availability");

    esp_mqtt_client_config_t mcfg = {
        .broker.address.uri = uri,
        .credentials.client_id = config_store_get_device_id(),
        .credentials.username = mc.username[0] ? mc.username : NULL,
        .credentials.authentication.password = mc.password[0] ? mc.password : NULL,
        .session.last_will.topic = lwt_topic,
        .session.last_will.msg = "offline",
        .session.last_will.qos = 1,
        .session.last_will.retain = 1,
        .session.keepalive = 30,
    };

    s_client = esp_mqtt_client_init(&mcfg);
    if (s_client != NULL) {
        esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
        esp_mqtt_client_start(s_client);
    }
}

esp_err_t mqtt_mgr_init(mqtt_conn_cb_t on_conn_change)
{
    s_on_conn = on_conn_change;
    s_mutex = xSemaphoreCreateRecursiveMutex();
    return ESP_OK;
}

void mqtt_mgr_stop(void)
{
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    if (s_client != NULL) {
        s_connected = false;
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
    xSemaphoreGiveRecursive(s_mutex);
}

void mqtt_mgr_reconfigure(void)
{
    xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY);
    if (s_client != NULL) {
        s_connected = false;
        esp_mqtt_client_stop(s_client);
        esp_mqtt_client_destroy(s_client);
        s_client = NULL;
    }
    start_client_locked();
    xSemaphoreGiveRecursive(s_mutex);
}

bool mqtt_mgr_is_connected(void)
{
    return s_connected;
}

void mqtt_mgr_publish_light_state(const light_state_t *state)
{
    if (!s_connected || state == NULL) {
        return;
    }

    mqtt_config_t mc;
    config_store_get_mqtt(&mc);

    char topic[96];
    make_topic(topic, sizeof(topic), mc.base_topic, "light/state");

    bool is_rgbw = (state->light_mode == LIGHT_MODE_RGBW);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "state", state->on ? "ON" : "OFF");
    cJSON_AddNumberToObject(root, "brightness", state->brightness);
    cJSON_AddStringToObject(root, "color_mode", is_rgbw ? "rgbw" : "rgb");

    cJSON *color = cJSON_CreateObject();
    cJSON_AddNumberToObject(color, "r", state->r);
    cJSON_AddNumberToObject(color, "g", state->g);
    cJSON_AddNumberToObject(color, "b", state->b);
    if (is_rgbw) {
        cJSON_AddNumberToObject(color, "w", state->w);
    }
    cJSON_AddItemToObject(root, "color", color);
    cJSON_AddStringToObject(root, "effect", state->rainbow ? "rainbow" : "solid");
    cJSON_AddNumberToObject(root, "rainbow_transition_s", ((int)(state->rainbow_transition_s * 10.0f + 0.5f)) / 10.0);

    publish_json_retained(topic, root);

    if (state->light_mode == LIGHT_MODE_RGB_AUX_W) {
        make_topic(topic, sizeof(topic), mc.base_topic, "aux/w/state");
        safe_publish(topic, state->aux_w_on ? "ON" : "OFF", 1, 1);
    }
}

void mqtt_mgr_publish_telemetry(const telemetry_data_t *data)
{
    if (!s_connected || data == NULL) {
        return;
    }

    mqtt_config_t mc;
    config_store_get_mqtt(&mc);

    wifi_status_t wst;
    wifi_mgr_get_status(&wst);
    const esp_app_desc_t *app = esp_app_get_description();

    char topic[96];
    make_topic(topic, sizeof(topic), mc.base_topic, "telemetry");

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "power_w", ((int)(data->power_w * 100.0f + 0.5f)) / 100.0);
    cJSON_AddNumberToObject(root, "voltage_v", ((int)(data->voltage_v * 100.0f + 0.5f)) / 100.0);
    cJSON_AddNumberToObject(root, "current_a", ((int)(data->current_a * 1000.0f + 0.5f)) / 1000.0);
    cJSON_AddNumberToObject(root, "temperature_c", ((int)(data->temperature_c * 10.0f + 0.5f)) / 10.0);
    cJSON_AddBoolToObject(root, "thermal_throttled", data->thermal_throttled);
    cJSON_AddBoolToObject(root, "thermal_cutoff", data->thermal_cutoff);
    cJSON_AddNumberToObject(root, "rssi_dbm", wst.rssi);
    cJSON_AddNumberToObject(root, "uptime_s", data->uptime_s);
    cJSON_AddStringToObject(root, "ip", wst.ip);
    cJSON_AddStringToObject(root, "fw", app->version);

    publish_json_retained(topic, root);
}

void mqtt_mgr_publish_input_state(int index, bool active, bool is_analog, uint8_t analog_pct)
{
    if (!s_connected || index < 0 || index >= NUM_EXTERNAL_INPUTS) {
        return;
    }

    mqtt_config_t mc;
    config_store_get_mqtt(&mc);

    char topic[96];
    snprintf(topic, sizeof(topic), "%s/input/%d/state", mc.base_topic, index + 1);

    if (is_analog) {
        char val[8];
        snprintf(val, sizeof(val), "%u", analog_pct);
        safe_publish(topic, val, 1, 1);
    } else {
        safe_publish(topic, active ? "ON" : "OFF", 1, 1);
    }
}

void mqtt_mgr_publish_input_event(int index, const char *event_name)
{
    if (!s_connected || event_name == NULL || index < 0 || index >= NUM_EXTERNAL_INPUTS) {
        return;
    }

    mqtt_config_t mc;
    config_store_get_mqtt(&mc);

    char topic[96];
    snprintf(topic, sizeof(topic), "%s/input/%d/event", mc.base_topic, index + 1);
    safe_publish(topic, event_name, 0, 0);
}

void mqtt_mgr_publish_raw(const char *topic, const char *payload, bool retain)
{
    if (!s_connected || topic == NULL || topic[0] == '\0') {
        return;
    }
    safe_publish(topic, payload ? payload : "", 1, retain ? 1 : 0);
}
