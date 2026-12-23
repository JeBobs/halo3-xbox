#!/usr/bin/env python3
"""Checks h3x_geometry.py on retail maps, in memory (no map is written):

    h3x_geometry_check.py <retail.map> [...] [--geometry-strip CLASSES] [--geometry-light-words N[,N]]
                          [--maps-dir DIR] [--no-port-code]

For each map and each set of classes (without --geometry-strip: the module's default set, then all of them):
every render geometry resource is stripped (plan, build, patches), the patches are applied to a copy of the tags,
and the result is read back by this file's own reader (it shares no code with h3x_geometry.py: its own walk of the
resource records, control data and fix-ups, its own table of where each kept field lies) and compared with the
retail data:

  - the patches change nothing but vertex buffer descriptors (count, stride, size) and buffer addresses in
    fix-up lists of geometry resources, and no two of them disagree about a byte;
  - every buffer lies inside its new part, on 4 bytes, apart from the others; size = count x stride;
  - every index buffer and every vertex buffer that is not stripped holds the retail bytes; an emptied buffer
    has no vertices and no bytes;
  - EVERY KEPT FIELD OF EVERY VERTEX IS THE RETAIL VERTEX'S, byte for byte (position, texture coordinates, node
    numbers, weights; the lighting words kept);
  - resources that share a fix-up list still agree with it, each with its own control data.

Then, unless --no-port-code, the console's own loader code (port/data: cache_swap.cpp, resource_swap.cpp,
geometry_swap.cpp, compiled here with g++ as h3x_swapcheck.py does) is run on the result:

  - port_geometry_swap_vertices takes every stripped buffer, and what it leaves in each kept field is what it
    leaves in that field of the retail vertex (so the renderer finds the bytes it finds today, at the new
    offsets);
  - port_cache_swap_tags over the patched tags, then port_resource_swap_paged_data over every new part: no bounds
    or layout error, the vertex and index counts of the new tables, and the bytes the two steps above predict.

Last, bytes before and after by declaration, for all the map's geometry and for what its zone sets require.
"""

import argparse
import ctypes
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from array import array
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_geometry  # noqa: E402
from h3x_map import HEADER_SIZE, MapFile  # noqa: E402

GEOMETRY_TYPE = bytes.fromhex("8aeb8021f60a4164970c709123365545")
NAMES = {1: "world", 2: "rigid", 3: "skinned", 4: "lightmap coordinates", 6: "per-vertex lighting", 9: "PRT ambient",
         10: "PRT linear", 11: "PRT quadratic", 14: "per-vertex colour", 20: "decorator instances",
         24: "decorator model", 25: "particle model", 26: "water (a)", 27: "water (b)"}
# This file's own statement of the stripped layouts: (declaration, retail stride, new stride) -> the kept fields
# as (name, offset in the retail vertex, offset in the stripped vertex, bytes, bytes of a unit the console swaps)
FIELDS = {
    (1, 32, 20): [("position", 0, 0, 12, 4), ("texture coordinates", 12, 12, 8, 4)],
    (2, 24, 12): [("position", 0, 0, 8, 2), ("texture coordinates", 8, 8, 4, 2)],
    (3, 32, 20): [("position", 0, 0, 8, 2), ("texture coordinates", 8, 8, 4, 2), ("node numbers", 24, 12, 4, 4),
                  ("weights", 28, 16, 4, 4)],
    # --geometry-packed-normals (the normal is converted: compared after the same conversion of the retail one)
    (2, 24, 16): [("position", 0, 0, 8, 2), ("texture coordinates", 8, 8, 4, 2), ("normal", 12, 12, 4, 4)],
    (3, 32, 24): [("position", 0, 0, 8, 2), ("texture coordinates", 8, 8, 4, 2), ("normal", 12, 12, 4, 4),
                  ("node numbers", 24, 16, 4, 4), ("weights", 28, 20, 4, 4)],
}
EMPTIED = {9: 4, 10: 4, 11: 12}
PORT_SOURCES = ("cache_swap.cpp", "resource_swap.cpp", "geometry_swap.cpp")
RESOURCE_STATS = ("resources", "paged_blocks", "paged_elements", "vertex_buffers", "vertices", "index_buffers", "indices",
                  "animation_members", "animation_codecs", "functions", "mopp_codes", "opaque_data", "opaque_bytes",
                  "absent_buffers", "bounds_errors", "layout_errors", "first_error_resource", "first_error_kind",
                  "first_error_value")


