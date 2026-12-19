#!/usr/bin/env bash
set -uo pipefail

# Push firmware to the Shelly over Web OTA the instant it is reachable,
# retrying immediately on any drop. Built for flaky firmware that keeps
# disconnecting, so every second of the reconnect cycle is squeezed out:
#
#   - A temporary NetworkManager profile for the Shelly AP uses a static IP
#     (no DHCP wait), no IPv6, no Wi-Fi power save, and infinite autoconnect,
#     so NM rejoins in the background the moment the AP reappears.
#   - The hot loop runs nothing but curl. While the link is down the static
#     address is gone and curl fails instantly ("network unreachable"), so the
#     loop spins every 50 ms and fires the upload as soon as the link is up.
#   - The upload attempt itself is the connectivity check (no probe request),
#     skips the 100-continue round trip, and aborts stalled transfers fast.
#
# The temporary profile is removed and your previous Wi-Fi restored on exit.
#
# Examples:
#   ./scripts/ota-upload.sh                      # AP mode, 192.168.4.1
#   ./scripts/ota-upload.sh build/other.bin
#   SHELLY_HOST=192.168.1.50 SHELLY_SSID= ./scripts/ota-upload.sh
#
# Env:
#   SHELLY_HOST   device address (default 192.168.4.1, the AP-mode IP)
#   SHELLY_SSID   exact SSID or prefix of the Shelly AP (default ShellyRGBW-);
#                 set empty to skip all Wi-Fi handling
#   LOCAL_IP      static address used on the AP (default 192.168.4.250/24)
#   MAX_TRIES     give up after this many upload attempts (default 0 = forever)

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BIN="${1:-${REPO_ROOT}/build/shelly-rgbw-firmware.bin}"
HOST="${SHELLY_HOST:-192.168.4.1}"
SSID_PREFIX="${SHELLY_SSID-ShellyRGBW-}"
LOCAL_IP="${LOCAL_IP:-192.168.4.250/24}"
MAX_TRIES="${MAX_TRIES:-0}"
PROFILE="shelly-ota-tmp"

if [[ ! -s "$BIN" ]]; then
    echo "Firmware not found: $BIN (run ./scripts/idf.sh build first)" >&2
    exit 1
fi

# Sanity check: ESP32 app images start with magic byte 0xE9.
if [[ "$(head -c1 "$BIN" | od -An -tx1 | tr -d ' ')" != "e9" ]]; then
    echo "$BIN does not look like an ESP32 app image" >&2
    exit 1
fi

SIZE=$(stat -c%s "$BIN")
echo "Firmware: $BIN ($((SIZE / 1024)) KB) -> http://${HOST}/api/ota"

# --- Wi-Fi setup (one-time, outside the hot loop) ---------------------------

use_nm=0
[[ -n "$SSID_PREFIX" ]] && command -v nmcli >/dev/null && use_nm=1
prev_con=""

cleanup() {
    (( use_nm )) || return 0
    nmcli con delete "$PROFILE" >/dev/null 2>&1
    if [[ -n "$prev_con" ]]; then
        echo "Restoring Wi-Fi '$prev_con'..."
        nmcli con up id "$prev_con" >/dev/null 2>&1 &
    fi
}

if (( use_nm )); then
    prev_con=$(nmcli -t -f NAME,TYPE con show --active 2>/dev/null \
        | sed -n 's/:802-11-wireless$//p' | head -n1)

    echo "Looking for AP '${SSID_PREFIX}*'..."
    ssid=""
    while [[ -z "$ssid" ]]; do
        ssid=$(nmcli -t -f SSID dev wifi list --rescan yes 2>/dev/null \
            | grep -m1 "^${SSID_PREFIX}")
    done
    echo "Found '$ssid'"

    trap cleanup EXIT
    trap 'exit 130' INT TERM
    nmcli con delete "$PROFILE" >/dev/null 2>&1
    if ! nmcli con add type wifi con-name "$PROFILE" ssid "$ssid" \
        ipv4.method manual ipv4.addresses "$LOCAL_IP" ipv4.never-default yes \
        ipv6.method disabled \
        802-11-wireless.powersave 2 \
        connection.autoconnect yes connection.autoconnect-priority 999 \
        connection.autoconnect-retries 0 >/dev/null; then
        echo "Could not create NM profile; falling back to existing Wi-Fi" >&2
        use_nm=0
    else
        # Don't wait for it: the hot loop starts uploading the instant it's up.
        nmcli con up id "$PROFILE" >/dev/null 2>&1 &
    fi
