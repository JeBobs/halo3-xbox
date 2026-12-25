#!/usr/bin/env python3
"""The checksums of a Halo 3 resource page, and the codec the game reads pages with.

The game checks every page it reads (tu/blamlibxbox/tag_resource_cache_paging.cpp
tag_resource_page_is_hash_valid, and the reader's own check of the whole page while it streams
in). A page record carries

    +0x14  the inverse of CRC-32 of the page's bytes (as they are in memory, decompressed)
    +0x18  SHA-1 of salt + the whole page
    +0x2c  SHA-1 of salt + its first min(size, 1024) bytes
    +0x40  SHA-1 of salt + its last  min(size, 1024) bytes

where salt is the first 34 bytes of resource section "00" of the Xbox 360 executable
(security_initialize_hash; XHashMemory is SHA-1). All four were reproduced on every retail page
of mainmenu.map, shared.map and riverworld.map that those maps use.

The salt is not in this repository. It is read from the user's own retail files: default.xex
gives the section's address (its header is not encrypted) and the decrypted image the port's
build already makes from it (default.pe, a flat memory image based at the XEX's image base)
gives the bytes.

Compressed pages are raw deflate streams (RFC 1951; codec 7eda2ab4-80cf-4905-9343-a8bda0c7b36c,
the game's own inflater). Retail streams hold dynamic, fixed and stored blocks, none of them
marked final, and end with an empty fixed block that is: deflate() writes the same shape.
"""

import hashlib
import os
import struct
import zlib

SALT_BYTES = 34
SECTION_BYTES = 0x138


class HashError(Exception):
    pass