# ---- this file's own readers ----

class Pages:
    """The retail pages of a map and of the shared maps it reads from."""

    def __init__(self, m, maps_dir):
        self.m, self.maps_dir = m, maps_dir
        self.files = {-1: (m.f, m.resource_base())}
        self.cache = {}
        starts = defaultdict(set)
        for segment in range(m.segments.count):
            for page, offset, size_record in m.segment(segment):
                if page >= 0:
                    starts[page].add(offset)
        self.starts = {page: sorted(offsets) for page, offsets in starts.items()}

    def page(self, index):
        data = self.cache.get(index)
        if data is None:
            record = self.m.page(index)
            if record["shared"] not in self.files:
                shared = self.m.shared_file(record["shared"])
                f = open(os.path.join(self.maps_dir, shared["file"]), "rb")
                header = f.read(HEADER_SIZE)
                base = struct.unpack_from(">4i", header, 0x46C)[1] if shared["flags"] & 1 else shared["extra"]
                self.files[record["shared"]] = (f, base)
            f, base = self.files[record["shared"]]
            f.seek(base + record["offset"])
            raw = f.read(record["compressed"])
            data = raw if record["codec"] == -1 else zlib.decompress(raw, -15)
            if len(data) != record["size"]:
                raise ValueError(f"page {index} does not inflate to its size")
            if len(self.cache) >= 3:
                self.cache.clear()
            self.cache[index] = data
        return data

    def part(self, page, offset):
        """A part's bytes: from its offset to the next part's on its page."""
        offsets = self.starts[page]
        k = offsets.index(offset)
        end = offsets[k + 1] if k + 1 < len(offsets) else self.m.page(page)["size"]
        return self.page(page)[offset:end]


def read_resource(tags, m, index, info_at):
    """This file's own reading of a geometry resource's tables out of `tags` (retail or patched): its buffers as
    dicts, in the order of the control data's two lists, with every place in the tags a patch may touch."""
    o = m.resources.offset(index)
    control_offset, control_size = struct.unpack_from(">ii", tags, o + 0x14)
    root_word, fixup_count, fixup_address = struct.unpack_from(">IiI", tags, o + 0x24)
    control = info_at + control_offset
    fixups = {}
    places = {}
    if fixup_count > 0:
        at = fixup_address - m.base
        for k in range(fixup_count):
            location, value = struct.unpack_from(">II", tags, at + 8 * k)
            fixups[location] = value
            places[location] = at + 8 * k + 4
    root = root_word & 0x1FFFFFFF
    assert root_word >> 29 == 1 and root + 0x30 <= control_size, "root"
    buffers = []
    allowed = set()      # offsets in the tags of words a patch may change
    for kind, block, size_at in (("vertex", root + 0x18, 8), ("index", root + 0x24, 4)):
        count = struct.unpack_from(">i", tags, control + block)[0]
        if count <= 0:
            continue
        value = fixups[block + 4]
        assert value >> 29 == 1
        elements = value & 0x1FFFFFFF
        for i in range(count):
            value = fixups[elements + 12 * i]
            assert value >> 29 == 1
            d = value & 0x1FFFFFFF
            b = {"kind": kind, "index": i, "descriptor": control + d}
            if kind == "vertex":
                b["count"], b["declaration"], b["stride"], b["size"] = struct.unpack_from(">ihhi", tags, control + d)
                allowed |= {control + d + k for k in (0, 1, 2, 3, 6, 7, 8, 9, 10, 11)}
            else:
                b["primitive"], b["size"] = struct.unpack_from(">ii", tags, control + d)
            address = fixups.get(d + size_at + 12)
            if address is None:
                assert b["size"] == 0, "bytes without an address"
                b["offset"] = None
            else:
                assert address >> 29 == 2, "not in the primary part"
                b["offset"] = address & 0x1FFFFFFF
                allowed |= {places[d + size_at + 12] + k for k in range(4)}
            buffers.append(b)
    return buffers, allowed, (fixup_address, fixup_count)


