"""h3x_pixels.py's, h3x_native.py's and h3x_display.py's work on DXT blocks and their like, many blocks at a time with numpy.

The same numbers in the same order as the plain Python they stand for, so the same bytes (h3x_fastcheck.py compares the
two); they are the plain code's stand-ins only where numpy is there, and small levels stay with the plain code, which is
quicker for them. H3X_PLAIN=1 in the environment keeps the plain code everywhere.

Where the plain code adds floats with sum(), this adds them as Python 3.12 and later do (Neumaier's sum: the bits lost are
added at the end), whatever Python runs it.
"""

import os

try:
    import numpy as np
except ImportError:
    np = None

LEAST = 24                      # fewer blocks than this are left to the plain code
BATCH = 4096                    # blocks at a time


def wanted():
    return np is not None and not os.environ.get("H3X_PLAIN")


class _Plain(Exception):
    """Something this does not know: the plain code takes it."""


def _together(function, n, *arrays):
    if n <= BATCH:
        return function(*arrays)
    return np.concatenate([function(*(a[i:i + BATCH] for a in arrays)) for i in range(0, n, BATCH)])


# ---- reading blocks ----

def _expand(c):
    r, g, b = c >> 11, (c >> 5) & 63, c & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1)


def _ends(b):
    b = b.astype(np.int32)
    return b[:, 0] | b[:, 1] << 8, b[:, 2] | b[:, 3] << 8


def _codes(b, bits):
    """(n, 16): the texels' codes from the bytes (n, 4 or 6 or 8)"""
    word = np.zeros(len(b), np.uint64)
    for i in range(b.shape[1]):
        word |= b[:, i].astype(np.uint64) << np.uint64(8 * i)
    return ((word[:, None] >> (np.arange(16, dtype=np.uint64) * np.uint64(bits))) & np.uint64((1 << bits) - 1)).astype(np.int32)


def _words(codes, bits, size):
    """The codes (n, 16) as bytes (n, size)"""
    word = np.zeros(len(codes), np.uint64)
    for i in range(16):
        word |= codes[:, i].astype(np.uint64) << np.uint64(bits * i)
    return ((word[:, None] >> (np.arange(size, dtype=np.uint64) * np.uint64(8))) & np.uint64(255)).astype(np.uint8)


