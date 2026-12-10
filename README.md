# TGS — Text Graphic Soie (Pure Terminal Web Browser)

[![Multi-Platform Build & Test](https://github.com/gyroing/tgs/actions/workflows/build.yml/badge.svg)](https://github.com/gyroing/tgs/actions/workflows/build.yml) [![Release](https://img.shields.io/github/v/release/gyroing/tgs)](https://github.com/gyroing/tgs/releases) [![License: CC BY 4.0](https://img.shields.io/badge/License-CC%20BY%204.0-lightgrey.svg)](https://creativecommons.org/licenses/by/4.0/) ![C99](https://img.shields.io/badge/Standard-Pure%20C99-blue.svg)

**TGS (Text Graphic Soie)** is a native, pure-C99 terminal web browser built on the lightweight **Soie 0.2.1** HTML5/CSS3 engine (SliTazOS), directly integrated with **liboctant** (Unicode 16.0 Octant graphics, proportional FreeType/HarfBuzz/FriBidi text, and an embeddable multilingual editor), **QuickJS** (ES2023 JavaScript), and **FFmpeg + PulseAudio/ALSA** (video and audio playback).

> **Zero GUI / Zero Compositor Architecture:** TGS requires **no X11, no Xvfb, no Wayland, no GTK, no Qt, no SDL, no OpenGL, no Cairo, no Chromium, and no WebKit**. Everything—layout, CSS styling, images, SVG, Canvas 2D, forms, and live video frames—is rasterized in memory and rendered directly inside any POSIX terminal (Termux, Linux console/`fbterm`, SSH, `tmux`/`screen`, WSL/WSL2, macOS, FreeBSD) using **Unicode 16.0 Octant (`2×4`)** characters, native terminal fonts, and differential ANSI updates (**Cell-Diff**).

---

## ⚠️ Required: Unicode 16.0 Octant Terminal Font

**TGS requires a terminal font that supports Unicode 16.0 Octant characters (`U+1CD00`–`U+1CDE5` + legacy block/quadrant/sextant characters).** Without an Octant-capable font configured in your terminal, images, video frames, and `OCT-TTF` text will render as missing-glyph boxes (`□`).

### Why Unicode 16.0 Octants?
Introduced in **Unicode 16.0 (2024)**, Octants divide every single monospace character cell into a solid **`2×4` sub-pixel grid** (all 256 possible patterns). This revolutionized terminal graphics by delivering **8 contiguous sub-pixels per cell** — twice the vertical resolution of quadrants and solid/filled unlike sparse Braille dots — using standard UTF-8 over any terminal or SSH connection without Sixel, Kitty, or any graphical compositor.

### Choose Your Octant Font (2 Options)

1. **Bundled `font_octant/4x8-octant.ttf` / `4x8-octant.bdf` *(Recommended for Best Quality & Readability)*:**
   * Included directly in this repository inside **[`font_octant/`](font_octant/README.md)** along with its BDF source and Python TTF generator (`bdf_letters_octant_to_ttf.py`).
   * Its exact **`4×8` pixel cell ratio** matches TGS's default `--cell 4x8` layout 1:1, delivering crisp readability and maximum visual detail in **Termux**, **Linux framebuffer console (`fbterm`)**, **Windows Terminal (WSL)**, and desktop terminals.
   * Currently covers **basic Latin** (adapted from [Harvard X11 4×8 fonts](https://hea-www.harvard.edu/~fine/Tech/x11fonts.html)), **Persian**, and **Arabic** (designed by Amirhossein Navabi), plus all **256 Octants** — and you can easily extend it with new characters using `font_octant/bdf_letters_octant_to_ttf.py`.
   * **Quick install on Termux:**
     ```sh
     cp font_octant/4x8-octant.ttf ~/.termux/font.ttf
     termux-reload-settings
     ```
   * **Quick use on Linux console (`fbterm`):**
     ```sh
     mkdir -p ~/.local/share/fonts && cp font_octant/4x8-octant.ttf ~/.local/share/fonts/ && fc-cache -fv
     fbterm -n "farsi 4x8 ocatnt" -s 8
     ```

2. **Microsoft Cascadia Code (`CascadiaCode-2407.24` or newer) *(Full Unicode Alternative)*:**
   * Download from **[Microsoft Cascadia Code Releases](https://github.com/microsoft/cascadia-code/releases)** (release **`CascadiaCode-2407.24`** or later).
   * Provides complete Unicode coverage alongside full Unicode 16.0 Octant glyphs if you need languages beyond Latin/Persian/Arabic.

See **[font_octant/README.md](font_octant/README.md)** for full installation steps on Termux, `fbterm`, Windows Terminal (WSL), Linux, and macOS, plus a guide to extending the `4×8` font.

---

## Key Features

* **Dual Text Rendering Modes (`Alt+Shift+T` / `F9`):**
  * **`NATIVE` (default):** Crisp text in your terminal's native font with proper RTL/LTR BiDi alignment.
  * **`OCT-TTF`:** Renders pages with the browser's own `@font-face` and system TTF/OTF fonts via `FreeType + HarfBuzz + FriBidi` onto a 1-bit Octant canvas (`FT_LOAD_TARGET_MONO` for sharp small glyphs `<= 11px`).
  * **True Layout Reflow:** Changing font scale (`[` / `]`) or page zoom (`+` / `-` / `0`) recalculates layout and breaks lines cleanly without clipping.
* **Fast Video & Audio Playback (`ext/media.so`):**
  * Multi-threaded FFmpeg decoding (`2..4` threads, `FRAME + SLICE`) with **Media Source Extensions (MSE)** support.
  * Zero-allocation `2×2` integer RGBA-to-Octant dirty-rect compositor (`repaint == 2` repaints only the `<video>` rect) + differential ANSI output (**Cell-Diff**).
  * Cross-platform **PulseAudio** (cached clock latency) or **ALSA**, plus direct playback of local `.webm`/`.mp4`/`.ogg`/`.mp3`/`.wav` files.
* **Embedded JavaScript (`ext/script.so` via QuickJS):**
  * ES2023, DOM, Events, Fetch/XHR, Promises, Web Workers, `MutationObserver`, `IntersectionObserver`, `ResizeObserver`, `MediaSource`, `Shadow DOM`, and `localStorage`.
  * Auto-fetched and patched on first `make` (skipped automatically if `vendor/quickjs` already exists), built with `-O1 -fno-strict-aliasing -fwrapv` and WeakMap safety guards for ARM64/Clang stability.
* **Full Terminal Browser UX Without Clutter:**
  * Multi-tab browsing via a compact clickable `[1/N]` pill + Tab Switcher (`Ctrl+E` / `F4`), plus Private Tabs (`Alt+Shift+N`).
  * Full mouse support: real-time hover URL & `[LINK]`/`[TEXT]` cursor, drag/double/triple-click text selection (mode-aware highlight in both `NATIVE` and `OCT-TTF`), middle-click open in new tab, and right-click context menu.
  * Two-way clipboard (`Ctrl+C`/`X`/`V`/`A`, **OSC 52** system copy, **Bracketed Paste**), `Tab`/`Shift+Tab` focus cycling with a crisp dashed blue `#38BDF8` perimeter ring (`Space`/`Enter` plays/pauses focused `<video>`), Downloads Manager (`Ctrl+D`), persistent Bookmarks (`Ctrl+K`/`Ctrl+S`), persistent History (`Ctrl+H`), built-in Settings (`F12` / `about:settings`), smart User-Agent (`--ua auto`), and built-in multilingual IME (`EN / FA / AR / RU`, `Ctrl+Space` / `F2`).

---

## Quick Start

### One-Command Build (Termux, Linux, WSL, macOS, FreeBSD)

```sh
git clone https://github.com/gyroing/tgs.git tgs
cd tgs

# Option A: Auto-install platform dependencies and build everything
sh tools/build.sh --install-deps

# Option B: If dependencies are already installed, just run make
make
make check
```
*(On **FreeBSD**, use `gmake` instead of `make`. See **[BUILD.md](BUILD.md)** for full per-platform dependency lists and options.)*

### Run

```sh
# Start PulseAudio if needed (required once per Termux session; automatic on WSLg/Linux desktop)
pulseaudio --start 2>/dev/null || true

# Browse the web
./browser/tgs https://www.youtube.com
./browser/tgs https://example.com

# Open local HTML or play local video directly (relative paths supported)
./browser/tgs website/index.html
./browser/tgs tests/media/clip.webm

# Render a local HTML file to ANSI output (headless / pipe-friendly)
./tools/tgs-render --cols 100 --rows 36 website/index.html
```

---

## Essential Shortcuts

| Category | Shortcuts |
|---|---|
| **Navigation & Tabs** | `Ctrl+L` / `F6` Address Bar · `Ctrl+T` New Tab · `Alt+Shift+N` Private Tab · `Ctrl+W` Close Tab · `Ctrl+E` / `F4` / `[1/N]` Tab Switcher · `Ctrl+Tab` Next Tab · `Ctrl+B`/`Ctrl+N` Back/Forward · `Ctrl+R`/`F5` Reload |
| **Tools & Clipboard** | `Ctrl+F` / `/` Find · `Ctrl+D` Downloads · `Ctrl+K` / `Ctrl+S` Bookmarks / Save · `Ctrl+H` History · `F12` Settings · `Ctrl+C`/`X`/`V`/`A` Copy (OSC 52)/Cut/Paste/Select All · `Ctrl+Space`/`F2` IME (`EN/FA/AR/RU`) |
| **Focus & Zoom** | `Tab` / `Shift+Tab` Focus Link/Input/Video (`Space`/`Enter` Click/Play) · `+`/`-`/`0` Zoom (Reflow) · `[`/`]` Font Scale (Reflow) · `Ctrl+Q` / `q` Quit |
| **Render Toggles (Safe)** | `Alt+Shift+T` / `F9` `NATIVE`↔`OCT-TTF` · `Alt+Shift+R` / `F8` Image Spec · `Alt+Shift+U` Cycle User-Agent · `Alt+Shift+D` Dark/Light · `Alt+Shift+P` Pinch Mode · `Alt+Shift+S` / `F10` Dumb-TTY Shaping |

---

## Documentation

* **[font_octant/README.md](font_octant/README.md)** — Unicode 16.0 Octant fonts, installing `4x8-octant.ttf` (Termux, `fbterm`, WSL, desktop) or `CascadiaCode-2407.24`, and building custom fonts with `bdf_letters_octant_to_ttf.py`.
* **[BUILD.md](BUILD.md)** — Multi-platform build instructions (Termux, Debian/Ubuntu, WSL/WSL2, Alpine/musl, Fedora, Arch, macOS Homebrew, FreeBSD, minimal/offline builds, and GitHub Actions CI).
* **[USERGUIDE.md](USERGUIDE.md)** — Full user & technical reference (architecture, every `Makefile` target/variable, every `SOIE_*` environment variable, CLI parameters, complete keyboard/mouse tables, built-in pages, and troubleshooting).
* **[liboctant/README.md](liboctant/README.md)** — Modular pure-C99 Octant graphics, text, and editor library reference.

---

## License & Attribution

**TGS (Text Graphic Soie)** and the bundled **`font_octant/`** font and toolchain are licensed under **[CC BY 4.0 (Creative Commons Attribution 4.0 International)](LICENSE)**.

* Built on upstream **Soie 0.2.1** (Copyright © 2026 SliTaz GNU/Linux / Christophe Lincoln, BSD-2-Clause).
* Base Latin 4×8 bitmap glyphs in `font_octant/` originate from `https://hea-www.harvard.edu/~fine/Tech/x11fonts.html`; Persian & Arabic 4×8 glyphs and Octant assembly designed by **Amirhossein Navabi**.
* See [LICENSE](LICENSE), [AUTHORS](AUTHORS), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for complete notices.
