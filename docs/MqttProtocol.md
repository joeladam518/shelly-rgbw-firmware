# MQTT Protocol & Home Assistant Discovery

How the firmware talks to your **home MQTT broker** (`192.168.1.14:1883`) and auto-registers with **Home Assistant**.

## Design choice

Topics use a clean, retained JSON layout (same style as your `feather-mqtt-rgb` / `feather-mqtt-rgb-ring` LED firmware—no Shelly RPC boilerplate), with full RGBW support, rainbow loop controls, power/temp telemetry, `I1`–`I4` inputs, and **Home Assistant MQTT Discovery**.

The **base topic (`<base>`) is configurable in the Web UI settings** (stored in NVS; defaults to `shelly_rgbw_<last4mac>`, e.g. rename it to `rgb_strip`). Changing it reconnects MQTT and republishes Home Assistant Discovery automatically.

---

## Topic map (on the home broker)

All topics below are relative to `<base>`:

| Topic | Direction | Retained | Payload |
|---|---|---|---|
| `<base>/availability` | Device → Broker | Yes | `online` or `offline` (LWT) |
| `<base>/light/set` | Broker → Device | No | JSON command (partial updates allowed) |
| `<base>/light/state` | Device → Broker | Yes | JSON full current light + rainbow state |
| `<base>/telemetry` | Device → Broker | Yes | JSON watts, voltage, current, temp, RSSI, uptime |
| `<base>/input/<1-4>/state` | Device → Broker | Yes | `ON` / `OFF` (digital) or `0`–`100` (analog %) |
| `<base>/input/<1-4>/event` | Device → Broker | No | `single`, `double`, `triple`, `long_start`, `long_end` |
| `<base>/aux/w/set` | Broker → Device | No | `ON` or `OFF` *(only when `O4/W` Aux Relay mode is enabled)* |
| `<base>/aux/w/state` | Device → Broker | Yes | `ON` or `OFF` *(only when `O4/W` Aux Relay mode is enabled)* |
| `<base>/command` | Broker → Device | No | `reboot`, `identify` (blink LED), or `publish_discovery` |

> **Bridge compatibility (`joelhaker.com`):** Your home broker already bridges `#` as `to/homebroker/<topic>` (commands) and `homebroker/<topic>` (state). No Mosquitto bridge changes are needed.

---

## Payloads

### Light command (`<base>/light/set`)

Send only the fields you want to change. Invalid values are rejected without altering state.

**Set a solid RGBW color with fade:**

```json
{
  "state": "ON",
  "brightness": 80,
  "color": {
    "r": 255,
    "g": 40,
    "b": 0,
    "w": 64
  },
  "transition": 1.5
}
```

**Start rainbow loop (15 seconds per color transition):**

```json
{
  "state": "ON",
  "effect": "rainbow",
  "rainbow_transition_s": 15.0,
  "brightness": 100
}
```

**Change rainbow speed on the fly (without resetting color phase):**

```json
{
  "rainbow_transition_s": 45.0
}
```

**Turn off smoothly:**

```json
{
  "state": "OFF",
  "transition": 2.0
}
```

#### Field rules

| Field | Type / Range | Notes |
|---|---|---|
| `state` | `"ON"` \| `"OFF"` | Power state |
| `brightness` | `0`–`255` | Home Assistant standard scale (mapped internally to 12-bit gamma PWM) |
| `color` | `{"r", "g", "b", "w"}` (`0`–`255` each) | Any subset allowed; setting `r/g/b` switches `effect` back to `"solid"` |
| `white_value` | `0`–`255` *(optional alias)* | Convenience alias for `color.w` |
| `effect` | `"solid"` \| `"rainbow"` | Active effect mode |
| `rainbow_transition_s` | `0.5`–`300.0` (float, seconds) | Time to transition between adjacent rainbow colors (full loop = `6 × value`) |
| `transition` | `0.0`–`30.0` (float, seconds) | Fade duration for this command; omit to use device default |

---

### Light state (`<base>/light/state`, retained)

Published immediately whenever state changes (from MQTT, Web UI, or physical input). During a rainbow loop, `color` reports the current color at most every ~5 seconds (or keeps the rainbow metadata without spamming the broker at 60 FPS).

```json
{
  "state": "ON",
  "brightness": 204,
  "color_mode": "rgbw",
  "color": {
    "r": 255,
    "g": 40,
    "b": 0,
    "w": 64
  },
  "effect": "rainbow",
  "rainbow_transition_s": 15.0
}
```

