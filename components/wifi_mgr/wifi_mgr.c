#include "wifi_mgr.h"

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include "config_store.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "wifi_mgr";

#define BIT_STA_GOT_IP      BIT0
#define BIT_STA_FAIL        BIT1
#define BIT_RECONNECT_REQ   BIT2
#define BIT_FORCE_AP_REQ    BIT3
#define BIT_STA_STARTED     BIT4

#define AP_RETRY_INTERVAL_MS    (10 * 60 * 1000)
#define STA_ATTEMPT_TIMEOUT_MS  15000
#define STA_MAX_RETRIES         3
#define MAX_CACHED_SCAN         16

static EventGroupHandle_t s_events = NULL;
static SemaphoreHandle_t s_mutex = NULL;
static esp_netif_t *s_sta_netif = NULL;
static wifi_state_cb_t s_on_change = NULL;

static wifi_status_t s_status;
static bool s_dns_running = false;
static volatile bool s_sta_connecting = false;
static bool s_start_in_ap = false;
static int s_retry_in_current = 0;

static wifi_scan_item_t s_cached_scan[MAX_CACHED_SCAN];
static int s_cached_scan_count = 0;

static void notify_state(void)
{
    bool sta = false;
    bool ap = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    sta = s_status.sta_connected;
    ap = s_status.ap_active;
    xSemaphoreGive(s_mutex);

    if (s_on_change) {
        s_on_change(sta, ap);
    }
}

/*
 * Standards-compliant minimal captive-portal DNS responder:
 * - Walks QNAME cleanly and strips any trailing EDNS0 OPT records.
 * - Answers Type A (1) queries with 192.168.4.1.
 * - Answers AAAA / HTTPS / other types with a clean NOERROR empty response
 *   so iOS/macOS never see malformed packets or drop the SoftAP.
 */
static void captive_dns_task(void *arg)
{
    (void)arg;
    uint8_t buf[512];
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        s_dns_running = false;
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock);
        s_dns_running = false;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "Captive-portal DNS started on UDP :53");

    while (s_dns_running) {
        struct sockaddr_in client = {0};
        socklen_t client_len = sizeof(client);
        int len = recvfrom(sock, buf, sizeof(buf) - 16, 0, (struct sockaddr *)&client, &client_len);
        if (len < 12) {
            continue;
        }

        uint16_t qdcount = (uint16_t)((buf[4] << 8) | buf[5]);
        if (qdcount == 0) {
            continue;
        }

        /* Walk QNAME labels to find exact end of Question 0 */
        int pos = 12;
        while (pos < len && buf[pos] != 0) {
            if ((buf[pos] & 0xC0) == 0xC0) {
                pos += 2;
                break;
            }
            pos += 1 + buf[pos];
        }
        if (pos < len && buf[pos] == 0) {
            pos++;
        }
        if (pos + 4 > len) {
            continue;
        }

        uint16_t qtype = (uint16_t)((buf[pos] << 8) | buf[pos + 1]);
        int q_end = pos + 4;

        /* Build clean response header with QDCOUNT=1, NSCOUNT=0, ARCOUNT=0 */
        buf[2] = 0x81;
        buf[3] = 0x80;
        buf[4] = 0x00;
        buf[5] = 0x01;
        buf[8] = 0x00;
        buf[9] = 0x00;
        buf[10] = 0x00;
        buf[11] = 0x00;

        if (qtype == 1) {
            /* Type A -> 192.168.4.1 */
            buf[6] = 0x00;
            buf[7] = 0x01;
            const uint8_t answer[16] = {
                0xC0, 0x0C,
                0x00, 0x01, /* Type A */
                0x00, 0x01, /* Class IN */
                0x00, 0x00, 0x00, 0x1E, /* TTL 30s */
                0x00, 0x04,
                192, 168, 4, 1,
            };
            memcpy(buf + q_end, answer, sizeof(answer));
            sendto(sock, buf, q_end + sizeof(answer), 0, (struct sockaddr *)&client, client_len);
        } else {
            /* AAAA / HTTPS / etc. -> NOERROR with 0 answers */
            buf[6] = 0x00;
            buf[7] = 0x00;
            sendto(sock, buf, q_end, 0, (struct sockaddr *)&client, client_len);
        }
    }

    close(sock);
    vTaskDelete(NULL);
}

