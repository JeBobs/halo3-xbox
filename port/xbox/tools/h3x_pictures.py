#!/usr/bin/env python3
"""The menus' map pictures (maps/images/*.blf) as the console's own textures.

    h3x_pictures.py <retail folder or file.blf> <out folder>
    h3x_pictures.py --check              (one made-up picture)

On the disc each is a JPEG or a PNG in a "blf" file, which the Xbox 360's menus decode as they are shown. The console
decodes nothing: here each becomes one level of DXT1 (DXT5 with alpha), its sides the powers of two nearest to what
the menus show of it at 640x480, under the same name; the console reads it into place and draws it
(port/xbox/override/tu/interfacelibxbox/gui_custom_bitmap_widget.cpp).

Layout (little-endian): 'H3P1', width, height, bytes; the blocks, in rows.
"""
import ctypes
import glob
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools64"))
import h3x_sharper as sharper  # noqa: E402

SCREEN = (640 / 1152, 480 / 640)    # the menus are laid out on 1152x640
SHARPNESS = 0.5                     # the maps' textures' (recipes.py, --sharper)


def picture_file(blf):
    """The JPEG or PNG in a "blf" file's "mapi" chunk."""
    at = 0
    while at + 12 <= len(blf):
        kind, size = struct.unpack_from(">4sI", blf, at)
        if kind == b"mapi":
            count, = struct.unpack_from(">I", blf, at + 16)
            return blf[at + 20:at + 20 + count]
        if size < 12:
            break
        at += size
    raise ValueError("no picture in the file")


def side(texels, scale):
    shown = texels * scale
    return min((64, 128, 256), key=lambda s: abs(s - shown) / min(s, shown))


def convert(blf):
    """A disc's picture file -> the console's; None without the converter's library ($H3X_TEXELS_LIB)."""
    lib = sharper.library()
    if not lib:
        return None
    data = picture_file(blf)
    rgba, width, height = ctypes.create_string_buffer(1024 * 1024 * 4), ctypes.c_int(), ctypes.c_int()
    if not lib.h3t_picture(data, len(data), rgba, len(rgba), ctypes.byref(width), ctypes.byref(height)) or \
            width.value * height.value * 4 > len(rgba):
        raise ValueError("not a picture the converter reads")
    w, h = side(width.value, SCREEN[0]), side(height.value, SCREEN[1])
    texels = ctypes.create_string_buffer(w * h * 4)
    if not lib.h3t_shrink(rgba, width.value, height.value, w, h, SHARPNESS, 1, 0, 1.0, 0, texels):
        raise MemoryError("h3x_texels")
    solid = min(texels.raw[3::4]) == 255
    blocks = sharper.encode("DXT1" if solid else "DXT5", w, h, texels.raw)
    return struct.pack("<4s3I", b"H3P1", w, h, len(blocks)) + blocks


def main():
    if sys.argv[1:] == ["--check"]:
        import zlib
        chunk = lambda kind, data: struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
        png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 256, 141, 8, 2, 0, 0, 0)) + \
            chunk(b"IDAT", zlib.compress((b"\0" + b"\x20\x40\x80" * 256) * 141)) + chunk(b"IEND", b"")
        blf = struct.pack(">4sIHHII", b"mapi", 20 + len(png), 1, 1, 0, len(png)) + png
        made = convert(blf)
        assert struct.unpack_from("<4s3I", made) == (b"H3P1", 128, 128, 8192) and len(made) == 16 + 8192
        shown = sharper.decode(made[16:], 18, 128, 128)
        assert all(abs(a - b) <= 8 for a, b in zip(shown[:3], (0x20, 0x40, 0x80)))
        print("ok")
        return
    source, out = sys.argv[1:]
    os.makedirs(out, exist_ok=True)
    total = 0
    for path in sorted(glob.glob(os.path.join(source, "*.blf"))) if os.path.isdir(source) else [source]:
        with open(path, "rb") as f:
            made = convert(f.read())
        if made is None:
            sys.exit("H3X_TEXELS_LIB names no library")
        with open(os.path.join(out, os.path.basename(path)), "wb") as f:
            f.write(made)
        total += len(made)
        print(f"{os.path.basename(path)}: {struct.unpack_from('<2I', made, 4)}, {len(made)} bytes")
    print(f"{total >> 10} KB")


if __name__ == "__main__":
    main()
