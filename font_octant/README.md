# `font_octant` — Unicode 16.0 Octant 4×8 Font & BDF-to-TTF Builder

**License:** CC BY 4.0 (Creative Commons Attribution 4.0 International)

---

## 1. What Are Unicode 16.0 Octants (and Why Does TGS Need Them)?

Introduced in **Unicode 16.0 (September 2024)** in the *Symbols for Legacy Computing Supplement* block (`U+1CD00`–`U+1CDE5`, combined with 26 existing block/quadrant/sextant codepoints such as `U+2580`–`U+259F` and `U+1FB82`–`U+1FBE7`), **Octants** divide every single monospace terminal character cell into a **`2×4` solid sub-pixel grid** (8 sub-pixels per cell, covering all $2^8 = 256$ possible bit patterns).

### Why Octants Are a Breakthrough for Terminal Graphics
* **8 solid sub-pixels per cell:** Twice the vertical resolution of Unicode Quadrants (`2×2`) and higher density than Sextants (`2×3`), without the visual gaps and low fill-ratio of Braille dots (`U+2800`–`U+28FF`).
* **Pure UTF-8, Zero Protocols:** Works over plain SSH, `tmux`, `screen`, Linux framebuffer console (`fbterm`), Termux, WSL, and desktop terminals — no Sixel, Kitty graphics protocol, X11, or Wayland compositor required.
* **Crisp Text + Rich Graphics Together:** Because every cell carries both a foreground and a background TrueColor RGB value, **TGS (Text Graphic Soie)** renders images, CSS graphics, live video frames, and `OCT-TTF` text directly inside standard terminal cells.

> **Important:** Because Octants were standardized in **September 2024**, older terminal fonts do not contain them yet. **TGS requires a terminal font with Unicode 16.0 Octant coverage** — otherwise images, video frames, and Octant text will appear as missing-glyph tofu boxes (`□`).

---

## 2. Two Ready-to-Use Octant Fonts for TGS

### Option A: Bundled `4x8-octant.ttf` / `4x8-octant.bdf` (Included Here — Recommended for Best Density)
* **Files:** `font_octant/4x8-octant.ttf` (TrueType with OpenType `GSUB`/`GPOS`/`GDEF` shaping) and `font_octant/4x8-octant.bdf` (591 glyphs, `4×8` pixel bitmap source).
* **Why `4×8` is ideal for TGS:** Its exact `4×8` pixel cell geometry matches TGS's default `--cell 4x8` layout 1:1. Even at tiny sizes on mobile screens (Termux) or raw Linux framebuffers (`fbterm`), every pixel stays razor-sharp, readable, and fits far more page content and video detail onto the screen.
* **Current Glyph Coverage:**
  * Basic **Latin (ASCII)** + common punctuation (derived from `https://hea-www.harvard.edu/~fine/Tech/x11fonts.html`)
  * Full **Persian & Arabic** alphabet, numerals, diacritics, contextual presentation forms (`isol`, `init`, `medi`, `fina`), and `Lam-Alef` ligatures (designed and created by **Amirhossein Navabi**)
  * All **256 Unicode 16.0 Octant** block characters (`2×4` sub-pixel patterns)
* **Extensible:** You can easily add Cyrillic, Greek, extended Latin, or custom symbols by editing `4x8-octant.bdf` and rebuilding with `bdf_letters_octant_to_ttf.py` (see Section 4).

### Option B: Microsoft Cascadia Code (`CascadiaCode-2407.24` or Newer) — Full Unicode Coverage
* **Download:** `https://github.com/microsoft/cascadia-code/releases` (release **`CascadiaCode-2407.24`** or later)
* **Why use Cascadia Code:** Microsoft added full Unicode 16.0 Octant support starting in `2407.24`. If you browse websites in languages beyond Latin/Persian/Arabic (e.g. Cyrillic, Greek, European accented scripts, math symbols) or want a smooth vector programming font on desktop/WSL, **Cascadia Code / Cascadia Mono** works out of the box with TGS.

---

## 3. Installing & Using `4x8-octant.ttf` in Your Terminal

### Termux (Android)
```sh
cp font_octant/4x8-octant.ttf ~/.termux/font.ttf
termux-reload-settings
```
*(Pinch-zoom Termux to adjust how many columns/rows fit on your phone screen; TGS automatically adapts.)*

### Linux Framebuffer Console (`fbterm` — No X11/Wayland)
Install `fbterm` (`sudo apt install fbterm`), register the font via fontconfig, and launch `fbterm` with `4x8-octant.ttf`:
```sh
mkdir -p ~/.local/share/fonts
cp font_octant/4x8-octant.ttf ~/.local/share/fonts/
fc-cache -fv

# Launch framebuffer terminal at native 8px pixel height (or 16px for 2x crisp integer scaling)
fbterm -n "farsi 4x8 ocatnt" -s 8
# Inside fbterm:
./browser/tgs https://example.com
```
*(You can also convert `4x8-octant.bdf` to PCF with `bdftopcf` for legacy X11 bitmap setups.)*

