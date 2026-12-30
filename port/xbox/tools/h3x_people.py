"""People seen close up (build 110; for h3x_resources.py): their relief in their pictures, and rounder models.

    --people-relief=GLOB[=STRENGTH]    the common materials ('rmsh') whose short names match
    --people-smooth=GLOB               the models' meshes that have a part in a material whose short name matches

The Xbox 360 lights a face, a cap's folds or an armour's seams through a relief ("bump") map a pixel at a time; the console
draws the colour picture alone, lit at the model's corners, and faces came out flat. --people-relief works the light into the
colour picture: every texel's place on the model is found from the meshes that show it, so its relief leans the right way,
and what the relief does to a light from above and a little ahead, over what the flat surface has of it, is the texel's
factor (mean 1), with the hollows a little darker (the relief's height is worked out from its slopes). Skin ('organism',
option 4 = 6) also gets the glow under it (subsurface_map times its tint: the red of a face), its final tint and a little of
its shine. Only a material whose colour and relief maps lie alike is touched; a picture that several materials draw is worked
once, with the strength of the first that matches.

--people-smooth gives a mesh four triangles for one, the new corners on the curve that the original's own normals describe (a
curved PN triangle's edge), creases and open edges along the curve through their neighbours, nodes and weights between those
of the edge's ends. A head of 700 triangles becomes one of 2,900. Nothing else about the mesh changes: the same parts,
materials and streams; only its two buffers, its parts' ranges of indices and its vertex counts.
"""

import copy
import fnmatch
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.environ.get("H3X_TOOLS") or os.path.dirname(os.path.abspath(__file__)))
import h3x_geometry  # noqa: E402
import h3x_native  # noqa: E402
import h3x_pixels as pixels  # noqa: E402
import h3x_textures  # noqa: E402
import h3x_xenos as xenos  # noqa: E402
from h3x_map import MapError  # noqa: E402

LIGHT = (0.42, 0.0, 0.91)       # a person faces +x, z is up
EVEN = 0.35                     # the share of the light that comes from everywhere
HOLLOW = 0.45
LEAST = 0.4                     # a skin's share of light the renderer never goes below (render_mesh.cpp: hair, which is mostly its shine)


def add_arguments(parser):
    parser.add_argument("--people-relief", action="append", default=[], metavar="GLOB[=STRENGTH]",
                        help="these materials' relief maps lit into their colour pictures (h3x_people.py)")
    parser.add_argument("--people-smooth", action="append", default=[], metavar="GLOB",
                        help="the meshes with these materials get four triangles for one, on the curve of their normals")


def _strength(options, short):
    for item in getattr(options, "people_relief", None) or ():
        pattern, _, value = item.partition("=")
        if fnmatch.fnmatchcase(short.lower(), pattern.lower()):
            return float(value) if value else 1.0
    return None


# ---------- the meshes

class Mesh:
    """One mesh of a model: raw (its vertices as stored), P, N, UV, parts: [(material, [(subpart's place, triangles)], place)]."""


def _normal(words):
    import h3x_groundlight
    return h3x_groundlight.dhenn3(words)


