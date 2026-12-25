#!/usr/bin/env python3
"""A Halo 3 cache file as the console's converter (h3x_resources.py) needs it: the header, the
tag section, and the resource tables of the 'zone' and 'play' tags, read and written in the
retail (Xbox 360, big-endian) layout.

Layouts, with where the game uses them (tu/blamlibxbox/cache_file_tag_resource_runtime.cpp unless
another file is named; include/cache/cache_file_resource_gestalt.h has the tag structures):

  header (0x3000, include/cache/cache_file_header.h)
    +0x008 file_size                      cache_file_header_verify: at most the scenario type's limit
    +0x010 tags_header, tags_offset, total_tags_size
    +0x13c scenario_type (0 campaign, 1 multiplayer, 2 main menu, 3 shared, 4 campaign shared)
    +0x13e the shared file this map itself is (-1: none)
    +0x142 "saved_game_data": the header carries a tag resource file header (+0x4ac) that other
           maps and the next load read (game_state_xenon_try_and_get_data)
    +0x168 level_mask, +0x16c timestamp, +0x174 level_timestamps[3]: which of mainmenu / shared /
           campaign.map this map streams from, and the timestamps they must have
           (game_state_xenon_compare_file_times)
    +0x330 digest (3 SHA-1), +0x36c signature: with the timestamp, what tells a cached copy of the
           main menu on the hard disk from the disc's (cache_files_windows_scan_cached_maps)
    +0x46c section_address_to_offsets[4]: file offset = section address + this
           (0 debug: string ids and tag names, 1 resources, 2 tags, 3 localization);
           cached_map_file_read_header and the resource manager's file_offset use nothing else
    +0x47c sections[4]: address, size
    +0x49c trailing_fields[4], then the tag resource file header: resource_count, page_count (shorts),
           offset, codec, pages[320] (28 bytes), zone_count (byte, +0x27c4), usages (172 bytes each)

  'play' tag (s_cache_file_resource_layout_table; the zone tag's own copy at +0x1c is empty in
  retail maps): five blocks of 12 bytes (count, address, definition)
    +0x00 codecs (16)   +0x0c shared files (0x108)   +0x18 pages (0x58)   +0x24 sizes (0x10)
    +0x30 segments (0x10)

  page (s_cache_file_tag_resource_element, include/cache/cache_file_tag_resource_element_types.h)
    +0x00 salt (0)             +0x02 flags: 1 the hashes are valid (get_page_hash, get_page_location),
                                     2 a shared file's page some map requires (page_is_necessary),
                                     4 with 2: only while streaming from the disc
    +0x03 codec index (-1: the bytes as they are)
    +0x04 shared file index (-1: this map; cache_file_tag_resource_runtime_slot)
    +0x06 index in the shared file's own page list (-1)
    +0x08 offset in the resource section of its file      +0x0c compressed size   +0x10 size
    +0x14 the inverse of CRC-32 of the page   +0x18 SHA-1 of salt + page, +0x2c of its first 1024
          bytes, +0x40 of its last 1024 (tag_resource_page_compute_hash; the salt is the first 34
          bytes of section "00" of the Xbox 360 executable: security_initialize_hash)
    +0x54 how many segment parts lie on the page: the capacity of its list in the cache's inverse
          page table (next_tracked_page_handle -> tag_resource_cache_track_element)
    +0x56 a size record of its own (-1; no retail page has one)

  size (s_cache_file_resource_shared_page): total, then a block of spans (start, length): the
        pieces of a resource's own offset space that a part holds, packed one after another
        (s_cache_file_resource_fixed_array::find_span). Only sound parts have one.

  segment (s_cache_file_resource_handle_pair): primary page, secondary page (shorts), their
        offsets (longs), their size records (shorts). One per resource (+0x22 of its record).

  resource (s_cache_file_tag_resource_data, 0x40): owner tag reference (+0x0c index), +0x10 salt
        (-1: unused entry), +0x12 type, +0x13 alignment of the control data, +0x14 control data offset
        and +0x18 size in zone.fixup_information, +0x20 flags (1 primary, 2 secondary part),
        +0x22 segment, +0x24 root fixup, +0x28 fixups (count, address), +0x34 interops.
"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import isofile  # noqa: E402

HEADER_SIZE = 0x3000
PAGE = 0x58
# (h3x_order.py) in the header's padding: this file, header and all, is in the console's byte order
# (port/data/resource_swap.cpp port_cache_map_host_order)
ORDER_MARK_AT = 0x2FB8
ORDER_MARK = b"H3XO"
SEGMENT = 0x10
SIZE = 0x10
SHARED = 0x108
RESOURCE = 0x40
TYPE = 0x1C
MANIFEST = 0x78

# the zone tag's manifest blocks (s_cache_file_resource_gestalt): offset, label
MANIFEST_BLOCKS = [
    (0x64, "designer zones"), (0x70, "global"), (0x7C, "unattached"), (0x88, "optional"),
    (0x94, "disc forbidden"), (0xA0, "disc always streaming"), (0xAC, "structure BSPs"),
    (0xB8, "structure BSPs (alternate)"), (0xC4, "designer zones (b)"), (0xD0, "cinematic zones"),
    (0xDC, "zone sets, zones only"), (0xE8, "zone sets, expected"), (0xF4, "zone sets, fully populated"),
]

# cache_file_get_max_file_size (tu/blamlibxbox/cache_files.cpp) and k_cache_file_ranges
# (cache_files_windows.cpp): the largest file of each scenario type the game accepts and has a
# slot for in its hard disk cache
MAXIMUM_FILE_SIZE = {0: 0x1F400000, 1: 0x9600000, 2: 0x4100000, 3: 0xBE00000, 4: 0x22600000}


class MapError(Exception):
    pass


class Block:
    """A tag block: `count` elements of `size` bytes at tag section offset `at`; `field` is where
    its count and address are."""

    def __init__(self, field, count, at, size):
        self.field, self.count, self.at, self.size = field, count, at, size

    def offset(self, index):
        if not 0 <= index < self.count:
            raise MapError(f"element {index} of a block of {self.count}")
        return self.at + index * self.size


class MapFile:
    def __init__(self, path):
        self.path = path
        # a map inside a disc image ("<image>::maps/x.map") is read in place (isofile.py)
        self.f, self.size = isofile.open_path(path)
        self.header = bytearray(self.f.read(HEADER_SIZE))
        h = self.header
        if h[ORDER_MARK_AT:ORDER_MARK_AT + 4] == ORDER_MARK:
            raise MapError(f"{path}: in the console's byte order (h3x_order.py's result); this reads a map from before that "
                           "step")
        if len(h) != HEADER_SIZE or h[:4] != b"head" or h[0x2FFC:0x3000] != b"foot":
            raise MapError(f"{path}: not a Halo 3 cache file (big-endian 'head' ... 'foot')")
        if struct.unpack_from(">i", h, 4)[0] != 11:
            raise MapError(f"{path}: cache file version {struct.unpack_from('>i', h, 4)[0]}, not 11")
        self.tags_header_va, self.tags_offset, self.tags_size = struct.unpack_from(">III", h, 0x10)
        self.base = struct.unpack_from(">I", h, 0x2E8)[0]
        self.scenario_type, self.shared_type = struct.unpack_from(">hh", h, 0x13C)
        self.name = h[0x18C:0x1AC].split(b"\0")[0].decode("latin-1")
        self.deltas = list(struct.unpack_from(">4i", h, 0x46C))
        self.sections = [struct.unpack_from(">II", h, 0x47C + i * 8) for i in range(4)]
        self.tags = bytearray()
        self.zone = self.play = None
        if self.tags_size:
            self.f.seek(self.tags_offset + self.deltas[2])
            self.tags = bytearray(self.f.read(self.tags_size))
            if len(self.tags) != self.tags_size:
                raise MapError(f"{path}: the tag section is cut short")
            self._read_tag_list()
            self._read_tables()

    def close(self):
        self.f.close()

    # ---- the tag section ----

    def at(self, va, size=1):
        o = va - self.base
        if va == 0 or o < 0 or o + size > len(self.tags):
            raise MapError(f"address {va:08x} (+{size:#x}) is outside the tag section")
        return o

    def u16(self, o):
        return struct.unpack_from(">H", self.tags, o)[0]

    def s16(self, o):
        return struct.unpack_from(">h", self.tags, o)[0]

    def u32(self, o):
        return struct.unpack_from(">I", self.tags, o)[0]

    def s32(self, o):
        return struct.unpack_from(">i", self.tags, o)[0]

    def block(self, field, size):
        count, address = struct.unpack_from(">iI", self.tags, field)
        if count <= 0:
            return Block(field, 0, 0, size)
        return Block(field, count, self.at(address, count * size), size)

    def _read_tag_list(self):
        o = self.at(self.tags_header_va, 0x28)
        group_count, groups_va, instance_count, instances_va = struct.unpack_from(">iIiI", self.tags, o)
        if self.tags[o + 0x24:o + 0x28] != b"tags":
            raise MapError("the tags header's signature is missing")
        go = self.at(groups_va, group_count * 16)
        groups = [self.tags[go + i * 16: go + i * 16 + 4].decode("latin-1") for i in range(group_count)]
        io = self.at(instances_va, instance_count * 8)
        self.tag_groups = {}
        self.tag_addresses = {}
        for i in range(instance_count):
            group, _, address = struct.unpack_from(">hHI", self.tags, io + i * 8)
            if group < 0 or address == 0:
                continue
            self.tag_groups[i] = groups[group]
            self.tag_addresses[i] = address
        self.tag_names = self._read_tag_names(instance_count)

    def _read_tag_names(self, instance_count):
        """Tag paths, from the debug section (header +0x2b4: count, buffer, buffer size, indices; section 0 addresses)."""
        count, buffer_at, buffer_size, indices_at = struct.unpack_from(">iIiI", self.header, 0x2B4)
        if count <= 0 or count > instance_count + 16:
            return {}
        try:
            self.f.seek(indices_at + self.deltas[0])
            indices = struct.unpack(f">{count}i", self.f.read(4 * count))
            self.f.seek(buffer_at + self.deltas[0])
            buffer = self.f.read(buffer_size)
        except (struct.error, OSError, ValueError):
            return {}
        names = {}
        for i, o in enumerate(indices):
            if 0 <= o < len(buffer):
                end = buffer.find(b"\0", o)
                names[i] = buffer[o:end if end >= 0 else len(buffer)].decode("latin-1")
        return names

    def _read_tables(self):
        zone = [i for i, g in self.tag_groups.items() if g == "zone"]
        play = [i for i, g in self.tag_groups.items() if g == "play"]
        if not zone:
            raise MapError(f"{self.path}: no 'zone' tag")
        self.zone = self.at(self.tag_addresses[zone[0]], 0x214)
        self.play = self.at(self.tag_addresses[play[0]], 0x3C) if play else None
        # initialize_for_new_map: the play tag's layout table when the map has that tag, else the zone tag's own
        self.layout = self.play if self.play is not None else self.zone + 0x1C
        self.types = self.block(self.zone + 0x04, TYPE)
        self.codecs = self.block(self.layout + 0x00, 16)
        self.shared = self.block(self.layout + 0x0C, SHARED)
        self.pages = self.block(self.layout + 0x18, PAGE)
        self.sizes = self.block(self.layout + 0x24, SIZE)
        self.segments = self.block(self.layout + 0x30, SEGMENT)
        self.resources = self.block(self.zone + 0x58, RESOURCE)
        if self.play is not None:
            own = [self.s32(self.zone + 0x1C + k * 12) for k in range(5)]
            if any(own):
                raise MapError(f"the zone tag has a layout table of its own beside the play tag's: {own}")

    # ---- records ----

    def page(self, index):
        o = self.pages.offset(index)
        salt, flags, codec, shared, global_index, offset, compressed, size = struct.unpack_from(">hBbhhiii", self.tags, o)
        parts, size_record = struct.unpack_from(">Hh", self.tags, o + 0x54)
        return {"salt": salt, "flags": flags, "codec": codec, "shared": shared, "global_index": global_index,
                "offset": offset, "compressed": compressed, "size": size,
                "checksum": self.u32(o + 0x14), "hashes": bytes(self.tags[o + 0x18:o + 0x54]),
                "parts": parts, "size_record": size_record}

    def segment(self, index):
        o = self.segments.offset(index)
        pp, sp, po, so, ps, ss = struct.unpack_from(">hhiihh", self.tags, o)
        return ((pp, po, ps), (sp, so, ss))

    def size_record(self, index):
        o = self.sizes.offset(index)
        total, count, address = struct.unpack_from(">iiI", self.tags, o)
        spans = []
        if count > 0:
            so = self.at(address, count * 8)
            spans = [struct.unpack_from(">ii", self.tags, so + k * 8) for k in range(count)]
        return total, spans

    def shared_file(self, index):
        o = self.shared.offset(index)
        name = bytes(self.tags[o:o + 256]).split(b"\0")[0].decode("latin-1")
        global_page_offset, flags, extra = struct.unpack_from(">hHi", self.tags, o + 256)
        return {"name": name, "file": name.replace("\\", "/").split("/")[-1].lower(),
                "global_page_offset": global_page_offset, "flags": flags, "extra": extra}

    def resource_type(self, index):
        o = self.types.offset(index)
        flags, pageable_bits, optional_bits, name = struct.unpack_from(">IhhI", self.tags, o + 0x10)
        return {"identifier": bytes(self.tags[o:o + 16]), "flags": flags, "pageable_bits": pageable_bits,
                "optional_bits": optional_bits, "name": name}

    def resource(self, index):
        o = self.resources.offset(index)
        group = bytes(self.tags[o:o + 4])
        owner = self.u32(o + 0x0C)
        salt, kind, control_alignment, control_offset, control_size, secondary_fixup, flags, segment, root, \
            fixup_count, fixups, _, interop_count, interops, _ = struct.unpack_from(">hbbiiiHhIiIIiII", self.tags, o + 0x10)
        return {"group": group.decode("latin-1"), "owner": owner, "salt": salt, "type": kind,
                "control_alignment": control_alignment, "control_offset": control_offset, "control_size": control_size,
                "secondary_fixup": secondary_fixup, "flags": flags, "segment": segment, "root": root,
                "fixup_count": fixup_count, "fixups": fixups, "interop_count": interop_count, "interops": interops,
                "valid": salt != -1 and kind != -1}

    def resource_name(self, record):
        index = record["owner"] & 0xFFFF
        return self.tag_names.get(index, f"tag {record['owner']:08x}")

    def manifests(self):
        """Every zone manifest: (block label, index, required set, optional set, streamed set) of resource indices."""
        out = []
        for field, label in MANIFEST_BLOCKS:
            block = self.block(self.zone + field, MANIFEST)
            for i in range(block.count):
                o = block.offset(i)
                sets = []
                for k in (0, 2, 3):
                    words = self.block(o + k * 12, 4)
                    values = struct.unpack_from(f">{words.count}I", self.tags, words.at) if words.count else ()
                    sets.append({w * 32 + bit for w, value in enumerate(values) if value for bit in range(32) if value >> bit & 1})
                out.append((label, i, sets[0], sets[1], sets[2]))
        return out

    def require(self, resource, numbers):
        """Has these zone manifests, by their place in manifests(), require the resource, and no others."""
        blocks = [self.block(self.zone + field, MANIFEST) for field, _ in MANIFEST_BLOCKS]
        for number, o in enumerate(block.offset(i) for block in blocks for i in range(block.count)):
            words = self.block(o, 4)
            if resource // 32 < words.count:
                at, bit = words.offset(resource // 32), 1 << resource % 32
                struct.pack_into(">I", self.tags, at, self.u32(at) & ~bit | (bit if number in numbers else 0))
            elif number in numbers:
                raise MapError(f"zone manifest {number} has no room for resource {resource}")

    # ---- files ----

    def section_range(self, index):
        address, size = self.sections[index]
        return address + self.deltas[index], size

    def read_section(self, index):
        start, size = self.section_range(index)
        if size == 0:
            return b""
        self.f.seek(start)
        data = self.f.read(size)
        if len(data) != size:
            raise MapError(f"{self.path}: section {index} is cut short")
        return data

    def resource_base(self):
        """Where page offsets of this file count from (the resource manager's file_offset)."""
        return self.deltas[1]


def fail(message):
    sys.exit("h3x: " + message)
