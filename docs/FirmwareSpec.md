# Firmware Specification (ESP-IDF)

Complete architecture and implementation spec for the **Shelly Plus RGBW PM** firmware built on **ESP-IDF v5.x** (C/C++). Use this document as the blueprint when scaffolding and coding the repo.

## 1. Platform & build configuration

### Target & `sdkconfig.defaults`

The Shelly Plus RGBW PM uses a **single-core ESP32-U4WDH with 4 MB flash**, and we intentionally disable Bluetooth to keep RAM and flash lean.

```ini
# Target MCU: single-core ESP32 with 4 MB flash
CONFIG_IDF_TARGET="esp32"
CONFIG_FREERTOS_UNICORE=y
CONFIG_ESPTOOLPY_FLASHSIZE_4MB=y

# Disable Bluetooth completely (saves ~500 KB flash & ~60 KB RAM)
CONFIG_BT_ENABLED=n

# Custom partition table with dual OTA slots
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions.csv"

# Automatic OTA rollback if a new image crashes before marking valid
CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y

# HTTP server: enough sockets & URI slots for SPA + API + WebSocket + OTA
CONFIG_HTTPD_MAX_REQ_HDR_LEN=1024
CONFIG_HTTPD_MAX_URI_LEN=512
CONFIG_HTTPD_WS_SUPPORT=y

# Lean logging and watchdog safety
CONFIG_ESP_TASK_WDT_EN=y
CONFIG_ESP_TASK_WDT_TIMEOUT_S=10
```

### 4 MB partition table (`partitions.csv`)

Two 1.6 MB OTA slots leave generous headroom for ESP-IDF + Wi-Fi + MQTT + embedded gzipped Web UI while guaranteeing safe rollback.

```csv
# Name,   Type, SubType, Offset,   Size,     Flags
nvs,      data, nvs,     0x9000,   0x6000,
otadata,  data, ota,     0xF000,   0x2000,
phy_init, data, phy,     0x11000,  0x1000,
ota_0,    app,  ota_0,   0x20000,  0x190000,
ota_1,    app,  ota_1,   0x1B0000, 0x190000,
storage,  data, nvs,     0x340000, 0xC0000,
```

> **Tip:** Embed the gzipped HTML/CSS/JS web UI directly into the app binary using `EMBED_FILES` in `CMakeLists.txt`. That way every OTA update atomically updates both firmware and web UI together—no separate filesystem flash needed.

---

## 2. Module architecture

Keep each subsystem as its own ESP-IDF component under `components/`, communicating through a small thread-safe state/event bus (`esp_event`).

| Component | Responsibility |
|---|---|
| `config_store` | NVS read/write for Wi-Fi list, MQTT creds, lighting defaults, `I1`–`I4` configs, and calibration constants. Schema versioning + factory reset. |
| `rgbw_engine` | Hardware LEDC PWM (`GPIO 25, 27, 26, 4`), gamma LUT, non-blocking smooth fades, and the rainbow loop engine. Runs on a 50–100 Hz timer/task. |
| `inputs` | Debounces `I1`–`I4` (`GPIO 36`–`39`), detects switch/button gestures (short, double, triple, long hold), reads ADC1 for potentiometer mode, and handles the onboard button (`GPIO 22`) and status LED (`GPIO 14`). |
| `telemetry` | Samples ADC1 channels (`GPIO 33` NTC temp, `GPIO 34` voltage, `GPIO 35` current), computes watts, and triggers thermal throttling/shutoff. |
| `wifi_mgr` | Priority multi-SSID station connect with retry/fallback, automatic SoftAP + DNS captive portal when offline, and mDNS (`<hostname>.local`). |
| `mqtt_mgr` | `esp_mqtt_client` connection, LWT (`availability`), retained state publishing, command parsing, outbound input-to-plug commands, and Home Assistant Discovery. |
| `web_server` | `esp_http_server` serving the embedded single-page Web UI, REST API (`/api/...`), WebSocket live state push (`/ws`), and OTA upload (`/api/ota`). |
| `ota_mgr` | Streams uploaded `.bin` into the inactive OTA slot, verifies header/checksum, reboots, and marks the running image valid after boot health check passes. |