def _triangles(np, indices, listed):
    if listed:
        return indices[:len(indices) // 3 * 3].reshape(-1, 3)
    out, run = [], 0
    for k in range(len(indices)):
        if indices[k] == 0xFFFF:
            run = 0
            continue
        run += 1
        if run >= 3:
            a, b, c = indices[k - 2], indices[k - 1], indices[k]
            if a != b and b != c and a != c:
                out.append((a, b, c) if run & 1 else (b, a, c))
    return np.array(out, np.int64).reshape(-1, 3)


def _models(m, geometries):
    """(tag, its s_render_geometry's place, Geometry, short names of its materials) for every model with data."""
    out = []
    for tag, group in sorted(m.tag_groups.items()):
        if group != "mode":
            continue
        try:
            at = m.at(m.tag_addresses[tag], 0x100)
            b = m.block(at + 0x48, 0x24)
            names = [m.tag_names.get(m.u32(b.offset(k) + 12) & 0xFFFF, "?").split(chr(92))[-1] for k in range(b.count)]
        except MapError:
            continue
        for g in geometries:
            for s in g.structures:
                if not g.problem and g.has_data and at <= s < at + 0x100:
                    out.append((tag, s, g, names))
    return out


def _read(np, m, g, s, index, data):
    r = Mesh()
    o = m.block(s + 4, 0x4C).offset(index)
    streams = struct.unpack_from(">8h", m.tags, o + 0x18)
    lists = struct.unpack_from(">2h", m.tags, o + 0x28)
    r.at, r.kind = o, m.tags[o + 0x2E]
    if r.kind not in (1, 2) or streams[0] < 0 or lists[0] < 0:
        return None
    r.vertex, r.index = g.vertex_buffers[streams[0]], g.index_buffers[lists[0]]
    if r.vertex.stride != (24 if r.kind == 1 else 32) or not r.vertex.count or r.vertex.offset is None or r.index.offset is None:
        return None
    box = m.block(s + 0x10, 0x2C)
    if not box.count:
        return None
    b = np.array(struct.unpack_from(">10f", m.tags, box.offset(0) + 4))
    r.low, r.high = b[0::2], b[1::2]
    r.raw = np.frombuffer(data, np.uint8, r.vertex.count * r.vertex.stride, r.vertex.offset).reshape(-1, r.vertex.stride).copy()
    q = r.raw[:, :12].copy().view(">u2").astype(np.float64) / 65535.0
    r.P = r.low[:3] + q[:, :3] * (r.high[:3] - r.low[:3])
    r.UV = r.low[3:] + q[:, 4:6] * (r.high[3:] - r.low[3:])
    r.N = _normal(r.raw[:, 12:16].copy().view(">u4")[:, 0])
    indices = np.frombuffer(data, ">u2", r.index.size // 2, r.index.offset).astype(np.int64)
    r.listed = r.index.count == 4 or m.tags[o + 0x30] == 3
    parts, subparts = m.block(o, 16), m.block(o + 12, 8)
    r.parts = []
    for k in range(parts.count):
        p = parts.offset(k)
        material, _, start, count, first, many = struct.unpack_from(">2h2H2h", m.tags, p)
        runs = []
        for j in range(first, first + many):
            q = subparts.offset(j)
            a, n = struct.unpack_from(">2H", m.tags, q)
            runs.append((q, _triangles(np, indices[a:a + n], r.listed)))
        if not many:
            runs.append((None, _triangles(np, indices[start:start + count], r.listed)))
        r.parts.append((material, runs, p))
    return r


# ---------- rounder

def _unit(np, v):
    return v / np.maximum(np.linalg.norm(v, axis=-1, keepdims=True), 1e-9)


def _curve(np, r, triangles):
    """{(a, b) of the vertices, a < b: the point between them}"""
    places = {}
    spot = np.array([places.setdefault(tuple(p), len(places)) for p in np.round(r.P / 1e-5).astype(np.int64)])
    edges = {}                          # an edge by its ends' places: [(vertex a, vertex b), one a triangle]
    for t in triangles:
        for a, b in ((t[0], t[1]), (t[1], t[2]), (t[2], t[0])):
            k = (spot[a], spot[b])
            edges.setdefault((min(k), max(k)), []).append((a, b) if k[0] <= k[1] else (b, a))
    where = np.zeros((len(places), 3))
    where[spot] = r.P
    hard, along = {}, {}
    for k, users in edges.items():
        sharp = len(users) != 2
        if not sharp:
            (a, b), (c, d) = users
            sharp = r.N[a] @ r.N[c] < 0.9 or r.N[b] @ r.N[d] < 0.9
        hard[k] = sharp
        if sharp:
            along.setdefault(k[0], []).append(k[1])
            along.setdefault(k[1], []).append(k[0])

    def beyond(here, other):            # the crease's next point past `here`, coming from `other`; None: it ends or turns
        ways = [w for w in along[here] if w != other]
        if len(ways) != 1:
            return None
        a, b = where[here] - where[other], where[ways[0]] - where[here]
        return ways[0] if a @ b > 0.5 * np.linalg.norm(a) * np.linalg.norm(b) else None

    out = {}
    for k, users in edges.items():
        p, q = where[k[0]], where[k[1]]
        middle = (p + q) / 2
        if hard[k]:
            before, after = beyond(k[0], k[1]), beyond(k[1], k[0])
            if before is not None and after is not None:
                middle = (9 * (p + q) - where[before] - where[after]) / 16
        else:
            n, o = _unit(np, r.N[users[0][0]] + r.N[users[1][0]]), _unit(np, r.N[users[0][1]] + r.N[users[1][1]])
            middle = middle + (((p - q) @ n) * n + ((q - p) @ o) * o) / 8 * 1.0
        longest = 0.2 * np.linalg.norm(p - q)
        bend = middle - (p + q) / 2
        size = np.linalg.norm(bend)
        if size > longest:
            middle = (p + q) / 2 + bend * (longest / size)
        for a, b in users:
            out[(min(a, b), max(a, b))] = middle
    return out


def _smooth_mesh(np, m, r):
    """Gives the mesh's buffers their new bytes; returns the tags' patches."""
    whole = np.concatenate([t for _, runs, _ in r.parts for _, t in runs])
    curve = _curve(np, r, whole)
    raw = [bytes(v) for v in r.raw]
    span = np.maximum(r.high[:3] - r.low[:3], 1e-9)
    made = {}

    def between(a, b):
        k = (min(a, b), max(a, b))
        if k in made:
            return made[k]
        p = np.clip((curve[k] - r.low[:3]) / span, 0, 1) * 65535.0 + 0.5
        va, vb = raw[a], raw[b]
        w = struct.unpack_from(">4H", va, 0)[3]
        uv = [(x + y + 1) >> 1 for x, y in zip(struct.unpack_from(">2H", va, 8), struct.unpack_from(">2H", vb, 8))]
        v = struct.pack(">6H", int(p[0]), int(p[1]), int(p[2]), w, *uv) + va[12:24]
        if len(va) == 32:
            share = {}
            for x in (va, vb):
                for node, weight in zip(x[24:28], x[28:32]):
                    if weight:
                        share[node] = share.get(node, 0) + weight
            best = sorted(share.items(), key=lambda e: (-e[1], e[0]))[:4]
            total = sum(e[1] for e in best) or 1
            weights = [int(255.0 * e[1] / total) for e in best]
            weights[0] += 255 - sum(weights)
            best = [e[0] for e in best]
            while len(best) < 4:
                best.append(0)
                weights.append(0)
            v += bytes(best) + bytes(weights)
        made[k] = len(raw)
        raw.append(v)
        return made[k]

    patches, indices = [], []
    for material, runs, place in r.parts:
        begin = len(indices)
        used = set()
        for sub, triangles in runs:
            if len(indices) > begin and not r.listed:
                indices.append(0xFFFF)
            start = len(indices)
            mine = set()
            for a, b, c in triangles.tolist():
                ab, bc, ca = between(a, b), between(b, c), between(c, a)
                if r.listed:
                    indices += [a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca]
                else:                   # (a, ab, ca) (ab, bc, ca) (ca, bc, c), then the corner at b
                    if len(indices) > start:
                        indices.append(0xFFFF)
                    indices += [a, ab, ca, bc, c, 0xFFFF, ab, b, bc]
                mine.update((a, b, c, ab, bc, ca))
            used |= mine
            if sub is not None:
                patches.append((sub, struct.pack(">2H", start, len(indices) - start)))
                patches.append((sub + 6, struct.pack(">H", len(mine))))
        patches.append((place + 4, struct.pack(">2H", begin, len(indices) - begin)))
        patches.append((place + 14, struct.pack(">H", len(used))))
    if len(indices) > 65535 or len(raw) > 65534:
        raise MapError("--people-smooth: a mesh with too many corners")
    r.vertex.fresh = b"".join(raw)
    r.vertex.count, r.vertex.size = len(raw), len(r.vertex.fresh)
    data = struct.pack(">%dH" % len(indices), *indices)
    r.index.fresh = data + bytes(-len(data) % 4)
    r.index.size = len(r.index.fresh)
    return patches, len(whole)


def smooth(m, geometries, primary_of, options, log):
    """The tags' patches; the buffers' new bytes are in Buffer.fresh (h3x_geometry.build and patches take them)."""
    wanted = [p.lower() for p in getattr(options, "people_smooth", None) or ()]
    if not wanted:
        return []
    import numpy as np
    patches, done = [], set()
    for tag, s, g, names in _models(m, geometries):
        if not any(fnmatch.fnmatchcase(n.lower(), p) for n in names for p in wanted):
            continue
        data = primary_of(g)
        if data is None:
            continue
        for k in range(m.block(s + 4, 0x4C).count):
            r = _read(np, m, g, s, k, data)
            if r is None or not any(0 <= p[0] < len(names) and any(fnmatch.fnmatchcase(names[p[0]].lower(), w) for w in wanted)
                                    for p in r.parts):
                continue
            key = (g.resource, r.vertex.index)
            if key in done or r.vertex.fresh or r.index.fresh:
                continue
            before = r.vertex.count
            more, count = _smooth_mesh(np, m, r)
            patches += more
            done.add(key)
            log(f"--people-smooth: {m.tag_names.get(tag, '?').split(chr(92))[-1]} mesh {k} "
                f"({', '.join(sorted({names[p[0]] for p in r.parts if 0 <= p[0] < len(names)}))}): {count} triangles -> {4 * count}, "
                f"{before} corners -> {r.vertex.count}")
    return patches


# ---------- people with many bones

BONES = 53                      # (the shaded programs' most: XR_MESH_SHADE_NODE_MAXIMUM of the renderer)


def bones(m, geometries, primary_of, log):
    """The renderer draws a part of more bones than its table holds in two windows, the first bones and the last. A triangle
    that needs both ends of the table (the corners of Truth's mouth: chest and jaw) fits neither and was left out: its corners
    give up the bones outside the window that costs them the least. The buffers' new bytes are in Buffer.fresh."""
    import numpy as np
    done = set()
    for tag, s, g, names in _models(m, geometries):
        maps = m.block(s + 0x4C, 12)
        meshes = m.block(s + 4, 0x4C)
        wide = [k for k in range(min(maps.count, meshes.count)) if m.u32(maps.offset(k)) > BONES]
        data = primary_of(g) if wide else None
        if data is None:
            continue
        for k in wide:
            r = _read(np, m, g, s, k, data)
            if r is None or r.kind != 2 or (g.resource, r.vertex.index) in done or r.vertex.fresh:
                continue
            done.add((g.resource, r.vertex.index))
            top, count, lost = m.u32(maps.offset(k)), 0, 0
            for _, runs, _ in r.parts:
                for corners in np.concatenate([t for _, t in runs]).tolist() if runs else ():
                    node, weight = r.raw[corners, 24:28].astype(int), r.raw[corners, 28:32].astype(int)
                    far = np.where((weight > 0) & (node >= BONES), weight, 0).sum(1)
                    near = np.where((weight > 0) & (node < top - BONES), weight, 0).sum(1)
                    if not far.any() or not near.any():
                        continue
                    first = far.sum() <= near.sum()
                    out = far if first else near
                    if out.max() > 128:
                        continue        # (more than half of a corner's hold: left as it is)
                    count, lost = count + 1, max(lost, int(out.max()))
                    for j, corner in enumerate(corners):
                        away = (node[j] >= BONES) if first else (node[j] < top - BONES)
                        kept = np.where(away, 0, weight[j])
                        new = (kept * 255.0 / kept.sum()).astype(int)
                        new[kept.argmax()] += 255 - new.sum()
                        r.raw[corner, 28:32] = new
                        r.raw[corner, 24:28] = np.where(new > 0, node[j], node[j][kept.argmax()])
            if count:
                r.vertex.fresh = r.raw.tobytes()
                r.vertex.size = len(r.vertex.fresh)
                log(f"bones: {m.tag_names.get(tag, '?').split(chr(92))[-1]} mesh {k}: {count} triangles needed both ends of its {top} "
                    f"bones; at most {lost * 100 // 255}% of a corner's hold moved")


# ---------- the light in the pictures

def _level(np, t, parts, level):
    """A 2D picture's level: (height, width, 4) as stored, 0 to 255, in the order red, green, blue, alpha."""
    import h3x_cut
    layout = h3x_textures.layout_of(t)
    part, address = layout.level_source(level, t.split)
    if parts[part] is None:
        return None
    w, h = max(t.width >> level, 1), max(t.height >> level, 1)
    code = h3x_native.SAME.get(t.d3d_format & 63, t.d3d_format & 63)
    image = pixels.decode(code, w, h, pixels.unswap(h3x_cut.read_level(layout, level, 0, parts[part], address), xenos.endian(t.d3d_format)))
    return np.array(image.planes, np.float32).reshape(-1, h, w).transpose(1, 2, 0) * (255.0 / ((1 << image.bits) - 1))


def _slopes(np, t, parts, size):
    """The relief's normals at about this size: along the picture (u, to the right), down it (v), out of it."""
    import h3x_groundlight
    level = 0
    while level + 1 < t.levels and (t.width >> (level + 1)) >= size[0]:
        level += 1
    xy = h3x_groundlight.relief(t, parts, level)
    u, v = xy[..., 1], xy[..., 0]       # (the first stored channel is the one down the picture)
    n = np.stack([u, v, np.sqrt(np.clip(1.0 - u * u - v * v, 0.02, 1.0))], -1)
    return _unit(np, _resize(np, n, size))


def _resize(np, a, size):
    """By areas when smaller, between the texels when larger. size: width, height."""
    for axis, target in ((1, size[0]), (0, size[1])):
        n = a.shape[axis]
        if n == target:
            continue
        a = np.moveaxis(a, axis, 0)
        if target < n:
            total = np.concatenate([np.zeros((1,) + a.shape[1:]), np.cumsum(a, 0)])
            at = np.arange(target + 1) * n / target
            low = np.floor(at).astype(int)
            f = (at - low).reshape((-1,) + (1,) * (a.ndim - 1))
            sums = total[low] * (1 - f) + total[np.minimum(low + 1, n)] * f
            a = (sums[1:] - sums[:-1]) * (target / n)
        else:
            at = np.clip((np.arange(target) + 0.5) * n / target - 0.5, 0, n - 1)
            low = np.floor(at).astype(int)
            f = (at - low).reshape((-1,) + (1,) * (a.ndim - 1))
            a = a[low] * (1 - f) + a[np.minimum(low + 1, n - 1)] * f
        a = np.moveaxis(a, 0, axis)
    return a


def _blur(np, a, s):
    r = int(3 * s + 1)
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / s) ** 2)
    k /= k.sum()
    for axis in (0, 1):
        p = np.pad(a, [(r, r) if x == axis else (0, 0) for x in (0, 1)], mode="edge")
        a = sum(k[j] * np.take(p, np.arange(a.shape[axis]) + j, axis) for j in range(2 * r + 1))
    return a


