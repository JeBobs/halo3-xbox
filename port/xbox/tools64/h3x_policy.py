#!/usr/bin/env python3
"""What each texture of a map is used for, and the size the console's converter gives it for that.

    h3x_policy.py <map>            the classes, with counts and retail bytes
    h3x_policy.py <map> --list     a line a bitmap tag

The console draws one texture a surface (the material's base map), the interface, effects and
the sky; it never reads bump maps, environment cubes or a material's other inputs. So a bitmap
is classed by how the tags use it:

  through a material (a tag of a group 'rm..'): by the name of the parameter it is given to.
      The material's postprocess block (+0x28) names a template ('rmt2') and lists its textures
      (+0x10, 0x18 bytes each); the template's block at +0x6c gives the textures' parameter
      names as string ids, in the same order (h3mat.py).
        base            base_map and every name that starts with it
        terrain         the colour maps of a terrain material ('rmtr'): its layers' base maps
                        (base_map_m_0..3) and whatever its "diffuse map" queries name
        detail          a name with "detail" in it
        self_illum, change_color, alpha_test    names with those words
        bump            a name with "bump" in it
        blend           the texture the material's "diffuse weights" query names (postprocess
                        +0x74, first short): the terrain's blend map. The game samples it on
                        the processor to find the material under a foot or a bullet
                        (collisions.cpp collision_get_surface_material), so it stays in the
                        Xbox 360's layout, which that code reads.
        material        any other parameter (specular, environment and so on)
        environment     a cube map that only materials use
        cube            any other cube map (the level's own reflection maps, the renderer's)
  by any other tag:
        interface       a tag of the HUD or the menus (h3x_textures.INTERFACE_GROUPS)
        lightmap        the lightmap ('sLdT') bitmaps
        other           effects, decals, sky, lens flares, lights... everything else

A bitmap used in several ways gets the largest of its allowances. The allowances are a table
(DEFAULTS) that --policy class=side,... changes: a side in texels, "side" (--texture-side),
"ui" (--ui-side, an area), 0 (left as the retail map has it), or "none": no data at all (the
resource keeps its description and gets no pages, as a few textures of the retail maps are; for
what the console never reads: a 4x4 cube map still takes five 8 or 16 KB tiles in the Xbox 360's
layout, and a pair of them more).
"""

import os
import struct
import sys
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_textures  # noqa: E402

DEFAULTS = {
    "base": "side", "other": "side", "interface": "ui", "lightmap": "side", "blend": "side", "terrain": 256,
    "detail": 32, "self_illum": 32, "change_color": 32, "alpha_test": 32,
    "bump": 4, "material": 4, "environment": "none", "cube": "none",
}
NOT_MATERIALS = ("rmt2", "rmdf", "rmop")


def parameter_class(name):
    n = name.lower()
    if "bump" in n:
        return "bump"
    if n.startswith("base_map"):
        return "base"
    if "detail" in n:
        return "detail"
    for word in ("self_illum", "change_color", "alpha_test"):
        if word in n:
            return word
    # (as tools/h3x_policy.py, for the 128 MB campaign) a plasma glow's noise maps, the first drawn as its grain
    if "noise" in n and os.environ.get("H3X_GLOW_NOISE"):
        return "self_illum"
    return "material"


