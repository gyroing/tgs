# TGS (`tgs` — Text Graphic Soie) — Complete User & Technical Guide

---

## 1. Overview & Zero-Compositor Architecture

**TGS (`tgs` — Text Graphic Soie)** is a standalone, pure-C99 terminal web browser built on the **Soie 0.2.1** web engine (SliTazOS) and the **liboctant** terminal graphics/text/editor toolkit.

### Zero GUI / Zero Compositor Design
Unlike headless-browser streamers or GUI toolkits, TGS (Text Graphic Soie) requires **no display server, no compositor, and no GUI framework**:
* **No X11 / Xvfb / Wayland / SurfaceFlinger**
* **No GTK / Qt / SDL / OpenGL / Vulkan / Cairo**
* **No Chromium / Electron / Gecko / WebKit**

Every web page is parsed, styled, laid out, and rasterized directly into an in-memory RGBA buffer, then composited onto a unified terminal cell grid (`OctCellGrid`) using **Unicode 16 Octant (`2×4`, default)**, **Braille (`2×4`)**, **Sextant (`2×3` + smooth mosaics/eighths)**, **Quadrant (`2×2` + eighths)**, or **Half-Block (`1×2`)** characters and native terminal text, and emitted via differential ANSI escape sequences (**Cell-Diff** with DEC `?2026` synchronized updates).

### Core Architecture Components
1. **Web Engine (`lib/libsoie.so.0`):** HTML5 tokenizer/treebuilder, CSS3 cascade/selectors/Flexbox (including §9.9.1 intrinsic column sizing with $O(1)$ memoization and safe `<dialog>`/modal centering)/Grid/`@media`/`@font-face`/`calc()`/custom properties/`prefers-color-scheme`, SVG renderer, Canvas 2D, and native HTTP/1.1 + multiplexed HTTP/2 (`shell/h2.c`, RFC 9113 + RFC 7541 HPACK/Huffman over GnuTLS ALPN) networking (`shell/` with GnuTLS, Gzip, Brotli, UA-partitioned disk cache, HTTP Basic Auth, and content blocking).
2. **JavaScript, WebAssembly & Web Audio (`ext/script.so` — QuickJS + WAMR):** ES2023 runtime with live `HTMLCollection` DOM APIs, `Range.prototype.createContextualFragment`, spec-compliant `offsetParent`/`TreeWalker`, Events, Fetch/XHR, Promises, Web Workers (with `MessagePort` transfer & rich `structuredClone`), **single-process `ServiceWorker`** (`navigator.serviceWorker`, `FetchEvent.respondWith`, `clients.claim`, persistent registrations), RFC 6455 `WebSocket`, WebCrypto (`AES-CTR`/`CBC`/`GCM`), persistent cross-worker `IndexedDB` & `Cache API`, cross-tab `BroadcastChannel` & `localStorage` `StorageEvent` sync, multilingual/Persian `Intl` (Jalali calendar, `Asia/Tehran` TZ, Persian collation), `FileReader`, `MutationObserver`, `IntersectionObserver`, `ResizeObserver`, `MediaSource (MSE)`, `Shadow DOM`, **embedded WAMR WebAssembly** (`-O3`, SIMD, bulk/shared memory, WASI preview1 stubs, cached export descriptors) + **`SharedArrayBuffer` / `Atomics` / `COOP`+`COEP`**, native pure-C99 **Web Audio API** (`AudioContext`/`AudioWorklet`), cross-frame `<iframe>` JS + **`window.open()` / `opener.postMessage()` / `window.close()`**, and blocking TUI modals for **`alert()` / `confirm()` / `prompt()`**. Compiles with `-O2 -fno-strict-aliasing -fwrapv`, throttled interrupt checks, and automated `WeakMap/WeakSet` primitive-key guards for ARM64/Clang stability.
3. **Terminal Graphics, Text & Editor (`liboctant/liboctant.a`):**
   * **`NATIVE` text mode:** Crisp native terminal font rendering with paragraph-level RTL/LTR BiDi alignment, preserved inside transformed containers and `background-clip: text` headings, plus razor-sharp terminal carets (`│` / inverse block) in `<input>`, `<textarea>`, and **`contenteditable`** with accurate **RTL/LTR caret placement & click offset** (caret appears on the left after typing Persian/Arabic text).
   * **`OCT-RAST` / `OCT-TTF*` text mode (`--text-mode octant`):** By default (`OCT-RAST`), Soie rasterizes anti-aliased `@font-face` and system TTF/OTF fonts directly onto the full `4×8` px/cell RGBA buffer so text converts smoothly through the active glyph mode (Octant, Braille, Rich Sextant with smooth diagonals/eighths, Rich Quadrant with eighths, or Half-Block) with selection tinting. When an external `--font <path.ttf>` override is given (`OCT-TTF*`, supporting absolute, relative `./...`, `../...`, and `~/...` paths), text routes through the separate `liboctant_text` (`FreeType + HarfBuzz + FriBidi`) sub-pixel canvas engine.
   * **True Reflow & Flicker-Free Output:** Changing font scale (`[` / `]`), zoom (`+` / `-`), or terminal size consolidates into a single `shell_set_viewport()` relayout without clipping. Full paints overwrite every row cleanly (`\x1b[r;1H`, no `\x1b[2J` black boxes), while `SIGWINCH` bounce events self-heal automatically.
   * **Zero-Alloc Video Compositor & Cell-Diff:** Specialized `2×2` integer box filter on `4×8` cells with zero per-frame `malloc`, strict dirty-rect text/focus clipping (zero ghosting), and `oct_grid_render_ansi_diff()` for video frames and pointer updates.
