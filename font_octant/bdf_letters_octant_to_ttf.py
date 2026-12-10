#!/usr/bin/env python3
"""
Build a complete 4x8 BDF font (letters + all 256 Unicode 16.0 Octant glyphs
with the 26 legacy block/quadrant/sextant exceptions) and compile it directly
into a TrueType (.ttf) font with OpenType Arabic/Persian shaping (GSUB/GPOS/GDEF).

License: CC BY 4.0 (Creative Commons Attribution 4.0 International)

Usage:
  python3 bdf_letters_octant_to_ttf.py letters.bdf \
      --out-bdf 4x8-octant.bdf --out-ttf 4x8-octant.ttf --name "farsi 4x8 ocatnt"
"""
import argparse
import os
import random
import sys
import unicodedata

try:
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
except ImportError:
    print("Error: fonttools is not installed. Run: pip install fonttools")
    sys.exit(1)

PIXEL = 100
OCTANT_START = 0x1CD00
OCTANT_END = 0x1CDE5
MARKS = (
    list(range(0x0610, 0x061B))
    + list(range(0x064B, 0x0660))
    + [0x0670]
    + list(range(0x06D6, 0x06DD))
)

SPECIAL = {
    0x00: 0x0020,
    0x01: 0x1CEA8,
    0x02: 0x1CEAB,
    0x03: 0x1FB82,
    0x05: 0x2598,
    0x0A: 0x259D,
    0x0F: 0x2580,
    0x14: 0x1FBE6,
    0x28: 0x1FBE7,
    0x3F: 0x1FB85,
    0x40: 0x1CEA3,
    0x50: 0x2596,
    0x55: 0x258C,
    0x5A: 0x259E,
    0x5F: 0x259B,
    0x80: 0x1CEA0,
    0xA0: 0x2597,
    0xA5: 0x259A,
    0xAA: 0x2590,
    0xAF: 0x259C,
    0xC0: 0x2582,
    0xF0: 0x2584,
    0xF5: 0x2599,
    0xFA: 0x259F,
    0xFC: 0x2586,
    0xFF: 0x2588,
}


def build_octant_table():
    special_keys = sorted(SPECIAL.keys())
    table = {}
    for mask in range(256):
        if mask in SPECIAL:
            table[mask] = SPECIAL[mask]
        else:
            skipped = sum(1 for k in special_keys if k < mask)
            table[mask] = OCTANT_START + (mask - skipped)
    return table


OCTANT_TABLE = build_octant_table()
OCTANT_CODEPOINTS = set(OCTANT_TABLE.values())


def is_octant(cp: int) -> bool:
    return cp in OCTANT_CODEPOINTS


def octant_mask_to_bmp4x8(mask: int):
    rows = []
    for r in range(4):
        left = "11" if (mask & (1 << (2 * r))) else "00"
        right = "11" if (mask & (1 << (2 * r + 1))) else "00"
        line4 = left + right
        rows.append(line4)
        rows.append(line4)
    return rows


def format_bdf_glyph(cp: int, g: dict) -> str:
    bmp = g["bmp"]
    w = max(int(g.get("w", 4)), 4)
    h = max(int(g.get("h", 8)), 8)
    xo = int(g.get("xo", 0))
    yo = int(g.get("yo", 0))
    dw = int(g.get("dw", 4))

    hex_rows = []
    for r in range(h):
        row = bmp[r] if r < len(bmp) else "0" * w
        bits = row.ljust(w, "0")[:w]
        byte_len = (w + 7) // 8
        padded = bits.ljust(byte_len * 8, "0")
        hex_rows.append(f"{int(padded, 2):0{byte_len * 2}X}")

    return (
        f"STARTCHAR U+{cp:04X}\n"
        f"ENCODING {cp}\n"
        f"SWIDTH 1000 0\n"
        f"DWIDTH {dw} 0\n"
        f"BBX {w} {h} {xo} {yo}\n"
        f"BITMAP\n" + "\n".join(hex_rows) + "\nENDCHAR"
    )