static void start_captive_dns(void)
{
    if (!s_dns_running) {
        s_dns_running = true;
        xTaskCreate(captive_dns_task, "captive_dns", 3072, NULL, 3, NULL);
    }
}

static void stop_captive_dns(void)
{
    s_dns_running = false;
}

static void cache_nearby_networks_in_sta(void)
{
    s_sta_connecting = false;
    esp_wifi_stop();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    wifi_scan_config_t scan_cfg = {
        .show_hidden = false,
    };
    if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) {
        return;
    }

    uint16_t count = MAX_CACHED_SCAN;
    wifi_ap_record_t *recs = calloc(count, sizeof(wifi_ap_record_t));
    if (recs == NULL) {
        return;
    }

    int written = 0;
    if (esp_wifi_scan_get_ap_records(&count, recs) == ESP_OK) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        for (uint16_t i = 0; i < count && written < MAX_CACHED_SCAN; i++) {
            if (recs[i].ssid[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (int j = 0; j < written; j++) {
                if (strcmp(s_cached_scan[j].ssid, (char *)recs[i].ssid) == 0) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            strlcpy(s_cached_scan[written].ssid, (char *)recs[i].ssid, sizeof(s_cached_scan[written].ssid));
            s_cached_scan[written].rssi = recs[i].rssi;
            s_cached_scan[written].open = (recs[i].authmode == WIFI_AUTH_OPEN);
            written++;
        }
        s_cached_scan_count = written;
        xSemaphoreGive(s_mutex);
    }

    free(recs);
    ESP_LOGI(TAG, "Cached %d nearby Wi-Fi networks before SoftAP", written);
}

static void start_softap_internal(void)
{
    /* Snapshot nearby SSIDs once before entering pure AP mode so the Web UI
     * Scan button works instantly without hopping channels and dropping clients. */
    cache_nearby_networks_in_sta();

    device_config_t dev;
    config_store_get_device(&dev);

    wifi_config_t ap_cfg = {0};
    snprintf((char *)ap_cfg.ap.ssid, sizeof(ap_cfg.ap.ssid), "ShellyRGBW-%s", config_store_get_mac_suffix());
    ap_cfg.ap.ssid_len = (uint8_t)strlen((char *)ap_cfg.ap.ssid);
    ap_cfg.ap.channel = 6;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.beacon_interval = 100;

    if (strlen(dev.ap_password) >= 8) {
        strlcpy((char *)ap_cfg.ap.password, dev.ap_password, sizeof(ap_cfg.ap.password));
        ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap_cfg.ap.authmode = WIFI_AUTH_OPEN;
    }

    s_sta_connecting = false;
    esp_wifi_stop();
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.sta_connected = false;
    s_status.ap_active = true;
    strlcpy(s_status.ap_ssid, (char *)ap_cfg.ap.ssid, sizeof(s_status.ap_ssid));
    strlcpy(s_status.ip, "192.168.4.1", sizeof(s_status.ip));
    s_status.ssid[0] = '\0';
    s_status.rssi = 0;
    xSemaphoreGive(s_mutex);

    start_captive_dns();
    ESP_LOGW(TAG, "SoftAP active (pure AP, ch 6): SSID=%s IP=192.168.4.1", s_status.ap_ssid);
    notify_state();
}

static const char *reason_to_text(uint8_t reason)
{
    switch (reason) {
        case WIFI_REASON_AUTH_EXPIRE:
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_MIC_FAILURE:
            return "Wrong password or auth rejected";
        case WIFI_REASON_NO_AP_FOUND:
            return "Network not found (check 2.4 GHz & SSID)";
        case WIFI_REASON_ASSOC_FAIL:
        case WIFI_REASON_ASSOC_EXPIRE:
            return "Router rejected association";
        case WIFI_REASON_BEACON_TIMEOUT:
            return "Weak signal / lost AP beacon";
        default:
            return "Connection failed";
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        xEventGroupSetBits(s_events, BIT_STA_STARTED);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)data;
        uint8_t reason = disc ? disc->reason : 0;

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_status.sta_connected = false;
        if (!s_status.ap_active) {
            s_status.ip[0] = '\0';
        }
        if (s_sta_connecting && reason != 0) {
            s_status.last_disconnect_reason = reason;
            snprintf(s_status.last_error, sizeof(s_status.last_error),
                     "%s (code %u)", reason_to_text(reason), (unsigned)reason);
        }
        xSemaphoreGive(s_mutex);

        /* Never call esp_wifi_connect() unless we are actively trying STA mode */
        if (!s_sta_connecting) {
            return;
        }

        if (s_retry_in_current < STA_MAX_RETRIES) {
            s_retry_in_current++;
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_events, BIT_STA_FAIL);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        wifi_ap_record_t ap_info = {0};
        esp_wifi_sta_get_ap_info(&ap_info);
        s_retry_in_current = 0;

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        s_status.sta_connected = true;
        s_status.ap_active = false;
        s_status.last_disconnect_reason = 0;
        s_status.last_error[0] = '\0';
        snprintf(s_status.ip, sizeof(s_status.ip), IPSTR, IP2STR(&event->ip_info.ip));
        strlcpy(s_status.ssid, (char *)ap_info.ssid, sizeof(s_status.ssid));
        s_status.rssi = ap_info.rssi;
        xSemaphoreGive(s_mutex);

        stop_captive_dns();
        ESP_LOGI(TAG, "Connected to %s (IP %s, RSSI %d)", s_status.ssid, s_status.ip, s_status.rssi);
        xEventGroupSetBits(s_events, BIT_STA_GOT_IP);
    }
}

