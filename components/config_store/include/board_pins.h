#pragma once

#include "driver/gpio.h"
#include "hal/adc_types.h"

/*
 * Shelly Plus RGBW PM (SNDC-0D4P10WW) verified ESP32 GPIO map.
 * See docs/Hardware.md for electrical ratings and calibration notes.
 */

/* Low-side MOSFET PWM outputs (O1-O4 / R, G, B, W) */
#define PIN_PWM_RED             GPIO_NUM_25
#define PIN_PWM_GREEN           GPIO_NUM_27
#define PIN_PWM_BLUE            GPIO_NUM_26
#define PIN_PWM_WHITE           GPIO_NUM_4

/* External input terminals I1-I4 (ESP32 input-only pins, ADC1 capable) */
#define PIN_INPUT_1             GPIO_NUM_36
#define PIN_INPUT_2             GPIO_NUM_37
#define PIN_INPUT_3             GPIO_NUM_38
#define PIN_INPUT_4             GPIO_NUM_39

#define ADC_CH_INPUT_1          ADC_CHANNEL_0
#define ADC_CH_INPUT_2          ADC_CHANNEL_1
#define ADC_CH_INPUT_3          ADC_CHANNEL_2
#define ADC_CH_INPUT_4          ADC_CHANNEL_3

/* Onboard controls */
#define PIN_ONBOARD_BUTTON      GPIO_NUM_22
#define PIN_STATUS_LED          GPIO_NUM_14
#define STATUS_LED_ACTIVE_LEVEL 1

/* Telemetry ADC1 channels */
#define PIN_ADC_NTC_TEMP        GPIO_NUM_33
#define PIN_ADC_VOLTAGE         GPIO_NUM_34
#define PIN_ADC_CURRENT         GPIO_NUM_35

#define ADC_CH_NTC_TEMP         ADC_CHANNEL_5
#define ADC_CH_VOLTAGE          ADC_CHANNEL_6
#define ADC_CH_CURRENT          ADC_CHANNEL_7

#define NUM_EXTERNAL_INPUTS     4
#define MAX_WIFI_NETWORKS       5
