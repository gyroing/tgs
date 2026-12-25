# TGS — Text Graphic Soie (Pure Terminal Web Browser)

[![Multi-Platform Build & Test](https://github.com/gyroing/tgs/actions/workflows/build.yml/badge.svg)](https://github.com/gyroing/tgs/actions/workflows/build.yml) [![Release](https://img.shields.io/github/v/release/gyroing/tgs)](https://github.com/gyroing/tgs/releases) [![License: CC BY 4.0](https://img.shields.io/badge/License-CC%20BY%204.0-lightgrey.svg)](https://creativecommons.org/licenses/by/4.0/) ![C99](https://img.shields.io/badge/Standard-Pure%20C99-blue.svg)

**TGS (Text Graphic Soie)** is a native, pure-C99 terminal web browser built on the lightweight **Soie 0.2.1** HTML5/CSS3 engine (SliTazOS), directly integrated with **liboctant** (Unicode 16.0 Octant, Braille, Sextant + Smooth Mosaics, Quadrant + Eighths, and Half-Block terminal graphics, proportional FreeType/HarfBuzz/FriBidi text, and an embeddable multilingual editor), **QuickJS** (ES2023 JavaScript), **WAMR** (WebAssembly + SIMD + SharedArrayBuffer), **Web Audio**, and **FFmpeg + PulseAudio/ALSA** (video and audio playback).

> **Zero GUI / Zero Compositor Architecture:** TGS requires **no X11, no Xvfb, no Wayland, no GTK, no Qt, no SDL, no OpenGL, no Cairo, no Chromium, and no WebKit**. Everything—layout, CSS styling, images, SVG, Canvas 2D, forms, and live video frames—is rasterized in memory and rendered directly inside any POSIX terminal (Termux, Linux console/`fbterm`, SSH, `tmux`/`screen`, WSL/WSL2, macOS, FreeBSD) using **Unicode 16.0 Octant (`2×4`, default)**, **Braille (`2×4`)**, **Sextant (`2×3` + smooth mosaics)**, **Quadrant (`2×2` + eighths)**, or **Half-Block (`1×2`)** characters, native terminal fonts, and differential ANSI updates (**Cell-Diff**).

---

## Screenshots (Termux — Click Any Thumbnail to Enlarge)

Captured live inside **Termux** on Android using `font_octant/4x8-octant.ttf` across **TrueColor Octant**, **1-Bit Monochrome**, **Dark/Light themes**, and multiple **Zoom / Reflow** scales. Click any small preview to open the full-resolution screenshot.

<table>
  <tr>
    <td align="center"><a href="docs/screenshots/termux-01.jpg"><img src="docs/screenshots/termux-01.jpg" width="180" alt="TGS Termux Screenshot 01 (Dark, TrueColor Octant)"/></a><br/><sub>#01 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-08.jpg"><img src="docs/screenshots/termux-08.jpg" width="180" alt="TGS Termux Screenshot 08 (Dark, TrueColor Octant)"/></a><br/><sub>#08 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-09.jpg"><img src="docs/screenshots/termux-09.jpg" width="180" alt="TGS Termux Screenshot 09 (Light, 1-Bit / Monochrome)"/></a><br/><sub>#09 · Light · 1-Bit / Monochrome</sub></td>
    <td align="center"><a href="docs/screenshots/termux-12.jpg"><img src="docs/screenshots/termux-12.jpg" width="180" alt="TGS Termux Screenshot 12 (Dark, TrueColor Octant)"/></a><br/><sub>#12 · Dark · TrueColor Octant</sub></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/screenshots/termux-16.jpg"><img src="docs/screenshots/termux-16.jpg" width="180" alt="TGS Termux Screenshot 16 (Dark, 1-Bit / Monochrome)"/></a><br/><sub>#16 · Dark · 1-Bit / Monochrome</sub></td>
    <td align="center"><a href="docs/screenshots/termux-19.jpg"><img src="docs/screenshots/termux-19.jpg" width="180" alt="TGS Termux Screenshot 19 (Light, TrueColor Octant)"/></a><br/><sub>#19 · Light · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-21.jpg"><img src="docs/screenshots/termux-21.jpg" width="180" alt="TGS Termux Screenshot 21 (Light, TrueColor Octant)"/></a><br/><sub>#21 · Light · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-22.jpg"><img src="docs/screenshots/termux-22.jpg" width="180" alt="TGS Termux Screenshot 22 (Light, TrueColor Octant)"/></a><br/><sub>#22 · Light · TrueColor Octant</sub></td>
  </tr>
</table>

<details>
<summary><strong>View all 23 screenshots (additional render modes, 1-bit presets & zoom levels)</strong></summary>

<table>
  <tr>
    <td align="center"><a href="docs/screenshots/termux-02.jpg"><img src="docs/screenshots/termux-02.jpg" width="170" alt="TGS Termux Screenshot 02 (Dark, TrueColor Octant)"/></a><br/><sub>#02 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-03.jpg"><img src="docs/screenshots/termux-03.jpg" width="170" alt="TGS Termux Screenshot 03 (Dark, TrueColor Octant)"/></a><br/><sub>#03 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-04.jpg"><img src="docs/screenshots/termux-04.jpg" width="170" alt="TGS Termux Screenshot 04 (Dark, 1-Bit / Monochrome)"/></a><br/><sub>#04 · Dark · 1-Bit / Monochrome</sub></td>
    <td align="center"><a href="docs/screenshots/termux-05.jpg"><img src="docs/screenshots/termux-05.jpg" width="170" alt="TGS Termux Screenshot 05 (Dark, TrueColor Octant)"/></a><br/><sub>#05 · Dark · TrueColor Octant</sub></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/screenshots/termux-06.jpg"><img src="docs/screenshots/termux-06.jpg" width="170" alt="TGS Termux Screenshot 06 (Dark, TrueColor Octant)"/></a><br/><sub>#06 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-07.jpg"><img src="docs/screenshots/termux-07.jpg" width="170" alt="TGS Termux Screenshot 07 (Dark, TrueColor Octant)"/></a><br/><sub>#07 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-10.jpg"><img src="docs/screenshots/termux-10.jpg" width="170" alt="TGS Termux Screenshot 10 (Light, 1-Bit / Monochrome)"/></a><br/><sub>#10 · Light · 1-Bit / Monochrome</sub></td>
    <td align="center"><a href="docs/screenshots/termux-11.jpg"><img src="docs/screenshots/termux-11.jpg" width="170" alt="TGS Termux Screenshot 11 (Dark, TrueColor Octant)"/></a><br/><sub>#11 · Dark · TrueColor Octant</sub></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/screenshots/termux-13.jpg"><img src="docs/screenshots/termux-13.jpg" width="170" alt="TGS Termux Screenshot 13 (Dark, TrueColor Octant)"/></a><br/><sub>#13 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-14.jpg"><img src="docs/screenshots/termux-14.jpg" width="170" alt="TGS Termux Screenshot 14 (Dark, TrueColor Octant)"/></a><br/><sub>#14 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-15.jpg"><img src="docs/screenshots/termux-15.jpg" width="170" alt="TGS Termux Screenshot 15 (Dark, TrueColor Octant)"/></a><br/><sub>#15 · Dark · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-17.jpg"><img src="docs/screenshots/termux-17.jpg" width="170" alt="TGS Termux Screenshot 17 (Dark, 1-Bit / Monochrome)"/></a><br/><sub>#17 · Dark · 1-Bit / Monochrome</sub></td>
  </tr>
  <tr>
    <td align="center"><a href="docs/screenshots/termux-18.jpg"><img src="docs/screenshots/termux-18.jpg" width="170" alt="TGS Termux Screenshot 18 (Dark, 1-Bit / Monochrome)"/></a><br/><sub>#18 · Dark · 1-Bit / Monochrome</sub></td>
    <td align="center"><a href="docs/screenshots/termux-20.jpg"><img src="docs/screenshots/termux-20.jpg" width="170" alt="TGS Termux Screenshot 20 (Light, TrueColor Octant)"/></a><br/><sub>#20 · Light · TrueColor Octant</sub></td>
    <td align="center"><a href="docs/screenshots/termux-23.jpg"><img src="docs/screenshots/termux-23.jpg" width="170" alt="TGS Termux Screenshot 23 (Light, TrueColor Octant)"/></a><br/><sub>#23 · Light · TrueColor Octant</sub></td>
  </tr>
</table>

</details>

---

## Terminal Font & Glyph Modes (Octant, Braille, Sextant, Quadrant & Half-Block)

By default, TGS renders graphics, video frames, and `OCT-TTF` text using **Unicode 16.0 Octants (`2×4`)**, which provide the sharpest solid sub-pixel detail when paired with an Octant-capable terminal font (`U+1CD00`–`U+1CDE5`).

**Don't have a Unicode 16.0 Octant font installed yet?** TGS also includes built-in **Braille (`2×4`)**, **Sextant (`2×3` + Smooth Mosaics & Eighths)**, **Quadrant (`2×2` + Fractional Eighths)**, and **Half-Block (`1×2`)** glyph modes that work out of the box on standard terminals (including PCF/bitmap fonts) — switch anytime via `--glyph <mode>`, the `TGS_GLYPH` environment variable, or live inside the browser with **`Alt+Shift+G`** (`Ctrl+G G`):

| Glyph Mode (`--glyph` / `TGS_GLYPH`) | Cell Grid | Unicode Block | Status Pill | Best For |
| :--- | :---: | :--- | :---: | :--- |
| **`octant`** *(default)* | `2×4` (8 solid sub-pixels) | Unicode 16.0 Octants (`U+1CD00`–`U+1CDE5`) | `NAT` / `OCT` | Maximum solid detail (with an Octant font below) |
| **`braille`** (`brl`) | `2×4` (8 dots) | Braille Patterns (`U+2800`–`U+28FF`) | `/BRL` | High resolution on almost any existing terminal font |
| **`sextant`** (`sex`, `2x3`) | `2×3` + `8×12` rich shapes | Legacy Computing (`U+1FB00`–`U+1FB9B`) + Block Elements (`U+2580`–`U+259F`) | `/SEX` | Crisp solid blocks, thin 1/8 borders & smooth diagonals on Unicode 13.0 terminals |
| **`quadrant`** (`quad`, `qua`, `2x2`) | `2×2` + `1/8` H/V blocks | Standard Block Elements (`U+2580`–`U+259F`: quadrants + `▁..▇`, `▏..▉`) | `/QUA` | High-quality solid blocks & sharp edges on virtually any font (including PCF/console) |
| **`halfblock`** (`half`, `1x2`) | `1×2` (2 solid sub-pixels) | Legacy Block Elements (`▀` `▄` `█`) | `/HLF` | Minimal universal fallback on every terminal, SSH, or console |

### Why Unicode 16.0 Octants?
Introduced in **Unicode 16.0 (2024)**, Octants divide every single monospace character cell into a solid **`2×4` sub-pixel grid** (all 256 possible patterns). This delivers **8 contiguous sub-pixels per cell** — twice the vertical resolution of quadrants and solid/filled unlike sparse Braille dots — using standard UTF-8 over any terminal or SSH connection without Sixel, Kitty, or any graphical compositor.

### Choose Your Octant Font (3 Options — Recommended for Best Quality)

1. **Bundled `font_octant/4x8-octant.ttf` / `4x8-octant.bdf` *(Recommended for Compact Terminals & 1:1 `4×8` Detail)*:**
   * Included directly in this repository inside **[`font_octant/`](font_octant/README.md)** along with its BDF source and Python TTF generators (`build_octant_ttf.py`, `bdf_letters_octant_to_ttf.py`).
   * Its exact **`4×8` pixel cell ratio** matches TGS's default `--cell 4x8` layout 1:1, delivering crisp readability and maximum visual detail in **Termux**, **Linux framebuffer console (`fbterm`)**, **Windows Terminal (WSL)**, and desktop terminals.
   * Currently covers **basic Latin** (adapted from [Harvard X11 4×8 fonts](https://hea-www.harvard.edu/~fine/Tech/x11fonts.html)), **Persian**, and **Arabic** (designed by Amirhossein Navabi), plus all **256 Octants** — and you can easily extend it with new characters using the included Python builders.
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

2. **Bundled `font_octant/u_vga16_octant.ttf` / `u_vga16_octant.bdf` *(Classic Larger VGA 16px Octant Font)*:**
   * Also bundled inside **[`font_octant/`](font_octant/README.md)** (generated via `font_octant/build_octant_ttf.py`) with full Unicode 16.0 Octant glyphs on a larger, classic VGA 16px bitmap grid — ideal if you want larger terminal text while keeping crisp Octant graphics.
   * **Quick install on Termux:**
     ```sh
     cp font_octant/u_vga16_octant.ttf ~/.termux/font.ttf
     termux-reload-settings
     ```

3. **Microsoft Cascadia Code (`CascadiaCode-2407.24` or newer) *(Full Unicode Alternative)*:**
   * Download from **[Microsoft Cascadia Code Releases](https://github.com/microsoft/cascadia-code/releases)** (release **`CascadiaCode-2407.24`** or later).
   * Provides complete Unicode coverage alongside full Unicode 16.0 Octant glyphs if you need languages beyond Latin/Persian/Arabic.

See **[font_octant/README.md](font_octant/README.md)** for full installation steps on Termux, `fbterm`, Windows Terminal (WSL), Linux, and macOS, plus a guide to extending the `4×8` font.

---

## Key Features

* **Dual Text Rendering Modes (`Alt+Shift+T` / `F9`):**
  * **`NATIVE` (default):** Crisp text in your terminal's native font with paragraph-level RTL/LTR BiDi alignment, preserved even inside transformed containers and `background-clip: text` headings.
  * **`OCT-RAST` / `OCT-TTF*` (`--text-mode octant`):** By default (`OCT-RAST`), Soie rasterizes anti-aliased `@font-face` and system fonts directly onto the full `4×8` px/cell RGBA buffer so text inherits full anti-aliasing, shadows/gradients, and the active glyph mode (including Octant, Rich Sextant smooth diagonals/eighths, and Rich Quadrant eighths). Passing an external `--font <path.ttf>` override (`OCT-TTF*`, supporting absolute, relative `./...`, and `~/...` paths) routes text through the separate `liboctant_text` FreeType+HarfBuzz+FriBidi engine onto the sub-pixel canvas.
  * **True Layout Reflow & Flicker-Free Rendering:** Changing font scale (`[` / `]`), zoom (`+` / `-` / `0`), or terminal size recalculates layout without clipping; full paints overwrite every row cleanly (`\x1b[r;1H`, no `\x1b[2J` black flashes) and default to each website's own color scheme (toggle dark mode anytime with `--dark`, `SOIE_DARK=1`, `Alt+Shift+D`, or `F12`).
* **Fast Video & Audio Playback (`ext/media.so`):**
  * Multi-threaded FFmpeg decoding (`2..4` threads, `FRAME + SLICE`) with **Media Source Extensions (MSE)** and SIMD-safe `SWS_BILINEAR` scaling across arbitrary zoom levels.
  * Zero-allocation `2×2` integer RGBA-to-Octant dirty-rect compositor (`repaint == 2` repaints only the `<video>` rect with strict text/focus clipping for zero ghosting) + differential ANSI output (**Cell-Diff**).
  * Cross-platform **PulseAudio** (cached clock latency), **ALSA**, or silent mode (`SOIE_AUDIO=none`), plus direct playback of local `.webm`/`.mp4`/`.ogg`/`.mp3`/`.wav` files *(open media & MSE; encrypted Widevine/EME DRM streams are not supported)*.
* **Embedded JavaScript (`ext/script.so` via QuickJS), WebAssembly (`WAMR`) & Web Audio:**
  * ES2023, live `HTMLCollection` DOM APIs, `Range.prototype.createContextualFragment`, spec-compliant `offsetParent` & `TreeWalker`, Events, Fetch/XHR, Promises, Web Workers (with cross-thread `MessagePort` transfer & rich `structuredClone`), **single-process `ServiceWorker`** (`navigator.serviceWorker`, `install`/`activate`/`fetch`/`message` lifecycle, `FetchEvent.respondWith`, `clients.claim`, persisted registrations), **full RFC 6455 `WebSocket` (`ws://` & `wss://` over GnuTLS in Pages & Web Workers)** with text/binary (`ArrayBuffer`/`Blob`) framing, fragmentation reassembly, automatic Ping/Pong, cookies, `Origin`, subprotocols & `CloseEvent`, **WebCrypto `AES-CTR` / `AES-CBC` / `AES-GCM`** (`encrypt`/`decrypt`/`generateKey`), **persistent cross-worker `IndexedDB`** (stores, key ranges, cursors & indexes), **persistent `Cache API`** (`caches`/`CacheStorage`/`Cache`), **`BroadcastChannel`**, full **`FileReader`** (`readAsDataURL`/`ArrayBuffer`/`Text` + `on*` handlers), `MutationObserver`, `IntersectionObserver`, `ResizeObserver`, `MediaSource`, `Shadow DOM`, **`localStorage` with live cross-tab `StorageEvent` syncing**, and **multilingual `Intl`** (Persian/Solar Hijri Jalali calendar, `Asia/Tehran` TZ, `arabext`/`arab` digits, Persian collation).
  * **WebAssembly (`WAMR`) & `SharedArrayBuffer` / `WebAudio`:** Embedded **WAMR** (`-O3` + SIMD + bulk/shared memory + WASI preview1 stubs + cached export descriptors) for `WebAssembly.compile`/`instantiate`/`instantiateStreaming`/`Memory`/`Table`/`Global` in Pages & Workers, **`SharedArrayBuffer` + `Atomics` + `crossOriginIsolated`** (`COOP`/`COEP`) for multithreaded WASM apps (e.g., ONNX/TTS), and a native pure-C99 **Web Audio API** (`AudioContext`, `AudioBufferSourceNode`, `GainNode`, `ScriptProcessorNode`, `AudioWorklet`) streaming directly to PulseAudio/ALSA.
  * **Full Cross-Frame `<iframe>` Engine & OAuth Popups (`window.open`):** JavaScript execution inside nested iframes (up to depth 3, max 32 frames), automatic DOM discovery of hidden/`0x0`/off-screen iframes (enabling modern auth widgets and reCAPTCHA Enterprise), `load` events on parent `<iframe>`, cached `WindowProxy` (`contentWindow`, `parent`, `top`, `frames`, `length`, `name`, `referrer`, `ancestorOrigins`) with cross-origin `SecurityError` guards, two-way `postMessage()` with `targetOrigin` validation & pre-load queuing, `MessageChannel`/`MessagePort` transfer across isolated QuickJS runtimes, same-origin `about:blank`/empty/`javascript:` iframes (`contentDocument`, `document.open/write/close`, inline script execution), plus real cross-tab **`window.open()`**, **`window.opener.postMessage()`**, and **`window.close()`**.
  * 4 MB main / 1 MB worker QuickJS stack (auto-capped to the OS thread stack), `-O2 -fno-strict-aliasing -fwrapv` with throttled interrupt checks, and adaptive JS tick pacing for heavy modern web apps (GitHub, Hugging Face, YouTube, Telegram Web, Spotify login).
* **Full Terminal Browser UX Without Clutter:**
  * Minimal 1-row top chrome bar (`[<] [>] [R] [1/N] <wide URL bar> [Bookmark it]/[Bookmarked]`), compact bottom-right status pill (`M 100% NAT 24c`), and redesigned **`about:tgs`** start page (dark/light aware, search box, quick links, shortcuts card; `about:soie` kept as alias).
  * Multi-tab browsing up to 16 tabs via `[1/N]` / Tab Switcher (`Ctrl+E` / `F4`), **`Alt+Tab`** / `Ctrl+Tab` / `Alt+1..9` switching, **Reopen Closed Tab** (`Ctrl+Shift+T` / `Alt+U`), Private Tabs (`Alt+Shift+N`), and **URL bar History + Bookmark autocomplete dropdown** (`Ctrl+L`).
  * **Native TUI Modal JS Dialogs & Rich RTL/LTR Editing:** Full TUI modal dialogs for **`alert()`**, **`confirm()`**, and **`prompt()`**; crisp terminal caret (`│` / inverse block), selection highlight, mouse click offset, and `Up`/`Down`/`Home`/`End` navigation in `<input>`, `<textarea>`, and **`contenteditable`** with direction-aware **RTL/LTR caret placement** (caret sits on the left of Persian/Arabic text in both native BiDi terminals and `--shape` mode).
  * Full mouse support: real-time hover URL & `[LINK]`/`[TEXT]` cursor, drag/double/triple-click text selection (mode-aware highlight in both `NATIVE` and `OCT-TTF`), middle-click open in new tab, and right-click context menu.
  * **Built-in Native TUI File Browser (Upload, Drag & Drop, Open & Save As):** Modal English native-font file picker matching TGS's Dark/Light theme for `<input type="file">` (pure-C99 `multipart/form-data` + QuickJS `input.files` / `FormData` / `FileReader` for React & Vue hidden pickers), **Drop / Upload File Here** (`Alt+Shift+F` or Context Menu for JS drag-and-drop dropzones), **Open Local File** (`Ctrl+O`), and **Save As / Downloads** (`Ctrl+S`, Save Link/Image As, or web downloads) with the **site-suggested filename**, inline **Rename**, and **duplicate-file warning** (`[O] Overwrite` / `[R] Rename` / `[A] Auto-name`).
  * Two-way clipboard (`Ctrl+C`/`X`/`V`/`A`, **OSC 52** system copy, **Bracketed Paste**), keyboard-accessible Context Menu (`F7` / `Alt+Shift+M` or right-click), `Tab`/`Shift+Tab` focus cycling with a crisp dashed blue `#38BDF8` perimeter ring (`Space`/`Enter` plays/pauses focused `<video>`), Downloads Manager (`Ctrl+D`), persistent Bookmarks (`Ctrl+K` / `Alt+Shift+B` / `[Bookmark it]`), persistent History (`Ctrl+H`), built-in Settings (`F12` / `about:settings`, automatically loaded from `~/.config/soie/settings` at startup), Mobile-first default User-Agent (`--ua mobile`, switchable via `Alt+Shift+U`), and built-in multilingual IME (`EN / FA / AR / RU`, `Ctrl+Space` / `F2`).

---

## What TGS Adds Over Upstream Soie (`0.2.1`)

TGS preserves the core `soie` HTML/CSS engine while extending the shell, QuickJS runtime, DOM platform, and frontend with full terminal rendering and modern web-app capabilities:

| Category | Feature | Upstream `soie 0.2.1` | `tgs` |
| :--- | :--- | :--- | :--- |
| **Iframes & Cross-Frame JS** | JS execution in iframes (up to 32 frames, depth 3) | Static paint only (no JS in iframes) | Full JS execution + `load` event on parent `<iframe>` |
| **Iframes & Cross-Frame JS** | Hidden / `0x0` / off-screen iframe discovery (e.g., reCAPTCHA Enterprise) | Only loaded when painted in viewport | Auto-discovered from DOM (`frames_discover`) & cleaned up on detach |
| **Iframes & Cross-Frame JS** | `contentWindow`, `parent`, `top`, `frames`, `length`, `name`, `referrer`, `ancestorOrigins` | `contentWindow` returns `null` | Cached `WindowProxy` with cross-origin `SecurityError` guards |
| **Iframes & Cross-Frame JS** | Cross-frame `postMessage()` & `MessageChannel` / `MessagePort` transfer | Same-window only | Two-way across isolated QuickJS runtimes, `targetOrigin` check & pre-load queue |
| **Iframes & Popups** | Blank / `about:blank` / `javascript:` same-origin iframes | Not supported | Real `contentDocument` / `contentWindow`, `document.open/write/close`, inline script execution |
| **Iframes & Popups** | OAuth / popup windows (`window.open` / `opener.postMessage` / `close`) | Opens URL with no opener link | Cross-tab `window.open()` with live `window.opener.postMessage()` & `window.close()` |
| **WebAssembly & Audio** | `WebAssembly` (`WAMR`) + SIMD + WASI stubs | Not supported | Embedded WAMR (`-O3`, SIMD, bulk/shared memory, WASI preview1, cached exports) in Pages & Workers |
| **WebAssembly & Audio** | `SharedArrayBuffer`, `Atomics` & `crossOriginIsolated` | Not supported | Full `COOP`/`COEP` header handling + `SharedArrayBuffer` / `Atomics` for multithreaded WASM |
| **WebAssembly & Audio** | Web Audio API (`AudioContext` / `AudioWorklet`) | Not supported | Pure-C99 PCM playback (`ext/script/webaudio.c`) with buffer reuse over PulseAudio/ALSA |
| **Web Platform & QuickJS** | Real `WebSocket` (`ws://` & `wss://`, RFC 6455) | Not supported (`ReferenceError`) | Full C99 + GnuTLS client (`shell/ws.c`) in Pages & Web Workers: framing, masking, fragmentation, Ping/Pong, text & binary (`ArrayBuffer`/`Blob`), cookies, `Origin`, subprotocols & `CloseEvent` |
| **Web Platform & QuickJS** | Live `HTMLCollection` & `Range.createContextualFragment` | Static arrays / missing fragment API | Generation-synced live `Proxy` collections + spec `Range.prototype.createContextualFragment` |
| **Web Platform & QuickJS** | WebCrypto AES ciphers (`crypto.subtle`) | Digest, HMAC & PBKDF2 only (no ciphers) | Pure-C99 FIPS-197 `AES-128/192/256` (`AES-CTR`, `AES-CBC`, `AES-GCM`) `encrypt`/`decrypt` & `generateKey` in Pages & Workers |
| **Web Platform & QuickJS** | `IndexedDB` (`IDBFactory`, stores, cursors, indexes) | Not supported | Persistent on-disk & cross-worker `IDBDatabase`, `IDBObjectStore`, `IDBTransaction`, `IDBKeyRange`, cursors & indexes (`pstore`) |
| **Web Platform & QuickJS** | `Cache API`, `BroadcastChannel` & `StorageEvent` | Not supported | Persistent `caches` (`CacheStorage`/`Cache`), cross-tab `BroadcastChannel`, and live cross-tab `localStorage` `StorageEvent` sync |
| **Web Platform & QuickJS** | Single-process `ServiceWorker` & multilingual `Intl` | Not supported / English-only `Intl` | Full `navigator.serviceWorker` lifecycle, `FetchEvent.respondWith`, persistent registrations, plus Persian/Jalali `Intl` calendar & collation |
| **Web Platform & QuickJS** | Worker `MessagePort` transfer & rich `structuredClone` | Basic serialization | Full `MessagePort` transfer across Pages/Iframes/Workers + `DataView`, `RegExp`, `Map`, `Set`, `Error`/`DOMException` wire codec |
| **Web Platform & QuickJS** | DOM layout, traversal & `FileReader` | Partial | Spec-compliant `offsetParent`, `TreeWalker`, `File`/`FormData`, and `FileReader` (`readAsDataURL`/`ArrayBuffer`/`Text` + `on*` handlers) |
| **Web Platform & QuickJS** | Standard JS modal dialogs (`alert` / `confirm` / `prompt`) | `alert` text-only; no `confirm`/`prompt` | Full blocking TUI modal dialogs (`[OK]` / `[Cancel]` / input box) pausing JS deadline |
| **Web Platform & QuickJS** | Heavy SPA performance & ARM64 safety | Smaller fixed stack | `-O2` QuickJS, throttled interrupt checks, 4 MB/1 MB stack (OS-capped), ARM64 WeakMap patch & adaptive tick pacing |
| **SVG & Rendering Engine** | SVG `<clipPath>` & `clip-path="url(#...)"` | HTML boxes only (ignored on SVG elements) | Full SVG `<clipPath>` support (`userSpaceOnUse` & `objectBoundingBox`, `transform`, `clip-rule`, premultiplied compositing) |
| **SVG & Rendering Engine** | SVG `<image>`, `%` lengths & standalone `<style>` | Not supported | `<image>` rendering (`data:` SVG/PNG/JPEG/WebP & doc images), `%` lengths on SVG shapes, standalone `<style>` cascade & flexible inline `style=""` parsing |
| **SVG & Rendering Engine** | Paint pipeline, overflow & text-sink occlusion | Fixed viewport box clipping | CSS Overflow 3 `<html>`/`<body>` viewport propagation, identity-transform fast bypass, and `text_sink` transform/occluder integration |
| **File Upload & Drop** | `<input type="file">` & `multipart/form-data` form submission | Not supported | Full C99 multipart upload + QuickJS `input.files` / `FormData` / `FileReader` (`pick_file`/`read_file`) |
| **File Upload & Drop** | Drag-and-drop file upload (`Alt+Shift+F` / context menu) | Not supported | `DataTransfer`, `DragEvent`, `ClipboardEvent` + `shell_drop_file()` (works with React/Vue dropzones) |
| **File Upload & Drop** | Built-in TUI File Browser (`browser/file_browser.c`) | OS/GTK dialog only | Native-font terminal modal for Open (`Ctrl+O`), Upload, Drop, and Save As (`Ctrl+S`) with rename & overwrite prompts |
| **Terminal Renderer (`liboctant`)** | Zero-GUI pure POSIX TTY frontend | GTK / X11 / Wayland fronts | Zero compositor deps, differential ANSI (**Cell-Diff**), and flicker-free row-by-row painting |
| **Terminal Renderer (`liboctant`)** | Dual text modes (`Alt+Shift+T` / `F9`) | Raster only | `NATIVE` (terminal font, cell-aligned, zero clip) & `OCT-RAST` / `OCT-TTF*` (engine anti-aliased RGBA text + separate `--font` TTF override engine) |
| **Terminal Renderer (`liboctant`)** | Multi-glyph rendering modes (`Alt+Shift+G` / `--glyph`) | N/A | `octant` (`2×4`, default), `braille` (`2×4`), `sextant` (`2×3` + smooth mosaics/eighths), `quadrant` (`2×2` + eighths), and `halfblock` (`1×2`) across images, video, and `OCT-TTF` text (`TGS_GLYPH` env var supported) |
| **Terminal Renderer (`liboctant`)** | Image quantization presets (`Alt+Shift+R` / `F8`) | N/A | `rgb2-fast-24c`, `rgb2-fast-256c`, `fs-err-16c`, `clahe-stroke-1bit`, `luma-1bit`, `lab-km-24c`, `auto` |
| **Terminal Renderer (`liboctant`)** | Video fast path & Media Source Extensions | Basic GUI blit | Multi-threaded FFmpeg + zero-alloc `2×2` dirty-rect video compositor + PulseAudio/ALSA/`none` |
| **Terminal Renderer (`liboctant`)** | Terminal viewport fit & Pinch-Zoom (`Alt+Shift+P`) | Fixed window zoom | `SOIE_TERM_FIT` overflow CSS, Pinch-Zoom / Lock-Width mode, and live `resize` events |
| **Terminal Renderer (`liboctant`)** | Non-reentrant iframe text overlay | N/A | Separate-pass `shell_collect_iframe_texts()` (skips `0x0` hidden frames) |
| **Fonts, BiDi & IME** | Bundled Unicode 16.0 Octant fonts | None | `4x8-octant` & `u_vga16_octant` (`.ttf` / `.bdf`) + Python font builders |
| **Fonts, BiDi & IME** | Persian / Arabic shaping & BiDi | Basic | HarfBuzz + FriBidi in `OCT-TTF` + pure-C99 dumb-TTY shaping (`--shape` / `F10`) |
| **Fonts, BiDi & IME** | Built-in multilingual IME | None | `EN / FA / AR / RU` switcher (`Ctrl+Space` / `F2`) in Address & Find bars |
| **Fonts, BiDi & IME** | RTL / LTR caret & `contenteditable` editing | LTR `<input>`/`<textarea>` only; no `contenteditable` caret | Crisp terminal caret (`│` / inverse), selection, click offset & `Up`/`Down`/`Home`/`End` in `contenteditable` + `<input>`/`<textarea>` with accurate RTL caret placement (native BiDi & `--shape`) |
| **Browser UX & Settings** | Tabs, Reopen Closed Tab, URL Autocomplete & Bookmarks | Basic GUI front (`about:soie`) | 16 tabs (`Ctrl+T`/`Alt+Tab`/`Alt+1..9`), Reopen Closed (`Ctrl+Shift+T`/`Alt+U`), Private tabs (`Alt+Shift+N`), URL bar History+Bookmark autocomplete, `[Bookmark it]`/`[Bookmarked]` button, redesigned `about:tgs` start page |
| **Browser UX & Settings** | Minimal Chrome, Startup Settings & GTK-free Dark Mode | GUI/GTK detection | 1-row top chrome + compact bottom status pill (`M 100% NAT 24c`), autoloads `~/.config/soie/settings` (`F12` / `about:settings`), `SOIE_DARK` & live toggle (`Alt+Shift+D`) |
| **Browser UX & Settings** | Smart hit-testing & keyboard navigation | Basic pointer click | `hit_smart()` click tolerance, `<label>`/overlay input focus fallback, and `Tab`/`Shift+Tab` focus ring |
| **Browser UX & Settings** | Terminal mouse, clipboard & context menu | GUI toolkit | Hover URL/cursor, drag/2x/3x-click selection highlight, OSC 52 copy, Bracketed Paste, right-click/`F7` menu |
| **Network & Compatibility** | Pure-C99 HTTP/2 (`h2`) multiplexed client & DNS TTL cache | HTTP/1.1 only; no DNS cache | Zero-extra-dependency RFC 9113 + RFC 7541 HPACK/Huffman multiplexed HTTP/2 over GnuTLS ALPN (`SOIE_NO_H2=1` to force HTTP/1.1), single-flight per-origin handshake coalescing, `TCP_NODELAY`, and in-process 60s DNS TTL cache |
| **Network & Compatibility** | GnuTLS TLS Session Resumption & optional `zstd` | Full handshake every reconnect; gzip/br only | Per-host TLS 1.3 post-handshake & TLS 1.2 session ticket cache (isolated from private tabs; `SOIE_NO_TLS_RESUME=1` to disable) + auto-detected `Content-Encoding: zstd` (`libzstd`) |
| **Network & Compatibility** | Native Proxy (SOCKS5 & HTTP CONNECT) | Not supported | Pure-C99 SOCKS5 (RFC 1928/1929, remote DNS `socks5h://`, auth) & HTTP CONNECT/forward proxy for HTTP/1.1, HTTP/2, and WebSockets (`ALL_PROXY`, `HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY`, `--proxy`, `about:settings`) |
| **Network & Compatibility** | Dynamic User-Agent switching (`--ua` / `Alt+Shift+U`) | Static `Soie/0.2` | `mobile` (default), `auto` (desktop, mobile if `<300px`, `Soie/0.2` on YouTube), `desktop`, `mobile-strict`, `soie`, or custom string |

> **Tip for reCAPTCHA & Cross-Site Logins:** Open Settings with **`F12`** (or `about:settings`) and set **Cookies** to **`All`** so third-party authentication and reCAPTCHA frames (`google.com` / `recaptcha.net`) can store their cookies.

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

# Browse the web (default Unicode 16.0 Octant 2x4 mode)
./browser/tgs https://www.youtube.com
./browser/tgs https://example.com

# Or run on any terminal without an Octant font using Braille, Sextant, Quadrant, or Half-Block
./browser/tgs --glyph braille https://example.com
./browser/tgs --glyph sextant https://example.com
./browser/tgs --glyph quadrant https://example.com
./browser/tgs --glyph halfblock https://example.com

# Open local HTML or play local video directly (relative paths supported)
./browser/tgs website/index.html
./browser/tgs tests/media/clip.webm

# Render a local HTML file to ANSI output (headless / pipe-friendly)
./tools/tgs-render --cols 100 --rows 36 website/index.html
./tools/tgs-render --cols 100 --rows 36 --glyph braille website/index.html
```

---

## Essential Shortcuts

> **100% Universal (Linux TTY, SSH, tmux, Termux & EN/FA/AR/RU layouts):** Press **`F1`** (or `?`) anytime for the interactive **Help & Command Palette**, or use the **`Ctrl+G <key>`** universal TTY leader (never captured by Window Managers, tmux, or legacy TTYs). All page/leader/overlay shortcuts automatically recognize Persian, Arabic, and Russian keyboard layouts.

| Category | Standard Shortcuts | Universal TTY (`Ctrl+G`) |
|---|---|---|
| **Help & Palette** | `F1` / `?` Interactive Help & Command Palette (`about:help`) | `Ctrl+G ?` |
| **Navigation & Tabs** | `Ctrl+L` / `F6` Address Bar · `Ctrl+T` New Tab · `Alt+Shift+N` Private · `Ctrl+W` Close · `Ctrl+Shift+T` / `Alt+U` Reopen · `Ctrl+Tab` / `Alt+Tab` Next · `Alt+1..9` Jump · `Ctrl+E` / `F4` Tabs · `Ctrl+B`/`Ctrl+N` Back/Fwd · `Ctrl+R`/`F5` Reload | `Ctrl+G` + `l`/`t`/`p`/`w`/`u`/`]`/`[`/`1..9`/`e`/`b`/`n`/`r` |
| **Files, Upload & Save** | `Ctrl+O` Open File · `Ctrl+S` Save Page As · `Alt+Shift+F` Drop / Upload File · `F7` / `Alt+Shift+M` / Right-Click Context Menu | `Ctrl+G` + `o`/`a`/`v`/`x` |
| **Tools & Clipboard** | `Ctrl+F` / `/` Find · `Ctrl+D` Downloads · `Ctrl+K` Bookmarks · `Alt+Shift+B` Toggle Bookmark · `Alt+H` / `Ctrl+H`* History · `F12` Settings · `Ctrl+C`/`X`/`V`/`A` Clipboard · `Ctrl+Space`/`F2` IME (`EN/FA/AR/RU`) | `Ctrl+G` + `f`/`d`/`k`/`m`/`h`/`s`/`i` |
| **Focus & Zoom** | `Tab` / `Shift+Tab` Focus (`Space`/`Enter` Activate) · `+`/`-`/`0` Zoom · `[`/`]` Font Scale · `Ctrl+Q` / `q` Quit | `Ctrl+G q` (Quit) |
| **Render Toggles** | `Alt+Shift+T` / `F9` `NATIVE`↔`OCT` · `Alt+Shift+R` / `F8` Image Spec · `Alt+Shift+G` Glyph Mode (`OCT`/`BRL`/`SEX`/`QUA`/`HLF`) · `Alt+Shift+U` User-Agent · `Alt+Shift+D` Dark/Light · `Alt+Shift+P` Pinch Mode · `Alt+Shift+S` / `F10` Dumb-TTY Shaping | `Ctrl+G` + `T`/`R`/`G`/`U`/`D`/`P`/`S` |

---

## Documentation

* **[font_octant/README.md](font_octant/README.md)** — Unicode 16.0 Octant fonts, installing `4x8-octant.ttf`, `u_vga16_octant.ttf` (Termux, `fbterm`, WSL, desktop), or `CascadiaCode-2407.24`, and building custom fonts with `build_octant_ttf.py` / `bdf_letters_octant_to_ttf.py`.
* **[BUILD.md](BUILD.md)** — Multi-platform build instructions (Termux, Debian/Ubuntu, WSL/WSL2, Alpine/musl, Fedora, Arch, macOS Homebrew, FreeBSD, minimal/offline builds, and GitHub Actions CI).
* **[USERGUIDE.md](USERGUIDE.md)** — Full user & technical reference (architecture, every `Makefile` target/variable, every `SOIE_*` environment variable, CLI parameters, complete keyboard/mouse tables, built-in pages, and troubleshooting).
* **[liboctant/README.md](liboctant/README.md)** — Modular pure-C99 Octant graphics, text, and editor library reference.

---

## License & Attribution

**TGS (Text Graphic Soie)** and the bundled **`font_octant/`** font and toolchain are licensed under **[CC BY 4.0 (Creative Commons Attribution 4.0 International)](LICENSE)**.

* Built on upstream **Soie 0.2.1** (Copyright © 2026 SliTaz GNU/Linux / Christophe Lincoln, BSD-2-Clause).
* Base Latin 4×8 bitmap glyphs in `font_octant/` originate from `https://hea-www.harvard.edu/~fine/Tech/x11fonts.html`; Persian & Arabic 4×8 glyphs and Octant assembly designed by **Amirhossein Navabi**.
* See [LICENSE](LICENSE), [AUTHORS](AUTHORS), and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for complete notices.