static bool try_saved_networks(void)
{
    app_config_t cfg;
    config_store_get(&cfg);

    if (cfg.wifi_count == 0) {
        return false;
    }

    if (cfg.device.hostname[0] != '\0') {
        esp_netif_set_hostname(s_sta_netif, cfg.device.hostname);
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.ap_active = false;
    xSemaphoreGive(s_mutex);
    stop_captive_dns();

    s_sta_connecting = false;
    xEventGroupClearBits(s_events, BIT_STA_STARTED);
    esp_wifi_stop();
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start STA mode");
        return false;
    }
    xEventGroupWaitBits(s_events, BIT_STA_STARTED, pdTRUE, pdFALSE, pdMS_TO_TICKS(2000));
    esp_wifi_set_ps(WIFI_PS_NONE);

    for (uint8_t i = 0; i < cfg.wifi_count; i++) {
        if (cfg.wifi[i].ssid[0] == '\0') {
            continue;
        }

        ESP_LOGI(TAG, "Trying Wi-Fi [%u/%u]: %s", i + 1, cfg.wifi_count, cfg.wifi[i].ssid);
        wifi_config_t sta_cfg = {0};
        strlcpy((char *)sta_cfg.sta.ssid, cfg.wifi[i].ssid, sizeof(sta_cfg.sta.ssid));
        strlcpy((char *)sta_cfg.sta.password, cfg.wifi[i].password, sizeof(sta_cfg.sta.password));
        sta_cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
        sta_cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
        sta_cfg.sta.threshold.authmode =
            (cfg.wifi[i].password[0] != '\0') ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        sta_cfg.sta.pmf_cfg.capable = true;
        sta_cfg.sta.pmf_cfg.required = false;
        sta_cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

        xEventGroupClearBits(s_events, BIT_STA_GOT_IP | BIT_STA_FAIL);
        s_retry_in_current = 0;
        s_sta_connecting = true;

        if (esp_wifi_set_config(WIFI_IF_STA, &sta_cfg) != ESP_OK || esp_wifi_connect() != ESP_OK) {
            s_sta_connecting = false;
            continue;
        }

        EventBits_t bits = xEventGroupWaitBits(
            s_events,
            BIT_STA_GOT_IP | BIT_STA_FAIL | BIT_FORCE_AP_REQ,
            pdTRUE,
            pdFALSE,
            pdMS_TO_TICKS(STA_ATTEMPT_TIMEOUT_MS)
        );

        if (bits & BIT_FORCE_AP_REQ) {
            s_sta_connecting = false;
            return false;
        }
        if (bits & BIT_STA_GOT_IP) {
            return true;
        }
        if (bits == 0) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            snprintf(s_status.last_error, sizeof(s_status.last_error), "Timed out waiting for DHCP/IP");
            xSemaphoreGive(s_mutex);
        }

        s_sta_connecting = false;
        esp_wifi_disconnect();
    }

    s_sta_connecting = false;
    return false;
}

