#!/usr/bin/env python3
"""The textures of a Halo 3 map as the converter sees them: every image of every 'bitm' tag with
the resource that holds its texels, the description the game builds its D3D header from, and
what uses it.

    h3x_textures.py <map> --check     the layout code (h3x_xenos.py) against every texture's stated sizes
    h3x_textures.py <map> --list      one line a texture

Layouts (include/bitmaps/bitmap_group_definitions.h, bitmap_data.h; the resource's control data is
s_render_texture_descriptor of tu/blamlibxbox/bitmap_group_xenon_interop.cpp):

  bitmap_group (0xa4): +0x06 sprite_spacing, +0x54 sequences, +0x60 bitmaps (bitmap_data, 48 bytes),
      +0x8c hardware_textures, +0x98 interleaved_hardware_textures (8 bytes: a resource handle)
  bitmap_data: +0x04 width, +0x06 height (shorts), +0x08 depth, +0x09 runtime_flags (8 tiled, 0x40 one
      of an interleaved pair), +0x0a type (0 2D, 1 3D, 2 cube, 3 array), +0x0c format, +0x0e flags,
      +0x14 mipmap_count (levels - 1), +0x16 interleaved resource index, +0x17 texture index in the pair,
      +0x18 pixel_data_offset, +0x1c pixel_data_size, +0x20 high_res_pixels_offset, +0x24 high_res_pixels_size
  control data of a texture resource (0x40): +0x00 primary data (size; +0x0c its address, a fixup),
      +0x14 secondary data (size; +0x20 address), +0x28 the format: width, height (shorts), depth, levels,
      type, split (bytes; split: level 0 is the secondary part, the mips the primary), D3DFORMAT (long);
      +0x34 the interop (the D3D header's place). An interleaved pair (0x4c): two formats at +0x28 and
      +0x34, the interop at +0x40.
"""

import os
import struct
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_xenos as xenos  # noqa: E402
from h3x_map import MapError, MapFile  # noqa: E402

TEXTURE_TYPE = bytes.fromhex("a9542662c80b42ab89c0049af33bff9c")       # bitmap_texture_interop_resource
INTERLEAVED_TYPE = bytes.fromhex("1d36b11d7c714d249edae21fa0629172")   # bitmap_texture_interleaved_interop_resource
BITMAP_DATA = 48
TYPE_NAMES = {0: "2d", 1: "3d", 2: "cube", 3: "array"}

# Tag groups that draw a bitmap at a size they take from bitmap_data (the HUD: chud_draw.cpp
# chud_bitmap_widget_compute_bitmap_info; the menus: c_gui_bitmap_widget::get_current_bounds) or that list
# bitmaps for those (skins, button keys, the HUD's and the multiplayer globals)
INTERFACE_GROUPS = {"scn3", "skn3", "grup", "bmp3", "bkey", "lst3", "mdl3", "txt3", "wgtz", "wigl", "chdt", "chgd", "mulg"}


class Texture:
    """One image of a bitmap tag."""
    __slots__ = ("tag", "tag_name", "image", "data_at", "resource", "pair_index", "control_at", "format_at",
                 "width", "height", "depth", "levels", "type", "split", "d3d_format", "primary_size", "secondary_size",
                 "interface", "structure", "users", "record", "sprite", "to_display", "fade")

    def describe(self):
        return (f"{self.width}x{self.height}" + (f"x{self.depth}" if self.type in (1, 3) else "") +
                f" {TYPE_NAMES.get(self.type, self.type)} {xenos.FORMAT_NAMES.get(xenos.texture_format(self.d3d_format), '?')}"
                f" {self.levels} levels")


def fixup_information(m):
    size, _, _, address, _ = struct.unpack_from(">iIIII", m.tags, m.zone + 0x13C)
    return m.at(address, size), size


def tag_references(m):
    """Every tag's direct references, by the tag layouts of port/data/cache_swap_tables.inc (h3refs.py's walker)."""
    import h3refs
    from h3tags import Map
    tables = os.path.join(os.environ.get("H3X_PORT_DATA") or os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "data")), "cache_swap_tables.inc")
    ops, structs, names, groups = h3refs.load_tables(tables)

    class View:   # what the walker needs of a map
        pass
    view = View()
    view.t = bytes(m.tags)
    view.base = m.base

    def at(va, size):
        o = va - m.base
        return None if va == 0 or o < 0 or o + size > len(view.t) else o
    view.at = at
    o = m.at(m.tags_header_va, 0x28)
    count, instances = struct.unpack_from(">iI", m.tags, o + 8)
    io = m.at(instances, count * 8)
    salts = [(i, struct.unpack_from(">H", m.tags, io + i * 8 + 2)[0]) for i in range(count)]
    walker = h3refs.Walker(view, ops, structs, names, groups, salts)
    edges = {}
    for index, group in m.tag_groups.items():
        root = groups.get(group)
        if root is None:
            continue
        off = at(m.tag_addresses[index], structs[root][0])
        if off is None:
            continue
        out = set()
        walker.walk(root, off, lambda top, target, element, sub, out=out: out.add(target))
        out.discard(index)
        edges[index] = out
    return edges


