# Flashing & Recovery Guide (FTDI Serial + Web OTA)

How to back up the stock Shelly firmware, flash your custom ESP-IDF firmware over an **FTDI USB-to-TTL serial adapter**, and update wirelessly afterward.

## Safety checklist (read first)

1. **Set the FTDI jumper/switch to `3.3V` — NEVER `5V`.** 5V logic or power will permanently damage the ESP32.
2. **Disconnect all external power.** Unplug the 12V/24V DC power supply and disconnect the LED strip completely before connecting your FTDI adapter.
3. **Verify `GND` with a multimeter first.** Before plugging the FTDI into USB, run a continuity check between Pin 7 on the debug header and the Shelly's `⊥` (DC ground) screw terminal to confirm pin order.

---

## What you need

- A **3.3V FTDI / USB-to-TTL serial adapter** (FT232RL, CP2102, or CH340G set to `3.3V`)
- **1.27 mm pitch connector** — the Shelly Plus debug header uses **1.27 mm** (half-pitch) spacing; normal 2.54 mm Dupont pins will not fit. Options:
  - A 1.27 mm male header strip or 1.27 mm → 2.54 mm breakout adapter
  - A pogo-pin clip / jig
  - Thin solid-core wire (a stripped single strand from a CAT5/Ethernet cable fits snugly into the holes)
- **ESP-IDF v5.x** (includes `idf.py` and `esptool.py`) installed on macOS

---

## Wiring the 7-pin Shelly Plus debug header

Hold the board with the black 7-pin `1.27 mm` female header at the **top** and the white silkscreen label box (`GND IO0 EN 3V3 RX TX IO19`) directly below it. From **left to right**:

| Position (L → R) | Board Silkscreen | Connect to FTDI | Notes |
|---|---|---|---|
| **1 (leftmost)** | **`GND`** | **`GND`** | Common ground |
| **2** | **`IO0`** | **`GND`** *(flash mode only)* | Jumper to Pin 1 (`GND`) while plugging in USB to enter bootloader; remove after flashing |
| **3** | `EN` | *(leave empty)* | Optional: tap to `GND` to manually reset |
| **4 (middle)** | **`3V3`** | **`3.3V`** | Powers the ESP32 during flashing (**never 5V!**) |
| **5** | **`RX`** | **`TX`** | Cross RX ↔ TX |
| **6** | **`TX`** | **`RX`** | Cross TX ↔ RX |
| **7 (rightmost)** | `IO19` | *(leave empty)* | Not needed for flashing |

> **Tip:** Some cheap FTDI boards have weak 3.3V regulators that work fine for serial flashing (`esptool.py`) but brown out if Wi-Fi turns on while still powered from USB. That's normal—just unplug the FTDI and power the Shelly from its 12V/24V DC supply when testing Wi-Fi.

---

## Step 1: Enter bootloader mode & find the serial port

1. Wire `TX → RX`, `RX → TX`, `3.3V → 3.3V`, `GND → GND`, and jumper **`GPIO0 → GND`**.
2. Plug the FTDI adapter into your Mac.
3. Find the serial device:

```bash
ls /dev/cu.usb*
```

Look for a port like `/dev/cu.usbserial-A50285BI` or `/dev/cu.SLAB_USBtoUART`.

4. Quick connection check (should identify an ESP32 with 4 MB flash):

```bash
esptool.py --chip esp32 --port /dev/cu.usbserial-XXXX chip_id
```

If it hangs on `Connecting........_____`, double-check that `TX`/`RX` are crossed and `GPIO0` was connected to `GND` *before* plugging in USB.

---

## Step 2: Back up the original Shelly firmware (strongly recommended)

Dump the full **4 MB** flash before erasing anything so you can always restore stock Shelly OS later:

```bash
esptool.py --chip esp32 --port /dev/cu.usbserial-XXXX --baud 460800 \
  read_flash 0x0 0x400000 shelly-plus-rgbw-pm-stock-backup.bin
```