def xex_resource_sections(xex_path):
    """Name -> (address, size) of the executable's resource sections, and its image base."""
    with open(xex_path, "rb") as f:
        head = f.read(0x18)
        if head[:4] != b"XEX2":
            raise HashError(f"{xex_path}: not an Xbox 360 executable (XEX2)")
        count = struct.unpack_from(">I", head, 0x14)[0]
        table = f.read(8 * count)
        sections, base = {}, None
        for i in range(count):
            key, value = struct.unpack_from(">II", table, 8 * i)
            if key == 0x000002FF:  # resource info: its size, then entries of name[8], address, size
                f.seek(value)
                size = struct.unpack(">I", f.read(4))[0]
                data = f.read(size - 4)
                for k in range(len(data) // 16):
                    name = data[k * 16: k * 16 + 8].split(b"\0")[0].decode("latin-1")
                    sections[name] = struct.unpack_from(">II", data, k * 16 + 8)
            elif key == 0x00010201:  # image base address
                base = value
    if base is None or "00" not in sections:
        raise HashError(f"{xex_path}: no image base or no resource section \"00\"")
    return sections, base


def read_salt(xex_path, pe_path):
    sections, base = xex_resource_sections(xex_path)
    address, size = sections["00"]
    if size != SECTION_BYTES:
        raise HashError(f"section \"00\" of {xex_path} is {size} bytes, not {SECTION_BYTES}")
    with open(pe_path, "rb") as f:
        f.seek(address - base)
        data = f.read(SALT_BYTES)
    if len(data) != SALT_BYTES:
        raise HashError(f"{pe_path}: too short to hold the executable's section \"00\" at {address:#x}")
    return data


def find_salt(xex=None, pe=None, salt_file=None, near=()):
    """The salt from --salt-file, or from default.xex + default.pe given or found beside the maps."""
    if salt_file:
        with open(salt_file, "rb") as f:
            data = f.read()
        if len(data) < SALT_BYTES:
            raise HashError(f"{salt_file}: fewer than {SALT_BYTES} bytes")
        return data[:SALT_BYTES]
    # $HALO3_DISC is the folder the port's own build takes default.xex from (port/build/container/build.sh)
    folders = [os.environ.get("HALO3_DISC")] + [d for d in near if d]
    for d in near:   # ... or from a folder halo3-disc beside the maps' folder, or one further up
        up = os.path.abspath(d) if d else None
        for _ in range(2):
            if up:
                up = os.path.dirname(up)
                folders.append(os.path.join(up, "halo3-disc"))
    folders = [d for d in folders if d]
    if not xex:
        xex = next((os.path.join(d, "default.xex") for d in folders if os.path.exists(os.path.join(d, "default.xex"))), None)
    if not pe:
        pe = next((os.path.join(d, "default.pe") for d in folders if os.path.exists(os.path.join(d, "default.pe"))), None)
    if not xex or not pe:
        raise HashError("the page checksums need the retail executable: give --xex default.xex and --pe default.pe "
                        "(the decrypted image, as the port's build makes it), or --salt-file")
    return read_salt(xex, pe)


def page_hashes(salt, data):
    """The 64 bytes of a page record from +0x14: checksum and the three hashes."""
    chunk = min(len(data), 0x400)
    return struct.pack(">I", zlib.crc32(data) ^ 0xFFFFFFFF) + hashlib.sha1(salt + data).digest() + \
        hashlib.sha1(salt + data[:chunk]).digest() + hashlib.sha1(salt + data[len(data) - chunk:]).digest()


def xor_words(data, value=0):
    """The header's cached_map_checksum (+0x2c4) is this over everything after the header: the XOR of the file's
    big-endian 32-bit words. The game makes it while it copies a map to the hard disk's cache (the XOR of 64-bit
    words, then of their halves: cache_files_windows_realtime_checksum) and gives the copy up if the header says
    otherwise. Reproduced on the retail mainmenu.map, riverworld.map and shared.map. `data` must be whole words."""
    if len(data) % 8:
        raise HashError("the checksum's data is not in whole 64-bit words")
    view = memoryview(data)
    piece = 1 << 20
    for start in range(0, len(view), piece):
        chunk = bytes(view[start:start + piece])
        if len(chunk) != piece:
            chunk += bytes(piece - len(chunk))   # zeros change nothing
        n = int.from_bytes(chunk, "big")
        bits = piece * 8
        while bits > 32:
            bits //= 2
            n = (n >> bits) ^ (n & ((1 << bits) - 1))
        value ^= n
    return value


def file_body_checksum(f):
    """xor_words over an open file from the end of its header."""
    f.seek(0x3000)
    value = 0
    while True:
        chunk = f.read(1 << 22)
        if not chunk:
            return value
        value = xor_words(chunk[:len(chunk) & ~7], value)


_DEFLATE_LIB = None


def _deflate_lib():
    """The library $H3X_DEFLATE_LIB names (h3x_deflate.c with zlib 1.3: the converter's packages), else None."""
    global _DEFLATE_LIB
    if _DEFLATE_LIB is None:
        # (set once it is known: a page compressed by another thread meanwhile must not take Python's own zlib)
        found = False
        path = os.environ.get("H3X_DEFLATE_LIB")
        if path:
            import ctypes
            lib = ctypes.CDLL(path)
            lib.h3x_deflate.restype = ctypes.c_long
            lib.h3x_deflate.argtypes = [ctypes.c_char_p, ctypes.c_ulong, ctypes.c_int, ctypes.c_char_p, ctypes.c_ulong]
            found = lib
        _DEFLATE_LIB = found
    return _DEFLATE_LIB or None


def deflate(data, level=9):
    """A raw deflate stream shaped as the retail ones: no data block is final, an empty fixed block ends it.
    (With $H3X_DEFLATE_LIB: the same calls through zlib 1.3 itself, so that every computer writes the same bytes.)"""
    lib = _deflate_lib()
    if lib is not None:
        import ctypes
        data = bytes(data)
        capacity = len(data) + (len(data) >> 12) + (len(data) >> 14) + (len(data) >> 25) + 64
        out = ctypes.create_string_buffer(capacity)
        size = lib.h3x_deflate(data, len(data), level, out, capacity)
        if size < 0:
            raise HashError("deflate failed")
        return out.raw[:size]
    co = zlib.compressobj(level, zlib.DEFLATED, -15)
    out = co.compress(data)
    out += co.flush(zlib.Z_BLOCK)   # ends the last data block without marking it final
    out += co.flush(zlib.Z_FINISH)  # the empty final block (fixed codes: 10 bits)
    return out


def inflate(raw, expected_size):
    d = zlib.decompressobj(-15)
    data = d.decompress(raw)
    if not d.eof or d.unused_data:
        raise HashError("a deflate stream does not end where its page says")
    if len(data) != expected_size:
        raise HashError(f"a page inflates to {len(data)} bytes, its record says {expected_size}")
    return data


# ---- a deflate block walker (only to look at streams: block types and where they end) ----

class _Bits:
    def __init__(self, data):
        self.d, self.pos = data, 0

    def get(self, n):
        v = 0
        for i in range(n):
            v |= ((self.d[self.pos >> 3] >> (self.pos & 7)) & 1) << i
            self.pos += 1
        return v


def _build(lengths):
    count = {}
    for n in lengths:
        count[n] = count.get(n, 0) + 1
    count[0] = 0
    code, next_code = 0, {}
    for bits in range(1, 16):
        code = (code + count.get(bits - 1, 0)) << 1
        next_code[bits] = code
    table = {}
    for symbol, n in enumerate(lengths):
        if n:
            table[(n, next_code[n])] = symbol
            next_code[n] += 1
    return table


def _decode(bits, table):
    code = 0
    for n in range(1, 16):
        code = (code << 1) | bits.get(1)
        symbol = table.get((n, code))
        if symbol is not None:
            return symbol
    raise HashError("a deflate stream has a code no table holds")


_LBASE = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258]
_LEXT = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0]
_DEXT = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13]
_ORDER = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]
_FIXED = (_build([8] * 144 + [9] * 112 + [7] * 24 + [8] * 8), _build([5] * 30))


