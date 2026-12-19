#include "web_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "config_store.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "inputs.h"
#include "mqtt_mgr.h"
#include "ota_mgr.h"
#include "rgbw_engine.h"
#include "telemetry.h"
#include "wifi_mgr.h"

static const char *TAG = "web_server";

extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (str == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "JSON encode failed");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, str);
    cJSON_free(str);
    return err;
}

static cJSON *read_json_body(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 8192) {
        return NULL;
    }

    char *buf = calloc(1, (size_t)req->content_len + 1);
    if (buf == NULL) {
        return NULL;
    }

    int received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, buf + received, req->content_len - received);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            free(buf);
            return NULL;
        }
        received += r;
    }

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    size_t len = (size_t)(index_html_end - index_html_start);
    if (len > 0 && index_html_start[len - 1] == '\0') {
        len--;
    }
    return httpd_resp_send(req, (const char *)index_html_start, (ssize_t)len);
}

static esp_err_t captive_redirect_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, NULL, 0);
}

static const char *reset_reason_str(void)
{
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:
            return "POWERON";
        case ESP_RST_SW:
            return "SW_RESET";
        case ESP_RST_PANIC:
            return "PANIC";
        case ESP_RST_INT_WDT:
            return "INT_WDT";
        case ESP_RST_TASK_WDT:
            return "TASK_WDT";
        case ESP_RST_WDT:
            return "WDT";
        case ESP_RST_BROWNOUT:
            return "BROWNOUT";
        default:
            return "OTHER";
    }
}

static esp_err_t api_state_get(httpd_req_t *req)
{
    app_config_t cfg;
    config_store_get(&cfg);

    light_state_t ls;
    rgbw_engine_get_state(&ls);

    telemetry_data_t td;
    telemetry_get(&td);

    wifi_status_t wst;
    wifi_mgr_get_status(&wst);

    input_runtime_state_t ist[NUM_EXTERNAL_INPUTS];
    inputs_get_all_states(ist);

    const esp_app_desc_t *app = esp_app_get_description();

    cJSON *root = cJSON_CreateObject();

    cJSON *light = cJSON_AddObjectToObject(root, "light");
    cJSON_AddBoolToObject(light, "on", ls.on);
    cJSON_AddNumberToObject(light, "r", ls.r);
    cJSON_AddNumberToObject(light, "g", ls.g);
    cJSON_AddNumberToObject(light, "b", ls.b);
    cJSON_AddNumberToObject(light, "w", ls.w);
    cJSON_AddNumberToObject(light, "brightness", ls.brightness);
    cJSON_AddBoolToObject(light, "rainbow", ls.rainbow);
    cJSON_AddNumberToObject(light, "rainbow_transition_s", ls.rainbow_transition_s);
    cJSON_AddNumberToObject(light, "light_mode", ls.light_mode);
    cJSON_AddBoolToObject(light, "aux_w_on", ls.aux_w_on);

    cJSON *tel = cJSON_AddObjectToObject(root, "telemetry");
    cJSON_AddNumberToObject(tel, "power_w", td.power_w);
    cJSON_AddNumberToObject(tel, "voltage_v", td.voltage_v);
    cJSON_AddNumberToObject(tel, "current_a", td.current_a);
    cJSON_AddNumberToObject(tel, "temperature_c", td.temperature_c);
    cJSON_AddNumberToObject(tel, "raw_ntc_mv", td.raw_ntc_mv);
    cJSON_AddNumberToObject(tel, "raw_voltage_mv", td.raw_voltage_mv);
    cJSON_AddNumberToObject(tel, "raw_current_mv", td.raw_current_mv);
    cJSON_AddBoolToObject(tel, "thermal_throttled", td.thermal_throttled);
    cJSON_AddBoolToObject(tel, "thermal_cutoff", td.thermal_cutoff);
    cJSON_AddNumberToObject(tel, "uptime_s", td.uptime_s);
    cJSON_AddNumberToObject(tel, "free_heap", td.free_heap);

    cJSON *net = cJSON_AddObjectToObject(root, "network");
    cJSON_AddBoolToObject(net, "sta_connected", wst.sta_connected);
    cJSON_AddBoolToObject(net, "ap_active", wst.ap_active);
    cJSON_AddStringToObject(net, "ssid", wst.ssid);
    cJSON_AddStringToObject(net, "ap_ssid", wst.ap_ssid);
    cJSON_AddStringToObject(net, "ip", wst.ip);
    cJSON_AddNumberToObject(net, "rssi", wst.rssi);
    cJSON_AddBoolToObject(net, "mqtt_connected", mqtt_mgr_is_connected());
    cJSON_AddStringToObject(net, "base_topic", cfg.mqtt.base_topic);
    cJSON_AddNumberToObject(net, "last_disconnect_reason", wst.last_disconnect_reason);
    cJSON_AddStringToObject(net, "last_error", wst.last_error);

    int btn_raw = 0;
    int ext_raw[NUM_EXTERNAL_INPUTS] = {0};
    inputs_get_raw_pins(&btn_raw, ext_raw);

    cJSON *sys = cJSON_AddObjectToObject(root, "system");
    cJSON_AddStringToObject(sys, "fw", app->version);
    cJSON_AddStringToObject(sys, "device_id", config_store_get_device_id());
    cJSON_AddStringToObject(sys, "hostname", cfg.device.hostname);
    cJSON_AddStringToObject(sys, "partition", ota_mgr_running_partition_label());
    cJSON_AddStringToObject(sys, "reset_reason", reset_reason_str());
    cJSON_AddNumberToObject(sys, "btn_raw", btn_raw);
    cJSON *raw_arr = cJSON_AddArrayToObject(sys, "ext_raw");
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        cJSON_AddItemToArray(raw_arr, cJSON_CreateNumber(ext_raw[i]));
    }

    cJSON *ins = cJSON_AddArrayToObject(root, "inputs");
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "index", i + 1);
        cJSON_AddStringToObject(it, "name", cfg.inputs[i].name);
        cJSON_AddBoolToObject(it, "enabled", cfg.inputs[i].enabled);
        cJSON_AddNumberToObject(it, "mode", cfg.inputs[i].mode);
        cJSON_AddNumberToObject(it, "action", cfg.inputs[i].action);
        cJSON_AddBoolToObject(it, "active", ist[i].active);
        cJSON_AddNumberToObject(it, "analog_pct", ist[i].analog_pct);
        cJSON_AddItemToArray(ins, it);
    }

    return send_json(req, root);
}

