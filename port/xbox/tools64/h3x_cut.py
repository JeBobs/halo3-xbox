#!/usr/bin/env python3
"""Stage 2a of h3x_resources.py: textures cut down inside the map, still in the Xbox 360's layout.

A texture whose larger side is over the limit gets, as its new level 0, its own first level that
fits: the blocks of the levels that stay are copied, one by one, from where the Xbox 360 layout
of the retail texture has them to where the layout of the smaller texture wants them
(h3x_xenos.py), so no texel is decoded or changed. A texture that has no level small enough is
decoded, halved with a box filter and encoded again in its format (h3x_pixels.py), as one level.
The two textures of an interleaved pair are cut down each by its own size and laid out as a pair
again.

What is rewritten for a texture that changes (H3X_RESOURCES.md has the readers of each field):

  - the resource's control data (s_render_texture_descriptor): primary size, secondary size 0,
    width, height, level count, "split" 0: all levels are in the primary part;
  - the bitmap tag's bitmap_data: mipmap_count, and width and height unless the interface draws
    the bitmap (the HUD and the menus size what they draw from those two);
  - the resource record: one part (flags 1, the two fix-ups of a retail texture that has no
    secondary part), and the segment: no secondary page;
  - the data: a new primary part; the secondary part is gone.

A texture that already fits is left exactly as the retail map has it (its optional top level
too). Volume textures and anything this cannot lay out are left whole and listed.
"""

import copy
import fnmatch
import struct
from collections import Counter, defaultdict

import h3x_native
import h3x_pixels as pixels
import h3x_policy
import h3x_textures
import h3x_xenos as xenos
from h3x_map import MapError

_offsets_cache = {}


def level_offsets(layout, level):
    """Byte offsets of a level's blocks, in row order, from the start of one of its layers."""
    l = layout.levels[level]
    key = (layout.tiled, l.pitch_blocks, layout.bytes_log2, l.x, l.y, l.blocks_x, l.blocks_y)
    offsets = _offsets_cache.get(key)
    if offsets is None:
        if layout.tiled:
            offsets = [xenos.tiled_offset_2d(l.x + x, l.y + y, l.pitch_blocks, layout.bytes_log2)
                       for y in range(l.blocks_y) for x in range(l.blocks_x)]
        else:
            offsets = [(l.y + y) * l.row_pitch + ((l.x + x) << layout.bytes_log2)
                       for y in range(l.blocks_y) for x in range(l.blocks_x)]
        if len(_offsets_cache) > 4096:
            _offsets_cache.clear()
        _offsets_cache[key] = offsets
    return offsets


def read_level(layout, level, layer, data, address):
    """The blocks of one layer of a level, in row order, as they are stored. address: where the level's
    address (base for level 0, mip for the others) is in data."""
    l = layout.levels[level]
    start = address + l.offset + layer * l.slice_stride
    n = layout.bytes
    offsets = level_offsets(layout, level)
    if start + max(offsets) + n > len(data):
        raise MapError("a texture's data is shorter than its layout")
    return b"".join([data[start + o:start + o + n] for o in offsets])


def write_level(layout, level, layer, out, address, blocks):
    l = layout.levels[level]
    start = address + l.offset + layer * l.slice_stride
    n = layout.bytes
    for i, o in enumerate(level_offsets(layout, level)):
        out[start + o:start + o + n] = blocks[i * n:i * n + n]


class Shape:
    """What becomes of one texture of a resource."""
    __slots__ = ("texture", "drop", "width", "height", "levels", "method", "halvings", "cls", "word", "native", "filtered",
                 "power2", "dxt1", "sharper", "levels_in_blue")

    def __init__(self, texture):
        self.texture = texture
        self.drop, self.width, self.height, self.levels = 0, texture.width, texture.height, texture.levels
        self.method, self.halvings = None, 0
        self.cls, self.word, self.native = "", texture.d3d_format, None
        self.filtered = False       # made from level 0 by the box filter alone, not from the retail texture's own levels
        self.power2 = False         # --npot power2: resampled to sides that are powers of two (h3x_native.build_power2)
        self.levels_in_blue = False # the HUD's ammunition: its blue kept to the last bit (h3x_native.build)
        self.sharper = 0.0          # --sharper: how much, where the texture is made smaller (h3x_native.sharper_levels)
        self.dxt1 = None            # (look64) --dxt1: "unused" or "opaque" (h3x_native.settle_dxt1)


class Cut:
    """What becomes of one texture resource. shapes: one for a lone texture, two for a pair (in the pair's order).
    method: None (untouched), "copy" or "resample" (if any of its textures is resampled)."""
    __slots__ = ("resource", "textures", "kind", "shapes", "method", "old_primary", "old_secondary", "new_primary",
                 "reason", "error", "pair", "cls", "authored", "uncounted")

    @property
    def texture(self):
        return self.textures[0]


def side_limit(texture, options, classes, sizes):
    """(class, limit, by area): the size the texture may have. An interface bitmap may have as many texels as a
    square of its limit. limit None: left as the retail map has it."""
    for pattern, side in options.side:
        if fnmatch.fnmatchcase(texture.tag_name.lower(), pattern.lower()):
            return "--side", side, False
    if classes is None:
        return ("interface", options.ui_side, True) if texture.interface else ("other", options.texture_side, False)
    return h3x_policy.allowance(classes[texture.tag], sizes, options)


def npot_mode(options):
    """--npot: what becomes of a 3D surface's texture whose sides are not powers of two: "power2" (the default, also
    for a caller whose options have no such setting), "power2-down" or "rows"."""
    return getattr(options, "npot", None) or "power2"