def largest_sprites(m, g, widths_heights):
    """image -> (width, height) in texels of the largest sprite the bitmap's sequences cut from that image (the
    HUD's sprite sheets: one image, a sequence a reticle or a weapon). bitmap_group +0x54 sequences (64 bytes: +0x34
    the sprites block), a sprite 32 bytes: +0x00 its image (short), +0x08 its bounds x0, x1, y0, y1 (floats, a
    fraction of the image)."""
    largest = {}
    sequences = m.block(g + 0x54, 64)
    for s in range(sequences.count):
        sprites = m.block(sequences.offset(s) + 0x34, 32)
        for k in range(sprites.count):
            o = sprites.offset(k)
            image = struct.unpack_from(">h", m.tags, o)[0]
            if not 0 <= image < len(widths_heights):
                continue
            x0, x1, y0, y1 = struct.unpack_from(">4f", m.tags, o + 8)
            width, height = widths_heights[image]
            w = max(1, int(round(abs(x1 - x0) * width)))
            h = max(1, int(round(abs(y1 - y0) * height)))
            if w > width or h > height:
                continue
            if image not in largest or w * h > largest[image][0] * largest[image][1]:
                largest[image] = (w, h)
    return largest


def collect(m, with_users=True):
    """Every texture of the map that has a resource."""
    info_at, info_size = fixup_information(m)
    type_ids = [m.resource_type(i)["identifier"] for i in range(m.types.count)]
    out = []
    for tag, group in sorted(m.tag_groups.items()):
        if group != "bitm":
            continue
        g = m.at(m.tag_addresses[tag], 0xA4)
        bitmaps = m.block(g + 0x60, BITMAP_DATA)
        plain = m.block(g + 0x8C, 8)
        interleaved = m.block(g + 0x98, 8)
        sprites = largest_sprites(m, g, [struct.unpack_from(">hh", m.tags, bitmaps.offset(i) + 4)
                                         for i in range(bitmaps.count)])
        for image in range(bitmaps.count):
            b = bitmaps.offset(image)
            runtime_flags = m.tags[b + 9]
            texture = Texture()
            texture.tag, texture.tag_name, texture.image, texture.data_at = tag, m.tag_names.get(tag, f"tag {tag}"), image, b
            if runtime_flags & 0x40:
                pair, texture.pair_index = struct.unpack_from(">bb", m.tags, b + 0x16)
                if not 0 <= pair < interleaved.count:
                    continue
                handle = m.u32(interleaved.offset(pair))
            else:
                texture.pair_index = None
                if image >= plain.count:
                    continue
                handle = m.u32(plain.offset(image))
            if handle == 0xFFFFFFFF:
                continue
            index = handle & 0xFFFF
            if index >= m.resources.count:
                continue
            record = m.resource(index)
            if not record["valid"] or record["salt"] != (handle >> 16) - (0x10000 if handle >> 31 else 0):
                continue
            kind = type_ids[record["type"]]
            if kind not in (TEXTURE_TYPE, INTERLEAVED_TYPE) or (kind == INTERLEAVED_TYPE) != (texture.pair_index is not None):
                raise MapError(f"{texture.tag_name} image {image}: its resource is not of the kind its bitmap says")
            texture.resource, texture.record = index, record
            texture.control_at = info_at + record["control_offset"]
            texture.format_at = texture.control_at + 0x28 + (texture.pair_index or 0) * 12
            (texture.width, texture.height, texture.depth, texture.levels, texture.type, texture.split,
             texture.d3d_format) = struct.unpack_from(">hhbbbBI", m.tags, texture.format_at)
            texture.primary_size = m.s32(texture.control_at)
            texture.secondary_size = m.s32(texture.control_at + 0x14)
            texture.interface = texture.structure = False
            texture.to_display = False     # (h3x_display.py: a linear colour texture taken to the display's terms)
            texture.fade = False     # (h3x_display.py: --fade-mips)
            texture.users = ()
            # (the largest sprite cut from this image, as a fraction of the texture's own sides: the bitmap_data's
            # size and the resource's need not be the same)
            texture.sprite = None
            if image in sprites:
                data_width, data_height = struct.unpack_from(">hh", m.tags, b + 4)
                if data_width > 0 and data_height > 0:
                    texture.sprite = (sprites[image][0] / data_width, sprites[image][1] / data_height)
            out.append(texture)
    if with_users:
        classify(m, out)
    return out