static void wifi_mgr_task(void *arg)
{
    (void)arg;
    bool force_ap = s_start_in_ap;

    while (true) {
        if (force_ap || !try_saved_networks()) {
            bool forced = force_ap;
            force_ap = false;
            if (!s_status.ap_active) {
                start_softap_internal();
            }

            /* When explicitly forced into AP mode, stay in AP indefinitely until user saves Wi-Fi.
             * When in automatic fallback AP mode, retry saved networks every 10 minutes. */
            TickType_t wait_ticks = forced ? portMAX_DELAY : pdMS_TO_TICKS(AP_RETRY_INTERVAL_MS);
            EventBits_t bits = xEventGroupWaitBits(
                s_events,
                BIT_RECONNECT_REQ | BIT_FORCE_AP_REQ,
                pdTRUE,
                pdFALSE,
                wait_ticks
            );

            if (bits & BIT_FORCE_AP_REQ) {
                force_ap = true;
            }
            continue;
        }

        /* Connected in STA mode: notify callbacks safely on wifi_mgr_task stack */
        notify_state();

        while (true) {
            EventBits_t bits = xEventGroupWaitBits(
                s_events,
                BIT_STA_FAIL | BIT_RECONNECT_REQ | BIT_FORCE_AP_REQ,
                pdTRUE,
                pdFALSE,
                pdMS_TO_TICKS(10000)
            );

            if (bits & BIT_FORCE_AP_REQ) {
                s_sta_connecting = false;
                force_ap = true;
                notify_state();
                break;
            }
            if (bits & (BIT_STA_FAIL | BIT_RECONNECT_REQ)) {
                s_sta_connecting = false;
                notify_state();
                break;
            }

            wifi_ap_record_t ap_info = {0};
            if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                s_status.rssi = ap_info.rssi;
                xSemaphoreGive(s_mutex);
            }
        }
    }
}

esp_err_t wifi_mgr_init(wifi_state_cb_t on_change, bool start_in_ap)
{
    s_on_change = on_change;
    s_start_in_ap = start_in_ap;
    s_events = xEventGroupCreate();
    s_mutex = xSemaphoreCreateMutex();
    memset(&s_status, 0, sizeof(s_status));

    s_sta_netif = esp_netif_create_default_wifi_sta();
    (void)esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    xTaskCreate(wifi_mgr_task, "wifi_mgr", 6144, NULL, 4, NULL);
    return ESP_OK;
}

void wifi_mgr_start_ap(void)
{
    if (s_events != NULL) {
        xEventGroupSetBits(s_events, BIT_FORCE_AP_REQ);
    }
}

void wifi_mgr_reconnect(void)
{
    if (s_events != NULL) {
        xEventGroupSetBits(s_events, BIT_RECONNECT_REQ);
    }
}

void wifi_mgr_get_status(wifi_status_t *out)
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_mutex);
}

int wifi_mgr_scan(wifi_scan_item_t *out_items, int max_items)
{
    if (out_items == NULL || max_items <= 0) {
        return 0;
    }

    bool in_ap = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    in_ap = s_status.ap_active;
    if (in_ap) {
        /* Return pre-AP cached scan so SoftAP never hops channels or disconnects clients */
        int n = s_cached_scan_count < max_items ? s_cached_scan_count : max_items;
        memcpy(out_items, s_cached_scan, sizeof(wifi_scan_item_t) * (size_t)n);
        xSemaphoreGive(s_mutex);
        return n;
    }
    xSemaphoreGive(s_mutex);

    wifi_scan_config_t scan_cfg = {
        .show_hidden = false,
    };
    if (esp_wifi_scan_start(&scan_cfg, true) != ESP_OK) {
        return 0;
    }

    uint16_t count = (uint16_t)max_items;
    wifi_ap_record_t *recs = calloc(count, sizeof(wifi_ap_record_t));
    if (recs == NULL) {
        return 0;
    }

    int written = 0;
    if (esp_wifi_scan_get_ap_records(&count, recs) == ESP_OK) {
        for (uint16_t i = 0; i < count && written < max_items; i++) {
            if (recs[i].ssid[0] == '\0') {
                continue;
            }
            bool dup = false;
            for (int j = 0; j < written; j++) {
                if (strcmp(out_items[j].ssid, (char *)recs[i].ssid) == 0) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            strlcpy(out_items[written].ssid, (char *)recs[i].ssid, sizeof(out_items[written].ssid));
            out_items[written].rssi = recs[i].rssi;
            out_items[written].open = (recs[i].authmode == WIFI_AUTH_OPEN);
            written++;
        }
    }

    free(recs);
    return written;
}