fi

# --- Hot loop ----------------------------------------------------------------

attempt=0
last_kick=$SECONDS
start=$SECONDS
while :; do
    attempt=$((attempt + 1))

    # --connect-timeout keeps "not reachable" cheap; --speed-limit aborts a
    # stalled transfer quickly instead of waiting for TCP to give up.
    # "Expect:" skips the 100-continue round trip.
    out=$(curl -sS --fail-with-body \
        --connect-timeout 0.75 \
        --speed-limit 4096 --speed-time 3 \
        --max-time 120 \
        -H 'Content-Type: application/octet-stream' \
        -H 'Expect:' \
        --data-binary "@${BIN}" \
        -w '\n%{http_code} %{time_total}s %{speed_upload}' \
        "http://${HOST}/api/ota" 2>&1)
    rc=$?
    status=$(tail -n1 <<<"$out")
    body=$(sed '$d' <<<"$out")

    if (( rc == 0 )) && [[ "$status" == 200* ]]; then
        read -r _ t bps <<<"$status"
        echo "Upload OK in ${t} ($(( ${bps%.*} / 1024 )) KB/s), attempt ${attempt}: ${body}"
        break
    fi

    if [[ "$status" =~ ^[45][0-9][0-9] ]]; then
        # Device answered but rejected the image; retrying won't help for 400s.
        echo "Attempt ${attempt}: device returned ${status%% *}: ${body}" >&2
        [[ "$status" == 400* ]] && exit 1
    elif (( rc != 7 && rc != 28 )) || (( attempt % 40 == 1 )); then
        # Rate-limit the "unreachable" spam while the link is down.
        echo "Attempt ${attempt}: $(head -n1 <<<"$body" | sed 's/^curl: //')" >&2
    fi

    if (( MAX_TRIES > 0 && attempt >= MAX_TRIES )); then
        echo "Giving up after ${attempt} attempts" >&2
        exit 1
    fi

    # NM autoconnect normally handles rejoining; nudge it every 5 s in the
    # background in case it backed off. Never while it is activating: a
    # second "con up" would restart the in-progress association.
    if (( use_nm && SECONDS - last_kick >= 5 )); then
        last_kick=$SECONDS
        if [[ -z "$(nmcli -g GENERAL.STATE con show "$PROFILE" 2>/dev/null)" ]]; then
            nmcli con up id "$PROFILE" >/dev/null 2>&1 &
        fi
    fi
    sleep 0.05
done

# Confirm the device came back on the new image (rollback would show the old
# partition). Best-effort: NM rejoins the AP on its own after the reboot.
echo "Waiting for reboot..."
sleep 2
for _ in $(seq 1 100); do
    state=$(curl -s --connect-timeout 0.5 --max-time 2 "http://${HOST}/api/state") || { sleep 0.3; continue; }
    fw=$(grep -o '"fw":"[^"]*"' <<<"$state" | cut -d'"' -f4)
    part=$(grep -o '"partition":"[^"]*"' <<<"$state" | cut -d'"' -f4)
    echo "Device back up: fw ${fw:-?}, running ${part:-?} ($(( SECONDS - start ))s total)"
    exit 0
done
echo "Upload succeeded but device not seen after reboot; check it manually." >&2