def _hollows(np, n):
    """-1 (deep in a fold) to 1 (on a ridge): the height the slopes describe, against its surroundings."""
    z = np.maximum(n[..., 2], 0.25)
    p, q = -n[..., 0] / z, -n[..., 1] / z
    h, w = p.shape
    p = np.block([[p, -p[:, ::-1]], [p[::-1], -p[::-1, ::-1]]])
    q = np.block([[q, q[:, ::-1]], [-q[::-1], -q[::-1, ::-1]]])
    u = np.fft.fftfreq(2 * w)[None] * 2 * np.pi
    v = np.fft.fftfreq(2 * h)[:, None] * 2 * np.pi
    d = u * u + v * v
    d[0, 0] = 1
    f = (-1j * u * np.fft.fft2(p) - 1j * v * np.fft.fft2(q)) / d
    f[0, 0] = 0
    height = np.real(np.fft.ifft2(f))[:h, :w]
    k = w / 384.0
    return sum(np.tanh((height - _blur(np, height, s * k)) / (0.35 * s * k)) for s in (2, 5, 12)) / 3


def _frames(np, meshes, size):
    """Where each texel lies on the models: (covered, along u, along v, out of it), from the triangles that show it."""
    w, h = size
    frame = np.zeros((h, w, 3, 3))
    seen = np.zeros((h, w))
    for r, triangles in meshes:
        for t in triangles.tolist():
            uv = r.UV[t] * (w, h)
            uv = uv - np.floor(uv.mean(0) / (w, h)) * (w, h)
            a, b = uv[1] - uv[0], uv[2] - uv[0]
            area = a[0] * b[1] - a[1] * b[0]
            if abs(area) < 1e-9:
                continue
            p, q = r.P[t[1]] - r.P[t[0]], r.P[t[2]] - r.P[t[0]]
            across, down = (p * b[1] - q * a[1]) / area, (q * a[0] - p * b[0]) / area
            x0, y0 = np.floor(uv.min(0) - 0.5).astype(int)
            x1, y1 = np.ceil(uv.max(0) + 0.5).astype(int)
            if x1 - x0 > w or y1 - y0 > h:
                continue
            x, y = np.meshgrid(np.arange(x0, x1 + 1), np.arange(y0, y1 + 1))
            dx, dy = x + 0.5 - uv[0, 0], y + 0.5 - uv[0, 1]
            s1, s2 = (dx * b[1] - dy * b[0]) / area, (a[0] * dy - a[1] * dx) / area
            edge = 0.7 * (abs(a).sum() + abs(b).sum()) / abs(area) * 0.5
            inside = (s1 >= -edge) & (s2 >= -edge) & (s1 + s2 <= 1 + edge)
            if not inside.any():
                continue
            s1, s2 = np.clip(s1[inside], 0, 1), np.clip(s2[inside], 0, 1)
            n = _unit(np, r.N[t[0]] * (1 - s1 - s2)[:, None] + r.N[t[1]] * s1[:, None] + r.N[t[2]] * s2[:, None])
            u = _unit(np, across - n * (n @ across)[:, None])
            v = _unit(np, down - n * (n @ down)[:, None])
            at = (y[inside] % h, x[inside] % w)
            same = (frame[at][:, 2] * n).sum(1) >= 0        # (two-sided hair: its other side's triangles would undo the first's)
            at, u, v, n = (at[0][same], at[1][same]), u[same], v[same], n[same]
            np.add.at(frame, at, np.stack([u, v, n], 1))
            np.add.at(seen, at, 1)
    return seen > 0, _unit(np, frame)