def load_bdf(path: str):
    if not os.path.exists(path):
        sys.exit(f"Error: file not found: {path}")
    glyphs = {}
    asc, desc = 7, 2
    enc = None
    w, h, xo, yo, dw, dw0 = 4, 8, 0, 0, 4, 4
    bmp = None
    with open(path, encoding="utf-8") as f:
        for line in (l.strip() for l in f):
            if line.startswith("FONTBOUNDINGBOX"):
                dw0 = dw = int(line.split()[1])
            elif line.startswith("FONT_ASCENT"):
                asc = int(line.split()[1])
            elif line.startswith("FONT_DESCENT"):
                desc = int(line.split()[1])
            elif line.startswith("STARTCHAR"):
                enc = None
                dw = dw0
            elif line.startswith("ENCODING"):
                enc = int(line.split()[1])
            elif line.startswith("DWIDTH"):
                dw = int(line.split()[1])
            elif line.startswith("BBX"):
                w, h, xo, yo = map(int, line.split()[1:5])
            elif line == "BITMAP":
                bmp = []
            elif line == "ENDCHAR":
                if enc is not None and enc >= 0 and bmp is not None:
                    if enc in glyphs:
                        print(f"Warning: duplicate U+{enc:04X} in BDF; using the last definition.")
                    glyphs[enc] = dict(dw=dw, w=w, h=h, xo=xo, yo=yo, bmp=bmp)
                bmp = None
            elif bmp is not None:
                bmp.append(bin(int(line, 16))[2:].zfill(len(line) * 4)[:w])
    return glyphs, asc, desc


def add_octants_to_glyphs(glyphs: dict):
    for mask, cp in OCTANT_TABLE.items():
        if cp == 0x0020 and cp in glyphs:
            continue
        glyphs[cp] = dict(
            dw=4,
            w=4,
            h=8,
            xo=0,
            yo=0,
            bmp=octant_mask_to_bmp4x8(mask),
        )
    return glyphs


def write_full_bdf(out_bdf: str, glyphs: dict, asc: int, desc: int):
    ordered_cps = sorted(glyphs.keys())
    char_blocks = [format_bdf_glyph(cp, glyphs[cp]) for cp in ordered_cps]
    header = [
        "STARTFONT 2.1",
        "FONT -custom-bdf-octant-medium-r-normal--8-80-75-75-c-40-iso10646-1",
        "SIZE 8 75 75",
        "FONTBOUNDINGBOX 4 8 0 0",
        "STARTPROPERTIES 2",
        f"FONT_ASCENT {asc}",
        f"FONT_DESCENT {desc}",
        "ENDPROPERTIES",
        f"CHARS {len(char_blocks)}",
    ]
    with open(out_bdf, "w", encoding="utf-8") as f:
        f.write("\n".join(header) + "\n")
        f.write("\n".join(char_blocks) + "\n")
        f.write("ENDFONT\n")


def shaping_table():
    t = {}
    for cp in list(range(0xFB50, 0xFE00)) + list(range(0xFE70, 0xFF00)):
        d = unicodedata.decomposition(chr(cp)).split()
        if len(d) == 2 and d[0] in ("<isolated>", "<final>", "<initial>", "<medial>"):
            t.setdefault(int(d[1], 16), {})[d[0].strip("<>")[:4]] = cp
    return t


def pixels_to_contours(pixels):
    edges = {}

    def add(a, b):
        if (b, a) in edges:
            del edges[(b, a)]
        else:
            edges[(a, b)] = True

    for x, y in pixels:
        bl, tl, tr, br = (x, y), (x, y + 1), (x + 1, y + 1), (x + 1, y)
        add(bl, tl)
        add(tl, tr)
        add(tr, br)
        add(br, bl)

    out = {}
    for a, b in edges:
        out.setdefault(a, []).append(b)

    contours = []
    while out:
        start = next(iter(out))
        pts = [start]
        cur = start
        while True:
            nxt = out[cur].pop()
            if not out[cur]:
                del out[cur]
            if nxt == start:
                break
            pts.append(nxt)
            cur = nxt
        n = len(pts)
        simp = []
        for i in range(n):
            p0, p1, p2 = pts[i - 1], pts[i], pts[(i + 1) % n]
            if (p1[0] - p0[0]) * (p2[1] - p1[1]) != (p1[1] - p0[1]) * (p2[0] - p1[0]):
                simp.append(p1)
        contours.append(simp)
    return contours


def make_glyph(g, desc, dx_units=0, dy_units=0):
    pix = set()
    for ri, row in enumerate(g["bmp"]):
        y = g["yo"] + g["h"] - ri - 1
        for ci, bit in enumerate(row):
            if bit == "1":
                pix.add((g["xo"] + ci, y - desc))
    pen = TTGlyphPen(None)
    for c in pixels_to_contours(pix):
        pen.moveTo((c[0][0] * PIXEL + dx_units, c[0][1] * PIXEL + dy_units))
        for p in c[1:]:
            pen.lineTo((p[0] * PIXEL + dx_units, p[1] * PIXEL + dy_units))
        pen.closePath()
    xmin = (min((p[0] for p in pix), default=0) * PIXEL + dx_units) if pix else 0
    ext = (min(p[1] for p in pix) * PIXEL, (max(p[1] for p in pix) + 1) * PIXEL) if pix else None
    return pen.glyph(), xmin, ext


