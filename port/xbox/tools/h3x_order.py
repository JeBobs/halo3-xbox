#!/usr/bin/env python3
"""h3x_order.py: the last step of a map's conversion: the Xbox 360's byte order to the console's.

    h3x_order.py <map> <new map> --salt-file salt.bin [--jobs N]
    h3x_order.py <map> <new map> --salt-file salt.bin --check       (every page of a made one, turned back, is <map>'s)

The header, the tags, every resource page and the languages' string tables, turned round here instead of on the console each time
they are read (a campaign level: seconds of its load, and on 64 MB every page of the tags read, changed and written
again). The console's own code does it (port/data, as h3x_order.cpp's library), so the bytes are the ones it would
make. ORDER_MARK in the header's padding tells the console of it (port_cache_map_host_order); it still takes a map
without the mark and turns that round itself. (The tags' names, section 0, stay: the game never reads that index.)

The few blocks the console's code gives a copy of their own (cache_swap.cpp privatize_shared_block: 0.3 to 3 KB a map)
go into zeros of the tag section: behind the page table, which the conversion made shorter, or, where the section was
cut at its start (h3x_tagpack.py trim_prefix), there. Every other tool reads maps from before this step.
"""
import argparse
import ctypes
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import h3x_hash  # noqa: E402
import h3x_resources as R  # noqa: E402
from h3x_map import ORDER_MARK, ORDER_MARK_AT, PAGE, MapError, MapFile  # noqa: E402

DATA = os.path.join(TOOLS, "..", "..", "data")
SOURCES = [os.path.join(TOOLS, "h3x_order.cpp"), os.path.join(DATA, "resource_swap.cpp"), os.path.join(DATA, "geometry_swap.cpp")]
INCLUDED = [os.path.join(DATA, name) for name in ("cache_swap.cpp", "cache_swap.h", "cache_swap_internal.h",
                                                  "cache_swap_tables.inc", "resource_swap.h", "geometry_swap.h")]
LANGUAGES, LANGUAGE = 12, 0x44      # c_language_pack (include/text/language_pack.h)
COPIES = 0x4000                     # room asked for the copies; the most a map has needed is 2,656 bytes


def build_library(out):
    """The library, made if it is not there or older than its sources. OSError or CalledProcessError if it cannot be."""
    if not os.path.exists(out) or any(os.path.getmtime(s) > os.path.getmtime(out) for s in SOURCES + INCLUDED if os.path.exists(s)):
        static = ["-static"] if sys.platform == "win32" else ["-fPIC"]
        subprocess.run([shutil.which("c++") or shutil.which("g++") or "c++", "-std=c++17", "-O2", "-shared", *static,
                        "-DPORT_XBOX=1", "-DPORT_MS_ABI=", "-o", out] + SOURCES, check=True)
    return out


def load_library(path):
    lib = ctypes.CDLL(os.path.abspath(path))
    lib.h3o_tags.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p]
    lib.h3o_header.argtypes = [ctypes.c_void_p]
    lib.h3o_page.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32,
                             ctypes.c_int, ctypes.c_void_p]
    return lib


def turn_page(lib, header, tags, index, data, from_big_endian):
    page = ctypes.create_string_buffer(data, len(data))
    stats = (ctypes.c_uint32 * 64)()        # s_port_resource_swap_stats: +14 bounds errors, +15 layout errors
    if not lib.h3o_page(header, tags, index, page, len(data), from_big_endian, stats) or stats[14] or stats[15]:
        raise MapError(f"page {index} did not convert (errors {stats[14]}, {stats[15]}; resource {stats[16]}, kind {stats[17]})")
    return page.raw


def check(m, path, lib, salt):
    """What the console does with a made map, and that turning its pages back gives the pages it was made from."""
    with open(path, "rb") as f:
        made = f.read()
    header = made[:len(m.header)]
    deltas, sections = struct.unpack_from("<4i", header, 0x46C), [struct.unpack_from("<II", header, 0x47C + i * 8) for i in range(4)]
    resources, tags = (made[sections[i][0] + deltas[i]:][:sections[i][1]] for i in (1, 2))
    if struct.unpack_from("<i", header, 8)[0] != len(made) or h3x_hash.xor_words(made[len(header):]) != struct.unpack_from("<I", header, 0x2C4)[0]:
        raise MapError("the header's size or checksum is not the file's")
    turned, tags = ctypes.create_string_buffer(header, len(header)), ctypes.create_string_buffer(tags, len(tags))
    if lib.h3o_tags(turned, tags, 0, (ctypes.c_uint32 * 64)()) != 0:        # (marked: nothing but the page index)
        raise MapError("the console's code does not take it for a map in its order")
    pages = R.Sources(m, os.path.dirname(os.path.abspath(m.path)), salt)
    for index in range(m.pages.count):
        at = m.pages.at + index * PAGE
        offset, stored, size = struct.unpack_from("<iii", tags, at + 8)
        if not size:
            continue
        data = resources[offset:offset + stored]
        data = h3x_hash.inflate(data, size) if m.page(index)["codec"] != -1 else data
        hashes = h3x_hash.page_hashes(salt, data)
        if tags.raw[at + 0x14:at + 0x54] != hashes[3::-1] + hashes[4:] or turn_page(lib, turned, tags, index, data, 0) != pages.read_page(index):
            raise MapError(f"page {index} is not the one it was made from")
    print(f"{os.path.basename(path)}: {m.pages.count} pages, each with its checksums and, turned back, as before: ok", flush=True)
    return 0


