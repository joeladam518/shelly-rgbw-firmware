#include "telemetry.h"

#include <math.h>
#include <string.h>
#include "board_pins.h"
#include "config_store.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "rgbw_engine.h"

static const char *TAG = "telemetry";

#define SAMPLE_COUNT            16
#define TELEMETRY_PUBLISH_TICKS 10

static SemaphoreHandle_t s_adc_mutex = NULL;
static SemaphoreHandle_t s_data_mutex = NULL;
static adc_oneshot_unit_handle_t s_adc1 = NULL;
static adc_cali_handle_t s_cali = NULL;
static bool s_cali_enabled = false;
static telemetry_cb_t s_on_sample = NULL;
static telemetry_data_t s_data;

static float compute_ntc_celsius(int mv)
{
    /* Shelly Plus RGBW PM 10k NTC divider against 3.3V rail (B=3350, R25=10k). */
    if (mv <= 50 || mv >= 3250) {
        return 25.0f;
    }

    float r_ntc = 10000.0f * ((float)mv / (3300.0f - (float)mv));
    if (r_ntc <= 1.0f) {
        return 25.0f;
    }

    const float beta = 3350.0f;
    const float t0_k = 298.15f;
    float inv_t = (1.0f / t0_k) + (1.0f / beta) * logf(r_ntc / 10000.0f);
    return (1.0f / inv_t) - 273.15f;
}

esp_err_t telemetry_read_adc1_mv(adc_channel_t channel, int *out_mv)
{
    if (out_mv == NULL || s_adc1 == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_adc_mutex, portMAX_DELAY);

    int sum = 0;
    int valid = 0;
    for (int i = 0; i < SAMPLE_COUNT; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc1, channel, &raw) == ESP_OK) {
            int mv = 0;
            if (s_cali_enabled && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
                sum += mv;
            } else {
                /* Approximate fallback when eFuse ADC calibration is unavailable */
                sum += (raw * 3300) / 4095;
            }
            valid++;
        }
    }

    xSemaphoreGive(s_adc_mutex);

    if (valid == 0) {
        return ESP_FAIL;
    }

    *out_mv = sum / valid;
    return ESP_OK;
}

static void telemetry_task(void *arg)
{
    (void)arg;
    int tick = 0;
    float last_pub_watts = -10.0f;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));

        device_config_t dev;
        config_store_get_device(&dev);

        int ntc_mv = 0;
        int volt_mv = 0;
        int curr_mv = 0;

        telemetry_read_adc1_mv(ADC_CH_NTC_TEMP, &ntc_mv);
        telemetry_read_adc1_mv(ADC_CH_VOLTAGE, &volt_mv);
        telemetry_read_adc1_mv(ADC_CH_CURRENT, &curr_mv);

        float temp_c = compute_ntc_celsius(ntc_mv);
        float volts = (float)volt_mv * dev.voltage_scale;
        float curr_delta = (float)curr_mv - dev.current_zero_mv;
        if (curr_delta < 0.0f) {
            curr_delta = 0.0f;
        }
        float amps = curr_delta * dev.current_amps_per_mv;
        float watts = volts * amps;

        telemetry_data_t snap;
        bool prev_throttled = false;
        bool prev_cutoff = false;

        xSemaphoreTake(s_data_mutex, portMAX_DELAY);
        prev_throttled = s_data.thermal_throttled;
        prev_cutoff = s_data.thermal_cutoff;

        bool cutoff = prev_cutoff;
        bool throttled = prev_throttled;

        /* Only trip thermal limits when sensor reading is in a plausible range */
        if (temp_c > -20.0f && temp_c < 140.0f) {
            if (temp_c >= dev.thermal_cutoff_c) {
                cutoff = true;
                throttled = true;
            } else if (cutoff && temp_c <= dev.thermal_cutoff_c - 20.0f) {
                cutoff = false;
            }

            if (!cutoff) {
                if (temp_c >= dev.thermal_throttle_c) {
                    throttled = true;
                } else if (throttled && temp_c <= dev.thermal_throttle_c - 10.0f) {
                    throttled = false;
                }
            }
        }

        s_data.power_w = watts;
        s_data.voltage_v = volts;
        s_data.current_a = amps;
        s_data.temperature_c = temp_c;
        s_data.raw_ntc_mv = ntc_mv;
        s_data.raw_voltage_mv = volt_mv;
        s_data.raw_current_mv = curr_mv;
        s_data.thermal_throttled = throttled;
        s_data.thermal_cutoff = cutoff;
        s_data.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000LL);
        s_data.free_heap = esp_get_free_heap_size();
        snap = s_data;
        xSemaphoreGive(s_data_mutex);

        rgbw_engine_set_thermal_status(throttled, cutoff);

        bool thermal_changed = (throttled != prev_throttled) || (cutoff != prev_cutoff);
        bool power_jump = fabsf(watts - last_pub_watts) >= 1.5f;
        tick++;

        if (thermal_changed || power_jump || tick >= TELEMETRY_PUBLISH_TICKS) {
            tick = 0;
            last_pub_watts = watts;
            if (s_on_sample) {
                s_on_sample(&snap, thermal_changed);
            }
        }
    }
}

esp_err_t telemetry_init(telemetry_cb_t on_sample)
{
    s_on_sample = on_sample;
    s_adc_mutex = xSemaphoreCreateMutex();
    s_data_mutex = xSemaphoreCreateMutex();
    memset(&s_data, 0, sizeof(s_data));

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc1));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };

    const adc_channel_t channels[] = {
        ADC_CH_INPUT_1,
        ADC_CH_INPUT_2,
        ADC_CH_INPUT_3,
        ADC_CH_INPUT_4,
        ADC_CH_NTC_TEMP,
        ADC_CH_VOLTAGE,
        ADC_CH_CURRENT,
    };

    for (size_t i = 0; i < sizeof(channels) / sizeof(channels[0]); i++) {
        ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc1, channels[i], &chan_cfg));
    }

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_line_fitting(&cali_cfg, &s_cali) == ESP_OK) {
        s_cali_enabled = true;
        ESP_LOGI(TAG, "ADC1 line-fitting calibration enabled");
    }
#endif

    xTaskCreate(telemetry_task, "telemetry", 4096, NULL, 3, NULL);
    return ESP_OK;
}

void telemetry_get(telemetry_data_t *out)
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_data_mutex, portMAX_DELAY);
    *out = s_data;
    xSemaphoreGive(s_data_mutex);
}