---

### Telemetry (`<base>/telemetry`, retained)

Published every **10 seconds** (or immediately on a >1 W power jump or thermal warning):

```json
{
  "power_w": 14.8,
  "voltage_v": 24.1,
  "current_a": 0.61,
  "temperature_c": 38.4,
  "thermal_throttled": false,
  "thermal_cutoff": false,
  "rssi_dbm": -58,
  "uptime_s": 84210,
  "ip": "192.168.1.42",
  "fw": "1.0.0"
}
```

---

### Outbound MQTT triggers (switching a smart plug from `I1`–`I4`)

When an input is configured with `action: "mqtt_publish"`, the firmware publishes directly to any topic on the home broker—for example:

- **Toggle a Shelly Plug US:** topic `livingroom-lamp-switch/command/switch:0`, payload `toggle`
- **Toggle a Tasmota plug:** topic `cmnd/joels_lamp/POWER`, payload `TOGGLE`

Because the Shelly Plus RGBW PM talks straight to the home broker on LAN, the plug switches in milliseconds even if Home Assistant or the internet is down.

---

## Home Assistant MQTT Discovery

On MQTT connect—and whenever `homeassistant/status` receives `online`—the firmware publishes retained discovery configs under `homeassistant/` (configurable prefix) grouped under one shared `device` block (`identifiers: ["shelly_rgbw_<mac>"]`, `model: "Shelly Plus RGBW PM"`, `sw_version`, `configuration_url: "http://<ip>"`).

### Entities registered automatically

| HA Domain | Entity | Purpose |
|---|---|---|
| `light` | **RGBW Strip** (`schema: "json"`, `supported_color_modes: ["rgbw"]`, `effect: true`, `effect_list: ["solid", "rainbow"]`) | Full color wheel, white slider, brightness, transitions, and Rainbow effect selector |
| `number` | **Rainbow Transition Time** (`0.5`–`300.0` s, step `0.5`, slider/box) | Adjusts rainbow fade speed straight from HA dashboards and automations |
| `binary_sensor` | **Input 1–4** *(for enabled digital inputs)* | Live switch/sensor state in HA |
| `sensor` | **Input 1–4 Level** *(for enabled analog inputs)* | Potentiometer percentage (`0–100 %`) |
| `sensor` | **Power** (`W`), **Voltage** (`V`), **Current** (`A`), **Board Temperature** (`°C`) | Live PM & thermal telemetry (with proper `device_class` and `state_class: "measurement"`) |
| `switch` | **Aux Output W** *(only if `O4/W` Aux Relay mode is enabled)* | On/off control for a 12/24V DC relay on `O4` |
| `button` | **Restart** | Remote reboot from HA |

### Example HA Light discovery payload

Topic: `homeassistant/light/<device_id>/config` (retained)

```json
{
  "name": "RGBW Strip",
  "unique_id": "shelly_rgbw_14335cd8fe4c_light",
  "schema": "json",
  "command_topic": "<base>/light/set",
  "state_topic": "<base>/light/state",
  "availability_topic": "<base>/availability",
  "payload_available": "online",
  "payload_not_available": "offline",
  "brightness": true,
  "brightness_scale": 255,
  "supported_color_modes": ["rgbw"],
  "effect": true,
  "effect_list": ["solid", "rainbow"],
  "optimistic": false,
  "device": {
    "identifiers": ["shelly_rgbw_14335cd8fe4c"],
    "name": "Shelly Plus RGBW PM",
    "manufacturer": "Shelly (Custom Firmware)",
    "model": "Plus RGBW PM",
    "sw_version": "1.0.0",
    "configuration_url": "http://192.168.1.42"
  }
}
```

### Example HA Rainbow Speed discovery payload

Topic: `homeassistant/number/<device_id>_rainbow_speed/config` (retained)

```json
{
  "name": "Rainbow Transition Time",
  "unique_id": "shelly_rgbw_14335cd8fe4c_rainbow_speed",
  "command_topic": "<base>/light/set",
  "command_template": "{\"rainbow_transition_s\": {{ value }}}",
  "state_topic": "<base>/light/state",
  "value_template": "{{ value_json.rainbow_transition_s }}",
  "availability_topic": "<base>/availability",
  "min": 0.5,
  "max": 300.0,
  "step": 0.5,
  "unit_of_measurement": "s",
  "mode": "slider",
  "icon": "mdi:looks",
  "device": {
    "identifiers": ["shelly_rgbw_14335cd8fe4c"]
  }
}
```