LIT_MAPS = ("bump_map", "subsurface_map", "specular_map", "occlusion_parameter_map", "self_illum_map")     # (what _lit reads)
STEP = 1                        # (a new number when the light of this step changes: the kept levels are old then)


class _Work:
    """What a picture needs, worked out when its first level is painted; painted levels are kept in the folder
    H3X_PEOPLE_CACHE (the same people stand in most levels of the campaign, and in both consoles' maps). args: _lit's.
    It can go to another process (h3x_many.py): with it go the stored bytes of the maps it reads, and of the meshes
    only what _frames asks for."""

    def __init__(self, key, args, data_of, log):
        self.key, self.args, self.data_of, self.log, self.made = key, args, data_of, log, None

    def light(self):
        if self.made is None:
            import numpy as np
            self.made, self.args = _lit(np, *self.args, self.data_of, self.log), None
        return self.made

    def __getstate__(self):
        if self.args is None:
            return self.key, None, None, self.made
        t, short, strength, skin, maps, values, meshes = self.args
        plain, data, light = {}, _Data(), {}
        for name in LIT_MAPS:
            if name in maps:
                other = copy.copy(maps[name][0])
                other.people = other.relief = None
                plain[name], data[other.tag, other.image] = (other, None), self.data_of(maps[name][0])
        for r, _ in meshes:
            if id(r) not in light:
                light[id(r)] = _Mesh(r.P, r.UV, r.N)
        return self.key, (t, short, strength, skin, plain, values, [(light[id(r)], triangles) for r, triangles in meshes]), data, None

    def __setstate__(self, state):
        self.key, self.args, self.data_of, self.made = state
        self.log = lambda line: None


