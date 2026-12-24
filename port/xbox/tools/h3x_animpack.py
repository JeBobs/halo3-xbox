#!/usr/bin/env python3
"""Packs a converted map's animations into codec 9, losslessly (the same keys come back on the console), or with
--lossy into codec 10 where that is smaller.

    h3x_animpack.py <converted.map> <out.map> [--lossy DEGREES] [--salt-file FILE | --disc DIR] [--no-pack]
                    [--no-share] [--report FILE]

Halo 3's most used animation codec (3, "8-byte quantized rotation only") stores every animated bone's rotation in
every frame as four 16-bit numbers. Most bones move little in one animation, so their numbers span a small range.
Codec 9 keeps, for each rotation track, the four smallest values and the bits each component's range needs, then
the values less those minimums, bit-packed (little-endian bit order, key after key). The console rebuilds the
8-byte key bit for bit and decodes it with the game's own codec 3 arithmetic (port: animations/codecs/
packed_rotation_codec.h), so every pose is the same as before. Positions and scales stay as codec 3 has them.

Also (unless --no-share): two members of one animation graph whose data is the same byte for byte share one copy
(the console's loader byte-swaps a resource's data once per place: resource_swap.cpp claim_paged).

Only the pages that hold animations are rewritten; every other page keeps its bytes and its deflate stream
(h3x_resources.keep_pages). With --no-pack --no-share the output is the input, byte for byte (the self-test).

Codec 10 (--lossy 0.1: a bone within 0.1 degree and 0.5 mm of codec 3's at every frame; first-person graphs a quarter
of that) keeps only the keys a straight blend of their neighbours does not reproduce, each in fewer bits; positions
and scales on a grid. Its numbers are worked out in plain Python with float32 arithmetic step by step, so every
computer makes the same bytes.

Codec 9 data (big-endian in the map, as all of it; the console's loader swaps it like codec 3's):
  +0x00  the 12-byte codec header (codec 9, rotation / translation / scale counts, error, playback rate)
  +0x0c  translation offset, scale offset, rotation stride (codec 3's: keys x 8), translation stride, scale stride
  +0x20  one 16-byte record a rotation track: four int16 minimums, the uint32 offset of its bits (from +0x00),
         four uint8 widths (0..16)
  then each track's bits (byte-aligned), 4 bytes of padding (the decoder reads 32 bits at a time), the translations
  and the scales (each 4-byte aligned).
"""

import argparse
import hashlib
import math
import os
import struct
import sys
import time
from array import array
from collections import Counter, defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.environ.get("H3X_TOOLS") or HERE     # (beside h3x_resources.py in port/xbox/tools)
sys.path.insert(0, TOOLS)
import h3x_hash  # noqa: E402
import h3x_resources as R  # noqa: E402
from h3x_map import MapError, MapFile  # noqa: E402

CODEC_QUANTIZED = 3
CODEC_PACKED = 9
MEMBER_SIZE = 0x30
TRACK = struct.Struct(">4hI4B")
DATA_ALIGNMENT = 16


def round_up(n, a):
    return (n + a - 1) // a * a


# ---- codec 9 ----

