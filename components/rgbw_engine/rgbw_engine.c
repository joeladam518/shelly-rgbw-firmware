#include "rgbw_engine.h"

#include <math.h>
#include <string.h>
#include "board_pins.h"
#include "config_store.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "rgbw_engine";

#define RENDER_FPS              60
#define RENDER_PERIOD_MS        (1000 / RENDER_FPS)
#define STATE_SAVE_DEBOUNCE_US  (5LL * 1000000LL)
#define RAINBOW_MIN_TRANS_S     0.5f
#define RAINBOW_MAX_TRANS_S     300.0f
#define MAX_FADE_TRANS_S        30.0f

static const gpio_num_t CHANNEL_PINS[4] = {
    PIN_PWM_RED,
    PIN_PWM_GREEN,
    PIN_PWM_BLUE,
    PIN_PWM_WHITE,
};

static const ledc_channel_t LEDC_CHANNELS[4] = {
    LEDC_CHANNEL_0,
    LEDC_CHANNEL_1,
    LEDC_CHANNEL_2,
    LEDC_CHANNEL_3,
};

static SemaphoreHandle_t s_mutex = NULL;
static rgbw_state_cb_t s_on_change = NULL;

static light_state_t s_state;
static device_config_t s_dev_cfg;
static uint32_t s_max_duty = 4095;
static uint32_t s_last_duty[4] = {UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX};

/* Live float channel values [0.0 .. 1.0] for glitch-free transitions */
static float s_cur[4] = {0.0f, 0.0f, 0.0f, 0.0f};
static float s_start[4] = {0.0f, 0.0f, 0.0f, 0.0f};
static float s_target[4] = {0.0f, 0.0f, 0.0f, 0.0f};
static float s_fade_elapsed_s = 0.0f;
static float s_fade_duration_s = 0.0f;
static bool s_fading = false;

static float s_rainbow_hue = 0.0f;
static bool s_state_dirty = false;
static int64_t s_last_change_us = 0;

static float clampf(float v, float lo, float hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static float apply_gamma(float linear)
{
    linear = clampf(linear, 0.0f, 1.0f);
    if (!s_dev_cfg.gamma_correction) {
        return linear;
    }
    return powf(linear, 2.2f);
}

static void hsv_to_rgb_unit(float h_deg, float *r, float *g, float *b)
{
    float h = fmodf(h_deg, 360.0f);
    if (h < 0.0f) {
        h += 360.0f;
    }

    float sector = h / 60.0f;
    int i = (int)floorf(sector);
    float f = sector - (float)i;
    float q = 1.0f - f;
    float t = f;

    switch (i % 6) {
        case 0:
            *r = 1.0f;
            *g = t;
            *b = 0.0f;
            break;
        case 1:
            *r = q;
            *g = 1.0f;
            *b = 0.0f;
            break;
        case 2:
            *r = 0.0f;
            *g = 1.0f;
            *b = t;
            break;
        case 3:
            *r = 0.0f;
            *g = q;
            *b = 1.0f;
            break;
        case 4:
            *r = t;
            *g = 0.0f;
            *b = 1.0f;
            break;
        default:
            *r = 1.0f;
            *g = 0.0f;
            *b = q;
            break;
    }
}

static void configure_ledc_locked(void)
{
    ledc_timer_bit_t res = s_dev_cfg.hf_pwm_mode ? LEDC_TIMER_10_BIT : LEDC_TIMER_12_BIT;
    uint32_t freq_hz = s_dev_cfg.hf_pwm_mode ? 20000 : 2000;
    s_max_duty = (1U << res) - 1U;

    ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = res,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = freq_hz,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer_cfg));

    for (int i = 0; i < 4; i++) {
        ledc_channel_config_t ch_cfg = {
            .gpio_num = CHANNEL_PINS[i],
            .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = LEDC_CHANNELS[i],
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = LEDC_TIMER_0,
            .duty = 0,
            .hpoint = 0,
        };
        ESP_ERROR_CHECK(ledc_channel_config(&ch_cfg));
        s_last_duty[i] = UINT32_MAX;
    }

    ESP_LOGI(TAG, "LEDC configured: %lu Hz, %u-bit", (unsigned long)freq_hz, (unsigned)res);
}

