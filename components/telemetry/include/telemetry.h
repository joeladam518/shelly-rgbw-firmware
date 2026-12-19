#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "hal/adc_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float power_w;
    float voltage_v;
    float current_a;
    float temperature_c;
    int raw_ntc_mv;
    int raw_voltage_mv;
    int raw_current_mv;
    bool thermal_throttled;
    bool thermal_cutoff;
    uint32_t uptime_s;
    uint32_t free_heap;
} telemetry_data_t;

typedef void (*telemetry_cb_t)(const telemetry_data_t *data, bool urgent);

esp_err_t telemetry_init(telemetry_cb_t on_sample);
void telemetry_get(telemetry_data_t *out);

/* Shared ADC1 reader (thread-safe; also used by analog I1-I4 inputs) */
esp_err_t telemetry_read_adc1_mv(adc_channel_t channel, int *out_mv);

#ifdef __cplusplus
}
#endif
