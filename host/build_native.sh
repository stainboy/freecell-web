#!/bin/sh
# 原生构建：build_native.sh [GEN_DIR] [OUT_DIR]   产物 OUT_DIR/freecell
set -e
H=$(cd "$(dirname "$0")" && pwd); R=$H/..
GEN=${1:-$R/work/gen}; OUT=${2:-$R/work/native}; mkdir -p "$OUT"
gcc -O1 -g -std=gnu11 -fno-strict-aliasing -w ${FC_CFLAGS:-} -I "$R/translator" -I "$GEN" -I "$R/work/in" \
    "$H"/*.c "$H"/native/*.c "$GEN"/*.c -o "$OUT/freecell" -lm
ls -la "$OUT/freecell"
