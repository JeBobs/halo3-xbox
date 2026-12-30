#!/usr/bin/env python3
"""Stage 2b of h3x_resources.py: a texture written as the console's renderer keeps textures, so
that it is drawn from the page it was read into (port/xbox/render: xr_texture.c is the layout,
xr_bitmap.c wrap_console() the reader).

The layout:
  sides that are powers of two, a texel format: every level from the full size down to 1x1, one
      straight after another, each "swizzled": texel (x, y) at the index made of x's and y's
      bits in turn from the lowest (x first) while both sides have bits left, the longer side's
      other bits on top;
  sides that are powers of two, DXT1/3/5: the same chain of levels, each its 4x4 blocks in rows
      (a level under 4 texels is one block), blocks as in a DDS file;
  any other size: one level, rows of texels, a row every (width * texel bytes rounded up to 64).
No padding anywhere; the part starts on 4 KB and is as long as its texels.

The format word (D3DFORMAT) says which NV2A format the bytes are, as xr_bitmap.c direct_format()
reads it, and carries the mark of this layout: not tiled, no byte order, the number format bit
(17) set (no retail texture of these formats has it), all signs unsigned.

What a retail texture becomes (the channels a shader reads are named by the word's four swizzle
fields: stored x, y, z, w, 0 or 1 for red, green, blue, alpha):
  DXT1, DXT2/3, DXT4/5 (and their "as 16" twins) read as x,y,z,w, powers of two: the same blocks
      in the new order: nothing is encoded again;
  8_8_8_8 (z,y,x,w or z,y,x,1), 4_4_4_4, 1_5_5_5, 5_6_5, 8 (x,x,x,1 / x,x,x,x / c,c,c,x), 8_8
      (x,x,x,y): the same texels in the new order;
  DXN read as x,x,x,y ("mono alpha": a brightness and an alpha), powers of two: DXT5. The alpha
      block is the y block, byte for byte. The colour block is made from the x block: its two
      ends are the block's brightest and darkest decoded values as greys (5:6:5), and each
      texel takes the nearest of the four greys those ends give (three bits of code become two);
  anything else a colour can be read from (DXT5A, DXT3A, 16-bit floats, block formats whose
      sides are not powers of two, unusual channel orders, 32-bit textures of more than 64x64
      texels): decoded, and stored as: L8, AL8, A8L8 or A8 for greys and alphas (exact); a block
      format's colours in 16 bits (R5G6B5 without alpha, A1R5G5B5 from DXT1, else A4R4G4B4),
      never 32; a 32-bit texture (8_8_8_8, the 16-bit floats clamped to 0..1) in 32 bits up to
      64x64 texels, above that DXT5 (DXT1 without alpha) when its sides are powers of two,
      else 16 bits.
Levels the retail texture has are used; levels it lacks are made by halving (h3x_pixels.py).
Textures with signed channels (normal maps), cubes, arrays, volumes and interleaved pairs are not
drawn by the console and stay in the Xbox 360's layout (h3x_cut.py).
"""

from array import array

import h3x_display
import h3x_fast
import h3x_pixels as pixels
import h3x_sharper
import h3x_xenos as xenos
from h3x_map import MapError

X, Y, Z, W, ZERO, ONE = range(6)
MARK = 1 << 17
DEEP_TEXELS = 64 * 64        # a colour texture of more texels than this is not kept in 32 bits

# name -> (Xbox 360 format number, bytes a texel or block, blocks, the four swizzle fields)
FORMATS = {
    "A8R8G8B8": (6, 4, False, (Z, Y, X, W)), "X8R8G8B8": (6, 4, False, (Z, Y, X, ONE)),
    "R5G6B5": (4, 2, False, (Z, Y, X, ONE)), "A1R5G5B5": (3, 2, False, (Z, Y, X, W)), "A4R4G4B4": (15, 2, False, (Z, Y, X, W)),
    "L8": (2, 1, False, (X, X, X, ONE)), "AL8": (2, 1, False, (X, X, X, X)), "A8": (2, 1, False, (ONE, ONE, ONE, X)),
    "A8L8": (10, 2, False, (X, X, X, Y)),
    "DXT1": (18, 8, True, (X, Y, Z, W)), "DXT3": (19, 16, True, (X, Y, Z, W)), "DXT5": (20, 16, True, (X, Y, Z, W)),
}
STORED = {2: 1, 10: 2, 6: 4, 15: 4, 3: 4, 4: 3, 18: 4, 19: 4, 20: 4, 49: 2, 58: 1, 59: 1, 29: 4, 32: 4}
SAME = {50: 6, 51: 18, 52: 19, 53: 20}
DXT_NAMES = {18: "DXT1", 19: "DXT3", 20: "DXT5"}