FIRST_PERSON_ORDER = ("fp", "fp_assault_rifle", "fp_battle_rifle", "fp_magnum", "fp_sniper_rifle", "fp_shotgun",
                      "fp_rocket_launcher", "fp_smg")


def first_person(m, textures, options, classes, sizes):
    """The bitmap tags that get --fp-side: those of the first-person arms and weapons, the arms and the weapons that
    fill most of the screen first, as long as what they add stays within --fp-budget. Returns the tags and a line
    for each model: (name, textures enlarged, bytes added by the estimate)."""
    by_model, _ = h3x_policy.first_person_bitmaps(m, getattr(options, "fp_excluded_models", ()))
    by_tag = defaultdict(list)
    for t in textures:
        by_tag[t.tag].append(t)
    r4 = lambda n: (n + 4095) & ~4095   # noqa: E731
    last = lambda name: name.split(chr(92))[-1]   # noqa: E731
    order = sorted(by_model, key=lambda name: (FIRST_PERSON_ORDER.index(last(name)) if last(name) in FIRST_PERSON_ORDER
                                               else len(FIRST_PERSON_ORDER), name))
    chosen, lines = set(), []
    budget = int(options.fp_budget * 1048576)
    spent = 0
    for name in order:
        added = count = 0
        tags = set()
        for tag in sorted(by_model[name] - chosen):
            for t in by_tag.get(tag, ()):
                cls, limit, by_area = side_limit(t, options, classes, sizes)
                if t.pair_index is not None or t.type != 0 or cls not in ("base", "self_illum", "other", "change_color") or \
                        not isinstance(limit, int) or by_area or limit >= options.fp_side:
                    continue
                def at(side):
                    drop = 0
                    while max(t.width >> drop, t.height >> drop) > side and min(t.width >> (drop + 1), t.height >> (drop + 1)) >= 1:
                        drop += 1
                    if npot_mode(options) != "rows" and not (
                            h3x_native.power_of_two(t.width >> drop) and h3x_native.power_of_two(t.height >> drop)):
                        within = side if npot_mode(options) == "power2" else max(t.width >> drop, t.height >> drop)
                        return h3x_native.size_of(t.d3d_format, *h3x_native.power2_size(t.width, t.height, within))
                    return h3x_native.size_of(t.d3d_format, t.width >> drop, t.height >> drop)
                small, large = at(limit), at(options.fp_side)
                if small is None or large is None or large <= small:
                    continue
                added += r4(large) - r4(small)
                count += 1
                tags.add(tag)
        if spent + added > budget:
            lines.append((last(name), 0, added))
            continue
        spent += added
        chosen |= tags
        lines.append((last(name), count, added))
    # (every first-person model's bitmaps, chosen or not: --fp-floor)
    options.first_person_all = set().union(*by_model.values()) if by_model else set()
    return chosen, lines


