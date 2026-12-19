#!/bin/sh
# Fetch (once) and build WAMR (wasm-micro-runtime) static libvmlib.a for TGS ext/script.so.
# Mirrors tools/build-quickjs.sh: never re-clones or rebuilds if already present.
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO_ROOT=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
WAMR_DIR="${WAMR_DIR:-vendor/wamr}"
WAMR_REPO="${WAMR_REPO:-https://github.com/bytecodealliance/wasm-micro-runtime.git}"
WAMR_TAG="${WAMR_TAG:-}"
WAMR_LIB="${WAMR_DIR}/build/libvmlib.a"
PATCH_FILE="$REPO_ROOT/patches/wamr-tgs.patch"
FETCH_ONLY=0
REBUILD=0

for arg in "$@"; do
case "$arg" in
--fetch-only) FETCH_ONLY=1 ;;
--rebuild)    REBUILD=1 ;;
esac
done

if [ "$REBUILD" -eq 0 ] && [ "$FETCH_ONLY" -eq 0 ] && [ -f "$WAMR_LIB" ] && \
   grep -q "soie_wamr_atomic_notify_addr" "${WAMR_DIR}/core/iwasm/include/wasm_c_api.h" 2>/dev/null && \
   grep -q "soie_wamr_atomic_notify_addr" "${WAMR_DIR}/core/iwasm/common/wasm_shared_memory.c" 2>/dev/null && \
   ! [ "$PATCH_FILE" -nt "$WAMR_LIB" ]; then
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
if [ "${WAMR_PLATFORM:-}" = "android" ] && [ -d "${WAMR_DIR}/core/shared/platform/android" ]; then
  WAMR_PLATFORM="android"
else
  WAMR_PLATFORM="linux"
fi
;;
*)       WAMR_PLATFORM="linux" ;;
esac

# Standalone CMake wrapper inside tools/wamr-cmake
CMAKE_SRC="$REPO_ROOT/tools/wamr-cmake"
BUILD_DIR="${WAMR_DIR}/build"
mkdir -p "$CMAKE_SRC" "$BUILD_DIR"

# Apply TGS WAMR patch (defer start/ctors, host/shared memory import & grow, atomic notify hook)
if [ -f "$PATCH_FILE" ]; then
  if ! grep -q "soie_wamr_atomic_notify_addr" "${WAMR_DIR}/core/iwasm/common/wasm_shared_memory.c" 2>/dev/null || \
     ! grep -q "soie_wamr_atomic_notify_addr" "${WAMR_DIR}/core/iwasm/include/wasm_c_api.h" 2>/dev/null; then
    echo "[wamr] Applying patches/wamr-tgs.patch ..."
    if [ -d "${WAMR_DIR}/.git" ] && command -v git >/dev/null 2>&1; then
      git -C "$WAMR_DIR" checkout -- core/iwasm/common/wasm_c_api.c core/iwasm/common/wasm_memory.c core/iwasm/common/wasm_shared_memory.c core/iwasm/common/wasm_shared_memory.h core/iwasm/interpreter/wasm_runtime.c core/iwasm/interpreter/wasm_loader.c core/iwasm/include/wasm_c_api.h 2>/dev/null || true
      git -C "$WAMR_DIR" apply "$PATCH_FILE" || patch -p1 -d "$WAMR_DIR" < "$PATCH_FILE"
    else
      patch -p1 -d "$WAMR_DIR" < "$PATCH_FILE"
    fi
  fi
fi


GEN_ARGS=""
if command -v ninja >/dev/null 2>&1; then
GEN_ARGS="-G Ninja"
fi

echo "[wamr] Configuring vmlib (platform=${WAMR_PLATFORM}, target=${WAMR_TARGET}) ..."
SIMDE_CACHE="${WAMR_DIR}/.simde-cache"
if [ -d "${BUILD_DIR}/_deps/simde-src" ] && [ ! -d "$SIMDE_CACHE" ]; then
  mv "${BUILD_DIR}/_deps/simde-src" "$SIMDE_CACHE"