def room_for_copies(m):
    """An offset in the tags with COPIES bytes of zeros that nothing uses, on 16 bytes."""
    for at in ((m.pages.at + m.pages.count * PAGE + 15) & ~15, 0):
        if not any(m.tags[at:at + COPIES]) and at + COPIES <= len(m.tags):
            return at
    raise MapError("no room in the tag section for the blocks that need a copy of their own")


def turn_strings(m, tags, strings):
    """The string tables ({id, offset} pairs, section 3) of the languages in the globals tag, and their digests, which
    the game checks before it uses one. tags and strings are changed (the digests are bytes in either order)."""
    start, size = m.sections[3]
    root = next((m.at(m.tag_addresses[i]) for i, group in m.tag_groups.items() if group == "matg"), None)
    if root is None:
        raise MapError("the map has no globals tag")
    turned = set()
    for o in range(root, min(root + 0x1000, len(m.tags) - LANGUAGE), 4):
        count, _, references, _ = struct.unpack_from(">4i", m.tags, o + 8)
        at, length = references - start, count * 8
        if any(m.tags[o:o + 8]) or count <= 0 or at < 0 or at + length > size:
            continue
        if at in turned:
            raise MapError("two languages share one string table")
        table = bytes(strings[at:at + length])
        if hashlib.sha1(table).digest() != m.tags[o + 0x18:o + 0x2C]:
            continue
        strings[at:at + length] = struct.pack(f"<{count * 2}I", *struct.unpack(f">{count * 2}I", table))
        tags[o + 0x18:o + 0x2C] = hashlib.sha1(strings[at:at + length]).digest()
        turned.add(at)
    if not turned:
        raise MapError("no language's strings were found")
    return len(turned)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--salt-file", help="the 34 bytes the page checksums start from (else found as h3x_animpack.py does)")
    parser.add_argument("--library", default=os.environ.get("H3X_ORDER_LIB"), help="h3x_order's library (else it is built)")
    parser.add_argument("--jobs", type=int, default=1, help="threads for the compression (the same bytes with any number)")
    parser.add_argument("--level", type=int, default=9)
    parser.add_argument("--check", action="store_true", help="check a map made before instead of making it")
    options = parser.parse_args()
    started = time.time()
    m = MapFile(options.input)
    near = os.path.dirname(os.path.abspath(options.input))
    salt = h3x_hash.find_salt(None, None, options.salt_file, near=(near,))
    lib = load_library(options.library or build_library(os.path.join(near, "h3x_order" + (".dll" if sys.platform == "win32" else ".so"))))

    if options.check:
        return check(m, options.output, lib, salt)

    source, strings = bytearray(m.tags), bytearray(m.read_section(3))
    languages = turn_strings(m, source, strings)
    free = room_for_copies(m)
    header = ctypes.create_string_buffer(bytes(m.header), len(m.header))
    tags = ctypes.create_string_buffer(bytes(source), len(source))
    stats = (ctypes.c_uint32 * 64)()        # s_port_cache_swap_stats: +4 unknown groups, +12 bounds errors
    copies = lib.h3o_tags(header, tags, free, stats)
    if not 0 <= copies <= COPIES or stats[4] or stats[12]:
        raise MapError(f"the tags did not convert (copies {copies}, unknown groups {stats[4]}, errors {stats[12]})")

    pages = R.Sources(m, near, salt)
    stored = []
    with ThreadPoolExecutor(options.jobs) as pool:
        for index in range(m.pages.count):
            record = m.page(index)
            if record["shared"] != -1:
                raise MapError(f"page {index} is another map's: not a map the converter made")
            data = pages.read_page(index)
            if data:
                data = turn_page(lib, header, tags, index, data, 1)
            stored.append(pool.submit(lambda d, packed: (len(d), h3x_hash.deflate(d, options.level) if packed and d else d,
                                                         h3x_hash.page_hashes(salt, d)), data, record["codec"] != -1))
        stored = [job.result() for job in stored]

    # the pages one after another, and their table, now in the console's order
    out = bytearray(tags.raw)
    section = bytearray()
    for index, (size, raw, hashes) in enumerate(stored):
        at = m.pages.at + index * PAGE
        old = m.page(index)
        if struct.unpack_from("<iii", out, at + 8) != (old["offset"], old["compressed"], old["size"]) or \
                struct.unpack_from("<I", out, at + 0x14)[0] != old["checksum"]:
            raise MapError(f"page {index}'s record is not where its table was")
        struct.pack_into("<ii", out, at + 8, len(section), len(raw))
        out[at + 0x14:at + 0x54] = hashes[3::-1] + hashes[4:]
        section += raw
        section += bytes(R.round_up(len(section), R.FILE_ALIGNMENT) - len(section))
    for index, (size, _, _) in enumerate(stored):
        if size == 0:                       # (a page of no bytes: at the section's end, as write_map)
            struct.pack_into("<i", out, m.pages.at + index * PAGE + 8, len(section))
    def finish(big):
        turned = ctypes.create_string_buffer(bytes(big), len(big))
        lib.h3o_header(turned)
        little = bytearray(turned.raw)
        little[ORDER_MARK_AT:ORDER_MARK_AT + 4] = ORDER_MARK
        return little

    file_size, _ = R.write_file(m, {0: m.read_section(0), 1: bytes(section), 2: bytes(out), 3: bytes(strings)},
                                options.output, finish)
    print(f"{os.path.basename(options.input)}: tags, {len(stored)} pages and {languages} languages' string tables in the "
          f"console's byte order; {copies} bytes of copies at {free:#x}; file {m.size} -> {file_size} bytes; "
          f"{time.time() - started:.0f} s", flush=True)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (MapError, h3x_hash.HashError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"h3x_order: {error}")
