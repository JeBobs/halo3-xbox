#!/usr/bin/env python3
"""The render geometry of a Halo 3 map as the converter sees it, and the vertex data the original Xbox never
reads taken out of it (H3X_GEOMETRY.md has the survey of the game's code that says what is safe, and why).

    h3x_geometry.py <map> [--geometry-strip CLASSES] [--geometry-light-words N[,N]] [--list]

prints what would become of every vertex buffer; it reads no resource page and writes nothing. The converter
(h3x_resources.py) calls the functions below as it calls h3x_cut.py's for textures:

    geometries = h3x_geometry.collect(m)                # every render geometry resource, its buffers and their users
    strips = h3x_geometry.plan(m, geometries, options)  # one Strip a resource; .method None: left as it is
    data = h3x_geometry.build(strip, primary)           # the new primary part of a strip whose .method is "strip"
    tag_patches += h3x_geometry.patches(m, strip)       # [(offset in the tags, bytes)], for "strip" and "tables"
    h3x_geometry.summary(strips, required, log)

or all of it at once, in the shape of h3x_resources.cut_textures: strips, tag_patches = h3x_geometry.apply(m, parts,
retail, options, log). options is any object (the converter's argparse namespace: add_arguments() adds the two
switches); what it lacks takes the defaults.

Layouts (the Xbox 360's, big-endian; tu/blamlibxbox/tag_vertex_buffers.cpp, include/geometry/geometry_block_types.h,
include/tag_files/tag_vertex_buffer_types.h, include/geometry/render_geometry_mesh_types.h):

  resource type 8aeb8021f60a4164970c709123365545 (render_geometry_api_resource_definition): control data, and one
      (primary) part that holds nothing but its vertex and index buffers, each starting on 4 bytes
  control data: the root (s_geometry_block, 0x30, where the record's root fix-up says: type 1): four blocks of 12
      bytes (count, address, definition): textures, interleaved textures (both empty in every retail resource),
      vertex buffers (+0x18), index buffers (+0x24). A block's elements are 12 bytes (a "tag interop": descriptor,
      address, definition) whose first word a fix-up points at a descriptor in the control data:
        vertex (s_render_vertex_buffer_descriptor, 0x1c): +0 vertex_count, +4 declaration, +6 stride (shorts),
            +8 the data's size, +0x14 its address (a fix-up of type 2: an offset in the primary part)
        index (s_render_index_buffer_descriptor, 0x18): +0 primitive type, +4 size, +0x10 address (the same)
  fix-ups (the record's list; 8 bytes each: an offset in the control data, then type << 29 | value): the game
      writes base + value there when the resource comes in (tag_resource_internals.cpp). IDENTICAL LISTS ARE
      SHARED: several resources' records name the same list in the zone tag (riverworld: 285 such pairs among the
      geometry). The buffers of resources that share a list therefore get the same new offsets here (each slot
      as far along as the largest of them needs), and their control data is rewritten together.
  s_render_geometry (0x84, in the owner tag: 'mode', 'sLdT', 'sbsp', 'pmdf'): +0x04 meshes (0x4c each), +0x70
      per-instance lightmap coordinates (0x10, a vertex buffer index at +0xc), +0x7c the resource's handle
  s_mesh: +0x18 vertex_buffer_indices[8] (shorts, -1 none), +0x28 index_buffer_indices[2], +0x2e vertex_type
      (0 world, 1 rigid, 2 skinned, 3 particle model, 15 decorator), +0x2f prt_type

What is taken out, by class (--geometry-strip; the declaration number and every kept element stay as they are):

  rigid      declaration 2 of models (24 bytes): position (4 x 16 bits, +0), texture coordinates (2 x 16, +8);
             the packed normal, tangent and binormal (+12, +16, +20) go: stride 12
  skinned    declaration 3 (32): position +0, texture coordinates +8, [normal, tangent, binormal +12..+23 go],
             node numbers +24 -> +12, weights +28 -> +16 (4 bytes each): stride 20
  prt        declarations 9, 10, 11 (4, 4, 12 bytes: the mesh's fourth stream): the buffer keeps its place in the
             resource's list and its descriptor, with no vertices and no bytes
  world      declaration 1 (32): position (3 floats, +0), texture coordinates (2 floats, +12); stride 20
  instances  declaration 2 of the level's own geometry ('sLdT', 'sbsp': instanced geometry): as rigid
  light      declaration 6 (per-vertex lighting, five 32-bit words): the words --geometry-light-words names
             (default 1: the constant term, which then lies at offset 0); stride 4 a word kept

and four that "all" does not include:

  light-pairs  (with light, word 1 alone) two of a resource's light buffers in one: each vertex' 32 bits hold a colour
             of 16 for either (h3x_lightmap.py half_colour), because the NV2A takes no stride that is not a multiple
             of 4. The descriptors say which: stride 2 the upper halves (its size: all the bytes), stride 3 the lower
             ones (the same address, size 0, so that the loader turns the words once)
  decorators declaration 20 of the level (a decorator's copies): no bytes, as prt; for a console that draws none
             (HALO3_XBOX_DECORATORS=0, 64 MB)
  twins      (with rigid or skinned) a model's vertices that are the same in every word kept, and whose retail normals
             are within 8 degrees, become one, and the index buffers name that one: they were apart for a tangent, or
             for nothing. The console works a vertex' normal out of its triangles (render/xr_mesh.c), so twins on a
             hard edge, their normals further apart, stay two
  node-runs  (with skinned) a mesh of more nodes than the console's shaded program has constants for (NODES) has them
             in another order, in which each of its parts uses one run: the renderer sends a part its run alone. The
             vertices' node numbers are places in that order; the order (a byte a place: the node) lies in the 128 bytes
             after the mesh's vertices, a part's run (first * 256 + count) where its vertex count was, which no code
             reads, and the mesh's byte 0x31 says so (render_mesh.cpp, port_xbox_render_mesh_part)

rigid, skinned and prt are the default: no code of the game reads those bytes (only the Xbox 360's GPU did).
world, instances and light are off by default because the game's geometry sampler (tu/blamlibxbox/
geometry_sampling.cpp: the material under a collision with a terrain shader, the light an object or an effect
takes from the level) reads the level's world and rigid vertices at 32 and 24 bytes a vertex, normal included, and
all five words of the per-vertex lighting: switch them on when that file reads the stripped layouts.

A buffer is only stripped when every mesh that uses it does so as its first stream with the vertex type of its
declaration; when its resource is found in no tag, or is laid out in a way this does not know, the resource is
left whole and the summary says why. Index buffers, lightmap coordinates (declaration 4) and every other
declaration are copied as they are (but for twins).
"""