def walk_blocks(raw):
    """The blocks of a raw deflate stream: [(type, final, bytes it makes)], and the stream's length in bytes.
    Slow (pure Python): for samples."""
    bits = _Bits(raw)
    blocks = []
    while True:
        final, kind = bits.get(1), bits.get(2)
        made = 0
        if kind == 0:
            bits.pos = (bits.pos + 7) & ~7
            made = bits.get(16)
            if bits.get(16) != made ^ 0xFFFF:
                raise HashError("a stored block's length check fails")
            bits.pos += made * 8
        elif kind in (1, 2):
            if kind == 1:
                literals, distances = _FIXED
            else:
                hlit, hdist, hclen = bits.get(5) + 257, bits.get(5) + 1, bits.get(4) + 4
                lengths = [0] * 19
                for i in range(hclen):
                    lengths[_ORDER[i]] = bits.get(3)
                codes = _build(lengths)
                lengths = []
                while len(lengths) < hlit + hdist:
                    s = _decode(bits, codes)
                    if s < 16:
                        lengths.append(s)
                    elif s == 16:
                        lengths += [lengths[-1]] * (3 + bits.get(2))
                    elif s == 17:
                        lengths += [0] * (3 + bits.get(3))
                    else:
                        lengths += [0] * (11 + bits.get(7))
                literals, distances = _build(lengths[:hlit]), _build(lengths[hlit:])
            while True:
                s = _decode(bits, literals)
                if s < 256:
                    made += 1
                elif s == 256:
                    break
                else:
                    made += _LBASE[s - 257] + bits.get(_LEXT[s - 257])
                    bits.get(_DEXT[_decode(bits, distances)])
        else:
            raise HashError("a deflate block of the reserved type")
        blocks.append((kind, final, made))
        if final:
            return blocks, (bits.pos + 7) >> 3