static esp_err_t api_light_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    light_command_t cmd = {0};
    cJSON *v = NULL;

    if ((v = cJSON_GetObjectItem(root, "on")) && cJSON_IsBool(v)) {
        cmd.has_on = true;
        cmd.on = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "r")) && cJSON_IsNumber(v)) {
        cmd.has_r = true;
        cmd.r = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "g")) && cJSON_IsNumber(v)) {
        cmd.has_g = true;
        cmd.g = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "b")) && cJSON_IsNumber(v)) {
        cmd.has_b = true;
        cmd.b = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "w")) && cJSON_IsNumber(v)) {
        cmd.has_w = true;
        cmd.w = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "brightness")) && cJSON_IsNumber(v)) {
        cmd.has_brightness = true;
        cmd.brightness = (uint8_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "rainbow")) && cJSON_IsBool(v)) {
        cmd.has_rainbow = true;
        cmd.rainbow = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "rainbow_transition_s")) && cJSON_IsNumber(v)) {
        cmd.has_rainbow_transition = true;
        cmd.rainbow_transition_s = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "transition")) && cJSON_IsNumber(v)) {
        cmd.has_transition = true;
        cmd.transition_s = (float)v->valuedouble;
    }

    cJSON_Delete(root);
    rgbw_engine_apply_command(&cmd);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static esp_err_t api_aux_w_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *on = cJSON_GetObjectItem(root, "on");
    if (cJSON_IsBool(on)) {
        rgbw_engine_set_aux_w(cJSON_IsTrue(on));
    }
    cJSON_Delete(root);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static esp_err_t api_wifi_scan_get(httpd_req_t *req)
{
    wifi_scan_item_t items[16];
    int count = wifi_mgr_scan(items, 16);

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (int i = 0; i < count; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "ssid", items[i].ssid);
        cJSON_AddNumberToObject(it, "rssi", items[i].rssi);
        cJSON_AddBoolToObject(it, "open", items[i].open);
        cJSON_AddItemToArray(arr, it);
    }

    return send_json(req, root);
}

