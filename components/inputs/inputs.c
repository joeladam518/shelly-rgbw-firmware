#include "inputs.h"

#include <stdlib.h>
#include <string.h>
#include "board_pins.h"
#include "config_store.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "rgbw_engine.h"
#include "telemetry.h"

static const char *TAG = "inputs";

#define POLL_PERIOD_MS          20
#define DEBOUNCE_TICKS          2
#define LONG_PRESS_MS           600
#define MULTI_CLICK_GAP_MS      350
#define ONBOARD_AP_HOLD_MS      5000

static const gpio_num_t INPUT_PINS[NUM_EXTERNAL_INPUTS] = {
    PIN_INPUT_1,
    PIN_INPUT_2,
    PIN_INPUT_3,
    PIN_INPUT_4,
};

static const adc_channel_t INPUT_ADC_CH[NUM_EXTERNAL_INPUTS] = {
    ADC_CH_INPUT_1,
    ADC_CH_INPUT_2,
    ADC_CH_INPUT_3,
    ADC_CH_INPUT_4,
};

typedef struct {
    bool raw_last;
    uint8_t stable_count;
    bool active;
    uint8_t analog_pct;
    int64_t press_start_ms;
    int64_t last_release_ms;
    uint8_t click_count;
    bool long_active;
    int dim_dir;
    int64_t last_dim_step_ms;
} input_tracker_t;

static SemaphoreHandle_t s_mutex = NULL;
static inputs_callbacks_t s_cbs;
static input_tracker_t s_trackers[NUM_EXTERNAL_INPUTS];
static status_led_pattern_t s_led_pattern = LED_PATTERN_CONNECTING;
static int64_t s_identify_until_ms = 0;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static void run_input_action(const input_config_t *icfg, bool is_click_or_edge, bool is_active)
{
    switch (icfg->action) {
        case INPUT_ACTION_NONE:
            break;
        case INPUT_ACTION_TOGGLE_LIGHT:
            if (is_click_or_edge) {
                rgbw_engine_toggle();
            }
            break;
        case INPUT_ACTION_ONE_BUTTON_DIM:
            if (is_click_or_edge) {
                rgbw_engine_toggle();
            }
            break;
        case INPUT_ACTION_TOGGLE_RAINBOW:
            if (is_click_or_edge) {
                rgbw_engine_toggle_rainbow();
            }
            break;
        case INPUT_ACTION_CYCLE_RAINBOW_SPEED:
            if (is_click_or_edge) {
                rgbw_engine_cycle_rainbow_speed();
            }
            break;
        case INPUT_ACTION_MQTT_PUBLISH:
            if (is_click_or_edge && icfg->mqtt_topic[0] != '\0' && s_cbs.on_mqtt_publish) {
                s_cbs.on_mqtt_publish(icfg->mqtt_topic, icfg->mqtt_payload);
            }
            break;
        case INPUT_ACTION_FORCE_AP_MODE:
            if (is_active && s_cbs.on_force_ap) {
                ESP_LOGW(TAG, "Input %s triggered Force AP mode", icfg->name);
                s_cbs.on_force_ap();
            }
            break;
    }
}

static void handle_button_clicks(int idx, const input_config_t *icfg, uint8_t clicks)
{
    const char *evt = "single";
    if (clicks == 2) {
        evt = "double";
    } else if (clicks >= 3) {
        evt = "triple";
    }

    if (s_cbs.on_event) {
        s_cbs.on_event(idx, evt);
    }

    if (clicks == 1) {
        run_input_action(icfg, true, true);
    } else if (clicks == 2 && icfg->action == INPUT_ACTION_ONE_BUTTON_DIM) {
        /* Double-click in one-button dimmer mode jumps to full white */
        light_command_t cmd = {
            .has_on = true,
            .on = true,
            .has_r = true,
            .r = 0,
            .has_g = true,
            .g = 0,
            .has_b = true,
            .b = 0,
            .has_w = true,
            .w = 255,
            .has_brightness = true,
            .brightness = 255,
            .has_rainbow = true,
            .rainbow = false,
        };
        rgbw_engine_apply_command(&cmd);
    } else if (clicks == 2 && icfg->action == INPUT_ACTION_TOGGLE_RAINBOW) {
        rgbw_engine_cycle_rainbow_speed();
    }
}

