#!/usr/bin/env python3
"""Detail levels for the models of a Halo 3 map (h3x_resources.py --detail-levels; tools64/h3x_geometry.py calls it): for
every mesh, shorter lists of triangles for when it is small on the screen. h3x_lod.c makes them, port/xbox/override/tu/
graphicslibxbox/render_mesh.cpp draws them. The Xbox 360 had no need
of them: a floor plate of Halo's trench, 60 pixels wide, is drawn with its 992 triangles.

A level is a list of indices over the mesh's own vertices and a few more behind them. It lies behind the retail indices in
the mesh's index buffer, whose last 16-bit numbers (big-endian here, as all of it) say what is there:

    for each level, the finest first: its error in the game's units (a float in two numbers), then for each part of the
        mesh where its indices start in the buffer (two numbers, the high one first) and how many there are (the same)
    how many levels, how many parts, and the two numbers of MARK

Every part of a mesh changes level at once: its parts' borders stay closed. A level's indices are lists of triangles,
whatever the retail ones are.

    h3x_lod.py            checks itself
"""
import ctypes
import os
import shutil
import struct
import subprocess
import sys
from array import array

MARK = (0x4C4F, 0x4453)
ERRORS = (0.025,)       # of half the model's diagonal: the levels, the finest first. (0.015 and 0.04 cost Halo's models twice as much)
LEAST_TRIANGLES = 100   # a mesh of fewer is left alone
WORTH = 500             # triangles a level must save for each KB it takes, all of the model's objects in the map together

_library = None


def library():
    """h3x_lod.c as a library: the one $H3X_LOD_LIB names (converter/engine.py builds it), else made beside its source. OSError
    or CalledProcessError without a C compiler."""
    global _library
    if _library is None:
        near = os.path.dirname(os.path.abspath(__file__))
        path, source = os.environ.get("H3X_LOD_LIB"), os.path.join(near, "h3x_lod.c")
        if not path:
            path = os.path.join(near, "h3x_lod" + (".dll" if sys.platform == "win32" else ".so"))
            if not os.path.exists(path) or os.path.getmtime(source) > os.path.getmtime(path):
                static = ["-static"] if sys.platform == "win32" else ["-fPIC"]
                subprocess.run([shutil.which("cc") or shutil.which("gcc") or "cc", "-O2", "-shared", *static, "-o", path, source, "-lm"],
                               check=True)
        _library = ctypes.CDLL(os.path.abspath(path))
        _library.h3x_lod_levels.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p,
                                            ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p,
                                            ctypes.c_void_p]
    return _library