def allowances(textures, options, classes, sizes):
    """id(texture) -> (class, limit, by area), and the bitmap_data records that keep their authored size.
    The map's bitmap tags share bitmap_data records when their images are described alike (the map's builder stores
    equal blocks once). When the textures of a record are allowed different sizes, the record keeps the retail
    width and height (nothing the console runs reads them for a texture in its own layout; the interface's bitmaps
    keep theirs anyway). Only if one of them is a texture the game reads on the processor (a terrain blend map, in
    the Xbox 360's layout, whose bitmap_data must agree with it) do all get the largest size any of them is allowed;
    each keeps its own class (a blend map must stay a blend map: its class is what keeps it in the Xbox 360's
    layout). A texture that gets no data takes no part in this: nothing reads its bitmap_data."""
    allow = {}
    shared = defaultdict(list)
    first_person = getattr(options, "first_person_bitmaps", ())
    grain = getattr(options, "terrain_grain", None) or ()
    undrawn = getattr(options, "terrain_undrawn", None) or ()
    for t in textures:
        cls, limit, by_area = side_limit(t, options, classes, sizes)
        # a terrain material is drawn as one of its maps (its grain, A) times a baked colour texture (h3x_terrain.py):
        # a map that is A of some material gets the terrain's size, whatever it is elsewhere; the materials' other
        # base maps are drawn by nothing: no data, or what their other uses allow if something that is no terrain
        # material uses them too. A blend map is read on the processor and stays as it is.
        if classes is not None and cls != "--side" and "blend" not in classes[t.tag]:
            if t.tag in grain:
                cls, limit, by_area = h3x_policy.allowance(classes[t.tag] | {"terrain"}, sizes, options)
            elif t.tag in undrawn:
                if t.tag in h3x_policy.TERRAIN_ONLY:
                    cls, limit, by_area = "terrain undrawn", "none", False
                else:
                    cls, limit, by_area = h3x_policy.allowance((classes[t.tag] - {"terrain"}) or {"other"}, sizes, options)
        # a map only baked albedos read (tools/h3x_albedo.py): drawn by nothing any more
        if classes is not None and cls != "--side" and "blend" not in classes[t.tag] and \
                t.tag in (getattr(options, "albedo_undrawn", None) or ()) and t.tag not in grain:
            cls, limit, by_area = "albedo undrawn", "none", False
        # (as tools/h3x_cut.py, for the 128 MB campaign; empty on 64 MB, --terrain-layer-side=0) the map a terrain
        # layer is drawn with by the renderer's second pass: at least the side the terrain tool settled on
        layer_maps = getattr(options, "terrain_layer_maps", None) or {}
        if classes is not None and cls != "--side" and "blend" not in classes[t.tag] and t.tag in layer_maps and \
                t.type == 0 and not by_area and (limit == "none" or (isinstance(limit, int) and limit < layer_maps[t.tag])):
            cls, limit, by_area = "terrain layer", layer_maps[t.tag], False
        # --raise GLOB=N: a larger side for the colour maps (the classes the console draws on a 3D surface: base and
        # other) of the tags that match: a family of models by its path, without giving anything to its bump,
        # specular and other maps as --side would (--side takes a tag whatever its class). The first match counts.
        if cls in ("base", "other") and isinstance(limit, int) and not by_area and t.type == 0:
            for pattern, side in getattr(options, "raise_side", None) or ():
                if fnmatch.fnmatchcase(t.tag_name.lower(), pattern.lower()):
                    limit = max(limit, side)
                    break
        # the first-person weapon and arms fill a third of the screen: their colour maps are larger
        if t.tag in first_person and cls in ("base", "self_illum", "other", "change_color") and isinstance(limit, int) \
                and not by_area and limit < options.fp_side:
            cls, limit = "first_person", options.fp_side
        # --fp-floor: the first-person colour maps of the models --fp-budget left out
        elif t.tag in getattr(options, "first_person_all", ()) and cls in ("base", "self_illum", "other", "change_color") \
                and isinstance(limit, int) and not by_area and limit < getattr(options, "fp_floor", 0):
            cls, limit = "first_person", options.fp_floor
        # (look64) --weapon-side GLOB=N: the weapons' textures the console draws, first and third person alike:
        # their colour and change colour maps and the glows, screens and meters drawn as a material's first map
        # (h3x_policy.first_maps), at N whatever their class and --fp-side give. The first match counts.
        if getattr(options, "weapon_side", None) and t.type == 0 and t.pair_index is None and isinstance(limit, int) \
                and not by_area and (cls in ("base", "other", "change_color", "first_person") or
                                     t.tag in getattr(options, "drawn_first_maps", ())):
            for pattern, side in options.weapon_side:
                if fnmatch.fnmatchcase(t.tag_name.lower(), pattern.lower()):
                    cls, limit = "weapon", side
                    break
        if t.pair_index is not None and isinstance(limit, int) and not by_area:
            limit = min(limit, options.pair_side)
        allow[id(t)] = (cls, limit, by_area)
        shared[t.data_at].append(t)

    def rank(a):
        return 1e9 if a[1] is None else -1 if a[1] == "none" else a[1] * (1.5 if a[2] else 1)
    authored = set()
    for at, group in shared.items():
        if any(x.interface for x in group):
            authored.add(at)
        live = [x for x in group if allow[id(x)][1] != "none"]
        if len(live) > 1 and len({allow[id(x)][1:] for x in live}) > 1:
            if any(allow[id(x)][0] in ("blend", "lightmap") for x in live):
                best = max((allow[id(x)] for x in live), key=rank)
                for x in live:
                    allow[id(x)] = (allow[id(x)][0],) + best[1:]
            else:
                authored.add(at)
    return allow, authored, shared


# (look64) --one-level: the shapes that keep level 0 alone, by id (shape_of marks them, build() keeps it; the
# shape is kept here too, so that its id is never reused by another shape while the conversion runs)
_ONE_LEVEL = {}


