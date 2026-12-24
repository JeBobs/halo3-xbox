#!/usr/bin/env python3
"""Fewer triangles for the models of a 64 MB map (h3x_resources.py --geometry-reduce; h3x_geometry.py calls it).

After Sunder's edge collapse (Tools/Cook/Import/MeshLODGenerator.cpp: quadric error, pinned borders, the link
condition, triangles that must not turn over), fitted to Halo's packed vertices:

  - a point only ever moves onto its neighbour, so every vertex that stays is a retail vertex, byte for byte: nothing
    is averaged or packed again, and the model's bounds and nodes stay as they are;
  - points are what has one position. Halo splits a vertex along texture seams and hard edges (Sunder pins every such
    border, which leaves a Halo model 7% of its vertices to work with): here all vertices of a point move together, each
    onto the one across the same edge, or the point stays. So a seam gets shorter along itself and never opens;
  - no fixed share of the triangles: a point goes only if the surface left where it was is within the limit (a share
    of the model's diagonal: what is large is looked at from further away), with the texture within UV_LIMIT of its
    place and the bones' weights within WEIGHT_LIMIT.

An edge of one triangle, or of three, pins its points; so does the edge between two parts (materials), except along it.

    h3x_reduce.py            checks itself
"""

import bisect
import heapq
import math
import struct
from collections import defaultdict

UV_LIMIT = 0.012        # of the texture's width (a 64 MB map's model textures have 64 texels)
WEIGHT_LIMIT = 0.35     # of the weights' sum, that may lie on other bones
TURN = 0.85             # the least cosine between a triangle's normal before and after
SKINNED = 0.5           # of the limit, for a character: rounder, and looked at from nearer than a vehicle
KEEP = 0.6              # of a mesh's triangles stay at least (a Brute has only 2,658: at 0.35 its arms were angular)
SURFACE = 0.9, 1.05     # of a mesh's area: one that would have less or more stays whole (a small piece of a large model)


def _plane(a, b, c):
    """The unit normal of a triangle and twice its area."""
    ux, uy, uz = b[0] - a[0], b[1] - a[1], b[2] - a[2]
    vx, vy, vz = c[0] - a[0], c[1] - a[1], c[2] - a[2]
    x, y, z = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
    area = math.sqrt(x * x + y * y + z * z)
    return (x / area, y / area, z / area, area) if area > 1e-14 else (0.0, 0.0, 0.0, 0.0)


def _within(p, a, b, c):
    """The weights of a triangle's corners at the point of it nearest p's foot, and how far outside p's foot is."""
    ux, uy, uz = b[0] - a[0], b[1] - a[1], b[2] - a[2]
    vx, vy, vz = c[0] - a[0], c[1] - a[1], c[2] - a[2]
    wx, wy, wz = p[0] - a[0], p[1] - a[1], p[2] - a[2]
    uu, uv, vv = ux * ux + uy * uy + uz * uz, ux * vx + uy * vy + uz * vz, vx * vx + vy * vy + vz * vz
    wu, wv = wx * ux + wy * uy + wz * uz, wx * vx + wy * vy + wz * vz
    d = uu * vv - uv * uv
    if d <= 1e-30:
        return None
    s, t = (vv * wu - uv * wv) / d, (uu * wv - uv * wu) / d
    outside = max(-s, -t, s + t - 1.0, 0.0)
    if outside:
        s, t = max(s, 0.0), max(t, 0.0)
        if s + t > 1.0:
            s, t = s / (s + t), t / (s + t)
    return outside, 1.0 - s - t, s, t


