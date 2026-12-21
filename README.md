# Shelly Plus RGBW PM Custom Firmware

Custom **ESP-IDF (C/C++)** firmware for the **Shelly Plus RGBW PM** (`SNDC-0D4P10WW`). It replaces the stock Shelly OS while keeping the features that matter—local web control, RGBW dimming, power/temp telemetry, and configurable `I1`–`I4` inputs—and adds a smooth, speed-controlled **rainbow loop**, **multi-Wi-Fi fallback**, **Web OTA**, and **Home Assistant MQTT Discovery**.

## What it does

- **RGB & RGBW control (Web + MQTT):** Switchable **RGBW**, **RGB**, and **RGB + Aux W** modes with smooth fades, gamma correction, and selectable PWM frequency.
- **Rainbow loop:** Smooth color cycling with configurable transition time (seconds per color transition), controllable from the web UI, MQTT, Home Assistant, or a physical button.
- **Multi-Wi-Fi + automatic AP fallback:** Stores multiple Wi-Fi networks in priority order. If none connect, starts a captive-portal Access Point so you can update Wi-Fi, MQTT, and pin settings from your phone.
- **Configurable `I1`–`I4` inputs:** Switch, momentary button, or 10kΩ analog potentiometer per input, with Enable, Invert (NO/NC), local light actions, or direct MQTT triggers (e.g. toggling a smart plug on your broker).
- **Power & thermal telemetry:** Reads onboard voltage, current, wattage, and NTC temperature with automatic over-temperature protection.
- **Home Assistant MQTT Discovery:** Auto-registers the RGBW light, rainbow speed control, inputs, and sensors with Home Assistant.
- **No Bluetooth:** Disabled at compile time to save flash and RAM.
- **Web OTA with rollback:** Flash once over FTDI serial; push all future updates from the web UI with automatic rollback if a new build crashes on boot.

## AP Mode (First-Time Setup & Recovery)

When no saved Wi-Fi network connects—or when triggered manually (jumper **`I4` → `⊥`**, hold onboard button for **5 s**, or click **Start AP Mode** in the Web UI)—the device starts its own Access Point:

| Setting | Value |
|---|---|
| **Wi-Fi SSID** | `ShellyRGBW-<LAST4MAC>` (open by default; optional AP password in settings) |
| **Device IP** | `192.168.4.1` |
| **Web UI** | `http://192.168.4.1/` *(captive portal redirects automatically on phones/laptops)* |
| **REST API base** | `http://192.168.4.1/api/` *(e.g. `GET /api/state`, `POST /api/light`, `POST /api/config/wifi`, `POST /api/config/mqtt`, `POST /api/ota`)* |

## Documentation

Read these in order when building or flashing:

| Doc | What's in it |
|---|---|
| [docs/Hardware.md](docs/Hardware.md) | ESP32-U4WDH specs, full GPIO pinout, why `I1`–`I4` are input-only, and ADC calibration notes |
| [docs/FirmwareSpec.md](docs/FirmwareSpec.md) | ESP-IDF architecture, 4 MB partition layout, `sdkconfig.defaults`, RGBW/rainbow engine, web UI, and phased build plan |
| [docs/MqttProtocol.md](docs/MqttProtocol.md) | MQTT topics, JSON payloads, Home Assistant Discovery configs, and home-broker integration |
| [docs/Flashing.md](docs/Flashing.md) | FTDI 3.3V wiring, 1.27 mm header pinout, stock firmware backup, `idf.py flash`, and recovery |
| [docs/InputIdeas.md](docs/InputIdeas.md) | Practical ways to use `I1`–`I4` (including switching a smart plug via MQTT and a hardware AP-mode jumper) |

## Repo layout

```text
shelly-rgbw-firmware/
├── CMakeLists.txt
├── partitions.csv
├── sdkconfig.defaults
├── docs/
│   ├── Hardware.md
│   ├── FirmwareSpec.md
│   ├── MqttProtocol.md
│   ├── Flashing.md
│   └── InputIdeas.md
├── main/
│   ├── main.c
│   └── CMakeLists.txt
├── components/
│   ├── config_store/    # NVS persistence (Wi-Fi list, MQTT, inputs, light settings)
│   ├── rgbw_engine/     # LEDC PWM, gamma correction, fades, rainbow loop
│   ├── inputs/          # GPIO 36-39 debounce, button gestures, ADC pot, onboard button
│   ├── telemetry/       # Voltage, current, wattage, NTC temperature, thermal cutoff
│   ├── wifi_mgr/        # Multi-SSID STA + automatic captive-portal AP mode + mDNS
│   ├── mqtt_mgr/        # MQTT client, LWT, command parser, HA Discovery publisher
│   ├── web_server/      # HTTP REST API, WebSocket/SSE live state, embedded web UI
│   └── ota_mgr/         # HTTP OTA upload + boot validation / rollback
└── web/                 # Lightweight HTML/CSS/JS UI (gzipped into flash at build time)
```

## Quick commands

### Option A: Build with Docker (no local ESP-IDF install needed)

```bash
# Make sure Docker Desktop is running, then:
./scripts/idf.sh build
```

Then flash from macOS using `esptool.py` (see [docs/Flashing.md](docs/Flashing.md) — back up stock firmware first!).

### Option B: Build & flash with local ESP-IDF (v5.x)

```bash
# 1. Activate ESP-IDF environment (v5.x)
. $HOME/esp/esp-idf/export.sh

# 2. Target ESP32 and build
idf.py set-target esp32
idf.py build

# 3. Flash over FTDI (see docs/Flashing.md — back up stock firmware first!)
idf.py -p /dev/cu.usbserial-XXXX flash monitor
```

## Disclaimer

**This firmware is only semi-stable. I have only tested it on my own personal device. Use it at your own risk.**

- It replaces the stock Shelly firmware, which voids your warranty.
- Flashing involves mains-powered hardware. Never connect the device to mains while it is wired to a USB-serial adapter.
- A bad flash or bug can leave the device unresponsive or misbehaving. Back up the stock firmware first (see [docs/Flashing.md](docs/Flashing.md)).

## License

Released under the [MIT License](LICENSE).
