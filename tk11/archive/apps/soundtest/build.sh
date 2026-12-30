#!/usr/bin/env bash
# Builds SoundTest.app: uses the TK11 firmware image and local packer.
set -euo pipefail

NAME="Sound Test"
VERSION="0.3"
API_MIN=3
VMA=0x20000280                      # APP_OVERLAY_VMA in App/apps/app_overlay.h
MAX=4096                            # APP_OVERLAY_MAX
IMAGE=uvk1-uvk5v3

HERE=tk11/archive/apps/soundtest
cd "$(dirname "$0")/../../../.."    # the root of the project
PACK=App/apps/pack_app.py
OUT=build/Apps
APP="$OUT/${NAME// /}.app"

command -v docker >/dev/null 2>&1 || { echo "❌ Docker not found"; exit 1; }
[ -n "$(docker images -q "$IMAGE")" ] || { echo "❌ No Docker image $IMAGE: run ./compile-firmware.sh once"; exit 1; }
[ -f "$PACK" ] || { echo "❌ $PACK not found"; exit 1; }
mkdir -p "$OUT"
export MSYS_NO_PATHCONV=1

echo "🔨 Compiling $NAME $VERSION"
docker run --rm -v "$PWD":/src -w /src -e PATH="/opt/toolchain/bin:/usr/bin:/bin" "$IMAGE" bash -c '
    set -e
    arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -std=gnu11 -ffreestanding -fno-builtin -fno-common \
        -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-jump-tables \
        -fno-tree-loop-distribute-patterns -Wall -Wextra \
        -nostdlib -nostartfiles -T "$1/../aprstest/app.ld" -Wl,--defsym,APP_VMA="$2" -Wl,--gc-sections \
        -Wl,--build-id=none -Wl,--no-warn-rwx-segments "$1/soundtest_app.c" -lgcc -o "$3/soundtest.elf"
    arm-none-eabi-objcopy -O binary "$3/soundtest.elf" "$3/soundtest.bin"' bash "$HERE" "$VMA" "$OUT"

SIZE=$(( $(wc -c < "$OUT/soundtest.bin") ))
[ "$SIZE" -le "$MAX" ] || { echo "🚨 Too big: $SIZE bytes for $MAX"; exit 1; }

echo "📦 Packing"
python3 "$PACK" "$OUT/soundtest.bin" "$APP" --name "$NAME" --ver "$VERSION" --api-min "$API_MIN" --vma "$VMA" >/dev/null
rm -f "$OUT/soundtest.elf" "$OUT/soundtest.bin"
echo "✅ $APP: $SIZE bytes of $MAX"
