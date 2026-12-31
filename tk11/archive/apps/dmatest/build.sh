#!/usr/bin/env bash
# Diagnostic only. Do not include in compile-app.sh or install on a UV-K1.
set -euo pipefail
cd "$(dirname "$0")/../../../.."
here=tk11/archive/apps/dmatest
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p build/Apps
arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -std=gnu11 -ffreestanding \
    -fno-builtin -fno-common -ffunction-sections -fdata-sections -fno-jump-tables \
    -Wall -Wextra -Werror -nostdlib -nostartfiles -T "$here/../aprstest/app.ld" \
    -Wl,--gc-sections,--build-id=none,--no-warn-rwx-segments \
    "$here/dmatest_app.c" -o "$tmp/dmatest.elf"
arm-none-eabi-objcopy -O binary "$tmp/dmatest.elf" "$tmp/dmatest.bin"
python3 -B App/apps/pack_app.py "$tmp/dmatest.bin" build/Apps/DMATest.app \
    --name "DMA Test" --ver 0.1 --api-min 3 --vma 0x20000280