def material_uses(path):
    """bitmap tag index -> set of (class, parameter name) from the map's materials."""
    import h3mat
    materials = h3mat.Materials(path)
    strings = materials.strings

    # A string id is an index (16 bits), a set (8) and a length (8). The table holds the other sets' strings first,
    # then set 0's in index order (the fixed ones and the map's own alike): index + 0x75A in this build's maps.
    # The shift is found again for each map from the parameter every material has, base_map.
    raw = {}
    for tag in materials.tags.values():
        if tag[1] == "rmt2":
            o = materials.map.at(tag[3], 0x78)
            count, at = materials.block(o + 0x6C)
            raw[tag[0]] = [struct.unpack_from(">I", materials.t, at + 4 * i)[0] for i in range(count)] if at is not None else []
    ids = Counter(value for values in raw.values() for value in values)
    shift = 0x75A
    anchor = [i for i, s in enumerate(strings) if s == "base_map"]
    if anchor and ids and not any(v >> 16 == 0 and v + shift < len(strings) and strings[v + shift] == "base_map" for v in ids):
        shift = anchor[0] - ids.most_common(1)[0][0]

    def text(value):
        at = (value & 0xFFFF) + shift
        return strings[at] if (value >> 16) & 0xFF == 0 and 0 <= at < len(strings) else f"?{value:08x}"

    uses = defaultdict(set)
    for tag in materials.tags.values():
        group = tag[1]
        if not group.startswith("rm") or group in NOT_MATERIALS:
            continue
        o = materials.map.at(tag[3], 0x34)
        if o is None:
            continue
        count, at = materials.block(o + 0x28)
        if at is None:
            continue
        _, _, template = materials.reference(at)
        names = [text(value) for value in raw.get(template[0], [])] if template else []
        texture_count, textures_at = materials.block(at + 0x10)
        query = struct.unpack_from(">6h", materials.t, at + 0x74)
        for i in range(texture_count if textures_at is not None else 0):
            _, handle, bitmap = materials.reference(textures_at + i * 0x18)
            if not bitmap:
                continue
            name = names[i] if i < len(names) else f"#{i}"
            kind = parameter_class(name)
            if i == query[0]:
                kind = "blend"
            elif group == "rmtr" and (kind == "base" or i in query[1:]):
                kind = "terrain"
            uses[bitmap[0]].add((kind, name, group))
    return uses


TERRAIN_ONLY = set()     # filled by classify: the bitmap tags only terrain materials ('rmtr') use


def classify(m, textures, path=None):
    """Sets nothing on the textures; returns bitmap tag index -> the set of its classes."""
    uses = material_uses(path or m.path)
    classes = {}
    for t in textures:
        if t.tag in classes:
            continue
        found = {c for c, name, group in uses.get(t.tag, ())}
        if found and all(group == "rmtr" for c, name, group in uses[t.tag]) and \
                not {g for g in t.users if not (g.startswith("rm") and g not in NOT_MATERIALS)}:
            TERRAIN_ONLY.add(t.tag)
        groups = set(t.users)
        outside = {g for g in groups if not (g.startswith("rm") and g not in NOT_MATERIALS)}
        if t.type == 2:
            classes[t.tag] = {"environment"} if found and not outside else {"cube"}
            continue
        if outside & h3x_textures.INTERFACE_GROUPS:
            found.add("interface")
        if outside & {"sLdT", "Lbsp"}:
            found.add("lightmap")
        if outside - h3x_textures.INTERFACE_GROUPS - {"sLdT", "Lbsp"} or not (found or outside):
            found.add("other")
        classes[t.tag] = found
    return classes


def first_person_bitmaps(m, excluded_models=()):
    """The bitmap tags the first-person weapons' and arms' render models draw with: 'mode' tags
    objects\\weapons\\...\\fp_<weapon>\\fp_<weapon> and objects\\characters\\masterchief\\...\\fp\\fp -> their shaders ->
    bitmaps. excluded_models: models of weapons that are left out of the map."""
    edges = h3x_textures.tag_references(m)
    slash = chr(92)
    bitmaps = {}
    models = []
    for tag, group in m.tag_groups.items():
        name = m.tag_names.get(tag, "")
        if group != "mode" or tag in excluded_models:
            continue
        if (name.startswith("objects" + slash + "weapons" + slash) and slash + "fp_" in name) or \
                (name.startswith("objects" + slash + "characters" + slash + "masterchief" + slash) and name.endswith(slash + "fp" + slash + "fp")):
            models.append(name)
            mine = bitmaps.setdefault(name, set())
            for shader in edges.get(tag, ()):
                if m.tag_groups.get(shader, "").startswith("rm"):
                    mine.update(b for b in edges.get(shader, ()) if m.tag_groups.get(b) == "bitm")
    return bitmaps, sorted(models)


