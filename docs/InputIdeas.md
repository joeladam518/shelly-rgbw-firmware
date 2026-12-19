# Ideas for `I1`–`I4` Inputs (and Switching a Power Plug)

Practical ways to use the Shelly Plus RGBW PM's four input terminals (`I1`–`I4`, mapped to ESP32 `GPIO 36`–`39`), plus the cleanest ways to switch a power plug.

> **Quick hardware reminder:** `I1`–`I4` are **input-only** in ESP32 silicon—they read switches, buttons, sensors, or 10kΩ potentiometers wired to `⊥` (GND), and each has an **Invert** toggle for Normally Closed (NC) wiring. They cannot output voltage directly.

---

## Top picks for your setup

### 1. Switch a smart power plug via MQTT (no mains wiring)
Since your house already runs Shelly Plug US and Tasmota plugs on the home MQTT broker (`192.168.1.14`), you can turn any of `I1`–`I4` into a physical remote button for a plug—and trigger the exact same action from the Shelly's Web UI.

- **How it works:** Wire a momentary button or toggle switch to `I1` (and `⊥`). Set `I1` to `action: mqtt_publish`:
  - **Shelly Plug US:** topic `livingroom-lamp-switch/command/switch:0`, payload `toggle`
  - **Tasmota plug:** topic `cmnd/joels_lamp/POWER`, payload `TOGGLE`
- **Why it's great:** Zero AC mains wiring near your 12V/24V LED setup, instant LAN response (works even if Home Assistant or the internet is down), and clickable from the Web UI too.

### 2. Local light switch & one-button dimmer
Wire a standard momentary push-button (or toggle switch) to `I1` to control the LED strip locally without grabbing your phone.

- **Single click:** Toggle the strip on/off.
- **Press & hold:** Smoothly dim up or down (reverses direction each hold).
- **Double click:** Jump straight to 100% pure White (task lighting).

### 3. Dedicated Rainbow button
Wire a small tactile button to `I2` (or reuse double/triple press on `I1`):

- **Single click:** Toggle between **Rainbow loop** and **Solid color**.
- **Double click:** Cycle rainbow transition speed presets (e.g. Fast `2 s` → Medium `15 s` → Slow `60 s`).

### 4. Hardware "Force AP / Safe Mode" jumper (your jumper idea!)
A great failsafe if you ever move networks, change router passwords, or want an instant way back into setup mode without holding the tiny onboard button inside the case.

- **How it works:** Configure `I4` as `mode: switch`, `action: force_ap_mode`.
- **Usage:** Pop a jumper wire (or toggle switch) between `I4` and `⊥` before booting (or while running) to force the `ShellyRGBW-XXXX` AP mode immediately. Remove the jumper and reboot to return to normal Wi-Fi.

---

## Sensor & automation ideas

### 5. Magnetic door, cabinet, or closet reed switch
Mount a $2 magnetic reed switch on a closet door, desk drawer, or media cabinet and wire it to `I2` + `⊥`.

- Most alarm reed switches are **Normally Closed** when the door is shut—turn on the firmware's **Invert** toggle so **door open = ON**.
- Turns the LED strip on automatically when you open the door, and off when you close it (plus reports door state to Home Assistant!).

### 6. 12V/24V PIR motion or mmWave presence sensor
Power a low-voltage PIR or dry-contact presence sensor from the same 12V/24V supply that powers the Shelly, and tie its dry-contact output to `I3` + `⊥`.

- Great for under-cabinet kitchen lighting, under-bed nightlights, or desk/workshop backlighting.
- Pair with an optional auto-off timer (e.g. fade off after 5 minutes of no motion).

### 7. Physical dimmer or rainbow-speed knob (10kΩ potentiometer)
Because `GPIO 36`–`39` sit on `ADC1`, any input can read a **10kΩ linear potentiometer** in `analog` mode.

- Use it as a tactile brightness knob, a white-channel mixer, or a live **rainbow transition speed** dial on a desk console.
- Turn on **Invert** if clockwise/counter-clockwise feels backwards.

### 8. Detached Home Assistant scene triggers
Leave an input **detached** (`action: none`) so pressing it doesn't touch the LED strip at all—it only publishes `<base>/input/<n>/event` (`single`, `double`, `triple`, `long_start`) to MQTT for Home Assistant automations (e.g. "Goodnight" scene, toggle office clock display, start music).

---

## Bonus: Need a real wired relay output? (RGB-only setups)

If your LED strip is **RGB only** (3 color channels, no White wire connected to `W`/`O4`):

- **`O4/W` (`GPIO 4`) IS a real 4 A low-side MOSFET output.**
- Enable **`O4/W` Aux DC Switch mode** in the Web UI to turn `O4` into a standalone on/off switch (controllable from the Web UI, MQTT, Home Assistant, or triggered by `I1`–`I4`).
- Wire a **12V or 24V DC relay module** (matching your supply voltage, **with a flyback diode** across the relay coil!) between `+` and `O4` to safely switch an external load or an isolated AC relay box.
- **Never wire 120V/230V AC directly to any terminal on the Shelly Plus RGBW PM.**