def mark_fea(marks, bases, ext, gap):
    out = [
        "@MARKS = [%s];" % " ".join(marks),
        "@BASES = [%s];" % " ".join(bases),
        "table GDEF { GlyphClassDef @BASES, , @MARKS, ; } GDEF;",
    ]
    above = [m for m in marks if m in ext and ext[m][0] >= 0]
    below = [m for m in marks if m in ext and ext[m][1] <= 0]
    for m in above:
        out += [f"markClass {m} <anchor 0 {ext[m][0]}> @UP;", f"markClass {m} <anchor 0 {ext[m][0]}> @UP2;"]
    for m in below:
        out += [f"markClass {m} <anchor 0 {ext[m][1]}> @DN;", f"markClass {m} <anchor 0 {ext[m][1]}> @DN2;"]
    st = []
    for n in bases:
        if n not in ext or not (above or below):
            continue
        part = ""
        if above:
            part += f" <anchor 0 {ext[n][1] + gap}> mark @UP"
        if below:
            part += f" <anchor 0 {min(ext[n][0], 0) - gap}> mark @DN"
        st.append(f"    pos base {n}{part};")
    if st:
        out.append("feature mark {\n" + "\n".join(st) + "\n} mark;")
    mk = [f"    pos mark {m} <anchor 0 {ext[m][1] + gap}> mark @UP2;" for m in above] + [
        f"    pos mark {m} <anchor 0 {ext[m][0] - gap}> mark @DN2;" for m in below
    ]
    if mk:
        out.append("feature mkmk {\n" + "\n".join(mk) + "\n} mkmk;")
    return out