### Linux Desktop Terminals (Kitty, WezTerm, Alacritty, Foot, Konsole, GNOME Terminal)
```sh
mkdir -p ~/.local/share/fonts
cp font_octant/4x8-octant.ttf ~/.local/share/fonts/
fc-cache -fv
```
Then select **`farsi 4x8 ocatnt`** (or **Cascadia Mono** `2407.24+`) in your terminal profile settings.

### Windows Terminal (for WSL / WSL2)
1. Double-click `font_octant/4x8-octant.ttf` in Windows Explorer and click **Install** (or install **Cascadia Mono** from `CascadiaCode-2407.24`).
2. Open **Windows Terminal → Settings → Your WSL Profile → Appearance → Font face** and select **`farsi 4x8 ocatnt`** (or **Cascadia Mono**).

### macOS
1. Double-click `font_octant/4x8-octant.ttf` and click **Install Font** in Font Book.
2. Select **`farsi 4x8 ocatnt`** (or **Cascadia Mono**) in iTerm2, Kitty, WezTerm, or Terminal.app.

---

## 4. Extending & Rebuilding the Font (`bdf_letters_octant_to_ttf.py`)

`bdf_letters_octant_to_ttf.py` lets anyone edit or extend the `4×8` bitmap glyphs and automatically generate both a complete `.bdf` and an OpenType `.ttf` font with all 256 Unicode 16.0 Octants.

### Prerequisites
```sh
pip install fonttools
```

### How It Works
1. Reads any input `4×8` letters `.bdf` file (such as `4x8-octant.bdf`).
2. Automatically generates and merges all **256 Unicode 16.0 Octant glyphs** (`U+1CD00`–`U+1CDE5` plus the 26 legacy block/quadrant/sextant exceptions like `U+2580`, `U+2588`, `U+1FB82`, `U+1CEA8`), filling each `4×8` cell with exact `2×2` pixel blocks per octant dot.
3. Traces exact pixel-grid vector contours (`pixels_to_contours`) with `PIXEL = 100` font units (`400` advance width, `600` ascent, `-200` descent).
4. Builds OpenType tables automatically:
   * **`GSUB`:** Arabic/Persian contextual shaping (`isol`, `init`, `medi`, `fina`) and `Lam-Alef` ligatures (`rlig`, `liga`).
   * **`GPOS` & `GDEF`:** Mark-to-base (`mark`) and mark-to-mark (`mkmk`) diacritic positioning.
   * **`OS/2`, `post` (`isFixedPitch=True`), `cmap`:** Monospace terminal compatibility flags.

### Usage
```sh
python3 font_octant/bdf_letters_octant_to_ttf.py font_octant/4x8-octant.bdf \
    --out-bdf custom_4x8_octant.bdf \
    --out-ttf custom_4x8_octant.ttf \
    --name "My Custom 4x8 Octant"
```

### Script Options
| Option | Default | Description |
|---|---|---|
| `letters_bdf` | *(required)* | Input BDF file containing letter glyphs (octants are generated/refreshed automatically). |
| `--out-bdf <path>` | `full_octant_4x8.bdf` | Output complete BDF file (letters + 256 octants). |
| `--out-ttf <path>` | `full_octant_4x8.ttf` | Output TrueType font file (`.ttf`). |
| `--name <family>` | `"Farsi Pixel"` | Font family name embedded in the TTF `name` table. |
| `--random-name` | Off | Appends a random 3-digit suffix (useful to bypass font caches while iterating). |
| `--no-patch-isol` | Off | Skip auto-filling missing Arabic contextual forms from base/isolated glyphs. |
| `--mark-gap <units>` | `100` | Vertical gap in font units (`100` = 1 pixel) between base glyphs and diacritic marks. |

### Adding Your Own Glyphs to `4x8-octant.bdf`
Each glyph in `4x8-octant.bdf` is a `4×8` bitmap where each row is 1 hex byte whose upper 4 bits (`8, 4, 2, 1`) represent the 4 horizontal pixels (`0xF0` = `1111`, `0xA0` = `1010`, `0x40` = `0100`):
```text
STARTCHAR U+0041
ENCODING 65
SWIDTH 1000 0
DWIDTH 4 0
BBX 4 8 0 0
BITMAP
40
A0
A0
E0
A0
A0
00
00
ENDCHAR
```
Add any new `STARTCHAR ... ENDCHAR` block with its decimal Unicode `ENCODING`, then re-run `bdf_letters_octant_to_ttf.py` to produce your updated `.ttf`.

---

## 5. Attribution & License

* **Base Latin 4×8 glyphs:** Adapted from `https://hea-www.harvard.edu/~fine/Tech/x11fonts.html`
* **Persian & Arabic 4×8 glyphs, Unicode 16.0 Octant mapping & Python builder:** Designed and created by **Amirhossein Navabi**
* **License:** **CC BY 4.0 (Creative Commons Attribution 4.0 International)** — see [../LICENSE](../LICENSE).