---

## 3. RGBW & rainbow engine

### PWM & color math

- **LEDC config:** 4 channels on `LEDC_LOW_SPEED_MODE`, **12-bit resolution** (0–4095) at **2 kHz** default; optional **High-Frequency mode** (10-bit at **20 kHz**) in settings to silence PSU/strip coil whine.
- **Gamma correction:** Apply a configurable gamma curve (default `γ = 2.2`, toggleable to linear `1.0`) when mapping `0–255` color/white and `0–100` brightness to LEDC duty so low-brightness steps look smooth to the eye.
- **Selectable Light Mode (`RGBW`, `RGB`, or `RGB + Aux W`):**
  - **RGBW (default):** Full 4-channel control (`rgb` scaled by `brightness`, plus independent `white` channel on `O4`/`GPIO 4`). Home Assistant discovers `color_mode: "rgbw"`.
  - **RGB:** 3-channel RGB-only control; `O4/W` stays off, White slider is hidden in Web UI, and Home Assistant discovers `color_mode: "rgb"`.
  - **RGB + Aux W Switch:** 3-channel RGB strip + `O4/W` (`GPIO 4`) decoupled as a standalone on/off DC output (`0%` or `100%` duty) for driving a 12V/24V relay, exposed as a separate switch in Web UI, MQTT, and Home Assistant.

### Smooth transitions

- Every state change (`on`, `rgb`, `white`, `brightness`) interpolates smoothly from the current live PWM values to the target over `transition` seconds (default `1.0 s`, configurable `0.0–30.0 s`, per-command override supported).
- Turning off fades smoothly to `0`; turning on fades smoothly back to the saved state.

### Rainbow loop mode

- **Effect states:** `solid` (default) or `rainbow`.
- **Configurable transition time (`rainbow_transition_s`):** Controls how slowly the strip fades from one color stop to the next, in **seconds** (e.g. `0.5 s` fast party cycle up to `300 s` ultra-slow ambient drift; default `10.0 s`).
  - With 6 primary hue stops (Red → Yellow → Green → Cyan → Blue → Magenta → Red, each 60° apart), `rainbow_transition_s` is the exact time to glide from one stop to the next (full 360° loop = `6 × rainbow_transition_s`).
  - Computed in continuous **HSV** (`H` advances smoothly at `60.0 / rainbow_transition_s` degrees/sec, `S = 1.0`, `V = brightness / 100.0`) at 60–100 FPS so transitions never step or stutter.
- **White channel during rainbow:** Configurable behavior—default **hold white at 0** while rainbow runs (pure saturated colors), with an option to **keep user white level** for pastel/ambient washes.
- **Interruption behavior:** Sending an explicit `rgb` color command automatically exits `rainbow` back to `solid` and fades smoothly from the rainbow's current live color to the requested color. Sending `brightness` or `rainbow_transition_s` updates the running rainbow live without restarting the hue phase.

---

## 4. Multi-Wi-Fi & automatic AP mode

### Stored credentials (NVS)

- Store up to **5 Wi-Fi networks** (`ssid`, `password`, `priority` / ordered list).
- On boot, scan nearby APs and try saved networks in priority order (preferring stronger RSSI on ties), up to 2 attempts / ~15 seconds per network.

### Automatic AP fallback

- If **no saved Wi-Fi networks exist**, or **none connect within the boot timeout (~30–45 s)**, start **SoftAP mode**:
  - **SSID:** `ShellyRGBW-<LAST4MAC>` (open or optional configurable AP password)
  - **IP:** `192.168.4.1`
  - **Captive portal:** Minimal UDP DNS server on port 53 resolving all queries to `192.168.4.1`, so phones/laptops pop straight into the setup page.