Keep `shelly-plus-rgbw-pm-stock-backup.bin` somewhere safe outside the git repo (it contains your unit's calibration data and Wi-Fi credentials from Shelly OS).

---

## Step 3: Build & flash the custom ESP-IDF firmware

```bash
# Activate ESP-IDF
. $HOME/esp/esp-idf/export.sh

# Build and flash (writes bootloader, partition table, and app)
idf.py -p /dev/cu.usbserial-XXXX flash
```

## Step 4: Boot normally

1. Unplug the FTDI adapter from USB.
2. **Remove the `GPIO0 → GND` jumper.**
3. Re-seat the case, reconnect your 12V/24V DC power supply, and watch for the Wi-Fi AP (`ShellyRGBW-XXXX` at `http://192.168.4.1`) or its LAN IP on your router.

*(To watch live boot logs over serial while bench-testing without Wi-Fi load, reconnect FTDI without the `GPIO0` jumper and run `idf.py -p /dev/cu.usbserial-XXXX monitor`. Press `Ctrl+]` to exit.)*

---

## Future updates: Web OTA (no wires!)

After the initial serial flash, you never need the FTDI again for normal updates:

1. Build the new firmware:
   ```bash
   idf.py build
   ```
2. Open `http://<device-ip>/` → **Device & System** → **Firmware OTA Upload**.
3. Upload `build/shelly-rgbw-firmware.bin`.
4. The device writes to the inactive OTA slot, reboots, verifies health, and marks the slot valid. If the new build crashes before passing the health check, the bootloader automatically rolls back to the previous working version.

---

## Restoring stock Shelly firmware

If you ever want to go back to factory Shelly OS, reconnect the FTDI with `GPIO0 → GND` and flash your saved 4 MB backup:

```bash
esptool.py --chip esp32 --port /dev/cu.usbserial-XXXX --baud 460800 \
  write_flash 0x0 shelly-plus-rgbw-pm-stock-backup.bin
```

## Method 1: Initial OTA flash via `free-shelly-ota` (no wires!)

If your 1.27 mm debug header is inaccessible or damaged, you can install this firmware over Wi-Fi from stock Shelly OS using [`oxynatOr/free-shelly-ota`](https://github.com/oxynatOr/free-shelly-ota) (`PlusRGBWPM` profile). Our `partitions.csv` and `sdkconfig.defaults` (`DIO`, `80 MHz`, `4 MB`, partition table at `0x8000`) are already aligned with Shelly's stock layout so `free-shelly-ota` can verify every header byte and swap in our ESP-IDF bootloader cleanly.

> **Heads-up:** Once our ESP-IDF bootloader is installed over OTA, there is no Wi-Fi path back to stock Shelly OS—only future updates via our built-in Web OTA (or UART recovery).

1. **Build the app + merged factory image** (requires Docker Desktop):
   ```bash
   ./scripts/idf.sh factory-bin
   ```
   This outputs both `build/shelly-rgbw-firmware.bin` and `build/shelly-rgbw-firmware-factory.bin` (with `otadata` left erased `0xFF`, as `free-shelly-ota` expects).

2. **Set up `free-shelly-ota`** (in a separate folder):
   ```bash
   git clone https://github.com/oxynatOr/free-shelly-ota ~/repos/free-shelly-ota
   cd ~/repos/free-shelly-ota
   python3 -m venv .venv
   .venv/bin/pip install -r requirements.txt
   ```

3. **Fetch the official Shelly `PlusRGBWPM` metadata package & pack our firmware:**
   ```bash
   .venv/bin/python ota.py fetch PlusRGBWPM --insecure
   .venv/bin/python ota.py build PlusRGBWPM \
     ~/repos/shelly-rgbw-firmware/build/shelly-rgbw-firmware.bin \
     --esphome-factory ~/repos/shelly-rgbw-firmware/build/shelly-rgbw-firmware-factory.bin
   ```
   `build` automatically verifies the bootloader header (flash mode, 80 MHz, 4 MB, chip ID), partition table, erased `otadata`, and SHA-256 checksums before writing the `.zip` into `out/`.

4. **Dry-run check, then send to your Shelly:**
   ```bash
   .venv/bin/python ota.py send PlusRGBWPM out/PlusRGBWPM-app-*.zip --ip <SHELLY_IP> --dry-run
   .venv/bin/python ota.py send PlusRGBWPM out/PlusRGBWPM-app-*.zip --ip <SHELLY_IP> --log-file
   ```
   - If `send` says the device's target slot is slot 1 instead of slot 0, run `.venv/bin/python ota.py restore PlusRGBWPM --ip <SHELLY_IP>` once to flip back to slot 0, then re-run `send`.
   - After reboot, the device starts its AP **`ShellyRGBW-XXXX`** at **`http://192.168.4.1`** so you can enter your Wi-Fi and MQTT settings!

---

## Method 2: FTDI serial flashing & stock backup
