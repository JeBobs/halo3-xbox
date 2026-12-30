#!/usr/bin/env python3
"""Texels for h3x_resources.py: decoding a level of an Xbox 360 texture into channels, halving it
with a box filter, and encoding it again in the same format.

Only for textures that have too few levels to be reduced by dropping some (and for the lightmap
bake): every other texture is reduced by copying blocks, which needs none of this.

A level is handled as "linear" bytes: its blocks in row order, each block's bytes in the order a
little-endian machine reads them (the Xbox 360's byte order undone: unswap()). h3x_cut.py gathers
and scatters blocks by the layout of h3x_xenos.py. The block layouts are the PC's (DXT1/3/5, BC4,
BC5) and, for the two formats the PC does not have, port/data/texture_convert.cpp's:

  CTX1   bytes 0..3 X0 Y0 X1 Y1, bytes 4..7 the 2-bit codes, texel (x, y) at bit 2(4y + x);
         0 -> e0, 1 -> e1, 2 -> (2 e0 + e1) / 3, 3 -> (e0 + 2 e1) / 3
  DXT3A  four 16-bit rows, texel x at bits 4x..4x+3

The encoders are simple (bounding box endpoints, the diagonal chosen by covariance; nearest
palette entry): good enough for textures a sixteenth of their size, not for full-size art.
"""

from array import array

import h3x_fast

FAST = h3x_fast.wanted()        # (many blocks at a time, the same bytes)

# what a format decodes to: (kind, channels, bits a channel)
FORMATS = {
    2: ("raw", 1, 8), 10: ("raw", 2, 8), 6: ("raw", 4, 8), 50: ("raw", 4, 8),
    15: ("4444", 4, 4), 4: ("565", 3, 8), 3: ("1555", 4, 8), 26: ("raw", 4, 16), 29: ("raw", 4, 16), 24: ("raw", 1, 16), 25: ("raw", 2, 16),
    18: ("dxt1", 4, 8), 51: ("dxt1", 4, 8), 19: ("dxt3", 4, 8), 52: ("dxt3", 4, 8), 20: ("dxt5", 4, 8), 53: ("dxt5", 4, 8),
    49: ("dxn", 2, 8), 59: ("dxt5a", 1, 8), 58: ("dxt3a", 1, 8), 60: ("ctx1", 2, 8),
}


# 16-bit texels of unlike channels: (shift, bits) of each stored channel; decoded to 8 bits each
PACKED = {"565": ((0, 5), (5, 6), (11, 5)), "1555": ((0, 5), (5, 5), (10, 5), (15, 1))}


def supported(texture_format):
    return texture_format in FORMATS


def unswap(data, endian):
    """Xbox 360 byte order of a format -> little-endian units (and back: the same operation)."""
    if endian == 0 or not data:
        return bytes(data)
    if endian == 1:
        a = array("H", bytes(data[:len(data) & ~1]))
        a.byteswap()
        return a.tobytes() + bytes(data[len(data) & ~1:])
    a = array("I", bytes(data[:len(data) & ~3]))
    if a.itemsize != 4:
        raise ValueError("this Python has no 4-byte array type")
    if endian == 2:
        a.byteswap()
        return a.tobytes() + bytes(data[len(data) & ~3:])
    h = array("H", a.tobytes())      # 16 in 32: the two halves change places
    h[0::2], h[1::2] = h[1::2], h[0::2]
    return h.tobytes() + bytes(data[len(data) & ~3:])


class Image:
    """Channels of integers, row by row. signed: per channel, two's complement in the file."""
    __slots__ = ("width", "height", "planes", "bits", "signed")

    def __init__(self, width, height, planes, bits=8, signed=None):
        self.width, self.height, self.planes, self.bits = width, height, planes, bits
        self.signed = signed or [False] * len(planes)


# ---- decoding ----

def _c565(c):
    r, g, b = c >> 11, (c >> 5) & 63, c & 31
    return (r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)


