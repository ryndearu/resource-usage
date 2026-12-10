#!/usr/bin/env sh
set -eu

cd "$(dirname "$0")"

if [ -n "${CC:-}" ]; then
    COMPILER="$CC"
elif command -v cc >/dev/null 2>&1; then
    COMPILER="cc"
elif command -v gcc >/dev/null 2>&1; then
    COMPILER="gcc"
elif command -v clang >/dev/null 2>&1; then
    COMPILER="clang"
elif command -v zig >/dev/null 2>&1; then
    COMPILER="zig cc"
else
    echo "No C compiler found (install gcc, clang, or zig)." >&2
    exit 1
fi

COMMON="-std=c11 -Wall -Wextra -Wpedantic"
MODE="${1:-release}"

case "$MODE" in
    --sanitize|-Sanitize)
        mkdir -p build-san
        # shellcheck disable=SC2086
        $COMPILER $COMMON -O1 -g -UNDEBUG \
            -fsanitize=undefined -fno-sanitize-recover=all \
            -Isrc tests/test_core.c src/core.c -o build-san/test_core
        ./build-san/test_core
        ;;
    --test|-Test)
        mkdir -p build
        # shellcheck disable=SC2086
        $COMPILER $COMMON -O1 -UNDEBUG \
            -Isrc tests/test_core.c src/core.c -o build/test_core
        ./build/test_core
        ;;
    release)
        mkdir -p build
        # shellcheck disable=SC2086
        $COMPILER $COMMON -Os -flto -fomit-frame-pointer \
            -fno-unwind-tables -fno-asynchronous-unwind-tables \
            -ffunction-sections -fdata-sections -Isrc \
            src/core.c src/collect.c src/collect_gpu.c src/wayland.c src/main.c \
            -o build/resource-usage \
            -Wl,--gc-sections,--as-needed,--hash-style=gnu,--build-id=none,-s -ldl
        SIZE=$(wc -c < build/resource-usage | tr -d ' ')
        echo "Built linux/build/resource-usage ($SIZE bytes)"
        ;;
    *)
        echo "Usage: $0 [--test | --sanitize]" >&2
        exit 2
        ;;
esac