4. **Media & Audio (`ext/media.so` — FFmpeg + PulseAudio/ALSA):** Multi-threaded FFmpeg decoding (`2..4` threads, `FRAME + SLICE`), SIMD-safe `SWS_BILINEAR` scaling across arbitrary zoomed dimensions, dirty-rect video repaints (`repaint == 2` via `shell_dirty()` + `shell_paint_rect()`), MSE streaming (YouTube & modern HTML5 players), direct local media playback (`.webm`, `.mp4`, `.ogg`, `.mp3`, `.wav`), and cross-platform **PulseAudio** (cached latency clock), **ALSA**, or silent (`SOIE_AUDIO=none`) output.
5. **Other Dynamic Extensions:** `ext/webp.so` (WebP decoding), `ext/cookies.so` (persistent + private-tab cookie jars), and `ext/block.so` (host-based ad/tracker blocking).

---

## 1.5. Terminal Fonts & Glyph Modes (`font_octant/`, Braille, Sextant, Quadrant & Half-Block)

By default, TGS renders graphics, video frames, and `OCT-TTF` text with **Unicode 16.0 Octant glyphs (`U+1CD00`–`U+1CDE5` + 26 legacy block/quadrant/sextant characters)**, providing all 256 solid `2×4` sub-pixel block combinations per character cell.

For terminals without a Unicode 16.0 Octant font, TGS includes four built-in fallback glyph modes selectable via **`--glyph <mode>`**, **`TGS_GLYPH`** (or `OCTANT_GLYPH`), or live cycling with **`Alt+Shift+G`** (`Ctrl+G G`):
* **`octant`** *(default, `2×4`)*: Unicode 16.0 Octants — highest solid detail (recommended with one of the fonts below).
* **`braille`** (`2×4`): Unicode Braille Patterns (`U+2800`–`U+28FF`) — works on almost every modern terminal font without extra setup.
* **`sextant`** (`2×3`): Unicode 13.0 Symbols for Legacy Computing (`U+1FB00`–`U+1FB9B`) + Block Elements (`U+2580`–`U+259F`) — solid `2×3` blocks enriched with quadrants, 1/8 horizontal/vertical bars & corners, and smooth mosaic diagonals/triangles.
* **`quadrant`** (`2×2`): Standard Unicode Block Elements (`U+2580`–`U+259F`) — `2×2` quadrants enriched with 1/8–7/8 horizontal (`▁`–`▇`) and vertical (`▏`–`▉`) fractional blocks; works sharply across virtually every terminal font including bitmap/PCF fonts.
* **`halfblock`** (`1×2`): Legacy Block Elements (`▀`/`▄`/`█`) — minimal universal fallback for any terminal, console, or SSH font.

### Recommended Octant Fonts
* **Bundled `font_octant/4x8-octant.ttf` / `4x8-octant.bdf` (Recommended):** Matches TGS's default `4×8` CSS cell grid 1:1 for razor-sharp readability and maximum detail in **Termux** (`~/.termux/font.ttf`), **Linux framebuffer console (`fbterm`)**, **Windows Terminal (WSL)**, and desktop terminals. Supports basic Latin (from `https://hea-www.harvard.edu/~fine/Tech/x11fonts.html`), Persian, and Arabic (designed by Amirhossein Navabi), and is user-extensible via `font_octant/bdf_letters_octant_to_ttf.py`.
* **Bundled `font_octant/u_vga16_octant.ttf` / `u_vga16_octant.bdf`:** Classic larger VGA 16px Octant font for comfortable terminal text size with crisp Octant graphics.
* **Microsoft Cascadia Code (`CascadiaCode-2407.24` or newer):** Available at `https://github.com/microsoft/cascadia-code/releases` — full Unicode coverage with complete Octant glyphs.
* Full setup & font-editing guide: see **[font_octant/README.md](font_octant/README.md)**.

---

## 2. Building & Installation Summary

See **[BUILD.md](BUILD.md)** for full per-platform instructions (Termux, Debian/Ubuntu, WSL/WSL2, Alpine/musl, Fedora, Arch, macOS, FreeBSD).

