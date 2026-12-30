#!/usr/bin/env python3
"""h3x_fast.py against the plain Python it stands for: h3x_fastcheck.py [seconds]. Blocks of every kind that make either go
another way (one colour, two colours, holes, gradients, noise, ends that are alike), sizes that are no multiple of four;
stops at the first byte that differs."""

import os
import random
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
if sys.version_info < (3, 12):      # (its sum(), as the converter has it for the tools)
    sys.path.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "converter"))
    import converter_main  # noqa: E402,F401
import h3x_display  # noqa: E402
import h3x_lightmap  # noqa: E402
import h3x_native  # noqa: E402
import h3x_pixels as pixels  # noqa: E402

FORMATS = (18, 19, 20, 49, 59, 58, 60)


def both(name, function, *args):
    """The function's answer with numpy and without, which must be the same."""
    wanted = h3x_display.h3x_fast.wanted
    out = []
    for fast in (True, False):
        pixels.FAST = fast
        h3x_display.h3x_fast.wanted = lambda fast=fast: fast
        h3x_display._MEMO.clear()
        h3x_native._orders.clear()
        start = time.time()
        out.append(function(*args))
        spent[fast] = spent.get(fast, 0.0) + time.time() - start
        by_name.setdefault(name, {}).setdefault(fast, 0.0)
        by_name[name][fast] += time.time() - start
    h3x_display.h3x_fast.wanted = wanted
    counts[name] = counts.get(name, 0) + 1
    a, b = ((x.planes, x.width, x.height, x.bits, x.signed) if isinstance(x, pixels.Image) else x for x in out)
    if a != b:
        raise SystemExit(f"{name}: not the same ({[x for x in args if isinstance(x, (int, str))]})")
    return out[0]


def light_of(stored, width, height, scale, shift):
    """As h3x_lightmap.bake_image starts: two stored layers -> the light, made smaller"""
    a, b = (h3x_lightmap._layer(width, height, data, False) for data in stored)
    planes, cover = h3x_lightmap.constant_term(a, b, scale)
    return h3x_lightmap.reduce(planes, cover, width, height, shift)


def noise(rng, count):
    """Values that look like a picture's in one way or another"""
    kind = rng.randrange(6)
    if kind == 0:
        return [rng.randrange(256) for _ in range(count)]
    if kind == 1:
        a, b = rng.randrange(256), rng.randrange(256)
        return [rng.choice((a, b)) for _ in range(count)]
    if kind == 2:
        a = rng.randrange(256)
        return [a] * count
    if kind == 3:
        a, s = rng.randrange(256), rng.choice((0.1, 1, 3, 17))
        return [min(255, max(0, int(a + s * (i % 61) + rng.random() * 4))) for i in range(count)]
    if kind == 4:
        return [rng.choice((0, 0, 255, 127, 128)) for _ in range(count)]
    a = rng.randrange(250)
    return [a + rng.randrange(6) for _ in range(count)]


def blocks(rng, size, count):
    """Stored blocks: random ones, and ones whose ends are alike or the wrong way round"""
    out = bytearray()
    for _ in range(count):
        b = bytearray(rng.getrandbits(8) for _ in range(size))
        way = rng.randrange(5)
        for o in range(0, size, 8):
            if way == 0:
                b[o + 2:o + 4] = b[o:o + 2]
                b[o + 1] = b[o]
            elif way == 1:
                b[o + 4:o + 8] = bytes((rng.choice((0, 0x55, 0xAA, 0xFF, 0xE4)),)) * 4
            elif way == 2:
                b[o], b[o + 1] = max(b[o:o + 2]), min(b[o:o + 2])
                b[o + 2:o + 4] = bytes((b[o] ^ rng.randrange(3), b[o + 1]))
        out += b
    return bytes(out)


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 30
    rng = random.Random(7 if len(sys.argv) < 3 else int(sys.argv[2]))
    end = time.time() + seconds
    while time.time() < end:
        w, h = rng.choice((16, 32, 64, 128, 61, 30, 17, 100)), rng.choice((16, 32, 64, 48, 23, 18))
        n = ((w + 3) // 4) * ((h + 3) // 4)
        for code in FORMATS:
            kind, channels, _ = pixels.FORMATS[code]
            size = 16 if kind in ("dxt3", "dxt5", "dxn") else 8
            data = blocks(rng, size, n)
            image = both("decode " + kind, pixels.decode, code, w, h, data)
            both("encode " + kind, pixels.encode, code, image)
            image = pixels.Image(w, h, [noise(rng, w * h) for _ in range(channels)])
            both("encode " + kind, pixels.encode, code, image)
        five = blocks(rng, 16, n)
        opaque = b"".join(b"\xff\xff" + five[o + 2:o + 16] for o in range(0, len(five), 16))
        both("DXN to DXT5", h3x_native.dxn_to_dxt5, five)
        both("DXT5 to DXT1", h3x_native.dxt_to_dxt1, five)
        both("opaque", h3x_native.dxt_alpha_opaque, five, "DXT5")
        both("opaque", h3x_native.dxt_alpha_opaque, opaque, "DXT5")
        both("the display's colours", h3x_display.colour_blocks, five, "DXT5")
        both("the display's colours", h3x_display.colour_blocks, blocks(rng, 8, n), "DXT1")
        side, tall = rng.choice((32, 64, 128)), rng.choice((32, 64, 96))
        a, b = (pixels.Image(side, tall, [noise(rng, side * tall) for _ in range(3)] + [layer]) for layer in
                ([rng.choice((0, 0, 0, 9, 255)) for _ in range(side * tall)], noise(rng, side * tall)))
        both("light from its blocks", light_of, [blocks(rng, 16, side * tall // 16) for _ in range(2)], side, tall, rng.random() * 9,
             rng.randrange(4))
        light, cover = both("light", h3x_lightmap.constant_term, a, b, rng.random() * 9)
        light, cover, lw, lh = both("light made smaller", h3x_lightmap.reduce, light, cover, side, tall, rng.randrange(4))
        light = both("light filled in", h3x_lightmap.fill, light, cover, lw, lh)
        both("light halved", h3x_lightmap.halve_light, light, lw, lh)
        both("light halved", h3x_lightmap.halve_light, [p[:lw] for p in light], lw, 1)
        both("swizzle", h3x_native.swizzle_order, rng.choice((16, 32, 64, 128)), rng.choice((1, 16, 32, 64)))
    print("the same: " + ", ".join(f"{name} {count} ({by_name[name][False] / max(by_name[name][True], 1e-9):.0f} times as fast)"
                                   for name, count in sorted(counts.items())))
    print(f"plain {spent[False]:.1f} s, with numpy {spent[True]:.1f} s, Python {sys.version.split()[0]}")
    return 0


spent, counts, by_name = {}, {}, {}
if __name__ == "__main__":
    sys.exit(main())