def shape_of(texture, options, lone, classes, sizes, allow):
    """How one texture is cut: a Shape, or a string saying why it cannot be."""
    shape = Shape(texture)
    t = texture
    shape.cls, limit, by_area = allow[id(t)]
    if limit is None:
        return shape
    if shape.cls == "lightmap" and options.layout == "console" and getattr(options, "lightmap_side", 0):
        return shape        # h3x_lightmap.py bakes these
    if classes is not None:
        # a 2D texture with signed channels is a normal map whatever uses it (decals' and effects' bump maps are
        # named by no material tag): the console draws none of them
        if t.type == 0 and shape.cls not in ("lightmap", "blend", "--side") and h3x_native.channels(t.d3d_format) is None \
                and pixels.supported(xenos.texture_format(t.d3d_format)):
            shape.cls, limit, by_area = h3x_policy.allowance({"bump"}, sizes, options)
        # a stand-in cube or array still takes a tile a face or a layer in the Xbox 360's layout: none at all
        if t.type != 0 and isinstance(limit, int) and limit <= 4:
            limit = "none"
    if limit == "none":
        shape.method = "none"
        return shape
    # An interface bitmap is measured by what the HUD or a menu draws of it at once: a sprite sheet (the HUD's
    # reticles, weapon pictures and ammunition counters: dozens of small sprites in one 512x512 or 512x256 image) by
    # its largest sprite, so each sprite is cut as a lone bitmap of its size would be. Measured by the whole image, a
    # sheet was cut eight times a side where a lone HUD bitmap lost two (the crosshair and the ammunition counter a
    # blur beside a sharp shield bar).
    # (the HUD's sheets only, ui\chud\: the menus' sheets of icons stay as they were, a smaller cost to the main menu,
    # which a 64 MB console holds only just)
    sprite_w, sprite_h = t.width, t.height
    hud = t.tag_name.lower().startswith("ui" + chr(92) + "chud" + chr(92))
    if by_area and getattr(t, "sprite", None) and hud:
        sprite_w = max(1, int(round(t.sprite[0] * t.width)))
        sprite_h = max(1, int(round(t.sprite[1] * t.height)))
    drop = 0
    while min(t.width >> (drop + 1), t.height >> (drop + 1)) >= 1 and (
            (sprite_w >> drop) * (sprite_h >> drop) > limit * limit if by_area else max(t.width >> drop, t.height >> drop) > limit):
        drop += 1
    # --ui-halve: interface art drawn for 1280x720 is shown at half that: once more by two, down to 32 a side (a
    # sheet's largest sprite's side). The HUD's meters and their outlines once at most: at a quarter (64 MB) the
    # ammunition had a texel a bullet, and the shield bar's outline and corners were gone
    if by_area:
        short = t.tag_name.split(chr(92))[-1].lower()
        halve = getattr(options, "ui_halve", 0)
        for _ in range(min(halve, 1) if hud and ("meter" in short or "border" in short) else halve):
            if max(sprite_w >> drop, sprite_h >> drop) > 32 and min(t.width >> (drop + 1), t.height >> (drop + 1)) >= 1:
                drop += 1
        # a meter's mask is a gradient the HUD's shaders compare against: its smaller sizes are made by the box
        # filter from level 0, never taken from a level that was compressed by itself
        shape.filtered = drop > 0 and "meter" in short
        # the ammunition's: 32 bits on the Xbox 360, because the blue is each bullet's number, 1 to 60, which the HUD
        # compares with the rounds left (chud_meter); DXT's blue goes in steps of 8. No smaller levels: the HUD draws
        # it at its size
        shape.levels_in_blue = hud and "meter" in short and t.type == 0 and \
            h3x_native.SAME.get(t.d3d_format & 63, t.d3d_format & 63) == 6
    width, height = t.width >> drop, t.height >> drop
    code = xenos.texture_format(t.d3d_format)
    # the console's own layout: a lone 2D texture it can draw, unless the game reads it on the processor
    if lone and options.layout == "console" and t.type == 0 and shape.cls not in ("blend", "lightmap") and \
            h3x_native.target(t.d3d_format, width, height) and (pixels.supported(code) or code == 32):
        # --npot: a texture of a 3D surface whose sides are not powers of two (768, 640, 384: the first-person arms,
        # vehicles, several weapons, the trees) is resampled to sides that are, and so gets what every other texture
        # has: all its levels, its blocks (DXT, not 16 bits a texel) and coordinates that repeat. power2 (the
        # default): the largest powers of two within the limit (768 at a limit of 128: 128); power2-down: within the
        # level the limit leaves (768 at 128: its level of 96, so 64); rows: as it was, one level of plain rows.
        # The interface's bitmaps (limits by area) stay rows: they are drawn texel for pixel.
        if npot_mode(options) != "rows" and not by_area and not (
                h3x_native.power_of_two(width) and h3x_native.power_of_two(height)):
            width, height = h3x_native.power2_size(t.width, t.height,
                                                   limit if npot_mode(options) == "power2" else max(width, height))
            shape.power2 = True
        shape.drop, shape.width, shape.height, shape.method = drop, width, height, "native"
        shape.levels = h3x_native.level_count(width, height)
        shape.native = ("A8L8", "decode") if shape.levels_in_blue else h3x_native.target(t.d3d_format, width, height)
        if shape.levels_in_blue:
            _ONE_LEVEL[id(shape)] = shape
            shape.levels = 1
        # (not the interface's, drawn texel for pixel and in sheets; not a gradient of a few rows, a table to look up in)
        if (drop or shape.power2) and not by_area and min(t.width, t.height) > 4:
            shape.sharper = getattr(options, "sharper", 0.0)
        # (look64) --one-level GROUP: an effect's texture (every user of one of these groups) keeps level 0
        # alone where its mipmaps take a 4 KB page of their own
        if getattr(options, "one_level", None) and shape.levels > 1 and getattr(t, "users", None) and \
                all(u.lower() in options.one_level for u in t.users) and \
                h3x_native.one_level_saves(shape.native[0], width, height):
            _ONE_LEVEL[id(shape)] = shape
            shape.levels = 1        # (the plan's shared bitmap_data records count it so)
        return shape
    if drop <= t.levels - 1:
        levels, method, halvings = t.levels - drop, "copy", 0
    else:
        if not pixels.supported(code):
            return "too few levels, and a format this tool does not encode"
        levels, method, halvings = 1, "resample", drop - (t.levels - 1)
    if options.texture_levels:
        levels = min(levels, options.texture_levels)
    if limit <= 4 and not by_area:
        levels = 1      # a stand-in for a texture the console never reads
    if lone and levels > 1 and options.tail_mips == "drop" and xenos.packed_level(width, height) == 0 and \
            (drop or levels != t.levels):
        levels = 1      # see H3X_RESOURCES.md: the port's D3D header misplaces the mips of such a texture
    if drop == 0 and levels == t.levels and not (lone and options.layout == "console" and t.secondary_size > 0):
        return shape    # fits: left as it is
    # (a texture that fits but has its top level in a second part, for the console: written again as one part, as
    # if cut down by no levels. Left as it is, the top level would be an optional page, outside "bytes necessary";
    # the console's own cache for those is the buffer it copies maps to the hard disk with, and the page cache takes
    # one only when it has room to spare: h3x_resources.py refuse_optional_parts)
    shape.drop, shape.width, shape.height, shape.levels, shape.method, shape.halvings = drop, width, height, levels, method, halvings
    return shape


