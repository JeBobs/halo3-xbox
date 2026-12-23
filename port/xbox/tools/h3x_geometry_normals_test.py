#!/usr/bin/env python3
"""Checks --geometry-packed-normals without a map: which buffers keep a normal, where every kept field lands, and
that the console's loader (port/data/geometry_swap.cpp, when g++ is here) takes the new strides.

    h3x_geometry_normals_test.py
"""
import ctypes
import os
import random
import shutil
import subprocess
import tempfile
from types import SimpleNamespace as NS

import h3x_geometry as geometry
from h3x_geometry_check import FIELDS, columns_equal, swap_units, with_converted_normals

COUNT = 64


def strip_one(group, declaration, stride, vertex_type, packed):
    """(the shape decided for a buffer of random vertices, its retail bytes, its new bytes)"""
    data = random.Random(declaration).randbytes(COUNT * stride)
    buffer = NS(kind="vertex", index=0, declaration=declaration, count=COUNT, stride=stride, size=len(data), offset=0,
                uses=[(0, vertex_type)])
    shape = geometry.Shape(buffer)
    geometry._decide(NS(group=group, structures=[1]), shape, frozenset(geometry.CLASSES), (1,), packed)
    strip = NS(method="strip", resource=0, new_size=shape.size, shapes=[shape], geometry=NS(name="test"))
    return shape, data, geometry.build(strip, data)


def main():
    # the unit vectors along the axes, by hand: 10:11:11 to 11:11:10
    assert geometry.dhenn3_to_normpacked3(0x1FF) == 0x3FF
    assert geometry.dhenn3_to_normpacked3(0x3FF << 10) == 0x3FF << 11
    assert geometry.dhenn3_to_normpacked3(0x3FF << 21) == 0x1FF << 22

    lib = None
    folder = tempfile.mkdtemp(prefix="h3x_normals_")
    try:
        if shutil.which("g++"):
            path = os.path.join(folder, "swap.so")
            source = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "data", "geometry_swap.cpp")
            subprocess.run(["g++", "-std=c++17", "-shared", "-static", "-fPIC", "-DPORT_MS_ABI=", "-o", path, source], check=True)
            lib = ctypes.CDLL(path)
        else:
            print("no g++ here: the console's loader is not run")
        # (tag group, declaration, retail stride, vertex type) -> the new stride without and with the option
        for group, declaration, stride, kind, plain, kept in (
                ("mode", 2, 24, 1, 12, 16), ("mode", 3, 32, 2, 20, 24),
                ("sbsp", 1, 32, 0, 20, 20), ("sLdT", 2, 24, 1, 12, 12)):
            for packed, wanted in ((False, plain), (True, kept)):
                shape, before, after = strip_one(group, declaration, stride, kind, packed)
                assert shape.stride == wanted, (group, declaration, packed, shape.stride)
                fields = FIELDS[(declaration, stride, wanted)]
                if wanted != plain:
                    before = with_converted_normals(before, stride)
                for name, old, new, length, _ in fields:
                    assert columns_equal(before, old, stride, after, new, wanted, length), (declaration, wanted, name)
                if lib:
                    data = ctypes.create_string_buffer(after, len(after))
                    assert lib.port_geometry_swap_vertices(declaration, wanted, COUNT, data, len(after)) == 0
                    for v in range(COUNT):
                        for name, _, new, length, unit in fields:
                            at = v * wanted + new
                            assert data.raw[at:at + length] == bytes(swap_units(after[at:at + length], unit)), (declaration, wanted, name)
    finally:
        if lib and os.name == "nt":
            ctypes.windll.kernel32.FreeLibrary(ctypes.c_void_p(lib._handle))
        shutil.rmtree(folder, ignore_errors=True)
    print("ok")


if __name__ == "__main__":
    main()
