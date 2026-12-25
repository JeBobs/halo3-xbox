#!/usr/bin/env python3
"""Checks the textures h3x_resources.py wrote in the console's own layout (stage 2b) against the
retail map, with a reader of that layout written from port/xbox/render/xr_texture.c and
xr_bitmap.c, not from the converter's writer.

    h3x_nativecheck.py <retail.map> <converted.map> [--maps-dir DIR] [--list]

For every texture whose format word carries the console's mark (not tiled, no byte order, the
number format bit set):

  - the word must name a format the console draws (xr_bitmap.c direct_format: the Xbox 360
    format number and the four channel fields), with all signs unsigned;
  - the part must be exactly as long as the layout says (xr_texture.c level_bytes: a chain of
    levels for sides that are powers of two, else one level of rows with a pitch of the width
    in bytes rounded up to 64);
  - every level is read as the console reads it (xr_swizzle_masks for texel formats, blocks in
    rows for DXT) and compared with the retail texture's level it came from, read from the
    retail map through the Xbox 360 layout:
        DXT from DXT: the blocks must be the retail blocks, byte for byte;
        the same texel format: the texels must be the retail texels, byte for byte;
        anything converted (DXN to DXT5, decoded formats): as red, green, blue, alpha, the mean
        (over all the texture's texels) and the largest difference are reported; a mean over 6%
        of full scale fails;
    a level the retail texture does not have is compared with the retail texture's last level
    halved.
"""

import argparse
import os
import struct
import sys
from array import array
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_cut  # noqa: E402
import h3x_native  # noqa: E402  (channels() and decode_stored() for the RETAIL side only)
import h3x_pixels as pixels  # noqa: E402
import h3x_policy  # noqa: E402  (look64: alpha_unused, the bitmaps whose alpha a DXT1 may drop)
import h3x_textures  # noqa: E402
import h3x_xenos as xenos  # noqa: E402
from h3x_texcheck import Side  # noqa: E402

X, Y, Z, W, ZERO, ONE = range(6)
# xr_texture.c formats[]: bytes a texel or a block, blocks
BYTES = {"A8R8G8B8": (4, 0), "X8R8G8B8": (4, 0), "R5G6B5": (2, 0), "A1R5G5B5": (2, 0), "A4R4G4B4": (2, 0), "L8": (1, 0),
         "A8": (1, 0), "AL8": (1, 0), "A8L8": (2, 0), "DXT1": (8, 1), "DXT3": (16, 1), "DXT5": (16, 1)}


def direct_format(word):
    """xr_bitmap.c describe_source + direct_format: the NV2A format of a format word, or None."""
    code = word & 63
    stored = {2: 1, 10: 2, 6: 4, 15: 4, 3: 4, 4: 3, 18: 4, 19: 4, 20: 4}.get(code)
    if stored is None:
        return None
    channel = []
    for c in range(4):
        source = (word >> (18 + 3 * c)) & 7
        if source > ONE:
            source = c
        if source <= W and source > stored - 1:
            source = stored - 1
        channel.append(source)
    zyx = channel[:3] == [Z, Y, X]
    xxx = channel[:3] == [X, X, X]
    xyzw = channel == [X, Y, Z, W]
    if code == 18:
        return "DXT1" if xyzw else None
    if code == 19:
        return "DXT3" if xyzw else None
    if code == 20:
        return "DXT5" if xyzw else None
    if code == 6:
        return "A8R8G8B8" if zyx and channel[3] == W else "X8R8G8B8" if zyx and channel[3] == ONE else None
    if code == 15:
        return "A4R4G4B4" if zyx and channel[3] == W else None
    if code == 3:
        return "A1R5G5B5" if zyx and channel[3] == W else None
    if code == 4:
        return "R5G6B5" if zyx and channel[3] == ONE else None
    if code == 2:
        if xxx and channel[3] == ONE:
            return "L8"
        if xxx and channel[3] == X:
            return "AL8"
        return "A8" if min(channel[:3]) >= ZERO and channel[3] == X else None
    return "A8L8" if xxx and channel[3] == Y else None


def swizzle_masks(width, height):
    """xr_texture.c xr_swizzle_masks."""
    x = y = 0
    bit = index_bit = 1
    while True:
        done = True
        if bit < width:
            x |= index_bit
            index_bit <<= 1
            done = False
        if bit < height:
            y |= index_bit
            index_bit <<= 1
            done = False
        bit <<= 1
        if done:
            return x, y