static void poll_external_inputs(const app_config_t *cfg)
{
    int64_t t_ms = now_ms();

    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        const input_config_t *icfg = &cfg->inputs[i];
        input_tracker_t *tr = &s_trackers[i];

        if (!icfg->enabled) {
            continue;
        }

        if (icfg->mode == INPUT_MODE_ANALOG) {
            int mv = 0;
            if (telemetry_read_adc1_mv(INPUT_ADC_CH[i], &mv) == ESP_OK) {
                int pct = (mv * 100) / 3300;
                if (pct < 0) {
                    pct = 0;
                }
                if (pct > 100) {
                    pct = 100;
                }
                if (icfg->invert) {
                    pct = 100 - pct;
                }

                if (abs(pct - (int)tr->analog_pct) >= 2) {
                    xSemaphoreTake(s_mutex, portMAX_DELAY);
                    tr->analog_pct = (uint8_t)pct;
                    tr->active = (pct > 5);
                    xSemaphoreGive(s_mutex);

                    if (icfg->action == INPUT_ACTION_ONE_BUTTON_DIM ||
                        icfg->action == INPUT_ACTION_TOGGLE_LIGHT) {
                        light_command_t cmd = {
                            .has_on = true,
                            .on = (pct > 2),
                            .has_brightness = true,
                            .brightness = (uint8_t)((pct * 255) / 100),
                            .has_transition = true,
                            .transition_s = 0.08f,
                        };
                        rgbw_engine_apply_command(&cmd);
                    } else if (icfg->action == INPUT_ACTION_CYCLE_RAINBOW_SPEED) {
                        float speed_s = 0.5f + ((float)pct / 100.0f) * 119.5f;
                        light_command_t cmd = {
                            .has_rainbow_transition = true,
                            .rainbow_transition_s = speed_s,
                        };
                        rgbw_engine_apply_command(&cmd);
                    }

                    if (s_cbs.on_state_change) {
                        s_cbs.on_state_change(i, tr->active, true, (uint8_t)pct);
                    }
                }
            }
            continue;
        }

        /* Digital Switch or Button (Shelly inputs are active-low to GND by default) */
        bool raw_active = (gpio_get_level(INPUT_PINS[i]) == 0);
        if (icfg->invert) {
            raw_active = !raw_active;
        }

        if (raw_active == tr->raw_last) {
            if (tr->stable_count < DEBOUNCE_TICKS) {
                tr->stable_count++;
            }
        } else {
            tr->raw_last = raw_active;
            tr->stable_count = 0;
        }

        if (tr->stable_count == DEBOUNCE_TICKS && raw_active != tr->active) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            tr->active = raw_active;
            xSemaphoreGive(s_mutex);

            if (s_cbs.on_state_change && icfg->action != INPUT_ACTION_FORCE_AP_MODE) {
                s_cbs.on_state_change(i, raw_active, false, raw_active ? 100 : 0);
            }

            if (icfg->mode == INPUT_MODE_SWITCH) {
                if (icfg->action == INPUT_ACTION_FORCE_AP_MODE) {
                    run_input_action(icfg, false, raw_active);
                } else {
                    run_input_action(icfg, true, raw_active);
                }
            } else {
                /* INPUT_MODE_BUTTON */
                if (raw_active) {
                    tr->press_start_ms = t_ms;
                    tr->long_active = false;
                } else {
                    if (tr->long_active) {
                        tr->long_active = false;
                        tr->dim_dir = -tr->dim_dir;
                        if (s_cbs.on_event) {
                            s_cbs.on_event(i, "long_end");
                        }
                    } else {
                        tr->click_count++;
                        tr->last_release_ms = t_ms;
                    }
                }
            }
        }

        if (icfg->mode == INPUT_MODE_BUTTON) {
            if (tr->active && !tr->long_active && (t_ms - tr->press_start_ms >= LONG_PRESS_MS)) {
                tr->long_active = true;
                tr->click_count = 0;
                tr->last_dim_step_ms = t_ms;
                if (s_cbs.on_event) {
                    s_cbs.on_event(i, "long_start");
                }
                if (icfg->action == INPUT_ACTION_FORCE_AP_MODE && s_cbs.on_force_ap) {
                    s_cbs.on_force_ap();
                }
            }

            if (tr->long_active && icfg->action == INPUT_ACTION_ONE_BUTTON_DIM) {
                if (t_ms - tr->last_dim_step_ms >= 80) {
                    tr->last_dim_step_ms = t_ms;
                    rgbw_engine_step_dim(tr->dim_dir * 6);
                }
            }

            if (!tr->active && tr->click_count > 0 && (t_ms - tr->last_release_ms >= MULTI_CLICK_GAP_MS)) {
                uint8_t clicks = tr->click_count;
                tr->click_count = 0;
                handle_button_clicks(i, icfg, clicks);
            }
        }
    }
}

