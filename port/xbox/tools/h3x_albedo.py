#!/usr/bin/env python3
"""A common shader's albedo baked into one texture (for h3x_resources.py; mpvis, "missing colours").

The console draws a common shader ('rmsh') as its "diffuse map" alone (the entry the postprocess block's
query_constants[1], +0x76, names: the base map) times the light. For most albedo options the base map is the colour
and that is close. Not for "two detail overlay" (the template's first option, 6), where the Xbox 360 draws

    albedo = base * lerp(detail, detail2, base.a) * overlay * 4.59479^2        (linear light; textures gamma 2.2)
           = 4 * base * lerp(...)^(1 / 2.2) * overlay                          (as stored, gamma 2.2)

and the base map is often a mask: Snowbound's rock_icy_blend is a flat grey (148, 150, 148) whose alpha says where
the snow lies, rock_cliff_dif and Epitaph's panel_simple_dif are grey DXN maps, cov_metalplates_icy_blend the same:
the console drew those rocks and walls flat grey-white. This tool bakes the albedo into one DXT1 texture, held by a
bitmap tag the console never draws (a bump map that has no data in the converted map, as h3x_terrain.py's colour
maps are), and points the material's entries and queries at it. Three ways, by the maps' scales (the real constant
each texture entry names in its byte +0x15: scale x, y, offset x, y):

  single   the overlay's scale is the base map's times a whole number up to 4 on each axis (or the other way round):
           the albedo is periodic over one tile of the map with the coarser scale (the carrier) and is baked there,
           at up to --albedo-texels texels (65536: 256 x 256, 512 x 128 ...). A map whose scale is not such a
           multiple of the carrier's goes in as its mean colour (a detail map at 16 or 320 times: at 256 texels it
           would be noise anyway). The carrier's entry takes the bake; the "diffuse map" query names that entry.
  tint     otherwise, if the base map lies once over the surface (scale 1, 1, no offset): the overlay is left as
           it is, drawn as the diffuse map at its own scale, and the rest (base * lerp(...), the details as above)
           is baked at the base map's size into a colour map that the renderer lays over it as it does a terrain's
           (render_mesh.cpp, rmsh like rmtr: A * B * 4 * the lightmap): the "diffuse map green" query (+0x78) names
           the base map's entry, which takes the bake, its scale constant (1, 1, g, 0) (g the gain, as
           h3_tintgain.py's). Snowbound's rock_cliffs: the overlay rock_horiz 16 x 2 times over a 2048 x 256 base.
           Only on the level's lightmapped surfaces: elsewhere the overlay is drawn alone.
           Its y offset w is 4 * the overlay's mean / g: on a surface without the lightmap the renderer draws B
           alone times w (the colour without the overlay's grain).
  base, overlay  otherwise: as single, with the base map or the overlay as the carrier and the other as its
           mean: the one with the larger contrast (luminance deviation over mean at 128 texels; a base map that
           is a mask is flat). Snowbound's cov_metalplates_icy (the base map a grey mask at 0.05, the overlay at
           1): the overlay; Sandtrap's beh_metal (the base map the colour at 4, the overlay a grain at 3): the base.
           Tint is chosen over these only where both have a contrast of 0.05 or more.

"Color mask" (option 8; Narrows' elevator panels and centre blockers, the Construct's waste panels): the Xbox 360
draws

    albedo = base * detail * 4.59479 * T,  T = product over the mask's red, green, blue m of (1 - m + m * colour / neutral)

with albedo_color, albedo_color2, albedo_color3 and neutral_gray the four real constants after the mask's transform
(the "diffuse color" query names the first). The console drew the base map (often a grey DXN) times albedo_color
alone: Narrows' panels dark blue-grey where most of them are the base map's own grey. The way "mask" bakes base *
(detail * 4.59479)^(1 / 2.2) * T^(1 / 2.2) (T from the constants as the shader takes them, in linear light) at the
base map's tile into entry 0 and sets albedo_color to (1, 1, 1, 1), which the renderer multiplies by.

Only opaque materials (no alpha blending, no alpha test), whose four maps are readable (no placeholder needed: a
1x1 default_detail is read as its one texel), whose postprocess block, textures and constants no other material
shares. The material's other maps (base, details, overlay where it went into the bake) are drawn by nothing any
more: options.albedo_undrawn, the bitmap tags that only baked materials' first four entries use, get no data
(h3x_cut.allowances: "albedo undrawn").

The rest (mean_colours below), and with --albedo-bake mean (the 64 MB maps: a bake costs its texture's memory, this
nothing) all but the few whose picture is the overlay (the way "overlay"): the factor the maps left out would have put on the base map, as one colour, the mean over a tile. The
renderer multiplies the diffuse map by it, as the "diffuse color" query names it: a real constant that only maps the
console does not draw were using takes it. (Upstream's build 96 measured Sandtrap's Elephants by hand: h3x_tint.py.)
The same for the detail map of "two change color" and "four change color" (3, 4): the console's stages are full with the
change colours. Most detail maps are neutral (the Spartans' 1.00) or near it (0.93 to 1.14), but the Grunts' armour should
be 0.58 to 0.70 times as bright as its base map, the shield generators 0.67.

--albedo-bake off: as before. Pictures beside the map: <map>.albedo<N>.png (the bake).
"""

import struct
import sys

import h3x_native
import h3x_pixels as pixels
import h3x_terrain
from h3x_lightmap import write_png

NOT_MATERIALS = ("rmt2", "rmdf", "rmop")


def add_arguments(parser):
    parser.add_argument("--albedo-bake", choices=("on", "mean", "off"), default="on",
                        help="bake a common shader's 'two detail overlay' or 'color mask' albedo into one texture, and "
                             "give those that cannot be baked its mean colour (default on); mean: the colour for all "
                             "but those whose picture is not the base map (h3x_albedo.py)")
    parser.add_argument("--albedo-texels", type=int, default=65536,
                        help="the most texels a baked albedo has (default 65536: 256 x 256)")


