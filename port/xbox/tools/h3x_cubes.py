#!/usr/bin/env python3
"""The original Xbox's reflections for one map: the level's cube maps, small.

    h3x_cubes.py <retail.map> <out.h3c> [--maps-dir DIR]
    h3x_cubes.py --check                   (the file's layout and the faces' turn, on a made-up cube)

A Halo 3 level has some tens of cube maps, baked where its designers put a sample; its BSPs' clusters name the one for
each place. The converted map carries none (h3x_policy.py). This writes them beside it, maps\\<map>.h3c, which the
console's renderer reads whole (port/xbox/render/xr_cubes.c) into the ROOM it keeps: 32 texels a side with two levels,
or 16 with one where a level has too many, DXT1, a picture that several places share once.

A retail texel is linear light: (rgb / 255) ^ 2.2 * alpha / 255 * 256, a cube's mean near one. Kept is
(light / RANGE) ^ CURVE: a reflection is added to a surface in the display's terms, where a small addition grows about
as the light does (xr_game.c, "the specular", has the two numbers' product). The game's shaders turn the direction's y
over before they look a cube up; here the cubes are turned instead, so the console looks the world's direction up.

A place without one has the game's default (the rasterizer globals' third default texture: the main menu has no other).

Layout (little-endian): 'H3C1', places, cubes, side, levels, bytes a face (a multiple of 128); each place's BSP << 16 |
the image in that BSP's cube map tag (EVERYWHERE: the default), and its cube; the cubes, each its faces +x -x +y -y +z -z with their levels.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_cut as cut  # noqa: E402
import h3x_pixels as pixels  # noqa: E402
import h3x_resources as resources  # noqa: E402
import h3x_textures as textures  # noqa: E402
import h3x_xenos as xenos  # noqa: E402

ROOM = 384 * 1024           # xr_texture.c, CUBE_SPACE_BYTES
SIZES = ((32, 2), (16, 1))  # side, levels
RANGE, CURVE = 4.0, 0.8     # xr_game.c, REFLECTION_GAIN
PLACES = 512                # xr_cubes.c, CUBES_MAXIMUM
EVERYWHERE = 0xFFFFFFFF     # xr_cubes.c, CUBES_DEFAULT
DXT1, DXT5 = 18, 20
AS_16 = {51: DXT1, 52: 19, 53: DXT5}   # the formats the Xbox 360 filters at 16 bits, by their plain ones


def face_direction(face, u, v):
    """Direct3D's: the direction of a face's point (0 to 1)."""
    s, t = 2 * u - 1, 2 * v - 1
    return ((1, -t, -s), (-1, -t, s), (s, 1, t), (s, -1, -t), (s, -t, 1), (-s, -t, -1))[face]


def face_point(x, y, z):
    ax, ay, az = abs(x), abs(y), abs(z)
    if ax >= ay and ax >= az:
        face, size, s, t = (0, ax, -z, -y) if x > 0 else (1, ax, z, -y)
    elif ay >= az:
        face, size, s, t = (2, ay, x, z) if y > 0 else (3, ay, x, -z)
    else:
        face, size, s, t = (4, az, x, -y) if z > 0 else (5, az, -x, -y)
    return face, (s / size + 1) / 2, (t / size + 1) / 2


def turned(faces):
    """The cube whose texel towards (x, y, z) is the given one's towards (x, -y, z)."""
    side = faces[0].width
    out = []
    for face in range(6):
        planes = [[0] * (side * side) for _ in range(4)]
        for i in range(side * side):
            x, y, z = face_direction(face, (i % side + 0.5) / side, (i // side + 0.5) / side)
            source, u, v = face_point(x, -y, z)
            at = min(side - 1, int(v * side)) * side + min(side - 1, int(u * side))
            for plane, given in zip(planes, faces[source].planes):
                plane[i] = given[at]
        out.append(pixels.Image(side, side, planes))
    return out


def displayed(image):
    r, g, b, a = image.planes
    curve = [(c / 255.0) ** 2.2 * 256.0 / 255.0 / RANGE for c in range(256)]
    planes = [[min(255, int(255.0 * (curve[c] * w) ** CURVE + 0.5)) for c, w in zip(plane, a)] for plane in (r, g, b)]
    return pixels.Image(image.width, image.height, planes + [[255] * len(a)])


def face_bytes(side, levels):
    return -(-sum(((side >> n) + 3) // 4 * (((side >> n) + 3) // 4) * 8 for n in range(levels)) // 128) * 128


def encode(faces, side, levels):
    out = b""
    for image in faces:
        while image.width > side:
            image = pixels.halve(image)
        data = b""
        for _ in range(levels):
            data += pixels.encode(DXT1, image)
            image = pixels.halve(image)
        out += data.ljust(face_bytes(side, levels), b"\0")
    return out


def pack(places, cubes, side, levels):
    """places: {BSP << 16 | image: the cube's index}; cubes: their faces' bytes."""
    out = struct.pack("<4s5I", b"H3C1", len(places), len(cubes), side, levels, face_bytes(side, levels))
    out += b"".join(struct.pack("<II", *place) for place in sorted(places.items()))
    return out + b"".join(cubes)


def read_cube(retail, parts, texture):
    """The six faces at the largest level of at most 32 texels a side."""
    segment = texture.record["segment"]
    data = [retail.part(parts[segment, tier]) if (segment, tier) in parts else None for tier in (0, 1)]
    layout, level = textures.layout_of(texture), 0
    while (texture.width >> level) > SIZES[0][0] and level + 1 < texture.levels:
        level += 1
    part, address = layout.level_source(level, texture.split)
    if data[part] is None:
        return None
    side, kind = texture.width >> level, xenos.texture_format(texture.d3d_format)
    faces = [pixels.decode(AS_16.get(kind, kind), side, side, pixels.unswap(
        cut.read_level(layout, level, face, data[part], address), xenos.endian(texture.d3d_format))) for face in range(6)]
    while faces[0].width > SIZES[0][0]:
        faces = [pixels.halve(face) for face in faces]
    return faces


def convert(path, maps_dir):
    m = textures.MapFile(path)
    scenario = next(i for i, group in m.tag_groups.items() if group == "scnr")
    bsps = m.block(m.at(m.tag_addresses[scenario], 0x20) + 0x14, 108)
    owners = {}   # the cube map tag: its BSPs
    for bsp in range(bsps.count):
        owners.setdefault(m.u32(bsps.offset(bsp) + 0x54) & 0xFFFF, []).append(bsp)
    rasterizer = next(i for i, group in m.tag_groups.items() if group == "rasg")
    defaults = m.block(m.at(m.tag_addresses[rasterizer], 12), 20)
    default = m.u32(defaults.offset(2) + 16) & 0xFFFF   # (render_method_submit_set_lightmap_texture)
    retail = resources.Retail(m, resources.Sources(m, maps_dir, None))
    parts = {(p.segment, p.tier): p for p in resources.collect_parts(m)[0]}
    found, places = {}, {}   # a cube's texels: its index and faces
    for texture in textures.collect(m):
        if texture.type != 2 or not (texture.tag in owners or texture.tag == default):
            continue
        faces = read_cube(retail, parts, texture)
        if faces is None or len(faces[0].planes) != 4:
            continue
        key = b"".join(bytes(plane) for face in faces for plane in face.planes)
        index = found.setdefault(key, (len(found), faces))[0]
        for bsp in owners.get(texture.tag, []):
            places[bsp << 16 | texture.image] = index
        if texture.tag == default and texture.image == 0:
            places[EVERYWHERE] = index
    if len(places) > PLACES:
        raise SystemExit(f"h3x_cubes.py: {len(places)} places, more than the console's {PLACES}")
    sizes = [s for s in SIZES if len(found) * 6 * face_bytes(*s) <= ROOM]
    if not sizes:
        raise SystemExit(f"h3x_cubes.py: {len(found)} cube maps do not fit in {ROOM // 1024} KB")
    cubes = [encode([displayed(face) for face in turned(faces)], *sizes[0]) for _, faces in found.values()]
    return pack(places, cubes, *sizes[0]), f"{len(places)} places, {len(cubes)} cubes of {sizes[0][0]} texels a side"


def check():
    # a cube with one light, towards (0.64, -0.30, 0.71): turned, it stands towards (0.64, 0.30, 0.71)
    faces = [pixels.Image(32, 32, [[0] * 1024 for _ in range(3)] + [[255] * 1024]) for _ in range(6)]
    face, u, v = face_point(0.64, -0.30, 0.71)
    for plane in faces[face].planes[:3]:
        for y in range(4):   # (one block of the encoded face)
            for x in range(4):
                plane[(int(v * 8) * 4 + y) * 32 + int(u * 8) * 4 + x] = 255
    data = encode([displayed(f) for f in turned(faces)], 32, 2)
    assert len(data) == 6 * 640 and face_bytes(16, 1) == 128
    face, u, v = face_point(0.64, 0.30, 0.71)
    lit = [i for i in range(0, len(data)) if i % 640 < 512 and i % 8 == 0 and data[i:i + 2] == b"\xff\xff"]
    assert lit == [face * 640 + (int(v * 8) * 8 + int(u * 8)) * 8], (lit, face, u, v)
    for f in range(6):       # the two directions of the mapping agree
        g, a, b = face_point(*face_direction(f, 0.3, 0.8))
        assert g == f and abs(a - 0.3) + abs(b - 0.8) < 1e-9
    blob = pack({0x10003: 0}, [data], 32, 2)
    assert len(blob) == 24 + 8 + 6 * 640 and struct.unpack_from("<6I", blob, 8 - 4)[4:] == (640, 0x10003)
    print("h3x_cubes.py: the check passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("input", nargs="?")
    parser.add_argument("output", nargs="?")
    parser.add_argument("--maps-dir", help="where the shared files are (default: the input's folder)")
    parser.add_argument("--check", action="store_true")
    options = parser.parse_args()
    if options.check:
        return check()
    if not options.output:
        parser.error("a retail map and an output file are needed")
    data, text = convert(options.input, options.maps_dir or os.path.dirname(os.path.abspath(options.input)))
    with open(options.output, "wb") as f:
        f.write(data)
    print(f"{os.path.basename(options.output)}: {text}, {len(data) / 1024:.0f} KB")


if __name__ == "__main__":
    sys.exit(main())