def plan(m, textures, options, fixups):
    """A Cut for every texture resource, changed or not. fixups: whole_fixups()."""
    by_resource = {}
    for texture in textures:
        by_resource.setdefault(texture.resource, []).append(texture)
    classes = sizes = None
    if options.layout == "console" or options.policy:
        classes = h3x_policy.classify(m, textures)
        sizes = h3x_policy.table(options)
        if getattr(options, "fp_side", 0) > options.texture_side:
            options.first_person_bitmaps, options.first_person_models = first_person(m, textures, options, classes, sizes)
    # (look64) the maps drawn as a material's first map (--weapon-side), the bitmaps whose alpha nothing reads (--dxt1)
    if classes is not None and getattr(options, "weapon_side", None):
        options.drawn_first_maps = h3x_policy.first_maps(m.path)
    alpha_free = set()
    alpha_masked = set()
    if classes is not None and getattr(options, "dxt1", "off") == "auto":
        alpha_free = h3x_policy.alpha_unused(m.path, {t.tag: t.users for t in textures})
        alpha_masked = h3x_policy.alpha_masked(m.path, {t.tag: t.users for t in textures})
    allow, authored, shared = allowances(textures, options, classes, sizes)
    uncounted = set()
    cuts = []
    for resource, group in sorted(by_resource.items()):
        t = group[0]
        cut = Cut()
        cut.resource, cut.textures, cut.pair = resource, group, t.pair_index is not None
        cut.old_primary, cut.old_secondary = t.primary_size, t.secondary_size
        cut.shapes, cut.method, cut.new_primary, cut.reason, cut.error = [], None, None, "", 0.0
        cut.cls = allow[id(t)][0]
        cut.authored, cut.uncounted = authored, uncounted
        cut.kind = ("pair" if cut.pair else h3x_textures.TYPE_NAMES.get(t.type, str(t.type))) + \
            (" interface" if any(x.interface for x in group) else "")
        cuts.append(cut)
        segment = m.segment(t.record["segment"]) if t.record["segment"] >= 0 else None
        if segment is None or segment[0][0] < 0:
            cut.reason = "no data in the retail map"
            continue
        if any(x.type == 1 for x in group):
            cut.reason = "a volume texture"
            continue
        try:
            if cut.pair:
                if len(group) == 1 and t.record["control_size"] == 0x4C and getattr(options, "half_pairs", "keep") != "none":
                    other = _other_half(m, t)
                    group.append(other)
                    allow[id(other)] = allow[id(t)]
                group.sort(key=lambda x: x.pair_index)
                if [x.pair_index for x in group] != [0, 1] or t.record["control_size"] != 0x4C:
                    some = [shape_of(x, options, False, classes, sizes, allow) for x in group]
                    if all(isinstance(s, Shape) and s.method == "none" for s in some):
                        cut.shapes, cut.method, cut.new_primary = some, "none", 0
                    elif len(group) == 1 and getattr(options, "half_pairs", "keep") == "none":
                        # --half-pairs none: one texture of a pair alone in its resource (the pair code takes
                        # two) gets no data, as a half whose class is "none" does, instead of keeping the retail
                        # layout and its optional part (refuse_optional_parts)
                        shape = Shape(t)
                        shape.cls, shape.method = allow[id(t)][0], "none"
                        cut.shapes, cut.method, cut.new_primary = [shape], "none", 0
                        options.half_pairs_dropped = getattr(options, "half_pairs_dropped", []) + [t.tag_name]
                    else:
                        cut.reason = "a pair that is not two textures"
                    continue
                if h3x_textures.pair_of(group[0], group[1]).part_sizes() != (t.primary_size, t.secondary_size):
                    cut.reason = "a pair whose sizes are not the layout's"
                    continue
                if (t.record["flags"] & 2 or t.record["fixup_count"] != 2) and fixups[1] is None:
                    cut.reason = "a split pair, in a map without a one-part pair to take the fix-ups of"
                    continue
            else:
                if len({(x.width, x.height, x.depth, x.levels, x.type, x.split, x.d3d_format) for x in group}) != 1:
                    cut.reason = "several bitmaps of different shapes share the resource"
                    continue
                if t.record["control_size"] != 0x40:
                    cut.reason = "control data of an unknown size"
                    continue
                if h3x_textures.layout_of(t).part_sizes(t.split) != (t.primary_size, t.secondary_size):
                    cut.reason = "its sizes are not the layout's"
                    continue
                if (t.record["flags"] & 2 or t.record["fixup_count"] != 2) and fixups[0] is None:
                    cut.reason = "a split texture, in a map without a one-part texture to take the fix-ups of"
                    continue
        except ValueError as error:
            cut.reason = str(error)
            continue
        shapes = []
        if cut.pair:
            shapes = [shape_of(x, options, False, classes, sizes, allow) for x in group]
        else:
            # every bitmap that shares the resource is cut alike: by the strictest of their limits
            candidates = [shape_of(x, options, True, classes, sizes, allow) for x in group]
            strings = [c for c in candidates if isinstance(c, str)]
            first = strings[0] if strings else max(candidates, key=lambda c: c.drop)
            shapes = [first]
            # (look64) --one-level: only when every bitmap that shares the resource is an effect's
            if not strings and _ONE_LEVEL.get(id(first)) is first and \
                    any(_ONE_LEVEL.get(id(c)) is not c for c in candidates):
                del _ONE_LEVEL[id(first)]
                first.levels = h3x_native.level_count(first.width, first.height)
        problem = next((s for s in shapes if isinstance(s, str)), None)
        if problem:
            cut.reason = problem
            continue
        # a pair for the console: each texture as a lone one's, where the pair's header puts its level 0 (_native_pair)
        if cut.pair and options.layout == "console" and all(
                s.method != "none" and allow[id(s.texture)][1] is not None and s.texture.type == 0 and
                pixels.supported(xenos.texture_format(s.texture.d3d_format)) and
                h3x_native.power_of_two(s.width) and h3x_native.power_of_two(s.height) and
                h3x_native.target(s.texture.d3d_format, s.width, s.height) for s in shapes):
            for s in shapes:
                s.method, s.native = "native", h3x_native.target(s.texture.d3d_format, s.width, s.height)
                s.levels = h3x_native.level_count(s.width, s.height)
        if not any(s.method for s in shapes):
            if not (cut.pair and options.layout == "console" and t.secondary_size > 0):
                continue
            # (a pair that fits, with a second part: one part for the console, as shape_of does for a lone texture)
            for s in shapes:
                s.method = "copy"
        if all(s.method == "none" for s in shapes):
            cut.shapes, cut.method, cut.new_primary = shapes, "none", 0
            continue
        if any(s.method == "none" for s in shapes):
            cut.reason = "a pair of which only one texture is to have no data"
            continue
        cut.shapes = shapes
        cut.method = "native" if shapes[0].method == "native" else \
            "resample" if any(s.method == "resample" for s in shapes) else "copy"
        # (look64) --dxt1: which DXT5 or DXT3 texture may become DXT1 (h3x_native.settle_dxt1)
        if cut.method == "native" and not cut.pair and getattr(options, "dxt1", "off") != "off":
            shapes[0].dxt1 = "unused" if alpha_free and all(x.tag in alpha_free for x in group) else \
                "masked" if all(x.tag in alpha_free or x.tag in alpha_masked for x in group) else "opaque"
        # a texture resampled to powers of two no longer has the shape its bitmap_data states: the record keeps the
        # retail width and height (sprites, lens flares and light gels take a bitmap's proportions from them)
        if any(s.power2 for s in shapes):
            authored.update(x.data_at for x in cut.textures)
    # a record shared by textures that end with different numbers of levels (a pair's and a lone one's) keeps its
    # mipmap_count (nothing reads it)
    levels = defaultdict(set)
    for cut in cuts:
        if cut.pair and len(cut.shapes) == 2:
            for shape in cut.shapes:
                levels[shape.texture.data_at].add(shape.levels)
        else:
            for x in cut.textures:
                levels[x.data_at].add(cut.shapes[0].levels if cut.shapes and cut.method not in (None, "none") else x.levels)
    uncounted.update(at for at, counts in levels.items() if len(counts) > 1)
    return cuts


