#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

void ota_mgr_schedule_validation(void);
const char *ota_mgr_running_partition_label(void);
esp_err_t ota_mgr_handle_upload(httpd_req_t *req);

#ifdef __cplusplus
}
#endif