```sh
# Automatic platform dependency install + build + check:
sh tools/build.sh --install-deps

# Or manual single-command build (auto-fetches/patches QuickJS once into vendor/quickjs):
make
make check
make help    # Show all targets and variables
make info    # Show detected platform, compiler, and optional libraries
```

### `Makefile` Targets Quick Reference
* `make` / `make all` — Build core libraries, `browser/tgs`, CLI tools, and all extensions including `ext/script.so`.
* `make check` — Run `tests/unit`, `tests/test_liboctant`, and offline `tools/tgs-render` smoke test.
* `make package` — Package portable release tarball into `dist/tgs-<version>-<os>-<arch>.tar.gz`.
* `make install` — Install binaries, libraries, headers, and extensions to `$(DESTDIR)$(PREFIX)`.
* `make clean` — Remove compiled build artifacts while keeping `vendor/` (`vendor/quickjs` and `vendor/wamr`) intact.

### `Makefile` Build Variables Quick Reference
* `NO_JS=0|1` — Toggle QuickJS auto-fetch and `ext/script.so` build (`1` for offline no-JS builds).
* `NO_WASM=0|1` — Toggle embedded WAMR WebAssembly runtime inside `ext/script.so` (`0` = enabled with `-O3` + SIMD by default; `1` = disable WASM).
* `NO_TTF=0|1` — Toggle `OCT-TTF` (`FreeType + HarfBuzz + FriBidi`) vs native-only build (auto-detected).
* `AUDIO=pulse|alsa|none` — Select audio backend for `ext/media.so` (auto: `pulse` -> `alsa` -> `none`).
* `HARFBUZZ=0|1` — Toggle HarfBuzz shaping inside `libsoie` (auto-detected).
* `QUICKJS_SRC=<dir>` / `QUICKJS=<prefix>` — Override QuickJS source path or system library prefix.
* `PREFIX=<dir>` / `DESTDIR=<dir>` — Installation prefix (auto-detects Termux, Homebrew, BSD, Linux) and staging root.
* `CC=<cc>` / `AR=<ar>` / `PKG_CONFIG=<pc>` / `CFLAGS=...` / `CPPFLAGS=...` / `LDFLAGS=...` — Toolchain overrides (required flags `-std=c99`, `-fPIC`, `-Ilib`, and `pkg-config`/`libwebp` include paths are preserved automatically via `override`).

---

## 3. Complete Environment Variables Reference

Every environment variable recognized by `tgs`, `libsoie`, `shell`, `liboctant`, and extensions:

### User-Agent, Viewport & Appearance
| Variable | Default | Description |
|---|---|---|
| `SOIE_UA_MODE` | `mobile` | Unified User-Agent mode for HTTP headers and JS `navigator.userAgent`:<br>• `mobile` *(default)*: Mobile Firefox Android (`M`), preserving YouTube compatibility.<br>• `auto`: Desktop Firefox (`AD`) by default; switches automatically to Mobile (`AM`) when effective CSS width `< 300px`; uses `Soie/0.2` (`AS`) on `youtube.com`/`youtu.be` for full ShadyDOM/MSE compatibility.<br>• `desktop`: Desktop Firefox 128 (`D`).<br>• `mobile-strict`: Force Mobile UA on all sites including YouTube.<br>• `soie`: Native `Mozilla/5.0 (X11; Linux) Soie/0.2` (`S`). |
| `SOIE_USER_AGENT` | Unset | Custom User-Agent string (overrides `SOIE_UA_MODE`; displays `C` in status badge). |
| `SOIE_VIEW_CSS_W` | Managed by `tgs` | Effective viewport CSS width in pixels used by `auto` UA mode to detect very narrow viewports (`< 300px`). |
| `SOIE_DARK` | `0` (site default) | `1` / `true`: force `prefers-color-scheme: dark`. `0` / unset: respect the website's own default theme (light unless the site itself is dark). |
| `SOIE_TERM_FIT` | `1` (set by `tgs`) | Keeps `<video>` elements and responsive layouts fitted inside the terminal viewport across zoom and pinch-zoom. |
| `TGS_GLYPH` / `OCTANT_GLYPH` | `octant` | Default glyph rendering mode: `octant` (`2×4`), `braille` (`2×4`), `sextant` (`2×3`), `quadrant` (`2×2`), or `halfblock` (`1×2`). Overridden by `--glyph` and live toggle `Alt+Shift+G`. |
| `COLORTERM` | Terminal env | `truecolor` or `24bit` enables automatic 24-bit TrueColor (`rgb2-fast-24c`). |
| `TERM` | Terminal env | Used for automatic 16/256/24-bit color depth detection. |