def table(options):
    """class -> allowance, from DEFAULTS and --policy."""
    out = dict(DEFAULTS)
    for item in ",".join(getattr(options, "policy", None) or []).split(","):
        if not item:
            continue
        name, _, value = item.partition("=")
        if name not in out or not value:
            raise ValueError(f"--policy {item}: the classes are {', '.join(sorted(out))}")
        out[name] = value if value in ("side", "ui", "none") else int(value)
    return out


def allowance(classes, sizes, options):
    """The class that lets the texture be largest: (class, limit, by area). limit None: left as it is."""
    best = None
    if all(sizes[name] == "none" for name in classes):
        return sorted(classes)[0], "none", False
    for name in sorted(classes):
        value = sizes[name]
        if value == "none":
            continue
        by_area = value == "ui"
        limit = options.texture_side if value == "side" else options.ui_side if value == "ui" else value
        if limit == 0:
            return ("blend" if "blend" in classes else name), None, False
        rank = limit * (1.5 if by_area else 1)
        if best is None or rank > best[0]:
            best = (rank, name, limit, by_area)
    # (h3_blendclass.py) a terrain's blend map is read on the processor in the Xbox 360's layout, and only the class
    # "blend" keeps that layout: a bitmap that is also used another way (Guardian's gray_50_percent, its ground's blend
    # map and its layers' placeholder base maps) stays "blend", at the largest size any of its uses allows
    if "blend" in classes:
        return "blend", best[2], best[3]
    return best[1], best[2], best[3]


# ---- (look64, 2026-12-03) whose alpha the console reads, and the maps it draws as a material's first ----

_DETAILS = {}


def material_details(path):
    """bitmap tag index -> [(group, parameter, blend mode, flags, material tag name, the material has a base map,
    the texture's index in the material)]: every use by a material's postprocess block. Blend mode and flags at
    +0x68 of the postprocess block, as render_mesh.cpp reads them (alpha_blend_mode; flags & 2 the alpha test)."""
    if path in _DETAILS:
        return _DETAILS[path]
    import h3mat
    materials = h3mat.Materials(path)
    strings = materials.strings
    raw = {}
    for tag in materials.tags.values():
        if tag[1] == "rmt2":
            o = materials.map.at(tag[3], 0x78)
            count, at = materials.block(o + 0x6C)
            raw[tag[0]] = [struct.unpack_from(">I", materials.t, at + 4 * i)[0] for i in range(count)] if at is not None else []
    ids = Counter(value for values in raw.values() for value in values)
    shift = 0x75A
    anchor = [i for i, s in enumerate(strings) if s == "base_map"]
    if anchor and ids and not any(v >> 16 == 0 and v + shift < len(strings) and strings[v + shift] == "base_map" for v in ids):
        shift = anchor[0] - ids.most_common(1)[0][0]

    def text(value):
        at = (value & 0xFFFF) + shift
        return strings[at] if (value >> 16) & 0xFF == 0 and 0 <= at < len(strings) else f"?{value:08x}"

    out = defaultdict(list)
    for tag in materials.tags.values():
        group = tag[1]
        if not group.startswith("rm") or group in NOT_MATERIALS:
            continue
        o = materials.map.at(tag[3], 0x34)
        if o is None:
            continue
        count, at = materials.block(o + 0x28)
        if at is None:
            continue
        _, _, template = materials.reference(at)
        names = [text(value) for value in raw.get(template[0], [])] if template else []
        texture_count, textures_at = materials.block(at + 0x10)
        blend, flags = struct.unpack_from(">ii", materials.t, at + 0x68)
        # (build 89) the render method's option 3, specular mask: 1 = from the base map's alpha (build 85's sheen)
        option_count, options_at = materials.block(o + 0x10)
        masked = (group == "rmsh" and options_at is not None and option_count > 3 and
                  struct.unpack_from(">h", materials.t, options_at + 6)[0] == 1)
        found = []
        for i in range(texture_count if textures_at is not None else 0):
            _, handle, bitmap = materials.reference(textures_at + i * 0x18)
            found.append((i, names[i] if i < len(names) else f"#{i}", bitmap))
        has_base = any(bitmap and name.lower().startswith("base_map") for i, name, bitmap in found)
        for i, name, bitmap in found:
            if bitmap:
                out[bitmap[0]].append((group, name, blend, flags, tag[2], has_base, i))
                if masked and name.lower().startswith("base_map"):
                    _MASKED.setdefault(path, set()).add(bitmap[0])
    _DETAILS[path] = out
    return out