def pack_section(section):
    """A codec 3 section -> its codec 9 form, or None when that is not smaller (or the section is not one this
    knows). Every key is decoded back and compared before it is returned."""
    if len(section) < 0x20 or section[0] != CODEC_QUANTIZED:
        return None
    rotations, translations, scales = section[1], section[2], section[3]
    toff, soff, rstride, tstride, sstride = struct.unpack_from(">iiiii", section, 0x0c)
    if rstride <= 0 or rstride % 8 or 0x20 + rotations * rstride > len(section):
        return None
    if translations and (toff < 0 or toff + translations * tstride > len(section) or tstride % 4):
        return None
    if scales and (soff < 0 or soff + scales * sstride > len(section) or sstride % 4):
        return None
    # every byte of the section must be in the header, a rotation, a translation or a scale (or zero)
    used = bytearray(len(section))
    used[0:0x20 + rotations * rstride] = b"\1" * (0x20 + rotations * rstride)
    if translations:
        used[toff:toff + translations * tstride] = b"\1" * (translations * tstride)
    if scales:
        used[soff:soff + scales * sstride] = b"\1" * (scales * sstride)
    if any(section[i] for i in range(len(section)) if not used[i]):
        return None
    keys = rstride // 8
    records, streams = [], []
    for r in range(rotations):
        values = array("h", section[0x20 + r * rstride:0x20 + (r + 1) * rstride])
        values.byteswap()
        minimums, widths = [], []
        for c in range(4):
            component = values[c::4]
            low = min(component)
            minimums.append(low)
            widths.append((max(component) - low).bit_length())
        key_bits = sum(widths)
        acc = 0
        position = 0
        for f in range(keys):
            base = f * 4
            for c in range(4):
                if widths[c]:
                    acc |= (values[base + c] - minimums[c]) << position
                    position += widths[c]
        stream = acc.to_bytes((position + 7) // 8, "little")
        # decode back
        number = int.from_bytes(stream, "little")
        position = 0
        for f in range(keys):
            for c in range(4):
                mask = (1 << widths[c]) - 1
                if minimums[c] + ((number >> position) & mask) != values[f * 4 + c]:
                    raise MapError("codec 9: a key did not decode to itself")
                position += widths[c]
        records.append((minimums, widths))
        streams.append(stream)
    out = bytearray(section[0:0x20])
    out[0] = CODEC_PACKED
    out += bytes(rotations * TRACK.size)
    offsets = []
    for stream in streams:
        offsets.append(len(out))
        out += stream
    out += bytes(4)
    out += bytes(round_up(len(out), 4) - len(out))
    new_toff = len(out)
    if translations:
        out += section[toff:toff + translations * tstride]
    out += bytes(round_up(len(out), 4) - len(out))
    new_soff = len(out)
    if scales:
        out += section[soff:soff + scales * sstride]
    # (an empty array's offset is where it would start, as codec 3 has it: the loader checks it against the section)
    struct.pack_into(">iiiii", out, 0x0c, new_toff, new_soff, rstride, tstride, sstride)
    for r, ((minimums, widths), offset) in enumerate(zip(records, offsets)):
        TRACK.pack_into(out, 0x20 + r * TRACK.size, *minimums, offset, *widths)
    if len(out) >= len(section):
        return None
    return bytes(out)


def unpack_key(section9, track, frame):
    """The 8-byte key (as four int16) of a codec 9 section, as the console rebuilds it."""
    *minimums, offset, w0, w1, w2, w3 = TRACK.unpack_from(section9, 0x20 + track * TRACK.size)
    widths = (w0, w1, w2, w3)
    position = frame * sum(widths)
    key = []
    for c in range(4):
        start = offset + (position >> 3)
        word = int.from_bytes(section9[start:start + 4], "little")
        key.append(minimums[c] + ((word >> (position & 7)) & ((1 << widths[c]) - 1)))
        position += widths[c]
    return key


# ---- codec 10 (lossy) ----
#
# Within a tolerance checked at every frame, against codec 3's own key: a rotation channel keeps the keys the straight
# blend of its neighbours does not reproduce (the console blends codec 3's unpacked components and normalises), each
# component (value - minimum) >> shift in the bits its range needs (the shift's rounding alone within a third of the
# tolerance); translations and scales on a grid from `low` at `step` (rounding within a third), keys kept the same way.
# Layout: lossy_codec.h (port/xbox/override/include/animations/codecs). First-person graphs get a quarter of the
# tolerance (their bones are next to the eye).

CODEC_LOSSY = 10
ROT_RECORD = struct.Struct(">4hII4BB3x")
TRANS_RECORD = struct.Struct(">4fII3B5x")
SCALE_RECORD = struct.Struct(">2fIIB3x")
KEY_UNIT = 128.00390625 / 4194304.0      # codec 3's unpack: a component k is k * this (VPACK_NORMSHORT4, scale, bias)
WORLD_UNIT_MM = 3048.0


def is_first_person(name):
    n = name.lower().replace("/", "\\")
    return "\\fp\\" in n or "\\fp_" in n or n.endswith("\\fp") or "first_person" in n


def lossy_tolerances(name, degrees):
    """(rotation degrees, translation world units, scale) for a graph: 0.1 degree goes with 0.5 mm and 0.002."""
    f = 0.25 if is_first_person(name) else 1.0
    return degrees * f, degrees * 5.0 / WORLD_UNIT_MM * f, degrees * 0.02 * f


def f32(x):
    """x rounded to float32, as a float32 operation done exactly and then rounded (double has more than 2 x 24 + 2
    bits, so for + - * / this is the float32 result)."""
    try:
        return _F32.unpack(_F32.pack(x))[0]
    except OverflowError:
        return math.copysign(math.inf, x)


_F32 = struct.Struct("<f")


def _div(a, b):
    """a / b as IEEE arithmetic has it (b may be 0: nan or an infinity, where Python raises)."""
    if b == 0.0:
        if a == 0.0 or a != a:
            return math.nan
        return math.copysign(math.inf, a) * math.copysign(1.0, b)
    return a / b


def _normalized(v):
    """v over its length (the squares summed in order)."""
    s = v[0] * v[0]
    for x in v[1:]:
        s = s + x * x
    n = math.sqrt(s)
    return [_div(x, n) for x in v]


def _dot(a, b):
    s = a[0] * b[0]
    for i in range(1, len(a)):
        s = s + a[i] * b[i]
    return s


def _clip_unit(x):
    return x if x != x else min(max(x, -1.0), 1.0)


def _lowest(values):
    """The smallest of the values; nan if any is nan."""
    low = None
    for x in values:
        if low is None or x != x or (low == low and x < low):
            low = x
    return low


def _greedy(frames, decode_ok):
    """The kept frames: from each kept one, as far ahead as decoding the frames between from the two ends is within
    the tolerance (decode_ok(a, b))."""
    kept = [0]
    a = 0
    while a < frames - 1:
        best = a + 1
        b = a + 2
        while b < frames:
            if not decode_ok(a, b):
                break
            best = b
            b += 1
        kept.append(best)
        a = best
    return kept


def _weights(a, b, first, last):
    """[(frame, t, 1 - t)] for frames first..last between kept frames a and b, as float32."""
    d = float(b - a)
    out = []
    for frame in range(first, last + 1):
        t = f32((frame - a) / d)
        out.append((frame, t, f32(1.0 - t)))
    return out


def _mask_bytes(kept, frames):
    if len(kept) == frames:
        return b""
    mask = bytearray((frames + 31) // 32 * 4)
    for f in kept:
        mask[f >> 3] |= 1 << (f & 7)
    return bytes(mask)


def _pack_bits(values, widths):
    """values: rows of integers (one row a key) -> bytes, key after key, component after component, lowest bit first."""
    acc = 0
    position = 0
    for row in values:
        for v, w in zip(row, widths):
            if w:
                acc |= int(v) << position
                position += w
    return acc.to_bytes((position + 7) // 8, "little")


def _rotation_channel(raw, tol_deg):
    """raw: codec 3 keys, [c0, c1, c2, c3] a frame -> (minimums, widths, shift, kept frames, stored rows, worst error)."""
    keys = len(raw)
    unit = f32(KEY_UNIT)
    orig_n = [_normalized([f32(float(x) * unit) for x in row]) for row in raw]
    cos_full = math.cos(math.radians(tol_deg) / 2)
    cos_third = math.cos(math.radians(tol_deg / 3) / 2)
    lows = [min(row[c] for row in raw) for c in range(4)]
    recon, shift = raw, 0
    for s in range(7, 0, -1):
        step = float(1 << s)
        r = []
        for row in raw:
            out = []
            for c in range(4):
                v = lows[c] + (round((row[c] - lows[c]) / step) << s)
                if v > 32767:
                    v -= 1 << s
                out.append(v)
            r.append(out)
        if all(_dot(_normalized([float(x) for x in row]), on) >= cos_third for row, on in zip(r, orig_n)):
            recon, shift = r, s
            break
    dq = [[f32(float(x) * unit) for x in row] for row in recon]

    def decoded(a, b, t, u):
        qa, qb = dq[a], dq[b]
        return [f32(f32(qb[c] * t) + f32(qa[c] * u)) for c in range(4)]

    def decode_ok(a, b):
        for frame, t, u in _weights(a, b, a + 1, b - 1):
            if not _dot(_normalized(decoded(a, b, t, u)), orig_n[frame]) >= cos_full:
                return False
        return True

    kept = _greedy(keys, decode_ok) if keys > 2 else list(range(keys))
    k = [recon[f] for f in kept]
    minimums = [min(row[c] for row in k) for c in range(4)]
    stored = [[(row[c] - minimums[c]) >> shift for c in range(4)] for row in k]
    widths = [max(row[c] for row in stored).bit_length() for c in range(4)]
    # the worst error, decoded as the console decodes, at every frame
    worst = 0.0
    for i in range(len(kept) - 1):
        a, b = kept[i], kept[i + 1]
        low = _lowest(_clip_unit(_dot(_normalized(decoded(a, b, t, u)), orig_n[frame]))
                      for frame, t, u in _weights(a, b, a, b))
        w = math.degrees(2 * math.acos(low))
        if w > worst:
            worst = w
    if len(kept) == 1:
        v = _normalized(dq[0])
        worst = math.degrees(2 * math.acos(_lowest(_clip_unit(_dot(on, v)) for on in orig_n)))
    return minimums, widths, shift, kept, stored, worst


def _linear_channel(values, tol, components):
    """values: float32 rows -> (lows, step, widths, kept, stored rows, worst distance) or None."""
    keys = len(values)
    step = f32(2.0 * tol / (3.0 * math.sqrt(components)))
    lows = [min(row[c] for row in values) for c in range(components)]
    q = [[round((row[c] - lows[c]) / step) for c in range(components)] for row in values]
    # float32, as the console: low + (float)q * step
    recon = [[f32(lows[c] + f32(f32(float(qr[c])) * step)) for c in range(components)] for qr in q]

    def distance(v, frame):
        o = values[frame]
        d = v[0] - o[0]
        s = d * d
        for c in range(1, components):
            d = v[c] - o[c]
            s = s + d * d
        return math.sqrt(s)

    def decode_ok(a, b):
        ra, rb = recon[a], recon[b]
        diff = [f32(rb[c] - ra[c]) for c in range(components)]
        for frame, t, _ in _weights(a, b, a + 1, b - 1):
            if not distance([f32(f32(diff[c] * t) + ra[c]) for c in range(components)], frame) <= tol:
                return False
        return True

    if not all(distance(recon[frame], frame) <= tol for frame in range(keys)):
        return None
    kept = _greedy(keys, decode_ok) if keys > 2 else list(range(keys))
    stored = [q[f] for f in kept]
    base = [min(row[c] for row in stored) for c in range(components)]
    # the grid starts at the smallest kept value
    lows = [f32(lows[c] + f32(f32(float(base[c])) * step)) for c in range(components)]
    stored = [[row[c] - base[c] for c in range(components)] for row in stored]
    recon2 = [[f32(lows[c] + f32(f32(float(row[c])) * step)) for c in range(components)] for row in stored]
    widths = [max(row[c] for row in stored).bit_length() for c in range(components)]
    if max(widths) > 16:
        return None
    full = [recon2[0]] * keys
    for i in range(len(kept) - 1):
        a, b = kept[i], kept[i + 1]
        ra, rb = recon2[i], recon2[i + 1]
        diff = [f32(rb[c] - ra[c]) for c in range(components)]
        for frame, t, _ in _weights(a, b, a, b):
            full[frame] = [f32(f32(diff[c] * t) + ra[c]) for c in range(components)]
    worst = max(distance(full[frame], frame) for frame in range(keys))
    if worst > tol * 1.0001:
        return None
    return list(lows), float(step), widths, kept, stored, worst


def _finite(values):
    return all(x == x and x not in (math.inf, -math.inf) for x in values)


def lossy_section(section, tolerances, stats):
    """A codec 3 section -> its codec 10 form, or None (not smaller, or a channel this cannot keep within the
    tolerance)."""
    if len(section) < 0x20 or section[0] != CODEC_QUANTIZED:
        return None
    rot_tol, trans_tol, scale_tol = tolerances
    rotations, translations, scales = section[1], section[2], section[3]
    toff, soff, rstride, tstride, sstride = struct.unpack_from(">iiiii", section, 0x0c)
    if rstride < 0 or rstride % 8 or tstride % 12 or sstride % 4:
        return None
    rkeys, tkeys, skeys = rstride // 8, tstride // 12, sstride // 4
    if (rotations and rkeys < 1) or (translations and tkeys < 1) or (scales and skeys < 1):
        return None
    if 0x20 + rotations * rstride > len(section) or (translations and toff + translations * tstride > len(section)) \
            or (scales and soff + scales * sstride > len(section)):
        return None
    rot, trans, scl = [], [], []
    worst = [0.0, 0.0, 0.0]
    for r in range(rotations):
        flat = struct.unpack_from(f">{rkeys * 4}h", section, 0x20 + r * rstride)
        raw = [list(flat[i:i + 4]) for i in range(0, len(flat), 4)]
        minimums, widths, shift, kept, stored, w = _rotation_channel(raw, rot_tol)
        if w > rot_tol * 1.0001:
            return None
        worst[0] = max(worst[0], w)
        rot.append((minimums, widths, shift, _mask_bytes(kept, rkeys), _pack_bits(stored, widths), len(kept)))
    for n in range(translations):
        flat = struct.unpack_from(f">{tkeys * 3}f", section, toff + n * tstride)
        if not _finite(flat):
            return None
        c = _linear_channel([list(flat[i:i + 3]) for i in range(0, len(flat), 3)], trans_tol, 3)
        if c is None:
            return None
        lows, step, widths, kept, stored, w = c
        worst[1] = max(worst[1], w)
        trans.append((lows, step, widths, _mask_bytes(kept, tkeys), _pack_bits(stored, widths), len(kept)))
    for n in range(scales):
        flat = struct.unpack_from(f">{skeys}f", section, soff + n * sstride)
        if not _finite(flat):
            return None
        c = _linear_channel([[x] for x in flat], scale_tol, 1)
        if c is None:
            return None
        lows, step, widths, kept, stored, w = c
        worst[2] = max(worst[2], w)
        scl.append((lows, step, widths, _mask_bytes(kept, skeys), _pack_bits(stored, widths), len(kept)))
    trans_at = 0x20 + rotations * ROT_RECORD.size
    scale_at = trans_at + translations * TRANS_RECORD.size
    out = bytearray(section[0:0x20])
    out[0] = CODEC_LOSSY
    struct.pack_into(">ii", out, 0x0c, trans_at, scale_at)
    out += bytes(scale_at + scales * SCALE_RECORD.size - 0x20)
    places = []
    for kind in (rot, trans, scl):
        for channel in kind:
            mask, bits = channel[3], channel[4]
            mask_at = 0
            if mask:
                out += bytes(round_up(len(out), 4) - len(out))
                mask_at = len(out)
                out += mask
            bits_at = len(out)
            out += bits
            places.append((mask_at, bits_at))
    out += bytes(4)
    out += bytes(round_up(len(out), 4) - len(out))
    i = 0
    for r, (minimums, widths, shift, _, _, _) in enumerate(rot):
        mask_at, bits_at = places[i]
        i += 1
        ROT_RECORD.pack_into(out, 0x20 + r * ROT_RECORD.size, *minimums, bits_at, mask_at, *widths, shift)
    for n, (lows, step, widths, _, _, _) in enumerate(trans):
        mask_at, bits_at = places[i]
        i += 1
        TRANS_RECORD.pack_into(out, trans_at + n * TRANS_RECORD.size, *lows, step, bits_at, mask_at, *widths)
    for n, (lows, step, widths, _, _, _) in enumerate(scl):
        mask_at, bits_at = places[i]
        i += 1
        SCALE_RECORD.pack_into(out, scale_at + n * SCALE_RECORD.size, lows[0], step, bits_at, mask_at, widths[0])
    if len(out) >= len(section):
        return None
    stats["codec 10 rotation keys kept"] += sum(c[5] for c in rot)
    stats["codec 10 rotation keys"] += rotations * rkeys
    stats["codec 10 translation keys kept"] += sum(c[5] for c in trans)
    stats["codec 10 translation keys"] += translations * tkeys
    stats["worst rotation error (0.001 degree)"] = max(stats["worst rotation error (0.001 degree)"],
                                                       int(worst[0] * 1000 + 0.5))
    stats["worst translation error (0.001 mm)"] = max(stats["worst translation error (0.001 mm)"],
                                                      int(worst[1] * WORLD_UNIT_MM * 1000 + 0.5))
    return bytes(out)


# ---- the map's animation resources ----

class Member:
    __slots__ = ("index", "at", "frames", "default_size", "compressed", "size", "offset", "place", "rest")


def jmad_resources(m, info_at):
    """resource index -> (members, fixup table address): the group members of each animation resource, with the
    tag offsets a patch writes (sizes in the control data, the data address in the fixup list)."""
    out = {}
    for index in range(m.resources.count):
        record = m.resource(index)
        if not record["valid"] or record["group"] != "jmad":
            continue
        o = m.resources.offset(index)
        control_offset, control_size = struct.unpack_from(">ii", m.tags, o + 0x14)
        root_word, fixup_count, fixup_address = struct.unpack_from(">IiI", m.tags, o + 0x24)
        if root_word >> 29 != 1 or fixup_count <= 0:
            continue
        control = info_at + control_offset
        fixups = {}
        at = fixup_address - m.base
        for k in range(fixup_count):
            location, value = struct.unpack_from(">II", m.tags, at + 8 * k)
            fixups[location] = (value, at + 8 * k + 4)
        root = root_word & 0x1FFFFFFF
        count = struct.unpack_from(">i", m.tags, control + root)[0]
        if count <= 0 or (root + 4) not in fixups or fixups[root + 4][0] >> 29 != 1:
            continue
        elements = fixups[root + 4][0] & 0x1FFFFFFF
        # the part may hold only the members' data: no other fix-up may point into it
        paged = sum(1 for value, _ in fixups.values() if value >> 29 in (2, 3))
        members = []
        for i in range(count):
            mo = control + elements + MEMBER_SIZE * i
            entry = fixups.get(elements + MEMBER_SIZE * i + 0x28)
            size = struct.unpack_from(">i", m.tags, mo + 0x1c)[0]
            if entry is None or size <= 0:
                continue
            if entry[0] >> 29 != 2:
                raise MapError(f"{m.resource_name(record)}: an animation's data is not in the resource's first part")
            mb = Member()
            mb.index, mb.at = i, mo
            mb.frames = struct.unpack_from(">h", m.tags, mo + 8)[0]
            mb.default_size = struct.unpack_from(">H", m.tags, mo + 0x12)[0]
            uncompressed, mb.compressed = struct.unpack_from(">ii", m.tags, mo + 0x14)
            if uncompressed:
                raise MapError(f"{m.resource_name(record)}: an animation with uncompressed data")
            mb.size, mb.offset, mb.place = size, entry[0] & 0x1FFFFFFF, entry[1]
            members.append(mb)
        if paged != len(members):
            continue
        out[index] = (members, fixup_address)
    return out


def new_data(name, members, data, options, stats):
    """Each place an animation's data starts (its old offset in the part) -> (old bytes, new bytes, new compressed
    size). The bytes between the members are padding (zeros, or 0xcd: memory the tools never cleared); no fix-up points
    there (jmad_resources)."""
    out = {}
    for mb in sorted(members, key=lambda x: (x.offset, x.index)):
        if mb.offset + mb.size > len(data):
            raise MapError(f"{name}: an animation runs past its part")
        if mb.offset in out:
            if len(out[mb.offset][0]) != mb.size:
                raise MapError(f"{name}: two animations start at one place with different sizes")
            continue
        blob = bytes(data[mb.offset:mb.offset + mb.size])
        new_blob, new_compressed = blob, mb.compressed
        if options.pack and mb.compressed:
            start = mb.default_size
            section = blob[start:start + mb.compressed]
            if section and section[0] == CODEC_QUANTIZED:
                stats["codec 3 animations"] += 1
                packed = pack_section(section)
                if options.lossy:
                    lossy = lossy_section(section, lossy_tolerances(name, options.lossy), stats)
                    if lossy is not None and (packed is None or len(lossy) < len(packed)):
                        packed = lossy
                        stats["codec 10 (lossy)"] += 1
                        if is_first_person(name):
                            stats["codec 10, first person (a quarter of the tolerance)"] += 1
                if packed is not None:
                    padded = packed + bytes(round_up(len(packed), 4) - len(packed))
                    new_blob = blob[:start] + padded + blob[start + mb.compressed:]
                    new_compressed = len(padded)
                    stats["packed"] += 1
                    stats["codec 3 bytes before"] += len(section)
                    stats["codec 9 bytes after"] += len(padded)
        out[mb.offset] = (blob, new_blob, new_compressed)
    return out


def _new_data(job):
    """new_data() in a process of its own -> (its result, its counts)."""
    stats = Counter()
    return new_data(*job, stats), stats


def place(members, blobs, share, stats, slots=None):
    """A part's new bytes and the words of its members (tag offset -> value). With `slots` (old offset -> bytes, the
    same for every resource of a shared fix-up list) each animation goes in its slot; else one after another, and with
    `share` an animation whose old bytes are another's points at that one's."""
    out = bytearray()
    where = {}
    by_content = {}
    last = max(blobs) if blobs else None
    for offset in sorted(blobs):
        old_blob, new_blob, compressed = blobs[offset]
        digest = hashlib.sha1(old_blob).digest()
        if share and slots is None and digest in by_content:
            where[offset] = by_content[digest]
            stats["animations sharing another's data"] += 1
            stats["bytes shared"] += len(new_blob)
            continue
        out += bytes(round_up(len(out), DATA_ALIGNMENT) - len(out))
        where[offset] = len(out)
        by_content[digest] = len(out)
        out += new_blob
        if slots is not None and offset != last:
            out += bytes(slots[offset] - len(new_blob))
    words = {}
    for mb in members:
        old_blob, new_blob, compressed = blobs[mb.offset]
        words[mb.at + 0x18] = struct.pack(">i", compressed)
        words[mb.at + 0x1c] = struct.pack(">i", len(new_blob))
        words[mb.place] = struct.pack(">I", (2 << 29) | where[mb.offset])
    return bytes(out), words


def would_share(blobs):
    digests = [hashlib.sha1(old).digest() for old, _, _ in blobs.values()]
    return len(set(digests)) != len(digests)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--disc", help="where default.xex and default.pe are (else $HALO3_DISC, or halo3-disc near the map)")
    parser.add_argument("--salt-file", help="the 34 bytes the page checksums start from, in a file, instead of --disc")
    parser.add_argument("--no-pack", dest="pack", action="store_false")
    parser.add_argument("--no-share", dest="share", action="store_false")
    parser.add_argument("--level", type=int, default=9)
    parser.add_argument("--lossy", type=float, default=0.0,
                        help="codec 10: degrees a bone may be off (0.1 = 0.1 degree, 0.5 mm; first person a quarter)")
    parser.add_argument("--jobs", type=int, default=1, help="processes for the packing (the same bytes with any number)")
    parser.add_argument("--report")
    options = parser.parse_args()
    options.keep_pages = True
    lines = []

    def log(text):
        lines.append(text)
        print(text, flush=True)

    started = time.time()
    m = MapFile(options.input)
    salt = h3x_hash.find_salt(os.path.join(options.disc, "default.xex") if options.disc else None,
                              os.path.join(options.disc, "default.pe") if options.disc else None, options.salt_file,
                              near=(os.path.dirname(os.path.abspath(options.input)),))
    sources = R.Sources(m, os.path.dirname(os.path.abspath(options.input)), salt)
    parts, owners = R.collect_parts(m)
    R.assign_classes(m, parts, options)
    pages = R.keep_pages(m, parts, sources, lambda text: None)
    size, _, _, address, _ = struct.unpack_from(">iIIII", m.tags, m.zone + 0x13C)
    info_at = m.at(address, size)
    resources = jmad_resources(m, info_at)
    stats = Counter()
    new_part = {}
    # Resources whose control data share one fix-up list (the same data addresses) are rewritten together: every one
    # of them gets the same layout, each animation in a slot as large as its largest new form in the group. A group
    # is left as it is if a resource of it has no part here, two share a part, or they do not start their animations
    # at the same places.
    table_resources = defaultdict(list)
    for index, (members, table) in resources.items():
        table_resources[table].append(index)
    groups = defaultdict(list)
    for part in parts:
        if part.tier != 0 or part.resource not in resources or part.length == 0:
            continue
        groups[resources[part.resource][1]].append(part)
    jobs = [(part.name, resources[part.resource][0],
             bytes(pages[part.new_page].data[part.new_offset:part.new_offset + part.length]), options)
            for group in groups.values() for part in group]
    if options.jobs > 1 and len(jobs) > 8:
        import multiprocessing
        with multiprocessing.Pool(options.jobs) as pool:
            packed = pool.map(_new_data, jobs, chunksize=1)
    else:
        packed = [_new_data(job) for job in jobs]
    for _, counts in packed:
        for what, count in counts.items():
            stats[what] = max(stats[what], count) if what.startswith("worst") else stats[what] + count
    packed = iter(packed)
    merged = {}
    for table, group in groups.items():
        blobs = {part.resource: next(packed)[0] for part in group}
        stats["animation parts"] += len(group)
        stats["animation bytes before"] += sum(part.length for part in group)
        changed = any(old != new for b in blobs.values() for old, new, _ in b.values())
        if len(group) == 1 and options.share and would_share(blobs[group[0].resource]):
            changed = True
        # one layout for the group: the same places, a part each, and every resource of the list that has no part
        # here left pointing where it did
        usable = (len({(p.page, p.offset) for p in group}) == len(group)
                  and len({tuple(sorted(b)) for b in blobs.values()}) == 1)
        results, words = {}, {}
        if changed and usable:
            if any(part.size_record >= 0 for part in group):
                raise MapError(f"{group[0].name}: its part has a size record (a split part): not a layout this tool "
                               "rewrites")
            slots = None
            if len(group) > 1:
                offsets = next(iter(blobs.values())).keys()
                slots = {o: max(len(b[o][1]) for b in blobs.values()) for o in offsets}
            for part in group:
                out, part_words = place(resources[part.resource][0], blobs[part.resource], options.share,
                                        Counter() if len(group) > 1 else stats, slots)
                results[part.resource] = out
                for position, value in part_words.items():
                    if words.setdefault(position, value) != value:
                        usable = False
            absent = set(table_resources[table]) - {p.resource for p in group}
            if absent:
                for index in absent:
                    for mb in resources[index][0]:
                        if words.get(mb.place, bytes(m.tags[mb.place:mb.place + 4])) != bytes(m.tags[mb.place:mb.place + 4]):
                            usable = False
        if len(group) > 1 or set(table_resources[table]) - {p.resource for p in group}:
            stats["resources sharing a fix-up list"] += len(group)
            if changed and not usable:
                stats["... left as they are"] += len(group)
        if not changed or not usable:
            stats["animation bytes after"] += sum(part.length for part in group)
            continue
        for part in group:
            new_part[(part.page, part.offset)] = results[part.resource]
            stats["animation bytes after"] += len(results[part.resource])
        for position, value in words.items():
            if merged.setdefault(position, value) != value:
                raise MapError(f"{group[0].name}: two groups want one word of the tags different")
    tag_patches = sorted((position, value) for position, value in merged.items()
                         if bytes(m.tags[position:position + 4]) != value)

    # rewrite the pages that hold changed parts
    old_page_sizes = {i: p.size for i, p in enumerate(pages)}
    by_page = defaultdict(list)
    for part in parts:
        by_page[part.new_page].append(part)
    changed_pages = 0
    for index, page_parts in by_page.items():
        changed = [p for p in page_parts if new_part.get((p.page, p.offset)) is not None]
        if not changed:
            continue
        page = pages[index]
        old = page.data
        order = sorted({p.new_offset for p in page_parts})
        groups = defaultdict(list)
        for p in page_parts:
            groups[p.new_offset].append(p)
        data = bytearray()
        moved = {}
        for offset in order:
            group = groups[offset]
            first = group[0]
            replacement = new_part.get((first.page, first.offset))
            body = replacement if replacement is not None else old[offset:offset + first.length]
            for p in group:
                if p.length != first.length:
                    raise MapError(f"page {index}: two parts at one place with different lengths")
            alignment = max(p.alignment for p in group)
            data += bytes(round_up(len(data), alignment) - len(data))
            moved[offset] = (len(data), len(body))
            data += body
        page.placed = []
        for p in page_parts:
            new_offset, new_length = moved[p.new_offset]
            p.new_offset, p.length = new_offset, new_length
            page.placed.append((p, new_offset))
        page.data = bytes(data)
        page.size = len(data)
        page.raw = h3x_hash.deflate(page.data, options.level) if page.compressed and page.size else page.data
        if page.compressed and h3x_hash.inflate(page.raw, page.size) != page.data:
            raise MapError("a new page does not inflate to what was put in")
        page.hashes = h3x_hash.page_hashes(salt, page.data)
        changed_pages += 1

    options.output = options.output
    file_size, section_size = R.write_map(m, parts, pages, options, lambda text: None, tag_patches)

    # bytes necessary, before and after
    primary_old, primary_new = {}, {}
    for part in parts:
        if part.tier == 0 and part.resource >= 0:
            primary_old[part.resource] = part.page
            primary_new[part.resource] = part.new_page
    before = R.necessary_bytes(m, primary_old, {p: m.page(p)["size"] for p in set(primary_old.values())})
    after = R.necessary_bytes(m, primary_new, {i: p.size for i, p in enumerate(pages)})
    name = os.path.basename(options.input)
    a_before, a_after = stats["animation bytes before"], stats["animation bytes after"]
    log(f"{name}: {stats['animation parts']} animation resources, {stats['packed']} of {stats['codec 3 animations']} "
        f"codec 3 animations packed, {stats['animations sharing another' + chr(39) + 's data']} sharing data; "
        f"{changed_pages} pages rewritten")
    log(f"  animation data {a_before} -> {a_after} bytes ({R.mb(a_before)} -> {R.mb(a_after)}, "
        f"{100 * (a_before - a_after) / max(1, a_before):.1f}% less)")
    if stats["codec 3 bytes before"]:
        log(f"  codec 3 sections {R.mb(stats['codec 3 bytes before'])} -> codec 9 {R.mb(stats['codec 9 bytes after'])}; "
            f"shared {R.mb(stats['bytes shared'])}")
    if options.lossy:
        rk, rt = stats["codec 10 rotation keys kept"], stats["codec 10 rotation keys"]
        tk, tt = stats["codec 10 translation keys kept"], stats["codec 10 translation keys"]
        log(f"  codec 10 (lossy, {options.lossy} degree, {options.lossy * 5} mm; first person a quarter): "
            f"{stats['codec 10 (lossy)']} animations ({stats['codec 10, first person (a quarter of the tolerance)']} "
            f"first person); rotation keys kept {rk} of {rt} ({100 * rk / max(1, rt):.1f}%), translation keys "
            f"{tk} of {tt} ({100 * tk / max(1, tt):.1f}%); worst rotation {stats['worst rotation error (0.001 degree)'] / 1000:.3f} "
            f"degree, worst translation {stats['worst translation error (0.001 mm)'] / 1000:.3f} mm")
    skipped = sum(1 for p in parts if p.tier == 0 and p.length and p.resource >= 0
                  and m.resource(p.resource)["valid"] and m.resource(p.resource)["group"] == "jmad"
                  and p.resource not in resources)
    if skipped:
        log(f"  kept as they are: {skipped} animation resources with other data in their parts")
    if stats["resources sharing a fix-up list"]:
        log(f"  {stats['resources sharing a fix-up list']} resources share fix-up lists; "
            f"{stats['... left as they are']} of them left as they are")
    largest_before = max(before, key=lambda x: x[3]) if before else None
    for (index, count, old_pages, old_bytes), (_, _, new_pages, new_bytes) in zip(before, after):
        log(f"  zone set {index}: bytes necessary {old_bytes} ({R.mb(old_bytes)}) -> {new_bytes} ({R.mb(new_bytes)}), "
            f"{R.mb(old_bytes - new_bytes)} less")
    log(f"  file {m.size} -> {file_size} bytes ({R.mb(m.size)} -> {R.mb(file_size)}); {time.time() - started:.0f} s")
    if options.report:
        with open(options.report, "w", newline="\n") as out:
            out.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (MapError, h3x_hash.HashError) as error:
        sys.exit(f"h3x_animpack: {error}")