### Media, Audio & Network
| Variable | Default | Description |
|---|---|---|
| `SOIE_AUDIO` | Auto | `none`: disable audio output (silent video playback; recommended on WSL if PulseAudio reports shared-memory errors). On PulseAudio/ALSA builds, selects the output device/sink name (e.g. `default`, `hw:0,0`). |
| `SOIE_NO_H2` | `0` (HTTP/2 enabled) | Set to `1` to disable HTTP/2 ALPN negotiation (`h2`) and force HTTP/1.1 over HTTPS. |
| `SOIE_NO_TLS_RESUME` | `0` (TLS resumption enabled) | Set to `1` to disable per-host GnuTLS TLS 1.3/1.2 session ticket caching and resumption. |
| `ALL_PROXY` / `all_proxy` | Unset | Fallback proxy URL for all HTTP, HTTPS, and WebSocket (`ws://`/`wss://`) traffic (`socks5h://`, `socks5://`, `http://`, with optional `user:pass@`). |
| `HTTPS_PROXY` / `https_proxy` | Unset | Proxy URL for `https://` and `wss://` traffic (takes precedence over `ALL_PROXY`; tunnels TLS via HTTP `CONNECT` or SOCKS5). |
| `HTTP_PROXY` / `http_proxy` | Unset | Proxy URL for `http://` and `ws://` traffic (takes precedence over `ALL_PROXY`). |
| `NO_PROXY` / `no_proxy` | Unset | Comma-separated bypass list (`*`, exact host, `.domain` suffix, `host:port`, IPv4/IPv6 literals, and CIDRs such as `192.168.0.0/16`). |
| `SOIE_PROXY` / `SOIE_NO_PROXY` | Unset | TGS-specific proxy / bypass overrides (override `about:settings` and standard proxy env vars; overridden by `--proxy` / `--no-proxy`). Set `SOIE_PROXY=none` to force direct connections. |
| `SOIE_MEDIA_SLOW` | `0` | Artificial `N` ms delay per decoded video frame for testing frame-drop/keep-up behavior. |
| `SOIE_SEARCH` | DuckDuckGo Lite | Search engine URL template containing `%s` used when typing keywords into the address bar (overridden by `about:settings`). |
| `LANG` / `LC_ALL` / `LC_MESSAGES` | System locale | Determines the HTTP `Accept-Language` header. |

### Storage, Extensions, Cookies & Blocking
| Variable | Default | Description |
|---|---|---|
| `SOIE_EXT_DIR` | `./ext` next to binary or `$(PREFIX)/lib/soie/ext` | Custom directory from which dynamic `.so` extensions (`script.so`, `media.so`, `webp.so`, `cookies.so`, `block.so`) are loaded. |
| `SOIE_COOKIES` | `$XDG_DATA_HOME/soie/cookies.txt` | Path to persistent cookie jar. Set to empty string `""` for RAM-only cookies. |
| `SOIE_STORAGE` | `$XDG_DATA_HOME/soie/storage` | Directory for per-origin `localStorage` JSON files. Set to `""` for RAM-only storage. |
| `SOIE_BLOCK` | `$XDG_CONFIG_HOME/soie/block.txt` | Host blocklist file (one hostname per line) for `ext/block.so`. |
| `XDG_CONFIG_HOME` | `~/.config` | Stores `soie/settings`, `soie/bookmarks.tsv`, `soie/history.tsv`, and `soie/block.txt`. |
| `XDG_DATA_HOME` | `~/.local/share` | Stores `soie/cookies.txt` and `soie/storage/`. |
| `XDG_CACHE_HOME` | `~/.cache` | Stores HTTP cache, crash reports (`soie/crash-<PID>.txt`), and slow-task logs (`soie/busy.log`). |
| `XDG_DOWNLOAD_DIR` | `~/Downloads` | Default destination folder for downloaded files (configurable in `about:settings`). |
| `HOME` / `PREFIX` | System env | Used for font discovery (`$PREFIX/share/fonts`, `~/.local/share/fonts`) and default paths. |

### Debugging & Profiling
| Variable | Default | Description |
|---|---|---|
| `SOIE_DEBUG` | Unset | `1`: JS errors, `.so` load errors, and page load summary.<br>`2`: full network/script requests, cache stats, key events, and `busy` timings.<br>`3`: detailed per-frame paint timings. |
| `SOIE_DEBUG_HEAP` | Unset | `1`: logs QuickJS heap stats, object counts, and largest detached DOM wrapper trees every 10 s. |
| `SOIE_DEBUG_JS` | Unset | Path to a JavaScript file executed inside the current page via debug API. |
| `SOIE_DEBUG_JS_START` | Unset | Path to a JavaScript file injected at the start of `<head>` before page scripts run. |
| `SOIE_NO_GDB` | Unset | `1`: skip spawning `gdb` on crash and write only the fast internal `_Unwind_Backtrace`. |
| `OCTANT_DEBUG` | Unset | `1`: print `liboctant` image pipeline debug info. |

---

## 4. Command-Line Parameters (CLI)

### Interactive Browser: `./browser/tgs`
```sh
./browser/tgs [options] [url | local_file.html | local_video.webm]
```

