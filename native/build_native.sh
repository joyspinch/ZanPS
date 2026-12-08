#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CC="${CC:-gcc}"

mkdir -p "$ROOT_DIR/build"

echo "[native] Compiling zanps_core (C11 -O3)..."
"$CC" -std=c11 -O3 -Wall -Wextra -Werror -shared \
    -o "$ROOT_DIR/build/zanps_core.dll" \
    "$ROOT_DIR/native/zanps_core.c" \
    -Wl,--out-implib,"$ROOT_DIR/build/libzanps_core.dll.a" -lm -luser32 -lgdi32

"$CC" -std=c11 -O3 -Wall -Wextra -Werror -c \
    "$ROOT_DIR/native/zanps_core.c" -o "$ROOT_DIR/build/zanps_core.o"
ar rcs "$ROOT_DIR/build/libzanps_core.a" "$ROOT_DIR/build/zanps_core.o"
rm -f "$ROOT_DIR/build/zanps_core.o"

echo "[native] Running C11 pixel kernel unit tests..."
"$CC" -std=c11 -O2 -Wall -Wextra -Werror \
    "$ROOT_DIR/tests/test_zanps_core.c" \
    "$ROOT_DIR/build/libzanps_core.a" \
    -I"$ROOT_DIR/native" -lm -luser32 -lgdi32 \
    -o "$ROOT_DIR/build/test_zanps_core.exe"

"$ROOT_DIR/build/test_zanps_core.exe"