class _Data(dict):
    """The stored bytes of some textures, asked for as prepare's data_of."""

    def __call__(self, t):
        return self[t.tag, t.image]


class _Mesh:
    __slots__ = ("P", "UV", "N")

    def __init__(self, P, UV, N):
        self.P, self.UV, self.N = P, UV, N


def _key(t, strength, skin, maps, values, meshes, data_of):
    h = hashlib.sha1(repr((STEP, EVEN, HOLLOW, LEAST, LIGHT, t.d3d_format, t.width, t.height, bool(getattr(t, "to_display", False)), strength, skin,
                           sorted(values.items()))).encode())
    for name in ("bump_map",) + (("subsurface_map", "specular_map", "occlusion_parameter_map", "self_illum_map") if skin else ()):
        if name in maps:
            other = maps[name][0]
            h.update(repr((name, other.d3d_format, other.width, other.height, other.levels)).encode())
            for data in data_of(other):
                h.update(b"-" if data is None else data)
    for r, triangles in meshes:
        for a in (r.P, r.UV, r.N, triangles):
            h.update(a.tobytes())
    return h.hexdigest()


def _kept(work, level, blocks):
    folder = os.environ.get("H3X_PEOPLE_CACHE")
    return os.path.join(folder, hashlib.sha1(f"{work.key} {level} ".encode() + blocks).hexdigest()) if folder else None


