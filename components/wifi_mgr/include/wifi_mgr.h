#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool sta_connected;
    bool ap_active;
    char ssid[33];
    char ap_ssid[33];
    char ip[16];
    int8_t rssi;
    uint8_t last_disconnect_reason;
    char last_error[64];
} wifi_status_t;

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;
} wifi_scan_item_t;

typedef void (*wifi_state_cb_t)(bool sta_connected, bool ap_active);

esp_err_t wifi_mgr_init(wifi_state_cb_t on_change, bool start_in_ap);
void wifi_mgr_start_ap(void);
void wifi_mgr_reconnect(void);
void wifi_mgr_get_status(wifi_status_t *out);
int wifi_mgr_scan(wifi_scan_item_t *out_items, int max_items);

#ifdef __cplusplus
}
#endif
