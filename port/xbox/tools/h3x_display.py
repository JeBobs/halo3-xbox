#!/usr/bin/env python3
"""Linear colour textures in the display's terms (h3x_resources.py --linear-colours display; build 87, High Ground).

A Halo 3 bitmap says by its curve (bitmap_data +0x15) how its colours are stored: 1 xRGB (the Xbox 360's piecewise
gamma 2.2, which its texture units take to linear light as they read), 3 linear (read as they stand). The console's
renderer has no such conversion and works in the display's terms throughout, so it treats every texture as gamma
2.2: a linear texture comes out far too dark and too contrasty (High Ground's cliffs, concrete and sand: about half
of a level's own colour textures are linear; Guardian 23 of 36, Valhalla 38 of 57).

This module takes such textures to the display's terms as the converter writes them (each colour channel to the power
1 / 2.2; alpha as it stands) and marks them xRGB (curve 1), by which the renderer knows their colours are the
display's. Only plain 2D textures that are no pair's, whose bitmap's usage is a diffuse map (0), a detail map (4) or a self-illumination
map (5), whose alpha is a channel of its own. A detail map then needs nothing more: the Xbox 360 multiplies a detail map by
4.59479 (2 to the power 2.2) in linear light, which in the display's terms is (d * 4.59479)^(1 / 2.2) = 2 * d^(1 / 2.2)
for a linear one, the renderer's "twice the detail map" (render_mesh.cpp), as it already is for an xRGB one.

DXT blocks are fitted again in the display's terms: each texel's colour is its block's decoded colour taken to the
display's terms; the two ends are those that fit them best with the texels' codes as they were (least squares),
rounded to 5:6:5; each texel then takes the nearest of the new four colours; once more from those codes. The block's
mode (DXT1's three colours and a hole, or four) is kept; a DXT3/5 colour block keeps its first end above its second
(or one colour, every code 0), so that it reads the same whichever way a decoder takes it. Converting the ends alone
would be wrong where it matters: the colours between them would be the display's mean of the ends, not of the
colours (a block from 0 to 0.3 linear has 0.1 a third of the way: 0.35 in the display's terms, not 0.19).
"""

import struct

import h3x_fast

GAMMA = 1.0 / 2.2
TABLE = [int(round(255.0 * (v / 255.0) ** GAMMA)) for v in range(256)]
COLOUR_USAGES = (0, 4, 5)   # bitmap usage: diffuse map, detail map, self-illumination map
EFFECT_PREFIXES = ("fx\\", "effects\\", "shaders\\default_bitmaps\\", "ui\\")   # tag names left as they are


def curve_of(m, t):
    return m.tags[t.data_at + 0x15]


def usage_of(m, t):
    return struct.unpack_from(">i", m.tags, m.at(m.tag_addresses[t.tag], 0xA4))[0]


def mark(m, textures, options, log):
    """Sets t.to_display on every texture this converts (--linear-colours display), False on the rest."""
    import h3x_native     # (not at the top: h3x_native imports this module)
    import h3x_policy
    if getattr(options, "linear_colours", "retail") != "display" or getattr(options, "layout", "") != "console":
        return 0
    # (what a glow is multiplied by is a surface's colour wherever its tag lies: port_xbox_glows)
    glows = {tag for tag, uses in h3x_policy.material_uses(m.path).items() if all(
        kind == "glow" or name.startswith(("overlay_", "self_illum_")) and kind == "glow_mask" for kind, name, _ in uses)}

    def qualifies(t):
        if t.pair_index is not None or t.type != 0 or curve_of(m, t) != 3 or usage_of(m, t) not in COLOUR_USAGES:
            return False
        # (effects stay as they are: particles, gradients, lens flares and decals mostly add light, where the gamma
        # makes them brighter rather than right; the surfaces' colours are in levels\, objects\ and the like)
        if t.tag not in glows and (t.tag_name or "").lower().startswith(EFFECT_PREFIXES):
            return False
        c = h3x_native.channels(t.d3d_format)
        return c is not None and c[3] not in c[:3]

    # A map's bitmaps share identical bitmap_data records (The Covenant's ground colours with its blend maps); their
    # texels are each their own. The curve byte written is the record's, and so a blend map's or an effect's too: the
    # renderer asks it of detail maps alone (render_mesh.cpp, two_detail).
    count = 0
    for t in textures:
        t.to_display = qualifies(t)
        count += t.to_display
    log(f"--linear-colours display: {count} linear colour textures (diffuse and detail maps) to the display's terms")
    return count


def matches(t, globs):
    """(build 96) Whether a texture's tag name matches one of the globs (in either case)."""
    import fnmatch
    name = (t.tag_name or "").lower()
    return any(fnmatch.fnmatchcase(name, glob.lower()) for glob in globs or ())