static esp_err_t api_config_wifi_get(httpd_req_t *req)
{
    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (uint8_t i = 0; i < cfg.wifi_count; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "ssid", cfg.wifi[i].ssid);
        cJSON_AddBoolToObject(it, "has_password", cfg.wifi[i].password[0] != '\0');
        cJSON_AddItemToArray(arr, it);
    }
    cJSON_AddStringToObject(root, "hostname", cfg.device.hostname);
    cJSON_AddBoolToObject(root, "has_ap_password", cfg.device.ap_password[0] != '\0');

    return send_json(req, root);
}

static void delayed_wifi_action_task(void *arg)
{
    int action = (int)(intptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(450));
    if (action == 1) {
        wifi_mgr_reconnect();
    } else if (action == 2) {
        wifi_mgr_start_ap();
    }
    vTaskDelete(NULL);
}

static esp_err_t api_config_wifi_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    app_config_t existing;
    config_store_get(&existing);

    wifi_cred_t next[MAX_WIFI_NETWORKS];
    memset(next, 0, sizeof(next));
    uint8_t count = 0;

    cJSON *arr = cJSON_GetObjectItem(root, "networks");
    if (cJSON_IsArray(arr)) {
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, arr) {
            if (count >= MAX_WIFI_NETWORKS) {
                break;
            }
            cJSON *ssid = cJSON_GetObjectItem(item, "ssid");
            cJSON *pass = cJSON_GetObjectItem(item, "password");
            if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
                continue;
            }
            strlcpy(next[count].ssid, ssid->valuestring, sizeof(next[count].ssid));
            if (cJSON_IsString(pass) && pass->valuestring[0] != '\0') {
                strlcpy(next[count].password, pass->valuestring, sizeof(next[count].password));
            } else {
                /* Preserve saved password if the SSID already existed */
                for (uint8_t k = 0; k < existing.wifi_count; k++) {
                    if (strcmp(existing.wifi[k].ssid, next[count].ssid) == 0) {
                        strlcpy(next[count].password, existing.wifi[k].password, sizeof(next[count].password));
                        break;
                    }
                }
            }
            count++;
        }
        config_store_save_wifi(next, count);
    }

    device_config_t dev = existing.device;
    bool dev_changed = false;
    cJSON *host = cJSON_GetObjectItem(root, "hostname");
    if (cJSON_IsString(host) && host->valuestring[0] != '\0') {
        strlcpy(dev.hostname, host->valuestring, sizeof(dev.hostname));
        dev_changed = true;
    }
    cJSON *ap_pw = cJSON_GetObjectItem(root, "ap_password");
    if (cJSON_IsString(ap_pw)) {
        if (ap_pw->valuestring[0] != '\0') {
            strlcpy(dev.ap_password, ap_pw->valuestring, sizeof(dev.ap_password));
            dev_changed = true;
        }
    }
    if (dev_changed) {
        config_store_save_device(&dev);
    }

    cJSON_Delete(root);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    esp_err_t err = send_json(req, resp);
    xTaskCreate(delayed_wifi_action_task, "wifi_act", 3072, (void *)(intptr_t)1, 5, NULL);
    return err;
}

static esp_err_t api_config_mqtt_get(httpd_req_t *req)
{
    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "enabled", cfg.mqtt.enabled);
    cJSON_AddStringToObject(root, "host", cfg.mqtt.host);
    cJSON_AddNumberToObject(root, "port", cfg.mqtt.port);
    cJSON_AddStringToObject(root, "username", cfg.mqtt.username);
    cJSON_AddBoolToObject(root, "has_password", cfg.mqtt.password[0] != '\0');
    cJSON_AddStringToObject(root, "base_topic", cfg.mqtt.base_topic);
    cJSON_AddBoolToObject(root, "ha_discovery", cfg.mqtt.ha_discovery);
    cJSON_AddStringToObject(root, "ha_prefix", cfg.mqtt.ha_prefix);

    return send_json(req, root);
}