static void poll_onboard_button(void)
{
    /*
     * Safe edge-only onboard button handler:
     * Never assume GPIO 22 idle polarity until verified on hardware —
     * only react to a real state change away from the boot idle level,
     * and never trigger destructive factory reset from an unverified pin.
     */
    static bool initialized = false;
    static int idle_level = 1;
    static bool prev_pressed = false;
    static int64_t press_start = 0;

    int level = gpio_get_level(PIN_ONBOARD_BUTTON);
    if (!initialized) {
        idle_level = level;
        prev_pressed = false;
        initialized = true;
        return;
    }

    bool pressed = (level != idle_level);
    int64_t t_ms = now_ms();

    if (pressed && !prev_pressed) {
        press_start = t_ms;
    } else if (!pressed && prev_pressed) {
        int64_t held = t_ms - press_start;
        if (held >= 40 && held < ONBOARD_AP_HOLD_MS) {
            rgbw_engine_toggle();
        } else if (held >= ONBOARD_AP_HOLD_MS) {
            ESP_LOGW(TAG, "Onboard button held 5s: forcing AP mode");
            if (s_cbs.on_force_ap) {
                s_cbs.on_force_ap();
            }
        }
    }

    prev_pressed = pressed;
}

static void update_status_led(const app_config_t *cfg)
{
    int64_t t_ms = now_ms();
    bool on = false;

    if (t_ms < s_identify_until_ms) {
        on = ((t_ms / 80) % 2) == 0;
    } else if (!cfg->device.status_led_enabled) {
        on = false;
    } else {
        switch (s_led_pattern) {
            case LED_PATTERN_AP_MODE:
                on = ((t_ms / 100) % 2) == 0;
                break;
            case LED_PATTERN_CONNECTING:
                on = ((t_ms / 500) % 2) == 0;
                break;
            case LED_PATTERN_MQTT_DOWN: {
                int64_t phase = t_ms % 2000;
                on = (phase < 120) || (phase >= 260 && phase < 380);
                break;
            }
            case LED_PATTERN_HEALTHY:
                on = true;
                break;
            case LED_PATTERN_FAULT: {
                int64_t phase = t_ms % 1000;
                on = (phase < 80) || (phase >= 160 && phase < 240) || (phase >= 320 && phase < 400);
                break;
            }
        }
    }

    int level = on ? STATUS_LED_ACTIVE_LEVEL : !STATUS_LED_ACTIVE_LEVEL;
    gpio_set_level(PIN_STATUS_LED, level);
}

static void inputs_task(void *arg)
{
    (void)arg;
    static app_config_t cfg;
    while (true) {
        config_store_get(&cfg);

        poll_external_inputs(&cfg);
        poll_onboard_button();
        update_status_led(&cfg);

        vTaskDelay(pdMS_TO_TICKS(POLL_PERIOD_MS));
    }
}