def prepare(m, textures, parts, retail, options, log):
    """Gives the pictures what paint() needs (texture.people: {level: (a factor a texel, what is added)}, in linear light)."""
    if not getattr(options, "people_relief", None):
        return
    import numpy as np
    import h3x_terrain
    by_tag = {}
    for t in textures:
        by_tag.setdefault(t.tag, {})[t.image] = t
    by_segment = {(part.segment, part.tier): part for part in parts}
    # (where each lies on the retail pages: a part's own numbers change when its picture is cut, and _lit works later)
    places = {key: (part.page, part.offset, part.length) for key, part in by_segment.items()}
    names_of = h3x_terrain.template_names(m)
    numbers_of = _constant_names(m)

    def data_of(t):
        found = []
        for tier in (0, 1):
            page, offset, length = places.get((t.record["segment"], tier), (None, 0, 0))
            found.append(retail.page(page)[offset:offset + length] if page is not None else None)
        return tuple(found)

    found = {}                          # picture's tag: [(material's tag, short name, its maps, its numbers, skin)]
    for tag, group in sorted(m.tag_groups.items(), key=lambda e: m.tag_names.get(e[0], "")):
        if group != "rmsh":
            continue
        top = m.at(m.tag_addresses[tag], 0x34)
        post = m.block(top + 0x28, 0x84)
        if not post.count:
            continue
        chosen = m.block(top + 0x10, 2)
        model = struct.unpack_from(">h", m.tags, chosen.offset(4))[0] if chosen.count > 4 else 0
        at = post.at
        entries, constants = m.block(at + 0x10, 0x18), m.block(at + 0x1C, 0x10)
        template = m.u32(at + 12) & 0xFFFF
        names, numbers = names_of.get(template, []), numbers_of.get(template, [])
        maps = {}
        for i in range(min(entries.count, len(names))):
            e = entries.offset(i)
            handle, constant = m.u32(e + 12), m.tags[e + 0x15]
            t = by_tag.get(handle & 0xFFFF, {}).get(struct.unpack_from(">H", m.tags, e + 0x10)[0]) if handle != 0xFFFFFFFF else None
            if t is not None and t.type == 0 and t.pair_index is None and (t.record["segment"], 0) in by_segment:
                maps[names[i]] = (t, struct.unpack_from(">4f", m.tags, constants.offset(constant)) if constant < constants.count else None)
        if "base_map" in maps:
            values = {numbers[i]: struct.unpack_from(">4f", m.tags, constants.offset(i)) for i in range(min(constants.count, len(numbers)))}
            found.setdefault(maps["base_map"][0].tag, []).append((tag, m.tag_names.get(tag, "?").split(chr(92))[-1], maps, values, model == 6))
    models = None
    for picture, users in found.items():
        chief = next(((u, _strength(options, u[1])) for u in users if _strength(options, u[1]) is not None), None)
        if chief is None:
            continue
        (tag, short, maps, values, skin), strength = chief
        t, relief = maps["base_map"][0], maps.get("bump_map")
        if relief is None or relief[1] != maps["base_map"][1] or max(relief[0].width, relief[0].height) <= 4 or \
                xenos.texture_format(relief[0].d3d_format) not in (49, 60) or h3x_native.channels(t.d3d_format) is None or \
                getattr(t, "people", None) is not None:
            continue
        if models is None:
            models = [(s, g, names, retail.part(by_segment[(g.record["segment"], 0)]))
                      for _, s, g, names in _models(m, h3x_geometry.collect(m)) if (g.record["segment"], 0) in by_segment]
        mine = {u[1] for u in users}
        meshes = []
        for s, g, names, data in models:
            if data is None or not mine & set(names):
                continue
            for k in range(m.block(s + 4, 0x4C).count):
                r = _read(np, m, g, s, k, data)
                for material, runs, _ in r.parts if r else ():
                    if 0 <= material < len(names) and names[material] in mine:
                        meshes += [(r, triangles) for _, triangles in runs if len(triangles)]
        t.people = _Work(_key(t, strength, skin, maps, values, meshes, data_of),
                         (t, short, strength, skin, maps, values, meshes), data_of, log)