def mark_fades(textures, options, log):
    """(build 96, --fade-mips) Sets t.fade on the textures whose smaller levels are to be made here."""
    names = []
    for t in textures:
        if t.type == 0 and t.pair_index is None and matches(t, getattr(options, "fade_mips", None)):
            t.fade = True
            names.append(t.tag_name.split(chr(92))[-1])
    if getattr(options, "fade_mips", None):
        log(f"--fade-mips: {len(names)} textures' smaller levels made from their largest: " + ", ".join(sorted(names)))


def fade_levels(name, levels):
    """(build 96) The levels under the first made from it, each the mean of the one above in linear light. Bungie's
    sand (Sandtrap's sand_dif) is as strong a noise in its 4x4 level as in its 1024x1024 one: the Xbox 360 seldom
    reads those (it filters along the slope), the console does wherever the ground is seen at a slant, and every
    repeat of the tile then showed the same few blotches, a grid. The mean of the whole tile stays.
    levels: [(width, height, DXT rows)]; returns the same list with its later rows made again."""
    import h3x_pixels as pixels
    code = {v: k for k, v in {18: "DXT1", 19: "DXT3", 20: "DXT5"}.items()}.get(name)
    if code is None or len(levels) < 2:
        return levels
    w, h, rows = levels[0]
    image = pixels.decode(code, w, h, rows)
    light = [[(v / 255.0) ** 2.2 for v in plane] for plane in image.planes[:3]]
    alpha = list(image.planes[3]) if len(image.planes) > 3 else [255] * (w * h)
    out = [levels[0]]
    for lw, lh, _ in levels[1:]:
        sx, sy = w // lw, h // lh
        def half(plane):
            return [sum(plane[(y * sy + j) * w + x * sx + i] for j in range(sy) for i in range(sx)) / float(sx * sy)
                    for y in range(lh) for x in range(lw)]
        light, alpha, w, h = [half(p) for p in light], half(alpha), lw, lh
        shown = [[min(255, int(255.0 * v ** GAMMA + 0.5)) for v in p] for p in light] + [[int(v + 0.5) for v in alpha]]
        out.append((lw, lh, pixels.encode(code, pixels.Image(lw, lh, shown))))
    return out


def planes(rgba):
    """Red, green, blue (lists of 0 to 255) to the display's terms; alpha as it is."""
    return [[TABLE[v] for v in plane] for plane in rgba[:3]] + list(rgba[3:])


def stored_planes(image, c):
    """An Image of stored channels with the channels c (the four swizzle fields) reads as colours taken to the
    display's terms; returns a new Image (same bits). 4-bit images are converted at 8 bits."""
    import h3x_pixels as pixels
    colour = {s for s in c[:3] if s <= 3} - ({c[3]} if c[3] <= 3 else set())
    out = []
    for index, plane in enumerate(image.planes):
        if index not in colour:
            out.append(plane)
        elif image.bits == 4:
            out.append([(TABLE[v * 17] + 8) // 17 for v in plane])
        else:
            out.append([TABLE[v] for v in plane])
    return pixels.Image(image.width, image.height, out, image.bits)


# ---- DXT colour blocks, in plain Python (with numpy, h3x_fast.py does large levels). The arithmetic and its order are numpy's
# (h3x_display.py of build 87 was written with numpy, and its maps are the reference): a sum of a block's 16 texels'
# weights is numpy's pairwise sum (eight running sums, then ((r0 + r1) + (r2 + r3)) + ((r4 + r5) + (r6 + r7))),
# sums over texels of colours run in order, a squared distance over three channels in order. ----

W0_FOUR, W1_FOUR = (1.0, 0.0, 2.0 / 3.0, 1.0 / 3.0), (0.0, 1.0, 1.0 / 3.0, 2.0 / 3.0)
W0_THREE, W1_THREE = (1.0, 0.0, 0.5, 0.0), (0.0, 1.0, 0.5, 0.0)
_MEMO = {}


def _expand(c):
    r = (c >> 11) & 31
    g = (c >> 5) & 63
    b = c & 31
    return (float((r << 3) | (r >> 2)), float((g << 2) | (g >> 4)), float((b << 3) | (b >> 2)))


def _rint(x):
    return float(round(x))      # (round half to even, as numpy's rint)


def _pack(e):
    q = [min(max(_rint(v), 0.0), 255.0) for v in e]
    r = int(_rint(q[0] * 31.0 / 255.0))
    g = int(_rint(q[1] * 63.0 / 255.0))
    b = int(_rint(q[2] * 31.0 / 255.0))
    return (r << 11) | (g << 5) | b


def _palette(c0, c1, four):
    e0, e1 = _expand(c0), _expand(c1)
    if four:
        p2 = tuple((2.0 * x + y) / 3.0 for x, y in zip(e0, e1))
        p3 = tuple((x + 2.0 * y) / 3.0 for x, y in zip(e0, e1))
    else:
        p2 = tuple((x + y) / 2.0 for x, y in zip(e0, e1))
        p3 = (0.0, 0.0, 0.0)
    return (e0, e1, p2, p3)


def _pairwise16(v):
    r = [v[j] + v[j + 8] for j in range(8)]
    return ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]))