- **Auto-recovery:** While in AP mode with no active HTTP client, periodically (every 5 minutes) re-scan and try saved Wi-Fi networks so a temporary router outage doesn't leave the light stuck in AP mode forever.
- **Manual AP trigger:**
  - Hold the onboard button (`GPIO 22`) for **5 seconds** → enter AP mode immediately.
  - Hold onboard button for **12 seconds** → factory reset NVS and reboot into AP mode.
  - Or configure one of `I1`–`I4` as a **Force AP / Safe Mode jumper** (see [InputIdeas.md](InputIdeas.md)).

### Status LED (`GPIO 14`) patterns

| Pattern | Meaning |
|---|---|
| Fast blink (5 Hz) | AP configuration mode active |
| Slow blink (1 Hz) | Connecting to Wi-Fi |
| Double blink every 2 s | Wi-Fi connected, MQTT disconnected |
| Solid dim / off (configurable) | Healthy: Wi-Fi + MQTT connected |
| Rapid SOS / triple flash | Thermal fault or brownout warning |

---

## 5. Configurable `I1`–`I4` inputs

Each of the 4 inputs (`input_1` through `input_4`, mapped to `GPIO 36`–`39`) has its own saved configuration in NVS and is editable from the Web UI:

| Field | Options |
|---|---|
| `name` | Friendly label (e.g. `"Wall Switch"`, `"Plug Trigger"`) |
| `enabled` | `true` / `false` |
| `mode` | `switch` (toggle), `button` (momentary: single, double, triple, long-hold), `analog` (10kΩ pot) |
| `invert` | `true` / `false` — flips NO ↔ NC logic (or reverses analog 0% ↔ 100%) |
| `action` | `none` (detached/MQTT event only), `toggle_light`, `one_button_dim`, `toggle_rainbow`, `cycle_rainbow_speed`, `mqtt_publish`, `force_ap_mode` |
| `mqtt_target_topic` | Used when `action = mqtt_publish` (e.g. `livingroom-lamp-switch/command/switch:0` or `cmnd/joels_lamp/POWER`) |
| `mqtt_target_payload` | Payload sent on trigger (e.g. `toggle`, `on`, `off`, or `TOGGLE`) |

- **One-button dimming:** Short press toggles light on/off; press-and-hold ramps brightness up or down (reversing direction on each hold).
- **Debouncing:** 30 ms digital debounce; 50 ms deadband + moving average for analog potentiometer readings so ADC noise never floods MQTT.
- **Web UI manual test:** Each configured input shows its live state in the web UI, and inputs configured with `mqtt_publish` also expose a clickable trigger button in the web UI so you can fire the plug toggle directly from the browser.

---

## 6. Embedded Web UI & HTTP API

Accessible at `http://<device-ip>/` (and `http://192.168.4.1/` in AP mode, plus `http://<hostname>.local/` via mDNS). Build as a lightweight vanilla HTML/CSS/JS single-page app (no heavy frameworks; <25 KB gzipped) with dark mode.

### Pages / tabs

1. **Control (Home):**
   - Power switch, color wheel / RGB sliders, White slider, Brightness slider
   - **Rainbow mode** toggle + **Transition time** slider (with quick presets: Fast 2s, Chill 15s, Slow 60s)
   - Live telemetry strip (Watts, Voltage, Current, Board °C / °F)
   - Live status badges for `I1`–`I4` (plus trigger buttons for any `mqtt_publish` inputs and `O4/W` switch if aux relay mode is enabled)
2. **Inputs (`I1`–`I4`):** Configure Name, Enable, Mode, Invert, Action, and optional MQTT trigger topic/payload for each input.
3. **Network & MQTT:**
   - Wi-Fi scanner + add/reorder/delete multiple Wi-Fi networks
   - MQTT broker host, port, username, password, base topic, Home Assistant Discovery prefix & toggle
   - Hostname / mDNS name
