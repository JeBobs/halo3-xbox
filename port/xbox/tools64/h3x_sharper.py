#!/usr/bin/env python3
"""--sharper N: a texture made smaller as Sunder's cooker does it ("Bicubic Sharper"): every level straight from the
retail texture's largest one, by a Catmull-Rom filter in linear light and an unsharp mask of strength N (Sunder's own
default: 0.5), in place of the retail texture's smaller levels. Those still tell two things no format says
(follows()): whether alpha is how much of a texel is seen, and Bungie's fading of the glow maps. The work is
h3x_texels.c's: the library $H3X_TEXELS_LIB names (converter/engine.py builds it); without one the retail levels are
used, as before."""

import ctypes
import os

DXT = {"DXT1": 18, "DXT3": 19, "DXT5": 20}
GAMMA = 3       # a channel's sign field (GPUSIGN_GAMMA): its values are gamma-encoded
_library = []


def library():
    """The library, or None."""
    if not _library:
        path = os.environ.get("H3X_TEXELS_LIB")
        lib = ctypes.CDLL(path) if path else None
        if lib:
            i, p = ctypes.c_int, ctypes.c_char_p
            lib.h3t_decode.argtypes = [p, i, i, i, p]
            lib.h3t_repeats.argtypes = [p, i, i]
            lib.h3t_light.argtypes = [p, i, i, i, ctypes.POINTER(ctypes.c_float)]
            lib.h3t_light.restype = None
            lib.h3t_shrink.argtypes = [p, i, i, i, i, ctypes.c_float, i, i, ctypes.c_float, i, p]
            lib.h3t_encode.argtypes = [p, i, i, i, p]
            lib.h3t_encode.restype = None
            lib.h3t_picture.argtypes = [p, i, p, i, ctypes.POINTER(i), ctypes.POINTER(i)]
        _library.append(lib)
    return _library[0]