def _block(c0, c1, word, dxt1):
    """One colour half (c0, c1, the codes' word) -> the new (n0, n1, word)."""
    codes = [(word >> (2 * i)) & 3 for i in range(16)]
    four = c0 > c1 if dxt1 else True
    hole = [(not four) and k == 3 for k in codes]
    palette = _palette(c0, c1, four)
    target = [tuple(255.0 * (palette[k][ch] / 255.0) ** GAMMA for ch in range(3)) for k in codes]
    solid = 16 - sum(hole)
    w0_table, w1_table = (W0_FOUR, W1_FOUR) if four else (W0_THREE, W1_THREE)
    n0 = n1 = 0
    for _ in range(2):
        w0 = [0.0 if hole[i] else w0_table[codes[i]] for i in range(16)]
        w1 = [0.0 if hole[i] else w1_table[codes[i]] for i in range(16)]
        a = _pairwise16([x * x for x in w0])
        b = _pairwise16([x * y for x, y in zip(w0, w1)])
        c = _pairwise16([y * y for y in w1])
        r0 = [0.0, 0.0, 0.0]
        r1 = [0.0, 0.0, 0.0]
        mean = [0.0, 0.0, 0.0]
        for ch in range(3):
            s0 = w0[0] * target[0][ch]
            s1 = w1[0] * target[0][ch]
            sm = (0.0 if hole[0] else 1.0) * target[0][ch]
            for i in range(1, 16):
                s0 += w0[i] * target[i][ch]
                s1 += w1[i] * target[i][ch]
                sm += (0.0 if hole[i] else 1.0) * target[i][ch]
            r0[ch], r1[ch], mean[ch] = s0, s1, (sm / max(solid, 1) if solid > 0 else 0.0)
        det = a * c - b * b
        if abs(det) > 1e-6:
            e0 = [(c * r0[ch] - b * r1[ch]) / det for ch in range(3)]
            e1 = [(a * r1[ch] - b * r0[ch]) / det for ch in range(3)]
        else:
            e0 = e1 = mean
        n0, n1 = _pack(e0), _pack(e1)
        # the mode as it was: four colours with the first end above, or three and a hole with it not above
        if (n0 < n1) if four else (n0 > n1):
            n0, n1 = n1, n0
        palette = _palette(n0, n1, four)
        same = n0 == n1
        new = []
        for i in range(16):
            if hole[i]:
                new.append(3)
                continue
            if same:
                new.append(0)
                continue
            t = target[i]
            best, best_k = None, 0
            for k in range(4 if four else 3):
                p = palette[k]
                d0, d1, d2 = t[0] - p[0], t[1] - p[1], t[2] - p[2]
                d = (d0 * d0 + d1 * d1) + d2 * d2
                if best is None or d < best:
                    best, best_k = d, k
            new.append(best_k)
        codes = new
    out = 0
    for i in range(16):
        out |= codes[i] << (2 * i)
    return n0, n1, out


def colour_blocks(data, kind):
    """The DXT blocks of a level (row order, little-endian units) with their colours in the display's terms.
    kind: "DXT1" (8-byte blocks) or "DXT3"/"DXT5" (16 bytes: the alpha half as it is)."""
    size = 8 if kind == "DXT1" else 16
    if not data or len(data) % size:
        return data
    dxt1 = kind == "DXT1"
    fast = h3x_fast.colour_blocks(data, size, GAMMA, ((W0_FOUR, W1_FOUR), (W0_THREE, W1_THREE))) if h3x_fast.wanted() else None
    if fast is not None:
        return fast
    raw = bytearray(data)
    memo = _MEMO.setdefault(dxt1, {})
    if len(memo) > 1 << 20:
        memo.clear()
    for o in range(size - 8, len(raw), size):
        half = bytes(raw[o:o + 8])
        new = memo.get(half)
        if new is None:
            c0, c1, word = struct.unpack("<HHI", half)
            n0, n1, out = _block(c0, c1, word, dxt1)
            new = memo[half] = struct.pack("<HHI", n0, n1, out)
        raw[o:o + 8] = new
    return bytes(raw)


def error(before, after, kind):
    """Mean absolute difference, 0 to 255, between the blocks' colours in the display's terms (a check)."""
    import h3x_pixels as pixels
    code = {"DXT1": 18, "DXT3": 19, "DXT5": 20}[kind]
    size = 8 if kind == "DXT1" else 16
    n = len(before) // size
    a = pixels.decode(code, 4 * n, 4, _as_row(before, size, n))
    b = pixels.decode(code, 4 * n, 4, _as_row(after, size, n))
    total = count = 0
    for c in range(3):
        for x, y in zip(a.planes[c], b.planes[c]):
            total += abs(TABLE[x] - y)
            count += 1
    return total / max(1, count)


def _as_row(data, size, n):
    return bytes(data[:n * size])