static esp_err_t api_config_mqtt_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    app_config_t existing;
    config_store_get(&existing);
    mqtt_config_t mc = existing.mqtt;

    cJSON *v = NULL;
    if ((v = cJSON_GetObjectItem(root, "enabled")) && cJSON_IsBool(v)) {
        mc.enabled = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "host")) && cJSON_IsString(v)) {
        strlcpy(mc.host, v->valuestring, sizeof(mc.host));
    }
    if ((v = cJSON_GetObjectItem(root, "port")) && cJSON_IsNumber(v) && v->valueint > 0) {
        mc.port = (uint16_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "username")) && cJSON_IsString(v)) {
        strlcpy(mc.username, v->valuestring, sizeof(mc.username));
    }
    if ((v = cJSON_GetObjectItem(root, "password")) && cJSON_IsString(v) && v->valuestring[0] != '\0') {
        strlcpy(mc.password, v->valuestring, sizeof(mc.password));
    }
    if ((v = cJSON_GetObjectItem(root, "clear_password")) && cJSON_IsTrue(v)) {
        mc.password[0] = '\0';
    }
    if ((v = cJSON_GetObjectItem(root, "base_topic")) && cJSON_IsString(v) && v->valuestring[0] != '\0') {
        strlcpy(mc.base_topic, v->valuestring, sizeof(mc.base_topic));
    }
    if ((v = cJSON_GetObjectItem(root, "ha_discovery")) && cJSON_IsBool(v)) {
        mc.ha_discovery = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "ha_prefix")) && cJSON_IsString(v) && v->valuestring[0] != '\0') {
        strlcpy(mc.ha_prefix, v->valuestring, sizeof(mc.ha_prefix));
    }

    cJSON_Delete(root);
    config_store_save_mqtt(&mc);
    mqtt_mgr_reconfigure();

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static esp_err_t api_config_inputs_get(httpd_req_t *req)
{
    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(root, "inputs");
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddNumberToObject(it, "index", i + 1);
        cJSON_AddStringToObject(it, "name", cfg.inputs[i].name);
        cJSON_AddBoolToObject(it, "enabled", cfg.inputs[i].enabled);
        cJSON_AddNumberToObject(it, "mode", cfg.inputs[i].mode);
        cJSON_AddBoolToObject(it, "invert", cfg.inputs[i].invert);
        cJSON_AddNumberToObject(it, "action", cfg.inputs[i].action);
        cJSON_AddStringToObject(it, "mqtt_topic", cfg.inputs[i].mqtt_topic);
        cJSON_AddStringToObject(it, "mqtt_payload", cfg.inputs[i].mqtt_payload);
        cJSON_AddItemToArray(arr, it);
    }

    return send_json(req, root);
}