def decode(rows, code, width, height):
    """DXT blocks (row order, little-endian) -> red, green, blue, alpha a texel; None: DXT1 with transparent texels."""
    if len(rows) < ((width + 3) // 4) * ((height + 3) // 4) * (8 if code == 18 else 16):
        raise ValueError("a texture's level is shorter than its size")
    rgba = ctypes.create_string_buffer(width * height * 4)
    return rgba.raw if library().h3t_decode(bytes(rows), code, width, height, rgba) else None


def light(rgba, width, height, gamma):
    """A level's mean light: (red, green, blue), and the same of what is seen, each texel by its alpha."""
    out = (ctypes.c_float * 6)()
    library().h3t_light(rgba, width, height, gamma, out)
    return out[:3], out[3:]


def follows(largest, retail, source_levels, width, height, gamma):
    """What the retail texture's own levels were made by: (each colour counted by its alpha, the light of each level as
    a share of the largest's). A cut-out's visible colour stays the same from level to level while its mean moves
    towards it; a mask's mean stays. The glow maps of weapons, vehicles and armour fade to black over their levels, so
    that lights go out with the distance: level n here gets what the retail level n kept.
    largest: the light() of level 0; retail(level) -> that level's texels, or None."""
    def of(level):
        texels = retail(level)
        return texels and light(texels, max(width >> level, 1), max(height >> level, 1), gamma)

    far = lambda a, b: sum(abs(x - y) for x, y in zip(a, b))    # noqa: E731
    small = max(0, min(source_levels - 1, min(width, height).bit_length() - 4))     # (8 to 15 texels on its shorter side)
    there = of(small) if small else None
    if there and sum(there[0]) < 0.5 * sum(largest[0]):
        shares = []
        for level in range(source_levels):
            there = of(level)
            if not there:
                break
            shares.append(min(1.0, sum(there[0]) / sum(largest[0])))
        return False, shares
    return bool(there and far(there[1], largest[1]) < far(there[0], largest[0])), [1.0]


def levels(rgba, retail, source_levels, full_width, full_height, width, height, count, strength, d3d_format):
    """rgba: the retail texture's largest level; retail: follows() -> [(width, height, red-green-blue-alpha texels)],
    `count` levels from width x height down."""
    lib, out = library(), []
    repeats = lib.h3t_repeats(rgba, full_width, full_height)
    gamma = (d3d_format >> 9) & 3 == GAMMA
    weighted, shares = follows(light(rgba, full_width, full_height, gamma), retail, source_levels, full_width, full_height,
                               gamma)
    for level in range(count):
        w, h = max(width >> level, 1), max(height >> level, 1)
        texels = ctypes.create_string_buffer(w * h * 4)
        if not lib.h3t_shrink(rgba, full_width, full_height, w, h, strength, gamma, weighted,
                              shares[min(level, len(shares) - 1)], repeats, texels):
            raise MemoryError("h3x_texels")
        out.append((w, h, texels.raw))
    return out


def encode(name, width, height, rgba):
    """Texels -> the blocks of DXT1, DXT3 or DXT5 in row order."""
    out = ctypes.create_string_buffer(((width + 3) // 4) * ((height + 3) // 4) * (8 if name == "DXT1" else 16))
    library().h3t_encode(rgba, DXT[name], width, height, out)
    return out.raw


def check():
    """What the filter must keep, on made-up textures: flat colours, the mean light, a cut-out's colour, a glow's fade."""
    import random
    chance, side, gamma = random.Random(1), 64, 3 << 9
    mean = lambda t, c: sum(v * v for v in t[c::4]) / (len(t) / 4)     # noqa: E731
    noise = bytes(chance.randrange(40, 200) if i & 3 != 3 else 255 for i in range(side * side * 4))
    none = lambda level: None    # noqa: E731
    flat = levels(bytes((200, 100, 50, 255)) * side * side, none, 7, side, side, 16, 16, 5, 0.5, gamma)
    assert [(w, h) for w, h, _ in flat] == [(16, 16), (8, 8), (4, 4), (2, 2), (1, 1)]
    assert all(t == bytes((200, 100, 50, 255)) * (w * h) for w, h, t in flat), "a flat colour changed"
    for w, h, t in levels(noise, none, 7, side, side, 16, 16, 3, 0.5, gamma):
        assert all(abs(mean(t, c) / mean(noise, c) - 1) < 0.02 for c in range(3)), "the light changed"
    # a leaf (green, opaque) on black: alpha weighted where the retail levels keep its colour, plain where they do not
    leaf = b"".join(bytes((40, 180, 40, 255) if (x + y) % 16 < 5 else (0, 0, 0, 0)) for y in range(side) for x in range(side))
    seen = lambda level: bytes((40, 180, 40, 80)) * ((side >> level) ** 2)     # noqa: E731
    mask = lambda level: bytes((22, 100, 22, 80)) * ((side >> level) ** 2)     # noqa: E731
    green = lambda retail: max(levels(leaf, retail, 7, side, side, 8, 8, 1, 0.0, gamma)[0][2][1::4])     # noqa: E731
    assert green(seen) >= 170 and green(mask) < 150, (green(seen), green(mask))
    # a glow whose light the retail levels halve each time
    fading = lambda level: bytes((int(200 * 0.5 ** (level / 2)),) * 3 + (255,)) * ((side >> level) ** 2)    # noqa: E731
    glow = levels(fading(0), fading, 7, side, side, 16, 16, 4, 0.5, gamma)
    assert [t[0] for _, _, t in glow] == [200, 141, 100, 70], [t[0] for _, _, t in glow]
    for name in DXT:
        t = noise[:32 * 32 * 4]
        if name != "DXT1":
            t = bytes(v if i & 3 != 3 else i // 16 % 256 for i, v in enumerate(t))
        smooth = levels(t, none, 1, 32, 32, 8, 8, 1, 0.0, 0)[0][2]
        again = decode(encode(name, 8, 8, smooth), DXT[name], 8, 8)
        assert max(abs(a - b) for a, b in zip(smooth[3::4], again[3::4])) <= 17, name
        assert sum(abs(a - b) for a, b in zip(smooth, again)) / len(smooth) < 16, name
    print("h3x_sharper.py: the check passed")


if __name__ == "__main__":
    check()