def collapse(points, vertex_point, uvs, weights, triangles, parts, limit):
    """triangles: [a, b, c] of vertices (changed in place; None: gone). points: a position each; vertex_point: every
    vertex' point; uvs, weights ({bone: share} or None) of every vertex; parts: every triangle's material."""
    around, quadric, limit2 = defaultdict(set), {}, limit * limit
    for t, tri in enumerate(triangles):
        a, b, c = (vertex_point[v] for v in tri)
        x, y, z, area = _plane(points[a], points[b], points[c])
        d = -(x * points[a][0] + y * points[a][1] + z * points[a][2])
        planes = (x * x, x * y, x * z, x * d, y * y, y * z, y * d, z * z, z * d, d * d, 1.0)
        for p in (a, b, c):
            around[p].add(t)
            q = quadric.setdefault(p, [0.0] * 11)
            for k in range(11):
                q[k] += planes[k] * area
    version, heap = dict.fromkeys(around, 0), []

    def neighbours(p):
        """{neighbouring point: the triangles of p it is in}"""
        out = defaultdict(int)
        for t in around[p]:
            for v in triangles[t]:
                n = vertex_point[v]
                if n != p:
                    out[n] += 1
        return out

    def push(p, q):
        x, y, z = points[q]
        a, b = quadric[p], quadric[q]
        weight = a[10] + b[10]
        if weight <= 0.0:
            return
        error = ((a[0] + b[0]) * x * x + (a[4] + b[4]) * y * y + (a[7] + b[7]) * z * z + a[9] + b[9] + 2.0 * (
            (a[1] + b[1]) * x * y + (a[2] + b[2]) * x * z + (a[3] + b[3]) * x + (a[5] + b[5]) * y * z +
            (a[6] + b[6]) * y + (a[8] + b[8]) * z)) / weight
        if error <= limit2:
            px, py, pz = points[p]
            length = (px - x) ** 2 + (py - y) ** 2 + (pz - z) ** 2
            heapq.heappush(heap, (max(error, 0.0) + 1e-4 * length, p, q, version[p], version[q]))

    def move(p, q):
        """{(a vertex of p, the part it is drawn in): the vertex of q it becomes}, or None where p has to stay."""
        ring = neighbours(p)
        if ring.get(q) != 2 or any(n != 2 for n in ring.values()):
            return None
        if sum(1 for n in neighbours(q) if n in ring) != 2:
            return None
        onto, rest = {}, []
        for t in around[p]:
            tri = triangles[t]
            own = other = None
            for v in tri:
                n = vertex_point[v]
                if n == p:
                    own = v
                elif n == q:
                    other = v
            if other is None:
                rest.append((t, own))
            elif onto.setdefault((own, parts[t]), other) != other:
                return None
        here, there = points[p], points[q]
        best = {}
        for t, own in rest:
            corner = own, parts[t]
            if corner not in onto:
                return None
            tri = triangles[t]
            k = tri.index(own)
            b, c = tri[k - 2], tri[k - 1]
            pb, pc = points[vertex_point[b]], points[vertex_point[c]]
            x, y, z, area = _plane(here, pb, pc)
            nx, ny, nz, after = _plane(there, pb, pc)
            if after <= 0.015 * area or area and x * nx + y * ny + z * nz < TURN:
                return None
            place = _within(here, there, pb, pc)
            if place and (corner not in best or place[0] < best[corner][0][0]):
                best[corner] = (place, b, c, pb, pc)
        for corner, ((_, i, j, k), b, c, pb, pc) in best.items():
            own, a = corner[0], onto[corner]
            if sum((i * there[n] + j * pb[n] + k * pc[n] - here[n]) ** 2 for n in range(3)) > limit2:
                return None
            if any(abs(i * uvs[a][n] + j * uvs[b][n] + k * uvs[c][n] - uvs[own][n]) > UV_LIMIT for n in (0, 1)):
                return None
            if weights:
                left = dict(weights[own])
                for v, share in ((a, i), (b, j), (c, k)):
                    for bone, w in weights[v].items():
                        left[bone] = left.get(bone, 0.0) - share * w
                if sum(map(abs, left.values())) > 2.0 * WEIGHT_LIMIT:
                    return None
        return onto

    for p in list(around):
        for n in neighbours(p):
            push(p, n)
    alive, least = len(triangles), int(KEEP * len(triangles))
    while heap and alive > least:
        _, p, q, vp, vq = heapq.heappop(heap)
        if version.get(p) != vp or version.get(q) != vq:
            continue
        onto = move(p, q)
        if onto is None:
            continue
        for t in around.pop(p):
            tri = triangles[t]
            if any(vertex_point[v] == q for v in tri):
                for v in tri:
                    if vertex_point[v] != p:
                        around[vertex_point[v]].discard(t)
                triangles[t] = None
                alive -= 1
            else:
                triangles[t] = [onto.get((v, parts[t]), v) for v in tri]
                around[q].add(t)
        a, b = quadric[q], quadric.pop(p)
        for k in range(11):
            a[k] += b[k]
        del version[p]
        version[q] += 1
        for n in neighbours(q):
            push(n, q)
            push(q, n)


