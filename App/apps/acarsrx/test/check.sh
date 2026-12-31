#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
python3 -B gen_assets.py "$work/assets.bin" "$work/acarsrx_assets.h"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Werror -I"$work" \
    ${CFLAGS:-} test/check.c -lm -o "$work/check"
"$work/check" "$work/assets.bin"