static esp_err_t api_config_inputs_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    app_config_t existing;
    config_store_get(&existing);

    cJSON *arr = cJSON_GetObjectItem(root, "inputs");
    if (cJSON_IsArray(arr)) {
        int idx = 0;
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, arr) {
            if (idx >= NUM_EXTERNAL_INPUTS) {
                break;
            }
            cJSON *v = NULL;
            if ((v = cJSON_GetObjectItem(item, "name")) && cJSON_IsString(v)) {
                strlcpy(existing.inputs[idx].name, v->valuestring, sizeof(existing.inputs[idx].name));
            }
            if ((v = cJSON_GetObjectItem(item, "enabled")) && cJSON_IsBool(v)) {
                existing.inputs[idx].enabled = cJSON_IsTrue(v);
            }
            if ((v = cJSON_GetObjectItem(item, "mode")) && cJSON_IsNumber(v)) {
                existing.inputs[idx].mode = (input_mode_t)v->valueint;
            }
            if ((v = cJSON_GetObjectItem(item, "invert")) && cJSON_IsBool(v)) {
                existing.inputs[idx].invert = cJSON_IsTrue(v);
            }
            if ((v = cJSON_GetObjectItem(item, "action")) && cJSON_IsNumber(v)) {
                existing.inputs[idx].action = (input_action_t)v->valueint;
            }
            if ((v = cJSON_GetObjectItem(item, "mqtt_topic")) && cJSON_IsString(v)) {
                strlcpy(existing.inputs[idx].mqtt_topic, v->valuestring, sizeof(existing.inputs[idx].mqtt_topic));
            }
            if ((v = cJSON_GetObjectItem(item, "mqtt_payload")) && cJSON_IsString(v)) {
                strlcpy(existing.inputs[idx].mqtt_payload, v->valuestring, sizeof(existing.inputs[idx].mqtt_payload));
            }
            idx++;
        }
        config_store_save_inputs(existing.inputs);
        mqtt_mgr_publish_ha_discovery();
    }

    cJSON_Delete(root);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static esp_err_t api_inputs_trigger_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *idx = cJSON_GetObjectItem(root, "index");
    if (!cJSON_IsNumber(idx) || idx->valueint < 1 || idx->valueint > NUM_EXTERNAL_INPUTS) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid input index");
        return ESP_FAIL;
    }

    int zero_based = idx->valueint - 1;
    cJSON_Delete(root);
    inputs_trigger_manual(zero_based);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static esp_err_t api_config_device_get(httpd_req_t *req)
{
    app_config_t cfg;
    config_store_get(&cfg);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "light_mode", cfg.device.light_mode);
    cJSON_AddBoolToObject(root, "hf_pwm_mode", cfg.device.hf_pwm_mode);
    cJSON_AddBoolToObject(root, "gamma_correction", cfg.device.gamma_correction);
    cJSON_AddNumberToObject(root, "default_transition_s", cfg.device.default_transition_s);
    cJSON_AddNumberToObject(root, "default_rainbow_transition_s", cfg.device.default_rainbow_transition_s);
    cJSON_AddBoolToObject(root, "rainbow_keep_white", cfg.device.rainbow_keep_white);
    cJSON_AddBoolToObject(root, "status_led_enabled", cfg.device.status_led_enabled);
    cJSON_AddNumberToObject(root, "power_on_mode", cfg.device.power_on_mode);
    cJSON_AddNumberToObject(root, "thermal_throttle_c", cfg.device.thermal_throttle_c);
    cJSON_AddNumberToObject(root, "thermal_cutoff_c", cfg.device.thermal_cutoff_c);
    cJSON_AddNumberToObject(root, "voltage_scale", cfg.device.voltage_scale);
    cJSON_AddNumberToObject(root, "current_zero_mv", cfg.device.current_zero_mv);
    cJSON_AddNumberToObject(root, "current_amps_per_mv", cfg.device.current_amps_per_mv);

    return send_json(req, root);
}

static esp_err_t api_config_device_post(httpd_req_t *req)
{
    cJSON *root = read_json_body(req);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    app_config_t existing;
    config_store_get(&existing);
    device_config_t dev = existing.device;
    bool mode_changed = false;

    cJSON *v = NULL;
    if ((v = cJSON_GetObjectItem(root, "light_mode")) && cJSON_IsNumber(v) &&
        v->valueint >= LIGHT_MODE_RGBW && v->valueint <= LIGHT_MODE_RGB_AUX_W) {
        mode_changed = (dev.light_mode != (light_mode_t)v->valueint);
        dev.light_mode = (light_mode_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "hf_pwm_mode")) && cJSON_IsBool(v)) {
        dev.hf_pwm_mode = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "gamma_correction")) && cJSON_IsBool(v)) {
        dev.gamma_correction = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "default_transition_s")) && cJSON_IsNumber(v)) {
        dev.default_transition_s = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "default_rainbow_transition_s")) && cJSON_IsNumber(v)) {
        dev.default_rainbow_transition_s = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "rainbow_keep_white")) && cJSON_IsBool(v)) {
        dev.rainbow_keep_white = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "status_led_enabled")) && cJSON_IsBool(v)) {
        dev.status_led_enabled = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItem(root, "power_on_mode")) && cJSON_IsNumber(v)) {
        dev.power_on_mode = (power_on_mode_t)v->valueint;
    }
    if ((v = cJSON_GetObjectItem(root, "thermal_throttle_c")) && cJSON_IsNumber(v)) {
        dev.thermal_throttle_c = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "thermal_cutoff_c")) && cJSON_IsNumber(v)) {
        dev.thermal_cutoff_c = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "voltage_scale")) && cJSON_IsNumber(v)) {
        dev.voltage_scale = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "current_zero_mv")) && cJSON_IsNumber(v)) {
        dev.current_zero_mv = (float)v->valuedouble;
    }
    if ((v = cJSON_GetObjectItem(root, "current_amps_per_mv")) && cJSON_IsNumber(v)) {
        dev.current_amps_per_mv = (float)v->valuedouble;
    }

    cJSON_Delete(root);
    config_store_save_device(&dev);
    rgbw_engine_reconfigure();
    if (mode_changed) {
        mqtt_mgr_publish_ha_discovery();
    }

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static void delayed_reboot_task(void *arg)
{
    bool reset = (arg != NULL);
    vTaskDelay(pdMS_TO_TICKS(500));
    if (reset) {
        config_store_factory_reset();
    }
    esp_restart();
}

