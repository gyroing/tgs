# Third-Party Notices & Attributions

TGS (**Text Graphic Soie**) and the bundled `font_octant/` assets are released under **CC BY 4.0 (Creative Commons Attribution 4.0 International)** (see [LICENSE](LICENSE)). This project builds upon and credits the following upstream works:

---

## 1. Upstream Soie 0.2.1 Web Engine (`lib/`, `shell/`, `ext/`)

* **Project:** Soie (`https://github.com/slitazos/soie`)
* **Author:** Christophe Lincoln (`pankso@slitaz.org`), SliTaz GNU/Linux
* **License:** BSD-2-Clause

```text
Copyright (C) 2026 SliTaz GNU/Linux - BSD License

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY SLITAZ GNU/LINUX ``AS IS'' AND ANY
EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL SLITAZ GNU/LINUX OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## 2. Base Latin 4×8 Bitmap Glyphs (`font_octant/4x8-octant.bdf` & `.ttf`)

* **Origin:** The basic Latin 4×8 bitmap glyphs are derived from the X11 4×8 pixel font collection documented at:
  `https://hea-www.harvard.edu/~fine/Tech/x11fonts.html`
* **Persian / Arabic Glyphs & Unicode 16.0 Octant Font:** All Persian and Arabic 4×8 glyphs, OpenType shaping tables (`GSUB`/`GPOS`/`GDEF`), the complete 256-glyph Unicode 16.0 Octant mapping, and the Python BDF-to-TTF generator (`font_octant/bdf_letters_octant_to_ttf.py`) were designed and created by **Amirhossein Navabi** under **CC BY 4.0**.

---

## 3. Optional External & Recommended Components

* **QuickJS** (`https://github.com/bellard/quickjs`) — MIT License (automatically fetched into `vendor/quickjs` during `make` unless `NO_JS=1`).
* **Microsoft Cascadia Code** (`https://github.com/microsoft/cascadia-code/releases`, version `2407.24` and later) — SIL Open Font License 1.1 (recommended full-Unicode Octant-capable terminal font alternative).
* **FFmpeg, FreeType, HarfBuzz, FriBidi, GnuTLS, libpng, libjpeg, libwebp, zlib, Brotli, PulseAudio / ALSA** — dynamically linked system libraries under their respective open-source licenses.