def _colour_palette(c0, c1, four):
    """(n, 4, 3) and where the fourth is the hole; four: a flag a block"""
    a, b = _expand(c0), _expand(c1)
    f = four[:, None]
    return np.stack([a, b, np.where(f, (2 * a + b) // 3, (a + b) // 2), np.where(f, (a + 2 * b) // 3, 0)], 1)


def _alpha_palette(a0, a1):
    """(n, 8)"""
    more = a0 > a1
    out = [a0, a1]
    for i in range(2, 8):
        less = ((6 - i) * a0 + (i - 1) * a1) // 5 if i < 6 else np.full_like(a0, 0 if i == 6 else 255)
        out.append(np.where(more, ((8 - i) * a0 + (i - 1) * a1) // 7, less))
    return np.stack(out, 1)


def _colour(b, dxt1):
    """8 bytes a block -> (n, 16, 3), the holes (n, 16)"""
    c0, c1 = _ends(b)
    four = c0 > c1 if dxt1 else np.ones(len(b), bool)
    codes = _codes(b[:, 4:8], 2)
    return np.take_along_axis(_colour_palette(c0, c1, four), codes[:, :, None], 1), ~four[:, None] & (codes == 3)


def _alpha(b):
    a = b.astype(np.int32)
    return np.take_along_axis(_alpha_palette(a[:, 0], a[:, 1]), _codes(b[:, 2:8], 3), 1)


def _texels(kind, b):
    """(n, 16, channels)"""
    if kind == "dxt1":
        rgb, hole = _colour(b, True)
        return np.concatenate([rgb, np.where(hole, 0, 255)[:, :, None]], 2)
    if kind == "dxt3":
        return np.concatenate([_colour(b[:, 8:], False)[0], _codes(b[:, :8], 4)[:, :, None] * 17], 2)
    if kind == "dxt5":
        return np.concatenate([_colour(b[:, 8:], False)[0], _alpha(b)[:, :, None]], 2)
    if kind == "dxn":
        return np.stack([_alpha(b), _alpha(b[:, 8:])], 2)
    if kind == "dxt5a":
        return _alpha(b)[:, :, None]
    if kind == "dxt3a":
        return _codes(b, 4)[:, :, None] * 17
    e = b.astype(np.int32)          # ctx1
    e0, e1 = e[:, 0:2], e[:, 2:4]
    palette = np.stack([e0, e1, (2 * e0 + e1) // 3, (e0 + 2 * e1) // 3], 1)
    return np.take_along_axis(palette, _codes(b[:, 4:8], 2)[:, :, None], 1)


def decode(kind, channels, width, height, linear):
    """The planes (lists, row by row) of a level of blocks, or None: the plain code's."""
    bw, bh = (width + 3) // 4, (height + 3) // 4
    n, size = bw * bh, 16 if kind in ("dxt3", "dxt5", "dxn") else 8
    if n < LEAST or len(linear) < n * size:
        return None
    blocks = np.frombuffer(bytes(linear[:n * size]), np.uint8).reshape(n, size)
    texels = _together(lambda b: _texels(kind, b), n, blocks)
    texels = texels.reshape(bh, bw, 4, 4, channels).transpose(4, 0, 2, 1, 3).reshape(channels, bh * 4, bw * 4)[:, :height, :width]
    return [plane.ravel().tolist() for plane in texels]


# ---- the planes ----

def _plane(plane, count):
    if isinstance(plane, (bytes, bytearray)):
        return np.frombuffer(bytes(plane[:count]), np.uint8).astype(np.int64)
    a = np.asarray(plane[:count])
    if a.dtype.kind not in "iu" or a.shape != (count,):
        raise _Plain
    return a.astype(np.int64)


# ---- writing blocks ----

def _sum(x):
    """Python 3.12's sum() along the second axis"""
    f, c = np.zeros(len(x)), np.zeros(len(x))
    for i in range(x.shape[1]):
        v = x[:, i]
        t = f + v
        c += np.where(np.abs(f) >= np.abs(v), (f - t) + v, (v - t) + f)
        f = t
    return f + c


def _endpoints(points, solid):
    """h3x_pixels._endpoints for (n, 16, channels) points, of which those that are solid (n, 16) count"""
    s = solid[:, :, None]
    lo, hi = np.where(s, points, 1 << 20).min(1), np.where(s, points, -(1 << 20)).max(1)
    mean = np.where(s, points, 0).sum(1) / np.maximum(solid.sum(1), 1)[:, None].astype(np.float64)
    pivot = (hi - lo).argmax(1)
    away = np.where(s, points - mean[:, None, :], 0.0)
    along = np.take_along_axis(away, pivot[:, None, None], 2)[:, :, 0]
    a, b = hi.astype(np.float64), lo.astype(np.float64)
    for c in range(points.shape[2]):
        flip = (pivot != c) & (_sum(away[:, :, c] * along) < 0)
        a[:, c], b[:, c] = np.where(flip, lo[:, c], hi[:, c]), np.where(flip, hi[:, c], lo[:, c])
    inset = (a - b) / 16.0
    return np.rint(a - inset).astype(np.int64), np.rint(b + inset).astype(np.int64)


def _nearest(palette, texels):
    """(n, 16): the first of the palette's (n, k, channels) colours that is nearest"""
    d = texels[:, :, None, :] - palette[:, None, :, :]
    return (d * d).sum(3).argmin(2)


def _to565(e):
    return ((e[:, 0] * 31 + 127) // 255) << 11 | ((e[:, 1] * 63 + 127) // 255) << 5 | ((e[:, 2] * 31 + 127) // 255)


def _ends_bytes(c0, c1):
    return np.stack([c0 & 255, c0 >> 8, c1 & 255, c1 >> 8], 1).astype(np.uint8)


def _encode_colour(texels, holes=None):
    if holes is None:
        holes = np.zeros(texels.shape[:2], bool)
    a, b = _endpoints(texels, ~holes)
    empty, some = holes.all(1), holes.any(1)
    a[empty] = b[empty] = 0
    e0, e1 = _to565(a), _to565(b)
    c0 = np.where(some, np.minimum(e0, e1), np.maximum(e0, e1))
    c1 = np.where(some, np.maximum(e0, e1), np.minimum(e0, e1))
    palette = _colour_palette(c0, c1, ~some)
    palette[some, 3] = 1 << 12          # (never the nearest: the hole)
    codes = np.where(holes, 3, _nearest(palette, texels))
    return np.concatenate([_ends_bytes(c0, c1), _words(codes, 2, 4)], 1)


def _encode_alpha(v):
    a0, a1 = v.max(1), v.min(1)
    codes = np.abs(v[:, :, None] - _alpha_palette(a0, a1)[:, None, :]).argmin(2)
    codes[a0 == a1] = 0
    return np.concatenate([np.stack([a0, a1], 1).astype(np.uint8), _words(codes, 3, 6)], 1)


def _encode(kind, t):
    """texels (n, 16, channels) -> (n, 8 or 16) bytes"""
    if kind == "dxt1":
        return _encode_colour(t[:, :, :3], t[:, :, 3] < 128)
    if kind == "dxt3":
        return np.concatenate([_words((t[:, :, 3] + 8) // 17, 4, 8), _encode_colour(t[:, :, :3])], 1)
    if kind == "dxt5":
        return np.concatenate([_encode_alpha(t[:, :, 3]), _encode_colour(t[:, :, :3])], 1)
    if kind == "dxn":
        return np.concatenate([_encode_alpha(t[:, :, 0]), _encode_alpha(t[:, :, 1])], 1)
    if kind == "dxt5a":
        return _encode_alpha(t[:, :, 0])
    if kind == "dxt3a":
        return _words((t[:, :, 0] + 8) // 17, 4, 8)
    a, b = _endpoints(t, np.ones(t.shape[:2], bool))        # ctx1
    a, b = np.clip(a, 0, 255), np.clip(b, 0, 255)
    codes = _nearest(np.stack([a, b, (2 * a + b) // 3, (a + 2 * b) // 3], 1), t)
    return np.concatenate([a.astype(np.uint8), b.astype(np.uint8), _words(codes, 2, 4)], 1)


def encode(kind, channels, width, height, planes):
    """The level's bytes, or None: the plain code's."""
    bw, bh = (width + 3) // 4, (height + 3) // 4
    n = bw * bh
    if n < LEAST:
        return None
    try:
        a = np.stack([_plane(planes[c], width * height).reshape(height, width) for c in range(channels)], -1)
    except _Plain:
        return None
    if a.min() < 0 or a.max() > 255:
        return None
    # (past the edge, the nearest texel inside)
    a = a[np.minimum(np.arange(bh * 4), height - 1)][:, np.minimum(np.arange(bw * 4), width - 1)]
    a = a.reshape(bh, 4, bw, 4, channels).transpose(0, 2, 1, 3, 4).reshape(n, 16, channels)
    return _together(lambda t: _encode(kind, t), n, a).tobytes()


# ---- h3x_native.py ----

def dxn_to_dxt5(rows):
    n = len(rows) // 16
    if n < LEAST or len(rows) % 16:
        return None

    def some(b):
        v = _alpha(b)
        hi, lo = v.max(1), v.min(1)
        c0, c1 = _to565(np.stack([hi] * 3, 1)), _to565(np.stack([lo] * 3, 1))
        p = _colour_palette(c0, c1, np.ones(len(b), bool))
        greys = (p[:, :, 0] + 2 * p[:, :, 1] + p[:, :, 2] + 2) >> 2
        codes = np.abs(v[:, :, None] - greys[:, None, :]).argmin(2)
        codes[c0 == c1] = 0
        return np.concatenate([b[:, 8:16], _ends_bytes(c0, c1), _words(codes, 2, 4)], 1)
    return _together(some, n, np.frombuffer(bytes(rows), np.uint8).reshape(n, 16)).tobytes()


def dxt_alpha_opaque(rows, name):
    n = len(rows) // 16
    if n < LEAST or len(rows) % 16 or name == "DXT3":
        return None
    b = np.frombuffer(bytes(rows), np.uint8).reshape(n, 16)
    return bool((_alpha(b[:LEAST]) == 255).all()) and all((_alpha(b[i:i + BATCH]) == 255).all() for i in range(0, n, BATCH))


def dxt_to_dxt1(rows):
    n = len(rows) // 16
    if n < LEAST or len(rows) % 16:
        return None
    b = np.frombuffer(bytes(rows), np.uint8).reshape(n, 16)
    c0, c1 = _ends(b[:, 8:12])
    word = np.frombuffer(b[:, 12:16].tobytes(), "<u4")
    word = np.where(c0 == c1, 0, np.where(c0 < c1, word ^ 0x55555555, word)).astype("<u4")
    return np.concatenate([_ends_bytes(np.maximum(c0, c1), np.minimum(c0, c1)),
                           np.frombuffer(word.tobytes(), np.uint8).reshape(n, 4)], 1).tobytes()


def swizzle_order(width, height):
    """h3x_native.swizzle_order's list, or None"""
    if width * height < 256:
        return None
    x, y = np.arange(width)[None, :], np.arange(height)[:, None]
    place, shift, bit = np.zeros((height, width), np.int64), 0, 0
    while (1 << bit) < width or (1 << bit) < height:
        if (1 << bit) < width:
            place = place | ((x >> bit) & 1) << shift
            shift += 1
        if (1 << bit) < height:
            place = place | ((y >> bit) & 1) << shift
            shift += 1
        bit += 1
    order = np.zeros(width * height, np.int64)
    order[place.ravel()] = np.arange(width * height)
    return order.tolist()


# ---- h3x_display.py ----

_tables = []


def _display_tables(gamma):
    """255 * (v / 255) ^ gamma for every colour a palette can hold: whole numbers, halves and thirds. (By Python's own power:
    numpy's differs from it in the last bit on some processors.)"""
    if not _tables:
        for part in (1.0, 2.0, 3.0):
            _tables.append(np.array([255.0 * ((k / part) / 255.0) ** gamma for k in range(int(255 * part) + 1)]))
    return _tables


def _pairwise(v):
    r = [v[:, j] + v[:, j + 8] for j in range(8)]
    return ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]))


def _pack(e):
    q = np.minimum(np.maximum(np.rint(e), 0.0), 255.0)
    r, g, b = (np.rint(q[:, c] * top / 255.0).astype(np.int32) for c, top in ((0, 31.0), (1, 63.0), (2, 31.0)))
    return r << 11 | g << 5 | b


def _display(b, dxt1, gamma, tables):
    """h3x_display._block: 8 bytes a block -> 8 bytes a block"""
    one, two, three = _display_tables(gamma)
    c0, c1 = _ends(b)
    four = c0 > c1 if dxt1 else np.ones(len(b), bool)
    codes = _codes(b[:, 4:8], 2)
    hole = ~four[:, None] & (codes == 3)
    e0, e1, f = _expand(c0), _expand(c1), four[:, None]
    palette = np.stack([one[e0], one[e1], np.where(f, three[2 * e0 + e1], two[e0 + e1]), np.where(f, three[e0 + 2 * e1], 0.0)], 1)
    target = np.take_along_axis(palette, codes[:, :, None], 1)
    solid = 16 - hole.sum(1)
    count = np.where(hole, 0.0, 1.0)
    (w0_four, w1_four), (w0_three, w1_three) = tables
    w0_table, w1_table = np.where(f, np.array(w0_four), np.array(w0_three)), np.where(f, np.array(w1_four), np.array(w1_three))
    for _ in range(2):
        w0 = np.where(hole, 0.0, np.take_along_axis(w0_table, codes, 1))
        w1 = np.where(hole, 0.0, np.take_along_axis(w1_table, codes, 1))
        a, m, c = _pairwise(w0 * w0), _pairwise(w0 * w1), _pairwise(w1 * w1)
        r0, r1, mean = w0[:, 0, None] * target[:, 0], w1[:, 0, None] * target[:, 0], count[:, 0, None] * target[:, 0]
        for i in range(1, 16):
            r0 = r0 + w0[:, i, None] * target[:, i]
            r1 = r1 + w1[:, i, None] * target[:, i]
            mean = mean + count[:, i, None] * target[:, i]
        mean = np.where(solid[:, None] > 0, mean / np.maximum(solid, 1)[:, None], 0.0)
        det = a * c - m * m
        good = np.abs(det) > 1e-6
        det = np.where(good, det, 1.0)[:, None]
        a, m, c = a[:, None], m[:, None], c[:, None]
        n0 = _pack(np.where(good[:, None], (c * r0 - m * r1) / det, mean))
        n1 = _pack(np.where(good[:, None], (a * r1 - m * r0) / det, mean))
        turn = np.where(four, n0 < n1, n0 > n1)
        n0, n1 = np.where(turn, n1, n0), np.where(turn, n0, n1)
        e0, e1 = _expand(n0).astype(np.float64), _expand(n1).astype(np.float64)
        p = np.stack([e0, e1, np.where(f, (2.0 * e0 + e1) / 3.0, (e0 + e1) / 2.0), np.where(f, (e0 + 2.0 * e1) / 3.0, 0.0)], 1)
        d = target[:, :, None, :] - p[:, None, :, :]
        d = (d[..., 0] * d[..., 0] + d[..., 1] * d[..., 1]) + d[..., 2] * d[..., 2]
        d[:, :, 3] = np.where(f, d[:, :, 3], np.inf)
        codes = np.where(hole, 3, np.where((n0 == n1)[:, None], 0, d.argmin(2))).astype(np.int32)
    return np.concatenate([_ends_bytes(n0, n1), _words(codes, 2, 4)], 1)


def colour_blocks(data, size, gamma, tables):
    """h3x_display.colour_blocks, or None. tables: ((W0_FOUR, W1_FOUR), (W0_THREE, W1_THREE))"""
    n = len(data) // size
    if n < LEAST:
        return None
    raw = np.frombuffer(bytes(data), np.uint8).reshape(n, size).copy()
    halves = np.frombuffer(raw[:, size - 8:].tobytes(), "<u8")
    found, where = np.unique(halves, return_inverse=True)
    new = _together(lambda b: _display(b, size == 8, gamma, tables), len(found), np.frombuffer(found.tobytes(), np.uint8).reshape(-1, 8))
    raw[:, size - 8:] = new[where.ravel()]
    return raw.tobytes()


# ---- h3x_lightmap.py ----

def _floats(plane):
    return np.array(plane, np.float64)      # (a copy: fill() writes in it)


def layer(data, width, height):
    """decode's four planes of a DXT5 level as arrays of bytes (a whole level's lighting in lists takes a gigabyte), or None"""
    bw, bh = (width + 3) // 4, (height + 3) // 4
    if bw * bh < LEAST or len(data) < bw * bh * 16:
        return None
    blocks, out = np.frombuffer(bytes(data[:bw * bh * 16]), np.uint8).reshape(bh, bw, 16), np.empty((4, bh * 4, bw * 4), np.uint8)
    rows = max(1, BATCH // bw)
    for y in range(0, bh, rows):
        texels = _texels("dxt5", blocks[y:y + rows].reshape(-1, 16))
        out[:, y * 4:(y + rows) * 4] = texels.reshape(-1, bw, 4, 4, 4).transpose(4, 0, 2, 1, 3).reshape(4, -1, bw * 4)
    return [plane.ravel() for plane in out[:, :height, :width]]


def constant_term(a, b, factor):
    """h3x_lightmap.constant_term's three planes and cover, as lists if a and b, the planes of the two layers, are lists"""
    lists = isinstance(a[0], list)
    alpha = _floats(a[3]) * _floats(b[3])
    planes = [np.maximum(0.0, ((_floats(a[c]) + _floats(b[c])) * (2.0 / 255.0) - 2.0) * alpha * factor) for c in range(3)]
    cover = (alpha != 0).astype(np.uint8)
    return ([plane.tolist() for plane in planes], cover.tolist()) if lists else (planes, cover)


def reduce(planes, cover, width, height, shift):
    step, w, h = 1 << shift, width >> shift, height >> shift
    used = np.asarray(cover, np.int64).reshape(height, width)[:h * step, :w * step].reshape(h, step, w, step).sum((1, 3))
    out = []
    for plane in planes:
        rows = _sum(_floats(plane).reshape(height, width)[:h * step, :w * step].reshape(-1, step)).reshape(h, step, w)
        total = np.zeros((h, w))
        for k in range(step):
            total = total + rows[:, k]
        out.append(np.where(used > 0, total / np.maximum(used, 1), 0.0).ravel().tolist())
    return out, (used > 0).astype(np.int64).ravel().tolist(), w, h


def fill(planes, cover, width, height, passes):
    held = np.array(cover, np.int64).reshape(height, width) != 0
    planes = [_floats(plane).reshape(height, width) for plane in planes]

    def beside(a):
        """a's texels to the left, to the right, above and below; nothing (0) past the edge"""
        p = np.pad(a, 1)
        return np.stack([p[1:-1, :-2], p[1:-1, 2:], p[:-2, 1:-1], p[2:, 1:-1]], -1)
    for _ in range(passes):
        near = beside(held)
        count = near.sum(-1)
        ys, xs = np.nonzero(~held & (count > 0))
        for plane in planes:
            plane[ys, xs] = _sum(np.where(near[ys, xs], beside(plane)[ys, xs], 0.0)) / count[ys, xs]
        held = held.copy()
        held[ys, xs] = True
    return [plane.ravel().tolist() for plane in planes]


def halve_light(planes, width, height):
    w, h = max(width >> 1, 1), max(height >> 1, 1)
    x, y = 2 * np.arange(w), 2 * np.arange(h)[:, None]
    x0, x1, y0, y1 = np.minimum(x, width - 1), np.minimum(x + 1, width - 1), np.minimum(y, height - 1), np.minimum(y + 1, height - 1)
    out = []
    for plane in planes:
        p = _floats(plane).reshape(height, width)
        out.append(((p[y0, x0] + p[y0, x1] + p[y1, x0] + p[y1, x1]) * 0.25).ravel().tolist())
    return out, w, h