def deposit(value, mask):
    """value's bits into the bits of mask, lowest first."""
    out = 0
    bit = 1
    while mask:
        low = mask & -mask
        if value & bit:
            out |= low
        mask ^= low
        bit <<= 1
    return out


def level_bytes(name, width, height, linear):
    size, blocks = BYTES[name]
    if linear:
        return ((width * size + 63) & ~63) * height
    if blocks:
        return ((width + 3) // 4) * ((height + 3) // 4) * size
    return width * height * size


def read_levels(name, width, height, levels, data):
    """The texture's levels as the console finds them: a list of (width, height, row-order bytes)."""
    size, blocks = BYTES[name]
    linear = bool(width & (width - 1) or height & (height - 1))
    out = []
    at = 0
    for level in range(levels):
        w, h = max(width >> level, 1), max(height >> level, 1)
        count = level_bytes(name, w, h, linear)
        chunk = data[at:at + count]
        at += count
        if linear:
            pitch = (w * size + 63) & ~63
            rows = b"".join(chunk[y * pitch:y * pitch + w * size] for y in range(h))
        elif blocks:
            rows = chunk
        else:
            mask_x, mask_y = swizzle_masks(w, h)
            xs = [deposit(x, mask_x) for x in range(w)]
            ys = [deposit(y, mask_y) for y in range(h)]
            if size == 1:
                rows = bytes(chunk[xs[x] | ys[y]] for y in range(h) for x in range(w))
            else:
                units = array("H" if size == 2 else "I", chunk)
                rows = array(units.typecode, [units[xs[x] | ys[y]] for y in range(h) for x in range(w)]).tobytes()
        out.append((w, h, rows))
    return out, at


def colours(name, word, width, height, rows):
    """Red, green, blue, alpha planes of a level as the console's format gives them."""
    n = width * height
    if name in ("DXT1", "DXT3", "DXT5"):
        return pixels.decode({"DXT1": 18, "DXT3": 19, "DXT5": 20}[name], width, height, rows).planes
    if name in ("A8R8G8B8", "X8R8G8B8"):
        return [list(rows[2::4]), list(rows[1::4]), list(rows[0::4]), list(rows[3::4]) if name == "A8R8G8B8" else [255] * n]
    if name == "L8":
        return [list(rows)] * 3 + [[255] * n]
    if name == "AL8":
        return [list(rows)] * 4
    if name == "A8":
        constants = [255 if (word >> (18 + 3 * c)) & 7 == ONE else 0 for c in range(3)]
        return [[v] * n for v in constants] + [list(rows)]
    if name == "A8L8":
        return [list(rows[0::2])] * 3 + [list(rows[1::2])]
    words = array("H", rows)
    five = lambda v: (v << 3) | (v >> 2)    # noqa: E731
    if name == "R5G6B5":
        return [[five(v >> 11) for v in words], [((v >> 5) & 63) << 2 | ((v >> 5) & 63) >> 4 for v in words],
                [five(v & 31) for v in words], [255] * n]
    if name == "A1R5G5B5":
        return [[five((v >> 10) & 31) for v in words], [five((v >> 5) & 31) for v in words], [five(v & 31) for v in words],
                [255 if v >> 15 else 0 for v in words]]
    return [[((v >> 8) & 15) * 17 for v in words], [((v >> 4) & 15) * 17 for v in words], [(v & 15) * 17 for v in words],
            [(v >> 12) * 17 for v in words]]


def power2_difference(a, retail_rows, code, meaning, fmt, word, w, h, rows, channels=4):
    """--npot power2: a level of a texture the converter resampled to sides that are powers of two, against the retail
    texture, by this file's own sampling (not the converter's filter): every third texel of the level (every texel
    of a small one), each compared with the mean of a 4x4 grid of points spread over the texel's place in the
    smallest retail level that is no smaller than the level on either side (the retail texel under each point).
    Returns (the differences' sum over 255, how many were summed, the largest)."""
    pick = 0
    while pick + 1 < a.levels and (a.width >> (pick + 1)) >= w and (a.height >> (pick + 1)) >= h:
        pick += 1
    sw, sh = max(a.width >> pick, 1), max(a.height >> pick, 1)
    source = h3x_native.colour_planes(h3x_native.decode_stored(code, sw, sh, retail_rows(pick), a.d3d_format), meaning)
    actual = colours(fmt, word, w, h, rows)
    step = 3 if w * h > 256 else 1
    columns = [[min(sw - 1, int((x + (k + 0.5) / 4.0) * sw / w)) for k in range(4)] for x in range(0, w, step)]
    total = 0.0
    count = worst = 0
    for y in range(0, h, step):
        lines = [min(sh - 1, int((y + (k + 0.5) / 4.0) * sh / h)) * sw for k in range(4)]
        for i, x in enumerate(range(0, w, step)):
            for c in range(channels):     # (look64: 3 for a DXT1 whose retail alpha nothing reads)
                plane = source[c]
                mean = sum(plane[line + column] for line in lines for column in columns[i]) / 16.0
                d = abs(mean - actual[c][y * w + x])
                total += d
                count += 1
                if d > worst:
                    worst = d
    return total / 255.0, count, int(worst + 0.5)


def check_bake(old, new, a, b, fmt, word, level):
    """Level 0 of a baked lightmap against the retail layers 0 and 1: for every new texel, the mean constant term of
    the retail texels under it that a surface uses, times k / 4, clipped, gamma 2.2; k from the new map's scale.
    Returns the mean difference over the texels that have retail data under them (None: cannot be checked)."""
    lightmap_old = lightmap_new = None
    for tag, group in old.m.tag_groups.items():
        if group != "sLdT":
            continue
        d = old.m.at(old.m.tag_addresses[tag], 0x58)
        block = old.m.block(d + 4, 0x1B4)
        for i in range(block.count):
            o = block.offset(i)
            if old.m.u32(o + 0xE0 + 12) & 0xFFFF == a.tag:
                lightmap_old, lightmap_new = struct.unpack_from(">f", old.m.tags, o + 8)[0], struct.unpack_from(">f", new.m.tags, o + 8)[0]
    if lightmap_old is None or lightmap_new <= 0 or a.depth != 8:
        return None
    k = 4.0 / lightmap_new
    source = h3x_textures.layout_of(a)
    part = old.part(a, 0)
    endian = xenos.endian(a.d3d_format)
    first, second = (pixels.decode(20, a.width, a.height, pixels.unswap(h3x_cut.read_level(source, 0, layer, part, 0), endian))
                     for layer in (0, 1))
    step = a.width // b.width
    w, h, rows = level
    actual = colours(fmt, word, w, h, rows)
    total = count = 0.0
    for y in range(0, h, 3):            # every third row and column: enough to catch a wrong formula or order
        for x in range(0, w, 3):
            sums = [0.0, 0.0, 0.0]
            used = 0
            for sy in range(y * step, (y + 1) * step):
                for sx in range(x * step, (x + 1) * step):
                    i = sy * a.width + sx
                    weight = first.planes[3][i] * second.planes[3][i]
                    if weight:
                        used += 1
                        for c in range(3):
                            sums[c] += max(0.0, ((first.planes[c][i] + second.planes[c][i]) / 255.0 * 2.0 - 2.0)
                                           * lightmap_old * weight / 65025.0)
            if used:
                for c in range(3):
                    expected = min(1.0, sums[c] / used * k / 4.0) ** (1.0 / 2.2)
                    total += abs(expected - actual[c][y * w + x] / 255.0)
                    count += 1
    return total / count if count else None


def check_vertices(old, new):
    """The per-vertex lighting of baked lightmaps: in every 20-byte vertex of a declaration 6 buffer of a lightmap's
    geometry, words 0, 2, 3 and 4 must be the retail words and word 1 the colour the retail word 1 gives:
    min(1, k * value / 4) ^ (1 / 2.2) a channel, value = signed byte / 127 * 2^(signed first byte / 4), alpha 255,
    stored as alpha, red, green, blue. Returns text lines and the number of faults."""
    import h3x_geometry
    lines, faults = [], 0
    wanted = {}
    for tag, group in old.m.tag_groups.items():
        if group != "sLdT":
            continue
        d = old.m.at(old.m.tag_addresses[tag], 0x58)
        block = old.m.block(d + 4, 0x1B4)
        for i in range(block.count):
            o = block.offset(i)
            before, after = struct.unpack_from(">f", old.m.tags, o + 8)[0], struct.unpack_from(">f", new.m.tags, o + 8)[0]
            handle = old.m.u32(o + 0x130 + 0x7C)
            if handle != 0xFFFFFFFF and before != after and after > 0:
                wanted[handle & 0xFFFF] = 4.0 / after
    if not wanted:
        return lines, faults
    geometry = [{g.resource: g for g in h3x_geometry.collect(side.m)} for side in (old, new)]
    for resource, k in sorted(wanted.items()):
        a, b = geometry[0].get(resource), geometry[1].get(resource)
        if a is None or b is None:
            continue
        parts = []
        for side, g in ((old, a), (new, b)):
            part = side.parts.get((g.record["segment"], 0))
            parts.append(side.retail.part(part) if part else b"")
        vertices = wrong = same = 0
        for x, y in zip(a.buffers, b.buffers):
            if x.kind == "index" or x.declaration != 6 or x.stride != 20 or y.stride != 20 or x.count != y.count:
                continue
            before = struct.unpack_from(f">{x.count * 5}I", parts[0], x.offset)
            after = struct.unpack_from(f">{y.count * 5}I", parts[1], y.offset)
            for v in range(x.count):
                vertices += 1
                if before[v * 5] != after[v * 5] or before[v * 5 + 2:v * 5 + 5] != after[v * 5 + 2:v * 5 + 5]:
                    wrong += 1
                    continue
                word, got = before[v * 5 + 1], after[v * 5 + 1]
                if word == got:
                    same += 1
                exponent = (word >> 24) - 256 if word >> 24 > 127 else word >> 24
                ok = got >> 24 == 0xFF
                for place, shift in ((16, 0), (8, 8), (0, 16)):     # red, green, blue: packed bytes 3, 2, 1
                    byte = (word >> shift) & 0xFF
                    value = (byte - 256 if byte > 127 else byte) / 127.0 * 2.0 ** (exponent / 4.0)
                    expected = min(1.0, max(0.0, k * value / 4.0)) ** (1.0 / 2.2) * 255.0
                    ok = ok and abs(((got >> place) & 0xFF) - expected) <= 1.0
                wrong += not ok
        if vertices:
            lines.append(f"  per-vertex lighting of {a.name}: {vertices} vertices; word 1 is the lightmap's colour of the retail "
                         f"constant term (k {k:.4f}) and the other words are the retail ones in {vertices - wrong}"
                         + (f"; {same} vertices still hold the retail word 1" if same == vertices else ""))
            faults += wrong
    return lines, faults


def check_terrain(old, new):
    """The terrain materials ('rmtr'). The blend map (the entry query_constants[0] names) is read on the processor:
    it must have data and be in the Xbox 360's layout. Where the tool rewrote the material (the entry the "green"
    query names is another bitmap than in the retail map), the entries the "diffuse map" and "green" queries name
    must be textures with data in the console's layout, and the second one's scale constant 1, 1, 0, 0.
    Returns text lines and the faults."""
    lines, faults = [], []
    blends = rewritten = 0

    def entry(side, at, slot):
        entries = side.m.block(at + 0x10, 0x18)
        if not 0 <= slot < entries.count:
            return None, None, None
        e = entries.offset(slot)
        handle = side.m.u32(e + 12)
        image = struct.unpack_from(">H", side.m.tags, e + 0x10)[0]
        if handle == 0xFFFFFFFF:
            return None, None, None
        return side.textures.get((side.m.tag_names.get(handle & 0xFFFF, "?"), image)), handle, side.m.tags[e + 0x15]

    def console(t):
        return t is not None and not (t.d3d_format >> 8) & 1 and not (t.d3d_format >> 6) & 3 and (t.d3d_format >> 17) & 1

    for tag, group in sorted(new.m.tag_groups.items()):
        if group != "rmtr":
            continue
        name = new.m.tag_names.get(tag, "?")
        post = new.m.block(new.m.at(new.m.tag_addresses[tag], 0x34) + 0x28, 0x84)
        if not post.count:
            continue
        query = struct.unpack_from(">6h", new.m.tags, post.at + 0x74)
        blend, _, _ = entry(new, post.at, query[0])
        if blend is not None:
            blends += 1
            if console(blend) or new.part(blend, 0) is None:
                faults.append(f"{name}: its blend map {blend.tag_name} is not a texture in the Xbox 360's layout with data")
        before = old.m.block(old.m.at(old.m.tag_addresses[tag], 0x34) + 0x28, 0x84)
        if entry(new, post.at, query[2])[1] == entry(old, before.at, query[2])[1]:
            continue
        rewritten += 1
        for label, slot in (("diffuse map", query[1]), ("green", query[2])):
            t, _, constant = entry(new, post.at, slot)
            if not console(t) or new.part(t, 0) is None:
                faults.append(f"{name}: the entry its {label} query names ({slot}) is not a texture in the console's layout with data")
            elif label == "green":
                constants = new.m.block(post.at + 0x1C, 0x10)
                if constant >= constants.count or struct.unpack_from(">4f", new.m.tags, constants.offset(constant)) != (1.0, 1.0, 0.0, 0.0):
                    faults.append(f"{name}: the scale constant of its colour texture's entry is not 1, 1, 0, 0")
    if blends or rewritten:
        lines.append(f"  terrain materials: {blends} blend maps, " + ("all" if not any("blend map" in f for f in faults) else "NOT all")
                     + f" in the Xbox 360's layout with data; {rewritten} materials rewritten, the two entries their queries name "
                     + ("all" if not any("query names" in f or "scale constant" in f for f in faults) else "NOT all")
                     + " in the console's layout with data, the second at scale 1, 1")
    return lines, faults


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("retail")
    parser.add_argument("converted")
    parser.add_argument("--maps-dir")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--sharper", action="store_true", help="the map was made with h3x_resources.py --sharper")
    options = parser.parse_args()
    maps_dir = options.maps_dir or os.path.dirname(os.path.abspath(options.retail))
    old = Side(options.retail, maps_dir)
    new = Side(options.converted, os.path.dirname(os.path.abspath(options.converted)))
    # (look64) the bitmaps whose alpha nothing the console draws reads: a DXT1 made from one may drop its alpha
    unused = h3x_policy.alpha_unused(options.retail, {t.tag: t.users for t in old.textures.values()})
    results = Counter()
    failures = []
    by_format = defaultdict(lambda: [0, 0.0, 0, 0, 0])   # textures, largest mean, largest difference, levels, made levels
    exact_levels = exact_bytes = 0
    total = 0
    composites = []
    # the two textures of a pair, by their resource
    pairs = [defaultdict(dict), defaultdict(dict)]
    for side, both in zip((old, new), pairs):
        for t in side.textures.values():
            if t.pair_index is not None:
                both[t.resource][t.pair_index] = t
    for key in sorted(new.textures):
        b = new.textures[key]
        word = b.d3d_format
        if (word >> 8) & 1 or (word >> 6) & 3 or not (word >> 17) & 1:
            continue
        total += 1
        name = f"{key[0]} [{key[1]}]"
        a = old.textures.get(key)
        fmt = direct_format(word)
        if a is None or fmt is None or (word >> 9) & 0xFF or b.type != 0 or b.split or (a.pair_index is None) != (b.pair_index is None):
            failures.append(f"{name}: marked for the console, but not a word it draws ({word:08x})")
            continue
        data = new.part(b, 0)
        if data is None or new.part(b, 1) is not None:
            failures.append(f"{name}: no primary part, or a secondary one")
            continue
        size = b.primary_size
        if b.pair_index is not None:
            # each at the place the pair's header gives its level 0, up to the other's
            both = [pairs[1][b.resource][i] for i in (0, 1)]
            places = [address for _, address in xenos.Pair([(t.d3d_format, t.type, t.width, t.height, 1, t.levels, 0)
                                                            for t in both]).base]
            start, other = places[b.pair_index], places[1 - b.pair_index]
            data = data[start:other] if start < other else data[start:]
            size = min(size - start, read_levels(fmt, b.width, b.height, b.levels, data)[1]) if start < other else size - start
        linear = bool(b.width & (b.width - 1) or b.height & (b.height - 1))
        full = 1 if linear else max(b.width, b.height).bit_length()
        # (look64) --one-level: a texture of sides that are powers of two may hold level 0 alone
        one_level = b.levels == 1 and not linear and full > 1
        if (b.levels != full and not one_level) or (linear and BYTES[fmt][1]):
            failures.append(f"{name}: {b.levels} levels of {b.width}x{b.height} {fmt}, the layout has {full}")
            continue
        levels, used = read_levels(fmt, b.width, b.height, b.levels, data)
        if used != size or len(data) < used or any(data[used:]):
            failures.append(f"{name}: the layout takes {used} bytes, the resource states {b.primary_size} (part {len(data)})")
            continue
        if h3x_native.channels(a.d3d_format) is None:
            # a terrain material's colours (h3x_terrain.py), held by a tag whose own texture the console could not
            # draw: only the layout is checked here
            results["terrain composite (layout only)"] += 1
            composites.append(f"{b.width}x{b.height} {fmt}, {b.levels} levels, {used} bytes, in {key[0]}")
            continue
        if a.type != b.type:
            # a lightmap array baked into one 2D texture (h3x_lightmap.py): its colours are checked below, from
            # the retail layers, by this file's own arithmetic
            mean = check_bake(old, new, a, b, fmt, word, levels[0])
            if mean is None or mean > 0.04:
                failures.append(f"{name}: the baked lightmap is {'not what the retail layers give' if mean else 'unreadable'}"
                                + (f" (mean difference {mean * 100:.1f}%)" if mean else ""))
            else:
                results["baked lightmap"] += 1
                print(f"  baked lightmap {name}: {b.width}x{b.height} {fmt}, {b.levels} levels; level 0 against the retail "
                      f"layers' constant term, recomputed here: mean difference {mean * 100:.2f}% of full scale")
            continue
        # the retail texture's levels through the Xbox 360 layout
        drop = 0
        while (a.width >> drop, a.height >> drop) != (b.width, b.height) and drop < 16:
            drop += 1
        # --npot power2: a retail texture whose sides are not powers of two, resampled to sides that are
        power2 = drop == 16 and not linear and bool(a.width & (a.width - 1) or a.height & (a.height - 1))
        if drop == 16 and not power2:
            failures.append(f"{name}: {b.width}x{b.height} is no level of the retail {a.width}x{a.height}")
            continue
        if (drop or power2) and options.sharper:
            results["made smaller by --sharper (layout only)"] += 1     # (its texels: h3x_sharper.py --check)
            continue
        source = h3x_textures.layout_of(a)
        if a.pair_index is not None:
            pair = h3x_textures.pair_of(pairs[0][a.resource][0], pairs[0][a.resource][1])
        parts = (old.part(a, 0), old.part(a, 1))
        code = h3x_native.SAME.get(a.d3d_format & 63, a.d3d_format & 63)
        meaning = h3x_native.channels(a.d3d_format)
        endian = xenos.endian(a.d3d_format)

        def retail_rows(level):
            if a.pair_index is not None:
                part, address = pair.level_source(a.pair_index, level)
                return pixels.unswap(h3x_cut.read_level(pair.layouts[a.pair_index], level, 0, parts[part], address), endian)
            part, address = source.level_source(level, a.split)
            return pixels.unswap(h3x_cut.read_level(source, level, 0, parts[part], address), endian)

        # which comparison: the retail format is the console's own (its blocks or texels are only put in another
        # order) or it had to be converted
        retail_word = (a.d3d_format & ~0x3F & ~0x1FFC0) | code
        same_blocks = fmt in ("DXT1", "DXT3", "DXT5") and code in (18, 19, 20) and direct_format(retail_word) == fmt
        same_texels = not BYTES[fmt][1] and code in (2, 10, 6, 15) and direct_format(retail_word) == fmt
        # (look64) a DXT1 made from a texture with an alpha (--dxt1): its colours must be the retail ones (from the
        # retail DXT5 or DXT3 blocks: exactly), its alpha 255 where the retail alpha is not only for a bitmap whose
        # alpha nothing reads
        dxt1_from_alpha = fmt == "DXT1" and meaning is not None and meaning[3] != ONE and code != 18
        alpha_ignored = dxt1_from_alpha and a.tag in unused
        worst_mean = worst = 0      # the mean is over all the texture's compared texels, not its worst level's
        weight = 0
        made = 0
        image = None
        ok = True
        for level, (w, h, rows) in enumerate(levels):
            if power2:
                summed, count, largest = power2_difference(a, retail_rows, code, meaning, fmt, word, w, h, rows,
                                                           3 if alpha_ignored else 4)     # (look64)
                # (weighted as the other textures' levels are: by the level's texels)
                worst_mean += summed / count * w * h
                weight += w * h
                worst = max(worst, largest)
                made += 1
                continue
            from_level = level + drop
            if from_level < a.levels:
                reference = retail_rows(from_level)
                image = None
                if same_blocks or same_texels:
                    if rows == reference:
                        exact_levels += 1
                        exact_bytes += len(rows)
                    else:
                        failures.append(f"{name}: level {level} is not the retail level {from_level}'s {'blocks' if same_blocks else 'texels'}")
                        ok = False
                        break
                    continue
                stored = h3x_native.decode_stored(code, w, h, reference, a.d3d_format)
            else:
                if image is None:
                    last = min(a.levels - 1, from_level)
                    lw, lh = max(a.width >> last, 1), max(a.height >> last, 1)
                    image = h3x_native.decode_stored(code, lw, lh, retail_rows(last), a.d3d_format)
                while (image.width, image.height) != (w, h):
                    image = pixels.halve(image)
                stored = image
                made += 1
            expected = pixels.Image(w, h, h3x_native.colour_planes(stored, meaning))
            actual = pixels.Image(w, h, colours(fmt, word, w, h, rows))
            if dxt1_from_alpha:     # (look64)
                if alpha_ignored:
                    expected = pixels.Image(w, h, expected.planes[:3] + [[255] * (w * h)])
                elif any(v != 255 for v in expected.planes[3]):
                    failures.append(f"{name}: DXT1, but its retail alpha is not 255 everywhere and something reads it")
                    ok = False
                    break
                if code in (19, 20) and from_level < a.levels and pixels.difference(
                        pixels.Image(w, h, expected.planes[:3]), pixels.Image(w, h, actual.planes[:3]))[1]:
                    failures.append(f"{name}: level {level} is DXT1 whose colours are not the retail blocks' colours")
                    ok = False
                    break
            mean, largest = pixels.difference(expected, actual)
            worst_mean += mean / 255.0 * w * h
            weight += w * h
            worst = max(worst, largest)
        worst_mean = worst_mean / weight if weight else 0.0
        if not ok:
            continue
        kind = fmt + (f" resampled from {xenos.FORMAT_NAMES.get(a.d3d_format & 63, '?')} (--npot power2)" if power2 else
                      " from the same blocks" if same_blocks else " from the same texels" if same_texels else
                      f" from {xenos.FORMAT_NAMES.get(a.d3d_format & 63, '?')}")
        if one_level:       # (look64) --one-level
            kind += " (level 0 alone)"
        if dxt1_from_alpha:     # (look64)
            kind += " (alpha read by nothing)" if alpha_ignored else " (alpha all 255)"
        row = by_format[kind]
        row[0] += 1
        row[1] = max(row[1], worst_mean)
        row[2] = max(row[2], worst)
        row[3] += len(levels)
        row[4] += made
        if worst_mean > 0.06:
            failures.append(f"{name}: {kind}, mean difference {worst_mean * 100:.1f}%")
        results["read back and compared"] += 1
        if options.list:
            print(f"   {a.describe():<32} -> {b.width}x{b.height} {fmt} {b.levels} levels, {used} bytes, mean {worst_mean * 100:.2f}%  {name}")
    print(f"{os.path.basename(options.converted)}: {total} textures in the console's layout")
    print(f"  {'format':<44} {'textures':>8} {'levels':>7} {'made':>6}  largest mean / single difference")
    for kind, row in sorted(by_format.items(), key=lambda e: -e[1][0]):
        print(f"  {kind:<44} {row[0]:>8} {row[3]:>7} {row[4]:>6}  {row[1] * 100:.2f}% / {row[2]}")
    print(f"  {exact_levels} levels are the retail blocks or texels byte for byte ({exact_bytes} bytes)")
    for line in composites:
        print("  terrain composite (layout checked, not its colours): " + line)
    lines, faults = check_terrain(old, new)
    for line in lines:
        print(line)
    failures += faults
    lines, faults = check_vertices(old, new)
    for line in lines:
        print(line)
    if faults:
        failures.append(f"{faults} per-vertex lighting vertices are not what the retail words give")
    for text in failures[:40]:
        print("  FAIL", text)
    print("PASS" if not failures else f"FAIL: {len(failures)} problems")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
