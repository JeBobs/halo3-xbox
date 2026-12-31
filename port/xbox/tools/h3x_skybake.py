#!/usr/bin/env python3
"""skybake.py <map file> <out prefix> [--eye x,y,z] [--size 2048x512] [--el -10,80] [--list] [--sky n]

A level's sky model painted into one picture: across the whole circle (0 = +x, counter-clockwise: the texture's left
edge is azimuth 180, its middle 0), up from the lower to the upper elevation. Each triangle of the model is met by the
rays of the pixels it can cover; opaque ones by depth, the blended ones over them far to near. Colours are the
materials' own (albedo and self-illumination), not the light's or the air's.
Writes <prefix>_<n>.png per sky model: red, green, blue in the display's terms, premultiplied by its alpha."""
import argparse, json, math, os, re, struct, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_cut, h3x_geometry, h3x_skylight, h3x_terrain, h3x_textures, h3mat
from h3x_map import MapFile, MapError
from PIL import Image

ALBEDO = ("default", "detail_blend", "constant_color", "two_change_color", "four_change_color", "three_detail_blend",
          "two_detail_overlay", "two_detail", "color_mask", "two_detail_black_point", "two_change_color_anim", "chameleon")
ILLUM = ("off", "simple", "3_channel_self_illum", "plasma", "from_diffuse", "illum_detail", "meter", "self_illum_times_diffuse",
         "simple_with_alpha_mask")


class Sampler:
    def __init__(self, reader, texture):
        w, h, planes = reader.level(0)
        self.w, self.h = w, h
        self.a = np.stack([np.frombuffer(bytes(bytearray(p)), np.uint8).reshape(h, w) for p in planes[:4]], -1).astype(np.float32) / 255.0
        self.a[..., :3] **= 2.2      # (light, as the original blends)
        # smaller levels by averaging, for minified lookups
        self.levels = [self.a]
        while min(self.levels[-1].shape[:2]) > 4:
            q = self.levels[-1]; hh, ww = q.shape[0] // 2 * 2, q.shape[1] // 2 * 2; q = q[:hh, :ww]
            self.levels.append((q[0::2, 0::2] + q[1::2, 0::2] + q[0::2, 1::2] + q[1::2, 1::2]) * 0.25)

    def at(self, u, v, texels, clamp):
        """bilinear at (u, v); texels: level 0 texels a pixel (the level's choice)"""
        k = int(max(0, min(len(self.levels) - 1, math.floor(math.log2(max(texels, 1e-3)) + 0.5))))
        a = self.levels[k]; h, w = a.shape[:2]
        if clamp: u, v = np.clip(u, 0, 1), np.clip(v, 0, 1)
        x, y = u * w - 0.5, v * h - 0.5
        x0, y0 = np.floor(x), np.floor(y); fx, fy = (x - x0)[..., None], (y - y0)[..., None]
        x0, y0 = x0.astype(np.int64), y0.astype(np.int64)
        if clamp: ix0, ix1, iy0, iy1 = np.clip(x0, 0, w - 1), np.clip(x0 + 1, 0, w - 1), np.clip(y0, 0, h - 1), np.clip(y0 + 1, 0, h - 1)
        else: ix0, ix1, iy0, iy1 = x0 % w, (x0 + 1) % w, y0 % h, (y0 + 1) % h
        return (a[iy0, ix0] * (1 - fx) + a[iy0, ix1] * fx) * (1 - fy) + (a[iy1, ix0] * (1 - fx) + a[iy1, ix1] * fx) * fy


SUN = re.compile(r"^sun(disk.*|_halves|_lines|_ring)?$")      # (--own-light: the sun's own cards; its glow is the console's)