def _fill(shape, source_layout, source_of, target_layout, target_of, parts, out):
    """Writes one texture's new levels. source_of / target_of: level -> (part, address). Returns the largest mean
    error of encoding again (0 for copies)."""
    t = shape.texture

    def source_blocks(level, layer):
        part, address = source_of(level)
        if parts[part] is None:
            raise MapError(f"{t.tag_name}: level {level} is in a part the map does not have")
        return read_level(source_layout, level, layer, parts[part], address)

    if shape.method != "resample":      # copied (a texture of a pair that itself does not change is copied too)
        for level in range(shape.levels):
            _, address = target_of(level)
            for layer in range(target_layout.layers):
                write_level(target_layout, level, layer, out, address, source_blocks(level + shape.drop, layer))
        return 0.0
    fmt = xenos.texture_format(t.d3d_format)
    endian = xenos.endian(t.d3d_format)
    signs = [(t.d3d_format >> (9 + 2 * c)) & 3 for c in range(4)]
    from_level = t.levels - 1
    w, h = max(t.width >> from_level, 1), max(t.height >> from_level, 1)
    worst = 0.0
    _, address = target_of(0)
    for layer in range(target_layout.layers):
        image = pixels.decode(fmt, w, h, pixels.unswap(source_blocks(from_level, layer), endian), signs)
        for _ in range(shape.halvings):
            image = pixels.halve(image)
        if (image.width, image.height) != (shape.width, shape.height):
            raise MapError(f"{t.tag_name}: halving gave {image.width}x{image.height}, not {shape.width}x{shape.height}")
        linear = pixels.encode(fmt, image)
        again = pixels.decode(fmt, image.width, image.height, linear, signs)
        worst = max(worst, pixels.difference(image, again)[0] / float((1 << image.bits) - 1))
        write_level(target_layout, 0, layer, out, address, pixels.unswap(linear, endian))
    return worst


def _other_half(m, t):
    """The texture of a pair that no bitmap of the map names (the scorpion's icon): the pair's control data still says
    what it is, and where the other one lies depends on it."""
    other = copy.copy(t)
    other.pair_index, other.data_at, other.format_at = 1 - t.pair_index, None, t.control_at + 0x28 + (1 - t.pair_index) * 12
    (other.width, other.height, other.depth, other.levels, other.type, other.split,
     other.d3d_format) = struct.unpack_from(">hhbbbBI", m.tags, other.format_at)
    return other


def _native_pair(cut, parts):
    """The two textures of a pair in the console's layout, each from the place the pair's header names (whose second
    may be a page further on: the console reads each from there, all its levels one after another)."""
    source, made = h3x_textures.pair_of(*cut.textures), []
    for i, shape in enumerate(cut.shapes):
        t = shape.texture

        def read(level, i=i):
            part, address = source.level_source(i, level)
            if parts[part] is None:
                raise MapError(f"{t.tag_name}: level {level} is in a part the map does not have")
            return read_level(source.layouts[i], level, 0, parts[part], address)
        data, _, shape.levels, shape.word = h3x_native.build(t.d3d_format, t.width, t.height, shape.drop, t.levels, read)
        made.append(data)
    places = xenos.Pair([(s.word, 0, s.width, s.height, 1, s.levels, 0) for s in cut.shapes]).base
    first, second = sorted((address, data) for (_, address), data in zip(places, made))
    if first[0] or second[0] < len(first[1]):
        raise MapError(f"{cut.texture.tag_name}: the pair's textures do not fit their places")
    return first[1] + bytes(second[0] - len(first[1])) + second[1]