# (build 89) path -> the bitmap tags whose alpha a common shader's sheen reads as its specular mask
_MASKED = {}


def alpha_unused(path, users):
    """The bitmap tags whose alpha the console's renderer never reads: every use is the base map of a common shader
    ('rmsh') that is opaque (blend mode 0), without the alpha test (flags & 2) and not a sky's, and no tag but
    materials names the bitmap (users: bitmap tag index -> the groups of the tags that name it). The renderer reads
    a base map's alpha to cut out (the alpha test), to blend, and on the sky's layers; a glow's weight is the alpha
    of a material's first map when it has no base map (render_mesh.cpp, port/xbox/render/xr_game.c); the frame keeps
    no alpha of its own."""
    slash = chr(92)
    out = set()
    for tag, uses in material_details(path).items():
        groups = users.get(tag)
        if not uses or groups is None or any(not (g.startswith("rm") and g not in NOT_MATERIALS) for g in groups):
            continue
        if tag in _MASKED.get(path, ()):
            continue   # (build 89) the sheen's specular mask: its alpha is read
        if all(group == "rmsh" and name.lower().startswith("base_map") and blend == 0 and not flags & 2 and
               slash + "sky" + slash not in (material or "").lower() for group, name, blend, flags, material, _, _ in uses):
            out.add(tag)
    return out


def alpha_masked(path, users):
    """(build 89) The bitmap tags whose alpha only the sheen's specular mask reads: they would be alpha_unused but
    for a common shader that takes its specular mask from the base map's alpha (_MASKED)."""
    material_details(path)
    masked = _MASKED.get(path, set())
    if not masked:
        return set()
    saved = _MASKED.pop(path)
    try:
        free = alpha_unused(path, users)
    finally:
        _MASKED[path] = saved
    return free & masked


def first_maps(path):
    """The bitmap tags drawn as the first map of a material that has no base map: the glows, screens and meters that
    render_mesh.cpp port_xbox_shader_options draws from a constant-albedo material's texture 0 (the assault rifle's
    display, the sniper rifle's scope screen, the carbine's and plasma weapons' meters)."""
    return {tag for tag, uses in material_details(path).items()
            if any(index == 0 and not has_base for _, _, _, _, _, has_base, index in uses)}


def main():
    from h3x_map import MapFile
    path = sys.argv[1]
    m = MapFile(path)
    textures = h3x_textures.collect(m)
    classes = classify(m, textures, path)
    counts = Counter()
    sizes = Counter()
    seen = set()
    for t in textures:
        key = "+".join(sorted(classes[t.tag]))
        if t.resource not in seen:
            seen.add(t.resource)
            counts[key] += 1
            sizes[key] += t.primary_size + t.secondary_size
    print(f"{os.path.basename(path)}: {len(seen)} texture resources")
    for key, n in sorted(counts.items(), key=lambda e: -sizes[e[0]]):
        print(f"  {n:5d}  {sizes[key] / 1048576:8.2f} MB  {key}")
    if "--list" in sys.argv:
        for t in textures:
            print(f"{'+'.join(sorted(classes[t.tag])):<28} {t.describe():<30} {t.tag_name} [{t.image}]")


if __name__ == "__main__":
    main()