def columns_equal(a, a_offset, a_stride, b, b_offset, b_stride, length):
    """Whether bytes a_offset..+length of every a_stride-byte record of a are those at b_offset of b's records."""
    return all(a[a_offset + j::a_stride] == b[b_offset + j::b_stride] for j in range(length))


def swap_units(data, unit):
    if unit == 1:
        return data
    words = array("H" if unit == 2 else "I", data)
    words.byteswap()
    return words.tobytes()


# ---- the console's code ----

class ZoneView(ctypes.Structure):
    _fields_ = [("tag_buffer", ctypes.c_void_p), ("tag_base_address", ctypes.c_uint32), ("tag_size", ctypes.c_uint32),
                ("zone", ctypes.c_void_p), ("layout", ctypes.c_void_p)]


def build_port_library(build_dir):
    data = (os.environ.get("H3X_PORT_DATA") or os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "data")))
    sources = [os.path.join(data, name) for name in PORT_SOURCES]
    stamp = hashlib.sha1()
    for path in sources + [os.path.join(data, "cache_swap_tables.inc")]:
        with open(path, "rb") as f:
            stamp.update(f.read())
    library = os.path.join(build_dir, f"libh3geometry-{stamp.hexdigest()[:12]}.so")
    if not os.path.exists(library):
        subprocess.run(["g++", "-std=c++17", "-O1", "-shared", "-fPIC", "-DPORT_MS_ABI=", "-o", library] + sources, check=True)
    lib = ctypes.CDLL(library)
    lib.port_geometry_swap_vertices.restype = ctypes.c_uint32
    lib.port_geometry_swap_vertices.argtypes = [ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32]
    lib.port_cache_swap_tags.restype = ctypes.c_int
    lib.port_resource_zone_view_init.restype = ctypes.c_int
    lib.port_resource_swap_paged_data.restype = ctypes.c_int
    lib.port_resource_swap_paged_data.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p, ctypes.c_uint32,
                                                  ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int, ctypes.c_void_p]
    return lib


def with_converted_normals(data, stride):
    """The retail vertices with the big-endian DHenN3 at +12 as a NORMPACKED3, worked out here in floats."""
    out = bytearray(data)
    for at in range(12, len(data), stride):
        word = int.from_bytes(data[at:at + 4], "big")
        packed = 0
        for shift, bits, to_shift, to_bits in ((0, 10, 0, 11), (10, 11, 11, 11), (21, 11, 22, 10)):
            value = (word >> shift) & ((1 << bits) - 1)
            value -= (value >> (bits - 1)) << bits
            top = (1 << (to_bits - 1)) - 1
            scaled = max(-top - 1, min(top, round(value / ((1 << (bits - 1)) - 1) * top)))
            packed |= (scaled & ((1 << to_bits) - 1)) << to_shift
        out[at:at + 4] = packed.to_bytes(4, "big")
    return bytes(out)


def port_swap_vertices(lib, declaration, stride, count, data):
    """(result code, the buffer as the console's loader leaves it)."""
    buffer = ctypes.create_string_buffer(data, len(data)) if data else ctypes.create_string_buffer(1)
    result = lib.port_geometry_swap_vertices(declaration, stride, count, buffer, len(data))
    return result, buffer.raw[:len(data)]


# ---- one map, one set of classes ----

class Checks:
    def __init__(self):
        self.failures = []

    def check(self, ok, text):
        print(("ok    " if ok else "FAIL  ") + text, flush=True)
        if not ok:
            self.failures.append(text)


