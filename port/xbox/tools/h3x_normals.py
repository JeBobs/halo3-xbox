#!/usr/bin/env python3
"""A model's vertex normals, in the place of its positions' fourth 16-bit number, which is 0 in every rigid and skinned
vertex of the retail maps: two bytes, no memory of their own, and nothing for the console to work out.

Octahedral: the normal over |x| + |y| + |z|, its lower half folded outwards over the upper one's square, x and y a byte
each (0 to 255: -1 to 1), at most 1 degree off. render/programs/xr_mesh_shaded.vp unfolds it. The number is never 0,
which stays "this vertex has no normal".

    h3x_normals.py        checks itself
"""
import math
import sys
from array import array

VERTEX_BYTES = {2: 24, 3: 32}       # the declarations with such a position (rigid, skinned): their retail strides
NORMAL_WORD = 3                     # the retail normal in both: a DHenN3 (10:11:11, signed)


def dhenn3(word):
    x, y, z = word & 0x3FF, word >> 10 & 0x7FF, word >> 21 & 0x7FF
    return (x - (x >> 9 << 10)) / 511, (y - (y >> 10 << 11)) / 1023, (z - (z >> 10 << 11)) / 1023


def pack(x, y, z):
    """The number: x's byte is its low one."""
    size = abs(x) + abs(y) + abs(z)
    a, b, c = (x / size, y / size, z / size) if size else (0.0, 0.0, 1.0)
    if c < 0:
        a, b = math.copysign(1 - abs(b), a), math.copysign(1 - abs(a), b)
    return round((a + 1) * 127.5) | round((b + 1) * 127.5) << 8 or 0xFFFF


def unpack(number):
    """As the vertex programs do it."""
    a, b = (number & 255) / 127.5 - 1, (number >> 8) / 127.5 - 1
    c = 1 - abs(a) - abs(b)
    fold = min(c, 0.0)
    a, b = a + (fold if a >= 0 else -fold), b + (fold if b >= 0 else -fold)
    size = math.sqrt(a * a + b * b + c * c)
    return a / size, b / size, c / size


class _Packed(dict):
    def __missing__(self, word):
        number = self[word] = pack(*dhenn3(word))
        return number


_packed = _Packed()


def into_positions(vertices, stride):
    """Retail vertices (big-endian, their normals at 12) with each one's normal in its position, at 6."""
    words = array("I", vertices)
    if words.itemsize != 4:
        raise ValueError("array('I') is not of 32 bits here")
    if sys.byteorder == "little":
        words.byteswap()
    numbers = [_packed[w] for w in words[NORMAL_WORD::stride // 4]]
    out = bytearray(vertices)
    out[6::stride] = bytes([n >> 8 for n in numbers])
    out[7::stride] = bytes([n & 255 for n in numbers])
    return bytes(out)


def check():
    worst = 1.0
    for k in range(20000):
        z = 1 - (2 * k + 1) / 20000
        angle, r = k * 2.399963, math.sqrt(1 - z * z)
        n = (r * math.cos(angle), r * math.sin(angle), z)
        worst = min(worst, sum(p * q for p, q in zip(n, unpack(pack(*n)))))
    assert worst > math.cos(math.radians(1.0)), math.degrees(math.acos(worst))
    for n in ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)):
        assert pack(*n) and sum(p * q for p, q in zip(n, unpack(pack(*n)))) > 0.9999, n
    # the unit vectors of a DHenN3, and a vertex
    assert dhenn3(0x1FF) == (1, 0, 0) and dhenn3(0x3FF << 10) == (0, 1, 0) and dhenn3(0x401 << 21) == (0, 0, -1)
    vertex = bytes(range(1, 7)) + b"\0\0" + bytes(4) + (0x3FF << 10).to_bytes(4, "big") + bytes(8)
    made = into_positions(vertex * 3, 24)
    assert made[24:30] == vertex[:6] and made[30:32] == b"\xff\x80" and made[32:48] == vertex[8:], made[24:48].hex()
    print(f"ok: at most {math.degrees(math.acos(worst)):.2f} degrees off")


if __name__ == "__main__":
    check()
