#!/usr/bin/env bash
# Build the beacon firmware and upload it over Wi-Fi (ArduinoOTA).
# The laptop has to be on the same network as the beacon.
# Usage: ./ota-upload.sh [host-or-ip]   (default beacon-alerting.local)
#        ./ota-upload.sh /dev/cu.usbserial-XXXX   (over the USB cable instead, same build)
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
SKETCH="$DIR/wifi"
FQBN="esp8266:esp8266:nodemcuv2"
HOST="${1:-beacon-alerting.local}"

if [ ! -f "$SKETCH/secrets.h" ]; then
  echo "Missing $SKETCH/secrets.h (copy secrets.example.h)" >&2
  exit 1
fi
PASSWORD="$(sed -n 's/^#define OTA_PASSWORD "\(.*\)"$/\1/p' "$SKETCH/secrets.h")"
if [ -z "$PASSWORD" ]; then
  echo "Missing OTA_PASSWORD in $SKETCH/secrets.h" >&2
  exit 1
fi

DATA_DIR="$(arduino-cli config get directories.data)"
ESPOTA="$(find "$DATA_DIR/packages/esp8266/hardware/esp8266" -path '*/tools/espota.py' 2>/dev/null | sort | tail -n 1)"
if [ -z "$ESPOTA" ]; then
  echo "espota.py not found, install the core: arduino-cli core install esp8266:esp8266" >&2
  exit 1
fi

BUILD="$(mktemp -d)"
trap 'rm -rf "$BUILD"' EXIT

# The commit ends up in the firmware (status page, start events); uncommitted changes in the sketch mark it dirty
COMMIT="$(git -C "$DIR" rev-parse --short=7 HEAD)"
if [ -n "$(git -C "$DIR" status --porcelain -- "$SKETCH")" ]; then
  COMMIT="$COMMIT-dirty"
fi
echo "Building firmware $COMMIT"

arduino-cli compile --fqbn "$FQBN" --output-dir "$BUILD" \
  --build-property "compiler.cpp.extra_flags=-DFIRMWARE_COMMIT=\"$COMMIT\"" "$SKETCH"
case "$HOST" in
  /dev/*) arduino-cli upload --fqbn "$FQBN" -p "$HOST" --input-dir "$BUILD" "$SKETCH" ;;
  *) python3 "$ESPOTA" -i "$HOST" -p 8266 -a "$PASSWORD" -f "$BUILD/wifi.ino.bin" -r ;;
esac
