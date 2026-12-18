#!/bin/sh
# Fetch (once) and build WAMR (wasm-micro-runtime) static libvmlib.a for TGS ext/script.so.
# Mirrors tools/build-quickjs.sh: never re-clones or rebuilds if already present.
set -eu

WAMR_DIR="${WAMR_DIR:-vendor/wamr}"
WAMR_REPO="${WAMR_REPO:-https://github.com/bytecodealliance/wasm-micro-runtime.git}"
WAMR_TAG="${WAMR_TAG:-}"
WAMR_LIB="${WAMR_DIR}/build/libvmlib.a"
FETCH_ONLY=0
REBUILD=0

for arg in "$@"; do
case "$arg" in
--fetch-only) FETCH_ONLY=1 ;;
--rebuild)    REBUILD=1 ;;
esac
done

if [ "$REBUILD" -eq 0 ] && [ "$FETCH_ONLY" -eq 0 ] && [ -f "$WAMR_LIB" ]; then
echo "[wamr] Using existing $WAMR_LIB"
exit 0
fi

# 1. Clone once if missing
if [ ! -f "${WAMR_DIR}/build-scripts/runtime_lib.cmake" ]; then
mkdir -p "$(dirname "$WAMR_DIR")"
echo "[wamr] Cloning wasm-micro-runtime into $WAMR_DIR ..."
if [ -n "$WAMR_TAG" ]; then
git clone --depth 1 --branch "$WAMR_TAG" "$WAMR_REPO" "$WAMR_DIR"
else
git clone --depth 1 "$WAMR_REPO" "$WAMR_DIR"
fi
fi

if [ "$FETCH_ONLY" -eq 1 ]; then
exit 0
fi

if ! command -v cmake >/dev/null 2>&1; then
echo "[wamr] ERROR: cmake not found (install cmake or build with NO_WASM=1)" >&2
exit 1
fi

UNAME_S="$(uname -s)"
UNAME_M="$(uname -m)"

case "$UNAME_M" in
aarch64|arm64)  WAMR_TARGET="AARCH64" ;;
x86_64|amd64)   WAMR_TARGET="X86_64" ;;
armv7*|armhf)   WAMR_TARGET="ARM" ;;
i386|i686)      WAMR_TARGET="X86_32" ;;
riscv64)        WAMR_TARGET="RISCV64" ;;
*)              WAMR_TARGET="X86_64" ;;
esac

case "$UNAME_S" in
Darwin)  WAMR_PLATFORM="darwin" ;;
FreeBSD|OpenBSD|NetBSD|DragonFly) WAMR_PLATFORM="freebsd" ;;
Linux)
if [ -d /data/data/com.termux/files/usr ] && [ -d "${WAMR_DIR}/core/shared/platform/android" ]; then
WAMR_PLATFORM="android"
else
WAMR_PLATFORM="linux"
fi
;;
*)       WAMR_PLATFORM="linux" ;;
esac

# Standalone CMake wrapper inside vendor/wamr/tgs-cmake (gitignored)
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
WAMR_DIR="${WAMR_DIR:-$REPO_ROOT/vendor/wamr}"
CMAKE_SRC="$REPO_ROOT/tools/wamr-cmake"
BUILD_DIR="${WAMR_DIR}/build"
mkdir -p "$CMAKE_SRC" "$BUILD_DIR"

cat > "${CMAKE_SRC}/CMakeLists.txt" <<'EOF'
cmake_minimum_required(VERSION 3.14)
project(tgs_wamr C ASM)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_STANDARD 11)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

get_filename_component(WAMR_ROOT_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# Core configuration: fast interpreter, zero AOT/JIT/WASI host deps, browser-safe bounds
set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 1)
set(WAMR_BUILD_AOT 0)
set(WAMR_BUILD_JIT 0)
set(WAMR_BUILD_FAST_JIT 0)
set(WAMR_BUILD_LIBC_BUILTIN 0)
set(WAMR_BUILD_LIBC_WASI 0)
set(WAMR_BUILD_BULK_MEMORY 1)
set(WAMR_BUILD_REF_TYPES 1)
set(WAMR_BUILD_SIMD 0)
set(WAMR_BUILD_MULTI_MODULE 0)
set(WAMR_DISABLE_HW_BOUND_CHECK 1)
set(WAMR_DISABLE_STACK_HW_BOUND_CHECK 1)

include(${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake)
add_library(vmlib STATIC ${WAMR_RUNTIME_LIB_SOURCE})
set_target_properties(vmlib PROPERTIES POSITION_INDEPENDENT_CODE ON)
EOF

GEN_ARGS=""
if command -v ninja >/dev/null 2>&1; then
GEN_ARGS="-G Ninja"
fi

echo "[wamr] Configuring vmlib (platform=${WAMR_PLATFORM}, target=${WAMR_TARGET}) ..."
rm -rf "$BUILD_DIR"
# shellcheck disable=SC2086
cmake -S "$CMAKE_SRC" -B "$BUILD_DIR" -DWAMR_ROOT_DIR="$WAMR_DIR" $GEN_ARGS \
-DCMAKE_BUILD_TYPE=Release \
-DWAMR_BUILD_PLATFORM="$WAMR_PLATFORM" \
-DWAMR_BUILD_TARGET="$WAMR_TARGET"

echo "[wamr] Building static libvmlib.a ..."
cmake --build "$BUILD_DIR" --target vmlib --parallel

if [ ! -f "$WAMR_LIB" ]; then
echo "[wamr] ERROR: $WAMR_LIB not produced!" >&2
exit 1
fi

ls -lh "$WAMR_LIB"

# Quick link & wasm_c_api smoke test (verifies zero missing symbols with -lm -lpthread)
CC_BIN="${CC:-cc}"
TEST_BIN="${BUILD_DIR}/wamr_smoke"
printf '%s\n' \
'#include <stdio.h>' \
'#include <wasm_c_api.h>' \
'int main(void) {' \
'wasm_engine_t *e = wasm_engine_new();' \
'wasm_store_t *s = e ? wasm_store_new(e) : NULL;' \
'if (!e || !s) return 1;' \
'wasm_store_delete(s);' \
'wasm_engine_delete(e);' \
'puts("[wamr] wasm_c_api smoke test OK");' \
'return 0;' \
'}' | "$CC_BIN" -std=c99 -O2 -isystem "${WAMR_DIR}/core/iwasm/include" \
-x c - -x none "$WAMR_LIB" -lm -lpthread -o "$TEST_BIN"
"$TEST_BIN"
rm -f "$TEST_BIN"