static void compute_solid_targets_locked(float out[4])
{
    if (!s_state.on) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 0.0f;
        out[3] = 0.0f;
    } else {
        float bri = (float)s_state.brightness / 255.0f;
        out[0] = ((float)s_state.r / 255.0f) * bri;
        out[1] = ((float)s_state.g / 255.0f) * bri;
        out[2] = ((float)s_state.b / 255.0f) * bri;
        out[3] = ((float)s_state.w / 255.0f) * bri;
    }

    if (s_state.light_mode == LIGHT_MODE_RGB) {
        out[3] = 0.0f;
    } else if (s_state.light_mode == LIGHT_MODE_RGB_AUX_W) {
        out[3] = s_state.aux_w_on ? 1.0f : 0.0f;
    }
}

static void start_fade_locked(float duration_s)
{
    compute_solid_targets_locked(s_target);
    memcpy(s_start, s_cur, sizeof(s_start));
    s_fade_elapsed_s = 0.0f;
    s_fade_duration_s = clampf(duration_s, 0.0f, MAX_FADE_TRANS_S);
    s_fading = (s_fade_duration_s > 0.01f);

    if (!s_fading) {
        memcpy(s_cur, s_target, sizeof(s_cur));
    }
}

static void write_hardware_pwm_locked(void)
{
    float thermal_scale = 1.0f;
    if (s_state.thermal_cutoff) {
        thermal_scale = 0.0f;
    } else if (s_state.thermal_throttled) {
        thermal_scale = 0.5f;
    }

    for (int i = 0; i < 4; i++) {
        float val = s_cur[i];
        uint32_t duty = 0;

        if (i == 3 && s_state.light_mode == LIGHT_MODE_RGB) {
            duty = 0;
        } else if (i == 3 && s_state.light_mode == LIGHT_MODE_RGB_AUX_W) {
            /* Binary DC relay switch: no gamma, still respects thermal cutoff */
            duty = (s_state.aux_w_on && !s_state.thermal_cutoff) ? s_max_duty : 0;
        } else {
            float corrected = apply_gamma(val * thermal_scale);
            duty = (uint32_t)lroundf(corrected * (float)s_max_duty);
            if (duty > s_max_duty) {
                duty = s_max_duty;
            }
        }

        if (duty != s_last_duty[i]) {
            s_last_duty[i] = duty;
            ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNELS[i], duty);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNELS[i]);
        }
    }
}

static void mark_dirty_locked(void)
{
    s_state_dirty = true;
    s_last_change_us = esp_timer_get_time();
}

static void persist_state_if_due(void)
{
    light_saved_state_t snapshot;
    bool should_save = false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_state_dirty && (esp_timer_get_time() - s_last_change_us >= STATE_SAVE_DEBOUNCE_US)) {
        snapshot.on = s_state.on;
        snapshot.r = s_state.r;
        snapshot.g = s_state.g;
        snapshot.b = s_state.b;
        snapshot.w = s_state.w;
        snapshot.brightness = s_state.brightness;
        snapshot.rainbow = s_state.rainbow;
        snapshot.rainbow_transition_s = s_state.rainbow_transition_s;
        snapshot.aux_w_on = s_state.aux_w_on;
        s_state_dirty = false;
        should_save = true;
    }
    xSemaphoreGive(s_mutex);

    if (should_save) {
        config_store_save_light_state(&snapshot);
    }
}

