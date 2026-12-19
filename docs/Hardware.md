# Hardware Reference — Shelly Plus RGBW PM

Hardware specs, verified GPIO mapping, electrical limits, and the critical distinction between `I1`–`I4` (inputs) and `O1`–`O4` (outputs) on the **Shelly Plus RGBW PM** (`SNDC-0D4P10WW`).

## Key hardware facts

- **MCU:** ESP32 (single-core **ESP32-U4WDH**, 240 MHz)
- **Flash:** **4 MB** embedded flash
- **Power supply:** **12V or 24V DC** only — **never connect AC mains (120V/230V)**
- **Output rating:** Up to **4 A per channel**, **10 A total** across all 4 MOSFET channels (low-side switching; LED strip `+` connects directly to the DC supply `+`)
- **Debug / flashing header:** 7-pin **1.27 mm** half-pitch header (see [Flashing.md](Flashing.md))

## Complete ESP32 GPIO map

| ESP32 GPIO | Direction | Terminal / Function | Notes |
|---|---|---|---|
| `GPIO 25` | Output (LEDC PWM) | **R / `O1`** | Red channel low-side MOSFET gate |
| `GPIO 27` | Output (LEDC PWM) | **G / `O2`** | Green channel low-side MOSFET gate |
| `GPIO 26` | Output (LEDC PWM) | **B / `O3`** | Blue channel low-side MOSFET gate |
| `GPIO 4` | Output (LEDC PWM) | **W / `O4`** | White channel low-side MOSFET gate |
| `GPIO 36` | **Input only** (ADC1_CH0) | **`I1`** | External switch, button, or 10kΩ pot |
| `GPIO 37` | **Input only** (ADC1_CH1) | **`I2`** | External switch, button, or 10kΩ pot |
| `GPIO 38` | **Input only** (ADC1_CH2) | **`I3`** | External switch, button, or 10kΩ pot |
| `GPIO 39` | **Input only** (ADC1_CH3) | **`I4`** | External switch, button, or 10kΩ pot |
| `GPIO 22` | Input (pull-up) | **Onboard button** | Tactile reset/setup button, active-low |
| `GPIO 14` | Output | **Onboard LED** | Status indicator LED |
| `GPIO 33` | Input (ADC1_CH5) | **NTC temperature** | Internal board thermistor for thermal protection |
| `GPIO 34` | **Input only** (ADC1_CH6) | **Voltage monitor** | DC bus voltage divider (12V/24V) |
| `GPIO 35` | **Input only** (ADC1_CH7) | **Current monitor** | Op-amp current shunt feedback |

> **Important:** `GPIO 34`–`39` on the ESP32 have **no internal pull-up or pull-down resistors** in silicon; the Shelly PCB provides the external conditioning/pull-up network. Do not expect `gpio_pullup_en()` to work on them.

## Why `I1`–`I4` cannot be outputs

The screw terminals `I1`–`I4` are **hardware input-only** for two reasons:

1. **ESP32 silicon:** `GPIO 36`, `37`, `38`, and `39` physically lack output driver transistors. Firmware cannot drive them high or low.
2. **PCB circuitry:** The terminals sit behind input-conditioning circuitry designed to sense dry contacts pulled to ground (`⊥`) or a 10kΩ potentiometer.

### Where the outputs are

The device's **only** external outputs are **`O1`–`O4`**, which are the same four screw terminals labeled **`R`, `G`, `B`, `W`**:

- **RGBW mode (default):** All four drive one RGBW LED strip.
- **RGB + Aux DC output mode (optional):** If you run a 3-channel RGB strip without White, **`O4/W` (`GPIO 4`)** can be configured in software as a plain on/off DC low-side output (e.g. to drive a 12V/24V relay coil with a flyback diode).
- **Switching an AC power plug safely:** Keep full RGBW and use `I1`–`I4` (or a button in the web UI) to publish an MQTT command to a smart plug already on your home broker. See [InputIdeas.md](InputIdeas.md).

## Input wiring rules (`I1`–`I4`)

- **Switches & buttons:** Wire between `I1`–`I4` and `⊥` (DC ground). Active-low by default (closed = active); use the firmware's **Invert** toggle for Normally Closed (NC) switches or sensors.
- **No illuminated switches:** Avoid switches with built-in LEDs or neon indicators—their leakage current can falsely trigger low-voltage inputs.
- **Potentiometers:** Use a **10kΩ linear** pot wired for analog input mode (read via ESP32 `ADC1`, which works cleanly alongside Wi-Fi—unlike `ADC2`).

## First-boot hardware verification checklist

Before trusting telemetry or thermal shutoff in production, verify these on your actual unit over `idf.py monitor` (connected via 12V/24V bench supply *after* unplugging FTDI, or logging over MQTT/web):

1. **PWM polarity & channels:** Confirm `GPIO 25` = R, `GPIO 27` = G, `GPIO 26` = B, `GPIO 4` = W, and that duty `0` = off (active-high gate drive).
2. **Onboard LED polarity (`GPIO 14`):** Check whether logic `1` or `0` turns the LED on and set `STATUS_LED_ACTIVE_LEVEL` accordingly.
3. **Input idle/active levels (`GPIO 36`–`39`):** Read raw GPIO levels open vs. shorted to `⊥` to confirm active-low polarity.
4. **Voltage calibration (`GPIO 34`):** Measure actual supply voltage with a multimeter at 12V (and 24V if used) vs. `esp_adc_cal` millivolts to lock in the divider ratio.
5. **Current calibration (`GPIO 35`):** Record zero-load ADC offset (all channels off) and a known-load reading (measured with a multimeter/clamp meter) to lock in `amps_per_mv`.
6. **NTC thermistor (`GPIO 33`):** Compare reported room temperature against a thermometer and confirm readings rise (not fall) as the board warms under load.
