#!/usr/bin/env bash
set -euo pipefail

# Run ESP-IDF commands inside the official Espressif Docker image so macOS
# builds need no local toolchain install.
#
# Examples:
#   ./scripts/idf.sh build
#   ./scripts/idf.sh factory-bin   # build + merge factory image for free-shelly-ota
#   ./scripts/idf.sh fullclean

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
IDF_IMAGE="${IDF_IMAGE:-espressif/idf:v5.4}"

if [[ "${1:-}" == "factory-bin" ]]; then
    docker run --rm \
        -v "${REPO_ROOT}:/project" \
        -w /project \
        -e HOME=/tmp \
        "${IDF_IMAGE}" \
        bash -c 'idf.py build && esptool.py --chip esp32 merge_bin -o build/shelly-rgbw-firmware-factory.bin --flash_mode dio --flash_freq 80m --flash_size 4MB 0x1000 build/bootloader/bootloader.bin 0x8000 build/partition_table/partition-table.bin 0x10000 build/shelly-rgbw-firmware.bin'
    exit 0
fi

exec docker run --rm \
    -v "${REPO_ROOT}:/project" \
    -w /project \
    -e HOME=/tmp \
    "${IDF_IMAGE}" \
    idf.py "$@"
