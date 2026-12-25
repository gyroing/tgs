# liboctant — Modular Pure-C99 Terminal Graphics, Text & Editor Libraries

Refactored from `octant1bit.c`, `octant_text_engine.c`, and `octant_editor.c` for direct embedding into terminal browsers (such as **tgs — Text Graphic Soie**) without GTK or any GUI toolkit.

## Modules

- `include/octant_common.h` + `src/octant_common.c` (`liboctant_common.a`):
  `OctByteBuf`, multi-glyph Unicode LUTs (**Unicode 16.0 Octants `2×4`**, **Braille `2×4`**, **Unicode 13.0 Sextants `2×3` + Smooth Mosaics**, **Block-Element Quadrants `2×2` + Eighths**, and **Half Blocks `1×2`** via `OctGlyphMode` / `TGS_GLYPH`), UTF-8 utilities, color quantization, and the unified **`OctCellGrid`** terminal compositor (mixes native terminal-font text + cell graphics in one viewport with flicker-free full-row overwrites, Cell-Diff updates, SGR deduplication, and DEC `?2026` synchronized updates).
- `include/octant_img.h` + `src/octant_img.c` (`liboctant_img.a`):
  Pure-C99 PNG/JPEG/BMP decoders, EXIF orientation, RGBA32 alpha-compositing over CSS backgrounds, all 12 image quantization pipelines (`rgb2-fast/exact`, `lab-km`, `fs-err-16c`, `bayer-lin-16c`, `luma-1bit`, `clahe-stroke-1bit`) across all five glyph modes (including enriched `8×8` Quadrant and `8×12` Sextant related-character matchers), plus direct `oct_img_render_*_to_grid()`.
- `include/octant_text.h` + `src/octant_text.c` (`liboctant_text.a`):
  - **Layer A (Zero dependencies):** Native terminal-font cell measurement, word wrapping (`oct_text_wrap_cells`), pure-C99 Persian/Arabic contextual shaping & RTL helper, and `oct_text_draw_native_box()`.
  - **Layer B (`NO_TTF=0`):** Full FreeType + HarfBuzz + FriBidi proportional TTF engine (`oct_load_ui_font()` supports absolute, relative, and `~/...` paths directly, `oct_canvas_init_mode()` for Octant/Braille/Sextant/Quadrant/Half-Block canvases) + `oct_canvas_blit_to_grid()`.
- `include/octant_edit.h` + `src/octant_edit.c` (`liboctant_edit.a`):
  Headless `OctEdDoc` (undo/redo, selection, UTF-8), built-in IME (`EN / FA ISIRI-9147 / AR / RU` + ZWNJ), POSIX raw terminal + CSI-u/SGR mouse decoder, and embeddable `OctEditWidget` (single-line & multi-line) rendering onto `OctCellGrid` or `OctantCanvas`.
- `liboctant.a`: Combined archive for single-flag linking (`-loctant -lm`).

## Build & Test

Zero-dependency build (default — native terminal text + Octant images + native edit):
```sh
make NO_TTF=1 all cli test
```

Full TTF build (adds FreeType + HarfBuzz + FriBidi):
```sh
make NO_TTF=0 all cli test
```
