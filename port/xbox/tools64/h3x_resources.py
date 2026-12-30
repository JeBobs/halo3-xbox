#!/usr/bin/env python3
"""Rewrites a retail Halo 3 map's streamed resources for the original Xbox.

    h3x_resources.py <retail.map> <out.map> [--maps-dir DIR] [--xex default.xex --pe default.pe]
                     [--page-size BYTES] [--optional-page-size BYTES] [--sound-page-size BYTES]
                     [--level 1..9] [--jobs N] [--report FILE]

Later stages are on by default and described in H3X_RESOURCES.md: the textures cut down and written
in the console's own layout (h3x_cut.py, h3x_native.py, h3x_policy.py: --layout, --texture-side,
--ui-side, --policy, --side), the lightmap baked (h3x_lightmap.py), vertex data the console never
reads taken out (h3x_geometry.py), and --sound, --drop. --texture-side 0 --geometry-strip none
is stage 1 alone:

Stage 1, the repack: every resource the map can use is copied, byte for
byte, out of the retail pages it lies on (in this map, shared.map, mainmenu.map: --maps-dir is
where they are, by default the folder of the input) into new pages inside the output:

  - small pages (--page-size, 256 KB; a part larger than that has a page to itself), where the
    retail maps have pages of up to 57 MB that the game's pager loads and drops whole;
  - one kind a page, and one kind of use: the primary (required) parts of resources that the
    same zone manifests require share pages, parts nothing requires have their own, and every
    secondary (optional) part is alone on its page (--optional-page-size 0, as in the retail
    maps) so the pager can take or leave each texture's top level by itself;
  - sound data in pages of its own, not compressed (the game reads it straight from the file);
  - no shared files: the output's page table holds only the new pages, all in this file.

Everything that addresses the data is rewritten to match (the 'play' tag's page table and
segments, the header); nothing else changes: not the tags, not a resource's control data or
fixups, not a byte of the resources themselves. H3X_RESOURCES.md beside this file says what
is rewritten and why, what the console must do differently (very little), and how the
result is checked (h3x_verify.py).
"""