def strips(triangles):
    """Triangles as strips, in about their order: each starts at the first triangle left and goes the longest of the
    three ways; its first triangle keeps its winding."""
    edges = defaultdict(list)
    for t, (a, b, c) in enumerate(triangles):
        for e in ((a, b), (b, c), (c, a)):
            edges[e].append(t)
    used = [False] * len(triangles)

    def grow(a, b, c, first):
        strip, taken = [a, b, c], [first]
        seen = {first}
        while True:
            # (the next triangle has the strip's last edge the way this one's place in the strip turns it)
            x, y = strip[-2], strip[-1]
            e = (y, x) if len(strip) & 1 else (x, y)
            for t in edges.get(e, ()):
                if not used[t] and t not in seen:
                    break
            else:
                return strip, taken
            seen.add(t)
            taken.append(t)
            strip.append(next(v for v in triangles[t] if v not in (x, y)))

    out = []
    for t, (a, b, c) in enumerate(triangles):
        if used[t]:
            continue
        strip, taken = max((grow(*turn, t) for turn in ((a, b, c), (b, c, a), (c, a, b))), key=lambda s: len(s[1]))
        for k in taken:
            used[k] = True
        out.append(strip)
    return out


def _placed(indices):
    """(where in the strip it starts, the triangle), of those that have an area to draw, their windings all one way."""
    for k in range(len(indices) - 2):
        a, b, c = indices[k:k + 3]
        if a != b and b != c and a != c:
            yield k, [b, a, c] if k & 1 else [a, b, c]


def triangles_of(indices):
    return [triangle for _, triangle in _placed(indices)]


def _joined(runs, first):
    """Strips in one, with triangles of no area between them; each at an even place from the part's start."""
    out = list(first)
    for strip in runs:
        if out:
            out += [out[-1], strip[0]]
            if len(out) & 1:
                out.append(strip[0])
        out += strip
    return out


def reduce_mesh(job):
    """job: (vertices, stride, bounds, indices, parts, share). vertices: retail bytes, rigid (24) or skinned (32);
    bounds: the ten floats of the model's compression; parts: [(start, count, [(start, count) of its subparts])] in
    the index buffer, a strip without restarts. Returns (indices, parts) of the same shape, or None: as it is."""
    data, stride, bounds, indices, parts, share = job
    limit = share * math.dist(bounds[0:6:2], bounds[1:6:2]) * (SKINNED if stride == 32 else 1.0)
    if 0xFFFF in indices or len(indices) < 64:
        return None
    count = len(data) // stride
    numbers = struct.unpack(f">{len(data) // 2}H", data)
    half = stride // 2
    scale = [(bounds[2 * k + 1] - bounds[2 * k]) / 65535.0 for k in range(5)]
    seen, points, vertex_point = {}, [], []
    uvs = [(numbers[v * half + 4] * scale[3], numbers[v * half + 5] * scale[4]) for v in range(count)]
    for v in range(count):
        at = numbers[v * half:v * half + 3]
        p = seen.setdefault(at, len(points))
        if p == len(points):
            points.append(tuple(bounds[2 * k] + at[k] * scale[k] for k in range(3)))
        vertex_point.append(p)
    weights = None
    if stride == 32:
        weights = []
        for v in range(count):
            shares = defaultdict(float)
            total = sum(data[v * stride + 28:v * stride + 32]) or 1
            for k in range(4):
                if data[v * stride + 28 + k]:
                    shares[data[v * stride + 24 + k]] += data[v * stride + 28 + k] / total
            weights.append(dict(shares))
    # each part is one strip, that may go on across its subparts: a triangle is the subpart's it starts in. (owner: the
    # part, and the subpart in it; the last: what lies after them all)
    triangles, owners = [], []
    for k, (start, length, ranges) in enumerate(parts):
        begins = [first - start for first, _ in ranges]
        if begins != sorted(begins) or any(first < 0 for first in begins):
            return None
        end = sum(ranges[-1]) - start if ranges else 0
        for at, triangle in _placed(indices[start:start + length]):
            triangles.append(triangle)
            owners.append((k, len(ranges) if at >= end else max(0, bisect.bisect_right(begins, at) - 1)))
    # a triangle whose corners are two points has no area either
    flat = [len({vertex_point[v] for v in tri}) < 3 for tri in triangles]
    triangles = [tri for tri, gone in zip(triangles, flat) if not gone]
    owners = [owner for owner, gone in zip(owners, flat) if not gone]
    before, area = len(triangles), sum(_plane(*(points[vertex_point[v]] for v in tri))[3] for tri in triangles)
    collapse(points, vertex_point, uvs, weights, triangles, [k for k, _ in owners], limit)
    left = sum(_plane(*(points[vertex_point[v]] for v in tri))[3] for tri in triangles if tri)
    if not SURFACE[0] * area <= left <= SURFACE[1] * area:
        return None
    groups = defaultdict(list)
    for tri, owner in zip(triangles, owners):
        if tri:
            groups[owner].append(tuple(tri))
    out, places = [], []
    for k, (_, _, ranges) in enumerate(parts):
        whole, inner = [], []
        for j in range(len(ranges) + 1):
            runs = strips(groups[k, j]) if (k, j) in groups else []
            if runs and whole:
                # (the joint belongs to the subpart before it, so that neighbours are drawn as one)
                joint = [whole[-1], runs[0][0]]
                whole += joint + ([runs[0][0]] if len(whole) & 1 else [])
                for pair in reversed(inner):
                    if pair[1]:
                        pair[1] = len(whole) - pair[0]
                        break
                    pair[0] = len(whole)        # (one that has no triangle left)
            start = len(whole)
            for strip in runs:
                whole = _joined([strip], whole) if len(whole) > start else whole + strip
            if j < len(ranges):
                inner.append([start, len(whole) - start])
        places.append((len(out), len(whole), [(len(out) + a, n) for a, n in inner]))
        out += whole
    if len(out) >= len(indices) or sum(map(len, groups.values())) == before:
        return None
    return out, places