def _lit(np, t, short, strength, skin, maps, values, meshes, data_of, log):
    """(a factor a texel, what is added or None) of one picture, in linear light."""
    relief = maps["bump_map"]
    size = (t.width, t.height)
    n = _slopes(np, relief[0], data_of(relief[0]), size)
    hollow = _hollows(np, n)
    covered, frame = _frames(np, meshes, size)
    light = np.array(LIGHT) / np.linalg.norm(LIGHT)

    def lit(facing):
        return EVEN + (1 - EVEN) * ((facing + 1) / 2) ** 1.5
    world = _unit(np, (n[..., None] * frame).sum(2))
    factor = np.where(covered, lit(world @ light) / lit(frame[:, :, 2] @ light), 1.0) ** (1.6 * strength)
    factor = np.clip(factor * (1 + HOLLOW * strength * hollow), 0.3, 1.8)
    if covered.any():
        factor /= factor[covered].mean()
    added = None
    if skin:
        added = np.zeros((size[1], size[0], 3))
        under, shine = maps.get("subsurface_map"), maps.get("specular_map")
        number = lambda name, other: np.array(values.get(name, other)[:3])
        final = number("final_tint", (1, 1, 1))
        even = values.get("ambient_coefficient", (0,))[0]
        own = np.clip(number("diffuse_tint", (1, 1, 1)) * values.get("diffuse_coefficient", (1,))[0] + even, 0.0, 1.0)
        tint = np.maximum(own, LEAST)
        colour = np.maximum(number("albedo_color", (1, 1, 1)), 0.05)

        def linear(texture):
            a = _level(np, texture, data_of(texture), 0)
            return None if a is None else _resize(np, (_colours(np, texture, a) / 255.0) ** 2.2, size)
        if under and max(under[0].width, under[0].height) > 4:
            glow = linear(under[0])
            if glow is not None:
                added += glow * number("subsurface_tint", (0, 0, 0)) * values.get("subsurface_coefficient", (0,))[0] * 0.8 * \
                    (factor ** 0.5)[..., None]
        if shine and max(shine[0].width, shine[0].height) > 4:
            gloss = linear(shine[0])
            half = _unit(np, light + np.array((1.0, 0, 0)))
            share = min(1.25 * (values.get("analytical_specular_coefficient", (0,))[0] + values.get("area_specular_coefficient", (0.2,))[0]), 1.0)
            power = max(values.get("specular_power", (12,))[0], 2.0)
            if gloss is not None:       # (a hair's gloss map is a rash of single bright texels)
                gloss = np.stack([_blur(np, gloss[..., k], 2.5 * size[0] / 384.0) for k in range(3)], -1)
                added += 0.8 * gloss * number("specular_tint", (1, 1, 1)) * (share * strength * np.clip(_unit(np, world + 1.5 * frame[:, :, 2]) @ half, 0, 1) ** power * covered)[..., None]
        # (the Sergeant's cigar: nothing under it but where its occlusion map is white, the burning end, which glows red; the leaf is dark)
        shut = maps.get("occlusion_parameter_map")
        if shut and max(shut[0].width, shut[0].height) > 4 and not (under and max(under[0].width, under[0].height) > 4):
            a = _level(np, shut[0], data_of(shut[0]), 0)
            if a is not None:
                open_ = _resize(np, _colours(np, shut[0], a)[..., 0] / 255.0, size)
                factor = factor * (0.45 + 0.55 * open_)
                ember = maps.get("self_illum_map")
                if ember and max(ember[0].width, ember[0].height) > 4:
                    glow = _blur(np, _resize(np, _colours(np, ember[0], _level(np, ember[0], data_of(ember[0]), 0)).max(-1), size), size[0] / 10.0)
                    open_ = open_ * np.clip(4 * glow / max(glow.max(), 1e-9), 0, 1)
                factor = factor * (1 - 0.7 * open_)
                added += open_[..., None] * (number("subsurface_tint", (0, 0, 0)) * values.get("subsurface_coefficient", (0,))[0] +
                                             0.6 * number("self_illum_color", (0, 0, 0)))
        added = added * final / (tint * colour)
        factor = factor[..., None] * final * own / tint
    else:
        factor = factor[..., None] * np.ones(3)
    some = factor[covered] if covered.any() else factor.reshape(-1, 3)
    log(f"--people-relief {short}: {t.tag_name.split(chr(92))[-1]} {t.width}x{t.height} lit through "
        f"{relief[0].tag_name.split(chr(92))[-1]}, {sum(len(x[1]) for x in meshes)} triangles, {100.0 * covered.mean():.0f}% of it seen: "
        f"times {np.percentile(some, 5):.2f} to {np.percentile(some, 95):.2f}" + (", skin" if skin else ""))
    return factor, added