static void render_task(void *arg)
{
    (void)arg;
    const float dt_s = (float)RENDER_PERIOD_MS / 1000.0f;
    TickType_t last_wake = xTaskGetTickCount();

    while (true) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(RENDER_PERIOD_MS));

        xSemaphoreTake(s_mutex, portMAX_DELAY);

        if (s_state.on && s_state.rainbow) {
            /* Advance hue so 60 deg (one primary color transition) takes rainbow_transition_s */
            float trans_s = clampf(s_state.rainbow_transition_s, RAINBOW_MIN_TRANS_S, RAINBOW_MAX_TRANS_S);
            float deg_per_sec = 60.0f / trans_s;
            s_rainbow_hue = fmodf(s_rainbow_hue + deg_per_sec * dt_s, 360.0f);

            float rr = 0.0f;
            float gg = 0.0f;
            float bb = 0.0f;
            hsv_to_rgb_unit(s_rainbow_hue, &rr, &gg, &bb);

            float bri = (float)s_state.brightness / 255.0f;
            float target_r = rr * bri;
            float target_g = gg * bri;
            float target_b = bb * bri;
            float target_w = 0.0f;
            if (s_state.light_mode == LIGHT_MODE_RGBW && s_dev_cfg.rainbow_keep_white) {
                target_w = ((float)s_state.w / 255.0f) * bri;
            }

            /* Gentle slewing into rainbow on start or brightness step */
            const float slew = 0.15f;
            s_cur[0] += (target_r - s_cur[0]) * slew;
            s_cur[1] += (target_g - s_cur[1]) * slew;
            s_cur[2] += (target_b - s_cur[2]) * slew;
            if (s_state.light_mode == LIGHT_MODE_RGBW) {
                s_cur[3] += (target_w - s_cur[3]) * slew;
            } else if (s_state.light_mode == LIGHT_MODE_RGB) {
                s_cur[3] = 0.0f;
            }

            s_state.r = (uint8_t)lroundf(rr * 255.0f);
            s_state.g = (uint8_t)lroundf(gg * 255.0f);
            s_state.b = (uint8_t)lroundf(bb * 255.0f);
            s_fading = false;
        } else if (s_fading) {
            s_fade_elapsed_s += dt_s;
            float t = clampf(s_fade_elapsed_s / s_fade_duration_s, 0.0f, 1.0f);
            for (int i = 0; i < 4; i++) {
                s_cur[i] = s_start[i] + (s_target[i] - s_start[i]) * t;
            }
            if (t >= 1.0f) {
                s_fading = false;
            }
        }

        write_hardware_pwm_locked();
        xSemaphoreGive(s_mutex);

        persist_state_if_due();
    }
}

esp_err_t rgbw_engine_init(rgbw_state_cb_t on_change)
{
    s_on_change = on_change;
    s_mutex = xSemaphoreCreateMutex();

    config_store_get_device(&s_dev_cfg);

    memset(&s_state, 0, sizeof(s_state));
    s_state.r = s_dev_cfg.default_r;
    s_state.g = s_dev_cfg.default_g;
    s_state.b = s_dev_cfg.default_b;
    s_state.w = s_dev_cfg.default_w;
    s_state.brightness = s_dev_cfg.default_brightness;
    s_state.rainbow_transition_s = clampf(s_dev_cfg.default_rainbow_transition_s,
                                          RAINBOW_MIN_TRANS_S, RAINBOW_MAX_TRANS_S);
    s_state.light_mode = s_dev_cfg.light_mode;

    light_saved_state_t saved;
    bool have_saved = (config_store_load_light_state(&saved) == ESP_OK);

    switch (s_dev_cfg.power_on_mode) {
        case POWER_ON_OFF:
            s_state.on = false;
            break;
        case POWER_ON_RESTORE_LAST:
            if (have_saved) {
                s_state.on = saved.on;
                s_state.r = saved.r;
                s_state.g = saved.g;
                s_state.b = saved.b;
                s_state.w = saved.w;
                s_state.brightness = saved.brightness;
                s_state.rainbow = saved.rainbow;
                s_state.rainbow_transition_s = clampf(saved.rainbow_transition_s,
                                                      RAINBOW_MIN_TRANS_S, RAINBOW_MAX_TRANS_S);
                s_state.aux_w_on = saved.aux_w_on;
            } else {
                s_state.on = false;
            }
            break;
        case POWER_ON_DEFAULT_COLOR:
            s_state.on = true;
            s_state.rainbow = false;
            break;
        case POWER_ON_RAINBOW:
            s_state.on = true;
            s_state.rainbow = true;
            break;
    }

    configure_ledc_locked();
    start_fade_locked(s_dev_cfg.default_transition_s);

    xTaskCreate(render_task, "rgbw_render", 4096, NULL, 6, NULL);
    return ESP_OK;
}

void rgbw_engine_reconfigure(void)
{
    device_config_t dev;
    config_store_get_device(&dev);

    light_state_t snapshot;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool pwm_changed = (s_dev_cfg.hf_pwm_mode != dev.hf_pwm_mode);
    s_dev_cfg = dev;
    s_state.light_mode = s_dev_cfg.light_mode;
    if (pwm_changed) {
        configure_ledc_locked();
    }
    start_fade_locked(0.2f);
    snapshot = s_state;
    xSemaphoreGive(s_mutex);

    if (s_on_change) {
        s_on_change(&snapshot);
    }
}