def classify(m, textures):
    """Marks the textures the interface draws at sizes it takes from the bitmap, and those the game samples on
    the processor (the level's shaders' maps and its lightmaps: geometry_sampling.cpp, collisions.cpp)."""
    edges = tag_references(m)
    referrers = defaultdict(set)
    for tag, targets in edges.items():
        for target in targets:
            referrers[target].add(tag)
    level_shaders = set()
    lightmap_bitmaps = set()
    for tag, group in m.tag_groups.items():
        if group in ("sbsp", "sLdT", "Lbsp"):
            for target in edges.get(tag, ()):
                target_group = m.tag_groups.get(target, "")
                if target_group.startswith("rm"):
                    level_shaders.add(target)
                elif target_group == "bitm":
                    lightmap_bitmaps.add(target)
    for texture in textures:
        users = {m.tag_groups[tag] for tag in referrers.get(texture.tag, ()) if m.tag_groups.get(tag) != "zone"}
        texture.users = tuple(sorted(users))
        texture.interface = bool(users & INTERFACE_GROUPS)
        texture.structure = texture.tag in lightmap_bitmaps or bool(referrers.get(texture.tag, set()) & level_shaders)


def layout_of(texture, width=None, height=None, levels=None):
    return xenos.Layout(texture.d3d_format, texture.type, width or texture.width, height or texture.height, texture.depth,
                        levels or texture.levels)


def pair_of(first, second):
    """The placement of an interleaved pair (its two textures, in the order of their index in the pair)."""
    return xenos.Pair([(t.d3d_format, t.type, t.width, t.height, t.depth, t.levels, t.split) for t in (first, second)])


def check(m, textures):
    """The layout code against what every single (not interleaved) texture's resource states."""
    results = Counter()
    wrong = []
    pairs = defaultdict(dict)
    for texture in textures:
        if texture.pair_index is not None:
            pairs[texture.resource][texture.pair_index] = texture
    for resource, both in sorted(pairs.items()):
        if set(both) != {0, 1}:
            results["half of a pair"] += 1
            continue
        try:
            primary, secondary = pair_of(both[0], both[1]).part_sizes()
        except ValueError as error:
            results[f"pair, no layout: {error}"] += 1
            continue
        if (primary, secondary) == (both[0].primary_size, both[0].secondary_size):
            results["pairs: sizes as the layout gives them"] += 1
        else:
            results["PAIR SIZES DIFFER"] += 1
            wrong.append((both[0], primary, secondary))
    for texture in textures:
        if texture.pair_index is not None:
            continue
        if texture.type == 1:
            results["3D (not laid out)"] += 1
            continue
        try:
            primary, secondary = layout_of(texture).part_sizes(texture.split)
        except ValueError as error:
            results[f"no layout: {error}"] += 1
            continue
        if (primary, secondary) == (texture.primary_size, texture.secondary_size):
            results["sizes as the layout gives them"] += 1
        else:
            results["SIZES DIFFER"] += 1
            wrong.append((texture, primary, secondary))
    return results, wrong


def main():
    path = sys.argv[1]
    m = MapFile(path)
    textures = collect(m)
    print(f"{os.path.basename(path)}: {len(textures)} textures with a resource, in {len({t.tag for t in textures})} bitmap tags")
    if "--check" in sys.argv:
        results, wrong = check(m, textures)
        for text, count in results.most_common():
            print(f"  {count:5d}  {text}")
        for texture, primary, secondary in wrong[:20]:
            print(f"     {texture.tag_name} [{texture.image}] {texture.describe()} split {texture.split}: stated "
                  f"{texture.primary_size:#x} + {texture.secondary_size:#x}, layout {primary:#x} + {secondary:#x}")
    if "--list" in sys.argv:
        for t in textures:
            print(f"{t.resource:5d} {t.describe():<34} split {t.split} {t.primary_size:8d} + {t.secondary_size:8d} "
                  f"{'UI ' if t.interface else ''}{'LEVEL ' if t.structure else ''}{','.join(t.users):<20} {t.tag_name} [{t.image}]")
    kinds = Counter()
    for t in textures:
        kinds[("pair" if t.pair_index is not None else TYPE_NAMES.get(t.type), "interface" if t.interface else "3D",
               "level-sampled" if t.structure else "")] += 1
    print("  by kind:", dict(kinds))
    both = [t for t in textures if t.interface and t.structure]
    if both:
        print("  interface AND level-sampled:", [t.tag_name for t in both][:8])


if __name__ == "__main__":
    main()