def _color_palette(c0, c1, four):
    a, b = _c565(c0), _c565(c1)
    if four or c0 > c1:
        return (a, b, tuple((2 * x + y) // 3 for x, y in zip(a, b)), tuple((x + 2 * y) // 3 for x, y in zip(a, b))), None
    return (a, b, tuple((x + y) // 2 for x, y in zip(a, b)), (0, 0, 0)), 3


def _alpha_palette(a0, a1):
    if a0 > a1:
        return (a0, a1) + tuple(((8 - i) * a0 + (i - 1) * a1) // 7 for i in range(2, 8))
    return (a0, a1) + tuple(((6 - i) * a0 + (i - 1) * a1) // 5 for i in range(2, 6)) + (0, 255)


def _blocks_to_planes(width, height, channels, block_texels):
    """block_texels(bx, by) -> a list of 16 tuples (one a texel, row order); gives the planes cut to the size."""
    bw, bh = (width + 3) // 4, (height + 3) // 4
    planes = [[0] * (width * height) for _ in range(channels)]
    for by in range(bh):
        for bx in range(bw):
            texels = block_texels(bx, by)
            for ty in range(4):
                y = by * 4 + ty
                if y >= height:
                    break
                row = y * width + bx * 4
                for tx in range(4):
                    if bx * 4 + tx >= width:
                        break
                    t = texels[ty * 4 + tx]
                    for c in range(channels):
                        planes[c][row + tx] = t[c]
    return planes


def decode(texture_format, width, height, linear, signs=(0, 0, 0, 0)):
    """A level's linear bytes -> Image. signs: GPUSIGN of each channel (1: two's complement)."""
    kind, channels, bits = FORMATS[texture_format]
    signed = [signs[c] == 1 for c in range(channels)]
    if kind == "raw":
        if bits == 8:
            planes = [list(linear[c::channels][:width * height]) for c in range(channels)]
            for c in range(channels):
                if signed[c]:
                    planes[c] = [v - 256 if v > 127 else v for v in planes[c]]
        else:
            words = array("H", bytes(linear[:width * height * channels * 2]))
            planes = [list(words[c::channels]) for c in range(channels)]
            for c in range(channels):
                if signed[c]:
                    planes[c] = [v - 65536 if v > 32767 else v for v in planes[c]]
        return Image(width, height, planes, bits, signed)
    if kind == "4444":
        words = array("H", bytes(linear[:width * height * 2]))
        return Image(width, height, [[(w >> (4 * c)) & 15 for w in words] for c in range(4)], 4)
    if kind in PACKED:
        words = array("H", bytes(linear[:width * height * 2]))
        return Image(width, height, [[((w >> at & (1 << n) - 1) * 255 + ((1 << n) - 1 >> 1)) // ((1 << n) - 1) for w in words]
                                     for at, n in PACKED[kind]])
    if FAST:
        planes = h3x_fast.decode(kind, channels, width, height, linear)
        if planes is not None:
            return Image(width, height, planes, 8)
    bw = (width + 3) // 4
    size = 16 if kind in ("dxt3", "dxt5", "dxn") else 8

    def color(o, four):
        c0 = linear[o] | linear[o + 1] << 8
        c1 = linear[o + 2] | linear[o + 3] << 8
        palette, hole = _color_palette(c0, c1, four)
        codes = int.from_bytes(linear[o + 4:o + 8], "little")
        return [((codes >> (2 * i)) & 3) for i in range(16)], palette, hole

    def alpha(o):
        palette = _alpha_palette(linear[o], linear[o + 1])
        codes = int.from_bytes(linear[o + 2:o + 8], "little")
        return [palette[(codes >> (3 * i)) & 7] for i in range(16)]

    def block(bx, by):
        o = (by * bw + bx) * size
        if kind == "dxt1":
            codes, palette, hole = color(o, False)
            return [palette[c] + ((0,) if c == hole else (255,)) for c in codes]
        if kind == "dxt3":
            bits64 = int.from_bytes(linear[o:o + 8], "little")
            codes, palette, _ = color(o + 8, True)
            return [palette[c] + (((bits64 >> (4 * i)) & 15) * 17,) for i, c in enumerate(codes)]
        if kind == "dxt5":
            a = alpha(o)
            codes, palette, _ = color(o + 8, True)
            return [palette[c] + (a[i],) for i, c in enumerate(codes)]
        if kind == "dxn":
            x, y = alpha(o), alpha(o + 8)
            return list(zip(x, y))
        if kind == "dxt5a":
            return [(v,) for v in alpha(o)]
        if kind == "dxt3a":
            bits64 = int.from_bytes(linear[o:o + 8], "little")
            return [(((bits64 >> (4 * i)) & 15) * 17,) for i in range(16)]
        # ctx1
        e0, e1 = (linear[o], linear[o + 1]), (linear[o + 2], linear[o + 3])
        palette = (e0, e1, tuple((2 * a + b) // 3 for a, b in zip(e0, e1)), tuple((a + 2 * b) // 3 for a, b in zip(e0, e1)))
        codes = int.from_bytes(linear[o + 4:o + 8], "little")
        return [palette[(codes >> (2 * i)) & 3] for i in range(16)]

    return Image(width, height, _blocks_to_planes(width, height, channels, block), 8)


# ---- the box filter ----

def halve(image):
    """Half the width and height (a side of 1 stays 1): the mean of each 2x2 texels, rounded."""
    w, h = image.width, image.height
    nw, nh = max(w >> 1, 1), max(h >> 1, 1)
    planes = []
    for plane in image.planes:
        out = []
        for y in range(nh):
            if h > 1:
                r0 = plane[2 * y * w:(2 * y + 1) * w]
                r1 = plane[(2 * y + 1) * w:(2 * y + 2) * w]
                if w > 1:
                    out += [(a + b + c + d + 2) >> 2 for a, b, c, d in zip(r0[0:2 * nw:2], r0[1:2 * nw:2], r1[0:2 * nw:2], r1[1:2 * nw:2])]
                else:
                    out.append((r0[0] + r1[0] + 1) >> 1)
            else:
                r0 = plane[0:w]
                if w > 1:
                    out += [(a + b + 1) >> 1 for a, b in zip(r0[0:2 * nw:2], r0[1:2 * nw:2])]
                else:
                    out.append(r0[0])
        planes.append(out)
    return Image(nw, nh, planes, image.bits, image.signed)


# ---- any size from any size (--npot power2) ----

def _taps(source, target):
    """For each of `target` places along a side of `source` texels, the texels it is made of: ((index, weight), ...),
    the weights 4096 in all. A shorter side: every place is the mean of the stretch of texels it covers, part texels
    by the part covered (two to one is the box filter). A longer side: between the two nearest texels' middles."""
    out = []
    if target <= source:
        for i in range(target):
            low, high = i * source, (i + 1) * source        # in units of 1 / target of a texel
            taps = [[j, min(high, (j + 1) * target) - max(low, j * target)] for j in range(low // target, (high - 1) // target + 1)]
            weights = [(cover * 4096 + source // 2) // source for _, cover in taps]
            weights[weights.index(max(weights))] += 4096 - sum(weights)
            out.append(tuple((j, w) for (j, _), w in zip(taps, weights) if w))
    else:
        for i in range(target):
            at = (2 * i + 1) * source - target              # the place's middle, in units of 1 / (2 target) of a texel
            j = at // (2 * target)
            weight = ((at - j * 2 * target) * 4096 + target) // (2 * target)
            a, b = min(max(j, 0), source - 1), min(max(j + 1, 0), source - 1)
            out.append(((a, 4096),) if a == b or not weight else ((a, 4096 - weight), (b, weight)))
    return out


def _mix_rows(rows, taps):
    out = []
    for item in taps:
        if len(item) == 1:
            out.append(list(rows[item[0][0]]))
        elif len(item) == 2:
            (a, wa), (b, wb) = item
            out.append([(x * wa + y * wb + 2048) >> 12 for x, y in zip(rows[a], rows[b])])
        elif len(item) == 3:
            (a, wa), (b, wb), (c, wc) = item
            out.append([(x * wa + y * wb + z * wc + 2048) >> 12 for x, y, z in zip(rows[a], rows[b], rows[c])])
        else:
            total = [0] * len(rows[0])
            for j, w in item:
                total = [s + v * w for s, v in zip(total, rows[j])]
            out.append([(s + 2048) >> 12 for s in total])
    return out


def resize(image, width, height):
    """The image at another size (8-bit channels): rows first, then columns, each by _taps()."""
    w, h = image.width, image.height
    down, across = _taps(h, height), _taps(w, width)
    planes = []
    for plane in image.planes:
        rows = _mix_rows([plane[y * w:(y + 1) * w] for y in range(h)], down)
        columns = _mix_rows(list(zip(*rows)), across)
        planes.append([v for row in zip(*columns) for v in row])
    return Image(width, height, planes, image.bits, image.signed)


# ---- encoding ----

def _to565(r, g, b):
    return ((r * 31 + 127) // 255) << 11 | ((g * 63 + 127) // 255) << 5 | ((b * 31 + 127) // 255)


def _endpoints(points):
    """Two ends for a set of points (tuples of 2 or 3 numbers): the bounding box's diagonal, the one the
    covariance says the points lie along, pulled in a little."""
    n = len(points[0])
    lo = [min(p[c] for p in points) for c in range(n)]
    hi = [max(p[c] for p in points) for c in range(n)]
    mean = [sum(p[c] for p in points) / len(points) for c in range(n)]
    pivot = max(range(n), key=lambda c: hi[c] - lo[c])
    a, b = list(hi), list(lo)
    for c in range(n):
        if c != pivot and sum((p[c] - mean[c]) * (p[pivot] - mean[pivot]) for p in points) < 0:
            a[c], b[c] = b[c], a[c]
    for c in range(n):
        inset = (a[c] - b[c]) / 16.0
        a[c] -= inset
        b[c] += inset
    return [int(round(v)) for v in a], [int(round(v)) for v in b]


def _nearest(palette, p):
    best, at = None, 0
    for i, q in enumerate(palette):
        d = sum((x - y) * (x - y) for x, y in zip(p, q))
        if best is None or d < best:
            best, at = d, i
    return at


def _encode_color(texels, holes=None):
    """16 (r, g, b) -> 8 bytes. holes: the texels that are transparent (DXT1 only; None: always four colours)."""
    solid = [t for i, t in enumerate(texels) if not holes or not holes[i]]
    if not solid:
        return bytes(4) + b"\xff\xff\xff\xff"
    a, b = _endpoints(solid)
    c0, c1 = _to565(*a), _to565(*b)
    if holes and any(holes):
        if c0 > c1:
            c0, c1 = c1, c0
        palette, _ = _color_palette(c0, c1, False)
        codes = 0
        for i, t in enumerate(texels):
            codes |= (3 if holes[i] else _nearest(palette[:3], t)) << (2 * i)
    else:
        if c0 < c1:
            c0, c1 = c1, c0
        # both ends the same (one colour): every code is 0, which is that colour in either of DXT1's modes
        palette, _ = _color_palette(c0, c1, True)
        codes = 0
        for i, t in enumerate(texels):
            codes |= _nearest(palette, t) << (2 * i)
    return bytes((c0 & 255, c0 >> 8, c1 & 255, c1 >> 8)) + codes.to_bytes(4, "little")


def _encode_alpha(values):
    """16 values -> 8 bytes (the DXT5 alpha block, BC4)."""
    a0, a1 = max(values), min(values)
    if a0 == a1:
        return bytes((a0, a1)) + bytes(6)
    palette = _alpha_palette(a0, a1)
    codes = 0
    for i, v in enumerate(values):
        best, at = 256, 0
        for k, q in enumerate(palette):
            d = abs(v - q)
            if d < best:
                best, at = d, k
        codes |= at << (3 * i)
    return bytes((a0, a1)) + codes.to_bytes(6, "little")


def _encode_ctx1(texels):
    a, b = _endpoints(texels)
    a = [min(255, max(0, v)) for v in a]
    b = [min(255, max(0, v)) for v in b]
    palette = (tuple(a), tuple(b), tuple((2 * x + y) // 3 for x, y in zip(a, b)), tuple((x + 2 * y) // 3 for x, y in zip(a, b)))
    codes = 0
    for i, t in enumerate(texels):
        codes |= _nearest(palette, t) << (2 * i)
    return bytes((a[0], a[1], b[0], b[1])) + codes.to_bytes(4, "little")


def encode(texture_format, image):
    """Image -> the level's linear bytes."""
    kind, channels, bits = FORMATS[texture_format]
    w, h = image.width, image.height
    planes = image.planes
    if kind == "raw":
        if bits == 8:
            out = bytearray(w * h * channels)
            for c in range(channels):
                out[c::channels] = bytes(v & 255 for v in planes[c])
            return bytes(out)
        words = array("H", bytes(w * h * channels * 2))
        for c in range(channels):
            words[c::channels] = array("H", [v & 65535 for v in planes[c]])
        return words.tobytes()
    if kind == "4444":
        return array("H", [a | b << 4 | c << 8 | d << 12 for a, b, c, d in zip(*planes)]).tobytes()
    if kind in PACKED:
        return array("H", [sum((v * ((1 << n) - 1) + 127) // 255 << at for v, (at, n) in zip(texel, PACKED[kind]))
                           for texel in zip(*planes)]).tobytes()
    if FAST:
        data = h3x_fast.encode(kind, channels, w, h, planes)
        if data is not None:
            return data
    bw, bh = (w + 3) // 4, (h + 3) // 4
    out = bytearray()
    for by in range(bh):
        for bx in range(bw):
            # the block's texels; past the edge, the nearest texel inside
            at = [min(by * 4 + ty, h - 1) * w + min(bx * 4 + tx, w - 1) for ty in range(4) for tx in range(4)]
            if kind in ("dxt1", "dxt3", "dxt5"):
                rgb = [(planes[0][i], planes[1][i], planes[2][i]) for i in at]
                alpha = [planes[3][i] for i in at]
                if kind == "dxt1":
                    out += _encode_color(rgb, [v < 128 for v in alpha])
                elif kind == "dxt3":
                    bits64 = 0
                    for i, v in enumerate(alpha):
                        bits64 |= ((v + 8) // 17) << (4 * i)
                    out += bits64.to_bytes(8, "little") + _encode_color(rgb)
                else:
                    out += _encode_alpha(alpha) + _encode_color(rgb)
            elif kind == "dxn":
                out += _encode_alpha([planes[0][i] for i in at]) + _encode_alpha([planes[1][i] for i in at])
            elif kind == "dxt5a":
                out += _encode_alpha([planes[0][i] for i in at])
            elif kind == "dxt3a":
                bits64 = 0
                for i, index in enumerate(at):
                    bits64 |= ((planes[0][index] + 8) // 17) << (4 * i)
                out += bits64.to_bytes(8, "little")
            else:
                out += _encode_ctx1([(planes[0][i], planes[1][i]) for i in at])
    return bytes(out)


def difference(a, b):
    """Mean and largest absolute difference between two images of one size, over all channels."""
    total = worst = count = 0
    for p, q in zip(a.planes, b.planes):
        for x, y in zip(p, q):
            d = abs(x - y)
            total += d
            count += 1
            if d > worst:
                worst = d
    return (total / count if count else 0.0), worst


if __name__ == "__main__":
    every = array("H", range(65536)).tobytes()
    for packed in (3, 4):       # each 16-bit texel, decoded and encoded, is itself again
        assert encode(packed, decode(packed, 256, 256, every)) == every
    print("ok")