void rgbw_engine_apply_command(const light_command_t *cmd)
{
    if (cmd == NULL) {
        return;
    }

    light_state_t snapshot;
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    if (cmd->has_on) {
        s_state.on = cmd->on;
    }
    if (cmd->has_r) {
        s_state.r = cmd->r;
    }
    if (cmd->has_g) {
        s_state.g = cmd->g;
    }
    if (cmd->has_b) {
        s_state.b = cmd->b;
    }
    if (cmd->has_w && s_state.light_mode == LIGHT_MODE_RGBW) {
        s_state.w = cmd->w;
    }
    if (cmd->has_brightness) {
        s_state.brightness = cmd->brightness;
    }

    /* Setting an explicit RGB color switches out of rainbow unless effect was also set */
    if ((cmd->has_r || cmd->has_g || cmd->has_b) && !cmd->has_rainbow) {
        s_state.rainbow = false;
    }
    if (cmd->has_rainbow) {
        s_state.rainbow = cmd->rainbow;
    }
    if (cmd->has_rainbow_transition) {
        s_state.rainbow_transition_s = clampf(cmd->rainbow_transition_s,
                                              RAINBOW_MIN_TRANS_S, RAINBOW_MAX_TRANS_S);
    }

    float transition = cmd->has_transition ? cmd->transition_s : s_dev_cfg.default_transition_s;
    if (!s_state.on || !s_state.rainbow) {
        start_fade_locked(transition);
    }

    mark_dirty_locked();
    snapshot = s_state;
    xSemaphoreGive(s_mutex);

    if (s_on_change) {
        s_on_change(&snapshot);
    }
}

void rgbw_engine_get_state(light_state_t *out)
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_state;
    xSemaphoreGive(s_mutex);
}

void rgbw_engine_toggle(void)
{
    light_state_t cur;
    rgbw_engine_get_state(&cur);

    light_command_t cmd = {
        .has_on = true,
        .on = !cur.on,
    };
    rgbw_engine_apply_command(&cmd);
}

void rgbw_engine_toggle_rainbow(void)
{
    light_state_t cur;
    rgbw_engine_get_state(&cur);

    light_command_t cmd = {
        .has_on = true,
        .on = true,
        .has_rainbow = true,
        .rainbow = !cur.rainbow,
    };
    rgbw_engine_apply_command(&cmd);
}

void rgbw_engine_cycle_rainbow_speed(void)
{
    static const float PRESETS[] = {2.0f, 10.0f, 30.0f, 90.0f};
    light_state_t cur;
    rgbw_engine_get_state(&cur);

    float next = PRESETS[0];
    for (size_t i = 0; i < sizeof(PRESETS) / sizeof(PRESETS[0]); i++) {
        if (cur.rainbow_transition_s < PRESETS[i] - 0.5f) {
            next = PRESETS[i];
            break;
        }
    }

    light_command_t cmd = {
        .has_on = true,
        .on = true,
        .has_rainbow = true,
        .rainbow = true,
        .has_rainbow_transition = true,
        .rainbow_transition_s = next,
    };
    rgbw_engine_apply_command(&cmd);
}

void rgbw_engine_step_dim(int delta)
{
    light_state_t cur;
    rgbw_engine_get_state(&cur);

    int next = (int)cur.brightness + delta;
    if (next < 5) {
        next = 5;
    }
    if (next > 255) {
        next = 255;
    }

    light_command_t cmd = {
        .has_on = true,
        .on = true,
        .has_brightness = true,
        .brightness = (uint8_t)next,
        .has_transition = true,
        .transition_s = 0.05f,
    };
    rgbw_engine_apply_command(&cmd);
}

void rgbw_engine_set_aux_w(bool on)
{
    light_state_t snapshot;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_state.light_mode == LIGHT_MODE_RGB_AUX_W) {
        s_state.aux_w_on = on;
        mark_dirty_locked();
        write_hardware_pwm_locked();
    }
    snapshot = s_state;
    xSemaphoreGive(s_mutex);

    if (s_on_change) {
        s_on_change(&snapshot);
    }
}

void rgbw_engine_set_thermal_status(bool throttled, bool cutoff)
{
    light_state_t snapshot;
    bool changed = false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_state.thermal_throttled != throttled || s_state.thermal_cutoff != cutoff) {
        s_state.thermal_throttled = throttled;
        s_state.thermal_cutoff = cutoff;
        write_hardware_pwm_locked();
        changed = true;
    }
    snapshot = s_state;
    xSemaphoreGive(s_mutex);

    if (changed && s_on_change) {
        s_on_change(&snapshot);
    }
}