def template_option(m, template):
    """The template's first option (albedo) from its name: shaders\\shader_templates\\_A_B_..."""
    digits = m.tag_names.get(template, "").split(chr(92))[-1].split("_")[1:]
    return int(digits[0]) if digits and digits[0].isdigit() else None


def linear(v):
    return (v / 255.0) ** 2.2


def ratio(a, b):
    """Whole numbers (kx, ky), 1 to 4, with scale a = k * scale b on both axes; None if not."""
    out = []
    for i in range(2):
        if not b[i]:
            return None
        k = a[i] / b[i]
        n = int(round(k))
        if n < 1 or n > 4 or abs(k - n) > 0.001 * max(1.0, n):
            return None
        out.append(n)
    return tuple(out)


class Source:
    """A map as the bake reads it: exactly (at k times the carrier's tile, offset as its own) or as its mean."""

    def __init__(self, reader, scale, carrier_scale, carrier_offset, texels_across):
        self.reader, self.scale = reader, scale
        k = ratio(scale, carrier_scale)
        self.exact = k is not None
        if self.exact:
            self.k = k
            # the map's coordinate at the carrier's (u, v): (u - offset_c) / scale_c * scale + offset
            self.offset = (scale[2] - k[0] * carrier_offset[0], scale[3] - k[1] * carrier_offset[1])
            self.w, self.h, planes = reader.level(reader.level_for(max(1, texels_across // max(1, max(k)))))
            self.planes = list(planes) + ([[255] * (self.w * self.h)] if len(planes) < 4 else [])
        else:
            w, h, planes = reader.level(reader.t.levels - 1)
            self.mean = [sum(p) / float(len(p)) for p in planes[:3]] + \
                [sum(planes[3]) / float(len(planes[3])) if len(planes) > 3 else 255.0]

    def at(self, u, v):
        if not self.exact:
            return self.mean
        x = int((u * self.k[0] + self.offset[0]) * self.w) % self.w
        y = int((v * self.k[1] + self.offset[1]) * self.h) % self.h
        i = y * self.w + x
        p = self.planes
        return p[0][i], p[1][i], p[2][i], p[3][i]


def bake(base, detail, detail2, overlay, width, height, with_overlay=True):
    """The albedo as stored (gamma 2.2), 0 to 255 a channel, at the carrier's texels; with_overlay False: without
    the overlay (the tint way: the renderer multiplies by it)."""
    n = width * height
    planes = [[0.0] * n for _ in range(3)]
    # (the tint way: the renderer's terrain product is 4 * A * B, so B leaves the 4 out)
    factor = 4.0 if with_overlay else 1.0
    for y in range(height):
        v = (y + 0.5) / height
        for x in range(width):
            u = (x + 0.5) / width
            b = base.at(u, v)
            d1 = detail.at(u, v)
            d2 = detail2.at(u, v)
            o = overlay.at(u, v) if with_overlay else (255.0, 255.0, 255.0, 255.0)
            a = b[3] / 255.0
            i = y * width + x
            for c in range(3):
                mix = (1.0 - a) * linear(d1[c]) + a * linear(d2[c])
                planes[c][i] = factor * b[c] * (o[c] / 255.0) * (mix ** (1.0 / 2.2))
    return planes


class White:
    """A map that is white everywhere (bake_mask's base in mean_factor: the factor alone)."""

    def at(self, u, v):
        return 255.0, 255.0, 255.0, 255.0


def bake_mask(base, detail, mask, colours, neutral, width, height):
    """'Color mask': base * (detail * 4.59479)^(1 / 2.2) * T^(1 / 2.2) as stored (gamma 2.2), T the product over the
    mask's red, green and blue of (1 - m + m * colour / neutral), the constants as the shader takes them."""
    n = width * height
    planes = [[0.0] * n for _ in range(3)]
    ratios = [[colours[k][c] / neutral[c] if neutral[c] > 0.0 else colours[k][c] for c in range(3)] for k in range(3)]
    for y in range(height):
        v = (y + 0.5) / height
        for x in range(width):
            u = (x + 0.5) / width
            b = base.at(u, v)
            d = detail.at(u, v)
            m = mask.at(u, v)
            i = y * width + x
            for c in range(3):
                tint = 1.0
                for k in range(3):
                    w = m[k] / 255.0
                    tint *= (1.0 - w) + w * ratios[k][c]
                lift = max(0.0, linear(d[c]) * 4.59479 * max(0.0, tint))
                planes[c][i] = b[c] * (lift ** (1.0 / 2.2))
    return planes


def side_for(width, height, texels):
    """The carrier's size halved until it has at most this many texels (powers of two: a full chain of levels)."""
    w = 1 << max(2, max(1, width).bit_length() - 1)
    h = 1 << max(2, max(1, height).bit_length() - 1)
    # (both halved, keeping the carrier's shape, while either can be)
    while w * h > texels and max(w, h) > 4:
        w, h = max(4, w // 2), max(4, h // 2)
    return w, h


def prepare(m, textures, parts, retail, options, log):
    """Works out and bakes every material this tool rewrites: options.albedo_plans (for make) and
    options.albedo_undrawn (for h3x_cut.allowances)."""
    options.albedo_plans, options.albedo_undrawn, options.albedo_uses = [], set(), {}
    mode = getattr(options, "albedo_bake", "off")
    if mode == "off" or options.layout != "console":
        return
    by_tag = {}
    for t in textures:
        by_tag.setdefault(t.tag, {})[t.image] = t
    by_segment = {(part.segment, part.tier): part for part in parts}
    names_of = h3x_terrain.template_names(m)
    shared = {}
    uses = {}
    for tag, group in m.tag_groups.items():
        if group.startswith("rm") and group not in NOT_MATERIALS:
            post = m.block(m.at(m.tag_addresses[tag], 0x34) + 0x28, 0x84)
            if not post.count:
                continue
            shared[post.at] = shared.get(post.at, 0) + 1
            for field in (0x10, 0x1C):
                block = m.block(post.at + field, 0x18 if field == 0x10 else 0x10)
                if block.count:
                    shared[block.at] = shared.get(block.at, 0) + 1
            entries = m.block(post.at + 0x10, 0x18)
            for i in range(entries.count):
                handle = m.u32(entries.offset(i) + 12)
                if handle != 0xFFFFFFFF:
                    uses.setdefault(handle & 0xFFFF, set()).add((tag, i))
    options.albedo_uses = uses
    texels = max(16, getattr(options, "albedo_texels", 65536))
    output = options.output[:-4] if options.output.lower().endswith(".map") else options.output

    for tag, group in sorted(m.tag_groups.items(), key=lambda e: m.tag_names.get(e[0], "")):
        if group != "rmsh":
            continue
        short = m.tag_names.get(tag, "?").split(chr(92))[-1]
        post = m.block(m.at(m.tag_addresses[tag], 0x34) + 0x28, 0x84)
        if not post.count:
            continue
        at = post.at
        template = m.u32(at + 12) & 0xFFFF
        option = template_option(m, template)
        if option not in ((6, 8) if mode == "on" else (6,)):
            continue
        entries = m.block(at + 0x10, 0x18)
        constants = m.block(at + 0x1C, 0x10)
        query = struct.unpack_from(">6h", m.tags, at + 0x74)
        blend, flags = struct.unpack_from(">ii", m.tags, at + 0x68)
        names = names_of.get(template, [])
        if blend != 0 or flags & 2:
            log(f"albedo {short}: alpha blended or alpha tested: left as it is")
            continue
        if option == 8 and (entries.count < 3 or names[:3] != ["base_map", "detail_map", "color_mask_map"] or
                            query[1] != 0):
            log(f"albedo {short}: not the three maps of 'color mask' first, or its queries are not the usual: "
                "left as it is")
            continue
        if option == 6 and (entries.count < 4 or names[:2] != ["base_map", "detail_map"] or query[1] != 0 or
                            query[2] != -1):
            log(f"albedo {short}: not the four maps of 'two detail overlay' first, or its queries are not the usual: "
                "left as it is")
            continue
        if shared.get(at, 0) > 1 or shared.get(constants.at, 0) > 1 or shared.get(entries.at, 0) > 1:
            log(f"albedo {short}: its postprocess block, textures or constants are shared with another material: "
                "left as it is")
            continue

        def texture_of(slot):
            e = entries.offset(slot)
            handle = m.u32(e + 12)
            image = struct.unpack_from(">H", m.tags, e + 0x10)[0]
            t = by_tag.get(handle & 0xFFFF, {}).get(image) if handle != 0xFFFFFFFF else None
            if t is None or t.pair_index is not None or t.type != 0 or h3x_native.channels(t.d3d_format) is None:
                return None
            if t.record["segment"] < 0 or (t.record["segment"], 0) not in by_segment:
                return None
            constant = m.tags[e + 0x15]
            scale = struct.unpack_from(">4f", m.tags, constants.offset(constant)) if constant < constants.count else (1.0, 1.0, 0.0, 0.0)
            primary = by_segment[(t.record["segment"], 0)]
            secondary = by_segment.get((t.record["segment"], 1))
            return h3x_terrain.Reader(t, (retail.part(primary), retail.part(secondary) if secondary else None)), scale, constant

        if option == 8:
            # "color mask": the base map's tile carries the bake; the four constants after the mask's transform
            maps = [texture_of(slot) for slot in range(3)]
            if any(x is None for x in maps):
                log(f"albedo {short}: a map is missing or unreadable ("
                    + ", ".join(str(slot) for slot in range(3) if maps[slot] is None) + "): left as it is")
                continue
            mask_c = maps[2][2]
            if mask_c + 4 >= constants.count or query[4] != mask_c + 1:
                log(f"albedo {short}: its colour constants are not after the mask's transform: left as it is")
                continue
            colours = [struct.unpack_from(">4f", m.tags, constants.offset(mask_c + k)) for k in (1, 2, 3)]
            neutral = struct.unpack_from(">4f", m.tags, constants.offset(mask_c + 4))
            # (the colour constant must not be another entry's transform: the console reads it as the colour only)
            if any(m.tags[entries.offset(i) + 0x15] == mask_c + 1 for i in range(entries.count)):
                log(f"albedo {short}: its colour constant is also a texture's transform: left as it is")
                continue
            # the carrier: the base map, or the mask where the base map repeats a whole number of times over it
            carrier = 2 if ratio(maps[2][1], maps[0][1]) is None and ratio(maps[0][1], maps[2][1]) is not None else 0
            c_reader, c_scale = maps[carrier][0], maps[carrier][1]
            width, height = side_for(c_reader.t.width, c_reader.t.height, texels)
            offset = (c_scale[2], c_scale[3])
            sources = [Source(reader, scale, c_scale, offset, max(width, height)) for reader, scale, _ in maps]
            planes = bake_mask(sources[0], sources[1], sources[2], colours, neutral, width, height)
            options.albedo_plans.append(dict(
                tag=tag, short=short, at=at, entries=entries, constants=constants, query=query, way="mask",
                carrier=carrier,
                base_constant=maps[0][2], color_constant=mask_c + 1, width=width, height=height, planes=planes,
                output=output, contrast=(0.0, 0.0), overlay_mean=255.0,
                colours=[tuple(round(v, 3) for v in col[:3]) for col in colours],
                maps=[(reader.t.tag_name.split(chr(92))[-1], scale, source.exact)
                      for (reader, scale, _), source in zip(maps, sources)]))
            continue
        maps = [texture_of(slot) for slot in range(4)]
        if any(x is None for x in maps):
            log(f"albedo {short}: a map is missing or unreadable ("
                + ", ".join(str(slot) for slot in range(4) if maps[slot] is None) + "): left as it is")
            continue
        (base_r, base_s, base_c), (_, _, _), (_, _, _), (over_r, over_s, over_c) = maps
        # the way: single (the overlay's tile and the base map's are whole multiples), tint, or one of the two as the
        # carrier and the other as its mean: the one with the more contrast (a base map that is a mask is flat)
        # the base map's constant becomes (1, 1, g, w) in tint: only if no entry the console may draw uses it too
        users = [i for i in range(entries.count) if m.tags[entries.offset(i) + 0x15] == base_c and i != 0]
        tintable = tuple(base_s) == (1.0, 1.0, 0.0, 0.0) and \
            all(i < len(names) and any(w in names[i] for w in ("bump", "height", "parallax")) for i in users)
        contrast = (h3x_terrain.layer_contrast(base_r, 128), h3x_terrain.layer_contrast(over_r, 128))
        if ratio(over_s, base_s) is not None:
            way, carrier = "single", 0
        elif ratio(base_s, over_s) is not None:
            way, carrier = "single", 3
        elif tintable and min(contrast) >= 0.05:
            way, carrier = "tint", 0
        elif contrast[0] > contrast[1]:
            way, carrier = "base", 0
        else:
            way, carrier = "overlay", 3
        # (mean: a colour does for the others; here the base map is a mask and the picture is the overlay: Snowbound's
        # purple plates had the mask's blots, 20 plates wide)
        if mode == "mean" and way != "overlay":
            continue
        c_reader, c_scale = maps[carrier][0], maps[carrier][1]
        width, height = side_for(c_reader.t.width, c_reader.t.height, texels)
        offset = (c_scale[2], c_scale[3])
        sources = [Source(reader, scale, c_scale, offset, max(width, height)) for reader, scale, _ in maps]
        planes = bake(sources[0], sources[1], sources[2], sources[3], width, height, with_overlay=way != "tint")
        options.albedo_plans.append(dict(
            tag=tag, short=short, at=at, entries=entries, constants=constants, query=query, way=way, carrier=carrier,
            base_constant=base_c, width=width, height=height, planes=planes, output=output, contrast=contrast,
            overlay_mean=sum(over_r.mean()) / 3.0,
            maps=[(reader.t.tag_name.split(chr(92))[-1], scale, source.exact) for (reader, scale, _), source in zip(maps, sources)]))
    settle(options)


def settle(options):
    """options.albedo_undrawn: the bitmap tags that only the planned materials' first four entries use (in tint the
    overlay, entry 3, is still drawn)."""
    planned = {}
    for plan in options.albedo_plans:
        planned[plan["tag"]] = {0, 1, 2} if plan["way"] in ("tint", "mask") else {0, 1, 2, 3}
    options.albedo_undrawn = {bitmap for bitmap, users in options.albedo_uses.items()
                              if users and all(tag in planned and slot in planned[tag] for tag, slot in users)}


def hosts(parts, cuts, taken):
    """h3x_terrain.hosts() less the tags already holding something (taken: resource indices), and only bump maps
    whose own format has no colour channels the checker would compare (DXN)."""
    return [cut for cut in h3x_terrain.hosts(parts, cuts)
            if cut.resource not in taken and h3x_native.channels(cut.texture.d3d_format) is None]


def short_of_hosts(parts, cuts, options, log):
    """As h3x_terrain.short_of_hosts, after the terrain materials have theirs."""
    plans = options.albedo_plans
    count = max(0, len(hosts(parts, cuts, ())) - len(getattr(options, "terrain_plans", ()) or ()))
    if count >= len(plans):
        return False
    for plan in plans[count:]:
        log(f"albedo {plan['short']}: no bitmap tag is free to hold its bake: left as it is")
    del plans[count:]
    settle(options)
    return True


# the maps of a common shader the console draws nothing of ("two detail overlay" and "color mask", unbaked)
UNDRAWN_ALWAYS = ("bump_detail_map", "bump_map")
UNDRAWN = {6: ("detail_map_overlay", "detail_map2", "detail_map"), 8: ("color_mask_map", "detail_map"), 3: (), 4: ()}


def mean_factor(option, base, detail, detail2, last, colours, neutral):
    """The colour (0 up, the display's terms) that stands in for the maps left out: the sum of the albedo over the
    sum of the base map. Maps as (width, height, planes); detail, detail2 and the overlay count as their means."""
    def means(image):
        return [sum(p) / float(len(p)) for p in image[2][:3]]
    d1 = means(detail)
    if option == 8:
        planes = bake_mask(White(), Flat(d1), Whole(last), colours, neutral, 64, 64)
        return [sum(p) / (255.0 * len(p)) for p in planes]
    d2, over = means(detail2), means(last)
    planes = base[2]
    alpha = planes[3] if len(planes) > 3 else [255] * len(planes[0])
    out = []
    for c in range(3):
        a, b = linear(d1[c]), linear(d2[c])
        table = [4.0 * (((255 - v) * a + v * b) / 255.0) ** (1.0 / 2.2) * over[c] / 255.0 for v in range(256)]
        weight = sum(planes[c])
        out.append(sum(p * table[int(v)] for p, v in zip(planes[c], alpha)) / weight if weight else table[128])
    return out


def detail_factor(detail):
    """What a detail map does to the albedo on the average, as display values multiply: (4.59479 * its mean) ^ (1 / 2.2)."""
    return [(4.59479 * sum(linear(v) for v in p) / len(p)) ** (1.0 / 2.2) for p in detail[2][:3]]


class Flat:
    def __init__(self, colour):
        self.colour = tuple(colour[:3]) + (255.0,)

    def at(self, u, v):
        return self.colour


class Whole:
    """An image over its own tile."""

    def __init__(self, image):
        self.w, self.h, self.planes = image

    def at(self, u, v):
        i = int(v * self.h) % self.h * self.w + int(u * self.w) % self.w
        return [p[i] for p in self.planes]


class Maps:
    """The retail maps of materials (dicts of their texture entries and those entries' names)."""

    def __init__(self, m, textures, parts, retail):
        self.m, self.retail = m, retail
        self.by_image = {(t.tag, t.image): t for t in textures}
        self.by_segment = {(part.segment, part.tier): part for part in parts}

    def texture(self, x, name):
        if name not in x["names"] or x["names"].index(name) >= x["entries"].count:
            return None
        e = x["entries"].offset(x["names"].index(name))
        return self.by_image.get((self.m.u32(e + 12) & 0xFFFF, struct.unpack_from(">H", self.m.tags, e + 0x10)[0]))

    def image(self, t):
        """(width, height, red, green, blue, alpha) of its first level of at most 64 texels a side, or None."""
        if t is None or t.pair_index is not None or t.type != 0 or h3x_native.channels(t.d3d_format) is None or \
                (t.record["segment"], 0) not in self.by_segment:
            return None
        secondary = self.by_segment.get((t.record["segment"], 1))
        reader = h3x_terrain.Reader(t, (self.retail.part(self.by_segment[(t.record["segment"], 0)]),
                                        self.retail.part(secondary) if secondary else None))
        index = 0
        while index + 1 < t.levels and max(t.width >> index, t.height >> index) > 64:
            index += 1
        return reader.level(index)


def mask_mean(option, base, detail, detail2, overlay, colour):
    """The mean alpha of a common shader's albedo, by its albedo option, from its maps' mean alphas (0 to 1) and its
    albedo colour's: the base map's times the detail maps' (the default, the change colours', two detail, color mask), or
    the detail maps' mixed by the base map's (detail blend, three detail blend, two detail overlay)."""
    # ponytail: the means' product, not the product's mean; bake the masks if a material whose maps line up shows it
    if option == 2:
        return colour
    if option in (1, 5, 6):
        return (detail + (detail2 - detail) * base) * (overlay if option == 6 else 1.0)
    return base * detail * (detail2 if option == 7 else 1.0) * (colour if option == 0 else 1.0)


SHINE_AT = 0x70     # of a material's postprocess block: 32 bits the game does not name (render_mesh.cpp reads a byte)


def shine(m, textures, parts, retail, options, log):
    """How much of its specular each common shader's mask lets through. On the Xbox 360 the mask is a texel's: the
    albedo's alpha (the base map's times the detail map's ...) or a texture of its own. The console has the base map's
    alpha, where its texture kept it (--dxt1, H3X_MASK_FLOOR), and nothing else: the Arbiter's armour, 0.16 * 0.47,
    shone as if it were 1. The rest goes in as its mean, 1 to 255 in all four bytes of SHINE_AT (no byte order), 0 where
    there is no more to say. Returns what gives the patches once the cuts are made: the retail parts are read here."""
    maps, names_of, constants_of = Maps(m, textures, parts, retail), h3x_terrain.template_names(m), h3x_terrain.template_names(m, 0x48)
    alphas, found, unread = {}, {}, set()

    def alpha(x, name):
        t = maps.texture(x, name)
        if t is None:
            return 1.0
        key = (t.tag, t.image)
        if key not in alphas:
            image = maps.image(t)
            alphas[key] = None if image is None else sum(image[2][3]) / (255.0 * len(image[2][3]))
        if alphas[key] is None and (t.record["segment"], 0) in maps.by_segment:     # (else dropped: nothing is drawn with it)
            unread.add(t.tag_name.split(chr(92))[-1])
        return 1.0 if alphas[key] is None else alphas[key]

    for tag, group in m.tag_groups.items():
        if group != "rmsh":
            continue
        o = m.at(m.tag_addresses[tag], 0x34)
        given, post = m.block(o + 0x10, 2), m.block(o + 0x28, 0x84)
        if given.count < 5 or not post.count:
            continue
        option, _, _, mask, model = (m.s16(given.offset(i)) for i in range(5))
        if mask not in (1, 2, 3) or model not in (1, 2) or m.u32(post.at + SHINE_AT):
            continue
        template = m.u32(post.at + 12) & 0xFFFF
        x = dict(names=names_of.get(template, []), entries=m.block(post.at + 0x10, 0x18))
        if mask == 1:
            constants, names = m.block(post.at + 0x1C, 0x10), constants_of.get(template, [])
            at = names.index("albedo_color") if "albedo_color" in names else constants.count
            colour = struct.unpack_from(">f", m.tags, constants.offset(at) + 12)[0] if at < constants.count else 1.0
            base, texture = alpha(x, "base_map"), None if tag in getattr(options, "albedo_baked", ()) else maps.texture(x, "base_map")
            mean = mask_mean(option, base, alpha(x, "detail_map"), alpha(x, "detail_map2"), alpha(x, "detail_map_overlay"), colour)
            found[post.at] = (mean, base, texture and (texture.tag, texture.image))
        else:
            found[post.at] = (alpha(x, "specular_mask_texture"), 1.0, None)

    def patches(cuts):
        opaque = {(t.tag, t.image) for cut in cuts if cut.shapes and cut.shapes[0].native
                  and str(cut.shapes[0].native[0]).startswith("DXT1") for t in cut.textures}
        out, lost = [], 0
        for at, (mean, base, texture) in sorted(found.items()):
            kept = texture is not None and texture not in opaque
            lost += not kept
            share = mean / max(base, 1.0 / 255.0) if kept else mean
            byte = max(1, min(255, int(share * 255.0 + 0.5)))
            if byte < 255:
                out.append((at + SHINE_AT, bytes([byte] * 4)))
        means = sorted(mean for mean, _, _ in found.values())
        if means:
            log(f"shine: {len(found)} materials with a specular mask, it lets {means[len(means) // 2] * 100:.0f}% through (the median); "
                f"{lost} have none on the console, {len(out)} take what is missing as its mean"
                + (f"; not read (taken as 1): {', '.join(sorted(unread))}" if unread else ""))
        return out
    return patches


def water_colours(m, textures, parts, retail, log):
    """The patches that give each water material ('rmw ') that takes its colour from a painting (watercolor_texture,
    which the console does not keep) the painting's mean colour, in linear light, times its watercolor_coefficient: in
    that constant, its fourth number 0 (retail: all four alike) to say so (render_water.cpp)."""
    maps, names_of, constants_of = Maps(m, textures, parts, retail), h3x_terrain.template_names(m), h3x_terrain.template_names(m, 0x48)
    out, done = [], []
    for tag, group in sorted(m.tag_groups.items()):
        if group != "rmw ":
            continue
        post = m.block(m.at(m.tag_addresses[tag], 0x34) + 0x28, 0x84)
        template = m.u32(post.at + 12) & 0xFFFF if post.count else None
        constants, names = m.block(post.at + 0x1C, 0x10) if post.count else None, constants_of.get(template, [])
        if "watercolor_coefficient" not in names or names.index("watercolor_coefficient") >= constants.count:
            continue
        t = maps.texture(dict(names=names_of.get(template, []), entries=m.block(post.at + 0x10, 0x18)), "watercolor_texture")
        image, short = maps.image(t), m.tag_names.get(tag, "?").split(chr(92))[-1]
        if image is None:
            done.append(f"{short} (its painting cannot be read)")
            continue
        power = 1.0 if m.tags[t.data_at + 0x15] == 3 and not getattr(t, "to_display", False) else 2.2   # (3: linear as it is)
        at = constants.offset(names.index("watercolor_coefficient"))
        scale = struct.unpack_from(">f", m.tags, at)[0]
        mean = [scale * sum((v / 255.0) ** power for v in plane) / len(plane) for plane in image[2][:3]]
        out.append((at, struct.pack(">4f", *mean, 0.0)))
        done.append(f"{short} ({', '.join(f'{v:.3f}' for v in mean)})")
    if done:
        log(f"water: {len(done)} materials take their painting's mean colour: " + ", ".join(done))
    return out


def gels(m, textures, parts, retail, log):
    """The patches that give each light that shines through a picture (its gel: leaves, a flashlight's spot) what the console, which
    has no gels, can do of it (render_objects.cpp): how wide its light lies about the middle, against an even one, 1 to 255, and its
    mean colour there, in linear light, as 0xWWRRGGBB in the unused name length of its reference."""
    maps, out, done = Maps(m, textures, parts, retail), [], []
    first = {t.tag: t for t in textures if t.image == 0}
    for tag, group in sorted(m.tag_groups.items()):
        if group != "ligh" or tag not in m.tag_addresses:
            continue
        at = m.at(m.tag_addresses[tag], 0x70) + 0x60
        texture = first.get(m.u32(at + 12) & 0xFFFF)
        image = maps.image(texture) if texture is not None and m.u32(at + 4) == m.u32(at + 8) == 0 else None
        if image is None:
            continue
        power = 1.0 if m.tags[texture.data_at + 0x15] == 3 else 2.2     # (3: linear as it is)
        width, height, table = image[0], image[1], [(v / 255.0) ** power for v in range(256)]
        light = [[table[v] for v in plane] for plane in image[2][:3]]
        across = [((2 * x + 1) / width - 1) ** 2 for x in range(width)]
        apart = [x + ((2 * y + 1) / height - 1) ** 2 for y in range(height) for x in across]     # (2 / 3 over an even one)
        whole = [sum(values) for values in zip(*light)]
        wide = min(1.0, (1.5 * sum(map(float.__mul__, whole, apart)) / max(sum(whole), 1e-6)) ** 0.5)
        mean = [min(1.0, sum(plane) / len(plane) / max(wide * wide, 1e-3)) for plane in light]
        out.append((at + 8, struct.pack(">4B", max(1, int(wide * 255.0 + 0.5)), *(int(v * 255.0 + 0.5) for v in mean))))
        done.append(f"{texture.tag_name.split(chr(92))[-1]} ({', '.join(f'{v:.2f}' for v in mean)}; {wide:.2f} wide)")
    if done:
        log(f"lights: {len(done)} take their gel's mean colour: " + ", ".join(sorted(set(done))))
    return out


def mean_colours(m, textures, parts, retail, baked, options, log):
    """The patches that give every "two detail overlay" and "color mask" material that was not baked (baked: tags) its
    mean colour."""
    maps = Maps(m, textures, parts, retail)
    names_of = h3x_terrain.template_names(m)
    groups = {}         # real constants' address -> [materials], each postprocess block once
    for tag, group in sorted(m.tag_groups.items()):
        if not group.startswith("rm") or group in NOT_MATERIALS:
            continue
        post = m.block(m.at(m.tag_addresses[tag], 0x34) + 0x28, 0x84)
        if not post.count:
            continue
        constants, entries = m.block(post.at + 0x1C, 0x10), m.block(post.at + 0x10, 0x18)
        sharers = groups.setdefault(constants.at, {})
        if constants.count and post.at not in sharers:
            template = m.u32(post.at + 12) & 0xFFFF
            sharers[post.at] = dict(
                tag=tag, short=m.tag_names.get(tag, "?").split(chr(92))[-1], at=post.at, constants=constants, entries=entries,
                option=template_option(m, template) if group == "rmsh" else None, names=names_of.get(template, []),
                blend=m.s32(post.at + 0x68), query=struct.unpack_from(">6h", m.tags, post.at + 0x74))

    patches, done, left = [], [], []
    for sharers in groups.values():
        sharers = list(sharers.values())
        # (not a sky's: it glows by itself, and the console paints its own: xr_game.c's sky_domes)
        wanted = [x for x in sharers if x["option"] in UNDRAWN and x["tag"] not in baked and x["blend"] == 0 and x["query"][1] == 0
                  and chr(92) + "sky" + chr(92) not in m.tag_names.get(x["tag"], "")]
        if not wanted:
            continue
        # the constants free in every material that shares them: only maps nothing draws use them, no query names them
        constants = sharers[0]["constants"]
        free = {}
        for x in sharers:
            dead = UNDRAWN_ALWAYS + (UNDRAWN[x["option"]] if x in wanted else ())
            for i in range(x["entries"].count):
                c = m.tags[x["entries"].offset(i) + 0x15]
                name = x["names"][i] if i < len(x["names"]) else "?"
                rank = dead.index(name) if name in dead else None
                free[c] = None if rank is None or free.get(c, 0) is None else max(rank, free.get(c, 0))
            colour_at, specular_at = x["query"][4:6]
            if colour_at >= 0:      # (its own colour constant, where nobody else has it)
                free[colour_at] = None if len(sharers) > 1 or colour_at in free else -1
            if specular_at >= 0:
                free[specular_at] = None
        free = [c for rank, c in sorted((rank, c) for c, rank in free.items() if rank is not None and c < constants.count)]
        given = {}
        for x in wanted:
            option, mask_c = x["option"], None
            if option in (3, 4):
                detail = maps.image(maps.texture(x, "detail_map"))
                if detail is None:
                    left.append(f"{x['short']} (cannot read its detail map)")
                    continue
                factor = detail_factor(detail)
                if max(abs(v - 1.0) for v in factor) < 0.02:
                    continue
            else:
                images = [maps.image(maps.texture(x, n)) for n in ("base_map", "detail_map", "detail_map2", "detail_map_overlay", "color_mask_map")]
                images = [images[0], images[1], images[2], images[3]] if option == 6 else [images[0], images[1], images[1], images[4]]
                colours = neutral = None
                if option == 8 and None not in images:
                    mask_c = m.tags[x["entries"].offset(x["names"].index("color_mask_map")) + 0x15]
                    if mask_c + 4 < constants.count and x["query"][4] == mask_c + 1:
                        colours = [struct.unpack_from(">4f", m.tags, constants.offset(mask_c + k)) for k in (1, 2, 3)]
                        neutral = struct.unpack_from(">4f", m.tags, constants.offset(mask_c + 4))
                if None in images or (option == 8 and colours is None):
                    missing = [n for n, i in zip(("base", "detail", "detail2", "overlay or mask"), images) if i is None]
                    left.append(f"{x['short']} (cannot read its {', '.join(missing) or 'colours'})")
                    continue
                factor = mean_factor(option, *images, colours, neutral)
            colour = tuple(round(min(2.0, v), 3) for v in factor)
            if colour not in given:
                if not free:
                    left.append(f"{x['short']} (no constant is free)")
                    continue
                given[colour] = free.pop(0)
                patches.append((constants.offset(given[colour]), struct.pack(">4f", *colour, 1.0)))
            patches.append((x["at"] + 0x7C, struct.pack(">h", given[colour])))
            done.append(f"{x['short']} ({option}: {colour[0]:.2f} {colour[1]:.2f} {colour[2]:.2f})")
    log(f"albedo means: {len(done)} materials" + (": " + ", ".join(done) if done else "")
        + (f"; left as they are: {', '.join(left)}" if left else ""))
    return patches


def make(m, textures, parts, retail, cuts, options, log, taken=()):
    """Encodes every planned bake and rewrites its material. Returns ({host resource: (bytes, width, height, levels,
    format word, label)}, patches)."""
    plans = getattr(options, "albedo_plans", None) or []
    if getattr(options, "albedo_bake", "off") == "off" or options.layout != "console":
        return {}, []
    o = m.at(m.tags_header_va, 0x28)
    count, instances = struct.unpack_from(">iI", m.tags, o + 8)
    io = m.at(instances, count * 8)
    salts = {i: struct.unpack_from(">H", m.tags, io + i * 8 + 2)[0] for i in range(count)}
    pool = hosts(parts, cuts, set(taken))
    out, patches, baked = {}, [], set()
    for number, plan in enumerate(plans):
        if not pool:
            log(f"albedo {plan['short']}: no bitmap tag left to hold its bake: left as it is")
            continue
        host = pool.pop()
        width, height, planes = plan["width"], plan["height"], plan["planes"]
        n = width * height
        peaks = sorted(max(r, g, b) for r, g, b in zip(*planes))
        clipped = sum(1 for v in peaks if v > 255.5) / float(n)
        gain = 1
        if plan["way"] == "tint":
            for g in (4, 2):
                if sum(1 for v in peaks if v * g > 255.5) <= 0.005 * n:
                    gain = g
                    break
        stored = [[min(255, int(v * gain + 0.5)) for v in plane] for plane in planes]
        write_png(f"{plan['output']}.albedo{number}.png", width, height, bytes(v for rgb in zip(*stored) for v in rgb))
        image = pixels.Image(width, height, stored + [[255] * n])
        levels = h3x_native.level_count(width, height)
        chunks = []
        for level in range(levels):
            rows = h3x_native.encode_plain("DXT1", image.width, image.height, image.planes)
            chunks.append(h3x_native.lay_out_level("DXT1", image.width, image.height, rows, False))
            if level + 1 < levels:
                image = pixels.halve(image)
        data = b"".join(chunks)
        baked.add(plan["tag"])
        options.albedo_baked = baked
        out[host.resource] = (data, width, height, levels, h3x_native.format_word("DXT1"),
                              ("DXT1 (a material's albedo)", "bake"))
        entries, constants, at = plan["entries"], plan["constants"], plan["at"]
        options.host_lists[host.resource] = h3x_terrain.lists_of(m, entries, textures)
        e = entries.offset(plan["carrier"])
        patches.append((e + 12, struct.pack(">I", salts[host.texture.tag] << 16 | host.texture.tag)))
        patches.append((e + 0x10, struct.pack(">H", host.texture.image)))
        if plan["way"] == "tint":
            # A: the overlay (entry 3) as the diffuse map; B: the bake in entry 0, its constant 1, 1, gain, 0
            patches.append((at + 0x76, struct.pack(">hh", 3, 0)))
            # (and its y offset w = 4 * the overlay's mean / the gain: the colour the renderer gives B where it draws
            # B alone, on surfaces without the lightmap; render_mesh.cpp, h3_albedo.py)
            weight = 4.0 * plan["overlay_mean"] / 255.0 / gain
            if plan["base_constant"] < constants.count:
                patches.append((constants.offset(plan["base_constant"]),
                                struct.pack(">4f", 1.0, 1.0, float(gain) if gain > 1 else 0.0, weight)))
        elif plan["way"] == "mask":
            # the colour the renderer multiplies the diffuse map by ("diffuse color": albedo_color): one, the bake
            # holds the colours
            patches.append((constants.offset(plan["color_constant"]), struct.pack(">4f", 1.0, 1.0, 1.0, 1.0)))
            if plan["carrier"] != 0:
                patches.append((at + 0x76, struct.pack(">h", plan["carrier"])))
        elif plan["carrier"] != 0:
            patches.append((at + 0x76, struct.pack(">h", plan["carrier"])))
        means = [sum(p) / float(n) for p in planes]
        log(f"albedo {number} {plan['short']}: {plan['way']} (contrast of base {plan['contrast'][0]:.2f}, "
            f"overlay {plan['contrast'][1]:.2f}); maps "
            + ", ".join(f"{name} x{s[0]:g},{s[1]:g}{'' if exact else ' (its mean)'}" for name, s, exact in plan["maps"])
            + f"; {width}x{height} DXT1, {len(data)} bytes, held by {host.texture.tag_name}, in entry {plan['carrier']}"
            + (f", stored {gain} times brighter" if gain > 1 else "")
            + (f"; mask colours {plan['colours']}, albedo_color now 1" if plan["way"] == "mask" else "")
            + f"; mean ({means[0]:.0f}, {means[1]:.0f}, {means[2]:.0f}), {clipped * 100:.1f}% of the texels clip")
    if plans:
        log(f"albedo: {len(out)} materials baked, {sum(len(v[0]) for v in out.values())} bytes; "
            f"{len(options.albedo_undrawn)} bitmap tags only they used get no data (--albedo-bake off: none of this)")
    return out, patches + mean_colours(m, textures, parts, retail, baked, options, log)


def check():
    """mask_mean by hand: the Arbiter's armour, a constant colour's alpha alone, the blends between two detail maps; detail_factor."""
    for given, wanted in (((0, 0.16, 0.47, 1, 1, 1), 0.0752), ((2, 0.5, 0.5, 0.5, 1, 0.25), 0.25), ((7, 0.5, 0.5, 0.5, 1, 0.1), 0.125),
                          ((1, 0.25, 0.8, 0.4, 0.5, 1), 0.7), ((6, 0.25, 0.8, 0.4, 0.5, 1), 0.35), ((3, 0.5, 0.5, 1, 1, 0.1), 0.25)):
        assert abs(mask_mean(*given) - wanted) < 1e-6, (given, mask_mean(*given))
    # a detail map of the neutral grey (4.59479 is 2 ^ 2.2) leaves the colour, a black one takes it all
    assert all(abs(v - 1.0) < 0.001 for v in detail_factor((1, 1, [[127.5]] * 3))) and detail_factor((1, 1, [[0]] * 3)) == [0.0] * 3
    print("h3x_albedo: mask_mean and detail_factor right")


def main():
    """h3x_albedo.py <retail.map> <out prefix> [--albedo-texels N]: the bakes of a map as pictures, nothing written
    to any map. h3x_albedo.py --check: mask_mean's self-check."""
    if sys.argv[1:] == ["--check"]:
        return check()
    import argparse
    import os
    import h3x_hash
    import h3x_resources as res
    import h3x_textures
    from h3x_map import MapFile
    parser = argparse.ArgumentParser()
    parser.add_argument("map")
    parser.add_argument("output")
    add_arguments(parser)
    options = parser.parse_args()
    options.layout = "console"
    m = MapFile(options.map)
    salt = h3x_hash.find_salt(near=(os.path.dirname(os.path.abspath(options.map)),))
    retail = res.Retail(m, res.Sources(m, os.path.dirname(os.path.abspath(options.map)), salt))
    parts, _ = res.collect_parts(m)
    prepare(m, h3x_textures.collect(m), parts, retail, options, print)
    for number, plan in enumerate(options.albedo_plans):
        width, height, planes = plan["width"], plan["height"], plan["planes"]
        n = width * height
        stored = [[min(255, int(v + 0.5)) for v in plane] for plane in planes]
        write_png(f"{options.output}.albedo{number}.png", width, height, bytes(v for rgb in zip(*stored) for v in rgb))
        means = [sum(p) / float(n) for p in planes]
        print(f"albedo {number} {plan['short']}: {plan['way']} (carrier entry {plan['carrier']}; contrast "
              f"{plan['contrast'][0]:.2f} {plan['contrast'][1]:.2f}), {width}x{height}; maps "
              + ", ".join(f"{name} x{s[0]:g},{s[1]:g}{'' if exact else ' (mean)'}" for name, s, exact in plan["maps"])
              + f"; mean ({means[0]:.0f}, {means[1]:.0f}, {means[2]:.0f}), "
              + f"{sum(1 for r, g, b in zip(*planes) if max(r, g, b) > 255.5) * 100.0 / n:.1f}% clip")
    print(f"undrawn: {len(options.albedo_undrawn)} bitmap tags: "
          + ", ".join(sorted(m.tag_names.get(t, '?').split(chr(92))[-1] for t in options.albedo_undrawn)))


if __name__ == "__main__":
    main()