def run(m, pages, options, lib, checks):
    check = checks.check
    classes, light_words, packed_normals = h3x_geometry.settings(options)
    label = (",".join(sorted(classes)) or "none") + (" --geometry-packed-normals" if packed_normals else "")
    print(f"\n== {os.path.basename(m.path)}, --geometry-strip {label}"
          + (f" --geometry-light-words {','.join(map(str, light_words))}" if "light" in classes else ""), flush=True)
    started = time.time()
    geometries = h3x_geometry.collect(m)
    strips = h3x_geometry.plan(m, geometries, options)
    size, _, _, address, _ = struct.unpack_from(">iIIII", m.tags, m.zone + 0x13C)
    info_at = m.at(address, size)
    types = [m.resource_type(i)["identifier"] for i in range(m.types.count)]
    ours = [i for i in range(m.resources.count)
            if m.resource(i)["valid"] and 0 <= m.resource(i)["type"] < len(types) and types[m.resource(i)["type"]] == GEOMETRY_TYPE]
    check([s.resource for s in strips] == ours, f"the module sees the map's {len(ours)} render geometry resources")

    # ---- the module's work: new parts and patches
    new_tags = bytearray(m.tags)
    written = {}
    conflicts = 0
    retail_parts, new_parts = {}, {}
    order = sorted((s for s in strips if s.geometry.has_data), key=lambda s: m.segment(s.segment)[0])
    for strip in order:
        page, offset, _ = m.segment(strip.segment)[0]
        retail_parts[strip.resource] = pages.part(page, offset)
        if strip.method == "strip":
            new_parts[strip.resource] = h3x_geometry.build(strip, retail_parts[strip.resource])
        elif strip.method is None:
            new_parts[strip.resource] = retail_parts[strip.resource]
    for strip in strips:
        for at, data in h3x_geometry.patches(m, strip):
            for k, byte in enumerate(data):
                if written.setdefault(at + k, byte) != byte:
                    conflicts += 1
            new_tags[at:at + len(data)] = data
    check(conflicts == 0, "no two patches disagree about a byte of the tags")
    changed = {k for k in written if new_tags[k] != m.tags[k]}

    # ---- read back, with this file's own reader
    allowed = set()
    retail_tables, new_tables, lists = {}, {}, {}
    problems = Counter()
    for index in ours:
        try:
            retail_tables[index], places, lists[index] = read_resource(m.tags, m, index, info_at)
            new_tables[index], _, _ = read_resource(new_tags, m, index, info_at)
            allowed |= places
        except (AssertionError, KeyError, struct.error) as error:
            problems[f"{type(error).__name__} {error}"] += 1
    check(not problems, f"this file's reader reads every geometry resource's tables, retail and patched {dict(problems) or ''}")
    check(changed <= allowed, f"the {len(changed)} changed bytes are all in vertex buffer descriptors (count, stride, size) "
          "or buffer addresses of geometry resources' fix-up lists")
    by_method = Counter(s.method or "untouched" for s in strips)
    untouched_same = all(retail_tables[s.resource] == new_tables[s.resource] for s in strips if s.method is None and s.resource in new_tables)
    check(untouched_same, f"resources the module leaves alone keep their tables ({dict(by_method)})")

    counts = Counter()
    rows = defaultdict(Counter)
    required = h3x_geometry.required_resources(m)
    field_bytes = Counter()
    host = {}     # (resource, buffer number) -> the buffer as the console's loader must leave it
    port_results = Counter()
    port_field_failures = 0
    sane = Counter()
    for strip in strips:
        index = strip.resource
        if index not in new_parts or index not in new_tables:
            continue
        old, new = retail_tables[index], new_tables[index]
        retail_part, new_part = retail_parts[index], new_parts[index]
        need = index in required
        if len(old) != len(new):
            counts["BUFFER LISTS DIFFER"] += 1
            continue
        end = 0
        for b in sorted((b for b in new if b["size"]), key=lambda b: b["offset"]):
            if b["offset"] < end or b["offset"] % 4 or b["offset"] + b["size"] > len(new_part):
                counts["A BUFFER OVERLAPS, IS NOT ON 4 BYTES OR LEAVES ITS PART"] += 1
            end = b["offset"] + b["size"]
        counts["bytes after the last buffer of a new part" if strip.method == "strip" and end != len(new_part) else "-"] += 1
        for number, (a, b) in enumerate(zip(old, new)):
            before = retail_part[a["offset"]:a["offset"] + a["size"]] if a["size"] else b""
            after = new_part[b["offset"]:b["offset"] + b["size"]] if b["size"] else b""
            if len(before) != a["size"] or len(after) != b["size"]:
                counts["A BUFFER IS CUT SHORT BY ITS PART"] += 1
                continue
            if a["kind"] == "index":
                key = ("index buffers", "", "")
                counts["index buffers, the retail bytes" if (a["primitive"], a["size"]) == (b["primitive"], b["size"]) and before == after
                       else "AN INDEX BUFFER CHANGED"] += 1
                host[(index, number)] = swap_units(after, 2)
            else:
                d = a["declaration"]
                shape = (d, a["stride"], b["stride"])
                key = (f"{d:2d} {NAMES.get(d, '?')}", a["stride"], "" if (a["stride"], a["size"]) == (b["stride"], b["size"]) else
                       b["stride"] if b["size"] else 0)
                if b["declaration"] != d:
                    counts["A DECLARATION CHANGED"] += 1
                elif b["size"] != b["count"] * b["stride"]:
                    counts["SIZE IS NOT COUNT x STRIDE"] += 1
                elif (a["count"], a["stride"], a["size"]) == (b["count"], b["stride"], b["size"]):
                    counts["vertex buffers left whole, the retail bytes" if before == after else "A WHOLE VERTEX BUFFER CHANGED"] += 1
                elif d in EMPTIED and a["stride"] == EMPTIED[d] and (b["count"], b["stride"], b["size"]) == (0, a["stride"], 0):
                    counts["vertex buffers emptied (PRT): no vertices, no bytes, the descriptor's place and stride kept"] += 1
                elif b["count"] != a["count"]:
                    counts["A VERTEX COUNT CHANGED"] += 1
                else:
                    fields = FIELDS.get(shape)
                    if fields is None and d == 6 and a["stride"] == 20 and b["stride"] == 4 * len(light_words):
                        fields = [(f"word {w}", 4 * w, 4 * k, 4, 4) for k, w in enumerate(light_words)]
                    if fields is None or sum(f[3] for f in fields) != b["stride"]:
                        counts[f"A STRIDE THIS FILE DOES NOT KNOW {shape}"] += 1
                    else:
                        if any(name == "normal" for name, *_ in fields):
                            before = with_converted_normals(before, a["stride"])
                        same = True
                        for name, at_old, at_new, length, unit in fields:
                            ok = columns_equal(before, at_old, a["stride"], after, at_new, b["stride"], length)
                            same = same and ok
                            field_bytes[(d, name) if ok else (d, name, "DIFFERS")] += a["count"] * length
                        counts[f"vertex buffers stripped, declaration {d} ({a['stride']} -> {b['stride']}): every kept field "
                               "the retail vertex's" if same else f"A KEPT FIELD DIFFERS, declaration {d}"] += 1
                        counts["vertices compared"] += a["count"]
                        if d == 3:      # the weights of a skinned vertex add up to 255, or to 256 where they were rounded
                            # (a check of which bytes were kept: the four node numbers before them do not)
                            step = b["stride"]
                            total = [bytes(after[k::step]) for k in range(step - 4, step)]
                            sane["skinned vertices"] += a["count"]
                            sane["whose four weights add up to 255"] += sum(1 for w in zip(*total) if sum(w) in (255, 256))
                            nodes = [bytes(after[k::step]) for k in range(step - 8, step - 4)]
                            sane["whose node numbers would pass for weights"] += sum(1 for w in zip(*nodes) if sum(w) in (255, 256))
                        if lib is not None:
                            result_new, host_new = port_swap_vertices(lib, d, b["stride"], b["count"], after)
                            result_old, host_old = port_swap_vertices(lib, d, a["stride"], a["count"], before)
                            port_results[(d, b["stride"], "accepted" if result_new == 0 else f"REFUSED ({result_new})")] += 1
                            for name, at_old, at_new, length, unit in fields:
                                if result_new or result_old or not columns_equal(host_old, at_old, a["stride"], host_new, at_new,
                                                                                  b["stride"], length):
                                    port_field_failures += 1
                            # and against this file's own statement of the console's byte order: every kept field
                            # with the bytes of each of its units (16 or 32 bits) reversed
                            expected = bytearray(after)
                            for name, at_old, at_new, length, unit in fields:
                                for j in range(0, length, unit):
                                    for k in range(unit):
                                        expected[at_new + j + k::b["stride"]] = after[at_new + j + unit - 1 - k::b["stride"]]
                            if bytes(expected) != host_new:
                                port_field_failures += 1
                            host[(index, number)] = host_new
                if lib is not None and (index, number) not in host and b["size"]:
                    result, host[(index, number)] = port_swap_vertices(lib, b["declaration"], b["stride"], b["count"], after)
                    port_results[("whole", "accepted" if result == 0 else f"REFUSED ({result})")] += 1
            row = rows[key]
            row["buffers"] += 1
            row["vertices"] += a.get("count", 0)
            row["old"] += a["size"]
            row["new"] += b["size"]
            if need:
                row["old required"] += a["size"]
                row["new required"] += b["size"]
        if strip.method == "strip":
            rows[("(between the buffers of stripped parts)", "", "")]["new"] += len(new_part) - sum(b["size"] for b in new)
            if need:
                rows[("(between the buffers of stripped parts)", "", "")]["new required"] += len(new_part) - sum(b["size"] for b in new)
    counts.pop("-", None)
    bad = [text for text in counts if text.split()[0].isupper()]      # (the failures are the lines in capitals)
    for text, count in sorted(counts.items()):
        print(f"        {count:7d}  {text}")
    check(not bad and not any(len(k) == 3 for k in field_bytes), "read back: every buffer in its part, every index buffer and "
          "every buffer left whole the retail bytes, every kept field of every stripped vertex the retail vertex's "
          f"({counts['vertices compared']} vertices, {sum(field_bytes.values())} bytes compared)")
    for (d, name), count in sorted((k, v) for k, v in field_bytes.items() if len(k) == 2):
        print(f"        declaration {d} {name}: {count} bytes the same")
    if sane["skinned vertices"]:
        share = sane["whose four weights add up to 255"] / sane["skinned vertices"]
        check(share > 0.99, f"the last four bytes kept of a skinned vertex are its weights: they add up to 255 or 256 in "
              f"{share * 100:.2f}% of {sane['skinned vertices']} vertices (the four before them, the node numbers, in "
              f"{sane['whose node numbers would pass for weights'] * 100 / sane['skinned vertices']:.2f}%)")
    # resources that share a fix-up list
    shared = defaultdict(list)
    for index, where in lists.items():
        shared[where].append(index)
    several = [members for members in shared.values() if len(members) > 1]
    agree = all(len({tuple(b["offset"] for b in new_tables[i]) for i in members}) == 1 for members in several)
    check(agree, f"resources that share a fix-up list ({len(several)} lists, {sum(len(x) for x in several)} resources) read "
          "the same addresses from it")

    # ---- the console's loader over the patched tags and the new parts
    if lib is not None:
        refused = [k for k in port_results if "REFUSED" in k[-1]]
        check(not refused and port_field_failures == 0, "port_geometry_swap_vertices takes every buffer, and leaves in every "
              "kept field what it leaves in that field of the retail vertex "
              f"({', '.join(f'declaration {k[0]} stride {k[1]}: {v}' for k, v in sorted(port_results.items(), key=str) if k[0] != 'whole')}"
              f"{'; REFUSED: ' + str(refused) if refused else ''})")
        header = ctypes.create_string_buffer(bytes(m.header), HEADER_SIZE)
        lib.port_cache_swap_header(header)
        tags = ctypes.create_string_buffer(bytes(new_tags), len(new_tags))
        tag_stats = (ctypes.c_uint32 * 32)()
        tags_ok = lib.port_cache_swap_tags(header, tags, 1, tag_stats)
        view = ZoneView()
        view_ok = lib.port_resource_zone_view_init(header, tags, ctypes.byref(view))
        check(tags_ok == 1 and view_ok == 1, "port_cache_swap_tags converts the patched tags")
        stats = (ctypes.c_uint32 * len(RESOURCE_STATS))()
        failed = wrong = 0
        expected_vertices = expected_indices = 0
        for strip in strips:
            index = strip.resource
            if index not in new_parts or index not in new_tables:
                continue
            part = new_parts[index]
            buffer = ctypes.create_string_buffer(part, len(part)) if part else ctypes.create_string_buffer(1)
            ok = lib.port_resource_swap_paged_data(ctypes.byref(view), index, buffer, len(part), None, 0, 1, stats)
            failed += not ok
            expected = bytearray(part)
            for number, b in enumerate(new_tables[index]):
                if b["size"]:
                    expected[b["offset"]:b["offset"] + b["size"]] = host[(index, number)]
                    if b["kind"] == "vertex":
                        expected_vertices += b["count"]
                    else:
                        expected_indices += b["size"] // 2
            wrong += bytes(expected) != buffer.raw[:len(part)]
        s = dict(zip(RESOURCE_STATS, stats))
        check(failed == 0 and s["bounds_errors"] == 0 and s["layout_errors"] == 0,
              f"port_resource_swap_paged_data converts every new part ({s['vertex_buffers']} vertex buffers, {s['vertices']} "
              f"vertices, {s['index_buffers']} index buffers, {s['indices']} indices; {s['bounds_errors']} bounds errors, "
              f"{s['layout_errors']} layout errors"
              + (f", first: resource {s['first_error_resource']} kind {s['first_error_kind']} value {s['first_error_value']:#x}"
                 if s["bounds_errors"] + s["layout_errors"] else "") + ")")
        check(wrong == 0 and (s["vertices"], s["indices"]) == (expected_vertices, expected_indices),
              "and leaves every part as the buffer-by-buffer conversion predicts, with the counts of the new tables")

    # ---- the numbers, from this file's reading
    mb = lambda n: f"{n / 1048576:9.2f}"   # noqa: E731
    print(f"\n{'render geometry (this reader)':<34}{'stride':>7}{'-> ':>5}{'buffers':>8}{'vertices':>10}{'MB before':>11}{'after':>9}"
          f"{'required before':>17}{'after':>9}")
    total = Counter()
    for key in sorted(rows, key=lambda k: (k[0].startswith("("), k[0] == "index buffers", str(k))):
        row = rows[key]
        total.update(row)
        print(f"{key[0]:<34}{str(key[1]):>7}{str(key[2]):>5}{row['buffers'] or '':>8}{row['vertices'] or '':>10}"
              f"{mb(row['old']) if row['buffers'] else '':>11}{mb(row['new'])}"
              f"{mb(row['old required']) if row['buffers'] else '':>17}{mb(row['new required'])}")
    print(f"{'all':<34}{'':>7}{'':>5}{total['buffers']:>8}{total['vertices']:>10}{mb(total['old']):>11}{mb(total['new'])}"
          f"{mb(total['old required']):>17}{mb(total['new required'])}")
    figures = h3x_geometry.summary(strips, required, lambda text: None)
    check(figures == (total["old"], total["new"], total["old required"], total["new required"]),
          f"the module's summary gives the same four totals ({figures[0]} -> {figures[1]} bytes; required {figures[2]} -> {figures[3]})")
    print(f"({time.time() - started:.1f} s)")
    return total


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("maps", nargs="+")
    parser.add_argument("--geometry-strip", default=None)
    parser.add_argument("--geometry-light-words", default=None)
    parser.add_argument("--geometry-packed-normals", action="store_true")
    parser.add_argument("--maps-dir", help="where the shared maps are (default: beside each map)")
    parser.add_argument("--no-port-code", action="store_true", help="do not compile and run port/data's loader code")
    parser.add_argument("--build-dir", help="where the loader code is compiled (default: a temporary folder, removed after)")
    args = parser.parse_args()
    checks = Checks()
    lib = None
    scratch = None
    if not args.no_port_code:
        if shutil.which("g++") is None:
            print("no g++ here: the console's loader code is not run (--no-port-code)")
        else:
            build_dir = args.build_dir or tempfile.mkdtemp(prefix="h3x_geometry_check_")
            scratch = None if args.build_dir else build_dir
            os.makedirs(build_dir, exist_ok=True)
            lib = build_port_library(build_dir)
    sets = [args.geometry_strip] if args.geometry_strip is not None else [",".join(h3x_geometry.DEFAULT_CLASSES), "all"]
    try:
        for path in args.maps:
            m = MapFile(path)
            pages = Pages(m, args.maps_dir or os.path.dirname(os.path.abspath(path)))
            for classes in sets:
                options = argparse.Namespace(geometry_strip=classes, geometry_light_words=args.geometry_light_words,
                                             geometry_packed_normals=args.geometry_packed_normals)
                run(m, pages, options, lib, checks)
            m.close()
    finally:
        if scratch:
            shutil.rmtree(scratch, ignore_errors=True)
    print()
    print("ALL CHECKS PASSED" if not checks.failures else f"{len(checks.failures)} CHECKS FAILED")
    for text in checks.failures:
        print("   FAILED: " + text)
    return 1 if checks.failures else 0


if __name__ == "__main__":
    sys.exit(main())
