#include "ota_mgr.h"

#include <stdlib.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota_mgr";

static esp_timer_handle_t s_valid_timer = NULL;

static void validation_timer_cb(void *arg)
{
    (void)arg;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "Firmware healthy after boot; marking %s valid", running->label);
        esp_ota_mark_app_valid_cancel_rollback();
    }
    if (s_valid_timer != NULL) {
        esp_timer_delete(s_valid_timer);
        s_valid_timer = NULL;
    }
}

void ota_mgr_schedule_validation(void)
{
    const esp_timer_create_args_t args = {
        .callback = validation_timer_cb,
        .name = "ota_valid",
    };
    if (esp_timer_create(&args, &s_valid_timer) == ESP_OK) {
        esp_timer_start_once(s_valid_timer, 5LL * 1000000LL);
    }
}

const char *ota_mgr_running_partition_label(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running ? running->label : "unknown";
}

static void reboot_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}

esp_err_t ota_mgr_handle_upload(httpd_req_t *req)
{
    const esp_partition_t *update_part = esp_ota_get_next_update_partition(NULL);
    if (update_part == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition available");
        return ESP_FAIL;
    }

    if (req->content_len <= 0 || req->content_len > (int)update_part->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware image size");
        return ESP_FAIL;
    }

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_part, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA begin failed");
        return err;
    }

    uint8_t *buf = malloc(4096);
    if (buf == NULL) {
        esp_ota_abort(ota_handle);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_ERR_NO_MEM;
    }

    int remaining = req->content_len;
    int timeouts = 0;
    while (remaining > 0) {
        int to_read = remaining > 4096 ? 4096 : remaining;
        int received = httpd_req_recv(req, (char *)buf, to_read);
        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= 3) {
                free(buf);
                esp_ota_abort(ota_handle);
                httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "OTA upload timed out");
                return ESP_ERR_TIMEOUT;
            }
            continue;
        }
        if (received <= 0) {
            free(buf);
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Receive error during OTA");
            return ESP_FAIL;
        }
        timeouts = 0;

        err = esp_ota_write(ota_handle, buf, (size_t)received);
        if (err != ESP_OK) {
            free(buf);
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Flash write error");
            return err;
        }
        remaining -= received;
    }

    free(buf);

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Firmware validation failed");
        return err;
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot partition failed");
        return err;
    }

    ESP_LOGI(TAG, "OTA update written to %s; rebooting", update_part->label);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"message\":\"Updated. Rebooting...\"}");

    xTaskCreate(reboot_task, "ota_reboot", 3072, NULL, 5, NULL);
    return ESP_OK;
}