def triangles_of(indices, strip):
    """The triangles of a part's indices, flat; those without an area by their indices are left out."""
    out = array("I")
    if not strip:
        return array("I", indices[:len(indices) // 3 * 3])
    turn = 0
    for a, b, c in zip(indices, indices[1:], indices[2:]):
        if c == 0xFFFF or b == 0xFFFF or a == 0xFFFF:
            turn = 0                                    # (the next triangle is the first of its strip)
            continue
        if a != b and b != c and a != c:
            out.extend((b, a, c) if turn else (a, b, c))
        turn ^= 1
    return out


def levels_of(vertices, stride, bounds, indices, strip, parts, placed=1):
    """vertices: a mesh's retail ones; indices: its buffer's (array('H')); parts: [(start, count)]; placed: how many of it a map has.
    Returns (the vertices to put behind them, the numbers to put behind the indices, how many triangles the mesh has, and how
    many each level), or None if there is nothing to gain."""
    given = len(vertices) // stride
    triangles, materials = array("I"), bytearray()
    for number, (start, count) in enumerate(parts):
        if start + count > len(indices):
            return None
        made = triangles_of(indices[start:start + count], strip)
        triangles += made
        materials += bytes([number]) * (len(made) // 3)
    total = len(materials)
    if total < LEAST_TRIANGLES or max(triangles) >= given:
        return None
    radius = sum((bounds[2 * k + 1] - bounds[2 * k]) ** 2 for k in range(3)) ** 0.5 / 2
    extra = min(2 * total, 0xFFFF - given)              # (0xFFFF: a strip's break)
    if radius <= 0 or extra <= 0:
        return None
    room = ctypes.create_string_buffer(bytes(vertices), stride * (given + extra))
    limits = [radius * e for e in ERRORS]
    out, counts = array("I", bytes(12 * total * len(limits))), array("I", bytes(1024 * len(limits)))
    count = library().h3x_lod_levels(room, stride, given, extra, (ctypes.c_double * 6)(*bounds), triangles.buffer_info()[0],
                                     (ctypes.c_char * total).from_buffer(materials), total, (ctypes.c_double * len(limits))(*limits), len(limits),
                                     out.buffer_info()[0], counts.buffer_info()[0])
    if count < given:
        raise MemoryError("h3x_lod_levels")
    lists, table, last, kept = array("H"), array("H"), total, []
    for level, limit in enumerate(limits):
        each = counts[256 * level:256 * level + len(parts)]
        own = len({i for i in out[3 * total * level:3 * (total * level + sum(each))] if i >= given})
        # (the console's vertices are 12 bytes shorter than the retail ones: tools64/h3x_geometry.py)
        if (last - sum(each)) * placed * 1024 < WORTH * (6 * sum(each) + own * (stride - 12)):
            continue
        last = sum(each)
        table.extend(struct.unpack(">2H", struct.pack(">f", limit)))
        at = 3 * total * level
        for n in each:
            start = len(indices) + len(lists)
            table.extend((start >> 16, start & 0xFFFF, 3 * n >> 16, 3 * n & 0xFFFF))
            lists.extend(out[at:at + 3 * n].tolist())
            at += 3 * n
        kept.append(last)
    if not kept:
        return None
    # (the vertices of a level that was left out go too)
    used = sorted({i for i in lists if i >= given})
    if len(used) < count - given:
        new = {old: given + k for k, old in enumerate(used)}
        lists = array("H", [new.get(i, i) for i in lists])
    behind = b"".join(room.raw[stride * i:stride * (i + 1)] for i in used)
    return behind, lists + table + array("H", (len(kept), len(parts), *MARK)), total, kept


def read_table(numbers):
    """What the console reads: [(error, [(start, count)])] of an index buffer's numbers, [] if it has no levels."""
    if len(numbers) < 4 or tuple(numbers[-2:]) != MARK:
        return []
    levels, parts = numbers[-4], numbers[-3]
    at = len(numbers) - 4 - levels * (2 + 4 * parts)
    out = []
    for _ in range(levels):
        error = struct.unpack(">f", struct.pack(">2H", *numbers[at:at + 2]))[0]
        rows = [numbers[at + 2 + 4 * k:at + 6 + 4 * k] for k in range(parts)]
        out.append((error, [(a << 16 | b, c << 16 | d) for a, b, c, d in rows]))
        at += 2 + 4 * parts
    return out


def check():
    """A plate of 20 by 20 squares with a groove a fiftieth of its width across: coarse, it is a few triangles on the same plane."""
    side, vertices, indices = 21, bytearray(), array("H")
    for y in range(side):
        for x in range(side):
            z = 0x7000 if x == 10 else 0x8000
            vertices += struct.pack(">4H2HI8x", x * 3276, y * 3276, z, 0, x * 3276, y * 3276, 0x1FF << 21 | 0x200 << 21)
    for y in range(side - 1):
        for x in range(side - 1):
            a = y * side + x
            indices.extend((a, a + 1, a + side, a + 1, a + side + 1, a + side))
    bounds = (0, 10, 0, 10, 0, 1)
    behind, more, total, kept = levels_of(bytes(vertices), 24, bounds, indices, False, [(0, 1200), (1200, 1200)])
    assert total == 800 and kept[-1] < 40, (total, kept)
    everything = indices + more
    count = side * side + len(behind) // 24
    points = [struct.unpack_from(">3H", bytes(vertices) + behind, 24 * v) for v in range(count)]
    table = read_table(everything)
    assert [sum(n for _, n in rows) // 3 for _, rows in table] == kept
    for error, rows in table:
        area = 0
        for start, n in rows:
            for t in range(start, start + n, 3):
                a, b, c = (points[v] for v in everything[t:t + 3])          # (an index too many fails here)
                turn = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])
                assert turn >= 0, "a triangle turned over"
                area += turn / 2
        assert abs(area / (3276 * 20) ** 2 - 1) < 1e-6, area                # the whole plate, once
    assert read_table(indices) == []
    assert list(triangles_of(array("H", (0, 1, 2, 3, 0xFFFF, 4, 5, 6)), True)) == [0, 1, 2, 2, 1, 3, 4, 5, 6]
    print(f"ok: {total} triangles, then {kept}")


if __name__ == "__main__":
    check()