def build_ttf_from_data(G: dict, asc: int, desc: int, ttf_path: str, family=None, random_name=False, patch_isol=True, mark_gap=100):
    P = shaping_table()

    if patch_isol:
        for base, forms in P.items():
            if base not in G or is_octant(base):
                continue
            base_glyph_copy = dict(G[base])

            for k in ("init", "medi"):
                f_cp = forms.get(k)
                if f_cp and not is_octant(f_cp) and f_cp not in G:
                    G[f_cp] = dict(base_glyph_copy)

            if "fina" in forms and not is_octant(forms["fina"]) and forms["fina"] not in G:
                if "isol" in forms and forms["isol"] in G:
                    G[forms["fina"]] = dict(G[forms["isol"]])
                else:
                    G[forms["fina"]] = dict(base_glyph_copy)

            iso = forms.get("isol")
            if iso in G and not is_octant(iso) and G[base]["bmp"] != G[iso]["bmp"]:
                G[base] = dict(G[iso])

    asc_u, desc_u = asc * PIXEL, desc * PIXEL
    upm = asc_u + desc_u
    adv_default = 4 * PIXEL

    if 0 not in G:
        box = ["1111", "1001", "1001", "1001", "1001", "1001", "1001", "1111", "0000"]
        G[0] = dict(dw=4, w=4, h=9, xo=0, yo=0, bmp=box)

    order = [".notdef"]
    cmap = {}
    for cp in sorted(G):
        if cp == 0:
            continue
        gn = f"uni{cp:04X}"
        order.append(gn)
        cmap[cp] = gn

    fb = FontBuilder(upm, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)

    glyphs, metrics, ext = {}, {}, {}
    for cp, g in G.items():
        gn = ".notdef" if cp == 0 else f"uni{cp:04X}"
        glyph, xmin, e = make_glyph(g, desc)
        glyphs[gn] = glyph
        if e:
            ext[gn] = e
        adv = 0 if cp in MARKS else g["dw"] * PIXEL
        metrics[gn] = (adv, xmin)

    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=asc_u, descent=-desc_u, lineGap=0)

    fb.setupOS2(
        sTypoAscender=asc_u,
        sTypoDescender=-desc_u,
        sTypoLineGap=0,
        usWinAscent=asc_u,
        usWinDescent=desc_u,
        ulCodePageRange1=(1 << 0) | (1 << 6),
        ulCodePageRange2=0,
        xAvgCharWidth=adv_default,
    )
    fb.font["OS/2"].recalcUnicodeRanges(fb.font)

    fam = family or "Farsi Pixel"
    if random_name:
        fam = f"{fam} {random.randint(100, 999)}"
    ps = fam.replace(" ", "") + "-Regular"
    fb.setupNameTable(
        {
            "familyName": fam,
            "styleName": "Regular",
            "uniqueFontIdentifier": f"{fam};1.0",
            "fullName": f"{fam} Regular",
            "version": "Version 1.0",
            "psName": ps,
        }
    )
    fb.setupPost(isFixedPitch=True)
    fb.setupDummyDSIG()

    have = set(order)
    fea = [
        "languagesystem DFLT dflt;",
        "languagesystem arab dflt;",
        "languagesystem arab FAR ;",
        "languagesystem arab ARA ;",
    ]

    marks = [f"uni{c:04X}" for c in MARKS if f"uni{c:04X}" in have]
    bases = [n for n in order if n != ".notdef" and n not in marks]

    if marks:
        fea += mark_fea(marks, bases, ext, mark_gap)

    feats = {"isol": [], "fina": [], "init": [], "medi": []}
    for base in sorted(P):
        if is_octant(base):
            continue
        bg = f"uni{base:04X}"
        if bg not in have:
            continue
        for kind in ("isol", "fina", "init", "medi"):
            form = P[base].get(kind)
            if form is None or is_octant(form):
                continue
            fg = f"uni{form:04X}"
            if fg in have:
                feats[kind].append(f"    sub {bg} by {fg};")

    for kind in ("isol", "fina", "init", "medi"):
        rules = feats[kind]
        if rules:
            fea.append(f"feature {kind} {{\n" + "\n".join(rules) + f"\n}} {kind};")

    liga_rules = []

    def existing_glyphs(cps):
        res = []
        for c in cps:
            if c and not is_octant(c) and f"uni{c:04X}" in have and f"uni{c:04X}" not in res:
                res.append(f"uni{c:04X}")
        return res

    la_pairs = [
        (0x0627, "uniFEFB", "uniFEFC"),
        (0x0622, "uniFEF5", "uniFEF6"),
        (0x0623, "uniFEF7", "uniFEF8"),
        (0x0625, "uniFEF9", "uniFEFA"),
    ]
    lam_isol_cls = existing_glyphs([0x0644, P.get(0x0644, {}).get("isol"), P.get(0x0644, {}).get("init")])
    lam_medi_cls = existing_glyphs([P.get(0x0644, {}).get("medi")])
    for alef_base, lig_isol, lig_fina in la_pairs:
        if lig_isol not in have:
            continue
        alefs_list = existing_glyphs(
            [alef_base, P.get(alef_base, {}).get("fina"), P.get(alef_base, {}).get("isol")]
        )
        if not alefs_list:
            continue
        alefs = "[" + " ".join(alefs_list) + "]"
        if lig_fina in have and lam_medi_cls and lam_isol_cls:
            liga_rules.append(f"    sub [{' '.join(lam_medi_cls)}] {alefs} by {lig_fina};")
            liga_rules.append(f"    sub [{' '.join(lam_isol_cls)}] {alefs} by {lig_isol};")
        else:
            both = existing_glyphs([0x0644] + [P.get(0x0644, {}).get(k) for k in ("isol", "init", "medi")])
            if both:
                liga_rules.append(f"    sub [{' '.join(both)}] {alefs} by {lig_isol};")

    if liga_rules:
        block = "    lookupflag IgnoreMarks;\n" + "\n".join(liga_rules)
        fea.append(f"feature rlig {{\n{block}\n}} rlig;")
        fea.append(f"feature liga {{\n{block}\n}} liga;")

    addOpenTypeFeaturesFromString(fb.font, "\n".join(fea))
    fb.save(ttf_path)


def main():
    ap = argparse.ArgumentParser(description="Build full 4x8 octant+letters BDF and TTF from a letters BDF.")
    ap.add_argument("letters_bdf", help="Input letters BDF file path (octants will be added/updated automatically)")
    ap.add_argument("--out-bdf", default="full_octant_4x8.bdf", help="Output complete BDF file path")
    ap.add_argument("--out-ttf", default="full_octant_4x8.ttf", help="Output TrueType (.ttf) font file path")
    ap.add_argument("--name", default=None, help="Font family name")
    ap.add_argument("--random-name", action="store_true", help="Append a random 3-digit suffix to the font family name")
    ap.add_argument("--no-patch-isol", action="store_true")
    ap.add_argument("--mark-gap", type=int, default=100)
    args = ap.parse_args()

    glyphs, asc, desc = load_bdf(args.letters_bdf)
    glyphs = add_octants_to_glyphs(glyphs)
    write_full_bdf(args.out_bdf, glyphs, asc, desc)
    build_ttf_from_data(
        dict(glyphs),
        asc,
        desc,
        args.out_ttf,
        family=args.name,
        random_name=args.random_name,
        patch_isol=not args.no_patch_isol,
        mark_gap=args.mark_gap,
    )
    print(f"Built full BDF: {args.out_bdf}")
    print(f"Built TTF font: {args.out_ttf}")


if __name__ == "__main__":
    main()