import argparse
import math
import os
import re
import struct
import subprocess
import sys
from array import array
from collections import Counter, defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.append(os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import h3x_lod  # noqa: E402  (port/xbox/tools)
import h3x_normals  # noqa: E402
import h3x_objcut  # noqa: E402
import h3x_reduce  # noqa: E402
from h3x_map import MapError, MapFile  # noqa: E402

GEOMETRY_TYPE = bytes.fromhex("8aeb8021f60a4164970c709123365545")   # render_geometry_api_resource_definition
CLASSES = ("rigid", "skinned", "prt", "world", "instances", "light")
EXTRA_CLASSES = ("light-pairs", "decorators", "twins", "node-runs")   # by name only: "all" is CLASSES
DEFAULT_CLASSES = ("rigid", "skinned", "prt")
DEFAULT_LIGHT_WORDS = (1,)
NODE_ORDER_BYTES = 128
NODES = 53                           # render/xr_internal.h XR_MESH_SHADE_NODE_MAXIMUM
TWIN_NORMAL = math.cos(math.radians(8))
LEVEL_GROUPS = ("sLdT", "sbsp")      # the tags whose geometry the game's geometry sampler reads on the processor
RENDER_GEOMETRY_HANDLE = 0x7C        # s_render_geometry: api_resource_handle
MESH = 0x4C

# g_rasterizer_vertex_buffer_declarations (tu/graphicslibxbox/rasterizer_vertex_definitions.cpp): what the retail
# maps hold of them, and their strides there
DECLARATION_NAMES = {1: "world", 2: "rigid", 3: "skinned", 4: "lightmap coordinates", 5: "colour",
                     6: "per-vertex lighting", 9: "PRT ambient", 10: "PRT linear", 11: "PRT quadratic",
                     14: "per-vertex colour", 20: "decorator instances", 24: "decorator model", 25: "particle model",
                     26: "water (a)", 27: "water (b)"}
# declaration: (retail stride, the 32-bit words of a vertex that stay, the vertex type of the meshes that use it)
VECTORLESS = {1: (32, (0, 1, 2, 3, 4), 0), 2: (24, (0, 1, 2), 1), 3: (32, (0, 1, 2, 6, 7), 2)}
# The models' (rigid, skinned) normals go into the positions they keep (h3x_normals.py, build). Not the level's: its light
# is its lightmap's.
PRT_STRIDES = {9: 4, 10: 4, 11: 12}
LIGHT_DECLARATION, LIGHT_STRIDE = 6, 20
DECORATOR_DECLARATION, DECORATOR_STRIDE = 20, 16
PRT_STREAM = 3                       # s_mesh.vertex_buffer_indices[3]


def round_up(n, alignment):
    return (n + alignment - 1) // alignment * alignment


def fixup_information(m):
    """Where the resources' control data lies in the tags (zone +0x13c: s_tag_data)."""
    size, _, _, address, _ = struct.unpack_from(">iIIII", m.tags, m.zone + 0x13C)
    return (m.at(address, size) if size > 0 else 0), size


# ---- options ----

def parse_classes(text):
    if isinstance(text, str):
        names = [name.strip() for name in text.split(",") if name.strip()]
    else:
        names = list(text)
    if names == ["none"]:
        return frozenset()
    if "all" in names:
        names = [name for name in names if name != "all"] + list(CLASSES)
    for name in names:
        if name not in CLASSES + EXTRA_CLASSES:
            raise MapError(f"--geometry-strip: no class '{name}' (there are: {', '.join(CLASSES + EXTRA_CLASSES)}; all; none)")
    return frozenset(names)


def parse_words(text):
    words = tuple(int(x) for x in text.split(",")) if isinstance(text, str) else tuple(text)
    if not words or any(not 0 <= w < LIGHT_STRIDE // 4 for w in words) or list(words) != sorted(set(words)):
        raise MapError("--geometry-light-words: one or more of 0..4, each once, in rising order")
    return words


def settings(options):
    """(classes to strip, the per-vertex lighting words kept) from any options object."""
    text = getattr(options, "geometry_strip", None)
    words = getattr(options, "geometry_light_words", None)
    return (parse_classes(DEFAULT_CLASSES if text is None else text),
            parse_words(DEFAULT_LIGHT_WORDS if words is None else words))


def add_arguments(parser):
    parser.add_argument("--geometry-strip", default=",".join(DEFAULT_CLASSES), metavar="CLASSES",
                        help="the vertex data the console never reads that is taken out of the render geometry: a "
                             f"comma list of {', '.join(CLASSES + EXTRA_CLASSES)}; all; none (default {','.join(DEFAULT_CLASSES)}: what "
                             "no code of the game reads. world, instances and light need the console's "
                             "geometry_sampling.cpp to read the stripped layouts: H3X_GEOMETRY.md)")
    parser.add_argument("--geometry-light-words", default=",".join(str(w) for w in DEFAULT_LIGHT_WORDS), metavar="N[,N]",
                        help="with the class light: which of the five words of a per-vertex lighting vertex stay "
                             "(default 1, the constant term; 0,1 keeps the first two in their places)")
    parser.add_argument("--detail-levels", action="store_true",
                        help="shorter lists of triangles for the models' meshes when they are small on the screen (h3x_lod.py)")
    parser.add_argument("--geometry-reduce", type=float, metavar="SHARE",
                        help="fewer triangles for the models: the surface moves at most this share of the model's "
                             "diagonal, half of that on a character (0.005: 8 mm on a person, 6 cm on a Hornet; "
                             "h3x_reduce.py)")
    parser.add_argument("--one-permutation", action="append", default=[], metavar="GLOB",
                        help="render models ('mode' tags whose name matches) whose regions all draw one permutation: "
                             "every permutation points at the meshes of its region's 'base' permutation (else the "
                             "first), and the buffers only the other meshes use lose their bytes (h3x_trim.py). For "
                             "mp_masterchief: every Spartan in the default armour (may be repeated)")


# ---- reading ----

class Buffer:
    """A vertex or index buffer of a geometry resource."""
    __slots__ = ("kind", "index", "descriptor_at", "count", "declaration", "stride", "size", "location", "value_at",
                 "offset", "uses")

    def describe(self):
        if self.kind == "index":
            return f"index buffer {self.index}"
        return f"vertex buffer {self.index} (declaration {self.declaration}, {self.count} x {self.stride})"


class Geometry:
    """One render geometry resource. buffers: its vertex buffers, then its index buffers. problem: why this tool
    leaves it alone, if it must."""
    __slots__ = ("resource", "record", "name", "group", "control_at", "fixups_at", "fixup_count", "buffers",
                 "has_data", "structures", "problem")

    @property
    def vertex_buffers(self):
        return [b for b in self.buffers if b.kind == "vertex"]

    @property
    def index_buffers(self):
        return [b for b in self.buffers if b.kind == "index"]


def _read(m, index, record, info_at, info_size):
    g = Geometry()
    g.resource, g.record, g.name, g.group = index, record, m.resource_name(record), record["group"]
    g.buffers, g.structures, g.problem = [], [], None
    g.control_at = g.fixups_at = None
    g.fixup_count = record["fixup_count"]
    g.has_data = record["segment"] >= 0 and m.segment(record["segment"])[0][0] >= 0

    def problem(text):
        g.problem = g.problem or text
        return g

    # (first of all where its fix-up list is: resources that share one are handled together, whatever else is
    # wrong with any of them)
    if g.fixup_count > 0:
        try:
            g.fixups_at = m.at(record["fixups"], g.fixup_count * 8)
        except MapError:
            return problem("its fix-up list is outside the tags")
    size = record["control_size"]
    if size <= 0 or record["control_offset"] < 0 or record["control_offset"] + size > info_size:
        return problem("no control data")
    g.control_at = control = info_at + record["control_offset"]
    root = record["root"] & 0x1FFFFFFF
    if record["root"] >> 29 != 1 or root + 0x30 > size:
        return problem("its root is not in its control data")
    if record["flags"] & 2 or (record["segment"] >= 0 and m.segment(record["segment"])[1][0] >= 0):
        return problem("it has a secondary part")
    table = {}
    if g.fixup_count > 0:
        for k in range(g.fixup_count):
            location, value = struct.unpack_from(">II", m.tags, g.fixups_at + k * 8)
            if location in table or location + 4 > size:
                return problem("a fix-up list this tool does not know (a place named twice, or outside the control data)")
            table[location] = (g.fixups_at + k * 8 + 4, value)
    used = set()

    def pointer(location, length):
        """The control data offset a type 1 fix-up at `location` gives, or None."""
        entry = table.get(location)
        if entry is None or entry[1] >> 29 != 1 or (entry[1] & 0x1FFFFFFF) + length > size:
            return None
        used.add(location)
        return entry[1] & 0x1FFFFFFF

    counts = [struct.unpack_from(">i", m.tags, control + root + k * 12)[0] for k in range(4)]
    if counts[0] or counts[1]:
        return problem("it holds textures")
    for kind, count, block, descriptor_size, size_at in (("vertex", counts[2], root + 0x18, 0x1C, 8),
                                                         ("index", counts[3], root + 0x24, 0x18, 4)):
        if count < 0 or count > 0xFFFF:
            return problem("a buffer count out of range")
        if count == 0:
            continue
        elements = pointer(block + 4, count * 12)
        if elements is None:
            return problem(f"its {kind} buffers are not in its control data")
        for i in range(count):
            d = pointer(elements + i * 12, descriptor_size)
            if d is None:
                return problem(f"{kind} buffer {i} has no descriptor")
            b = Buffer()
            b.kind, b.index, b.descriptor_at, b.uses = kind, i, control + d, set()
            if kind == "vertex":
                b.count, b.declaration, b.stride, b.size = struct.unpack_from(">ihhi", m.tags, control + d)
            else:
                b.count, b.size = struct.unpack_from(">ii", m.tags, control + d)   # (count: the primitive type)
                b.declaration = b.stride = None
            b.location = d + size_at + 12
            entry = table.get(b.location)
            if b.size < 0 or (entry is None and b.size > 0):
                return problem(f"{b.describe()} has bytes and no address")
            if entry is None:
                b.value_at = b.offset = None
            else:
                if entry[1] >> 29 != 2:
                    return problem(f"{b.describe()} is not in the primary part")
                used.add(b.location)
                b.value_at, b.offset = entry[0], entry[1] & 0x1FFFFFFF
            g.buffers.append(b)
    if set(table) != used:
        return problem("it has fix-ups that are no buffer's")
    # the buffers must not overlap, and must start on 4 bytes
    end = 0
    for b in sorted((b for b in g.buffers if b.size), key=lambda b: b.offset):
        if b.offset < end or b.offset % 4:
            return problem("buffers that overlap or do not start on 4 bytes")
        end = b.offset + b.size
    return g


def _find_uses(m, geometries):
    """Finds each resource's s_render_geometry in the tags (by its handle: the word at +0x7c) and notes, for
    every vertex buffer, which meshes use it: (stream, vertex type). A resource no tag names keeps structures == []."""
    tags = bytes(m.tags)
    for g in geometries:
        if g.problem:
            continue
        vertex_count, index_count = len(g.vertex_buffers), len(g.index_buffers)
        vertex = g.vertex_buffers
        key = struct.pack(">HH", g.record["salt"] & 0xFFFF, g.resource)
        at = tags.find(key)
        while at >= 0:
            s = at - RENDER_GEOMETRY_HANDLE
            uses = _uses_of(m, s, vertex_count, index_count) if at % 4 == 0 and s >= 0 else None
            if uses is not None:
                g.structures.append(s)
                for buffer_index, use in uses:
                    vertex[buffer_index].uses.add(use)
            at = tags.find(key, at + 1)


def _uses_of(m, s, vertex_count, index_count):
    """[(vertex buffer, (stream, vertex type))] of the s_render_geometry at s, or None if that is not one (its
    meshes name buffers the resource does not have)."""
    try:
        meshes = m.block(s + 4, MESH)
        lightmaps = m.block(s + 0x70, 0x10)
    except MapError:
        return None
    if meshes.count > 0xFFFF or lightmaps.count > 0xFFFFF:
        return None
    uses = []
    for k in range(meshes.count):
        o = meshes.offset(k)
        streams = struct.unpack_from(">8h", m.tags, o + 0x18)
        indices = struct.unpack_from(">2h", m.tags, o + 0x28)
        vertex_type = m.tags[o + 0x2E]
        if any(b != -1 and not 0 <= b < vertex_count for b in streams) or \
                any(b != -1 and not 0 <= b < index_count for b in indices):
            return None
        uses += [(b, (stream, vertex_type)) for stream, b in enumerate(streams) if b != -1]
    for k in range(lightmaps.count):
        b = m.s16(lightmaps.offset(k) + 12)
        if b != -1:
            if not 0 <= b < vertex_count:
                return None
            uses.append((b, ("instance lightmap coordinates", -1)))
    return uses


def collect(m):
    """Every render geometry resource of the map (those without data in it too: they may share tables with one
    that has)."""
    info_at, info_size = fixup_information(m)
    types = [m.resource_type(i)["identifier"] for i in range(m.types.count)]
    out = []
    for index in range(m.resources.count):
        record = m.resource(index)
        if record["valid"] and 0 <= record["type"] < len(types) and types[record["type"]] == GEOMETRY_TYPE:
            out.append(_read(m, index, record, info_at, info_size))
    _find_uses(m, out)
    return out


# ---- the plan ----

class Shape:
    """What becomes of one buffer. action: "whole", "strip" (words: the 32-bit words of each vertex that stay) or
    "empty". klass: the class that could take bytes out of it (None: no class does); why: if it is left whole
    all the same, the reason. partner: the other light buffer of a pair ("paired": the one whose colours lie in
    its partner's words); terms: the retail word 1 of each of its vertices then (build). twins: a vertex buffer
    keeps only these of its vertices; indices: an index buffer's new bytes (_merge_twins, _reduce, _add_levels).
    behind: vertices that follow those, in the retail layout (_add_levels).
    order: the nodes' order that follows a vertex buffer; tag_patches: what says so in the tags (_order_nodes)."""
    __slots__ = ("buffer", "action", "klass", "words", "count", "stride", "size", "offset", "why",
                 "partner", "terms", "twins", "indices", "behind", "order", "tag_patches")

    def __init__(self, buffer):
        self.buffer, self.action, self.klass, self.words, self.why = buffer, "whole", None, None, ""
        self.count, self.stride, self.size, self.offset = buffer.count, buffer.stride, buffer.size, buffer.offset
        self.partner = self.terms = self.twins = self.indices = None
        self.behind, self.order, self.tag_patches = b"", b"", []

    @property
    def extent(self):
        return self.size + len(self.order)


class Strip:
    """What becomes of one geometry resource. method: None (untouched: no patch, the retail part as it is),
    "strip" (a new part from build() and patches()) or "tables" (patches() only: a resource without data in this
    map whose tables change with those of a resource it shares them with). shapes: one for each of
    geometry.buffers. old_size, new_size: the bytes of its buffers before, and the length of its part after."""
    __slots__ = ("geometry", "resource", "record", "segment", "method", "reason", "shapes", "old_size", "new_size")

    def __init__(self, geometry):
        self.geometry, self.resource, self.record = geometry, geometry.resource, geometry.record
        self.segment = geometry.record["segment"]
        self.method, self.reason = None, geometry.problem or ""
        self.shapes = [Shape(b) for b in geometry.buffers]
        self.old_size = self.new_size = sum(b.size for b in geometry.buffers)


# (--one-permutation, h3x_trim.permutation_plan: the permutation patches, and the log lines, of the last plan())
PERMUTATION_PATCHES = []
PERMUTATION_LINES = []


def _empty_unnamed(strips, empty):
    """--one-permutation: the buffers only meshes no permutation names any more use get no bytes (a vertex buffer
    no vertices, an index buffer no indices; its count is its primitive type and stays)."""
    for strip in strips:
        gone = empty.get(strip.resource)
        if not gone or strip.reason:
            continue
        for shape in strip.shapes:
            b = shape.buffer
            if (b.kind, b.index) in gone and b.size:
                shape.action, shape.klass, shape.why, shape.words = "empty", "permutation", "", None
                shape.size = 0
                if b.kind == "vertex":
                    shape.count = 0


def _decide(geometry, shape, classes, light_words):
    b = shape.buffer
    if b.kind != "vertex":
        return
    if b.declaration in VECTORLESS:
        shape.klass = "world" if b.declaration == 1 else "skinned" if b.declaration == 3 else \
            "instances" if geometry.group in LEVEL_GROUPS else "rigid"
        stride, words, vertex_type = VECTORLESS[b.declaration]
        wanted = (0, vertex_type)
    elif b.declaration in PRT_STRIDES:
        stride, words, shape.klass, wanted = PRT_STRIDES[b.declaration], (), "prt", None
    elif b.declaration == LIGHT_DECLARATION:
        stride, words, shape.klass, wanted = LIGHT_STRIDE, light_words, "light", None
    elif b.declaration == DECORATOR_DECLARATION and geometry.group in LEVEL_GROUPS:
        stride, words, shape.klass, wanted = DECORATOR_STRIDE, (), "decorators", None
    else:
        return
    if shape.klass not in classes:
        shape.why = "its class is not asked for"
    elif b.stride != stride or b.size != b.count * stride or b.count < 0:
        shape.why = "not the stride or the size of its declaration"
    elif b.size == 0:
        shape.why = "empty already"
    elif not geometry.structures:
        shape.why = "no tag of the map names its resource"
    elif shape.klass == "prt" and any(use[0] != PRT_STREAM for use in b.uses):
        shape.why = "a mesh uses it as another stream than its fourth"
    elif wanted and not b.uses:
        shape.why = "no mesh uses it"
    elif wanted and any(use != wanted for use in b.uses):
        shape.why = "a mesh of another vertex type, or another stream, uses it"
    elif shape.klass in ("prt", "decorators"):
        shape.action, shape.count, shape.size = "empty", 0, 0
    else:
        shape.action, shape.words = "strip", tuple(words)
        shape.stride = 4 * len(words)
        shape.size = b.count * shape.stride


def _normal(word):
    """The direction of a retail DHenN3 (a big-endian word), of length 1."""
    x, y, z = h3x_normals.dhenn3(word)
    length = math.sqrt(x * x + y * y + z * z) or 1.0
    return x / length, y / length, z / length


def _twins(data, stride, words):
    """(which vertices stay, every vertex' number among them): twins agree in `words` and nearly in their normal."""
    keep, numbers, seen = [], array("H"), {}
    for v in range(len(data) // stride):
        vertex = data[v * stride:(v + 1) * stride]
        x, y, z = _normal(int.from_bytes(vertex[12:16], "big"))
        alike = seen.setdefault(b"".join([vertex[4 * w:4 * w + 4] for w in words]), [])
        for number, (a, b, c) in alike:
            if a * x + b * y + c * z >= TWIN_NORMAL:
                break
        else:
            number = len(keep)
            keep.append(v)
            alike.append((number, (x, y, z)))
        numbers.append(number)
    return keep, numbers


def _merge_twins(m, strip, read):
    """twins: a model's index buffers and the one vertex buffer each is into. A vertex buffer is left as it is if
    a mesh draws it without indices or reads another stream beside it (the streams' vertices go by one number)."""
    g = strip.geometry
    if strip.reason or not g.has_data or g.group in LEVEL_GROUPS:
        return
    vertex = [s for s in strip.shapes if s.buffer.kind == "vertex"]
    index = [s for s in strip.shapes if s.buffer.kind == "index"]
    into, left = defaultdict(set), set()
    for s in g.structures:
        meshes = m.block(s + 4, MESH)
        for k in range(meshes.count):
            o = meshes.offset(k)
            streams = [b for b in struct.unpack_from(">8h", m.tags, o + 0x18) if b != -1 and vertex[b].size]
            indices = [i for i in struct.unpack_from(">2h", m.tags, o + 0x28) if i != -1]
            for i in indices:
                into[i].update(streams)
            if len(streams) != 1 or not indices:
                left.update(streams)
    left.update(b for users in into.values() if len(users) > 1 for b in users)
    data = None
    for b, shape in enumerate(vertex):
        users = [i for i in into if b in into[i]]
        if shape.klass not in ("rigid", "skinned") or shape.action != "strip" or b in left or not users or shape.count > 0xFFFE:
            continue
        data = data or read(g)
        if not data:
            return
        start = shape.buffer.offset
        keep, numbers = _twins(data[start:start + shape.buffer.size], shape.buffer.stride, shape.words)
        if len(keep) < shape.count:
            shape.twins, shape.count, shape.size = keep, len(keep), len(keep) * shape.stride
            for i in users:
                b = index[i].buffer
                index[i].indices = _renumbered(data[b.offset:b.offset + b.size], numbers)


def _order_nodes(m, strip, read):
    """node-runs: for each skinned vertex buffer that one mesh alone draws. The part of the most nodes first, those it
    shares with others at its end, the others' after them (the mesh's byte 0x31: 1). A mesh whose nodes fit says how many
    of its model's it uses there: a marine has 55, most of its meshes the first 42."""
    g = strip.geometry
    if strip.reason or not g.has_data or g.group in LEVEL_GROUPS:
        return
    users = defaultdict(list)
    for s in g.structures:
        meshes = m.block(s + 4, MESH)
        for k in range(meshes.count):
            users[m.s16(meshes.offset(k) + 0x18)].append(meshes.offset(k))
    vertex = [s for s in strip.shapes if s.buffer.kind == "vertex"]
    index = [s for s in strip.shapes if s.buffer.kind == "index"]
    data = None
    for b, shape in enumerate(vertex):
        if shape.klass != "skinned" or shape.action != "strip" or len(users[b]) != 1 or m.s16(users[b][0] + 0x28) < 0:
            continue
        data = data or read(g)
        if not data:
            return
        mesh, v = users[b][0], shape.buffer
        numbers = [data[v.offset + 24 + k:v.offset + v.size:v.stride] for k in range(4)]
        count = max(map(max, numbers)) + 1
        if count <= NODES:
            shape.tag_patches = [(mesh + 0x31, bytes([max(count, 2)]))]
        if not NODES < count <= NODE_ORDER_BYTES:
            continue
        i = index[m.s16(mesh + 0x28)].buffer
        indices = struct.unpack_from(f">{i.size // 2}H", data, i.offset)
        parts, uses = m.block(mesh, 0x10), []
        for k in range(parts.count):
            start, length = struct.unpack_from(">HH", m.tags, parts.offset(k) + 4)
            uses.append({n[x] for x in set(indices[start:start + length]) - {0xFFFF} for n in numbers})
        largest = max(uses, key=len)
        others = set().union(*(u for u in uses if u is not largest))
        order = sorted(range(count), key=lambda n: (n not in largest, (n in others) == (n in largest), n))
        place = {n: k for k, n in enumerate(order)}
        shape.order = bytes(order) + bytes(NODE_ORDER_BYTES - count)
        shape.tag_patches = [(mesh + 0x31, b"\1")]
        for k, u in enumerate(uses):
            places = [place[n] for n in u] or [0]
            shape.tag_patches.append((parts.offset(k) + 14, bytes([min(places), max(places) - min(places) + 1])))


def _renumbered(data, numbers):
    """A big-endian 16-bit index buffer with the new numbers (0xFFFF ends a strip)."""
    indices = array("H", data)
    if sys.byteorder == "little":
        indices.byteswap()
    indices = array("H", [i if i == 0xFFFF else numbers[i] for i in indices])
    if sys.byteorder == "little":
        indices.byteswap()
    return indices.tobytes()


def _placements(m):
    """How many objects with each model the scenario places: Counter by the model's ('mode') tag. A biped counts as three
    more: squads place those."""
    placed, scenario = Counter(), next((tag for tag, group in m.tag_groups.items() if group == "scnr"), None)

    def model(tag):
        for group, at in ((b"hlmt", 0x34), (b"mode", 0)):       # (the object's model, and that one's render model)
            o = m.at(m.tag_addresses[tag], at + 0x10) + at if m.tag_addresses.get(tag) else 0
            if not o or m.tags[o:o + 4] != group or m.u32(o + 12) == 0xFFFFFFFF:
                return None
            tag = m.u32(o + 12) & 0xFFFF
        return tag

    for tag in [tag for tag, group in m.tag_groups.items() if group == "bipd"]:
        placed[model(tag)] += 3
    if scenario is not None:
        h3x_objcut._check_sizes(m)
        s = m.at(m.tag_addresses[scenario], 0x700)
        for _, placed_at, palette_at, size in h3x_objcut.KINDS:
            rows, palette = m.block(s + placed_at, size), m.block(s + palette_at, h3x_objcut.PALETTE_ENTRY)
            for entry, count in Counter(m.s16(rows.offset(i)) for i in range(rows.count)).items():
                if 0 <= entry < palette.count and m.u32(palette.offset(entry) + 12) != 0xFFFFFFFF:
                    placed[model(m.u32(palette.offset(entry) + 12) & 0xFFFF)] += count
    return placed


def _add_levels(m, strips, read):
    """--detail-levels: shorter lists of triangles for a model's mesh when it is small on the screen (h3x_lod.py), behind
    its indices; what vertices they need of their own, behind its vertices. For the meshes that have a vertex and an index
    buffer of their own. Not what the player holds (fp), nor a sky. Returns a line for the log."""
    meshes_done, before, after = 0, 0, Counter()
    try:
        h3x_lod.library()
    except (OSError, subprocess.CalledProcessError) as error:
        return f"detail levels: none, the library was not built ({error})"
    placed = _placements(m)
    for strip in strips:
        g = strip.geometry
        if strip.reason or not g.has_data or g.group in LEVEL_GROUPS or len(g.structures) != 1 or \
                re.search(r"\\(fp[_\\]|sky\\)", g.name):
            continue
        s = g.structures[0]
        meshes, bounds = m.block(s + 4, MESH), m.block(s + 0x10, 0x2C)
        vertex = [x for x in strip.shapes if x.buffer.kind == "vertex"]
        index = [x for x in strip.shapes if x.buffer.kind == "index"]
        users, data = Counter(), None
        for o in map(meshes.offset, range(meshes.count)):
            users.update(("v", b) for b in set(struct.unpack_from(">8h", m.tags, o + 0x18)))
            users.update(("i", i) for i in struct.unpack_from(">2h", m.tags, o + 0x28))
        for o in map(meshes.offset, range(meshes.count)):
            streams = [b for b in struct.unpack_from(">8h", m.tags, o + 0x18) if b != -1 and vertex[b].size]
            i, other = struct.unpack_from(">2h", m.tags, o + 0x28)
            parts = m.block(o, 0x10)
            if bounds.count != 1 or len(streams) != 1 or i == -1 or other != -1 or not 0 < parts.count < 256 or \
                    users["v", streams[0]] != 1 or users["i", i] != 1:
                continue
            shape, triangles = vertex[streams[0]], index[i]
            if shape.klass not in ("rigid", "skinned") or shape.action != "strip" or not triangles.size:
                continue
            data = data or read(g)
            if not data:
                break
            v, b = shape.buffer, triangles.buffer
            vertices = bytes(data[v.offset:v.offset + v.size])
            if shape.twins is not None:
                vertices = b"".join([vertices[x * v.stride:(x + 1) * v.stride] for x in shape.twins])
            indices = array("H", triangles.indices or bytes(data[b.offset:b.offset + b.size]))
            if sys.byteorder == "little":
                indices.byteswap()
            # (_reduce has new places for the parts' indices: in its patches)
            moved = {at: patch for at, patch in triangles.tag_patches}
            ranges = [struct.unpack(">2H", moved.get(at, bytes(m.tags[at:at + 4]))) for at in (parts.offset(p) + 4 for p in range(parts.count))]
            made = h3x_lod.levels_of(vertices, v.stride, struct.unpack_from(">6f", m.tags, bounds.offset(0) + 4), indices,
                                     b.count == 5, ranges, max(1, placed[g.record["owner"] & 0xFFFF]))
            if not made:
                continue
            shape.behind, more, total, kept = made
            shape.count += len(shape.behind) // v.stride
            shape.size = shape.count * shape.stride
            indices += more
            if sys.byteorder == "little":
                indices.byteswap()
            triangles.indices = indices.tobytes()
            triangles.size = len(triangles.indices)
            meshes_done, before = meshes_done + 1, before + total
            after.update(dict(enumerate(kept)))
    return f"detail levels: {meshes_done} meshes of {before} triangles, {' and '.join(str(after[k]) for k in sorted(after))} from afar"


def _reduce(m, strips, read, share, jobs):
    """--geometry-reduce: fewer triangles (h3x_reduce.py) for the models' meshes that have a vertex and an index buffer
    of their own, after their twins are one. Not what the player holds (fp), drawn larger than anything, nor a sky."""
    work, places, tables = [], [], Counter()
    for strip in strips:        # (meshes whose parts are alike may have one table of them between them)
        for s in strip.geometry.structures:
            meshes = m.block(s + 4, MESH)
            for o in map(meshes.offset, range(meshes.count)):
                tables.update({m.block(o, 0x10).at, m.block(o + 12, 8).at})
    for strip in strips:
        g = strip.geometry
        if strip.reason or not g.has_data or g.group in LEVEL_GROUPS or len(g.structures) != 1 or \
                re.search(r"\\(fp[_\\]|sky\\)", g.name):
            continue
        s = g.structures[0]
        meshes, bounds = m.block(s + 4, MESH), m.block(s + 0x10, 0x2C)
        vertex = [x for x in strip.shapes if x.buffer.kind == "vertex"]
        index = [x for x in strip.shapes if x.buffer.kind == "index"]
        streams = [[b for b in struct.unpack_from(">8h", m.tags, meshes.offset(k) + 0x18) if b != -1 and vertex[b].size]
                   for k in range(meshes.count)]
        buffers = [struct.unpack_from(">2h", m.tags, meshes.offset(k) + 0x28) for k in range(meshes.count)]
        users = Counter(b for some in streams for b in some)
        index_users = Counter(i for pair in buffers for i in pair)
        data = None
        for k in range(meshes.count):
            if bounds.count != 1 or len(streams[k]) != 1 or users[streams[k][0]] != 1 or \
                    buffers[k][0] == -1 or buffers[k][1] != -1 or index_users[buffers[k][0]] != 1:
                continue
            shape, triangles = vertex[streams[k][0]], index[buffers[k][0]]
            if shape.klass not in ("rigid", "skinned") or shape.action != "strip" or triangles.buffer.count != 5:
                continue
            data = data or read(g)
            if not data:
                break
            v, i, o = shape.buffer, triangles.buffer, meshes.offset(k)
            kept = shape.twins if shape.twins is not None else list(range(v.count))
            parts, subparts = m.block(o, 0x10), m.block(o + 12, 8)
            if tables[parts.at] > 1 or tables[subparts.at] > 1:
                continue
            ranges = []
            for p in map(parts.offset, range(parts.count)):
                start, count, first, n = struct.unpack_from(">HHhh", m.tags, p + 4)
                ranges.append((start, count, [struct.unpack_from(">HH", m.tags, subparts.offset(first + j)) for j in range(n)]))
            stored = triangles.indices or data[i.offset:i.offset + i.size]
            work.append((b"".join([data[v.offset + x * v.stride:v.offset + (x + 1) * v.stride] for x in kept]), v.stride,
                         struct.unpack_from(">10f", m.tags, bounds.offset(0) + 4),
                         struct.unpack(f">{len(stored) // 2}H", stored), ranges, share))
            places.append((shape, triangles, kept, parts, subparts))
    if jobs > 1 and len(work) > 8:
        import multiprocessing
        with multiprocessing.Pool(jobs) as pool:
            results = pool.map(h3x_reduce.reduce_mesh, work, chunksize=4)
    else:
        results = map(h3x_reduce.reduce_mesh, work)
    for (shape, triangles, kept, parts, subparts), result in zip(places, results):
        if result is None:
            continue
        indices, ranges = result
        used = sorted(set(indices))
        number = {x: k for k, x in enumerate(used)}
        shape.twins = [kept[x] for x in used]
        shape.count, shape.size = len(used), len(used) * shape.stride
        triangles.indices = struct.pack(f">{len(indices)}H", *(number[x] for x in indices))
        triangles.size = len(triangles.indices)
        for k, (start, count, some) in enumerate(ranges):
            triangles.tag_patches.append((parts.offset(k) + 4, struct.pack(">HH", start, count)))
            first = m.s16(parts.offset(k) + 8)
            for j, pair in enumerate(some):
                triangles.tag_patches.append((subparts.offset(first + j), struct.pack(">HH", *pair)))


def _pair_lights(strip):
    """light-pairs: a resource's light buffers two and two, by length (the shorter one's colours fit in the other's)."""
    lights = sorted((s for s in strip.shapes if s.klass == "light" and s.action == "strip" and s.words == (1,)),
                    key=lambda s: -s.count)
    for upper, lower in zip(lights[::2], lights[1::2]):
        upper.partner, lower.partner = lower, upper
        upper.stride, lower.stride = 2, 3
        lower.action, lower.size = "paired", 0


def _shared_tables(m, geometries):
    """Geometry resources that share their fix-up list (by the list's place), and those whose tables overlap
    another resource's in a way this tool does not rewrite: {resource: reason}."""
    info_at, info_size = fixup_information(m)
    ours = {g.resource: g for g in geometries}
    ranges = []
    for index in range(m.resources.count):
        record = m.resource(index)
        if not record["valid"]:
            continue
        if record["control_size"] > 0:
            start = info_at + record["control_offset"]
            ranges.append((start, start + record["control_size"], 0, index))
        if record["fixup_count"] > 0:
            try:
                start = m.at(record["fixups"], record["fixup_count"] * 8)
            except MapError:
                continue
            ranges.append((start, start + record["fixup_count"] * 8, 1, index))
    ranges.sort()
    blocked = {}
    reach, holder = -1, None      # the furthest end so far, and the range that has it
    for entry in ranges:
        start, end, kind, index = entry
        if start < reach:
            other = holder
            same_list = kind == 1 and other[2] == 1 and (other[0], other[1]) == (start, end) and \
                index in ours and other[3] in ours
            if not same_list:
                for a, b in ((index, other[3]), (other[3], index)):
                    if a in ours:
                        blocked.setdefault(a, f"its tables overlap those of resource {b}")
        if end > reach:
            reach, holder = end, entry
    return blocked


def plan(m, geometries, options=None, read=None):
    """A Strip for every geometry resource, in the order of `geometries`. read(geometry): the retail bytes of its
    primary part, or None for one that is dropped (for the class twins alone, which has to look at the vertices)."""
    classes, light_words = settings(options)
    strips = [Strip(g) for g in geometries]
    globs = list(getattr(options, "one_permutation", None) or [])
    del PERMUTATION_PATCHES[:], PERMUTATION_LINES[:]
    empty = {}
    if globs:
        import h3x_trim
        empty, more, lines = h3x_trim.permutation_plan(m, geometries, globs)
        PERMUTATION_PATCHES.extend(more)
        PERMUTATION_LINES.extend(lines)
    if not classes and not empty:
        return strips
    blocked = _shared_tables(m, geometries)
    groups = defaultdict(list)
    for strip in strips:
        g = strip.geometry
        if not strip.reason and g.resource in blocked:
            strip.reason = blocked[g.resource]
        if not strip.reason:
            for shape in strip.shapes:
                _decide(g, shape, classes, light_words)
        # resources that share a fix-up list are laid out together (one that has none is alone)
        groups[g.fixups_at if g.fixups_at is not None else ("alone", g.resource)].append(strip)
    _empty_unnamed(strips, empty)
    if "twins" in classes:
        for strip in strips:
            _merge_twins(m, strip, read)
    if getattr(options, "geometry_reduce", None):
        _reduce(m, strips, read, options.geometry_reduce, getattr(options, "jobs", 1))
    if getattr(options, "detail_levels", False):
        PERMUTATION_LINES.append(_add_levels(m, strips, read))
    if "node-runs" in classes:
        for strip in strips:
            _order_nodes(m, strip, read)
    written = {}
    for at, data in (patch for strip in strips for shape in strip.shapes for patch in shape.tag_patches):
        for k, byte in enumerate(data):
            if written.setdefault(at + k, byte) != byte:
                raise MapError(f"two meshes share the tag at {at + k:#x} and would need it different")
    for members in groups.values():
        bad = next((s for s in members if s.reason), None)
        first = members[0]
        if bad is None and any([b.location for b in s.geometry.buffers] != [b.location for b in first.geometry.buffers] or
                               [b.offset for b in s.geometry.buffers] != [b.offset for b in first.geometry.buffers]
                               for s in members):
            bad = first
            for s in members:
                s.reason = "it shares its fix-up list with a resource of another shape"
        if bad is not None:
            for s in members:
                s.reason = s.reason or f"it shares its fix-up list with resource {bad.resource}, which is left whole"
                s.shapes = [Shape(b) for b in s.geometry.buffers]
            continue
        if not any(s.geometry.has_data for s in members):
            # (the data is in a file this map does not read: the map cannot load the resource, its tables stay)
            for s in members:
                s.reason = "no data in the retail map"
                s.shapes = [Shape(b) for b in s.geometry.buffers]
            continue
        if not any(shape.action != "whole" for s in members for shape in s.shapes):
            continue
        if "light-pairs" in classes and len(members) == 1:
            _pair_lights(first)
        # the new offsets: the buffers in their retail order, each on 4 bytes, each slot as long as the longest of
        # the members' buffers there; a slot that is empty in all of them points at the part's start
        slots = range(len(first.shapes))
        order = sorted(slots, key=lambda k: (first.shapes[k].buffer.offset is None, first.shapes[k].buffer.offset or 0, k))
        cursor = 0
        for k in order:
            if first.shapes[k].buffer.offset is None:
                continue
            longest = max(s.shapes[k].extent for s in members)
            offset = round_up(cursor, 4) if longest else 0
            for s in members:
                s.shapes[k].offset = offset
            if longest:
                cursor = offset + longest
        for s in members:
            for shape in s.shapes:
                if shape.action == "paired":
                    shape.offset = shape.partner.offset
            s.method = "strip" if s.geometry.has_data else "tables"
            s.new_size = max([shape.offset + shape.extent for shape in s.shapes if shape.size], default=0)
    return strips


# ---- the data and the tables ----

def _take_words(data, words_in, kept):
    """Of every vertex of words_in 32-bit words, the words `kept`, in that order."""
    count = len(data) // (4 * words_in)
    if array("I").itemsize != 4:
        stride = 4 * words_in
        return b"".join(data[v * stride + 4 * w:v * stride + 4 * w + 4] for v in range(count) for w in kept)
    source = array("I", data)
    out = array("I", bytes(4 * len(kept) * count))
    for k, word in enumerate(kept):
        out[k::len(kept)] = source[word::words_in]
    return out.tobytes()


def build(strip, primary):
    """The new primary part of a resource whose strip's method is "strip". primary: its retail part's bytes."""
    if strip.method != "strip":
        raise MapError(f"resource {strip.resource}: nothing to build")
    out = bytearray(strip.new_size)
    for shape in strip.shapes:
        b = shape.buffer
        if shape.partner and b.offset + b.size <= len(primary):
            shape.terms = struct.unpack_from(f">{b.count * 5}I", primary, b.offset)[1::5]
        if b.size == 0 or shape.action in ("empty", "paired"):
            continue
        if b.offset + b.size > len(primary):
            raise MapError(f"resource {strip.resource} ({strip.geometry.name}): {b.describe()} runs past its part")
        data = bytes(primary[b.offset:b.offset + b.size])
        if b.kind == "vertex" and h3x_normals.VERTEX_BYTES.get(b.declaration) == b.stride and \
                strip.geometry.group not in LEVEL_GROUPS:
            data = h3x_normals.into_positions(data, b.stride)
        if shape.twins is not None:
            data = b"".join([data[v * b.stride:(v + 1) * b.stride] for v in shape.twins])
        if shape.behind:
            data += h3x_normals.into_positions(shape.behind, b.stride)
        if shape.indices is not None:
            data = shape.indices
        if shape.order:
            places = bytearray(256)
            for place in range(NODE_ORDER_BYTES - 1, -1, -1):
                places[shape.order[place]] = place
            data = bytearray(data)
            for k in range(24, 28):
                data[k::b.stride] = data[k::b.stride].translate(places)
            data = bytes(data)
            out[shape.offset + shape.size:shape.offset + shape.extent] = shape.order
        if shape.action == "strip":
            data = _take_words(data, b.stride // 4, shape.words)
        if len(data) != shape.size:
            raise MapError(f"resource {strip.resource}: {b.describe()} came out {len(data)} bytes, not {shape.size}")
        out[shape.offset:shape.offset + shape.size] = data
    return bytes(out)


def patches(m, strip):
    """(offset in the tags, bytes) for everything that describes a changed resource: the vertex buffers'
    descriptors (count, stride, size) and the fix-ups that place its buffers in the part. Resources that share
    a fix-up list give the same bytes for it."""
    out = []
    if not strip.method:
        return out
    for shape in strip.shapes:
        b = shape.buffer
        out += shape.tag_patches
        if shape.action != "whole":
            if shape.count != b.count:
                out.append((b.descriptor_at, struct.pack(">i", shape.count)))
            if shape.stride != b.stride:
                out.append((b.descriptor_at + 6, struct.pack(">h", shape.stride)))
            out.append((b.descriptor_at + 8, struct.pack(">i", shape.size)))
        elif b.kind == "index" and shape.size != b.size:
            out.append((b.descriptor_at + 4, struct.pack(">i", shape.size)))
        if b.value_at is not None and shape.offset != b.offset:
            out.append((b.value_at, struct.pack(">I", 2 << 29 | shape.offset)))
    return out


def reader(by_segment, retail):
    """plan's `read`, of the converter's parts by (segment, tier)."""
    def read(geometry):
        part = by_segment.get((geometry.record["segment"], 0))
        return retail.part(part) if part else None
    return read


def apply(m, parts, retail, options, log):
    """All of it, for the converter (as h3x_resources.cut_textures): gives every stripped resource's primary part
    its new bytes (part.data, part.length) and returns the plan and what to change in the tags. parts: the
    converter's Part objects (segment, tier, data, length); retail.part(part): a part's retail bytes."""
    by_segment = {(part.segment, part.tier): part for part in parts}
    strips = plan(m, collect(m), options, reader(by_segment, retail))
    tag_patches = []
    for strip in strips:
        if not strip.method:
            continue
        if strip.method == "strip":
            primary = by_segment.get((strip.segment, 0))
            if primary is None:
                raise MapError(f"{strip.geometry.name}: no primary part")
            primary.data = build(strip, retail.part(primary))
            primary.length = len(primary.data)
        tag_patches += patches(m, strip)
    changed = [s for s in strips if s.method == "strip"]
    log(f"geometry: {len(changed)} of {len(strips)} resources stripped, "
        f"{sum(s.old_size for s in changed) / 1048576:.2f} -> {sum(s.new_size for s in changed) / 1048576:.2f} MB "
        f"(--geometry-strip {','.join(sorted(settings(options)[0])) or 'none'})")
    return strips, tag_patches


# ---- reporting ----

def required_resources(m):
    """The resources some zone set requires (with those every zone set does)."""
    always, sets = set(), []
    for label, index, required, optional, streamed in m.manifests():
        if label == "global":
            always |= required
        elif label == "zone sets, zones only":
            sets.append(required)
    return set().union(always, *sets)


def summary(strips, required, log):
    """The table of what happened, by declaration. required: the resources some zone set requires."""
    rows = defaultdict(Counter)
    whole = Counter()
    whole_bytes = Counter()
    padding = required_padding = 0
    for strip in strips:
        g = strip.geometry
        need = strip.resource in required
        if not g.has_data:
            rows[("(resources without data in this map)", "", "")]["resources"] += 1
            continue
        if strip.reason:
            whole[strip.reason] += 1
            whole_bytes[strip.reason] += strip.old_size
        after = 0
        for shape in strip.shapes:
            b = shape.buffer
            if b.kind == "index":
                key = ("index buffers", "", "")
            else:
                name = DECLARATION_NAMES.get(b.declaration, "?")
                key = (f"{b.declaration:2d} {name}" + (" (level)" if shape.klass == "instances" else
                                                       " (models)" if shape.klass == "rigid" else ""),
                       str(b.stride), str(shape.stride) if shape.action in ("strip", "paired") else "0" if shape.action == "empty" else "")
            row = rows[key]
            row["buffers"] += 1
            row["vertices"] += b.count if b.kind == "vertex" else 0
            row["old"] += b.size
            row["new"] += shape.size
            after += shape.size
            if need:
                row["old required"] += b.size
                row["new required"] += shape.size
            if shape.why and shape.why != "its class is not asked for" and not strip.reason:
                whole["a buffer: " + shape.why] += 1
                whole_bytes["a buffer: " + shape.why] += b.size
        if strip.method == "strip":
            # what lies between the buffers: to 4 bytes, and to the slots of resources that share the fix-up list
            padding += strip.new_size - after
            required_padding += (strip.new_size - after) if need else 0
    mb = lambda n: f"{n / 1048576:9.2f}"   # noqa: E731
    log("")
    log(f"{'render geometry':<34}{'stride':>7}{'-> ':>5}{'buffers':>8}{'vertices':>10}{'MB before':>11}{'after':>9}"
        f"{'required before':>17}{'after':>9}")
    total = Counter()
    for key in sorted(rows, key=lambda k: (k[0].startswith("("), k[0] == "index buffers", k)):
        row = rows[key]
        if key[0].startswith("("):
            log(f"{key[0]}: {row['resources']}")
            continue
        total.update(row)
        log(f"{key[0]:<34}{key[1]:>7}{key[2]:>5}{row['buffers']:>8}{row['vertices']:>10}{mb(row['old']):>11}{mb(row['new'])}"
            f"{mb(row['old required']):>17}{mb(row['new required'])}")
    log(f"{'between the buffers of stripped parts':<64}{'':>11}{mb(padding)}{'':>17}{mb(required_padding)}")
    log(f"{'all':<34}{'':>7}{'':>5}{total['buffers']:>8}{total['vertices']:>10}{mb(total['old']):>11}{mb(total['new'] + padding)}"
        f"{mb(total['old required']):>17}{mb(total['new required'] + required_padding)}")
    for reason, count in whole.most_common():
        log(f"left whole, {reason}: {count}, {mb(whole_bytes[reason]).strip()} MB")
    return total["old"], total["new"] + padding, total["old required"], total["new required"] + required_padding


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("map")
    add_arguments(parser)
    parser.add_argument("--list", action="store_true", help="one line a vertex buffer")
    options = parser.parse_args()
    try:
        m = MapFile(options.map)
        geometries = collect(m)
        strips = plan(m, geometries, options)
    except MapError as error:
        sys.exit(f"h3x_geometry: {error}")
    print(f"{os.path.basename(options.map)}: {len(geometries)} render geometry resources; "
          f"--geometry-strip {','.join(sorted(settings(options)[0])) or 'none'}")
    if options.list:
        for strip in strips:
            g = strip.geometry
            print(f"{g.resource:5d} {g.group} {g.name}: {strip.method or 'as it is'}"
                  f"{' (' + strip.reason + ')' if strip.reason else ''}, {strip.old_size} -> {strip.new_size} bytes")
            for shape in strip.shapes:
                b = shape.buffer
                if b.kind == "vertex":
                    uses = ",".join(f"{u[0]}/{u[1]}" for u in sorted(b.uses, key=str)) or "-"
                    print(f"        vertex {b.index:3d} declaration {b.declaration:2d} {b.count:6d} x {b.stride:2d} at "
                          f"{b.offset} -> {shape.action} {shape.count} x {shape.stride} at {shape.offset}  "
                          f"(stream/vertex type {uses}){' ' + shape.why if shape.why else ''}")
    summary(strips, required_resources(m), print)
    return 0


if __name__ == "__main__":
    sys.exit(main())
