#!/usr/bin/env python3
"""A map's tags and pages converted by the console's own code (port/data), on this computer.

    byte_order.py <map>...

The tags, against each struct converted on its own: Halo 3's cache builder stores equal blocks once, whatever their types: 5 to 34 blocks of a map share their bytes with
one of another layout (an object reference, two 16-bit numbers, with a 32-bit one). privatize_shared_block
(port/data/cache_swap.cpp) gives those a copy of their own. Built here as the original Xbox builds it (PORT_XBOX: no
second copy of the tags), it must leave no struct's numbers wrong.

The pages, to the console's order and back: a page still in memory when its map is loaded again is turned back to the
disc's order first (tag_resource_page_relocated_to_disc_order), so the bytes must come out as they were.

Needs clang++ for 64-bit Windows.
"""
import ctypes
import os
import struct
import subprocess
import sys
import tempfile
from collections import Counter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools64"))
import h3x_tagpack as T  # noqa: E402
import h3x_verify  # noqa: E402

DATA = os.path.join(HERE, "..", "..", "data")
# (tag space is 32-bit addresses: the tags and the copies are put below 4 GB)
LOW = """#include <windows.h>
extern "C" __declspec(dllexport) void *port_low4g_reserve_commit(size_t size) {
    for (size_t at = 0x10000000u; at + size < 0xf0000000u; at += 0x100000u)
        if (void *p = VirtualAlloc((void *)at, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)) return p;
    return 0;
}
extern "C" void port_low4g_release(void *base) { VirtualFree(base, 0, MEM_RELEASE); }
"""


def library(folder):
    low, dll = os.path.join(folder, "low.cpp"), os.path.join(folder, "swap.dll")
    with open(low, "w") as f:
        f.write(LOW)
    subprocess.run(["clang++", "-std=c++17", "-O1", "-w", "-shared", "-DPORT_XBOX", "-DPORT_MS_ABI=", "-o", dll,
                    low] + [os.path.join(DATA, name) for name in ("cache_swap.cpp", "resource_swap.cpp", "geometry_swap.cpp")] +
                   ["-Wl,/export:" + name for name in ("port_cache_swap_tags", "port_cache_swap_header",
                                                       "port_resource_zone_view_init", "port_resource_swap_page")], check=True)
    return ctypes.CDLL(dll)


def check(lib, path):
    reader = h3x_verify.Reader(path, os.path.dirname(path))
    disc, base = bytes(reader.t), T.TAG_MEMORY_END - len(reader.t)
    header = ctypes.create_string_buffer(bytes(reader.m.h), 0x3000)
    lib.port_cache_swap_header(header)
    lib.port_low4g_reserve_commit.restype = ctypes.c_void_p
    at = lib.port_low4g_reserve_commit(ctypes.c_size_t(len(disc)))
    ctypes.memmove(at, disc, len(disc))
    stats = (ctypes.c_uint32 * 64)()
    assert lib.port_cache_swap_tags(header, ctypes.c_void_p(at), 1, stats), "the conversion failed"
    ops, structs, names, groups = T.tables()
    layouts = {}

    def layout(index):
        """its numbers (big-endian, little-endian), and [(offset, element)] of its blocks"""
        if index not in layouts:
            text, blocks, cur = "", [], 0
            for kind, count, arg in ops[structs[index][1]:structs[index][1] + structs[index][2]]:
                size = structs[arg][0] if kind == T.INLINE else T.WIDTH[kind]
                if kind == T.INLINE:
                    inner = layout(arg)
                    text += inner[2] * count
                    blocks += [(cur + k * size + o, a) for k in range(count) for o, a in inner[3]]
                elif kind in (T.S16, T.S32, T.S64):
                    text += f"{count}{'HIQ'[(T.S16, T.S32, T.S64).index(kind)]}"
                elif kind == T.BLOCK:       # (its address is the copy's, if it has one)
                    text += "I4x4x" * count
                    blocks += [(cur + k * size, arg) for k in range(count)]
                else:                       # (references, data and pointers are never shared with another type)
                    text += f"{size * count}x"
                cur += size * count
            layouts[index] = struct.Struct(">" + text), struct.Struct("<" + text), text, blocks
        return layouts[index]

    wrong, seen, copies = Counter(), set(), set()
    todo = [(o, o + at, si, 1) for o, si, _ in T.Walk(disc, base, header_address(disc, base)).roots.values()]
    while todo:
        source, now, index, count = todo.pop()
        if (now, index, count) in seen:
            continue
        seen.add((now, index, count))
        big, little, _, blocks = layout(index)
        size = structs[index][0]
        have = ctypes.string_at(now, size * count)
        if any(big.unpack_from(disc, source + k * size) != little.unpack_from(have, k * size) for k in range(count)):
            wrong[names[index]] += 1
        for k in range(count):
            for offset, element in blocks:
                number, address = struct.unpack_from(">iI", disc, source + k * size + offset)
                child = address - base
                if number > 0 and address and structs[element][0] and 0 <= child <= len(disc) - number * structs[element][0]:
                    host = (struct.unpack_from("<I", have, k * size + offset + 4)[0] - base + at) & 0xFFFFFFFF
                    if host != child + at:
                        copies.add(host)
                    todo.append((child, host, element, number))
    view, there_bad, back_bad = (ctypes.c_uint64 * 8)(), 0, 0
    assert lib.port_resource_zone_view_init(header, ctypes.c_void_p(at), view), "no resources"
    pages = sorted({page for page, *_ in reader.part_lengths().values() if page >= 0})
    for page in pages:
        data = bytes(reader.page_data(page))
        buffer = ctypes.create_string_buffer(data, len(data) or 1)
        there_bad += not lib.port_resource_swap_page(view, page, buffer, len(data), 1, None)
        lib.port_resource_swap_page(view, page, buffer, len(data), 0, None)
        back_bad += buffer.raw[:len(data)] != data
        reader.cache.pop(page, None)
    return len(seen), len(copies), wrong, len(pages), there_bad, back_bad


def header_address(disc, base):
    at = -1
    while (at := disc.find(b"tags", at + 1)) >= 0:
        if at >= 0x24 and at % 4 == 0:
            groups, address, count, instances = struct.unpack_from(">iIiI", disc, at - 0x24)
            if 0 < groups < 400 and 0 < count < 0x10000 and base <= min(address, instances) and max(address, instances) < T.TAG_MEMORY_END:
                return at - 0x24 + base
    raise SystemExit("no tags header")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        swap, failed = library(folder), 0
        for name in sys.argv[1:]:
            total, copied, bad, pages, there, back = check(swap, name)
            failed += sum(bad.values()) + there + back
            print(f"{os.path.basename(name):20s} {total} blocks, {copied} copies made, {sum(bad.values())} WRONG {dict(bad)}; "
                  f"{pages} pages, {there} NOT CONVERTED, {back} NOT THE SAME turned back", flush=True)
    sys.exit(failed != 0)