def _constant_names(m):
    """{a template's tag: the names of its numbers, in order}"""
    import h3x_terrain
    return h3x_terrain.template_names(m, 0x48)


def _colours(np, t, a):
    order = h3x_native.channels(t.d3d_format)
    return np.stack([a[..., c] if c < a.shape[2] else np.full(a.shape[:2], 255.0) for c in order[:3]], -1)


def paint(t, level, blocks):
    """A retail level's stored blocks with the light in them (h3x_cut.build)."""
    made = getattr(t, "people", None)
    if made is None:
        return blocks
    kept = _kept(made, level, bytes(blocks))
    if kept and os.path.exists(kept):
        with open(kept, "rb") as f:
            return f.read()
    import numpy as np
    factor, added = made.light()
    code = h3x_native.SAME.get(t.d3d_format & 63, t.d3d_format & 63)
    endian = xenos.endian(t.d3d_format)
    w, h = max(t.width >> level, 1), max(t.height >> level, 1)
    image = pixels.decode(code, w, h, pixels.unswap(blocks, endian))
    top = float((1 << image.bits) - 1)
    power = 1.0 if getattr(t, "to_display", False) else 2.2
    order = h3x_native.channels(t.d3d_format)[:3]
    planes = list(image.planes)
    f = _resize(np, factor, (w, h))
    more = None if added is None else _resize(np, added, (w, h))
    for k, c in enumerate(order):
        if c > 3:
            continue
        v = (np.array(image.planes[c], np.float64).reshape(h, w) / top) ** power * f[..., k]
        if more is not None:
            v = v + more[..., k]
        planes[c] = np.rint(np.clip(v, 0, 1) ** (1.0 / power) * top).astype(int).reshape(-1).tolist()
    out = pixels.unswap(pixels.encode(code, pixels.Image(w, h, planes, image.bits)), endian)
    if kept:
        os.makedirs(os.path.dirname(kept), exist_ok=True)
        with open(f"{kept}.{os.getpid()}", "wb") as f:
            f.write(out)
        os.replace(f"{kept}.{os.getpid()}", kept)
    return out