4. **Device & System:**
   - Lighting settings (PWM frequency, gamma toggle, default transition, power-on behavior: Off / Last State / Default Color / Rainbow, optional `O4/W` Aux Relay toggle)
   - Live status (IP, RSSI, uptime, free heap, firmware version, active OTA partition)
   - **Firmware OTA Upload** (`.bin` file picker with progress bar)
   - **Reboot** & **Factory Reset** buttons

### REST & WebSocket endpoints

- `GET /api/state` — current light, rainbow, inputs, telemetry, and Wi-Fi/MQTT status
- `POST /api/light` — update `on`, `rgb`, `white`, `brightness`, `effect`, `rainbow_transition_s`, `transition`
- `GET/POST /api/config/wifi` — manage multi-SSID list (passwords masked on `GET`)
- `GET/POST /api/config/mqtt` — manage MQTT credentials & HA discovery settings
- `GET/POST /api/config/inputs` — manage `I1`–`I4` settings
- `POST /api/inputs/<1-4>/trigger` — manually fire an input's configured action (e.g. MQTT plug toggle)
- `GET/POST /api/config/device` — lighting/PWM/power-on/hostname settings
- `POST /api/ota` — stream raw firmware `.bin` to inactive OTA partition
- `POST /api/system/reboot` and `POST /api/system/factory-reset`
- `WS /ws` — pushes live state & telemetry updates to open browser tabs (1 Hz telemetry + instant light/input changes)

---

## 7. Safety, reliability & power-on behavior

- **Thermal protection:** Sample `GPIO 33` NTC every 1 second.
  - `>= 75 °C`: cap total output brightness to 50% and flag warning in telemetry/UI.
  - `>= 85 °C`: force all outputs to `0` (`thermal_cutoff: true`) until board cools below `65 °C`.
- **Power-on behavior:** Configurable in NVS (`off`, `restore_last`, `preset_color`, `rainbow`). Persist last light state with a **5-second debounce** after changes so slider drags don't wear out NVS flash!
- **OTA rollback guard:** On first boot of a new OTA image, wait until Wi-Fi + HTTP server initialize cleanly (e.g. 15 seconds without crash/WDT reset), then call `esp_ota_mark_app_valid_cancel_rollback()`. If a bad build boot-loops, the ESP-IDF bootloader automatically reverts to the previous working slot.
- **No plaintext secrets in logs or GET endpoints:** Never return stored Wi-Fi or MQTT passwords in `/api/config/*` responses or serial logs.

---

## 8. Phased build plan

Build and verify on the bench in small, testable milestones:

1. **Phase 1 — Project skeleton & hardware bring-up:** `CMakeLists.txt`, `partitions.csv`, `sdkconfig.defaults`, `rgbw_engine` (LEDC PWM test), `inputs` (raw GPIO/button reads), `telemetry` (raw ADC mV logs). Verify pinout and calibrate ADC curves against a multimeter.
2. **Phase 2 — Config store, Multi-Wi-Fi & AP captive portal:** NVS schema, multi-SSID connect/fallback, SoftAP + DNS hijack, basic setup web page.
3. **Phase 3 — Rainbow engine & full Control Web UI:** Smooth transitions, gamma LUT, HSV rainbow loop with live transition speed, WebSocket updates, `I1`–`I4` config UI.
4. **Phase 4 — MQTT & Home Assistant Discovery:** `mqtt_mgr`, retained state/availability, command parsing, HA Discovery auto-registration, outbound `mqtt_publish` input triggers.
5. **Phase 5 — Web OTA & safety hardening:** Streaming `/api/ota` uploader, rollback confirmation, thermal cutoff, debounced state restore, status LED patterns.
6. **Phase 6 — Dashboard integration (optional):** Update `joelhaker.com`'s RGB Strip card to use the new topics and add rainbow controls.