def power_of_two(value):
    return value > 0 and not value & (value - 1)


def format_word(name, constants=None):
    code, _, _, fields = FORMATS[name]
    if constants:
        fields = tuple(constants) + fields[3:]
    return code | MARK | fields[0] << 18 | fields[1] << 21 | fields[2] << 24 | fields[3] << 27


def is_native(d3d_format):
    return not (d3d_format >> 8) & 1 and not (d3d_format >> 6) & 3 and bool(d3d_format & MARK)


def channels(d3d_format):
    """Where red, green, blue and alpha come from (xr_bitmap.c describe_source): a tuple, or None for a texture
    that is no colour (a signed channel) or a format the console does not read."""
    code = SAME.get(d3d_format & 63, d3d_format & 63)
    if code not in STORED:
        return None
    last = STORED[code] - 1
    out = []
    for c in range(4):
        source = (d3d_format >> (18 + 3 * c)) & 7
        if source > ONE:
            source = c
        if source <= W and source > last:
            source = last
        if source <= W and code not in (29, 32) and (d3d_format >> (9 + 2 * source)) & 3 in (1, 2):
            return None
        out.append(source)
    return tuple(out)


def target(d3d_format, width, height):
    """The format a texture gets: (name, how, constants), how one of "same" (its blocks or texels as they are),
    "dxn" (DXN to DXT5), "decode"; None when the console cannot draw it."""
    code = SAME.get(d3d_format & 63, d3d_format & 63)
    c = channels(d3d_format)
    if c is None:
        return None
    both = power_of_two(width) and power_of_two(height)
    if code in DXT_NAMES and c == (X, Y, Z, W) and both:
        return DXT_NAMES[code], "same", None
    if code == 49 and c == (X, X, X, Y) and both and min(width, height) >= 4:
        return "DXT5", "dxn", None
    if code == 6 and c[:3] == (Z, Y, X) and c[3] in (W, ONE) and width * height <= DEEP_TEXELS:
        return ("A8R8G8B8" if c[3] == W else "X8R8G8B8"), "same", None
    if code == 15 and c == (Z, Y, X, W):
        return "A4R4G4B4", "same", None
    if code == 4 and c == (Z, Y, X, ONE):
        return "R5G6B5", "same", None
    if code == 3 and c == (Z, Y, X, W):
        return "A1R5G5B5", "same", None
    if code == 2:
        if c == (X, X, X, ONE):
            return "L8", "same", None
        if c == (X, X, X, X):
            return "AL8", "same", None
        if min(c[:3]) >= ZERO and c[3] == X:
            return "A8", "same", c[:3]
    if code == 10 and c == (X, X, X, Y):
        return "A8L8", "same", None
    # decoded. Greys and alphas: the 8- or 16-bit format that holds them exactly
    if c[0] == c[1] == c[2] and c[0] <= W:
        if c[3] == ONE:
            return "L8", "decode", None
        return ("AL8" if c[3] == c[0] else "A8L8"), "decode", None
    if min(c[:3]) >= ZERO and c[3] <= W:
        return "A8", "decode", c[:3]
    # colours. A block format never grows to 32 bits: 16 bits a texel. A 32-bit one (8_8_8_8, the 16-bit floats)
    # stays 32 bits up to 64x64 texels; above, DXT if its sides are powers of two, else 16 bits
    if code in DXT_NAMES or width * height > DEEP_TEXELS:
        if code not in DXT_NAMES and both and min(width, height) >= 4:
            return ("DXT1" if c[3] == ONE else "DXT5"), "decode", None
        if c[3] == ONE:
            return "R5G6B5", "decode", None
        return ("A1R5G5B5" if code == 18 else "A4R4G4B4"), "decode", None
    return ("X8R8G8B8" if c[3] == ONE else "A8R8G8B8"), "decode", None


