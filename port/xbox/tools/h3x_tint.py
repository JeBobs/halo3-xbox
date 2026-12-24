"""A colour for materials whose template marks none (h3x_resources.py --material-tint; build 96, Sandtrap).

The console draws a common shader's diffuse map times the light, times the colour the template's "diffuse colour"
query names, times the material's diffuse coefficient where the albedo option has such a colour (render_mesh.cpp). An
albedo of two detail maps and an overlay (option 6: Sandtrap's Elephants) names none, so the coefficient (0.5: 0.73 in
the display's terms) was left out, and a material whose maps could not be baked (h3x_albedo.py: its constants are
shared) lost its overlay's colour too: the Elephants stood out light and green.

Here such a material gets its colour from the map: the scale constant of its detail bump map, which nothing on the
console reads, takes the colour (the display's terms) and the query names it. Materials that share the constants must
all be given the same colour, or none is changed.
"""

import fnmatch
import struct


def add_arguments(parser):
    parser.add_argument("--material-tint", action="append", default=[], metavar="GLOB=R,G,B",
                        help="(build 96) the colour, 0 to 1 in the display's terms, of common shaders whose template names no "
                             "diffuse colour (the first GLOB matching the tag's name; repeatable)")


def wanted(options, name):
    for item in getattr(options, "material_tint", None) or []:
        glob, _, value = item.rpartition("=")
        if fnmatch.fnmatchcase(name.lower(), glob.lower()):
            return tuple(float(v) for v in value.split(","))
    return None


def patches(m, options, log):
    """[(offset in the tags, bytes)]"""
    if not getattr(options, "material_tint", None):
        return []
    import h3x_terrain
    names_of = h3x_terrain.template_names(m)
    rows = []
    for tag, group in sorted(m.tag_groups.items()):
        if not group.startswith("rm") or group in ("rmt2", "rmdf", "rmop"):
            continue
        post = m.block(m.at(m.tag_addresses[tag], 0x34) + 0x28, 0x84)
        if post.count:
            rows.append((m.tag_names.get(tag, "?"), group, post.at, m.block(post.at + 0x1C, 0x10), m.block(post.at + 0x10, 0x18)))
    out, done = [], []
    for name, group, at, constants, entries in rows:
        colour = wanted(options, name)
        if colour is None or group != "rmsh":
            continue
        short = name.split(chr(92))[-1]
        if struct.unpack_from(">h", m.tags, at + 0x7C)[0] != -1:
            log(f"--material-tint {short}: its template names a diffuse colour already: left as it is")
            continue
        if sum(1 for row in rows if row[2] == at) > 1:
            log(f"--material-tint {short}: its postprocess block is shared: left as it is")
            continue
        others = [row[0] for row in rows if row[3].at == constants.at and row[2] != at]
        if any(wanted(options, other) != colour for other in others):
            log(f"--material-tint {short}: its constants are shared with " + ", ".join(others) + ": left as it is")
            continue
        names = names_of.get(m.u32(at + 12) & 0xFFFF, [])
        users = {}
        for i in range(entries.count):
            users.setdefault(m.tags[entries.offset(i) + 0x15], []).append(names[i] if i < len(names) else "?")
        free = [c for c, use in sorted(users.items()) if c < constants.count and use == ["bump_detail_map"]]
        if not free:
            log(f"--material-tint {short}: no detail bump map's constant to hold the colour ({users}): left as it is")
            continue
        out.append((constants.offset(free[0]), struct.pack(">4f", *colour, 1.0)))
        out.append((at + 0x7C, struct.pack(">h", free[0])))
        done.append(f"{short} ({colour[0]:g}, {colour[1]:g}, {colour[2]:g}) in constant {free[0]}")
    log("--material-tint: " + ("; ".join(done) if done else "no material changed"))
    return out
