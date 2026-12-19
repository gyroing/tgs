#!/bin/sh
# Universal cross-platform build helper for TGS (Text Graphic Soie).
# Supports: Termux (Android), WSL / WSL2, Debian/Ubuntu, Fedora/RHEL, Arch,
#           Alpine (musl), macOS (Homebrew), and FreeBSD.
#
# Usage:
#   sh tools/build.sh                   # Build + run make check
#   sh tools/build.sh --install-deps    # Install platform dependencies first, then build
#   sh tools/build.sh --package         # Build + check + create portable tarball in dist/
#   sh tools/build.sh --offline         # Build with NO_JS=1 (no network fetch)
set -e

INSTALL_DEPS=0
DO_PACKAGE=0
EXTRA_MAKE=""

for arg in "$@"; do
    case "$arg" in
        --install-deps) INSTALL_DEPS=1 ;;
        --package)      DO_PACKAGE=1 ;;
        --offline)      EXTRA_MAKE="$EXTRA_MAKE NO_JS=1" ;;
        -h|--help)
            echo "Usage: sh tools/build.sh [--install-deps] [--package] [--offline]"
            exit 0
            ;;
        *)
            EXTRA_MAKE="$EXTRA_MAKE $arg"
            ;;
    esac
done

detect_platform() {
    if [ -d "/data/data/com.termux/files/usr" ]; then
        echo "termux"
    elif [ "$(uname -s)" = "Darwin" ]; then
        echo "macos"
    elif [ "$(uname -s)" = "FreeBSD" ]; then
        echo "freebsd"
    elif [ -f "/etc/alpine-release" ]; then
        echo "alpine"
    elif command -v apt-get >/dev/null 2>&1; then
        if [ -n "${WSL_DISTRO_NAME:-}" ] || [ -f "/proc/sys/fs/binfmt_misc/WSLInterop" ]; then
            echo "wsl-debian"
        else
            echo "debian"
        fi
    elif command -v dnf >/dev/null 2>&1; then
        echo "fedora"
    elif command -v pacman >/dev/null 2>&1; then
        echo "arch"
    else
        echo "posix"
    fi
}

PLAT="$(detect_platform)"
echo "[tgs] Detected platform: $PLAT ($(uname -s) $(uname -m))"

if [ "$INSTALL_DEPS" = "1" ]; then
    SUDO=""
    if [ "$(id -u)" -ne 0 ] && command -v sudo >/dev/null 2>&1; then
        SUDO="sudo"
    fi
    case "$PLAT" in
        termux)
            pkg update -y
            pkg install -y clang make cmake pkg-config git python \
                freetype harfbuzz fribidi libpng libjpeg-turbo libwebp \
                zlib libbrotli zstd gnutls ffmpeg pulseaudio
            ;;
        debian|wsl-debian)
            $SUDO apt-get update
            $SUDO apt-get install -y build-essential cmake pkg-config git python3 \
                libfreetype-dev libharfbuzz-dev libfribidi-dev \
                libpng-dev libjpeg-dev libwebp-dev zlib1g-dev libbrotli-dev libzstd-dev libgnutls28-dev \
                libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libavutil-dev \
                libpulse-dev
            ;;
        alpine)
            $SUDO apk add --no-cache build-base cmake pkgconf git python3 \
                freetype-dev harfbuzz-dev fribidi-dev \
                libpng-dev libjpeg-turbo-dev libwebp-dev zlib-dev brotli-dev zstd-dev gnutls-dev \
                ffmpeg-dev pulseaudio-dev
            ;;
        fedora)
            $SUDO dnf install -y gcc make cmake pkgconf-pkg-config git python3 \
                freetype-devel harfbuzz-devel fribidi-devel \
                libpng-devel libjpeg-turbo-devel libwebp-devel zlib-devel brotli-devel libzstd-devel gnutls-devel \
                pulseaudio-libs-devel
            echo "[tgs] Note: for FFmpeg on Fedora, enable RPM Fusion and install ffmpeg-free-devel or ffmpeg-devel."
            ;;
        arch)
            $SUDO pacman -Syu --noconfirm --needed base-devel cmake pkgconf git python \
                freetype2 harfbuzz fribidi libpng libjpeg-turbo libwebp \
                zlib brotli zstd gnutls ffmpeg libpulse
            ;;
        macos)
            brew install cmake pkg-config freetype harfbuzz fribidi libpng jpeg-turbo webp \
                brotli zstd gnutls ffmpeg pulseaudio
            ;;
        freebsd)
            $SUDO pkg install -y gmake cmake pkgconf git python3 \
                freetype2 harfbuzz fribidi png jpeg-turbo webp \
                brotli zstd gnutls ffmpeg pulseaudio
            ;;
        *)
            echo "[tgs] Unknown package manager; please install dependencies listed in BUILD.md." >&2
            ;;
    esac
fi

MAKE_BIN="make"
if [ "$PLAT" = "freebsd" ] && command -v gmake >/dev/null 2>&1; then
    MAKE_BIN="gmake"
fi

# Parallel jobs
JOBS=2
if command -v nproc >/dev/null 2>&1; then
    JOBS="$(nproc)"
elif command -v sysctl >/dev/null 2>&1; then
    JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 2)"
fi

$MAKE_BIN info $EXTRA_MAKE
$MAKE_BIN -j"$JOBS" $EXTRA_MAKE
$MAKE_BIN check $EXTRA_MAKE

if [ "$DO_PACKAGE" = "1" ]; then
    $MAKE_BIN package $EXTRA_MAKE
fi

echo "[tgs] Build complete! Run: ./browser/tgs https://example.com"