def size_of(d3d_format, width, height):
    """The bytes a texture of this size takes in the console's layout (None: it cannot be drawn)."""
    choice = target(d3d_format, width, height)
    if choice is None:
        return None
    _, size, blocks, _ = FORMATS[choice[0]]
    if not (power_of_two(width) and power_of_two(height)):
        return ((width * size + 63) & ~63) * height
    total = 0
    for level in range(max(width, height).bit_length()):
        w, h = max(width >> level, 1), max(height >> level, 1)
        total += ((w + 3) // 4) * ((h + 3) // 4) * size if blocks else w * h * size
    return total


def level_count(width, height):
    """Levels a texture in this layout has: a full chain for powers of two, one otherwise."""
    if power_of_two(width) and power_of_two(height):
        return max(width, height).bit_length()
    return 1


# ---- the order of texels ----

_orders = {}


def swizzle_order(width, height):
    """For each place in a swizzled level, the row-order index of the texel that goes there."""
    order = _orders.get((width, height))
    if order is None and pixels.FAST:
        order = _orders[(width, height)] = h3x_fast.swizzle_order(width, height)
    if order is None:
        order = [0] * (width * height)
        for y in range(height):
            for x in range(width):
                place = shift = 0
                bit = 0
                while (1 << bit) < width or (1 << bit) < height:
                    if (1 << bit) < width:
                        place |= ((x >> bit) & 1) << shift
                        shift += 1
                    if (1 << bit) < height:
                        place |= ((y >> bit) & 1) << shift
                        shift += 1
                    bit += 1
                order[place] = y * width + x
        if len(_orders) > 64:
            _orders.clear()
        _orders[(width, height)] = order
    return order


def lay_out_level(name, width, height, rows, linear):
    """rows: the level's texels (or blocks) in row order -> its bytes in the layout."""
    _, size, blocks, _ = FORMATS[name]
    if blocks:
        return bytes(rows)
    if linear:
        pitch = (width * size + 63) & ~63
        out = bytearray(pitch * height)
        for y in range(height):
            out[y * pitch:y * pitch + width * size] = rows[y * width * size:(y + 1) * width * size]
        return bytes(out)
    order = swizzle_order(width, height)
    if size == 1:
        return bytes(map(rows.__getitem__, order))
    units = array("H" if size == 2 else "I", bytes(rows))
    return array(units.typecode, map(units.__getitem__, order)).tobytes()


# ---- texels ----

def half_to_byte(half):
    """xr_bitmap.c half_to_byte: an Xbox 360 half float as a colour byte, 0 and below 0, 1 and above 255."""
    exponent, fraction = (half >> 10) & 31, half & 1023
    if half & 0x8000:
        return 0
    if exponent >= 15:
        return 255
    value = (1024 + fraction if exponent else fraction) / 1024.0
    value /= float(1 << (15 - exponent if exponent else 14))
    return int(value * 255.0 + 0.5)


def decode_stored(code, width, height, rows, d3d_format):
    """A level's row-order bytes (little-endian units) -> an Image of the stored channels, 8 bits each."""
    if code in (29, 32):
        image = pixels.decode(29, width, height, rows)
        return pixels.Image(width, height, [[half_to_byte(v) for v in plane] for plane in image.planes])
    image = pixels.decode(code, width, height, rows)
    if image.bits == 4:
        image = pixels.Image(width, height, [[v * 17 for v in plane] for plane in image.planes])
    return image


def colour_planes(image, c):
    """Red, green, blue, alpha from the stored channels by the channel map c."""
    count = image.width * image.height
    return [image.planes[s] if s <= W else ([255] * count if s == ONE else [0] * count) for s in c]


def encode_plain(name, width, height, planes):
    """Red, green, blue, alpha -> the row-order texels of a plain (not block) format, or DXT blocks."""
    r, g, b, a = planes
    if name in ("DXT1", "DXT3", "DXT5"):
        return pixels.encode(FORMATS[name][0], pixels.Image(width, height, [r, g, b, a]))
    if name in ("A8R8G8B8", "X8R8G8B8"):
        out = bytearray(width * height * 4)
        out[0::4], out[1::4], out[2::4] = bytes(b), bytes(g), bytes(r)
        out[3::4] = bytes(a) if name == "A8R8G8B8" else b"\xff" * (width * height)
        return bytes(out)
    if name == "L8" or name == "AL8":
        return bytes(r)
    if name == "A8":
        return bytes(a)
    if name == "A8L8":
        out = bytearray(width * height * 2)
        out[0::2], out[1::2] = bytes(r), bytes(a)
        return bytes(out)
    if name == "R5G6B5":
        words = [((x * 31 + 127) // 255) << 11 | ((y * 63 + 127) // 255) << 5 | (z * 31 + 127) // 255 for x, y, z in zip(r, g, b)]
    elif name == "A1R5G5B5":
        words = [(w >> 7) << 15 | ((x * 31 + 127) // 255) << 10 | ((y * 31 + 127) // 255) << 5 | (z * 31 + 127) // 255
                 for x, y, z, w in zip(r, g, b, a)]
    else:
        words = [((w + 8) // 17) << 12 | ((x + 8) // 17) << 8 | ((y + 8) // 17) << 4 | (z + 8) // 17 for x, y, z, w in zip(r, g, b, a)]
    return array("H", words).tobytes()


def _grey565(v):
    return ((v * 31 + 127) // 255) << 11 | ((v * 63 + 127) // 255) << 5 | (v * 31 + 127) // 255


def dxn_to_dxt5(rows):
    """DXN blocks (x: brightness, y: alpha) -> DXT5 blocks: the alpha block is the y block; the colour block's two
    ends are the x block's largest and smallest values as greys, each texel the nearest of the four greys."""
    fast = h3x_fast.dxn_to_dxt5(rows) if pixels.FAST else None
    if fast is not None:
        return fast
    out = bytearray(len(rows))
    for o in range(0, len(rows), 16):
        palette = pixels._alpha_palette(rows[o], rows[o + 1])
        codes = int.from_bytes(rows[o + 2:o + 8], "little")
        values = [palette[(codes >> (3 * i)) & 7] for i in range(16)]
        c0, c1 = _grey565(max(values)), _grey565(min(values))
        greys = [(p[0] + 2 * p[1] + p[2] + 2) >> 2 for p in pixels._color_palette(c0, c1, True)[0]]
        bits = 0
        if c0 != c1:
            for i, v in enumerate(values):
                best, at = 256, 0
                for k, q in enumerate(greys):
                    d = abs(v - q)
                    if d < best:
                        best, at = d, k
                bits |= at << (2 * i)
        out[o:o + 8] = rows[o + 8:o + 16]
        out[o + 8:o + 16] = bytes((c0 & 255, c0 >> 8, c1 & 255, c1 >> 8)) + bits.to_bytes(4, "little")
    return bytes(out)


SHARPER_LOG = []


def sharper_levels(d3d_format, full_width, full_height, source_levels, read, width, height, name, strength,
                   display=False):
    """--sharper: every level from the retail texture's largest (h3x_sharper.py) -> [(width, height, texels or
    blocks in row order)], or None where the retail levels stay: no library, no largest level in the maps, DXT1
    with transparent texels. display: the filter's result (in linear light, as the texture is) to the display's
    terms (h3x_display.py)."""
    if not h3x_sharper.library():
        return None
    code = SAME.get(d3d_format & 63, d3d_format & 63)
    c = channels(d3d_format)

    def retail(level):
        """The retail level's texels, or None."""
        w, h = max(full_width >> level, 1), max(full_height >> level, 1)
        try:
            rows = pixels.unswap(read(level), xenos.endian(d3d_format))
        except MapError:
            return None
        if code in DXT_NAMES and c == (X, Y, Z, W):
            return h3x_sharper.decode(rows, code, w, h)
        rgba = bytearray(w * h * 4)
        for i, plane in enumerate(colour_planes(decode_stored(code, w, h, rows, d3d_format), c)):
            rgba[i::4] = bytes(plane)
        return bytes(rgba)

    largest = retail(0)
    if largest is None:
        return None
    if c[3] <= W and c[3] == c[0]:
        strength = 0.0      # (one channel, the alpha too: alpha is not sharpened)
    SHARPER_LOG.append(name)

    def shown(texels):
        texels = bytearray(texels)
        for i in range(3):
            texels[i::4] = texels[i::4].translate(bytes(h3x_display.TABLE))
        return bytes(texels)

    return [(w, h, h3x_sharper.encode(name, w, h, texels) if name in h3x_sharper.DXT else
             encode_plain(name, w, h, [texels[i::4] for i in range(4)]))
            for w, h, texels in ((w, h, shown(t) if display else t) for w, h, t in h3x_sharper.levels(
                largest, retail, source_levels, full_width, full_height, width, height, level_count(width, height),
                strength, d3d_format))]


def build(d3d_format, full_width, full_height, drop, source_levels, read, dxt1=None, display=False, sharper=0.0,
          fade=False, levels_in_blue=False):
    """The texture in the console's layout. full_width, full_height: the retail texture's; its level `drop` is the
    new level 0; source_levels: how many levels the retail texture has; read(level) -> that retail level's blocks in
    row order, as stored. sharper: sharper_levels(). levels_in_blue: the blue as it is, in A8L8. Returns
    (bytes, format name, level count, the new format word)."""
    width, height = max(full_width >> drop, 1), max(full_height >> drop, 1)
    name, how, constants = target(d3d_format, width, height)
    code = SAME.get(d3d_format & 63, d3d_format & 63)
    endian = xenos.endian(d3d_format)
    c = channels(d3d_format)
    if levels_in_blue:
        name, how, constants, c = "A8L8", "decode", None, (c[2], c[2], c[2], c[3])
        display = False
    linear = not (power_of_two(width) and power_of_two(height))
    count = level_count(width, height)
    sharp = sharper_levels(d3d_format, full_width, full_height, source_levels, read, width, height, name,
                           sharper, display) if sharper else None
    out = sharp or []
    image = None        # the stored channels of the level before, once a level has had to be made
    rows = None
    w = h = 0
    for level in range(0 if sharp else count):
        lw, lh = max(width >> level, 1), max(height >> level, 1)
        from_level = level + drop
        made = None
        if from_level < source_levels:
            rows = pixels.unswap(read(from_level), endian)
            w, h, image = lw, lh, None
        else:
            if image is None:
                if rows is None:    # no level this small or smaller: from the retail texture's last
                    last = source_levels - 1
                    rows = pixels.unswap(read(last), endian)
                    w, h = max(full_width >> last, 1), max(full_height >> last, 1)
                image = decode_stored(code, w, h, rows, d3d_format)
            while (image.width, image.height) != (lw, lh):
                if image.width < lw or image.height < lh or (image.width == 1 and image.height == 1):
                    raise ValueError(f"halving {image.width}x{image.height} does not reach {lw}x{lh}")
                image = pixels.halve(image)
            made = image
            w, h = lw, lh
        if how == "decode" or (display and name not in DXT_NAMES.values()):
            stored = made or decode_stored(code, lw, lh, rows, d3d_format)
            planes = colour_planes(stored, c)
            data = encode_plain(name, lw, lh, h3x_display.planes(planes) if display else planes)
        else:
            if made is not None:
                rows = pixels.encode(code, made if code not in (15,) else
                                     pixels.Image(lw, lh, [[(v + 8) // 17 for v in p] for p in made.planes], 4))
            data = dxn_to_dxt5(rows) if how == "dxn" else rows
            if display:
                data = h3x_display.colour_blocks(data, name)
        out.append((lw, lh, data))
    if fade:    # (build 96) --fade-mips
        out = h3x_display.fade_levels(name, out)
    # (look64) --dxt1: DXT5 or DXT3 made DXT1 where the alpha is not wanted (settle_dxt1)
    name, out, word = settle_dxt1(name, out, dxt1, format_word(name, constants))
    return b"".join(lay_out_level(name, lw, lh, data, linear) for lw, lh, data in out), name, count, word


# ---- (look64) --one-level: level 0 alone where its mipmaps take a 4 KB page of their own ----

def level0_bytes(name, width, height):
    """The bytes of level 0 of a width x height texture of this format in the console's layout (swizzled or blocks)."""
    _, size, blocks, _ = FORMATS[name]
    return ((width + 3) // 4) * ((height + 3) // 4) * size if blocks else width * height * size


def one_level_saves(name, width, height):
    """True when level 0 of a width x height texture of this format alone takes fewer 4 KB pages than its chain."""
    _, size, blocks, _ = FORMATS[name]
    chain = 0
    for level in range(max(width, height).bit_length()):
        w, h = max(width >> level, 1), max(height >> level, 1)
        chain += ((w + 3) // 4) * ((h + 3) // 4) * size if blocks else w * h * size
    return (level0_bytes(name, width, height) + 4095) // 4096 < (chain + 4095) // 4096


# ---- (look64) --dxt1: DXT1 from DXT5 or DXT3 where the alpha is not wanted ----

def dxt_alpha_opaque(rows, name):
    """True if every texel of these DXT5 or DXT3 blocks (row order, 16 bytes a block) has alpha 255."""
    if name == "DXT3":
        return all(rows[o:o + 8] == b"\xff" * 8 for o in range(0, len(rows), 16))
    fast = h3x_fast.dxt_alpha_opaque(rows, name) if pixels.FAST else None
    if fast is not None:
        return fast
    for o in range(0, len(rows), 16):
        palette = pixels._alpha_palette(rows[o], rows[o + 1])
        bad = [k for k in range(8) if palette[k] != 255]
        if not bad:
            continue
        if len(bad) == 8:
            return False
        codes = int.from_bytes(rows[o + 2:o + 8], "little")
        for i in range(16):
            if (codes >> (3 * i)) & 7 in bad:
                return False
    return True


def dxt_to_dxt1(rows):
    """DXT5 or DXT3 blocks (16 bytes, row order) -> DXT1 blocks of the same colours, alpha 255: each block's colour
    half, which DXT5 and DXT3 always read in DXT1's four-colour mode. DXT1 reads four colours only when the first end
    is the larger: where it is not, the ends trade places and every code its partner (0 and 1, 2 and 3: the two
    thirds trade too, (2a + b) / 3 being (b + 2a) / 3); where both ends are one colour, every code 0 (all four codes
    are that colour in DXT5, and code 3 would be DXT1's transparent black)."""
    fast = h3x_fast.dxt_to_dxt1(rows) if pixels.FAST else None
    if fast is not None:
        return fast
    out = bytearray(len(rows) // 2)
    for o in range(0, len(rows), 16):
        c0 = rows[o + 8] | rows[o + 9] << 8
        c1 = rows[o + 10] | rows[o + 11] << 8
        codes = int.from_bytes(rows[o + 12:o + 16], "little")
        if c0 < c1:
            c0, c1, codes = c1, c0, codes ^ 0x55555555
        elif c0 == c1:
            codes = 0
        p = o // 2
        out[p:p + 8] = bytes((c0 & 255, c0 >> 8, c1 & 255, c1 >> 8)) + codes.to_bytes(4, "little")
    return bytes(out)


# (build 89) a sheen mask this near white everywhere is dropped: the sheen keeps 91% of itself or more;
# H3X_MASK_FLOOR=0: every mask dropped (a 64 MB map short of memory; the program then takes a third of the sheen)
MASK_FLOOR = int(__import__("os").environ.get("H3X_MASK_FLOOR", "232"))


def dxt_alpha_range(rows, name):
    """(lowest, sum, count) of the alpha of every texel of these DXT5 or DXT3 blocks (row order, 16 bytes a block)."""
    low, total, count = 255, 0, 0
    for o in range(0, len(rows), 16):
        if name == "DXT3":
            values = [(rows[o + i // 2] >> (4 * (i & 1)) & 15) * 17 for i in range(16)]
        else:
            palette = pixels._alpha_palette(rows[o], rows[o + 1])
            codes = int.from_bytes(rows[o + 2:o + 8], "little")
            values = [palette[(codes >> (3 * i)) & 7] for i in range(16)]
        low = min(low, min(values))
        total += sum(values)
        count += 16
    return low, total, count


MASKED_LOG = []


def settle_dxt1(name, levels, dxt1, word):
    """levels: [(width, height, row-order blocks)] of a texture about to be laid out. A DXT5 or DXT3 texture becomes
    DXT1 when dxt1 is "unused" (nothing the console draws reads its alpha: h3x_policy.alpha_unused), "opaque" and
    its alpha is 255 in every level, or (build 89) "masked" (only the sheen reads it, h3x_policy.alpha_masked) and its
    alpha is MASK_FLOOR or more in every level. Returns (name, levels, format word)."""
    if name not in ("DXT5", "DXT3") or dxt1 not in ("unused", "opaque", "masked"):
        return name, levels, word
    if dxt1 == "opaque" and not all(dxt_alpha_opaque(data, name) for _, _, data in levels):
        return name, levels, word
    if dxt1 == "masked":
        ranges = [dxt_alpha_range(data, name) for _, _, data in levels if len(data) >= 16]
        low = min((r[0] for r in ranges), default=255)
        mean = sum(r[1] for r in ranges) / max(1, sum(r[2] for r in ranges))
        MASKED_LOG.append((low, mean, low >= MASK_FLOOR))
        if low < MASK_FLOOR:
            return name, levels, word
    return "DXT1", [(w, h, dxt_to_dxt1(data)) for w, h, data in levels], format_word("DXT1")


# ---- --npot power2: a texture whose sides are not powers of two, made one whose sides are ----

def power2_size(width, height, limit):
    """The size such a texture is resampled to: its longer side the largest power of two within the limit and the
    side itself; the other the power of two nearest (by ratio) to what keeps the texture's shape."""
    def floor2(value):
        return 1 << (max(int(value), 1).bit_length() - 1)
    longer, shorter = max(width, height), min(width, height)
    a = floor2(min(limit, longer))
    ideal = shorter * a / float(longer)
    b = floor2(ideal)
    if ideal * ideal > 2 * b * b:
        b *= 2
    b = max(1, min(a, b))
    return (a, b) if width >= height else (b, a)


def build_power2(d3d_format, full_width, full_height, source_levels, read, width, height, dxt1=None, display=False,
                 sharper=0.0):
    """As build(), for a texture whose sides are not powers of two (--npot power2): level 0 is the smallest retail
    level that is no smaller than width x height on either side (the largest, if none is), resampled to width x
    height (h3x_pixels.resize); the levels under it are made by halving. Written as any texture with sides that are
    powers of two: the full chain of levels, DXT blocks where the retail texture has blocks. read(level) as for
    build(). Returns (bytes, format name, level count, the new format word)."""
    name, how, constants = target(d3d_format, width, height)
    code = SAME.get(d3d_format & 63, d3d_format & 63)
    endian = xenos.endian(d3d_format)
    c = channels(d3d_format)
    count = level_count(width, height)
    sharp = sharper_levels(d3d_format, full_width, full_height, source_levels, read, width, height, name,
                           sharper, display) if sharper else None
    if sharp:
        name, out, word = settle_dxt1(name, sharp, dxt1, format_word(name, constants))
        return b"".join(lay_out_level(name, lw, lh, data, False) for lw, lh, data in out), name, count, word
    pick = 0
    while pick + 1 < source_levels and (full_width >> (pick + 1)) >= width and (full_height >> (pick + 1)) >= height:
        pick += 1
    w, h = max(full_width >> pick, 1), max(full_height >> pick, 1)
    stored = decode_stored(code, w, h, pixels.unswap(read(pick), endian), d3d_format)
    image = pixels.resize(pixels.Image(w, h, colour_planes(stored, c)), width, height)
    out = []
    for level in range(count):
        lw, lh = max(width >> level, 1), max(height >> level, 1)
        if level:
            image = pixels.halve(image)
        out.append((lw, lh, encode_plain(name, lw, lh, h3x_display.planes(image.planes) if display else image.planes)))
    # (look64) --dxt1: DXT5 or DXT3 made DXT1 where the alpha is not wanted (settle_dxt1)
    name, out, word = settle_dxt1(name, out, dxt1, format_word(name, constants))
    return b"".join(lay_out_level(name, lw, lh, data, False) for lw, lh, data in out), name, count, word