def build(cut, primary, secondary):
    """The new primary part of a resource that changes. primary, secondary: its retail parts (secondary None if
    it has none)."""
    parts = (primary, secondary)
    if cut.pair and cut.method == "native":
        out = _native_pair(cut, parts)
    elif cut.pair:
        a, b = cut.textures
        source = h3x_textures.pair_of(a, b)
        target = xenos.Pair([(s.texture.d3d_format, s.texture.type, s.width, s.height, s.texture.depth, s.levels, 0)
                             for s in cut.shapes])
        out = bytearray(target.part_sizes()[0])
        for i, shape in enumerate(cut.shapes):
            cut.error = max(cut.error, _fill(shape, source.layouts[i], lambda level, i=i: source.level_source(i, level),
                                             target.layouts[i], lambda level, i=i: target.level_source(i, level), parts, out))
    else:
        shape = cut.shapes[0]
        t = shape.texture
        source = h3x_textures.layout_of(t)
        if shape.method == "native":
            def read(level):
                part, address = source.level_source(level, t.split)
                if parts[part] is None:
                    raise MapError(f"{t.tag_name}: level {level} is in a part the map does not have")
                return read_level(source, level, 0, parts[part], address)
            if shape.power2:
                data, name, count, word = h3x_native.build_power2(t.d3d_format, t.width, t.height, t.levels, read,
                                                                  shape.width, shape.height, dxt1=shape.dxt1,
                                                                  display=getattr(t, "to_display", False), sharper=shape.sharper)
            else:
                data, name, count, word = h3x_native.build(t.d3d_format, t.width, t.height, shape.drop,
                                                           1 if shape.filtered else t.levels, read, dxt1=shape.dxt1,
                                                           display=getattr(t, "to_display", False), sharper=shape.sharper,
                                                           fade=getattr(t, "fade", False),
                                                           levels_in_blue=shape.levels_in_blue)
            shape.levels, shape.word = count, word
            if shape.native and name != shape.native[0]:     # (look64) --dxt1
                shape.native = (name, "dxt1 " + shape.dxt1)
            if _ONE_LEVEL.get(id(shape)) is shape and count > 1:     # (look64) --one-level: level 0 alone
                data = data[:h3x_native.level0_bytes(name, shape.width, shape.height)]
                shape.levels = 1
            cut.new_primary = len(data)
            return data
        target = xenos.Layout(t.d3d_format, t.type, shape.width, shape.height, t.depth, shape.levels)
        out = bytearray(target.part_sizes(False)[0])
        cut.error = _fill(shape, source, lambda level: source.level_source(level, t.split),
                          target, lambda level: target.level_source(level, False), parts, out)
    cut.new_primary = len(out)
    return bytes(out)


def whole_fixups(m, textures):
    """The fix-up lists of retail textures that have only a primary part: [(address, count) of a lone texture's
    or None, the same of a pair's]."""
    found = [None, None]
    for t in textures:
        r = t.record
        pair = t.pair_index is not None
        if found[pair] is None and r["flags"] == 1 and r["fixup_count"] == 2 and r["control_size"] == (0x4C if pair else 0x40):
            o = m.at(r["fixups"], 16)
            if struct.unpack_from(">IIII", m.tags, o) == (0x0C, 0x40000000, 0x40 if pair else 0x34, 0x20000000):
                found[pair] = (r["fixups"], 2)
    return found


def patches(m, cut, fixups):
    """(offset in the tags, bytes) for everything that describes a changed resource; the segment's too."""
    out = []
    t = cut.texture
    if cut.method == "none":
        # no pages for either part; the description stays (as the retail maps' textures without data have it)
        segment = m.segments.offset(t.record["segment"])
        return [(segment, struct.pack(">hhii", -1, -1, -1, -1))]
    out.append((t.control_at, struct.pack(">i", cut.new_primary)))
    out.append((t.control_at + 0x14, struct.pack(">i", 0)))
    for index, shape in enumerate(cut.shapes):
        at = t.control_at + 0x28 + index * 12
        out.append((at, struct.pack(">hh", shape.width, shape.height)))
        out.append((at + 5, struct.pack(">B", shape.levels)))
        out.append((at + 7, struct.pack(">B", 0)))
        if shape.word != shape.texture.d3d_format:
            out.append((at + 8, struct.pack(">I", shape.word)))
        for x in (cut.textures if not cut.pair else [shape.texture]):
            if x.data_at is None:       # (_other_half)
                continue
            if x.data_at not in cut.authored:
                out.append((x.data_at + 4, struct.pack(">hh", shape.width, shape.height)))
            if x.data_at not in cut.uncounted:
                out.append((x.data_at + 0x14, struct.pack(">b", shape.levels - 1)))
    record = m.resources.offset(cut.resource)
    if t.record["flags"] & 2 or t.record["fixup_count"] != 2:
        address, count = fixups[cut.pair]
        out.append((record + 0x1C, struct.pack(">i", -1)))                     # no fix-ups for a secondary part
        out.append((record + 0x20, struct.pack(">H", t.record["flags"] & ~2)))
        out.append((record + 0x28, struct.pack(">iI", count, address)))
    segment = m.segments.offset(t.record["segment"])
    out.append((segment + 2, struct.pack(">h", -1)))
    out.append((segment + 8, struct.pack(">i", -1)))
    return out


