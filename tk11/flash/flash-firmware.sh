#!/usr/bin/env bash
set -euo pipefail

# ---------------------------------------------
# Usage:
#   ./tk11/flash/flash-firmware.sh [Preset | file.bin] [flash.py options...]
# Examples:
#   ./tk11/flash/flash-firmware.sh Fusion
#   ./tk11/flash/flash-firmware.sh Custom -p /dev/cu.usbserial-XXXX
#   ./tk11/flash/flash-firmware.sh official-firmware.bin
# Default preset: "Fusion"
# Compile first, with ./compile-firmware.sh. Nothing is written before the radio
# is in its bootloader, and only if the file suits it.
# ---------------------------------------------

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
PYTHON=$HERE/.venv/bin/python

TARGET=Fusion
if [[ $# -gt 0 && "$1" != -* ]]; then
  TARGET=$1
  shift
fi

case "$TARGET" in
  *.bin)
    IMAGE=$TARGET
    if [[ ! -f "$IMAGE" ]]; then
      echo "❌ File not found: $IMAGE"
      exit 1
    fi
    ;;
  Custom|Fusion)
    IMAGE=$ROOT/build/$TARGET/f4hwn.$(printf '%s' "$TARGET" | tr '[:upper:]' '[:lower:]').bin
    if [[ ! -f "$IMAGE" ]]; then
      echo "❌ Preset $TARGET is not compiled yet"
      echo "Compile it first: ./compile-firmware.sh $TARGET"
      exit 1
    fi
    ;;
  *)
    echo "❌ Unknown preset: '$TARGET'"
    echo "Valid presets are: Custom, Fusion. A .bin file also works."
    exit 1
    ;;
esac

# ---------------------------------------------
# Python environment, the first time only
# ---------------------------------------------
if ! "$PYTHON" -c "import serial, Crypto" 2>/dev/null; then
  echo "🐍 Preparing Python (first time only)..."
  python3 -m venv "$HERE/.venv"
  "$PYTHON" -m pip install --quiet --disable-pip-version-check pyserial pycryptodome
  echo "✅ Python is ready"
fi

exec "$PYTHON" "$HERE/flash.py" -f "$IMAGE" "$@"
