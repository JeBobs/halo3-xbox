#!/usr/bin/env python3
"""h3x_order.py: the last step of a map's conversion: the Xbox 360's byte order to the console's.

    h3x_order.py <map> <new map> --salt-file salt.bin [--jobs N]
    h3x_order.py <map> <new map> --salt-file salt.bin --check       (every page of a made one, turned back, is <map>'s)
    h3x_order.py --rename <made map>...                             ("Xbox 360" in the texts of maps made before: "Xbox")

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
import re
import struct
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
import h3x_cc  # noqa: E402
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
    return h3x_cc.build(out, SOURCES, ["-std=c++17", "-DPORT_XBOX=1", "-DPORT_MS_ABI="], INCLUDED)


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


def languages_of(tags, root, start, size, order):
    """The languages in the globals tag at root whose digests are right: where each is, its table's place and pairs, its
    text's place and bytes (places in section 3, which the map has at start)."""
    for o in range(root, min(root + 0x1000, len(tags) - LANGUAGE), 4):
        count, length, references, text = struct.unpack_from(order + "4i", tags, o + 8)
        if not any(tags[o:o + 8]) and count > 0 and length > 0 and start <= references <= start + size - count * 8 and \
                start <= text <= start + size - length:
            yield o, references - start, count, text - start, length


def our_name(text, offsets):
    """The texts with "Xbox" for "Xbox 360": each stays where it is (offsets), what it is shorter by is zeros behind it."""
    out, at = [], 0
    for one in bytes(text).split(b"\0"):
        new = re.sub(rb"(?i)(xbox)(?: |\xc2\xa0)?360", rb"\1", one)
        if new != one and any(at < o < at + len(one) for o in offsets):
            raise MapError("a text begins inside another one")
        out.append(new.ljust(len(one), b"\0"))
        at += len(one) + 1
    return b"\0".join(out)


def turn_strings(m, tags, strings):
    """The string tables ({id, offset} pairs, section 3) of the languages in the globals tag, our_name in their texts, and
    the digests, which the game checks before it uses one. tags and strings are changed (the digests are bytes in either
    order)."""
    root = next((m.at(m.tag_addresses[i]) for i, group in m.tag_groups.items() if group == "matg"), None)
    if root is None:
        raise MapError("the map has no globals tag")
    turned = set()
    for o, at, count, text, length in languages_of(m.tags, root, *m.sections[3], ">"):
        table = bytes(strings[at:at + count * 8])
        if hashlib.sha1(table).digest() != m.tags[o + 0x18:o + 0x2C]:
            continue
        if at in turned:
            raise MapError("two languages share one string table")
        pairs = struct.unpack(f">{count * 2}I", table)
        strings[at:at + count * 8] = struct.pack(f"<{count * 2}I", *pairs)
        tags[o + 0x18:o + 0x2C] = hashlib.sha1(strings[at:at + count * 8]).digest()
        if hashlib.sha1(strings[text:text + length]).digest() != m.tags[o + 0x2C:o + 0x40]:
            raise MapError("a language's texts are not what their digest says")
        strings[text:text + length] = our_name(strings[text:text + length], pairs[1::2])
        tags[o + 0x2C:o + 0x40] = hashlib.sha1(strings[text:text + length]).digest()
        turned.add(at)
    if not turned:
        raise MapError("no language's strings were found")
    return len(turned)


def rename_made(path):
    """our_name in a map that this step made before it knew of it: the texts, their digests, and in the header what
    write_file (h3x_resources.py) makes of the contents: the checksum and the identity, or a copy of the old map on the
    console's drive would pass for this one."""
    with open(path, "rb") as f:
        data = bytearray(f.read())
    if data[ORDER_MARK_AT:ORDER_MARK_AT + 4] != ORDER_MARK:
        raise MapError(f"{path}: not a finished map")
    first, tags_at, tags_size = struct.unpack_from("<III", data, 0x10)
    base, deltas = struct.unpack_from("<I", data, 0x2E8)[0], struct.unpack_from("<4i", data, 0x46C)
    start, size = struct.unpack_from("<II", data, 0x47C + 3 * 8)
    tags_at, texts_at = tags_at + deltas[2], start + deltas[3]
    tags, strings, checksum = data[tags_at:tags_at + tags_size], data[texts_at:texts_at + size], h3x_hash.xor_words(data[0x3000:], 0)
    if hashlib.sha1(tags).digest() != data[0x344:0x358] or struct.pack("<I", checksum) != data[0x2C4:0x2C8]:
        raise MapError(f"{path}: the header is not this map's")
    _, groups, count, instances = struct.unpack_from("<iIiI", tags, first - base)
    root = next(a - base for g, _, a in struct.iter_unpack("<hHI", tags[instances - base:instances - base + count * 8])
                if g >= 0 and a and tags[groups - base + g * 16:groups - base + g * 16 + 4] in (b"matg", b"gtam"))
    found = changed = 0
    for o, at, count, text, length in list(languages_of(tags, root, start, size, "<")):
        table, old = strings[at:at + count * 8], strings[text:text + length]
        if hashlib.sha1(table).digest() != tags[o + 0x18:o + 0x2C]:
            continue
        if hashlib.sha1(old).digest() != tags[o + 0x2C:o + 0x40]:
            raise MapError(f"{path}: a language's texts are not what their digest says")
        new = our_name(old, struct.unpack(f"<{count * 2}I", table)[1::2])
        found, changed = found + 1, changed + (new != old)
        strings[text:text + length] = new
        tags[o + 0x2C:o + 0x40] = hashlib.sha1(new).digest()
    if not found:
        raise MapError(f"{path}: no language's strings were found")
    if changed:
        data[tags_at:tags_at + tags_size], data[texts_at:texts_at + size] = tags, strings
        both = bytes(data[0x330:0x344]) + hashlib.sha1(tags).digest()
        data[0x330:0x36C] = both + hashlib.sha1(R.IDENTITY + both).digest()
        data[0x16C:0x174] = hashlib.sha1(R.IDENTITY + b" timestamp" + both).digest()[:8]
        data[0x2C4:0x2C8] = struct.pack("<I", h3x_hash.xor_words(data[0x3000:], 0))
        with open(path + ".part", "wb") as f:
            f.write(data)
        os.replace(path + ".part", path)
    print(f"{os.path.basename(path)}: {found} languages, {changed} changed", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--salt-file", help="the 34 bytes the page checksums start from (else found as h3x_animpack.py does)")
    parser.add_argument("--library", default=os.environ.get("H3X_ORDER_LIB"), help="h3x_order's library (else it is built)")
    parser.add_argument("--jobs", type=int, default=1, help="threads for the compression (the same bytes with any number)")
    parser.add_argument("--level", type=int, default=9)
    parser.add_argument("--check", action="store_true", help="check a map made before instead of making it")
    if sys.argv[1:2] == ["--rename"]:
        for path in sys.argv[2:]:
            rename_made(path)
        return 0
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