static esp_err_t api_system_reboot_post(httpd_req_t *req)
{
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    send_json(req, resp);
    xTaskCreate(delayed_reboot_task, "reboot", 4096, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t api_system_reset_post(httpd_req_t *req)
{
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    send_json(req, resp);
    xTaskCreate(delayed_reboot_task, "freset", 4096, (void *)1, 5, NULL);
    return ESP_OK;
}

static esp_err_t api_system_ap_post(httpd_req_t *req)
{
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    esp_err_t err = send_json(req, resp);
    xTaskCreate(delayed_wifi_action_task, "wifi_ap", 3072, (void *)(intptr_t)2, 5, NULL);
    return err;
}

static esp_err_t api_mqtt_discovery_post(httpd_req_t *req)
{
    mqtt_mgr_publish_ha_discovery();
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    return send_json(req, resp);
}

static esp_err_t http_404_error_handler(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    wifi_status_t wst;
    wifi_mgr_get_status(&wst);
    if (wst.ap_active && strncmp(req->uri, "/api/", 5) != 0) {
        return captive_redirect_handler(req);
    }
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    return ESP_FAIL;
}

esp_err_t web_server_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 24;
    config.max_open_sockets = 10;
    config.stack_size = 8192;
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 15;
    config.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = index_handler},
        {.uri = "/generate_204", .method = HTTP_GET, .handler = captive_redirect_handler},
        {.uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = captive_redirect_handler},
        {.uri = "/connecttest.txt", .method = HTTP_GET, .handler = captive_redirect_handler},
        {.uri = "/ncsi.txt", .method = HTTP_GET, .handler = captive_redirect_handler},
        {.uri = "/api/state", .method = HTTP_GET, .handler = api_state_get},
        {.uri = "/api/light", .method = HTTP_POST, .handler = api_light_post},
        {.uri = "/api/aux/w", .method = HTTP_POST, .handler = api_aux_w_post},
        {.uri = "/api/wifi/scan", .method = HTTP_GET, .handler = api_wifi_scan_get},
        {.uri = "/api/config/wifi", .method = HTTP_GET, .handler = api_config_wifi_get},
        {.uri = "/api/config/wifi", .method = HTTP_POST, .handler = api_config_wifi_post},
        {.uri = "/api/config/mqtt", .method = HTTP_GET, .handler = api_config_mqtt_get},
        {.uri = "/api/config/mqtt", .method = HTTP_POST, .handler = api_config_mqtt_post},
        {.uri = "/api/mqtt/discovery", .method = HTTP_POST, .handler = api_mqtt_discovery_post},
        {.uri = "/api/config/inputs", .method = HTTP_GET, .handler = api_config_inputs_get},
        {.uri = "/api/config/inputs", .method = HTTP_POST, .handler = api_config_inputs_post},
        {.uri = "/api/inputs/trigger", .method = HTTP_POST, .handler = api_inputs_trigger_post},
        {.uri = "/api/config/device", .method = HTTP_GET, .handler = api_config_device_get},
        {.uri = "/api/config/device", .method = HTTP_POST, .handler = api_config_device_post},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = ota_mgr_handle_upload},
        {.uri = "/api/system/reboot", .method = HTTP_POST, .handler = api_system_reboot_post},
        {.uri = "/api/system/factory-reset", .method = HTTP_POST, .handler = api_system_reset_post},
        {.uri = "/api/system/ap", .method = HTTP_POST, .handler = api_system_ap_post},
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    }
    httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, http_404_error_handler);

    ESP_LOGI(TAG, "HTTP server listening on port %u", config.server_port);
    return ESP_OK;
}
