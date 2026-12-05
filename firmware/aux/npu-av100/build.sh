#!/usr/bin/env bash
# Builds openlsc_npu for the AV100 (firmware/board/av100/compose.py --npu). Freestanding: no C library, linked at
# 0x08000000, far above the stock app_media it loads (0x10000-0x1ef000).
# Usage: build.sh [TOOLCHAIN_DIR] OUT_FILE
#   TOOLCHAIN_DIR  a Bootlin armv5-eabi uClibc toolchain (the directory that holds bin/arm-linux-gcc); default
#                  $BOOTLIN_TC. Not part of the pinned build tools: download it from toolchains.bootlin.com.
set -euo pipefail
if [ $# -ge 2 ]; then TC=$1; OUT=$2; else TC=${BOOTLIN_TC:?set BOOTLIN_TC or pass the toolchain directory}; OUT=${1:?output file}; fi
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
"$TC/bin/arm-linux-gcc" -std=gnu99 -Os -Wall -Wextra -march=armv5te -marm -ffreestanding -fno-builtin -fno-pic \
    -fno-stack-protector -fno-asynchronous-unwind-tables -nostdlib -static \
    -Wl,-Ttext-segment=0x08000000 -Wl,-e,_start -Wl,--build-id=none \
    -o "$OUT" "$HERE/start.S" "$HERE/openlsc_npu.c" -lgcc
"$TC/bin/arm-linux-strip" "$OUT"
"$TC/bin/arm-linux-readelf" -lh "$OUT" | grep -E "Entry|LOAD|TLS|INTERP" || true
sha256sum "$OUT"