fi
rm -rf "$BUILD_DIR"
WAMR_ABS=$(CDPATH= cd -- "$WAMR_DIR" && pwd)
SIMDE_ARGS=""
if [ -d "${WAMR_ABS}/.simde-cache" ]; then
  SIMDE_ARGS="-DFETCHCONTENT_SOURCE_DIR_SIMDE=${WAMR_ABS}/.simde-cache"
fi
COMPAT_CFLAGS=""
if ! printf "#include <sys/timeb.h>\n" | "${CC:-cc}" -fsyntax-only -x c - >/dev/null 2>&1; then
  mkdir -p "${BUILD_DIR}/compat/sys"
  printf "#ifndef _TGS_COMPAT_SYS_TIMEB_H\n#define _TGS_COMPAT_SYS_TIMEB_H\n#include <sys/time.h>\nstruct timeb { time_t time; unsigned short millitm; short timezone; short dstflag; };\n#endif\n" > "${BUILD_DIR}/compat/sys/timeb.h"
  COMPAT_CFLAGS="-isystem ${BUILD_DIR}/compat"
fi
WAMR_SIMD="${WAMR_SIMD:-1}"
WAMR_TAIL_CALL="${WAMR_TAIL_CALL:-1}"
WAMR_SHARED_MEMORY="${WAMR_SHARED_MEMORY:-1}"
WAMR_EXTENDED_CONST_EXPR="${WAMR_EXTENDED_CONST_EXPR:-1}"
WAMR_BRANCH_HINTS="${WAMR_BRANCH_HINTS:-1}"
WAMR_LEGACY_EH="${WAMR_LEGACY_EH:-0}"
if [ "$WAMR_LEGACY_EH" = "1" ]; then
  WAMR_SIMD="0"
fi
# shellcheck disable=SC2086
cmake -S "$CMAKE_SRC" -B "$BUILD_DIR" -DWAMR_ROOT_DIR="$WAMR_ABS" $GEN_ARGS $SIMDE_ARGS \
  -DCMAKE_BUILD_TYPE=Release \
  -DWAMR_BUILD_PLATFORM="$WAMR_PLATFORM" \
  -DWAMR_BUILD_TARGET="$WAMR_TARGET" \
  -DWAMR_BUILD_SIMD="$WAMR_SIMD" \
  -DWAMR_BUILD_TAIL_CALL="$WAMR_TAIL_CALL" \
  -DWAMR_BUILD_SHARED_MEMORY="$WAMR_SHARED_MEMORY" \
  -DWAMR_BUILD_EXTENDED_CONST_EXPR="$WAMR_EXTENDED_CONST_EXPR" \
  -DWAMR_BUILD_BRANCH_HINTS="$WAMR_BRANCH_HINTS" \
  -DWAMR_BUILD_EXCE_HANDLING="$WAMR_LEGACY_EH" \
  ${COMPAT_CFLAGS:+-DCMAKE_C_FLAGS="$COMPAT_CFLAGS"}

echo "[wamr] Building static libvmlib.a ..."
cmake --build "$BUILD_DIR" --target vmlib --parallel

if [ ! -f "$WAMR_LIB" ]; then
echo "[wamr] ERROR: $WAMR_LIB not produced!" >&2
exit 1
fi

ls -lh "$WAMR_LIB"

# Quick link & wasm_c_api smoke test
CC_BIN="${CC:-cc}"
TEST_BIN="${BUILD_DIR}/wamr_smoke"
EXTRA_LIBS=""
for lib in log android-posix-semaphore android-shmem; do
  if printf 'int main(void){return 0;}\n' | "$CC_BIN" -x c - "-l${lib}" -o /dev/null 2>/dev/null; then
    EXTRA_LIBS="$EXTRA_LIBS -l${lib}"
  fi
done
# shellcheck disable=SC2086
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
-x c - -x none "$WAMR_LIB" -lm -lpthread $EXTRA_LIBS -o "$TEST_BIN"
"$TEST_BIN"
rm -f "$TEST_BIN"