bool inputs_is_boot_ap_jumper_active(void)
{
    gpio_config_t ext_cfg = {
        .pin_bit_mask = (1ULL << PIN_INPUT_1) | (1ULL << PIN_INPUT_2) |
                        (1ULL << PIN_INPUT_3) | (1ULL << PIN_INPUT_4),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&ext_cfg);

    app_config_t cfg;
    config_store_get(&cfg);
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        if (cfg.inputs[i].enabled && cfg.inputs[i].action == INPUT_ACTION_FORCE_AP_MODE) {
            int active_votes = 0;
            for (int s = 0; s < 5; s++) {
                bool active = (gpio_get_level(INPUT_PINS[i]) == 0);
                if (cfg.inputs[i].invert) {
                    active = !active;
                }
                if (active) {
                    active_votes++;
                }
                vTaskDelay(pdMS_TO_TICKS(5));
            }
            if (active_votes >= 4) {
                ESP_LOGW(TAG, "Boot jumper confirmed on Input %d -> AP mode", i + 1);
                return true;
            }
        }
    }
    return false;
}

esp_err_t inputs_init(const inputs_callbacks_t *cbs)
{
    s_mutex = xSemaphoreCreateMutex();
    if (cbs != NULL) {
        s_cbs = *cbs;
    } else {
        memset(&s_cbs, 0, sizeof(s_cbs));
    }

    memset(s_trackers, 0, sizeof(s_trackers));
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        s_trackers[i].dim_dir = 1;
    }

    /* Configure external input-only GPIOs 36-39 (no internal pull-ups in ESP32 silicon) */
    gpio_config_t ext_cfg = {
        .pin_bit_mask = (1ULL << PIN_INPUT_1) | (1ULL << PIN_INPUT_2) |
                        (1ULL << PIN_INPUT_3) | (1ULL << PIN_INPUT_4),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&ext_cfg));

    /* Onboard push button (GPIO 22, active-low with pull-up) */
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << PIN_ONBOARD_BUTTON),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&btn_cfg));

    /* Onboard status LED (GPIO 14) */
    gpio_config_t led_cfg = {
        .pin_bit_mask = (1ULL << PIN_STATUS_LED),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&led_cfg));

    /* Seed initial tracker states from live pins so boot-held jumpers don't re-trigger */
    app_config_t cfg;
    config_store_get(&cfg);
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        bool active = (gpio_get_level(INPUT_PINS[i]) == 0);
        if (cfg.inputs[i].invert) {
            active = !active;
        }
        s_trackers[i].raw_last = active;
        s_trackers[i].active = active;
        s_trackers[i].stable_count = DEBOUNCE_TICKS;
    }

    xTaskCreate(inputs_task, "inputs", 4096, NULL, 5, NULL);
    return ESP_OK;
}

void inputs_get_all_states(input_runtime_state_t out[NUM_EXTERNAL_INPUTS])
{
    if (out == NULL) {
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
        out[i].active = s_trackers[i].active;
        out[i].analog_pct = s_trackers[i].analog_pct;
    }
    xSemaphoreGive(s_mutex);
}

void inputs_get_raw_pins(int *btn_level, int ext_levels[NUM_EXTERNAL_INPUTS])
{
    if (btn_level != NULL) {
        *btn_level = gpio_get_level(PIN_ONBOARD_BUTTON);
    }
    if (ext_levels != NULL) {
        for (int i = 0; i < NUM_EXTERNAL_INPUTS; i++) {
            ext_levels[i] = gpio_get_level(INPUT_PINS[i]);
        }
    }
}

esp_err_t inputs_trigger_manual(int index)
{
    if (index < 0 || index >= NUM_EXTERNAL_INPUTS) {
        return ESP_ERR_INVALID_ARG;
    }

    app_config_t cfg;
    config_store_get(&cfg);
    run_input_action(&cfg.inputs[index], true, true);
    return ESP_OK;
}

void inputs_set_led_pattern(status_led_pattern_t pattern)
{
    s_led_pattern = pattern;
}

void inputs_identify_blink(void)
{
    s_identify_until_ms = now_ms() + 3000;
}
