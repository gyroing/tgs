#!/usr/bin/env python3
"""
تولید BDF کامل (حروف + ۲۵۶ گلیف اکتانت ۲×۴) و تبدیل مستقیم به TTF
با پشتیبانی دقیق از ابعاد فونت (مثل 8x16 -> هر اکتانت 4x4، یا 4x8 -> هر اکتانت 2x4).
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
    print("fonttools نصب نیست: pip install fonttools")
    sys.exit(1)

PIXEL = 100

ARABIC_MARKS_BELOW = {0x064D, 0x0650, 0x0655, 0x0656, 0x065C, 0x06EA, 0x06ED}
ARABIC_MARKS = set(
    list(range(0x0610, 0x061B))
    + list(range(0x064B, 0x0660))
    + [0x0670]
    + list(range(0x06D6, 0x06EE))
)
ZERO_WIDTH_CONTROLS = {0x200B, 0x200C, 0x200D, 0x200E, 0x200F, 0xFEFF}

# نگاشت کامل ۲۵۶ حالت ماسک اکتانت (0..255) به کدپوینت‌های استاندارد یونیکد
SPECIAL_OCTANTS = {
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

OCTANT_SUPPLEMENT_BASE = 0x1CD00


def build_octant_table() -> dict[int, int]:
    special_keys = sorted(SPECIAL_OCTANTS.keys())
    table: dict[int, int] = {}
    for mask in range(256):
        if mask in SPECIAL_OCTANTS:
            table[mask] = SPECIAL_OCTANTS[mask]
        else:
            skipped = sum(1 for k in special_keys if k < mask)
            table[mask] = OCTANT_SUPPLEMENT_BASE + (mask - skipped)
    return table


OCTANT_TABLE = build_octant_table()
OCTANT_CODEPOINTS = set(OCTANT_TABLE.values())


def is_octant_cp(cp: int) -> bool:
    return cp in OCTANT_CODEPOINTS


def glyph_name(cp: int) -> str:
    if cp == 0:
        return ".notdef"
    return f"uni{cp:04X}" if cp <= 0xFFFF else f"u{cp:05X}"


def is_arabic_cp(cp: int) -> bool:
    return (
        (0x0600 <= cp <= 0x06FF)
        or (0x0750 <= cp <= 0x077F)
        or (0x08A0 <= cp <= 0x08FF)
        or (0xFB50 <= cp <= 0xFDFF)
        or (0xFE70 <= cp <= 0xFEFF)
    )


def _unquote(s: str) -> str:
    s = s.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        return s[1:-1].replace('""', '"').strip()
    return s


def load_bdf(path: str):
    if not os.path.exists(path):
        sys.exit(f"فایل {path} پیدا نشد.")
    glyphs = {}
    fbb_w, fbb_h, fbb_xo, fbb_yo = 8, 16, 0, -4
    asc, desc = None, None
    enc = None
    w = h = xo = yo = 0
    dw = 8
    bmp = None

    family_prop = None
    xlfd_family = None

    with open(path, encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.strip()
            if not line:
                continue
            if line.startswith("FONT ") and xlfd_family is None:
                val = line[5:].strip()
                if val.startswith("-"):
                    parts = val.split("-")
                    if len(parts) > 2 and parts[2].strip():
                        xlfd_family = parts[2].strip()
            elif line.startswith("FAMILY_NAME "):
                val = _unquote(line[len("FAMILY_NAME "):])
                if val:
                    family_prop = val
            elif line.startswith("FONTBOUNDINGBOX"):
                parts = line.split()
                fbb_w, fbb_h, fbb_xo, fbb_yo = map(int, parts[1:5])
                dw = fbb_w
            elif line.startswith("FONT_ASCENT"):
                asc = int(line.split()[1])
            elif line.startswith("FONT_DESCENT"):
                desc = int(line.split()[1])
            elif line.startswith("STARTCHAR"):
                enc = None
                dw = fbb_w
                w, h, xo, yo = fbb_w, fbb_h, fbb_xo, fbb_yo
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
                    glyphs[enc] = dict(dw=dw, w=w, h=h, xo=xo, yo=yo, bmp=bmp)
                bmp = None
            elif bmp is not None:
                bmp.append(bin(int(line, 16))[2:].zfill(len(line) * 4)[:w])

    if asc is None:
        asc = fbb_h + fbb_yo
    if desc is None:
        desc = max(0, -fbb_yo)

    meta = {"family": family_prop or xlfd_family}
    return glyphs, asc, desc, (fbb_w, fbb_h, fbb_xo, fbb_yo), meta


def octant_mask_to_bitmap(mask: int, box_w: int, box_h: int) -> list[str]:
    """
    تبدیل ماسک 8 بیتی اکتانت (2x4) به بیت‌مپ با ابعاد box_w x box_h.
    برای 8x16: هر زیرپیکسل 4x4 می‌شود (sub_w=4, sub_h=4).
    برای 4x8: هر زیرپیکسل 2x4 می‌شود (sub_w=2, sub_h=4).
    """
    sub_w = max(1, box_w // 2)
    sub_h = max(1, box_h // 4)
    actual_w = sub_w * 2
    actual_h = sub_h * 4

    rows: list[str] = []
    # چیدمان سطری: ردیف r در 0..3 -> چپ بیت (2*r)، راست بیت (2*r + 1)
    # اگر در رندر شما بیت‌ها به صورت ستونی هستند، کافی است ایندکس بیت را تغییر دهید.
    for r in range(4):
        left_on = bool(mask & (1 << (2 * r)))
        right_on = bool(mask & (1 << (2 * r + 1)))
        l_str = ("1" if left_on else "0") * sub_w
        r_str = ("1" if right_on else "0") * sub_w
        line = (l_str + r_str).ljust(actual_w, "0")[:actual_w]
        for _ in range(sub_h):
            rows.append(line)

    while len(rows) < actual_h:
        rows.append("0" * actual_w)
    return rows[:actual_h]


def add_octants_to_glyphs(glyphs: dict, box_w: int, box_h: int, xo: int, yo: int, dw: int, overwrite: bool = False):
    sub_w = max(1, box_w // 2)
    sub_h = max(1, box_h // 4)
    actual_w = sub_w * 2
    actual_h = sub_h * 4

    for mask, cp in OCTANT_TABLE.items():
        if cp == 0x0020 and cp in glyphs:
            continue
        if cp in glyphs and not overwrite:
            continue
        glyphs[cp] = dict(
            dw=dw,
            w=actual_w,
            h=actual_h,
            xo=xo,
            yo=yo,
            bmp=octant_mask_to_bitmap(mask, actual_w, actual_h),
        )
    return glyphs


def format_bdf_glyph(cp: int, g: dict) -> str:
    w = max(int(g.get("w", 8)), 1)
    h = max(int(g.get("h", 16)), 1)
    xo = int(g.get("xo", 0))
    yo = int(g.get("yo", -4))
    dw = int(g.get("dw", w))
    bmp = g["bmp"]

    byte_len = (w + 7) // 8
    hex_rows = []
    for r in range(h):
        row = bmp[r] if r < len(bmp) else "0" * w
        bits = row.ljust(w, "0")[:w].ljust(byte_len * 8, "0")
        hex_rows.append(f"{int(bits, 2):0{byte_len * 2}X}")

    return (
        f"STARTCHAR {glyph_name(cp)}\n"
        f"ENCODING {cp}\n"
        f"SWIDTH 500 0\n"
        f"DWIDTH {dw} 0\n"
        f"BBX {w} {h} {xo} {yo}\n"
        f"BITMAP\n" + "\n".join(hex_rows) + "\nENDCHAR"
    )


def write_bdf(out_bdf: str, glyphs: dict, asc: int, desc: int, fbb):
    fbb_w, fbb_h, fbb_xo, fbb_yo = fbb
    ordered_cps = sorted(glyphs.keys())
    blocks = [format_bdf_glyph(cp, glyphs[cp]) for cp in ordered_cps]
    header = [
        "STARTFONT 2.1",
        f"FONT -custom-octant-medium-r-normal--{fbb_h}-{fbb_h*10}-75-75-c-{fbb_w*10}-iso10646-1",
        f"SIZE {fbb_h} 75 75",
        f"FONTBOUNDINGBOX {fbb_w} {fbb_h} {fbb_xo} {fbb_yo}",
        "STARTPROPERTIES 2",
        f"FONT_ASCENT {asc}",
        f"FONT_DESCENT {desc}",
        "ENDPROPERTIES",
        f"CHARS {len(blocks)}",
    ]
    with open(out_bdf, "w", encoding="utf-8") as f:
        f.write("\n".join(header) + "\n")
        f.write("\n".join(blocks) + "\n")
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
        if simp:
            contours.append(simp)
    return contours


def make_glyph(g, y_shift=0):
    pix = set()
    h = g["h"]
    xo = g["xo"]
    yo = g["yo"]
    for ri, row in enumerate(g["bmp"]):
        y = yo + h - ri - 1 + y_shift
        for ci, bit in enumerate(row):
            if bit == "1":
                pix.add((xo + ci, y))

    pen = TTGlyphPen(None)
    for c in pixels_to_contours(pix):
        pen.moveTo((c[0][0] * PIXEL, c[0][1] * PIXEL))
        for p in c[1:]:
            pen.lineTo((p[0] * PIXEL, p[1] * PIXEL))
        pen.closePath()

    xmin = (min((p[0] for p in pix), default=0) * PIXEL) if pix else 0
    ext = (min(p[1] for p in pix) * PIXEL, (max(p[1] for p in pix) + 1) * PIXEL) if pix else None
    return pen.glyph(), xmin, ext


def mark_fea(mark_cps, base_cps, ext, gap):
    marks = [glyph_name(c) for c in mark_cps]
    bases = [glyph_name(c) for c in base_cps]
    out = [
        f"@MARKS = [{' '.join(marks)}];",
        f"@BASES = [{' '.join(bases)}];",
        "table GDEF { GlyphClassDef @BASES, , @MARKS, ; } GDEF;",
    ]
    above = [glyph_name(c) for c in mark_cps if c not in ARABIC_MARKS_BELOW and glyph_name(c) in ext]
    below = [glyph_name(c) for c in mark_cps if c in ARABIC_MARKS_BELOW and glyph_name(c) in ext]

    for m in above:
        out.append(f"markClass {m} <anchor 0 {ext[m][0]}> @UP;")
        out.append(f"markClass {m} <anchor 0 {ext[m][0]}> @UP2;")
    for m in below:
        out.append(f"markClass {m} <anchor 0 {ext[m][1]}> @DN;")
        out.append(f"markClass {m} <anchor 0 {ext[m][1]}> @DN2;")

    st = []
    if above or below:
        for n in bases:
            if n not in ext:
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


def build_ttf_from_glyphs(G, asc, desc, fbb_w, meta, ttf_path, family=None, random_name=False, patch_isol=True, mark_gap=100, legacy_yo=False):
    P = shaping_table()
    y_shift = -desc if legacy_yo else 0

    if patch_isol:
        for base, forms in P.items():
            if base not in G or is_octant_cp(base):
                continue
            base_copy = dict(G[base])
            for k in ("init", "medi"):
                f_cp = forms.get(k)
                if f_cp and not is_octant_cp(f_cp) and f_cp not in G:
                    G[f_cp] = dict(base_copy)
            if "fina" in forms and not is_octant_cp(forms["fina"]) and forms["fina"] not in G:
                iso_cp = forms.get("isol")
                G[forms["fina"]] = dict(G[iso_cp]) if (iso_cp and iso_cp in G) else dict(base_copy)
            iso = forms.get("isol")
            if iso in G and not is_octant_cp(iso) and G[base]["bmp"] != G[iso]["bmp"]:
                G[base] = dict(G[iso])

    pos_dws = [
        g["dw"] for cp, g in G.items()
        if cp != 0 and cp not in ARABIC_MARKS and cp not in ZERO_WIDTH_CONTROLS and g["dw"] > 0
    ]
    is_mono = len(set(pos_dws)) <= 1
    mono_dw = next(iter(set(pos_dws))) if (pos_dws and is_mono) else fbb_w
    avg_dw = (sum(pos_dws) / len(pos_dws)) if pos_dws else fbb_w

    asc_u, desc_u = asc * PIXEL, desc * PIXEL
    upm = max(100, asc_u + desc_u)
    avg_char_width = int(round((mono_dw if is_mono else avg_dw) * PIXEL))

    if 0 not in G:
        bw = max(3, min(fbb_w, mono_dw))
        bh = max(4, asc + desc)
        box = [
            "1" * bw if (r == 0 or r == bh - 1) else ("1" + "0" * (bw - 2) + "1")
            for r in range(bh)
        ]
        G[0] = dict(dw=mono_dw, w=bw, h=bh, xo=0, yo=-desc, bmp=box)

    order = [".notdef"]
    cmap = {}
    for cp in sorted(G):
        if cp == 0:
            continue
        gn = glyph_name(cp)
        order.append(gn)
        cmap[cp] = gn

    fb = FontBuilder(upm, isTTF=True)
    fb.setupGlyphOrder(order)
    fb.setupCharacterMap(cmap)

    glyphs, metrics, ext = {}, {}, {}
    for cp, g in G.items():
        gn = glyph_name(cp)
        glyph, xmin, e = make_glyph(g, y_shift=y_shift)
        glyphs[gn] = glyph
        if e:
            ext[gn] = e
        adv = 0 if (cp in ARABIC_MARKS or cp in ZERO_WIDTH_CONTROLS) else g["dw"] * PIXEL
        metrics[gn] = (adv, xmin)

    fb.setupGlyf(glyphs)
    fb.setupHorizontalMetrics(metrics)
    fb.setupHorizontalHeader(ascent=asc_u, descent=-desc_u, lineGap=0)

    fb.setupOS2(
        version=4,
        sTypoAscender=asc_u,
        sTypoDescender=-desc_u,
        sTypoLineGap=0,
        usWinAscent=asc_u,
        usWinDescent=desc_u,
        fsSelection=0x0040 | 0x0080,
        ulCodePageRange1=(1 << 0) | (1 << 6),
        ulCodePageRange2=0,
        xAvgCharWidth=avg_char_width,
    )
    fb.font["OS/2"].panose.bProportion = 9 if is_mono else 0
    fb.font["OS/2"].recalcUnicodeRanges(fb.font)

    stem = os.path.splitext(os.path.basename(ttf_path))[0]
    fam = family or meta.get("family") or stem
    if random_name:
        fam = f"{fam} {random.randint(100, 999)}"
    ps_base = "".join(ch for ch in fam if ch.isalnum() or ch in "-_") or "OctantFont"
    fb.setupNameTable(
        {
            "familyName": fam,
            "styleName": "Regular",
            "uniqueFontIdentifier": f"{fam};1.0",
            "fullName": f"{fam} Regular",
            "version": "Version 1.0",
            "psName": ps_base + "-Regular",
        }
    )
    fb.setupPost(isFixedPitch=is_mono)
    fb.setupDummyDSIG()

    have = set(order)
    fea = [
        "languagesystem DFLT dflt;",
        "languagesystem arab dflt;",
        "languagesystem arab FAR ;",
        "languagesystem arab ARA ;",
    ]

    mark_cps = sorted(c for c in G if c in ARABIC_MARKS and glyph_name(c) in have)
    base_cps = sorted(
        c for c in G if c != 0 and is_arabic_cp(c) and c not in ARABIC_MARKS and c not in ZERO_WIDTH_CONTROLS
    )
    if mark_cps and base_cps:
        fea += mark_fea(mark_cps, base_cps, ext, mark_gap)

    feats = {"isol": [], "fina": [], "init": [], "medi": []}
    for base in sorted(P):
        if is_octant_cp(base):
            continue
        bg = glyph_name(base)
        if bg not in have:
            continue
        for kind in ("isol", "fina", "init", "medi"):
            form = P[base].get(kind)
            if form is None or is_octant_cp(form):
                continue
            fg = glyph_name(form)
            if fg in have:
                feats[kind].append(f"    sub {bg} by {fg};")

    for kind in ("isol", "fina", "init", "medi"):
        if feats[kind]:
            fea.append(f"feature {kind} {{\n" + "\n".join(feats[kind]) + f"\n}} {kind};")

    liga_rules = []
    def existing_glyphs(cps):
        res = []
        for c in cps:
            if c is not None and not is_octant_cp(c):
                gn = glyph_name(c)
                if gn in have and gn not in res:
                    res.append(gn)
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
        alef_list = existing_glyphs([alef_base, P.get(alef_base, {}).get("fina"), P.get(alef_base, {}).get("isol")])
        if not alef_list:
            continue
        alefs = "[" + " ".join(alef_list) + "]"
        if lig_fina in have and lam_medi_cls:
            liga_rules.append(f"    sub [{' '.join(lam_medi_cls)}] {alefs} by {lig_fina};")
            if lam_isol_cls:
                liga_rules.append(f"    sub [{' '.join(lam_isol_cls)}] {alefs} by {lig_isol};")
        else:
            both = existing_glyphs([0x0644] + [P.get(0x0644, {}).get(k) for k in ("isol", "init", "medi")])
            if both:
                liga_rules.append(f"    sub [{' '.join(both)}] {alefs} by {lig_isol};")

    if liga_rules:
        block = "    lookupflag IgnoreMarks;\n" + "\n".join(liga_rules)
        fea.append(f"feature rlig {{\n{block}\n}} rlig;")
        fea.append(f"feature liga {{\n{block}\n}} liga;")

    if (mark_cps and base_cps) or any(feats.values()) or liga_rules:
        addOpenTypeFeaturesFromString(fb.font, "\n".join(fea))

    fb.save(ttf_path)
    print(f"✅ TTF ساخته شد: {ttf_path} ({fam}) | گلیف‌ها: {len(order)} | اکتانت‌ها: {len(OCTANT_TABLE)}")


def main():
    ap = argparse.ArgumentParser(description="ساخت BDF کامل اکتانت + حروف و تبدیل مستقیم به TTF")
    ap.add_argument("bdf", help="مسیر فایل ورودی BDF")
    ap.add_argument("ttf", help="مسیر فایل خروجی TTF")
    ap.add_argument("--out-bdf", default=None, help="مسیر ذخیره BDF کامل (اختیاری)")
    ap.add_argument("--oct-w", type=int, default=None, help="عرض باکس اکتانت (پیش‌فرض: عرض فونت، مثلاً 8 برای 8x16)")
    ap.add_argument("--oct-h", type=int, default=None, help="ارتفاع باکس اکتانت (پیش‌فرض: ارتفاع فونت، مثلاً 16 برای 8x16)")
    ap.add_argument("--overwrite-octants", action="store_true", help="بازنویسی گلیف‌های موجود در بازه اکتانت")
    ap.add_argument("--name", default=None, help="نام خانواده فونت")
    ap.add_argument("--random-name", action="store_true", help="افزودن عدد تصادفی به نام فونت")
    ap.add_argument("--no-patch-isol", action="store_true")
    ap.add_argument("--mark-gap", type=int, default=100)
    ap.add_argument("--legacy-yo", action="store_true")
    a = ap.parse_args()

    G, asc, desc, fbb, meta = load_bdf(a.bdf)
    fbb_w, fbb_h, fbb_xo, fbb_yo = fbb
    box_w = a.oct_w if a.oct_w is not None else fbb_w
    box_h = a.oct_h if a.oct_h is not None else fbb_h

    G = add_octants_to_glyphs(
        G,
        box_w=box_w,
        box_h=box_h,
        xo=fbb_xo,
        yo=fbb_yo,
        dw=fbb_w,
        overwrite=a.overwrite_octants,
    )

    if a.out_bdf:
        write_bdf(a.out_bdf, G, asc, desc, fbb)
        print(f"✅ BDF کامل ذخیره شد: {a.out_bdf}")

    build_ttf_from_glyphs(
        G,
        asc,
        desc,
        fbb_w,
        meta,
        a.ttf,
        family=a.name,
        random_name=a.random_name,
        patch_isol=not a.no_patch_isol,
        mark_gap=a.mark_gap,
        legacy_yo=a.legacy_yo,
    )


if __name__ == "__main__":
    main()