def main():
    p = argparse.ArgumentParser(); p.add_argument("map"); p.add_argument("prefix"); p.add_argument("--eye", default="0,0,0")
    p.add_argument("--size", default="2048x512"); p.add_argument("--el", default="-10,80"); p.add_argument("--list", action="store_true")
    p.add_argument("--sky", type=int, default=-1); p.add_argument("--skip", default=""); p.add_argument("--only", default=""); p.add_argument("--light", type=float, default=1.0); p.add_argument("--cull", type=int, default=1); p.add_argument("--maps-dir", default="")
    p.add_argument("--preview", action="store_true")
    p.add_argument("--with-model", default="", metavar="TEXT@X,Y,Z,TURN,LIGHT", help="(build 110) paint the render model whose name holds TEXT too, turned so many degrees and moved there, so many times as bright")
    p.add_argument("--sea", default="", metavar="NAME,FAR,NEAR,DEGREES", help="(build 110) a material that only mirrors: its colour at the horizon and so many degrees down")
    p.add_argument("--haze", default="", metavar="HIGH,LOW,SHARE", help="(build 110) daylight in the air before all that is over the horizon: its colour overhead and at the horizon")
    p.add_argument("--own-light", action="store_true", help="the sky as the Xbox 360 lights it (h3x_skylight.py): its model's own light, the "
                   "level's air before each surface by its distance, at an exposure of half a stop. The eye is the level's own unless "
                   "--eye is given. A dome of one colour is not painted: <prefix>_<n>.json has its colour and glow, for the console")
    p.add_argument("--fixed-light", action="store_true", help="with --own-light: half a stop also for a dark sky")
    p.add_argument("--samples", default="2x4", help="(build 105) rays a pixel, across x up: averaged, for smooth outlines")
    o = p.parse_args(); eye_given = any(a.startswith("--eye") for a in sys.argv)
    if o.own_light: o.light *= 2 ** 0.5
    W, H = map(int, o.size.split("x")); elevations = el0, el1 = tuple(map(float, o.el.split(","))); eye = np.array(list(map(float, o.eye.split(","))))
    import h3x_resources
    m = MapFile(o.map); mats = h3mat.Materials(o.map); names = h3x_terrain.template_names(m)
    views = h3x_skylight.views(m) if o.own_light else {}
    shift = None
    geometries = h3x_geometry.collect(m)
    textures = {}
    for t in h3x_textures.collect(m, with_users=False): textures[(t.tag, t.image)] = t
    retail = h3x_resources.Retail(m, h3x_resources.Sources(m, o.maps_dir or os.path.dirname(o.map), None))
    by_segment = {}
    for part in h3x_resources.collect_parts(m)[0]: by_segment[(part.segment, part.tier)] = part
    readers = {}

    def reader_of(tag, image):
        key = (tag, image)
        if key not in readers:
            t = textures.get(key)
            readers[key] = Sampler(h3x_terrain.Reader(t, retail_parts(t)), t) if t else None
        return readers[key]

    def retail_parts(t):
        s_ = t.record["segment"]; return tuple(retail.part(by_segment[(s_, k)]) if (s_, k) in by_segment else None for k in (0, 1))

    # the constants' names of a template (its vectors, +0x48)
    strings = mats.strings; ids = {}
    from collections import Counter
    def template_constants(index):
        tag = mats.tags.get(index)
        if not tag: return []
        at0 = mats.map.at(tag[3], 0x78); count, at = mats.block(at0 + 0x48)
        return [struct.unpack_from(">I", mats.t, at + 4 * i)[0] for i in range(count)] if at is not None else []
    # (the same shift as the texture names')
    raw_tex = Counter()
    for tag in mats.tags.values():
        if tag[1] == "rmt2":
            c, a = mats.block(mats.map.at(tag[3], 0x78) + 0x6C)
            for i in range(c): raw_tex[struct.unpack_from(">I", mats.t, a + 4 * i)[0]] += 1
    s = 0x75A
    if not any(v >> 16 == 0 and v + s < len(strings) and strings[v + s] == "base_map" for v in raw_tex):
        s = strings.index("base_map") - raw_tex.most_common(1)[0][0]
    name_of = lambda v: strings[(v & 0xFFFF) + s] if (v >> 16) & 0xFF == 0 and (v & 0xFFFF) + s < len(strings) else "?%x" % v

    def material(tag):
        at = m.block(m.at(m.tag_addresses[tag], 0x34) + 0x28, 0x84).at
        tpl = m.u32(at + 12) & 0xFFFF
        opts = [int(x) for x in m.tag_names.get(tpl, "").split("\\")[-1].strip("_").split("_") if x.isdigit()]
        opts += [0] * (10 - len(opts)); halogram = "halogram_templates" in m.tag_names.get(tpl, ""); overlay = edge = 0
        if halogram: overlay, edge = opts[5:7]; opts = [opts[0], 0, 0, 0, 0, 0, opts[1], opts[2], 0, 0]      # (its own options: halogram.fx. It takes no light)
        tex = {}; e = m.block(at + 0x10, 0x18); nn = names.get(tpl, [])
        for i in range(e.count):
            f = e.offset(i); tex[nn[i] if i < len(nn) else str(i)] = (m.u32(f + 12) & 0xFFFF, struct.unpack_from(">H", m.tags, f + 0x10)[0], bytes(m.tags[f + 0x12:f + 0x18]))
        c = m.block(at + 0x1C, 0x10); cn = [name_of(v) for v in template_constants(tpl)]
        const = {cn[i] if i < len(cn) else str(i): struct.unpack_from(">4f", m.tags, c.offset(i)) for i in range(c.count)}
        # (the overlay's intensity stands behind its tint; its name is not found by the names' shift)
        if "overlay_tint" in cn[:c.count - 1]: const["overlay_intensity"] = const[cn[cn.index("overlay_tint") + 1]]
        blend = struct.unpack_from(">i", m.tags, at + 0x68)[0]
        return dict(options=opts, textures=tex, constants=const, blend=blend, halogram=halogram, overlay=overlay, edge=edge)

    skies = [(tag, m.tag_names.get(tag, "?")) for tag, g in sorted(m.tag_groups.items()) if g == "mode" and "\\sky" in m.tag_names.get(tag, "").lower()]
    more, sky_number = [], o.sky
    if o.with_model:
        text, place = o.with_model.split("@"); more = [(number, item, np.array([float(v) for v in place.split(",")])) for number, item in enumerate(skies) if text in item[1]]
    added = []
    for number, (tag, name), move in more + [(number, item, None) for number, item in enumerate(skies)]:
        if move is None and sky_number >= 0 and number != sky_number: continue
        view = views.get(tag)
        if view and not eye_given: eye = view[1]
        base = m.at(m.tag_addresses[tag], 0x64 + 0x84)
        g = next((g for g in geometries if base + 0x64 in g.structures), None)
        print("== sky", number, name, "geometry", g and (g.resource, g.problem), "eye", eye)
        if not g:
            h = m.u32(base + 0x64 + 0x7C); g = next((x for x in geometries if x.resource == (h & 0xFFFF)), None); print("   handle %x" % h, g and (g.name, g.problem, g.has_data), m.resource(h & 0xFFFF)["valid"])
        if not g or g.problem: continue
        primary = retail.part(by_segment[(g.record["segment"], 0)])
        rmat = m.block(base + 0x48, 0x24); meshes = m.block(base + 0x68, 0x4C); comp = m.block(base + 0x74, 0x2C)
        vb, ib = g.vertex_buffers, g.index_buffers
        parts = []
        for k in range(meshes.count):
            at = meshes.offset(k); streams = struct.unpack_from(">8h", m.tags, at + 0x18); idx = struct.unpack_from(">2h", m.tags, at + 0x28)
            if streams[0] < 0 or idx[0] < 0: continue
            b = vb[streams[0]]; data = primary[b.offset:b.offset + b.size]
            if b.stride == 24 or b.stride == 32 and b.declaration == 3:
                raw = np.frombuffer(data, np.dtype(">u2")).reshape(b.count, b.stride // 2).astype(np.float64)
                f = struct.unpack_from(">I10f", m.tags, comp.offset(0)) if comp.count else (0,) + (0.0, 1.0) * 5
                pos = np.stack([f[1 + 2 * i] + raw[:, i] / 65535.0 * (f[2 + 2 * i] - f[1 + 2 * i]) for i in range(3)], -1)
                uv = np.stack([f[7 + 2 * i] + raw[:, 4 + i] / 65535.0 * (f[8 + 2 * i] - f[7 + 2 * i]) for i in range(2)], -1)
                word = np.frombuffer(data, np.dtype(">u4")).reshape(b.count, b.stride // 4)[:, 3].astype(np.int64)      # (DHenN3)
                normal = np.stack([((word >> at & (1 << bits) - 1) ^ 1 << bits - 1) - (1 << bits - 1) for at, bits in ((0, 10), (10, 11), (21, 11))], -1) / (511.0, 1023.0, 1023.0)
            else:
                raw = np.frombuffer(data, np.dtype(">f4")).reshape(b.count, b.stride // 4).astype(np.float64); pos, uv = raw[:, :3], raw[:, 3:5]
                normal = -pos / np.maximum(np.linalg.norm(pos, axis=1), 1e-6)[:, None]      # (as a dome's)
            i = ib[idx[0]]; index = np.frombuffer(primary[i.offset:i.offset + i.size], np.dtype(">u2")).astype(np.int64)
            pb = m.block(at, 0x10)
            for q in range(pb.count):
                mi, sort, start, count = struct.unpack_from(">hhHH", m.tags, pb.offset(q)); part_type = m.tags[pb.offset(q) + 12]
                s_ = index[start:start + count]
                if i.count == 4 or i.count == 3 and False: tri = s_[:len(s_) // 3 * 3].reshape(-1, 3)
                else:
                    tri = []; run = []
                    for v in s_:
                        if v == 0xFFFF: run = []; continue
                        run.append(v)
                        if len(run) >= 3:
                            a, b_, c_ = run[-3:]
                            if a != b_ and b_ != c_ and a != c_: tri.append((a, b_, c_) if len(run) & 1 else (b_, a, c_))   # (every other one turned round)
                    tri = np.array(tri, np.int64).reshape(-1, 3)
                mt = m.u32(rmat.offset(mi) + 12) & 0xFFFF
                parts.append(dict(mesh=k, material=mt, name=m.tag_names.get(mt, "?").split("\\")[-1], sort=sort, tri=tri, pos=pos, uv=uv, normal=normal, type=i.count))
        if move is not None:
            s_, c_ = math.sin(math.radians(move[3])), math.cos(math.radians(move[3]))
            for q in parts: q["pos"] = q["pos"] @ np.array([[c_, s_, 0], [-s_, c_, 0], [0, 0, 1.0]]) + move[:3]; q["light"] = float(move[4])
            added = parts; continue
        parts += added; added = []
        for q in parts:
            q["m"] = material(q["material"]); q["m"]["light"] = q.get("light", 1.0); P = q["pos"][q["tri"]] if len(q["tri"]) else np.zeros((0, 3, 3))
            c = P.reshape(-1, 3); d = np.linalg.norm(c - eye, axis=1) if len(c) else np.zeros(1); q["far"] = float(np.median(d))
            if o.list or True:
                x = q["m"]
                print("  mesh %d %-26s tris %5d type %d sort %d dist %.0f..%.0f | albedo %s alpha %d illum %s blend %d | %s" % (
                    q["mesh"], q["name"], len(q["tri"]), q["type"], q["sort"], d.min(), d.max(), ALBEDO[x["options"][0]] if x["options"][0] < len(ALBEDO) else x["options"][0],
                    x["options"][2], ILLUM[x["options"][6]] if x["options"][6] < len(ILLUM) else x["options"][6], x["options"][7],
                    " ".join("%s(%s)" % (n, ",".join("%.3g" % v for v in vv)) for n, vv in x["constants"].items())))
        seas, bed = sea_of(parts, view[3]) if view and o.own_light else ([], None)
        if o.list: continue
        # the picture (raised, where the sun would stand in its upper edge)
        el0, el1 = elevations
        if o.own_light and el0 >= -8:      # (one that looks down keeps its angles)
            tops = [np.degrees(np.arcsin((c[:, 2] / np.linalg.norm(c, axis=1)).max())) for c in (q["pos"][q["tri"]].reshape(-1, 3) - eye for q in parts
                    if q["name"] in ("sun", "sundisk") and len(q["tri"]))]
            lift = min(max(0, math.ceil(max(tops, default=0) + 6 - el1)), max(0, int(-el0))); el0, el1 = el0 + lift, el1 + lift
        across, up = map(int, o.samples.split("x")); W0, H0 = W, H; W, H = W * across, H * up
        az = math.pi - (np.arange(W) + 0.5) / W * 2 * math.pi; el = np.radians(el1 - (np.arange(H) + 0.5) / H * (el1 - el0))
        ca, sa, ce, se = np.cos(az), np.sin(az), np.cos(el), np.sin(el)
        colour = np.zeros((H, W, 3), np.float32); alpha = np.zeros((H, W), np.float32); depth = np.full((H, W), np.inf)
        behind = np.ones((H, W, 3), np.float32) if o.own_light else None      # (how much of the console's own dome each layer lets through)
        stars = []      # (of each layer with a texture of stars: their directions, their light, and how much of it the layers before it let through)
        linear = lambda text: (np.array([int(text[k:k + 2], 16) for k in (0, 2, 4)], np.float32) / 255) ** 2.2 / o.light
        sea = o.sea.split(",") if o.sea else None
        if sea: sea = (sea[0], linear(sea[1]), linear(sea[2]), float(sea[3]))
        skip = [x for x in o.skip.split(",") if x]; only = [x for x in o.only.split(",") if x]
        sun, toward = np.zeros(3), np.zeros(3); opaque = [q for q in parts if q["m"]["options"][7] == 0]; blended = [q for q in parts if q["m"]["options"][7] != 0]
        blended.sort(key=lambda q: -q["far"])
        light = model = h3x_skylight.model_light(m, tag) if o.own_light else None; air = view[2] if view else None; dome = None
        for q in opaque + blended:
            if any(x in q["name"] for x in skip) or only and not any(x in q["name"] for x in only): continue
            x = q["m"]; bl = x["options"][7]; tex = x["textures"]; con = x["constants"]; inner = False; points = None
            if o.own_light and "self_illum_map" in tex and x["options"][6] in (1, 5, 7, 8):
                r = reader_of(*tex["self_illum_map"][:2]); points = texture_points(r) if r else None
            def look(n, u, v, texels):
                if n not in tex: return None
                r = reader_of(tex[n][0], tex[n][1])
                if r is None: return None
                if n == "self_illum_map" and points is not None: texels = 1 / 16      # (its stars are in the list: here their light is a haze)
                f = con.get(n, (1, 1, 0, 0)); return r.at(u * f[0] + f[2], v * f[1] + f[3], texels * max(abs(f[0]) * r.w, abs(f[1]) * r.h), False)
            if o.own_light and "dome" in q["name"] and len(q["tri"]):
                # a dome's mean colour is the console's to draw (its light changes smoothly over it); what differs from that, a
                # texture or stars, is painted
                grid = (np.arange(32) + 0.5) / 32; u, v = (g_.ravel() for g_ in np.meshgrid(grid, grid)); none = np.zeros((len(u), 1), np.float32)
                lit, glow = (shade(dict(x, light=light_), look, u, v, 1.0, len(u))[0] for light_ in (none + 1, none)); lit = lit - glow
                plain = lit.std(0).max() < 1e-3 and glow.max() < 1e-4
                mean = lit.mean(0)
                if not plain:
                    # over the picture there is nothing but the dome: its colour is the texture's up there
                    a_, b_ = np.random.default_rng(1).random((2, 64)); a_, b_ = np.where(a_ + b_ > 1, 1 - a_, a_), np.where(a_ + b_ > 1, 1 - b_, b_)
                    spread = np.stack([1 - a_ - b_, a_, b_], 1); P = spread @ (q["pos"][q["tri"]] - eye); UV = spread @ q["uv"][q["tri"]]
                    over = P[..., 2] > np.linalg.norm(P, axis=-1) * math.sin(math.radians(el1 - 5)); size = np.linalg.norm(np.cross(
                        *(q["pos"][q["tri"][:, k]] - q["pos"][q["tri"][:, 0]] for k in (1, 2))), axis=1)[:, None].repeat(64, 1)[over]
                    if len(size):
                        u, v = UV[over].T; none = np.zeros((len(u), 1), np.float32)
                        lit, glow = (shade(dict(x, light=light_), look, u, v, 1.0, len(u))[0] for light_ in (none + 1, none))
                        mean = np.average(lit - glow, axis=0, weights=size)
                if dome is None or len(q["tri"]) > dome[0]: dome = (len(q["tri"]), ((np.sqrt(np.clip(mean, 0, 1)) * 255).round() / 255) ** 2)      # (as h3x_sky.py's word holds it)
                print("  the dome", q["name"], "is", mean.round(3), "alone" if plain else "and painted")
                if plain: continue
                inner = True
            for UV in (uv for part, uv in seas if part is q and len(uv)):     # (its colour from above, round the level: under the picture's lowest row)
                a_, b_ = np.random.default_rng(1).random((2, 64)); a_, b_ = np.where(a_ + b_ > 1, 1 - a_, a_), np.where(a_ + b_ > 1, 1 - b_, b_)
                u, v = (np.stack([1 - a_ - b_, a_, b_], 1) @ UV).reshape(-1, 2).T; down = q["pos"][q["tri"]][..., 2].max()
                lit = shade(dict(x, light=np.tile(h3x_skylight.irradiance(light, np.array([[0, 0, 1.0]])), (len(u), 1)).astype(np.float32)), look, u, v, 1 / 64, len(u))[0].mean(0)
                if air: through, scattered = air.at(eye[2], np.array(-1.0), np.array(max(eye[2] - down, 0.0)), np.array(-air.way[2])); lit = lit * through + scattered
                bed["colour"] = lit
            P, UV, N = q["pos"][q["tri"]] - eye, q["uv"][q["tri"]], q["normal"][q["tri"]]
            if points is not None:
                f = con.get("self_illum_map", (1, 1, 0, 0)); way, uv, light_ = placed(points, P, UV * f[:2] + f[2:]); uv = (uv - f[2:]) / f[:2]; n = len(way)
                part, al = shade(dict(x, light=np.zeros((n, 1), np.float32)), lambda name, *at: None if name == "self_illum_map" else look(name, *at), uv[:, 0], uv[:, 1], 1 / 1024, n)
                light_ = light_ * part * (al[:, None] if bl == 3 else 1)
                if air: light_ = light_ * air.at(eye[2], way[:, 2], np.full(n, q["far"]), way @ air.way)[0]
                stars.append((way, light_ * o.light, np.ones((H, W), np.float32)))
            for t in range(len(P)):
                A, B, C = P[t]; r = np.linalg.norm(P[t], axis=1)
                e_ = np.degrees(np.arcsin(np.clip(P[t][:, 2] / np.maximum(r, 1e-9), -1, 1)))
                a_ = np.arctan2(P[t][:, 1], P[t][:, 0]); a_ = a_[0] + (a_ - a_[0] + math.pi) % (2 * math.pi) - math.pi
                # does it hold the zenith or run round? then every column
                over = abs(cross2(P[t][1, :2] - P[t][0, :2], P[t][2, :2] - P[t][0, :2])) > 0 and inside(P[t][:, :2])
                pad = 3 + 6 * (np.ptp(a_) > 0.5)
                lo, hi = (el0, el1) if over else (e_.min() - pad, min(90, e_.max() + pad + np.degrees(np.ptp(a_)) * 0.3))
                y0, y1 = max(0, int((el1 - hi) / (el1 - el0) * H)), min(H, int((el1 - lo) / (el1 - el0) * H) + 1)
                if y0 >= y1: continue
                if over: cols = np.arange(W)
                else:
                    x0, x1 = (math.pi - a_.max()) / (2 * math.pi) * W - 1, (math.pi - a_.min()) / (2 * math.pi) * W + 1
                    cols = np.arange(int(math.floor(x0)), int(math.ceil(x1)) + 1); cols = cols % W if len(cols) < W else np.arange(W)
                for rows in strips(y0, y1, len(cols)):
                    dx, dy = ca[cols][None, :] * ce[rows][:, None], sa[cols][None, :] * ce[rows][:, None]; dz = np.broadcast_to(se[rows][:, None], dx.shape)
                    E1, E2 = B - A, C - A
                    px, py, pz = dy * E2[2] - dz * E2[1], dz * E2[0] - dx * E2[2], dx * E2[1] - dy * E2[0]
                    det = E1[0] * px + E1[1] * py + E1[2] * pz; ok = np.abs(det) > 1e-12 if not o.cull or bl != 0 else det * o.cull > 1e-12
                    inv = np.where(ok, 1.0 / np.where(ok, det, 1.0), 0.0); T_ = -A
                    bu = (T_[0] * px + T_[1] * py + T_[2] * pz) * inv
                    Q = np.cross(T_, E1); bv = (dx * Q[0] + dy * Q[1] + dz * Q[2]) * inv; tt = float(np.dot(E2, Q)) * inv
                    hit = ok & (bu >= -1e-6) & (bv >= -1e-6) & (bu + bv <= 1 + 1e-6) & (tt > 0)
                    if not hit.any(): continue
                    ys, xs = np.nonzero(hit); gy, gx = rows[ys], cols[xs]; tt = tt[ys, xs]
                    near = tt < depth[gy, gx]; ys, xs, gy, gx, tt = ys[near], xs[near], gy[near], gx[near], tt[near]
                    if not len(ys): continue
                    bu, bv = bu[ys, xs], bv[ys, xs]; w0 = 1 - bu - bv
                    u = w0 * UV[t][0, 0] + bu * UV[t][1, 0] + bv * UV[t][2, 0]; v = w0 * UV[t][0, 1] + bu * UV[t][1, 1] + bv * UV[t][2, 1]
                    span = max(np.ptp(a_) * W / (2 * math.pi), np.radians(np.ptp(e_)) * H / np.radians(el1 - el0), 1.0)
                    texels = max(np.ptp(UV[t][:, 0]), np.ptp(UV[t][:, 1])) / span
                    if o.own_light:
                        n = w0[:, None] * N[t][0] + bu[:, None] * N[t][1] + bv[:, None] * N[t][2]; n /= np.maximum(np.linalg.norm(n, axis=1), 1e-6)[:, None]
                        x = dict(x, light=h3x_skylight.irradiance(light, n).astype(np.float32))
                    rgb, al = shade(x, look, u, v, texels, len(u))
                    if o.own_light and x["edge"]:       # (overlays.fx: calc_edge_fade_simple_ps)
                        facing = np.abs((np.stack([ca[gx] * ce[gy], sa[gx] * ce[gy], se[gy]], -1) * n).sum(1))[:, None] ** float(con.get("edge_fade_power", (0,))[0])
                        centre, edge = (np.array(con.get(name, d)[:3], np.float32) for name, d in (("edge_fade_center_tint", (1, 1, 1)), ("edge_fade_edge_tint", (0, 0, 0)))); rgb = rgb * (edge + (centre - edge) * facing)
                    if air:      # (what is added to the picture loses to the air, and adds none of its light: BLEND_FOG_INSCATTER_SCALE)
                        ray = np.stack([ca[gx] * ce[gy], sa[gx] * ce[gy], se[gy]], -1); through, scattered = air.at(eye[2], ray[:, 2], tt, ray @ air.way)
                        rgb = rgb * through if bl == 1 else rgb if bl in (2, 4) else rgb * through + scattered * (al[:, None] if bl == 5 else 1)
                    if o.own_light and SUN.search(q["name"]):       # (as much as the Xbox 360's picture holds, 2^7: square degrees of it)
                        held = np.minimum(rgb * o.light, 128) * (360.0 / W * (el1 - el0) / H * ce[gy])[:, None]
                        sun += held.sum(0); toward += held.mean(1) @ np.stack([ca[gx] * ce[gy], sa[gx] * ce[gy], se[gy]], -1)
                    if q.get("light"): rgb = rgb + np.array([0.012, 0.10, 0.17], np.float32) * al[:, None]      # (the day in the water that falls)
                    if "waterfall_layer0" in x["textures"]:      # (a waterfall: three layers of foam, as thick as its mask says)
                        foam = (look("waterfall_layer0", u, v, texels)[:, :3] + look("waterfall_layer1", u, v, texels)[:, :3] + look("waterfall_layer2", u, v, texels)[:, :3]) / 3
                        mask = look("waterfall_base_mask", u, v, texels)[:, 0]; w_ = lambda n, d: float(con.get(n, (d,))[0]); rgb = foam * x["light"]
                        al = np.clip(foam.mean(1) * w_("transparency_frothy_weight", 1) + mask * w_("transparency_base_weight", 1) + w_("transparency_bias", 0), 0, 1)
                    if sea and sea[0] == q["name"]:
                        down = np.clip(-np.degrees(el[gy]) / sea[3], 0, 1)[:, None]; rgb = sea[1] * (1 - down) + sea[2] * down; al = np.ones(len(u), np.float32)
                    if x["options"][2]:      # alpha test
                        am = look("alpha_test_map", u, v, texels); keep = am[:, 3] > 0.5 if am is not None else al > 0.5
                        gy, gx, tt, rgb, al = gy[keep], gx[keep], tt[keep], rgb[keep], al[keep]
                    if o.own_light:
                        cover = 1 - al[:, None] if bl in (3, 5) else rgb * (2 if bl == 4 else 1) if bl in (2, 4) else 1.0 - (bl == 0)
                        colour[gy, gx] = colour[gy, gx] * cover + (rgb * al[:, None] if bl == 3 else 0 if bl in (2, 4) else rgb); behind[gy, gx] *= cover
                        for s_ in stars[:len(stars) - (points is not None)]: s_[2][gy, gx] *= np.mean(cover, -1) if np.ndim(cover) else cover
                        if bl == 0: depth[gy, gx] = tt
                        if bl in (0, 3, 5) and not inner: alpha[gy, gx] = 1 - (1 - alpha[gy, gx]) * (1 - (1 if bl == 0 else al))
                    elif bl == 0:
                        colour[gy, gx] = rgb; alpha[gy, gx] = 1.0; depth[gy, gx] = tt
                    elif bl == 1:      # additive: light over whatever is there; the picture's alpha rises with it
                        s_ = np.clip(rgb.max(1), 0, 1); colour[gy, gx] = colour[gy, gx] + rgb; alpha[gy, gx] = 1 - (1 - alpha[gy, gx]) * (1 - s_)
                    elif bl == 5:
                        colour[gy, gx] = colour[gy, gx] * (1 - al[:, None]) + rgb; alpha[gy, gx] = 1 - (1 - alpha[gy, gx]) * (1 - al)
                    elif bl == 3:      # (colour is kept premultiplied by the picture's alpha)
                        colour[gy, gx] = colour[gy, gx] * (1 - al[:, None]) + rgb * al[:, None]; alpha[gy, gx] = 1 - (1 - alpha[gy, gx]) * (1 - al)
                    elif bl in (2, 4): colour[gy, gx] *= np.clip(rgb * (2 if bl == 4 else 1), 0, 2)
        with open("%s_%d.stars" % (o.prefix, number), "wb") as f: f.write(star_list(stars, el0, el1, dome is None))
        done = []; exposure = o.light
        if o.own_light:
            # a dark sky is painted as bright as it can be (the console brings it back down): the shots that show one turn it up
            some = np.s_[::max(1, H // 128), ::max(1, W // 512)]; part = own_dome(dome, model, air, eye[2], ca[some[1]], sa[some[1]], ce[some[0]], se[some[0]])
            bright = np.quantile((colour[some] + behind[some] * part).max(-1), 0.995) * h3x_skylight.EXPOSED
            stops = 0.5 if o.fixed_light else round(min(max(math.log2(0.8 / max(bright, 1e-6)), 0.5), 5.0) * 16) / 16; exposure = o.light * 2 ** (stops - 0.5)
            if bed and "colour" in bed:
                bed["colour"] = (h3x_skylight.shown(np.maximum(bed["colour"], 0) * exposure) ** (1 / 2.2)).tolist()
                print("  a sea:", len(bed["triangles"]), "triangles where the level is, colour", np.round(bed["colour"], 3))
            else: bed = None
        for rows in strips(0, H, W, up):
            light, cover = colour[rows[0]:rows[-1] + 1], alpha[rows[0]:rows[-1] + 1]
            # the top 5 degrees fade out: over them there is only the gradient (or, without a dome, nothing)
            ramp = np.ones(len(rows)) if o.own_light and dome is None else np.clip((rows + 0.5) / (H * 5.0 / (el1 - el0)), 0, 1); ramp = (ramp * ramp * (3 - 2 * ramp))[:, None]
            if o.own_light:
                under = own_dome(dome, model, air, eye[2], ca, sa, ce[rows], se[rows]); whole = light + behind[rows[0]:rows[-1] + 1] * under
                whole, under = (h3x_skylight.shown(np.maximum(v, 0) * exposure) ** (1 / 2.2) for v in (whole, under))
                out = np.concatenate([under + (whole - under) * ramp[..., None], under, (cover * ramp)[..., None]], -1)
                done.append(out.reshape(-1, up, W0, across, 7).mean((1, 3), dtype=np.float64)); continue
            c = np.clip(np.where(cover[..., None] > 1e-3, light / np.maximum(cover[..., None], 1e-3), 0) * o.light, 0, 4) ** (1 / 2.2)
            if o.haze:
                high, low, part = o.haze.split(","); up_ = np.clip(np.degrees(el[rows]) / 30.0, 0, 1)[:, None, None]; share = float(part) * np.clip(np.degrees(el[rows]) / 0.6 + 1, 0, 1)[:, None]
                air = (linear(low) * o.light) ** (1 / 2.2) * (1 - up_) + (linear(high) * o.light) ** (1 / 2.2) * up_
                whole = c * cover[..., None] + air * (1 - cover[..., None]); c = np.where(share[..., None] > 0, whole * (1 - share[..., None]) + air * share[..., None], c); cover = np.where(share > 0, 1.0, cover)
            cover = cover * ramp
            # (premultiplied: the renderer adds the picture's light and lets 1 - cover of what is behind through)
            out = np.concatenate([np.clip(c * cover[..., None], 0, 1), cover[..., None]], -1)
            done.append(out.reshape(-1, up, W0, across, 4).mean((1, 3), dtype=np.float64))
        W, H = W0, H0; out = np.concatenate(done)
        if o.own_light: out = over_dome(out[..., :3], out[..., 3:6], out[..., 6])
        alpha = out[..., 3]
        Image.fromarray((out * 255 + 0.5).astype(np.uint8), "RGBA").save("%s_%d.png" % (o.prefix, number))
        if o.preview:
            grey = np.clip(out[..., :3] + (1 - alpha[..., None]) * np.array([0.35, 0.45, 0.6]), 0, 1)
            Image.fromarray((grey * 255 + 0.5).astype(np.uint8)).save("%s_%d_over.png" % (o.prefix, number))
        if o.own_light:
            with open("%s_%d.json" % (o.prefix, number), "w") as f: json.dump(dict(dome=dome and [dome[1].tolist()], eye=list(eye), low=el0,
                                                                                               sun=sun.tolist(), toward=toward.tolist(), stops=stops, sea=bed), f)
        print("  wrote", number, name, "alpha mean %.3f" % alpha.mean(), flush=True)


STARS = 2047


def texture_points(r):
    """(u, v, their light in shares of the whole texture's area) if it is nothing but points of light (stars, a texel or two each), or None"""
    if hasattr(r, "points"): return r.points
    r.points = None; u, v = np.meshgrid((np.arange(r.w) + 0.5) / r.w, (np.arange(r.h) + 0.5) / r.h)
    t = np.asarray(r.at(u.ravel(), v.ravel(), 1.0, False)).reshape(r.h, r.w, 4)[..., :3]; top = t.max(-1)
    if r.w < 128 or r.h < 128 or top.max() < 0.05: return None
    if top[:r.h // 8 * 8, :r.w // 8 * 8].reshape(r.h // 8, 8, r.w // 8, 8).mean((1, 3)).max() * 6 > top.max(): return None
    near = [np.roll(t, (dy, dx), (0, 1)) for dy in (-1, 0, 1) for dx in (-1, 0, 1)]
    # (the brightest of nine; of two alike the first)
    first = np.all([top > near[k].max(-1) if k < 4 else top >= near[k].max(-1) for k in range(9)], 0) & (top > 0.01)
    r.points = u[first], v[first], np.sum(near, 0)[first] / (r.w * r.h)
    return r.points


def placed(points, P, UV):
    """(directions, texture coordinates, light times square degrees) of a tiled texture's points on the triangles P that wear it at UV"""
    pu, pv, light = points; ways, uvs, lights = [np.zeros((0, 3))], [np.zeros((0, 2))], [np.zeros((0, 3))]
    for p, t in zip(P, UV):
        e1, e2 = t[1] - t[0], t[2] - t[0]; det = e1[0] * e2[1] - e1[1] * e2[0]
        if abs(det) < 1e-9: continue
        low, high = np.floor(t.min(0)).astype(int), np.floor(t.max(0)).astype(int)
        i, j = (g.ravel() for g in np.meshgrid(np.arange(low[0], high[0] + 1), np.arange(low[1], high[1] + 1)))
        u, v = (pu[:, None] + i).ravel() - t[0, 0], (pv[:, None] + j).ravel() - t[0, 1]
        a, b = (u * e2[1] - v * e2[0]) / det, (v * e1[0] - u * e1[1]) / det
        hit = np.nonzero((a >= 0) & (b >= 0) & (a + b < 1))[0]
        if not len(hit): continue
        at = p[0] + a[hit, None] * (p[1] - p[0]) + b[hit, None] * (p[2] - p[0]); far = np.linalg.norm(at, axis=1, keepdims=True); way = at / far
        # (the part of the sky the texture takes there)
        size = np.abs(way @ np.cross(p[1] - p[0], p[2] - p[0]))[:, None] / far ** 2 / abs(det) * math.degrees(1) ** 2
        ways.append(way); uvs.append(np.stack([u[hit], v[hit]], 1) + t[0]); lights.append(light[hit // len(i)] * size)
    return np.concatenate(ways), np.concatenate(uvs), np.concatenate(lights)


def star_list(stars, el0, el1, everywhere):
    """The brightest of them, for the renderer to draw as points (xr_game.c, sky_stars): a word how many (over 'ST'), then a word each: round
    (12 bits), up (11), the light in thirds of a stop from 2^-19 of white times square degrees (6), from blue to red (3)"""
    rows = [np.zeros((0, 7))]
    for way, light, clear in stars:
        H, W = clear.shape; up = np.degrees(np.arcsin(np.clip(way[:, 2], -1, 1))); y = ((el1 - up) / (el1 - el0) * H).astype(int)
        x = ((math.pi - np.arctan2(way[:, 1], way[:, 0])) / (2 * math.pi) * W).astype(int) % W; inside = (y >= 0) & (y < H)
        rows.append(np.concatenate([way, light, np.where(inside, clear[np.clip(y, 0, H - 1), x], 1)[:, None]], 1)[(up >= el0) | everywhere])
    # (chosen by what is seen of them, listed by their own light: the picture goes over them)
    s = np.concatenate(rows); seen = s[:, 3:6].max(1) * s[:, 6]; s = s[np.argsort(-seen, kind="stable")[:min(STARS, (seen > 2 ** -19.0).sum())]]
    s = s[np.argsort(-s[:, 3:6].max(1), kind="stable")]; power = s[:, 3:6].max(1)
    if len(s) < 16: return b""
    turn = np.round(np.arctan2(s[:, 1], s[:, 0]) / (2 * math.pi) * 4096).astype(int) & 4095
    up = np.clip(np.round((np.arcsin(np.clip(s[:, 2], -1, 1)) / math.pi + 0.5) * 2047), 0, 2047).astype(int)
    bright = np.clip(np.round(3 * (np.log2(power) + 19)), 0, 63).astype(int)
    hue = np.clip(np.round(3.5 + 7 * (s[:, 3] - s[:, 5]) / power), 0, 7).astype(int)
    words = np.concatenate([[len(s) | 0x5354 << 16], turn << 20 | up << 9 | bright << 3 | hue]).astype("<u4")
    return words.tobytes()


def strips(y0, y1, width, whole=1):
    """The rows y0 to y1 some at a time (a multiple of `whole` rows), about 500,000 rays each: the whole picture's arrays at once
    take most of a gigabyte"""
    step = max(1, 500000 // max(1, width) // whole) * whole
    return [np.arange(y, min(y + step, y1)) for y in range(y0, y1, step)]


def own_dome(dome, model, air, height, ca, sa, ce, se):
    """The light of the dome the console draws under the picture (xr_game.c, sky_dome_at), over rows of it"""
    ray = np.stack([ca[None, :] * ce[:, None], sa[None, :] * ce[:, None], np.broadcast_to(se[:, None], (len(se), len(ca)))], -1).reshape(-1, 3)
    if dome is None: return np.zeros((len(se), len(ca), 3))
    lit = h3x_skylight.irradiance(model, -ray) * dome[1]
    if air: through, scattered = air.at(height, ray[:, 2], 8000.0, ray @ air.way); lit = lit * through + scattered
    return lit.reshape(len(se), len(ca), 3)


def over_dome(whole, under, cover):
    """The picture (colour, cover) that over what the console's dome shows gives what the Xbox 360 showed of all layers' light together
    (it adds light; the console mixes what the display shows). The cover is the layers', less over a dark dome, and no less than
    keeps the colour between black and white: so stars and a night's glow are held by it, in finer steps than DXT5 has for a colour."""
    more, less = (whole - under) / np.maximum(1 - under, 1e-3), (under - whole) / np.maximum(under, 1e-3)
    cover = np.clip(np.maximum(cover * np.clip((under.max(-1) - 0.03) / 0.12, 0, 1), np.maximum(more, less).max(-1)), 0, 1)
    colour = lambda: np.clip(under + (whole - under) / np.maximum(cover[..., None], 1e-3), 0, 1)
    # beside a dark thing (a ridge before the night) the same cover: where a thin bright colour is filtered into a dark thick one,
    # there is light between them that neither has
    dark = np.pad(np.pad(cover * (1 - colour().max(-1)), ((0, 0), (1, 1)), "wrap"), ((1, 1), (0, 0)), "edge")
    cover = np.maximum(cover, np.max([dark[1 + dy:dark.shape[0] - 1 + dy, 1 + dx:dark.shape[1] - 1 + dx] for dy in (-1, 0, 1) for dx in (-1, 0, 1)], 0))
    return unmixed(np.concatenate([colour(), cover[..., None]], -1))


def unmixed(picture):
    """What has no cover takes the colours round it (each step twice as far), so that a cover's edge is filtered with no black"""
    whole, weight = picture[..., :3].copy(), picture[..., 3:]; known = weight[..., 0] > 1e-3; step = 1
    while not known.all() and step < max(known.shape):
        total, count = np.zeros_like(whole), np.zeros_like(weight)
        for dy, dx in ((0, -step), (0, step), (-step, 0), (step, 0), (-step, -step), (step, step), (-step, step), (step, -step)):
            rows = np.clip(np.arange(len(known)) + dy, 0, len(known) - 1); near = np.roll(known[rows], dx, 1)[..., None]
            total += np.roll(whole[rows], dx, 1) * near; count += near
        new = ~known & (count[..., 0] > 0); whole[new] = (total / np.maximum(count, 1))[new]; known = known | new; step *= 2
    return np.concatenate([np.where(known[..., None], whole, 0), weight], -1)


def self_check():
    """h3x_skybake.py --check: over its dome the picture is the original's, also half way between two texels"""
    rng = np.random.default_rng(1); under = np.broadcast_to(rng.random((1, 1, 3)) * 0.12, (16, 16, 3)); whole = under * 0.3; whole[:8] = under[:8] + rng.random((8, 16, 3)) * 0.1
    picture = over_dome(whole, under, np.ones((16, 16))); c, a = picture[..., :3], picture[..., 3:]
    assert np.abs(c * a + (1 - a) * under - whole).max() < 2e-3
    between = (c[7] + c[8]) / 2 * (a[7] + a[8]) / 2 + (1 - (a[7] + a[8]) / 2) * under[7]
    assert (between < np.maximum(whole[7], whole[8]) + 0.012).all(), (between - np.maximum(whole[7], whole[8])).max()
    # a texture of three stars, four times over a square of the sky: the light of the list is the light of the square
    class Stars:
        w = h = 128; picture = np.zeros((128, 128, 4))
        def at(self, u, v, texels, _): return self.picture[(v % 1 * 128).astype(int), (u % 1 * 128).astype(int)]
    Stars.picture[(5, 70, 99), (9, 64, 20), :3] = (1, 1, 1), (0.5, 0.5, 1), (1, 0.4, 0.3)
    square = np.array([[10, -1, -1], [10, 1, -1], [10, 1, 1], [10, -1, 1.0]]); uv = np.array([[0, 0], [2, 0], [2, 2], [0, 2.0]]); tri = np.array([[0, 1, 2], [0, 2, 3]])
    way, _, light = placed(texture_points(Stars()), square[tri], uv[tri]); assert len(way) == 12
    whole = Stars.picture[..., :3].mean((0, 1)) * math.degrees(0.2) ** 2; assert np.abs(light.sum(0) / whole - 1).max() < 0.03, (light.sum(0), whole)
    words = np.frombuffer(star_list([(way.repeat(2, 0), light.repeat(2, 0), np.ones((8, 16)))], -8, 56, False), "<u4"); assert words[0] == 0x53540018 and len(words) == 25
    assert abs(2.0 ** ((words[1] >> 3 & 63) / 3 - 19) / light.max() - 1) < 0.13
    # a sea of four squares and a wall, a level on one of them: the sea alone, that square, from above clockwise
    grid = np.array([[x, y, -3.0] for y in (-90, 0, 90) for x in (-90, 0, 90)]); tri = np.array([t for a in (0, 1, 3, 4) for t in ((a, a + 1, a + 3), (a + 1, a + 4, a + 3))])
    part = lambda pos: dict(pos=pos, uv=pos[:, :2], tri=tri, name="water", m=dict(options=[0] * 8)); parts = [part(grid[:, [0, 2, 1]]), part(grid)]
    seas, bed = sea_of(parts, np.array([[10, 10, -9], [40, 40, 9.0]])); P = np.array(bed["points"])[np.array(bed["triangles"])]
    assert len(seas) == 1 and seas[0][0] is parts[1] and len(P) == 2 and (np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0])[:, 2] < 0).all()


def sea_of(parts, box):
    """A sky's seas: its opaque parts that lie flat and are larger than the level (a desert's sand is one too), and their triangles
    over or under the level (their places in its texture, too), for the renderer to hide by depth what lies under them, as the Xbox 360 does (xr_game.c,
    xr_game_sky_sea). All of them as seen from above clockwise. ponytail: hills in a sky hide nothing; they would need their real
    place in the picture, not one eye's"""
    seas, found = [], []; size = np.prod(box[1, :2] - box[0, :2])
    for q in parts:
        if q["m"]["options"][7] or "dome" in q["name"] or not len(q["tri"]): continue
        P = q["pos"][q["tri"]]; n = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]); area = np.linalg.norm(n, axis=1); flat = np.abs(n[:, 2]) > 0.99 * area
        if area[flat].sum() < max(0.8 * area.sum(), 2 * size): continue
        P = np.where((n[:, 2] > 0)[:, None, None], P[:, ::-1], P); near = (P[..., :2].max(1) > box[0, :2] - 5).all(1) & (P[..., :2].min(1) < box[1, :2] + 5).all(1)
        near &= (area > 0) & (np.abs(n[:, 2]) > 0.1 * area); seas.append((q, q["uv"][q["tri"][near]])); found.append(P[near])
    points, index = np.unique(np.concatenate(found or [np.zeros((0, 3, 3))]).reshape(-1, 3).astype(np.float32), axis=0, return_inverse=True)
    return seas, dict(points=points.tolist(), triangles=index.reshape(-1, 3).tolist())


def cross2(a, b):
    return a[0] * b[1] - a[1] * b[0]        # (numpy's own cross takes no flat vectors any more)


def inside(t):
    s = [cross2(t[(i + 1) % 3] - t[i], -t[i]) for i in range(3)]
    return all(v >= 0 for v in s) or all(v <= 0 for v in s)


def shade(x, look, u, v, texels, n):
    """the material's own colour and alpha at the texture coordinates (render_methods/shader: albedo.fx, self_illumination.fx)"""
    con, opt = x["constants"], x["options"]; one = np.ones((n, 4), np.float32); get = lambda name: (lambda r: one if r is None else r)(look(name, u, v, texels))
    k = lambda name, d: np.array(con.get(name, d), np.float32); D = 4.59479
    a = opt[0]; base = get("base_map")
    if a == 2: al = np.tile(k("albedo_color", (1, 1, 1, 1)), (n, 1))
    elif a == 1: d1, d2 = get("detail_map"), get("detail_map2"); mix = base[:, 3:4]; d = d1 * (1 - mix) + d2 * mix; al = np.concatenate([base[:, :3] * d[:, :3] * D, d[:, 3:4]], 1)
    elif a == 5:
        d1, d2, d3 = get("detail_map"), get("detail_map2"), get("detail_map3"); b = np.clip(2 * base[:, 3:4], 0, 1); c = np.clip(2 * base[:, 3:4] - 1, 0, 1)
        d = (d1 * (1 - b) + d2 * b) * (1 - c) + d3 * c; al = np.concatenate([base[:, :3] * d[:, :3] * D, d[:, 3:4]], 1)
    elif a == 6:
        d1, d2, ov = get("detail_map"), get("detail_map2"), get("detail_map_overlay"); mix = base[:, 3:4]; d = d1 * (1 - mix) + d2 * mix
        al = np.concatenate([base[:, :3] * d[:, :3] * D * ov[:, :3] * D, d[:, 3:4] * ov[:, 3:4]], 1)
    elif a in (7, 9):
        d1, d2 = get("detail_map"), get("detail_map2"); al = base * d1 * d2; al[:, :3] *= D * D
        if a == 9: al[:, 3] = np.clip(base[:, 3] * d1[:, 3] * d2[:, 3], 0, 1)
    else: d = get("detail_map"); al = base * d; al[:, :3] *= D if "detail_map" in x["textures"] else 1.0; al = al * k("albedo_color", (1, 1, 1, 1))
    rgb = al[:, :3].copy(); i = opt[6]; heat = float(k("self_illum_intensity", (1, 0, 0, 0))[0]); tint = k("self_illum_color", (1, 1, 1, 1))[:3]
    rgb = rgb * (0 if x.get("halogram") else x.get("light", 1.0))
    if i in (1, 8): rgb = rgb * (0 if opt[7] == 1 else 1) + get("self_illum_map")[:, :3] ** (float(k("layer_contrast", (1,))[0]) if x.get("halogram") and i == 8 else 1) * tint * heat     # (a halogram's layers as one)
    elif i == 5: rgb = rgb + get("self_illum_map")[:, :3] * get("self_illum_detail_map")[:, :3] * D * tint * heat
    elif i == 2: s = get("self_illum_map"); rgb = rgb + (s[:, 0:1] * k("channel_a", (1, 1, 1, 1))[:3] + s[:, 1:2] * k("channel_b", (1, 1, 1, 1))[:3] + s[:, 2:3] * k("channel_c", (1, 1, 1, 1))[:3]) * heat
    elif i == 3:
        thin = 1 - np.abs(get("noise_map_a")[:, 0] - get("noise_map_b")[:, 0]); medium, sharp, wide = (thin ** float(k("thinness_" + w, (1,))[0]) for w in ("medium", "sharp", "wide"))
        parts = (("color_medium", medium - sharp), ("color_sharp", sharp), ("color_wide", wide - medium)); rgb = rgb + sum(k(n_, (0, 0, 0, 0))[:3] * k(n_, (0, 0, 0, 0))[3] * w[:, None] for n_, w in parts) * get("alpha_mask_map")[:, 3:4] * heat
    elif i == 4: rgb = al[:, :3] * tint * heat
    elif i == 7: rgb = rgb + get("self_illum_map")[:, :3] * al[:, :3] * tint * heat
    if x.get("overlay"):        # (overlays.fx)
        o_ = x["overlay"]; over = get("overlay_map")[:, :3] * k("overlay_tint", (1, 1, 1, 1))[:3] * float(k("overlay_intensity", (1,))[0])
        if o_ in (2, 4): over = over * get("overlay_detail_map")[:, :3] * D
        rgb = rgb * over if o_ == 3 else rgb * (get("overlay_multiply_map")[:, :3] if o_ == 4 else 1) + over
    return rgb, np.clip(al[:, 3], 0, 1)


if __name__ == "__main__":
    self_check() if sys.argv[1:] == ["--check"] else main()