| Flag | Default | Description |
|---|---|---|
| `-h`, `--help` | — | Print CLI usage and shortcut summary. |
| `--ua <mode\|string>` | `mobile` | User-Agent policy: `mobile` (default), `auto`, `desktop`, `mobile-strict`, `soie`, or custom UA string. |
| `--text-mode <m>` | `native` | Text renderer: `native` (terminal font) or `octant` (engine anti-aliased RGBA text `OCT-RAST`, or `liboctant` TTF engine `OCT-TTF*` when `--font` is set). |
| `--mode <spec>` | `auto` (`rgb2-fast-24c`) | Image filter/quantization pipeline: `rgb2-fast-24c`, `rgb2-fast-256c`, `fs-err-16c`, `bayer-lin-16c`, `clahe-stroke-1bit`, `luma-1bit`, `lab-km-24c`, `rgb2-exact-24c`. |
| `--glyph <mode>` | `octant` (or `TGS_GLYPH`) | Glyph mode across images, video, and `OCT-TTF` text: `octant` (`2×4`), `braille` (`2×4`), `sextant` (`2×3`), `quadrant` (`2×2`), or `halfblock` (`1×2`). |
| `--cell <WxH>` | `4x8` | CSS pixels per terminal cell (e.g., `4x8` compact default, `8x16` wider view). |
| `--font <path.ttf>` | Auto | External TTF/OTF override rendered via the separate `liboctant_text` TTF engine (`OCT-TTF*`; supports absolute, relative `./...`, and `~/...` paths directly). |
| `--font-size <px>` / `--size <px>` | `0` (follow CSS) | Force a fixed pixel font size in `OCT-TTF` mode. |
| `--font-scale <mult>` | `1.0` | Font size multiplier in `OCT-TTF` mode (with full layout reflow). |
| `--shape` / `--no-shape` | `--no-shape` | Enable/disable manual pure-C99 Arabic/Persian shaping in `NATIVE` mode (only for legacy terminals without native BiDi). |
| `--dark` / `--light` | Site default (light) | Force dark or light `prefers-color-scheme` (default follows each website's own theme). |
| `--proxy <url>` | Auto (settings/env) | Override proxy URL (`socks5h://host:port`, `socks5://user:pass@host:port`, `http://host:port`, or `none`/`direct` to disable). |
| `--no-proxy <list>` | Auto (settings/env) | Comma-separated hosts/domains/CIDRs that bypass the proxy. |
| `--no-scripts` | Enabled | Disable JavaScript execution completely. |

### Headless ANSI Renderer: `./tools/tgs-render`
Renders a local HTML file to ANSI UTF-8 output (for piping, scripts, or `less -R`):
```sh
./tools/tgs-render [options] <file.html>
```
Supported options: `--cols N` (default `100`), `--rows N` (default `36`; `0` = full document height), `--cell WxH`, `--zoom F`, `--mode <spec>`, `--glyph octant|braille|sextant|quadrant|halfblock`, `--text-mode octant|native`, `--font <path.ttf>`, `--font-size <px>`, `--font-scale <mult>`, `--shape`/`--no-shape`, `--dark`, `-o <file.ans>`.

### Practical Examples
```sh
# Start PulseAudio on Termux
pulseaudio --start 2>/dev/null || true

# Open YouTube (auto mode selects AS / Soie/0.2 for reliable MSE video)
./browser/tgs https://www.youtube.com

# Open local HTML or local video with relative paths
./browser/tgs website/index.html
./browser/tgs tests/media/clip.webm

# Force desktop UA with OCT-TTF font rendering
./browser/tgs --ua desktop --text-mode octant https://en.wikipedia.org

# Silent video with verbose debug log
SOIE_AUDIO=none SOIE_DEBUG=2 ./browser/tgs https://example.com 2> ./soie.log
```

---

## 5. Complete Keyboard Shortcuts & Mouse Reference

Shortcuts are unified in a single command table with **standard browser shortcuts**, **universal TTY-safe fallbacks** (`Ctrl+G <key>` leader + `F1`–`F12`), and **automatic EN/FA/AR/RU keyboard layout normalization** so every command works identically on Linux virtual consoles (`/dev/tty1..6`), SSH, tmux, screen, Termux, macOS, and modern Kitty/CSI-u terminals — even when your OS keyboard is set to Persian, Arabic, or Russian.

> **Universal TTY Leader (`Ctrl+G`):** Press `Ctrl+G` followed by a single key to run any command on any terminal (never captured by TTY flow control, Window Managers, or tmux). Press **`F1`** (or `Ctrl+G ?`, or `?` on a page) anytime to open the interactive **Help & Command Palette** (`Up`/`Down` to browse, `Enter` to run).

### A. Standard Browser Shortcuts + Universal TTY Fallbacks

| Standard Shortcut | Universal TTY Key | Action |
|---|---|---|
| `F1` or `?` (outside inputs) | `Ctrl+G ?` | Open interactive **Help & Command Palette** (`Enter` runs selected command) |
| `Ctrl+L` or `F6` | `Ctrl+G l` | Focus Address Bar (selects current URL) with live **History + Bookmark autocomplete dropdown** (`Up`/`Down` to select, `Enter` to navigate) |
| `Ctrl+Space` or `F2` | `Ctrl+G i` | Cycle built-in IME keyboard layout (`EN` / `FA ISIRI-9147` / `AR` / `RU`) synchronized across Address Bar, Find Bar, and page text inputs |
| `Ctrl+T` | `Ctrl+G t` | Open a new tab (`about:tgs`) |
| `Alt+Shift+N` | `Ctrl+G p` | Open a new **Private Tab** (RAM-only private cookie jar, no history saved) |
| `Ctrl+W` | `Ctrl+G w` | Close the active tab (saved to closed-tab history stack) |
| `Ctrl+Shift+T` or `Alt+U` | `Ctrl+G u` | Reopen the last closed tab (also press `u` inside Tab Switcher; keeps up to 16 closed URLs) |
| `Ctrl+E` or `F4` or click `[1/N]` | `Ctrl+G e` | Toggle floating Tab Switcher (`Up`/`Down`/`1..9`/`Enter` switch, `x` close, `u` reopen closed, `+` new tab, `Esc` dismiss) |
| `Alt+Tab` or `Ctrl+Tab` or `Ctrl+PgDn` | `Ctrl+G ]` | Switch to next tab (syncs URL bar & bookmark button immediately) |
| `Ctrl+Shift+Tab` or `Ctrl+PgUp` | `Ctrl+G [` | Switch to previous tab (`Alt+1..9` or `Ctrl+G 1..9` jump directly to tab) |
| `Ctrl+B` / `Alt+Left` / `Backspace` / `[<]` | `Ctrl+G b` | Navigate Back |
| `Ctrl+N` / `Alt+Right` / `[>]` | `Ctrl+G n` | Navigate Forward |
| `Ctrl+R` / `F5` / `[R]` | `Ctrl+G r` | Reload current page |
| `Ctrl+F` or `/` | `Ctrl+G f` | Open Find Bar (`Enter`: next match, `F3` / `Shift+Enter`: previous match, `Esc`: close) |
| `Ctrl+D` | `Ctrl+G d` | Toggle Downloads Manager (`Up`/`Down` select, `x` cancel active download, `Esc` close) |
| `Ctrl+O` | `Ctrl+G o` | Open Local File using the native TUI File Browser |
| `Ctrl+S` | `Ctrl+G a` | Save Page As (serialized HTML) using the native TUI File Browser |
| `F7` or `Alt+Shift+M` | `Ctrl+G x` | Open Context Menu at pointer or focused element (same as right-click) |
| `Alt+Shift+F` | `Ctrl+G v` | Drop / Upload File Here (fires `dragenter`/`dragover`/`drop` or attaches to `<input type="file">`) |
| `Alt+Shift+B` or click `[Bookmark it]` / `[Bookmarked]` | `Ctrl+G m` | Toggle Bookmark for the current page (top-right button updates between `[Bookmark it]` and `[Bookmarked]`) |
| `Ctrl+K` | `Ctrl+G k` | Open Bookmarks page (`tgs:bookmarks`) |
| `Alt+H` or `Ctrl+H`* | `Ctrl+G h` | Open Browsing History page (`tgs:history`) *(*in legacy TTYs where `Ctrl+H` sends Backspace, use `Alt+H` or `Ctrl+G h`)* |
| `F12` | `Ctrl+G s` | Open built-in Settings page (`about:settings`) |
| `Ctrl+C` | — | Copy selected text to internal clipboard + **system clipboard (OSC 52)** |
| `Ctrl+X` | — | Cut selected text from focused input to clipboard + OSC 52 |
| `Ctrl+V` | — | Paste from internal clipboard (OS paste also works automatically via **Bracketed Paste**) |
| `Ctrl+A` | — | Select all text on the page or in the focused input (`Esc` clears selection) |
| `Tab` / `Shift+Tab` | — | Move keyboard focus across links, buttons, inputs, and `<video>`/`<audio>` elements (drawn with a dashed blue `#38BDF8` perimeter ring and auto-scroll) |
| `Space` / `Enter` | — | On focused `<video>`/`<audio>`: Play/Pause. On focused link, button, `<summary>`, `role="button"`, or focusable widget: activate. Outside focused elements: `Space` pages down |
| `Up`/`Down` · `j`/`k` · `PgUp`/`PgDn` · `Home`/`End` · `g`/`G` | — | Smooth page scrolling (also works with FA/AR/RU physical keys) |
| `+` (or `=`) / `-` / `0` | — | Zoom in / Zoom out (with true layout reflow) / Reset zoom & font scale to `100%` |
| `[` / `]` | — | Decrease / Increase font size with **true layout reflow** (adjusts `OCT-TTF` font scale, or zoom in `NATIVE` mode) |
| `Esc` | — | Dismiss overlays / cancel `Ctrl+G` leader / leave URL or Find bar / clear selection / dispatch `Escape` to page modals & dialogs before blurring focus |
| `Ctrl+Q` or `q` (outside inputs) | `Ctrl+G q` | Quit cleanly and restore terminal state |

### B. Safe Engine & Render Toggles (`Alt+Shift+<Key>` + `F`-key + `Ctrl+G` fallbacks)

| Standard Shortcut | Universal TTY Key | Action |
|---|---|---|
| `Alt+Shift+T` or `F9` | `Ctrl+G T` (or `Ctrl+G y`) | Toggle text rendering mode (`NATIVE` <-> `OCT-TTF`) with full reflow |
| `Alt+Shift+R` or `F8` | `Ctrl+G R` (or `Ctrl+G c`) | Cycle image filter/quantization pipeline (`rgb2-fast-24c`, `256c`, `fs-err-16c`, `1bit`, `lab-km-24c`, ...) |
| `Alt+Shift+G` | `Ctrl+G G` | Cycle glyph rendering mode (`octant` `2×4` -> `braille` `2×4` -> `sextant` `2×3` -> `quadrant` `2×2` -> `halfblock` `1×2`) |
| `Alt+Shift+U` | `Ctrl+G U` | Cycle User-Agent (`mobile` -> `auto` -> `desktop` -> `soie`) and reload |
| `Alt+Shift+D` | `Ctrl+G D` | Toggle Dark / Light theme (`prefers-color-scheme`) across all tabs |
| `Alt+Shift+P` | `Ctrl+G P` | Toggle terminal pinch resize mode (`Pinch-Zoom` <-> `Lock-Width HiDPI`) |
| `Alt+Shift+S` or `F10` | `Ctrl+G S` | Toggle manual Arabic/Persian shaping for legacy terminals without native BiDi |

### C. Mouse & Touch Controls

| Action | Behavior |
|---|---|
| **Hover (Mouse Move)** | Shows link target URL in bottom bar, `[LINK]`/`[TEXT]` cursor state, and subtle cell cursor highlight |
| **Left Click** | Clicks links, buttons, video controls, inputs, `contenteditable` fields (with RTL/LTR click offset), and top-bar buttons (`[<]`, `[>]`, `[R]`, `[1/N]`, Address Bar, `[Bookmark it]`/`[Bookmarked]`) |
| **Click & Drag** | Selects page or input text with live blue selection highlight in both `NATIVE` and `OCT-TTF` modes |
| **Double / Triple Click** | Selects word / selects paragraph |
| **Middle Click** | Opens link under cursor in a background tab |
| **Right Click** | Opens context menu (Open Link/Image in New Tab, Copy Link/Image URL, Copy Selection, Paste, Cut, Back, Forward, Reload, Bookmark Page, Save Debug Dump) |
| **Scroll Wheel** | Smooth burst-coalesced vertical scrolling |


### D. Built-In Native TUI File Browser (Upload, Drag & Drop, Open & Save As)

TGS includes a lightweight, native-font English TUI modal file browser (`browser/file_browser.c`) styled to match the active Dark/Light theme. It is used automatically for:

1. **HTML & React/Vue File Uploads:**
   * Clicking or pressing `Enter`/`Space` on `<input type="file">` opens the File Browser, displays the selected filename next to `Browse…`, and submits binary `multipart/form-data` natively in C99 (works even with `--no-scripts` / `NO_JS=1`).
   * Hidden file inputs triggered by JavaScript (`input.click()` / `input.showPicker()` in React/Vue) open the same C99 File Browser and populate `input.files`, `new FormData(form)`, `FileReader`, and `input`/`change` events.
2. **Drag & Drop Dropzones Without Forms (`Alt+Shift+F` or Context Menu → `Drop / Upload File Here...`):**
   * Hover or focus any dropzone element (e.g., React/Vue `<div onDrop={...}>`) and trigger `Alt+Shift+F` or right-click / `F7` → **Drop / Upload File Here...**. TGS reads the chosen file in C99 and dispatches standard `dragenter` → `dragover` → `drop` events with `DataTransfer.files` (or directly attaches it if the target is an `<input type="file">`).
3. **Downloads, Save Page As (`Ctrl+S`), Save Link As & Save Image As:**
   * Opens the File Browser pre-filled with the **site-suggested filename** (from `Content-Disposition` or URL).
   * You can navigate folders, click or press `Tab` to **Rename** the file, or confirm with `Enter` / `[Save]`.
   * **Duplicate File Warning:** If the target file already exists, a warning bar appears with four actions: **`[O] Overwrite`**, **`[R] Rename`**, **`[A] Auto (<name>-1.<ext>)`**, and **`[Esc] Back`**.

| File Browser Key / Mouse | Action |
|---|---|
| `Up` / `Down` / `PgUp` / `PgDn` / Wheel | Navigate directory entries |
| `Enter` / Double-Click | Enter directory or confirm selected file |
| `Tab` / Click Filename box | Switch focus between File List and Filename/Path input |
| `Backspace` | Go to parent directory (`..`) |
| `~` | Jump to `$HOME` directory |
| `.` or `Ctrl+H` | Toggle hidden dotfiles (`.`) |
| `Esc` / Click outside / `[Cancel]` | Cancel and return to page |

---

## 6. Built-In Pages, Status Badge & Data Files

### Built-In URLs
* `about:tgs` — Redesigned TGS start page with search box, quick links (`Bookmarks`, `History`, `Settings`, `Help`), shortcuts card, and auto dark/light theme (`about:soie` is kept as a compatible alias).
* `about:settings` (`F12` / `Ctrl+G s`) — Persistent preferences (home page, search engine, proxy/no-proxy, scripts toggle, cookie policy, color scheme, default zoom, content blocking, download folder).
* `about:help` / `tgs:help` (`F1` / `Ctrl+G ?`) — Complete shortcuts & TTY leader reference page (plus interactive `F1` Command Palette overlay).
* `tgs:bookmarks` (`Ctrl+K` / `Ctrl+G k`) — Manage saved bookmarks with one-click delete (`[x]`).
* `tgs:history` (`Alt+H` / `Ctrl+G h`) — Last 200 visited URLs with one-click `[Clear]`.
* `about:auth` — Automatic HTTP Basic Auth login form.
* `about:blank` — Blank page.

### Minimal Chrome & Bottom-Right Status Pill
* **Top Chrome (1 single row):** `[<] [>] [R] [1/N] <URL bar> [Bookmark it]` (or `[Bookmarked]` when saved).
* **Bottom-Right Status Pill:** Example: `M 100% NAT 24c` (or `M 100% NAT/BRL 24c` in Braille mode, or `!JS !AV M 100% OCT 16c` if JS or Audio/Video is disabled).
  * **User-Agent:** `M` (`mobile`, default), `AD` (`auto` Desktop), `AM` (`auto` Mobile `<300px`), `AS` (`auto` YouTube `Soie/0.2`), `D` (`desktop`), `S` (`soie`), or `C` (custom).
  * **Zoom, Text & Glyph Mode:** Effective zoom percentage + `NAT` (`NATIVE` terminal font) or `OCT` (rendered graphic text: `OCT-RAST` or `OCT-TTF*` with `--font`), plus `/BRL`, `/SEX`, `/QUA`, or `/HLF` suffix when using Braille, Sextant, Quadrant, or Half-Block glyph modes.
  * **Image Pipeline:** Short active `liboctant` spec (`24c`, `256c`, `16c`, `1bit`, `lab`, etc.).
  * **Warnings:** `!JS` or `!AV` appear only when JavaScript or FFmpeg media is off/unavailable.

### On-Disk Files
* `~/.config/soie/settings` — Settings from `about:settings`
* `~/.config/soie/bookmarks.tsv` — Saved bookmarks (`URL \t Title`)
* `~/.config/soie/history.tsv` — Visit history (`Timestamp \t URL \t Title`)
* `~/.config/soie/block.txt` — Blocked hostnames
* `~/.local/share/soie/cookies.txt` — Persistent cookies
* `~/.local/share/soie/storage/` — Per-origin `localStorage` JSON files
* `~/.cache/soie/crash-<PID>.txt` — Crash reports with full backtrace
* `~/.cache/soie/busy.log` — Slow-task diagnostics

---

## 7. Troubleshooting

1. **Inspect JS errors, network failures, or extension loading:**
   ```sh
   SOIE_DEBUG=2 ./browser/tgs https://example.com 2> ./soie.log
   grep -E "js error|failed|busy|ext load" ./soie.log | head -n 40
   ```
2. **No audio in Termux or headless Linux:**
   ```sh
   pulseaudio --start 2>/dev/null || true
   # Or test silent playback to isolate audio daemon issues:
   SOIE_AUDIO=none ./browser/tgs tests/media/clip.webm
   ```
3. **Broken Persian/Arabic joining on legacy terminals:**
   Toggle `Alt+Shift+S` (`F10`) or start with `--shape`. Keep it **off** on modern BiDi-aware terminals (Termux, Windows Terminal, Kitty, WezTerm).
4. **Inspect the latest crash report:**
   ```sh
   ls -lt ~/.cache/soie/crash-*.txt | head -n 3
   tail -n 45 "$(ls -t ~/.cache/soie/crash-*.txt | head -n 1)"
   ```
5. **WSL / PulseAudio shared-memory (`shm`) warnings or headless playback:**
   ```sh
   SOIE_AUDIO=none ./browser/tgs https://example.com
   # Or build without an audio daemon dependency:
   make AUDIO=none
   ```

---

## 8. License

TGS (Text Graphic Soie) and the bundled `font_octant/` font and build scripts are licensed under **CC BY 4.0 (Creative Commons Attribution 4.0 International)**. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