def _area(job, indices, parts):
    """The sum of the triangles' areas, for each part. Only for the check."""
    data, stride, bounds, *_ = job
    size = [(bounds[2 * k + 1] - bounds[2 * k]) / 65535.0 for k in range(3)]
    corner = [tuple(struct.unpack_from(">H", data, v * stride + 2 * k)[0] * size[k] for k in range(3))
              for v in range(len(data) // stride)]
    out = []
    for start, count, _ in parts:
        total = 0.0
        for tri in triangles_of(indices[start:start + count]):
            total += _plane(*(corner[v] for v in tri))[3] / 2
        out.append(total)
    return out


def demo():
    """A bent sheet of 33 x 33 points with a texture seam down its middle and two parts: most of it goes, the border,
    the seam and the parts' areas stay, and every index names a vertex of the right side of the seam."""
    side = 33
    vertices, number = [], {}
    for y in range(side):
        for x in range(side):
            for half in ((0,) if x < 16 else (1,) if x > 16 else (0, 1)):
                number[x, y, half] = len(vertices)
                height = 20000 if y < 16 else 20000 + (y - 16) * 900      # (a fold along y = 16)
                vertices.append(struct.pack(">8H", x * 2047, y * 2047, height, 0, (x + half * 3) * 1500, y * 1500, 0, 0) + bytes(8))
    parts, indices = [], []
    for top, bottom in ((0, 16), (16, 32)):
        tris = []
        for y in range(top, bottom):
            for x in range(side - 1):
                h = 0 if x < 16 else 1
                a, b, c, d = number[x, y, h], number[x + 1, y, h], number[x, y + 1, h], number[x + 1, y + 1, h]
                tris += [(a, b, c), (b, d, c)]
        cut = len(tris) // 2
        start, ranges = len(indices), []
        for some in (tris[:cut], tris[cut:]):
            runs = _joined(strips(some), [])
            if len(indices) - start:
                indices += [indices[-1], runs[0]] + ([runs[0]] if (len(indices) - start) & 1 else [])
            ranges.append((len(indices), len(runs)))
            indices += runs
        parts.append((start, len(indices) - start, ranges))
        turned = lambda some: sorted(t[t.index(min(t)):] + t[:t.index(min(t))] for t in map(tuple, some))   # noqa: E731
        assert turned(triangles_of(indices[start:])) == turned(tris), "strips lose or turn triangles"
    job = (b"".join(vertices), 24, [0, 1, 0, 1, 0, 1, 0, 1, 0, 1], indices, parts, 0.002)
    out, places = reduce_mesh(job)
    before, after = (sum(len(triangles_of(i[a:a + n])) for a, n, _ in p) for i, p in ((indices, parts), (out, places)))
    assert after <= before * (KEEP + 0.01), (before, after)
    for a, b in zip(_area(job, indices, parts), _area(job, out, places)):
        assert abs(a - b) < 1e-3 * a, "a part's surface changed"
    for (start, count, ranges) in places:
        whole = sorted(map(sorted, triangles_of(out[start:start + count])))
        pieces = [t for a, n in ranges for t in triangles_of(out[a:a + n])]
        assert whole == sorted(map(sorted, pieces)), "a part is not its subparts"
        assert all((a - start) % 2 == 0 for a, _ in ranges), "a subpart's winding"
    right = {v for (x, y, h), v in number.items() if h}
    for start, count, _ in places:
        assert all(len({v in right for v in t}) == 1 for t in triangles_of(out[start:start + count])), "across the seam"
    print(f"ok: {before} -> {after} triangles, {len(indices)} -> {len(out)} indices")


if __name__ == "__main__":
    demo()