import argparse
import hashlib
import os
import struct
import sys
import time
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.append(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import h3x_alias  # noqa: E402
import h3x_cut  # noqa: E402
import h3x_geometry  # noqa: E402
import h3x_hash  # noqa: E402
import h3x_lightmap  # noqa: E402
import h3x_policy  # noqa: E402
import h3x_terrain  # noqa: E402
import h3x_relief  # noqa: E402
import h3x_display  # noqa: E402
import h3x_tint  # noqa: E402
import h3x_textures  # noqa: E402
import h3x_albedo  # noqa: E402  (build 98: ../tools, as h3x_display and h3x_tint)
import h3x_sky  # noqa: E402  (../tools, too)
import h3x_tagpack  # noqa: E402
import h3x_trim
import h3x_many  # noqa: E402
import h3x_objcut  # objects cut out (fit64; build 104: ../tools, as h3x_albedo)  # noqa: E402
import h3x_particles  # noqa: E402  (the particles' palettes, port/xbox/tools)
from h3x_map import HEADER_SIZE, MAXIMUM_FILE_SIZE, PAGE, MapError, MapFile  # noqa: E402

DEFLATE_CODEC = bytes.fromhex("7eda2ab480cf49059343a8bda0c7b36c")
FILE_ALIGNMENT = 0x1000   # retail pages start on 4 KB of their file
STREAMED_TYPE = 2         # resource type flag: sound data, read by the sound cache, paged only without a hard disk
IDENTITY = b"halo3-xbox h3x_resources 1"
# The page cache split (port/xbox/SMALL_CONSOLE.md): a page whose parts are all of the types only the processor
# reads (animations; the structure's collision and physics) gets this flag in its record. A console of 64 MB places
# such a page in its page cache's part that the pager backs, every other one in memory, where the GPU reads it.
PROCESSOR_PAGE = 0x80
PROCESSOR_TYPES = {bytes.fromhex("09439be63bda48b19947ad2ea1280611"),   # model_animation_tag_resource
                   bytes.fromhex("72d3359d5bcf4e28a26904a5d923e60c")}   # structure_bsp_tag_resources


def page_flags(m, parts, page_count, log):
    """Each new page's record flags: 1 (its hashes are valid), and PROCESSOR_PAGE when every part on it is of a
    type in PROCESSOR_TYPES. A page with parts of both kinds (two resources sharing bytes) stays unmarked: memory is
    right for either."""
    processor = {}
    for part in parts:
        if part.new_page is None:
            continue
        mine = part.type >= 0 and (m.resource_type(part.type)["identifier"] in PROCESSOR_TYPES or
                                   m.draws_from_copies and is_copied(m, part))
        processor[part.new_page] = processor.get(part.new_page, True) and mine
    flags = [1 | (PROCESSOR_PAGE if processor.get(index) else 0) for index in range(page_count)]
    log(f"pages for the processor alone (flag {PROCESSOR_PAGE:#x}): {sum(1 for f in flags if f & PROCESSOR_PAGE)} of "
        f"{page_count}")
    return flags
TAG_MEMORY_END = 0xBFC00000   # g_cache_tag_memory_end (tu/blamlibxbox/cache_files.cpp)
# The retail map's digest, kept at the end of the header's padding for the network: when a game starts, every machine
# in it sends its map's digest (cache_file_try_and_get_map_digest, simulation_view.cpp) and a view whose digest is not
# the host's is closed. The PC port's builds send the three section hashes the retail signature signs, which are the
# retail header's digest (+0x330); the console sends these (port/xbox/override/tu/blamlibxbox/cache_files.cpp).
RETAIL_DIGEST_AT = 0x2FBC
RETAIL_DIGEST_MAGIC = b"H3XD"
# A 64 MB level whose largest area does not fit (--draw-from-copies; SMALL_CONSOLE.md, "Geometry drawn from copies"):
# its models' and its own geometry go to the pager's part too, marked PROCESSOR_PAGE, and the header says how many KB of
# memory the pages the GPU still reads in place need at the most (nx_pager.c xbox_pager_copies_map)
COPIES_AT = 0x2FB0
COPIES_MAGIC = b"H3XG"
COPIED_GROUPS = ("mode", "sbsp", "sLdT")   # not the particle models ('pmdf'): xr_particles.c reads those in place


def retail_digest(header):
    """The retail digest of a map's header: its own digest if it is a retail map, the kept one if it is a converted map."""
    if bytes(header[RETAIL_DIGEST_AT:RETAIL_DIGEST_AT + 4]) == RETAIL_DIGEST_MAGIC:
        return bytes(header[RETAIL_DIGEST_AT + 4:RETAIL_DIGEST_AT + 64])
    return bytes(header[0x330:0x36C])


def mb(n):
    return f"{n / 1048576:.2f} MB"


def round_up(n, alignment):
    return (n + alignment - 1) // alignment * alignment


class Sources:
    """The files a map's pages come from: itself and the shared files of its layout table."""

    def __init__(self, m, maps_dir, salt):
        self.m, self.maps_dir, self.salt = m, maps_dir, salt
        self.files = {-1: (m.f, m.resource_base(), m.path)}
        self.codecs = [bytes(m.tags[m.codecs.offset(i): m.codecs.offset(i) + 16]) for i in range(m.codecs.count)]
        self.checked = 0

    def file(self, shared):
        if shared not in self.files:
            record = self.m.shared_file(shared)
            path = os.path.join(self.maps_dir, record["file"])
            if not os.path.exists(path):
                raise MapError(f"{self.m.path} reads pages from {record['name']}: {path} is not there (--maps-dir)")
            if os.path.exists(self.m.path) and os.path.samefile(path, self.m.path):
                f, header = self.m.f, bytes(self.m.header)
            else:
                f = open(path, "rb")
                header = f.read(HEADER_SIZE)
            if header[:4] != b"head":
                raise MapError(f"{path}: not a cache file")
            # cache_file_tag_resource_definition_initialize: the file's own resource section unless the entry
            # says otherwise (no retail map does)
            base = struct.unpack_from(">4i", header, 0x46C)[1] if record["flags"] & 1 else record["extra"]
            self.files[shared] = (f, base, path)
        return self.files[shared]

    def read_page(self, index, with_raw=False):
        page = self.m.page(index)
        if page["size_record"] != -1:
            raise MapError(f"page {index} has a size record of its own: not a layout this tool knows")
        if page["size"] == 0:
            return (b"", b"") if with_raw else b""
        f, base, path = self.file(page["shared"])
        f.seek(base + page["offset"])
        raw = f.read(page["compressed"])
        if len(raw) != page["compressed"]:
            raise MapError(f"page {index}: {path} ends inside it")
        data = self.decode(index, page, raw, path)
        return (data, raw) if with_raw else data

    def decode(self, index, page, raw, path):
        if page["codec"] == -1:
            if page["compressed"] != page["size"]:
                raise MapError(f"page {index} is stored as it is but its two sizes differ")
            data = raw
        elif 0 <= page["codec"] < len(self.codecs) and self.codecs[page["codec"]] == DEFLATE_CODEC:
            data = h3x_hash.inflate(raw, page["size"])
        else:
            raise MapError(f"page {index} uses a codec this tool does not know")
        if page["flags"] & 1 and self.salt is not None:
            if struct.pack(">I", page["checksum"]) + page["hashes"] != h3x_hash.page_hashes(self.salt, data):
                raise MapError(f"page {index} of {path} does not match its checksums: a damaged file, or the wrong executable's salt")
            self.checked += 1
        return data


class Retail:
    """The retail pages, read when first asked for and kept."""

    def __init__(self, m, sources):
        self.m, self.sources, self.pages, self.total = m, sources, {}, 0

    def page(self, index):
        data = self.pages.get(index)
        if data is None:
            data = self.pages[index] = self.sources.read_page(index)
            self.total += len(data)
        return data

    def part(self, part):
        return self.page(part.page)[part.offset:part.offset + part.length]

    def read(self, indices):
        for index in sorted(indices, key=lambda i: (self.m.page(i)["shared"], self.m.page(i)["offset"])):
            self.page(index)


class Part:
    """One half of a segment: a run of bytes on a retail page, or (data) bytes made here in their place."""
    __slots__ = ("segment", "tier", "page", "offset", "size_record", "length", "resource", "type", "group", "name",
                 "alignment", "key", "new_page", "new_offset", "data", "counted")


class NewPage:
    __slots__ = ("key", "compressed", "limit", "placed", "size", "data", "raw", "hashes", "offset", "count")

    def __init__(self, key, compressed, limit):
        self.key, self.compressed, self.limit = key, compressed, limit
        self.placed = []   # (part, offset)
        self.size = 0
        self.count = 0     # segment parts that point at the page


def collect_parts(m):
    """Every part of every segment, with the resource that owns it and its length on its retail page."""
    owners = {}
    for index in range(m.resources.count):
        record = m.resource(index)
        if not record["valid"] or record["segment"] < 0:
            continue
        if record["segment"] in owners:
            raise MapError(f"segment {record['segment']} belongs to two resources: not a layout this tool knows")
        owners[record["segment"]] = (index, record)
    parts = []
    for segment in range(m.segments.count):
        owner = owners.get(segment)
        for tier, (page, offset, size_record) in enumerate(m.segment(segment)):
            if page < 0:
                continue
            part = Part()
            part.segment, part.tier, part.page, part.offset, part.size_record = segment, tier, page, offset, size_record
            if owner:
                part.resource, part.type, part.group = owner[0], owner[1]["type"], owner[1]["group"]
                part.name = m.resource_name(owner[1])
            else:
                part.resource, part.type, part.group, part.name = -1, -1, "", ""
            part.new_page = part.new_offset = part.data = part.counted = None
            parts.append(part)
    # lengths: a part with a size record is that long; any other runs to the next part on its page
    starts = defaultdict(set)
    for part in parts:
        starts[part.page].add(part.offset)
    page_sizes = {page: m.page(page)["size"] for page in starts}
    ordered = {page: sorted(offsets) + [page_sizes[page]] for page, offsets in starts.items()}
    for part in parts:
        if part.size_record >= 0:
            part.length, spans = m.size_record(part.size_record)
            if sum(length for _, length in spans) != part.length:
                raise MapError(f"size record {part.size_record}: its spans do not add up to its total")
        else:
            offsets = ordered[part.page]
            part.length = offsets[offsets.index(part.offset) + 1] - part.offset
        if part.offset < 0 or part.length < 0 or part.offset + part.length > page_sizes[part.page]:
            raise MapError(f"segment {part.segment}: its part runs past the end of page {part.page}")
    return parts, owners


def is_copied(m, part):
    return (part.type >= 0 and part.group in COPIED_GROUPS and
            m.resource_type(part.type)["identifier"] == h3x_geometry.GEOMETRY_TYPE)


def memory_for_the_rest(m, parts, pages, flags):
    """KB of the pages not marked PROCESSOR_PAGE that can be required at once: a zone set's with the global ones, and
    with any one cutscene's or designer zone's."""
    pages_of = defaultdict(set)
    for part in parts:
        if part.resource >= 0 and part.new_page is not None and not flags[part.new_page] & PROCESSOR_PAGE:
            pages_of[part.resource].add(part.new_page)
    sets = defaultdict(list)
    for label, index, required, optional, streamed in m.manifests():
        sets[label].append(set().union(*(pages_of[r] for r in required if r in pages_of)))
    always = set().union(*sets["global"])
    beside = [set()] + sets["cinematic zones"] + sets["designer zones"] + sets["designer zones (b)"]
    return max(sum(round_up(pages[p].size, 4096) for p in always | zone | other)
               for zone in sets["zone sets, zones only"] or [set()] for other in beside) // 1024


def assign_classes(m, parts, options):
    """Gives each part its alignment and the key of the pages it may share."""
    types = [m.resource_type(i) for i in range(m.types.count)]
    # alignment: what the type declares, and never less than the least any retail part of the type has
    least = {}
    for part in parts:
        natural = 4096 if part.offset % 4096 == 0 else min(4096, part.offset & -part.offset)
        key = (part.type, part.tier)
        least[key] = min(least.get(key, 4096), natural)
    # the zone manifests that require each resource
    required_by = defaultdict(list)
    for number, (label, index, required, optional, streamed) in enumerate(m.manifests()):
        for resource in required:
            required_by[resource].append(number)
    for part in parts:
        declared = 1
        streamed = False
        if part.type >= 0:
            bits = types[part.type]["optional_bits" if part.tier else "pageable_bits"]
            declared = 1 << max(0, min(12, bits))
            streamed = bool(types[part.type]["flags"] & STREAMED_TYPE)
        part.alignment = max(declared, least[(part.type, part.tier)])
        if part.type < 0:
            part.key = (2, "unowned", part.tier, ())
        elif streamed:
            part.key = (4 + part.tier, "sound", part.type, ())
        elif part.tier:
            part.key = (3, "optional", part.type, ())
        else:
            users = tuple(required_by.get(part.resource, ()))
            part.key = (0 if users else 1, "required" if users else "not required", part.type, users)
            if m.draws_from_copies and is_copied(m, part):
                part.key += ("copied",)     # (no page with a particle model)
    return types


def lay_out(parts, options):
    """Packs the parts into new pages. Returns the pages in file order."""
    by_key = defaultdict(list)
    for part in parts:
        by_key[part.key].append(part)
    pages = []
    placed = {}   # (retail page, offset, length) -> (new page, offset): the same bytes are written once
    for key in sorted(by_key, key=lambda k: (k[0], -len(k[3]), k[3], k[2])):
        kind = key[1]
        limit = {"sound": options.sound_page_size, "optional": options.optional_page_size}.get(kind, options.page_size)
        first = len(pages)
        current = None
        empty = []
        for part in sorted(by_key[key], key=lambda p: (p.name, p.resource, p.segment)):
            if part.length == 0:
                empty.append(part)
                continue
            same = (part.page, part.offset, part.length) if part.data is None else ("made", hashlib.sha1(part.data).digest())
            where = placed.get(same)
            if where:
                part.new_page, part.new_offset = where
                pages[where[0]].count += 1
                continue
            start = round_up(current.size, part.alignment) if current else 0
            if current is None or start + part.length > limit:
                current = NewPage(key, kind != "sound", limit)
                pages.append(current)
                start = 0
            current.placed.append((part, start))
            current.size = start + part.length
            current.count += 1
            part.new_page, part.new_offset = len(pages) - 1, start
            placed[same] = (part.new_page, start)
        if empty:
            # parts of no bytes (sounds without a second half): they need a page to name, not room on it
            if first == len(pages):
                pages.append(NewPage(key, False, limit))
            for part in empty:
                part.new_page, part.new_offset = first, 0
                pages[first].count += 1
    return pages


def refuse_optional_parts(parts):
    """A map in the console's layout carries no optional part of a texture, of geometry or of anything else but
    sound: all a texture needs is then in "bytes necessary", the number a level is budgeted by. The console's own
    cache for optional pages is the buffer it copies maps to the hard disk with (1,281 KB on a 128 MB console,
    193 KB on 64 MB: the override of async_xoverlapped_memory.cpp). A precaution, not the cure of a fault that was
    seen: with room to spare the page cache takes an optional page too (a main menu with one of 768 KB loaded and
    drew on the rig, 2026-12-01); what a level without that room does with one was not tried (H3X_RESOURCES.md).
    The converter makes none by itself (h3x_cut.py writes a texture that fits as one part); what could still bring
    one is a texture it leaves whole (--policy CLASS=0, a volume texture). Sounds are another matter: their second
    halves are the only second parts a map has."""
    kinds = {"bitm": "a texture", "mode": "a model", "sbsp": "the level's geometry", "sLdT": "a lightmap's geometry",
             "pmdf": "a particle model", "jmad": "an animation"}
    optional = sorted({(part.group, part.name) for part in parts if part.key[1] == "optional" and part.length > 0})
    if optional:
        group, name = optional[0]
        raise MapError(f"the console layout cannot carry an optional part of {kinds.get(group, 'a ' + group + ' resource')}: "
                       f"{name}" + (f" (and {len(optional) - 1} more: " + ", ".join(n for g, n in optional[1:6]) + ")"
                                    if len(optional) > 1 else "")
                       + "; give it a size the converter cuts it to (--side, --policy) or no data (--drop)")


def keep_pages(m, parts, sources, log):
    """--keep-pages: every retail page that holds a part becomes one page of the output, its bytes as they are in
    the retail file (the retail deflate streams too), and every part keeps its offset. Only what names the pages
    changes. For telling a fault of the new tables from a fault of the new pages."""
    used = sorted({part.page for part in parts}, key=lambda i: (m.page(i)["shared"], m.page(i)["offset"], i))
    index_of = {old: new for new, old in enumerate(used)}
    pages = []
    total = 0
    for old in used:
        record = m.page(old)
        page = NewPage((0, "kept", record["codec"], ()), record["codec"] != -1, 0)
        page.size = record["size"]
        page.data, page.raw = sources.read_page(old, with_raw=True)
        page.hashes = h3x_hash.page_hashes(sources.salt, page.data)
        if record["flags"] & 1 and page.hashes != struct.pack(">I", record["checksum"]) + record["hashes"]:
            raise MapError(f"page {old} does not have the checksums its record states")
        total += page.size
        pages.append(page)
    for part in parts:
        part.new_page, part.new_offset = index_of[part.page], part.offset
        pages[part.new_page].count += 1
        pages[part.new_page].placed.append((part, part.offset))
    log(f"kept {len(pages)} retail pages as they are, {mb(total)}")
    return pages


def _compress(job):
    data, level = job
    return h3x_hash.deflate(data, level)


def cut_textures(m, parts, retail, options, log, dropped=()):
    """Stage 2a (h3x_cut.py): replaces the parts of the textures that are cut down. Returns the parts that
    remain, the plan and what to change in the tags."""
    started = time.time()
    textures = h3x_textures.collect(m)
    fixups = h3x_cut.whole_fixups(m, textures)
    # (build 87, h3x_display.py) linear colour textures to the display's terms, before the bakes read them
    h3x_display.mark(m, textures, options, log)
    h3x_display.mark_fades(textures, options, log)
    h3x_relief.prepare(m, textures, parts, retail, options, log)     # (build 98)
    h3x_terrain.prepare(m, textures, parts, retail, options, log)
    h3x_albedo.prepare(m, textures, parts, retail, options, log)
    cuts = h3x_cut.plan(m, textures, options, fixups)
    if h3x_terrain.short_of_hosts(parts, [c for c in cuts if c.resource not in dropped], options, log):
        cuts = h3x_cut.plan(m, textures, options, fixups)
    if h3x_albedo.short_of_hosts(parts, [c for c in cuts if c.resource not in dropped], options, log):
        cuts = h3x_cut.plan(m, textures, options, fixups)
    by_segment = {(part.segment, part.tier): part for part in parts}
    gone = set()
    displayed = []
    options.host_lists = {}     # a bake's host resource -> the zone manifests that are to load it
    composites, tag_patches = h3x_terrain.make(m, textures, parts, retail, [c for c in cuts if c.resource not in dropped],
                                               options, log)
    # the common shaders' baked albedos, in the hosts the terrain left
    albedos, albedo_patches = h3x_albedo.make(m, textures, parts, retail, [c for c in cuts if c.resource not in dropped],
                                              options, log, taken=set(composites))
    composites.update(albedos)
    tag_patches += albedo_patches
    tag_patches += h3x_albedo.water_colours(m, textures, parts, retail, log)
    tag_patches += h3x_albedo.gels(m, textures, parts, retail, log)
    shine = h3x_albedo.shine(m, textures, parts, retail, options, log)
    # the skies' pictures (h3x_sky.py), in the hosts those two left
    panoramas, sky_patches = h3x_sky.make(m, textures, parts, retail, [c for c in cuts if c.resource not in dropped],
                                          options, log, taken=set(composites))
    composites.update(panoramas)
    tag_patches += sky_patches
    tag_patches += h3x_tint.patches(m, options, log)    # (build 96)
    palettes = h3x_particles.find(m, textures) if options.layout == "console" else {}
    # (h3x_many.py) with --jobs above 1 the textures are made by several processes first, and only put in place here
    work, segments = [], set()
    for cut in cuts:
        segment = cut.texture.record["segment"]
        primary, secondary = by_segment.get((segment, 0)), by_segment.get((segment, 1))
        if not cut.method or cut.method == "none" or cut.resource in dropped or cut.resource in composites or \
                cut.resource in palettes or primary is None or segment in segments:
            continue
        segments.add(segment)
        work.append((cut, lambda part=primary: retail.part(part), (lambda part=secondary: retail.part(part)) if secondary else None))
    made = h3x_many.textures(work, options, log)
    for cut in cuts:
        if cut.resource in dropped:
            cut.method, cut.reason, cut.new_primary = "none", "", 0
            continue
        segment = cut.texture.record["segment"]
        if cut.resource in palettes and cut.method != "none" and (segment, 0) in by_segment:
            primary, secondary = by_segment[(segment, 0)], by_segment.get((segment, 1))
            shape = h3x_cut.Shape(cut.texture)
            primary.data, shape.width, shape.height, shape.word = h3x_particles.make(m, cut.texture, (
                retail.part(primary), retail.part(secondary) if secondary else None))
            shape.levels, shape.method, shape.native = 1, "native", ("A8R8G8B8 (a particle palette)", "decode")
            primary.length = len(primary.data)
            cut.shapes, cut.method, cut.new_primary = [shape], "native", primary.length
            if secondary is not None:
                gone.add(id(secondary))
            tag_patches += h3x_cut.patches(m, cut, fixups)
            tag_patches.append((cut.texture.data_at + 0x15, b"\x01"))    # (its colours are the display's now, below)
            continue
        if cut.resource in composites:
            # a terrain material's colour texture, held by a tag the console never draws (h3x_terrain.py)
            data, width, height, levels, word = composites[cut.resource][:5]
            shape = h3x_cut.Shape(cut.texture)
            shape.width, shape.height, shape.levels, shape.word, shape.method = width, height, levels, word, "native"
            shape.native = ("DXT1 (a terrain's colours)", "bake")
            cut.shapes, cut.method, cut.new_primary, cut.cls = [shape], "native", len(data), "terrain"
            if len(composites[cut.resource]) > 5:       # (a common shader's baked albedo)
                shape.native, cut.cls = composites[cut.resource][5], "albedo"
            cut.authored = cut.uncounted = {cut.texture.data_at}    # the host's bitmap_data stays as it is
            primary = by_segment[(cut.texture.record["segment"], 0)]
            primary.data, primary.length = data, len(data)
            lists = options.host_lists[cut.resource]
            m.require(cut.resource, lists)
            primary.key = (0, "required", primary.type, lists)
            secondary = by_segment.get((cut.texture.record["segment"], 1))
            if secondary is not None:
                gone.add(id(secondary))
            tag_patches += h3x_cut.patches(m, cut, fixups)
            continue
        if not cut.method:
            continue
        primary, secondary = by_segment.get((segment, 0)), by_segment.get((segment, 1))
        if primary is None:
            raise MapError(f"{cut.texture.tag_name}: no primary part")
        if cut.method == "none":
            gone.add(id(primary))
            if secondary is not None:
                gone.add(id(secondary))
            tag_patches += h3x_cut.patches(m, cut, fixups)
            continue
        primary.data = made.pop(id(cut), None)
        if primary.data is None:
            primary.data = h3x_cut.build(cut, retail.part(primary), retail.part(secondary) if secondary else None)
        primary.length = len(primary.data)
        if secondary is not None:
            gone.add(id(secondary))
        tag_patches += h3x_cut.patches(m, cut, fixups)
        # (h3x_display.py) its colours are the display's now: marked xRGB, as the renderer reads it
        if cut.method == "native" and getattr(cut.texture, "to_display", False):
            tag_patches.append((cut.texture.data_at + 0x15, b"\x01"))
            displayed.append(cut.texture.tag_name.split(chr(92))[-1])
    tag_patches += shine(cuts)
    if getattr(options, "first_person_models", None):
        lines = options.first_person_models
        log(f"first-person colour maps at {options.fp_side} a side (--fp-side, --fp-budget {options.fp_budget:g} MB), textures and "
            "bytes added by the estimate: " + ", ".join(f"{name} {count} +{added // 1024} KB" for name, count, added in lines if count)
            + f"; {sum(added for name, count, added in lines if count) / 1048576:.2f} MB in all"
            + ("; left at the usual size for the budget: " + ", ".join(f"{name} (+{added // 1024} KB)" for name, count, added in lines
                                                                       if not count and added) if any(not c and a for n, c, a in lines) else ""))
    if getattr(options, "half_pairs_dropped", None):
        log(f"--half-pairs none: no data for {len(options.half_pairs_dropped)} half pairs: "
            + ", ".join(sorted(set(options.half_pairs_dropped))))
    if palettes:
        log(f"particles: {len(palettes)} palettes written as 256 colours a row")
    if displayed:
        log(f"--linear-colours display: {len(displayed)} textures written in the display's terms and marked xRGB: "
            + ", ".join(sorted(displayed)))
    changed = sum(1 for cut in cuts if cut.method)
    log(f"textures: {changed} of {len(cuts)} resources cut down, {sum(1 for c in cuts if c.method == 'resample')} of them "
        f"by resampling ({time.time() - started:.1f} s)")
    return [part for part in parts if id(part) not in gone], cuts, tag_patches


def drop_resources(m, parts, options, log):
    """--drop GLOB: the resources of the tags whose name matches get no data: no page for either part (as the
    retail maps' few textures without data), so they are not read and take no room. Returns the parts that remain,
    the resources dropped and what to change in the tags."""
    import fnmatch
    dropped = set()
    patches = []
    kept = []
    groups = [(pattern, None) for pattern in options.drop]
    # --drop-list FILE: the same, one tag name or pattern a line ('#' starts a comment), logged as one group
    for path in getattr(options, "drop_list", None) or []:
        with open(path, encoding="utf-8") as f:
            names = [line.split("#", 1)[0].strip() for line in f]
        groups.append((f"(--drop-list {os.path.basename(path)}: {sum(1 for n in names if n)} names)",
                       ("names", [n.lower() for n in names if n])))
    if options.drop_flocks:
        tags, more = flock_tags(m, log)
        patches += more
        groups.append(("the flocks' own tags", tags))
    if options.drop_painted_skies and options.sky_panorama:
        groups.append(("the painted skies' own tags", h3x_sky.own_tags(m, log)))
    if options.drop_unplaced_fp:
        groups.append(("first-person graphs of weapons not on the map", unplaced_weapon_graphs(m, options, log)))
    if h3x_objcut.wanted(options):
        # 64 MB: objects cut out of the map (h3x_objcut.py): placements, Forge's entries, the data only they lead to
        try:
            tags, more = h3x_objcut.plan(m, options, log)
        except h3x_objcut.CutError as error:
            raise MapError(f"--cut: {error}")
        patches += more
        groups.append(("the objects cut for a console of 64 MB (h3x_objcut.py)", tags))
    specs = list(getattr(options, "drop_animations", None) or [])
    if getattr(options, "no_dual_wield", False):
        # no weapon can be dual wielded: every graph's 'dual' weapon class is never played (h3x_trim.py)
        patches += h3x_trim.no_dual_wield(m, log)
        specs.append("*=*:dual")
    if specs:
        # resource groups of animation graphs that only the listed modes / weapon classes play (h3x_trim.py)
        groups.append(("animation groups only dropped modes and weapon classes play",
                       ("resources", h3x_trim.animation_drops(m, specs, log))))
    if not groups:
        return parts, set(), []
    owners = {}
    for pattern, tags in groups:
        count = Counter()
        total = Counter()
        for part in parts:
            if part.resource < 0 or part.key[1] == "sound":
                continue
            if tags is None:
                if not fnmatch.fnmatchcase(part.name.lower(), pattern.lower()):
                    continue
            elif isinstance(tags, tuple) and tags[0] == "names":
                name = part.name.lower()
                if not any(fnmatch.fnmatchcase(name, p) for p in tags[1]):
                    continue
            elif isinstance(tags, tuple) and tags[0] == "resources":
                if part.resource not in tags[1]:
                    continue
            else:
                if part.resource not in owners:
                    owners[part.resource] = m.resource(part.resource)["owner"] & 0xFFFF
                if owners[part.resource] not in tags:
                    continue
            if part.resource not in dropped:
                count[part.group] += 1
                dropped.add(part.resource)
                patches.append((m.segments.offset(part.segment), struct.pack(">hhii", -1, -1, -1, -1)))
            if getattr(part, "counted", None) is None:
                part.counted = pattern
                total[part.group] += part.length
        log(f"--drop {pattern}: " + (", ".join(f"{count[g]} {g} resources ({mb(total[g])})" for g in sorted(count)) or "nothing")
            + f"; {mb(sum(total.values()))} in all")
    kept = [part for part in parts if part.resource not in dropped]
    return kept, dropped, patches


def alias_dropped_players(m, dropped, options, log):
    """--drop-alias: a player character that --drop left without a render model or animations (the Elite) is shown
    as the one that stays (h3x_alias.py). Returns what to change in the tags; nothing when no player representation
    of the globals leads to a dropped model or animation graph."""
    if not dropped or options.drop_alias == "none":
        return []
    dropped = set(dropped)
    gone = {m.resource(index)["owner"] & 0xFFFF for index in dropped}
    # (gone only when none of the tag's resources stays: --drop-animations takes some of the Spartan's animation groups
    # and leaves the Spartan, who must not be shown as another character -- disc 66's 64 MB maps showed the monitor)
    for index in range(m.resources.count):
        record = m.resource(index)
        if index not in dropped and record["valid"] and record["segment"] >= 0:
            gone.discard(record["owner"] & 0xFFFF)
    gone = {tag for tag in gone if m.tag_groups.get(tag) in ("mode", "jmad")}
    try:
        return h3x_alias.plan(m, gone, options.drop_alias, log)
    except h3x_alias.AliasError as error:
        raise MapError(f"--drop-alias: {error}")


# The scenario's object placements this tool knows: name, the placements block, the palette block (0x30 bytes an
# entry: a tag reference), bytes a placement (its first short is the palette index). Found in mainmenu.map by their
# palettes' tag groups.
PLACEMENTS = h3x_objcut.KINDS   # all fourteen kinds (machines are 0x70 bytes an element: the swap tables)


def unplace(m, options, log):
    """--unplace GLOB: the scenario's placements of the objects whose tag name matches lose their palette index
    (-1), which the game reads as "nothing placed here" (scenario_object_get_palette_entry returns none and the
    object is not made). For objects whose resources --drop leaves without data: a placed object is animated and
    drawn from the moment the map starts. The palette entry and the tags stay."""
    import fnmatch
    if not options.unplace:
        return []
    scenario = next((tag for tag, group in m.tag_groups.items() if group == "scnr"), None)
    if scenario is None:
        return []
    s = m.at(m.tag_addresses[scenario], 0x640)
    patches = []
    for label, placed_at, palette_at, size in PLACEMENTS:
        palette = m.block(s + palette_at, 0x30)
        placed = m.block(s + placed_at, size)
        names = []
        for i in range(palette.count):
            handle = m.u32(palette.offset(i) + 12)
            names.append(m.tag_names.get(handle & 0xFFFF, "") if handle != 0xFFFFFFFF else "")
        hit = {i for i, name in enumerate(names) if name and any(fnmatch.fnmatchcase(name.lower(), pattern.lower())
                                                                 for pattern in options.unplace)}
        count = Counter()
        for i in range(placed.count):
            index = struct.unpack_from(">h", m.tags, placed.offset(i))[0]
            if index in hit:
                patches.append((placed.offset(i), struct.pack(">h", -1)))
                count[names[index].split(chr(92))[-1]] += 1
        if count:
            log(f"--unplace: {sum(count.values())} of the scenario's {placed.count} {label} are no longer placed: "
                + ", ".join(f"{name} x{n}" for name, n in sorted(count.items())))
    if not patches:
        log("--unplace: nothing the scenario places matches")
    return patches


def flock_tags(m, log):
    """--drop-flocks: the tags only the scenario's flocks (birds) lead to, and the patch that empties the scenario's
    flocks block. A flock (0x48 bytes, block at scenario +0x60c) names its creature by an index (+0x40) into the
    creature palette (+0x634, 0x30 bytes an entry: a tag reference)."""
    edges = h3x_textures.tag_references(m)
    # (the 'zone' tag names the owner of every resource: that is no use of a tag)
    for tag, group in m.tag_groups.items():
        if group in ("zone", "play"):
            edges.pop(tag, None)
    scenario = next((tag for tag, group in m.tag_groups.items() if group == "scnr"), None)
    if scenario is None:
        return set(), []
    s = m.at(m.tag_addresses[scenario], 0x640)
    flocks = m.block(s + 0x60C, 0x48)
    palette = m.block(s + 0x634, 0x30)
    placed = m.block(s + 0x628, 4)      # creatures placed as objects: their first short is a palette index too
    used = {struct.unpack_from(">h", m.tags, flocks.offset(i) + 0x40)[0] for i in range(flocks.count)}
    creatures = set()
    for index in sorted(used):
        if 0 <= index < palette.count:
            handle = m.u32(palette.offset(index) + 12)
            if handle != 0xFFFFFFFF:
                creatures.add(handle & 0xFFFF)
    if placed.count:
        log(f"--drop-flocks: the scenario also places {placed.count} creatures as objects: nothing dropped")
        return set(), []

    def reach(roots, skip=()):
        seen, stack = set(), [r for r in roots]
        while stack:
            tag = stack.pop()
            if tag in seen:
                continue
            seen.add(tag)
            for target in edges.get(tag, ()):
                if (tag, target) not in skip:
                    stack.append(target)
        return seen
    referenced = {target for targets in edges.values() for target in targets}
    roots = [tag for tag, group in m.tag_groups.items() if (tag not in referenced or tag == scenario) and tag not in creatures
             and group not in ("zone", "play")]
    others = reach(roots, skip={(scenario, c) for c in creatures})
    only = reach(creatures) - others
    log(f"--drop-flocks: {flocks.count} flocks of {len(creatures)} creatures ("
        + ", ".join(sorted(m.tag_names.get(c, "?").split(chr(92))[-1] for c in creatures)) + f"); {len(only)} tags are theirs alone")
    return only, [(s + 0x60C, struct.pack(">i", 0))] if flocks.count else []


def unplaced_weapon_graphs(m, options, log):
    """--drop-unplaced-fp: the first-person animation graphs ('jmad' under ...\\fp\\...) of the weapons the scenario
    places nowhere and --keep-weapons does not name. The scenario's weapon placements are the block at +0x11c (0xa8
    an element, its first short an index into the weapon palette at +0x128, 0x30 an entry: a tag reference)."""
    edges = h3x_textures.tag_references(m)
    scenario = next((tag for tag, group in m.tag_groups.items() if group == "scnr"), None)
    if scenario is None:
        return set()
    s = m.at(m.tag_addresses[scenario], 0x200)
    palette = m.block(s + 0x128, 0x30)
    placements = m.block(s + 0x11C, 0xA8)
    if not palette.count or any(bytes(m.tags[palette.offset(i):palette.offset(i) + 4]) != b"weap" for i in range(palette.count)):
        log("--drop-unplaced-fp: the scenario's weapon palette is not where this tool expects it: nothing dropped")
        return set()
    used = Counter(struct.unpack_from(">h", m.tags, placements.offset(i))[0] for i in range(placements.count))
    placed = {m.u32(palette.offset(i) + 12) & 0xFFFF for i in range(palette.count) if used.get(i)}
    keep = {name.strip().lower() for name in options.keep_weapons.split(",") if name.strip()}

    def graphs(tag):
        return {x for x in edges.get(tag, ()) if m.tag_groups.get(x) == "jmad" and chr(92) + "fp" + chr(92) in m.tag_names.get(x, "")}
    weapons = [tag for tag, group in m.tag_groups.items() if group == "weap"]
    kept_weapons = [w for w in weapons if w in placed or m.tag_names.get(w, "").split(chr(92))[-1].lower() in keep]
    kept = set().union(*[graphs(w) for w in kept_weapons]) if kept_weapons else set()
    dropped = {}
    kept_models = set().union(*[{x for x in edges.get(w, ()) if m.tag_groups.get(x) == "mode"} for w in kept_weapons]) \
        if kept_weapons else set()
    options.fp_excluded_models = set()
    for w in weapons:
        if w not in kept_weapons:
            for g in graphs(w) - kept:
                dropped.setdefault(g, []).append(m.tag_names.get(w, "?").split(chr(92))[-1])
            # (their first-person models' textures get no larger size: h3x_policy.first_person_bitmaps)
            options.fp_excluded_models |= {x for x in edges.get(w, ()) if m.tag_groups.get(x) == "mode"} - kept_models
    last = lambda tag: m.tag_names.get(tag, "?").split(chr(92))[-1]   # noqa: E731
    log(f"--drop-unplaced-fp: placed on the map: " + ", ".join(sorted(f"{last(w)} x{sum(used[i] for i in range(palette.count) if m.u32(palette.offset(i) + 12) & 0xFFFF == w)}" for w in placed))
        + "; kept by name: " + ", ".join(sorted(last(w) for w in kept_weapons if w not in placed))
        + "; first-person graphs dropped: " + (", ".join(sorted(f"{last(g)} ({'/'.join(sorted(set(ws)))})" for g, ws in dropped.items())) or "none"))
    return set(dropped)


def leave_out_sound(m, parts, options, log):
    """--sound none|first: sound parts that get no bytes. Such a part keeps a page to name (as the retail maps'
    sounds without a second half do) and takes a size record whose total is 0, one the retail map already has."""
    if options.sound == "all":
        return []
    tiers = (0, 1) if options.sound == "none" else (1,)
    empty = next((i for i in range(m.sizes.count) if m.size_record(i) == (0, [])), None)
    patches = []
    count = total = 0
    for part in parts:
        if part.key[1] == "sound" and part.tier in tiers and part.length:
            if empty is None:
                raise MapError("--sound: the map has no size record of no bytes to give the parts that are left out")
            count += 1
            total += part.length
            part.length, part.data = 0, b""
            patches.append((m.segments.offset(part.segment) + 0xC + part.tier * 2, struct.pack(">h", empty)))
    log(f"sound: {count} parts left out, {mb(total)} (--sound {options.sound})")
    return patches


def strip_geometry(m, parts, retail, options, log, dropped=()):
    """Stage 3 (h3x_geometry.py, which has the rules): vertex data the console never reads is taken out of the
    render geometry. As h3x_geometry.apply(), but for the resources --drop leaves without data: those keep only
    the changes to their tables (a fix-up list may be shared with a resource that stays)."""
    by_segment = {(part.segment, part.tier): part for part in parts}
    strips = h3x_geometry.plan(m, h3x_geometry.collect(m), options, h3x_geometry.reader(by_segment, retail))
    # --one-permutation: the permutations that now name their region's default meshes (h3x_trim.py)
    tag_patches = list(h3x_geometry.PERMUTATION_PATCHES)
    for line in h3x_geometry.PERMUTATION_LINES:
        log(line)
    for strip in strips:
        if not strip.method:
            continue
        if strip.method == "strip" and strip.resource not in dropped:
            primary = by_segment.get((strip.segment, 0))
            if primary is None:
                raise MapError(f"{strip.geometry.name}: no primary part")
            primary.data = h3x_geometry.build(strip, retail.part(primary))
            primary.length = len(primary.data)
        tag_patches += h3x_geometry.patches(m, strip)
    changed = [s for s in strips if s.method == "strip" and s.resource not in dropped]
    log(f"geometry: {len(changed)} of {len(strips)} resources stripped, "
        f"{sum(s.old_size for s in changed) / 1048576:.2f} -> {sum(s.new_size for s in changed) / 1048576:.2f} MB "
        f"(--geometry-strip {options.geometry_strip})")
    return strips, tag_patches


def build_pages(m, parts, pages, retail, options, log):
    """Fills the new pages from the retail ones, compresses and checksums them."""
    sources = retail.sources
    started = time.time()
    retail.read({part.page for part in parts if part.length and part.data is None})
    log(f"read {len(retail.pages)} retail pages, {mb(retail.total)}; {sources.checked} matched their checksums "
        f"({time.time() - started:.1f} s)")
    for page in pages:
        data = bytearray(page.size)
        for part, offset in page.placed:
            data[offset:offset + part.length] = part.data if part.data is not None else retail.part(part)
        page.data = bytes(data)
    retail.pages.clear()
    started = time.time()
    jobs = [(page.data, options.level) for page in pages if page.compressed and page.size]
    if options.jobs > 1 and len(jobs) > 8:
        import multiprocessing
        with multiprocessing.Pool(options.jobs) as pool:
            results = pool.map(_compress, jobs, chunksize=max(1, len(jobs) // (options.jobs * 16)))
    else:
        results = [_compress(job) for job in jobs]
    results = iter(results)
    for page in pages:
        if page.compressed and page.size:
            page.raw = next(results)
            if h3x_hash.inflate(page.raw, page.size) != page.data:
                raise MapError("a new page does not inflate to what was put in")
        else:
            page.raw = page.data
        page.hashes = h3x_hash.page_hashes(sources.salt, page.data)
    log(f"compressed {len(jobs)} pages ({time.time() - started:.1f} s)")


def write_map(m, parts, pages, options, log, tag_patches=()):
    """Writes the output: the header and sections of the input, with the new resource section and tables."""
    tags = bytearray(m.tags)
    for offset, data in tag_patches:
        tags[offset:offset + len(data)] = data
    header = bytearray(m.header)
    if len(pages) > m.pages.count:
        raise MapError(f"the new layout has {len(pages)} pages and the map's page table has room for {m.pages.count} "
                       "(it is rewritten where it lies: the tags do not move); use larger pages")
    # the resource section
    section = bytearray()
    for page in pages:
        if page.size == 0:
            page.offset = len(section)
            continue
        section += bytes(round_up(len(section), FILE_ALIGNMENT) - len(section))
        page.offset = len(section)
        section += page.raw
    section += bytes(round_up(len(section), FILE_ALIGNMENT) - len(section))
    for page in pages:
        if page.size == 0:
            page.offset = len(section)   # as the retail maps place a page of no bytes: at the section's end

    # the page table, where the old one lies (each page's flags: its hashes, and whether only the processor reads it)
    flags = page_flags(m, parts, len(pages), log)
    at = m.pages.at
    tags[at:at + m.pages.count * PAGE] = bytes(m.pages.count * PAGE)
    codecs = [bytes(m.tags[m.codecs.offset(i): m.codecs.offset(i) + 16]) for i in range(m.codecs.count)]
    if DEFLATE_CODEC not in codecs:
        raise MapError("the map's codec list does not hold the deflate codec")
    for index, page in enumerate(pages):
        codec = codecs.index(DEFLATE_CODEC) if page.compressed and page.size else -1
        struct.pack_into(">hBbhhiii", tags, at + index * PAGE, 0, flags[index], codec, -1, -1, page.offset, len(page.raw),
                         page.size)
        tags[at + index * PAGE + 0x14: at + index * PAGE + 0x54] = page.hashes
        struct.pack_into(">Hh", tags, at + index * PAGE + 0x54, page.count, -1)
    struct.pack_into(">i", tags, m.pages.field, len(pages))
    # the segments
    for part in parts:
        o = m.segments.offset(part.segment)
        struct.pack_into(">h", tags, o + part.tier * 2, part.new_page)
        struct.pack_into(">i", tags, o + 4 + part.tier * 4, part.new_offset)
    # no shared files
    if m.shared.count:
        tags[m.shared.at:m.shared.at + m.shared.count * m.shared.size] = bytes(m.shared.count * m.shared.size)
    struct.pack_into(">iI", tags, m.shared.field, 0, 0)

    # the file: the input's sections in their order, the resource section replaced
    order = sorted(range(4), key=lambda i: m.section_range(i)[0])
    position = HEADER_SIZE
    for i in order:
        start, size = m.section_range(i)
        if size and start != position:
            raise MapError(f"section {i} of the input is at {start:#x}, not at {position:#x}: not a layout this tool knows")
        position += size
    if position != m.size:
        raise MapError(f"the input's sections end at {position:#x}, the file at {m.size:#x}")
    tags = bytes(tags)
    if getattr(options, "tags_trim", False):
        # --tags-trim: the tag section loses its first bytes: the 'play' tag's tables (which the page table's
        # shortening above left in a room of zeros) move up against the first tag, and the section then starts
        # higher; nothing else moves (h3x_tagpack.trim_prefix has the rules and the refusals)
        tags, new_base, trim = h3x_tagpack.trim_prefix(tags, m.base, m.tags_header_va, m.tag_groups)
        struct.pack_into(">I", header, 0x18, len(tags))                    # total_tags_size
        struct.pack_into(">I", header, 0x2E8, new_base)                    # tag_memory_base
        struct.pack_into(">I", header, 0x47C + 2 * 8 + 4, len(tags))       # the tag section's size
        log(f"--tags-trim: the tag section starts {trim['cut']} bytes ({mb(trim['cut'])}) later, at {new_base:08x}: "
            f"{trim['pieces']} pieces of the 'play' tag's tables ({trim['moved']} bytes) moved up against the first byte "
            f"that stays ({m.base + trim['limit']:08x}), {trim['pointers']} pointers rewritten; "
            f"{m.tags_size} -> {len(tags)} bytes ({mb(m.tags_size)} -> {mb(len(tags))})")
    contents = {0: m.read_section(0), 1: bytes(section), 2: tags, 3: m.read_section(3)}
    position = HEADER_SIZE
    deltas = list(m.deltas)
    for i in order:
        address, size = m.sections[i]
        if size or i == 1:
            deltas[i] = position - address
            position += len(contents[i])
    file_size = position

    struct.pack_into(">i", header, 0x08, file_size)
    header[0x142] = 0                                   # no tag resource file header (see below)
    header[0x168] = 0                                   # level_mask: streams from no other map
    header[0x174:0x18C] = bytes(24)                     # level_timestamps
    struct.pack_into(">4i", header, 0x46C, *deltas)
    struct.pack_into(">II", header, 0x47C + 8, m.sections[1][0], len(section))
    kept_digest = retail_digest(m.header)
    header[0x49C:0x2FFC] = bytes(0x2FFC - 0x49C)        # trailing_fields and the tag resource file header
    header[RETAIL_DIGEST_AT:RETAIL_DIGEST_AT + 64] = RETAIL_DIGEST_MAGIC + kept_digest
    if m.draws_from_copies:
        kb = memory_for_the_rest(m, parts, pages, flags) + 1024    # (room for the holes between them)
        header[COPIES_AT:COPIES_AT + 8] = COPIES_MAGIC + struct.pack(">I", kb)
        log(f"--draw-from-copies: the geometry in the pager's part; {kb} KB of memory for the pages read in place")
    # a new identity: the hard disk's cached copy of the retail map must not pass for this file
    resource_hash = hashlib.sha1(contents[1]).digest()
    tags_hash = hashlib.sha1(contents[2]).digest()
    header[0x330:0x36C] = resource_hash + tags_hash + hashlib.sha1(IDENTITY + resource_hash + tags_hash).digest()
    header[0x16C:0x174] = hashlib.sha1(IDENTITY + b" timestamp" + resource_hash + tags_hash).digest()[:8]
    # cached_map_checksum: the XOR of everything after the header, which the game checks when it has copied the
    # map to the hard disk (cache_files_windows.cpp, _cache_file_copy_stream_finished); a copy that fails it is
    # thrown away and the map never loads
    checksum = 0
    for i in order:
        if m.sections[i][1] or i == 1:
            checksum = h3x_hash.xor_words(contents[i], checksum)
    struct.pack_into(">I", header, 0x2C4, checksum)

    temporary = options.output + ".part"
    with open(temporary, "wb") as out:
        out.write(header)
        for i in order:
            if m.sections[i][1] or i == 1:
                out.write(contents[i])
        if out.tell() != file_size:
            raise MapError("the output's size does not add up")
    os.replace(temporary, options.output)
    return file_size, len(section)


def necessary_bytes(m, primary_pages, page_sizes):
    """What the game must have in memory for each zone set: its required resources' primary pages, each rounded to
    4 KB (tag_resource_page_table_compute_resize_sizes). primary_pages: resource -> page; page_sizes: page -> bytes."""
    out = []
    manifests = m.manifests()
    always = set()
    for label, index, required, optional, streamed in manifests:
        if label == "global":
            always |= required
    for label, index, required, optional, streamed in manifests:
        if label != "zone sets, zones only":
            continue
        pages = {primary_pages[r] for r in required | always if r in primary_pages}
        out.append((index, len(required | always), len(pages), sum(round_up(page_sizes[p], 0x1000) for p in pages)))
    return out


def report(m, parts, pages, types, owners, file_size, section_size, options, log, cuts=(), strips=()):
    names = {}
    for index, record in enumerate(types):
        users = Counter(part.group for part in parts if part.type == index)
        names[index] = "/".join(g for g, _ in users.most_common(3)) or f"type {index}"
    log("")
    log(f"{'pages of':<44} {'pages':>6} {'parts':>6} {'bytes':>11} {'in the file':>12}  largest page")
    groups = defaultdict(list)
    for page in pages:
        if page.key[1] == "kept":
            groups[(0, "retail pages kept, " + ("stored as they are" if page.key[2] == -1 else "deflate"))].append(page)
            continue
        tier = "" if page.key[1] != "sound" else (" (second halves)" if page.key[0] == 5 else " (first halves)")
        groups[(page.key[0], f"{page.key[1]}: {names.get(page.key[2], page.key[2])}{tier}")].append(page)
    for (rank, label), group in sorted(groups.items()):
        manifests = len({page.key[3] for page in group})
        if manifests > 1:
            label += f", {manifests} sets of users"
        log(f"{label:<44} {len(group):>6} {sum(p.count for p in group):>6} {mb(sum(p.size for p in group)):>11} "
            f"{mb(sum(len(p.raw) for p in group)):>12}  {max(p.size for p in group) / 1024:.0f} KB")
    log(f"{'all':<44} {len(pages):>6} {len(parts):>6} {mb(sum(p.size for p in pages)):>11} {mb(sum(len(p.raw) for p in pages)):>12}")

    old_primary, new_primary = {}, {}
    for part in parts:
        if part.tier == 0 and part.resource >= 0:
            old_primary[part.resource] = part.page
            new_primary[part.resource] = part.new_page
    old_sizes = {page: m.page(page)["size"] for page in set(old_primary.values())}
    new_sizes = {index: page.size for index, page in enumerate(pages)}
    log("")
    for (index, count, old_pages, old_bytes), (_, _, new_pages, new_bytes) in zip(
            necessary_bytes(m, old_primary, old_sizes), necessary_bytes(m, new_primary, new_sizes)):
        log(f"zone set {index}: {count} resources required; bytes necessary {old_bytes} ({mb(old_bytes)}) on {old_pages} pages "
            f"-> {new_bytes} ({mb(new_bytes)}, {new_bytes:#010x}) on {new_pages} pages")
    # the same by kind of resource, for the largest zone set
    manifests = m.manifests()
    always = set()
    for label, index, required, optional, streamed in manifests:
        if label == "global":
            always |= required
    sets = [required | always for label, index, required, optional, streamed in manifests if label == "zone sets, zones only"]
    if sets and not options.keep_pages:
        largest = max(sets, key=len)
        by_type = Counter()
        for index in {new_primary[r] for r in largest if r in new_primary}:
            by_type[names.get(pages[index].key[2], str(pages[index].key[2]))] += round_up(pages[index].size, 0x1000)
        log("required bytes by kind: " + ", ".join(f"{name} {mb(size)}" for name, size in by_type.most_common()))
    if cuts:
        h3x_cut.summary(cuts, set().union(*sets) if sets else set(), log)
        log("")
    if any(s.method for s in strips):
        h3x_geometry.summary(strips, set().union(*sets) if sets else set(), log)
        log("")
    log(f"page table: {m.pages.count} -> {len(pages)} entries; largest page {max(old_sizes.values()) / 1048576:.2f} MB -> "
        f"{max(p.size for p in pages) / 1048576:.2f} MB")
    limit = MAXIMUM_FILE_SIZE.get(m.scenario_type)
    log(f"file: {m.size} -> {file_size} bytes ({mb(file_size)}), resource section {mb(m.sections[1][1])} -> {mb(section_size)}")
    if limit and file_size > limit:
        log(f"WARNING: the game refuses a map of this kind over {limit} bytes ({mb(limit)}): cache_file_get_max_file_size "
            "and k_cache_file_ranges (tu/blamlibxbox/cache_files.cpp, cache_files_windows.cpp)")
    return limit is None or file_size <= limit


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--maps-dir", help="where the shared maps the input reads from are (default: the input's folder)")
    parser.add_argument("--xex", help="the retail default.xex (default: beside the maps, or in $HALO3_DISC)")
    parser.add_argument("--pe", help="its decrypted image, default.pe")
    parser.add_argument("--salt-file", help="the 34 bytes the page checksums start from, in a file, instead of --xex and --pe")
    parser.add_argument("--page-size", type=int, default=256 * 1024, help="the most a page of required parts holds")
    parser.add_argument("--optional-page-size", type=int, default=0,
                        help="the most a page of optional parts holds; 0 (default): every optional part has its own page")
    parser.add_argument("--sound-page-size", type=int, default=1024 * 1024)
    parser.add_argument("--texture-side", type=int, default=64,
                        help="stage 2a: a texture whose larger side is over this many texels is cut down to its first "
                             "level that fits (default 64; 0: textures are not touched, stage 1 alone)")
    parser.add_argument("--ui-side", type=int, default=256, help="the same limit for the bitmaps the HUD and the menus draw")
    parser.add_argument("--side", action="append", default=[], metavar="GLOB=N",
                        help="a limit of its own for the bitmap tags whose name matches (may be repeated; the first match "
                             "counts); N 'none': no data at all")
    parser.add_argument("--texture-levels", type=int, default=0,
                        help="the most mip levels a texture keeps (default 0: all it has); applies to every texture, "
                             "also one that fits")
    parser.add_argument("--tail-mips", choices=("drop", "keep"), default="drop",
                        help="a texture that is cut down to 16 texels or less on its shorter side keeps only level 0 "
                             "(drop, the default: the port's D3D header points at the wrong place for the mips of such "
                             "a texture) or all its levels (keep: as the retail maps store such textures)")
    parser.add_argument("--layout", choices=("console", "xbox360"), default="console",
                        help="console (default, stage 2b): the textures the console draws are written as its renderer "
                             "keeps them (h3x_native.py), sized by what they are used for (h3x_policy.py); xbox360 "
                             "(stage 2a): every texture stays in the Xbox 360's layout")
    parser.add_argument("--policy", action="append", default=[], metavar="CLASS=SIDE,...",
                        help="the size of a class of textures: a side in texels, 'side' (--texture-side), 'ui' (--ui-side) "
                             "or 0 (left as in the retail map). Classes: " + ", ".join(sorted(h3x_policy.DEFAULTS)) +
                             ". With --layout xbox360 the classes count only when this option is given")
    h3x_geometry.add_arguments(parser)
    parser.add_argument("--draw-from-copies", action="store_true",
                        help="a 64 MB level whose largest area does not fit: its geometry is kept on the hard disk and drawn "
                             "from copies (SMALL_CONSOLE.md)")
    h3x_lightmap.add_arguments(parser)
    parser.add_argument("--fade-mips", action="append", default=[], metavar="GLOB",
                        help="a texture whose smaller levels are made from its largest, not Bungie's (a noise as strong in "
                             "every level shows its tiling as a grid; repeatable)")
    parser.add_argument("--linear-colours", choices=("retail", "display"), default="retail",
                        help="linear colour textures (diffuse and detail maps with the curve 'linear'): as the retail "
                             "map has them (default), or taken to the display's terms and marked xRGB (h3x_display.py)")
    h3x_terrain.add_arguments(parser)
    h3x_relief.add_arguments(parser)
    h3x_tint.add_arguments(parser)
    h3x_albedo.add_arguments(parser)    # (build 98)
    parser.set_defaults(albedo_bake="off")     # (the 64 MB maps are made without; recipes._LEAN128 turns it on)
    h3x_objcut.add_arguments(parser)
    h3x_sky.add_arguments(parser)
    parser.add_argument("--drop-painted-skies", action="store_true",
                        help="with --sky-panorama: no data for the skies' own models and the pictures only they use (the "
                             "console paints the sky from the panorama and never draws them)")
    parser.add_argument("--ui-halve", type=int, default=0, metavar="N",
                        help="interface bitmaps are halved N more times after --ui-side, while their longer side is over 32 "
                             "(the console shows 640x480, the art was drawn for 1280x720); meter masks by box filter only")
    parser.add_argument("--fp-side", type=int, default=128,
                        help="the limit for the colour maps of the first-person weapons and arms (default 128; at or under "
                             "--texture-side: no difference is made)")
    parser.add_argument("--fp-budget", type=float, default=1.5, metavar="MB",
                        help="the most the larger first-person colour maps may add (default 1.5): the arms and the weapons that "
                             "fill most of the screen come first")
    parser.add_argument("--fp-floor", type=int, default=0, metavar="N",
                        help="the limit for the first-person colour maps of the weapons --fp-budget leaves out (default 0: "
                             "they get what any other texture of their class gets)")
    parser.add_argument("--drop-unplaced-fp", action="store_true",
                        help="no data for the first-person animation graphs of the weapons the scenario places nowhere "
                             "and --keep-weapons does not name")
    parser.add_argument("--keep-weapons", default="assault_rifle,battle_rifle,magnum,smg,shotgun,sniper_rifle,rocket_launcher,"
                                                  "energy_blade,gravity_hammer,flag,ball,assault_bomb", metavar="NAMES",
                        help="with --drop-unplaced-fp: weapons (the last part of their tag names) whose first-person graphs "
                             "stay although the scenario does not place them: starting weapons of game variants, objectives")
    parser.add_argument("--drop-flocks", action="store_true",
                        help="no flocks (birds): the scenario's flocks block is emptied and the resources of the tags "
                             "only its flocks' creatures lead to get no data")
    parser.add_argument("--unplace", action="append", default=[], metavar="GLOB",
                        help="the scenario no longer places the scenery, bipeds, weapons and machines whose tag name "
                             "matches (their placements' palette index becomes -1): for objects whose resources --drop "
                             "leaves without data, which a placed object would read at once (may be repeated)")
    parser.add_argument("--drop", action="append", default=[], metavar="GLOB",
                        help="no data for the resources (of any kind but sound) of the tags whose name matches, for "
                             "what the console will not use: --drop 'objects\\characters\\elite\\*' (may be repeated). "
                             "The tags stay; whatever asks for such a resource's data finds none")
    parser.add_argument("--drop-alias", choices=("spartan", "view", "none"), default="spartan",
                        help="what a player character that --drop left without a render model or animations is shown "
                             "as (h3x_alias.py). spartan, the default: as the character that stays (its first-person "
                             "arms and body, its unit, every weapon's first-person interface; the dropped unit itself "
                             "draws and moves as the other's). none: left as it is (no arms, weapons unposed, the body "
                             "not drawn; h3x_verify.py fails such a map). view: a test, as spartan but the dropped "
                             "character's unit is still the one this console makes. Does nothing when no --drop takes "
                             "a player character's data")
    parser.add_argument("--half-pairs", choices=("keep", "none"), default="keep",
                        help="a texture resource holding one texture of an interleaved pair alone (Sierra 117's "
                             "wood_decal [2]): keep (default): left as the retail map has it, which the console "
                             "layout refuses if it has an optional part; none: no data")
    parser.add_argument("--drop-list", action="append", default=[], metavar="FILE",
                        help="as --drop, for every tag name or pattern in FILE (one a line; '#' starts a comment): "
                             "a map's own list of what it never shows (may be repeated)")
    parser.add_argument("--drop-animations", action="append", default=[], metavar="GRAPH_GLOB=LABEL,...",
                        help="no data for the resource groups of the animation graphs whose name matches that only "
                             "the listed modes or mode:class labels play (fnmatch patterns: 'mongoose_*', '*:sword'); "
                             "a group any other label reaches, or nothing names, keeps its data (h3x_trim.py; may be "
                             "repeated)")
    parser.add_argument("--tags-trim", action="store_true",
                        help="the tag section (which the game keeps in memory whole) loses its first bytes: the 'play' "
                             "tag's tables, left in the room of the retail page table, move up against the first tag "
                             "and the section starts that much later (h3x_tagpack.trim_prefix; refused when data the "
                             "swap tables do not describe holds an address of what moves or is cut)")
    parser.add_argument("--no-dual-wield", action="store_true",
                        help="no weapon can be dual wielded (the two flags weapon_can_be_dual_wielded tests are cleared "
                             "in every weapon tag), and the 'dual' weapon class of every animation graph gets no data")
    parser.add_argument("--pair-side", type=int, default=32,
                        help="the most a side of a texture of an interleaved pair keeps (pairs stay in the Xbox 360's "
                             "layout, where a level is never smaller than a tile)")
    parser.add_argument("--raise", dest="raise_side", action="append", default=[], metavar="GLOB=N",
                        help="a larger limit for the colour maps (policy classes base and other) of the bitmap tags whose "
                             "name matches: a family of models by its path (--raise 'objects\\vehicles\\*=128'), whose "
                             "bump and other maps keep what their classes give them (may be repeated; the first match counts)")
    parser.add_argument("--raise-alone", action="append", default=[], metavar="GLOB=N",
                        help="the size of the bitmap tags whose name matches, on their own: a bitmap_data record they share "
                             "with other textures follows those (may be repeated; the first match counts)")
    parser.add_argument("--one-level", action="append", default=[], metavar="GROUP",
                        help="(look64) a texture in the console's layout all of whose users are tags of these "
                             "groups (prt3, decs, lens, ...; commas or repeated) keeps level 0 alone where its "
                             "mipmaps take a 4 KB page of their own")
    # (look64, 2026-12-03)
    parser.add_argument("--sharper", type=float, default=0.0, metavar="N",
                        help="a texture made smaller is made from its largest level by a Catmull-Rom filter and an unsharp "
                             "mask of strength N, 0 to 1 (h3x_sharper.py; needs $H3X_TEXELS_LIB), in place of the retail "
                             "texture's own smaller levels; the interface's are not (default 0: off)")
    parser.add_argument("--dxt1", choices=("off", "opaque", "auto"), default="off",
                        help="a DXT5 or DXT3 texture written in the console's layout becomes DXT1 (half the bytes, the "
                             "same colours, alpha 255): opaque: when its alpha is 255 in every level it keeps; auto: "
                             "also when nothing the console draws reads its alpha (h3x_policy.alpha_unused: only "
                             "opaque common shaders without the alpha test use it, as their base map); off (default)")
    parser.add_argument("--weapon-side", action="append", default=[], metavar="GLOB=N",
                        help="the size of the weapons' textures the console draws, first and third person alike: "
                             "the colour and change colour maps, and the glows, screens and meters drawn as a "
                             "material's first map (h3x_policy.first_maps), of the bitmap tags whose name matches, "
                             "whatever their class and --fp-side give (may be repeated; the first match counts)")
    parser.add_argument("--npot", choices=("power2", "power2-down", "rows"), default="power2",
                        help="a 3D surface's texture whose sides are not powers of two (768, 640, 384): power2 (default): "
                             "resampled to the largest powers of two within its limit, with all its levels and its blocks; "
                             "power2-down: to the powers of two within the level its limit leaves (96 becomes 64, not "
                             "128); rows: as before 2026-12-01, one level of plain rows, a block format decoded to 16 "
                             "bits a texel, which a mesh cannot repeat (the interface's bitmaps are rows in every mode)")
    parser.add_argument("--sound", choices=("all", "first", "none"), default="all",
                        help="all (default): the sound data is copied; first: only each sound's first part; none: no "
                             "sound data at all (the sounds' tags and table entries stay)")
    parser.add_argument("--level", type=int, default=9, help="deflate level")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--keep-pages", action="store_true",
                        help="do not repack: every retail page in use becomes one page of the output, byte for byte as "
                             "the retail file stores it; only the tables that name the pages are rewritten (to tell a "
                             "fault of the tables from a fault of the new pages)")
    parser.add_argument("--any-base", action="store_true",
                        help="take a map whose tags are not at the retail address (the game will refuse the result)")
    parser.add_argument("--report", help="also write what is printed to this file")
    # "@FILE" among the arguments: the file's lines are arguments too, one a line (an option with its value as
    # --side=GLOB=N), blank lines and lines that start with # left out: option sets that are kept and combined
    # (port/xbox/tools/look/*.args)
    parser.fromfile_prefix_chars = "@"
    parser.convert_arg_line_to_args = lambda line: [] if not line.strip() or line.lstrip().startswith("#") else [line.strip()]
    options = parser.parse_args()
    try:
        # (N may also be 'none': no data at all, as --policy CLASS=none)
        options.side = [(text.rsplit("=", 1)[0], "none" if text.rsplit("=", 1)[1] == "none" else int(text.rsplit("=", 1)[1]))
                        for text in options.side]
        options.raise_side = [(text.rsplit("=", 1)[0], int(text.rsplit("=", 1)[1])) for text in options.raise_side]
        options.raise_alone = [(text.rsplit("=", 1)[0], int(text.rsplit("=", 1)[1])) for text in options.raise_alone]
        # (look64) --weapon-side GLOB=N
        options.weapon_side = [(text.rsplit("=", 1)[0], int(text.rsplit("=", 1)[1])) for text in options.weapon_side]
        # (look64) --one-level GROUP[,GROUP...]
        options.one_level = {g.lower() for text in options.one_level for g in text.split(",") if g}
    except (IndexError, ValueError):
        parser.error("--side takes GLOB=N or GLOB=none, --raise GLOB=N")
    lines = []

    def log(text):
        print(text, flush=True)
        lines.append(text)

    try:
        m = MapFile(options.input)
        if not m.tags_size:
            sys.exit(f"{options.input} has no tags (a shared resource file): nothing to convert")
        maps_dir = options.maps_dir or os.path.dirname(os.path.abspath(options.input))
        # cache_file_header_verify: the tags must end where the game's tag memory ends, or the map is refused
        if m.base + m.tags_size != TAG_MEMORY_END and not options.any_base:
            sys.exit(f"h3x_resources: {options.input} is not a map the game loads: its tags lie at {m.base:08x}-"
                     f"{m.base + m.tags_size:08x} and the game's tag memory ends at {TAG_MEMORY_END:08x} "
                     "(the output of the old rebaser h3x_convert.py? take the map from the retail disc: iso_get.py); "
                     "--any-base converts it all the same")
        stated = struct.unpack_from(">I", m.header, 0x2C4)[0]
        if h3x_hash.file_body_checksum(m.f) != stated:
            sys.exit(f"h3x_resources: {options.input} does not have the checksum its header states (+0x2c4): "
                     "a changed or damaged file; take the map from the retail disc (iso_get.py)")
        salt = h3x_hash.find_salt(options.xex, options.pe, options.salt_file, near=(maps_dir,))
        log(f"{os.path.basename(options.input)}: {m.resources.count} resource entries, {m.pages.count} pages, "
            f"{m.segments.count} segments, {m.shared.count} shared files "
            f"({', '.join(m.shared_file(i)['file'] for i in range(m.shared.count)) or 'none'})")
        sources = Sources(m, maps_dir, salt)
        parts, owners = collect_parts(m)
        m.draws_from_copies = options.draw_from_copies
        types = assign_classes(m, parts, options)
        cuts, tag_patches, strips, lit = [], [], [], {}
        if options.keep_pages:
            pages = keep_pages(m, parts, sources, log)
        else:
            retail = Retail(m, sources)
            parts, dropped, tag_patches = drop_resources(m, parts, options, log)
            tag_patches += alias_dropped_players(m, dropped, options, log)
            tag_patches += unplace(m, options, log)
            if options.texture_side > 0:
                parts, cuts, more = cut_textures(m, parts, retail, options, log, dropped)
                tag_patches += more
                more, lit = h3x_lightmap.apply(m, parts, retail, options, log, cuts)
                tag_patches += more
            strips, more = strip_geometry(m, parts, retail, options, log, dropped)
            tag_patches += more
            if lit:
                h3x_lightmap.rewrite_vertices(m, parts, retail, strips, lit, options, log)
            tag_patches += leave_out_sound(m, parts, options, log)
            if options.layout == "console" and options.texture_side > 0:
                refuse_optional_parts(parts)
            pages = lay_out(parts, options)
            build_pages(m, parts, pages, retail, options, log)
        file_size, section_size = write_map(m, parts, pages, options, log, tag_patches)
        fits = report(m, parts, pages, types, owners, file_size, section_size, options, log, cuts, strips)
        log(f"wrote {options.output}")
    except (MapError, h3x_hash.HashError) as error:
        sys.exit(f"h3x_resources: {error}")
    if options.report:
        with open(options.report, "w", newline="\n") as out:
            out.write("\n".join(lines) + "\n")
    return 0 if fits else 2


if __name__ == "__main__":
    sys.exit(main())
