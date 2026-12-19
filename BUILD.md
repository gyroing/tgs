# Multi-Platform Build Guide — TGS (`tgs` — Text Graphic Soie)

TGS (Text Graphic Soie) is designed to compile cleanly with a single `make` command across **Termux (Android)**, **Linux** (Debian/Ubuntu, Alpine/musl, Fedora/RHEL, Arch), **Windows Subsystem for Linux (WSL / WSL2)**, **macOS**, and **FreeBSD** — with zero X11, Wayland, or GTK dependencies.

> **Font Prerequisite:** TGS renders graphics using **Unicode 16.0 Octant** characters. Install one of the bundled fonts — [`font_octant/4x8-octant.ttf`](font_octant/README.md) (4×8 compact, ideal for Termux and `fbterm`) or [`font_octant/u_vga16_octant.ttf`](font_octant/README.md) (larger classic VGA 16px) — or **Microsoft Cascadia Code `2407.24+`** ([releases](https://github.com/microsoft/cascadia-code/releases)) in your terminal for crisp rendering.

You can either use the automatic platform helper:
```sh
sh tools/build.sh --install-deps          # Install dependencies, build, and run tests
sh tools/build.sh --package               # Build, test, and create dist/*.tar.gz
```
or follow the platform-specific instructions below.

---

## 1. Termux (Android ARM64 / ARMv7)

### Install Dependencies
```sh
pkg update
pkg install clang make cmake pkg-config git python \
    freetype harfbuzz fribidi libpng libjpeg-turbo libwebp \
    zlib libbrotli zstd gnutls ffmpeg pulseaudio
```

### Build & Run
```sh
make info
make -j$(nproc)
make check

# Start PulseAudio once per Termux session for video/audio sound
pulseaudio --start 2>/dev/null || true
./browser/tgs https://www.youtube.com
```

### Termux Notes
* `PREFIX` is automatically detected as `/data/data/com.termux/files/usr`.
* `ext/script.so` (QuickJS + WAMR) is automatically cloned into `vendor/quickjs` & `vendor/wamr`, patched for ARM64/Clang WeakMap safety and WASI stubs, and compiled with `-O2 -fno-strict-aliasing -fwrapv` (and WAMR `-O3` + SIMD). If `vendor/` already exists, `git clone` is skipped.
* Termux has native Unicode BiDi & Persian/Arabic shaping; keep `--shape` **off** (default) in `NATIVE` mode.
* Both `NO_TTF=0` (`OCT-TTF`) and `AUDIO=pulse` are enabled automatically.

---

## 2. Linux — Debian / Ubuntu (x86_64 & ARM64)

### Install Dependencies
```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake pkg-config git python3 \
    libfreetype-dev libharfbuzz-dev libfribidi-dev \
    libpng-dev libjpeg-dev libwebp-dev zlib1g-dev libbrotli-dev libzstd-dev libgnutls28-dev \
    libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libavutil-dev \
    libpulse-dev
```
*(To use ALSA instead of PulseAudio on minimal Linux desktops, install `libasound2-dev` and build with `make AUDIO=alsa`.)*

### Build & Test
```sh
make -j$(nproc)
make check
./browser/tgs https://example.com
```

---

## 3. Windows Subsystem for Linux (WSL / WSL2)

TGS (Text Graphic Soie) runs natively inside **WSL2** (Ubuntu, Debian, or Alpine distributions) in **Windows Terminal** with full 24-bit TrueColor, mouse support, OSC 52 clipboard, and WSLg PulseAudio sound.

### Option A: Ubuntu / Debian on WSL2
```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake pkg-config git python3 \
    libfreetype-dev libharfbuzz-dev libfribidi-dev \
    libpng-dev libjpeg-dev libwebp-dev zlib1g-dev libbrotli-dev libzstd-dev libgnutls28-dev \
    libavformat-dev libavcodec-dev libswscale-dev libswresample-dev libavutil-dev \
    libpulse-dev

make -j$(nproc)
make check
```

### Option B: Alpine Linux on WSL2
Follow the [Alpine Linux (musl)](#4-linux--alpine-linux-musl-libc) section below; both `make` and `make check` work identically under WSL Alpine.

### WSL2 Tips
* **Terminal:** Use **Windows Terminal** (24-bit TrueColor `COLORTERM=truecolor`, Unicode 16.0 Octants, SGR mouse, OSC 52 clipboard) with `font_octant/4x8-octant.ttf`, `font_octant/u_vga16_octant.ttf`, or **Cascadia Code `2407.24+`**. No extra Linux font packages need to be installed inside WSL.
* **Audio:** Windows 11 WSL2 with **WSLg** exposes a PulseAudio server automatically (`PULSE_SERVER`). On WSL setups without WSLg audio or if PulseAudio reports shared-memory (`shm`) errors, run with `SOIE_AUDIO=none ./browser/tgs ...` or build with `make AUDIO=none`.
* **Custom TTF Font Override (`--font`):** Supports absolute, relative (`./...`, `../...`), and `~/...` paths directly.

---

## 4. Linux — Alpine Linux (musl libc)

```sh
apk add --no-cache build-base cmake pkgconf git python3 \
    freetype-dev harfbuzz-dev fribidi-dev \
    libpng-dev libjpeg-turbo-dev libwebp-dev zlib-dev brotli-dev zstd-dev gnutls-dev \
    ffmpeg-dev pulseaudio-dev

make -j$(nproc)
make check
```

---

## 5. Linux — Fedora / RHEL / CentOS Stream

```sh
sudo dnf install -y gcc make cmake pkgconf-pkg-config git python3 \
    freetype-devel harfbuzz-devel fribidi-devel \
    libpng-devel libjpeg-turbo-devel libwebp-devel zlib-devel brotli-devel libzstd-devel gnutls-devel \
    pulseaudio-libs-devel

# Optional for video/audio (ext/media.so): enable RPM Fusion or install ffmpeg-free-devel
# sudo dnf install -y ffmpeg-free-devel

make -j$(nproc)
make check
```

---

## 6. Linux — Arch / Manjaro

```sh
sudo pacman -Syu --needed base-devel cmake pkgconf git python \
    freetype2 harfbuzz fribidi libpng libjpeg-turbo libwebp \
    zlib brotli zstd gnutls ffmpeg libpulse

make -j$(nproc)
make check
```

---

## 7. macOS (Apple Silicon & Intel via Homebrew)

```sh
brew install cmake pkg-config freetype harfbuzz fribidi libpng jpeg-turbo webp \
    brotli zstd gnutls ffmpeg pulseaudio

export PKG_CONFIG_PATH="$(brew --prefix)/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
make info
make -j$(sysctl -n hw.ncpu)
make check
```

### macOS Notes
* The `Makefile` automatically detects `Darwin`, sets `PREFIX` to `/opt/homebrew` (Apple Silicon) or `/usr/local` (Intel), uses `-Wl,-install_name,@rpath/libsoie.so.0` and `-Wl,-rpath,@loader_path/../lib`, and resolves `libjpeg`, `libbrotlidec`, and `libzstd` via `pkg-config`.
* `lib/font.c` automatically scans `/System/Library/Fonts`, `/Library/Fonts`, and `~/Library/Fonts`.
* For audio playback on macOS via PulseAudio, run `brew services start pulseaudio` (or pass `SOIE_AUDIO=none` for silent video).

---

## 8. FreeBSD (and BSD Variants)

```sh
sudo pkg install -y gmake cmake pkgconf git python3 \
    freetype2 harfbuzz fribidi png jpeg-turbo webp \
    brotli zstd gnutls ffmpeg pulseaudio

gmake info
gmake -j$(sysctl -n hw.ncpu)
gmake check
```

*(Note: GNU Make (`gmake`) is required because the `Makefile` uses GNU Make conditionals.)*

---

## 9. Minimal, Offline, Headless & SSH Builds

If you want the smallest binary with minimal dependencies (no JavaScript, no FFmpeg, no HarfBuzz/FriBidi):

```sh
# Minimum dependencies: C99 compiler, freetype2, libpng, libjpeg, zlib (+ optional gnutls for HTTPS)
make NO_JS=1 NO_TTF=1 AUDIO=none
make check NO_JS=1 NO_TTF=1 AUDIO=none
```

To build offline **with** JavaScript, place an unpacked QuickJS source tree in `vendor/quickjs` (or pass `QUICKJS_SRC=/path/to/quickjs`) before running `make`.

---

## 10. Complete `Makefile` Reference

### Targets

| Target | Description |
|---|---|
| `make` / `make all` | Build `liboctant.a`, `libsoie.a`, `libsoie.so.0`, `browser/tgs`, `tools/tgs-render`, `tools/soie-render`, all available extensions (`cookies`, `block`, `webp`, `media`), and `ext/script.so` (QuickJS with cross-frame iframe/`postMessage`/`MessagePort` support). |
| `make check` | Build and run `tests/unit`, `tests/test_liboctant`, an offline `tools/tgs-render` smoke test, and `tests/test_platform` (HTTP/2, TLS resumption, SOCKS5/HTTP CONNECT proxy, StorageEvent, Intl/Persian, ServiceWorker). |
| `make package` | Build everything and create a portable tarball `dist/tgs-<version>-<os>-<arch>.tar.gz`. |
| `make install` | Install binaries, libraries, headers, and `.so` extensions into `$(DESTDIR)$(PREFIX)`. |
| `make info` | Print detected platform (`OS`, `arch`, `termux`, `wsl`), compiler, `PREFIX`, and all detected optional features. |
| `make clean` | Remove build artifacts (`*.o`, `*.a`, `*.so`, binaries, `lib/ua-css.c`). **Preserves `vendor/`.** |
| `make help` | Print target and build-variable summary in the terminal. |

### Build Variables

| Variable | Default | Description |
|---|---|---|
| `NO_JS` | `0` | `0`: auto-fetch/patch/build QuickJS (`ext/script.so`). `1`: skip JavaScript completely (C99 HTML forms + multipart uploads still work). |
| `NO_WASM` | `0` | `0`: auto-fetch/build embedded WAMR WebAssembly runtime (`-O3` + SIMD) into `ext/script.so`. `1`: disable WebAssembly. |
| `NO_TTF` | Auto (`0` if `freetype2 + harfbuzz + fribidi` exist) | `0`: enable `OCT-TTF` proportional font rendering. `1`: native terminal text + basic raster only. |
| `AUDIO` | Auto (`pulse` -> `alsa` -> `none`) | Audio backend for `ext/media.so`: `pulse`, `alsa`, or `none`. |
| `HARFBUZZ` | Auto (`1` if `harfbuzz` exists) | Enable HarfBuzz shaping inside `libsoie` (`-DSOIE_HARFBUZZ`). |
| `QUICKJS_SRC` | `vendor/quickjs` (if present) | Path to QuickJS source directory (takes precedence over system library). |
| `QUICKJS` | `$(PREFIX)` | Prefix containing preinstalled `libquickjs.a` or `libquickjs.so`. |
| `PREFIX` | Auto (Termux usr, Homebrew, `/usr/local`, or `/usr`) | Installation prefix and default extension search directory (`$(PREFIX)/lib/soie/ext`). |
| `DESTDIR` | Empty | Staging root directory for package managers (`make install DESTDIR=/tmp/pkg`). |
| `CC` / `AR` / `PKG_CONFIG` | `cc` / `ar` / `pkg-config` | Toolchain overrides (e.g. `CC=clang`). |
| `CFLAGS` / `CPPFLAGS` / `LDFLAGS` | `-O2 -g` / auto / empty | Compiler, preprocessor, and linker flag overrides. Required flags (`-std=c99`, `-fPIC`, `-Ilib`, and `pkg-config`/`libwebp` include paths) are preserved automatically via `override`; QuickJS always compiles with `-O2 -fno-strict-aliasing -fwrapv`. |
| `PKG_TAG` | `<os>-<arch>` (lowercase) | Custom architecture suffix for `make package`. |

---

## 11. Continuous Integration (GitHub Actions)

The repository includes `.github/workflows/build.yml`, which automatically builds and runs `make check` across:
* **Linux & WSL2 (`x86_64`, Ubuntu 24.04, GCC)** — full build + artifact tarball
* **Linux & WSL2 (`arm64`, Ubuntu 24.04 ARM, Clang)** — full ARM64 Clang build (matching Termux's compiler/architecture) + artifact tarball
* **Alpine Linux / WSL Alpine (`musl x86_64`)** — full musl build + artifact tarball
* **Fedora Linux (`x86_64`)** — RPM-ecosystem build + tests
* **Minimal / Offline Linux (`NO_JS=1 NO_TTF=1 AUDIO=none`)** — verifies zero-optional-deps build
* **macOS (`arm64`, Apple Silicon, Homebrew)** — full Darwin build + artifact tarball