def _table(cuts, required, log, title, key):
    r4 = lambda n: (n + 4095) & ~4095   # noqa: E731
    mb = lambda n: f"{n / 1048576:8.2f}"   # noqa: E731
    rows = {}
    for cut in cuts:
        row = rows.setdefault(key(cut), Counter())
        row["resources"] += 1
        new_primary = cut.new_primary if cut.method else cut.old_primary
        new_secondary = 0 if cut.method else cut.old_secondary
        row["old"] += cut.old_primary + cut.old_secondary
        row["new"] += new_primary + new_secondary
        if cut.resource in required:
            row["old required"] += r4(cut.old_primary)
            row["new required"] += r4(new_primary)
        row[cut.method or ("whole" if cut.reason else "as it is")] += 1
    log("")
    log(f"{title:<18} {'count':>6} {'console':>8} {'copied':>7} {'resampled':>9} {'no data':>8} {'fit':>6} {'whole':>6} {'MB before':>10} {'after':>8} "
        f"{'required before':>16} {'after':>8}")
    total = Counter()
    for name in sorted(rows):
        row = rows[name]
        total.update(row)
        log(f"{name:<18} {row['resources']:>6} {row['native']:>8} {row['copy']:>7} {row['resample']:>9} {row['none']:>8} {row['as it is']:>6} "
            f"{row['whole']:>6} {mb(row['old']):>10} {mb(row['new'])} {mb(row['old required']):>16} {mb(row['new required'])}")
    log(f"{'all':<18} {total['resources']:>6} {total['native']:>8} {total['copy']:>7} {total['resample']:>9} {total['none']:>8} {total['as it is']:>6} "
        f"{total['whole']:>6} {mb(total['old']):>10} {mb(total['new'])} {mb(total['old required']):>16} {mb(total['new required'])}")


def summary(cuts, required, log):
    """The tables of what happened, by kind of texture and by what it is used for. required: the resources some
    zone set requires. Columns: in the console's layout, cut down by copying levels (Xbox 360 layout), resampled,
    fitting already (untouched), left whole for a reason."""
    mb = lambda n: f"{n / 1048576:8.2f}"   # noqa: E731
    _table(cuts, required, log, "texture resources", lambda cut: cut.kind)
    if any(cut.cls for cut in cuts):
        _table(cuts, required, log, "by use (policy)", lambda cut: cut.cls or "?")
    formats = Counter()
    for cut in cuts:
        if cut.method == "native":
            formats[cut.shapes[0].native[0] + (" (decoded)" if cut.shapes[0].native[1] == "decode" else
                                              " (from DXN)" if cut.shapes[0].native[1] == "dxn" else
                                              " (--dxt1, its alpha read by nothing)" if cut.shapes[0].native[1] == "dxt1 unused" else
                                              " (--dxt1, its alpha all 255)" if cut.shapes[0].native[1] == "dxt1 opaque" else "")] += 1
    # (look64) what --dxt1 saved: a DXT5 or DXT3 texture is twice its DXT1's bytes
    made = [c for c in cuts if c.method == "native" and c.shapes[0].native and str(c.shapes[0].native[1]).startswith("dxt1 ")]
    if made:
        r4 = lambda n: (n + 4095) & ~4095   # noqa: E731
        unused = sum(1 for c in made if c.shapes[0].native[1] == "dxt1 unused")
        log(f"--dxt1: {len(made)} textures DXT1 instead of DXT5 or DXT3 ({unused} whose alpha nothing reads, "
            f"{len(made) - unused} whose alpha is all 255 or only a near-white sheen mask): "
            f"{sum(r4(2 * c.new_primary) - r4(c.new_primary) for c in made) // 1024} KB less on 4 KB")
    if h3x_native.SHARPER_LOG:
        log(f"--sharper: {len(h3x_native.SHARPER_LOG)} textures made smaller from their largest level "
            "(Catmull-Rom, then sharpened)")
        h3x_native.SHARPER_LOG.clear()
    # (build 89) the base maps whose alpha only the sheen's specular mask reads (h3x_native.settle_dxt1 "masked")
    if h3x_native.MASKED_LOG:
        kept = [e for e in h3x_native.MASKED_LOG if not e[2]]
        log(f"--dxt1: {len(h3x_native.MASKED_LOG)} base maps whose alpha only the sheen reads (its specular mask): "
            f"{len(h3x_native.MASKED_LOG) - len(kept)} DXT1 (alpha {h3x_native.MASK_FLOOR} or more everywhere), "
            f"{len(kept)} keep their mask (lowest alpha median "
            f"{sorted(e[0] for e in kept)[len(kept) // 2] if kept else '-'}, mean alpha median "
            f"{round(sorted(e[1] for e in kept)[len(kept) // 2]) if kept else '-'})")
        h3x_native.MASKED_LOG.clear()
    if formats:
        log("console layout, by format: " + ", ".join(f"{name} {count}" for name, count in formats.most_common()))
    whole = Counter()
    whole_bytes = Counter()
    for cut in cuts:
        if cut.reason:
            whole[cut.reason] += 1
            whole_bytes[cut.reason] += cut.old_primary + cut.old_secondary
    for reason, count in whole.most_common():
        log(f"left whole, {reason}: {count} resources, {mb(whole_bytes[reason]).strip()} MB")
    worst = sorted((c for c in cuts if c.method == "resample"), key=lambda c: -c.error)[:3]
    if worst:
        log("resampled textures, the largest mean error of encoding again (of full scale): " +
            ", ".join(f"{c.error * 100:.2f}% {c.texture.tag_name.split(chr(92))[-1]}" for c in worst))
