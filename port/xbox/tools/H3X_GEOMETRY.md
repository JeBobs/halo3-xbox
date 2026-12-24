# h3x_geometry: vertex data the console never reads, taken out of a map's render geometry

| file | what |
|---|---|
| `h3x_geometry.py` | the module: `collect`, `plan`, `build`, `patches`, `summary`, `apply`, `add_arguments` (and a command line that prints the plan) |
| `h3x_geometry_check.py` | strips every geometry resource of a retail map in memory, reads the result back with its own reader, runs the console's loader code (`port/data`) over it, prints the numbers |

Nothing here writes a map: the converter (`h3x_resources.py`) calls the module.

## The survey: who reads vertex buffer contents

A geometry resource's buffers reach the game through one door: the resource's block (`s_geometry_block`,
`include/geometry/geometry_block_types.h`), read either by `render_geometry_get_vertex_buffer`
(`tu/blamlibxbox/geometry_sampling.cpp:195`) or straight from `block->vertex_entries[...]`. Every use of both,
of `c_rasterizer_vertex_buffer_factory_interface::read_lock` / `write_lock`, of `D3DVertexBuffer_Lock` and of a
buffer header's address (`Format.dword[0]`, `Format.BaseAddress`) in `tu/`, `include/`, `port/probe/tu`,
`port/probe/extra`, `port/xbox/override` and `port/xbox/render` was read. Result:

**One place reads the contents of a map's vertex buffers on the processor: the geometry sampler,
`tu/blamlibxbox/geometry_sampling.cpp`** (no copy of it in `port/probe/tu` or `port/xbox/override`). Everything
else only hands buffers to the GPU (`SetStreamSource`) or writes buffers of its own.

### The geometry sampler (the one reader)

`c_geometry_sampler::geometry_test_collision_result` (:1070) takes a collision with the level (a BSP surface, or
a surface of an instanced geometry) and finds the render triangle under it. It reads **only the level's own
geometry**: `g_render_structure_globals.render_geometry[bsp]`, which is the lightmap tag's geometry ('sLdT')
when the map has a valid lightmap and the 'sbsp' tag's otherwise (`scenario_structure_bsp_get_render_geometry`,
`tu/blamlibxbox/scenario_geometry.cpp:52`). It never reads a model's ('mode') buffers.

| what it reads | from | fields | how it finds them |
|---|---|---|---|
| cluster meshes' first stream (declaration 1, world) | :1265, :1299 -> `get_structure_triangle` :460 -> `extract_world_vertex_data` :447 | position (+0, 3 floats), texture coordinates (+12, 2 floats), **normal (+20)** | **hard-coded**: `rasterizer_vertex_world` (`include/effects/decal_types.h:15`), 32 bytes a vertex; neither the buffer's stride nor its declaration is looked at |
| instanced geometry meshes' first stream (declaration 2, rigid) | :1115 -> `get_instance_triangle` :309 -> `extract_rigid_vertex_data` :280 | position (+0, 3 of 4 x 16 bits), texture coordinates (+8), **normal (+12)** | **hard-coded**: `rasterizer_vertex_rigid` (:77), 24 bytes |
| lightmap coordinates (declaration 4): a cluster mesh's second stream :1302, an instance's `per_instance_lightmap_texcoords` buffer :1138 | `geometry_sampling_compute_triangle_sample` :746 | u, v (2 x 16 bits) | hard-coded, 4 bytes |
| per-vertex lighting (declaration 6) of an instance whose lightmap policy is per-vertex | :1151-1157, decoded at :783-808 | **all five words**: word 0 the dominant light's colour, words 1-4 the four linear SH terms (word 1 the constant one) of the three channels | words a vertex = the buffer's `get_vertex_stride() / 4` (:783), but the code then reads five whatever that gave |
| index buffers | :977 | all | 16-bit |

Callers, so what breaks:

- `collision_get_surface_material` (`tu/blamlibxbox/collisions.cpp:944`; from `collision_test_vector`'s result
  :2068, :1026, `havok_component.cpp:906`, `havok_utilities.cpp:1594`, :1731): for a surface whose shader is a
  terrain ('rmtr') with several materials it asks the sampler for the **texture coordinates** at the point and
  samples the terrain's blend map to choose the material. Valhalla's ground is such a shader: this runs for
  footsteps, impacts, tyres, physics contacts.
- `geometry_sampling_sample_point_lighting` (:1398; from `effects.cpp:3618`, `objectslibxbox/object_lights.cpp:125`,
  `leaf_system.cpp:311`): the light an object or an effect takes from the level under it: lightmap coordinates
  -> lightmap texels, or the per-vertex lighting words, plus the surface's diffuse colour at the texture
  coordinates, bounced along the **normal** (:1562-1567).

So if the level's world or rigid buffers lose their normals (stride 20 / 12) and this file is not changed, it
indexes vertices 32 / 24 bytes apart in buffers that hold them 20 / 12 apart: wrong triangles, wrong materials
and light, and reads up to 60% past the end of the buffer (into whatever follows in the pool). If the
per-vertex lighting keeps one word, the sampler decodes that word as the dominant light's colour and takes the
four SH terms from an uninitialised array.

### Everything else: binds, or its own buffers

- `c_rasterizer::set_vertex_stream` (`tu/graphicslibxbox/rasterizer_geometry.cpp:51`): `SetStreamSource(stream,
  buffer, 0, buffer->get_vertex_stride())`. The stride is the buffer's; the declaration number only picks the
  stream (`k_vertex_type_from_declaration` :39: declarations 1-3, 24, 25 stream 0; 4 and 6 stream 4; 9-11 stream
  2; 26 stream 2, 27 stream 3; 20 stream 1).
- Mesh drawing: `render_mesh_part` (`tu/graphicslibxbox/render_mesh.cpp:136-146`; the console's hook
  `port/xbox/render/hooks/tu/graphicslibxbox/render_mesh.cpp:415-427` compiles the binds out and hands stream 0's
  address, stride and count to `xr_game_draw_mesh` at :267-270), `render_method_submit_set_mesh_streams`
  (`render_method_submit.cpp:633-669`), `render_mesh_part_no_material` (`tu/blamlibxbox/decals.cpp:1312`),
  particle models (`particle_block.cpp:215`), water (`render_water.cpp:1362-1371`: streams 0, 6, 7, 1 of the mesh),
  decorators (`render_structure.cpp:2232-2240`, `port/probe/extra/m5f_render_decorators.cpp:256-272`): binds only.
- `structure_renderer_setup_instance_lighting` (`render_structure.cpp:1487`): binds the per-vertex lighting
  buffer (:1506-1514) or the instance's lightmap coordinates (:1544); the probe it sets on the processor comes
  from the lightmap tag's own block (`instanced_geometry_light_probes`, half floats, :1525). It also **tests
  whether the mesh names a fourth stream** (`vertex_buffer_indices[3] != 0xffff`, :1532) to choose its lighting
  mode: the tags' buffer indices matter even where the bytes do not.
- Decals do not read render geometry: their vertices are cut from the collision BSP
  (`c_collision_surface_vertex_iterator`, `decals.cpp:541`) and written into the decal system's own buffer
  (:1245). Cloth, leaves, lens flares, contrails, light volumes, GPU particles, water ripples: buffers the game
  creates and writes itself (`c_rasterizer_vertex_buffer::create`, stride from
  `rasterizer_vertex_get_stride_from_declaration`: `rasterizer_geometry.cpp:126`, `common_gpu.cpp:16`,
  `contrails.cpp:808`, `particle_system.cpp:752`, `light_volume_gpu.cpp:246`). None of them is a map's buffer.
- Havok, collision, model targets, markers: no use of a render vertex buffer anywhere.

### Stride, count and the declaration number

- `tag_d3d_vertex_buffer_fixup` (`tu/blamlibxbox/tag_vertex_buffers.cpp:11`) makes the buffer object from the
  **descriptor in the control data**: `rebuild(declaration, vertex_count, stride, header)`, the header's length
  from the descriptor's data size, its address from the fix-up. `get_vertex_stride()` and `get_vertex_count()`
  return those two numbers (as a byte and a 16-bit word). No table gives a map buffer its stride.
- `g_rasterizer_vertex_buffer_declarations` (`rasterizer_vertex_definitions.cpp:16`) is only indexed for buffers
  the game creates (above) and for the Xbox 360's vertex declarations. A smaller stride under an old
  declaration number is therefore safe for the game's code; what would not be is a new number
  (`k_vertex_type_from_declaration` has 30 entries, and the loader's tables go by number).
- The loader's byte-order code is the one place that pairs number and stride: `port/data/resource_swap.cpp:337`
  -> `port_geometry_swap_vertices(declaration, stride, count, data, size)`. It skips a buffer of no bytes
  (`size > 0`, :396). **As the tree stands (geometry_swap.cpp, 30 November 12:25) it takes the stripped
  layouts**: the declaration's elements without the packed vectors (format 14) when they add up to the stride,
  or a prefix of the declaration's elements that ends on the stride. The check runs that code (below).
- A vertex buffer's address must be on 4 bytes (the header keeps it shifted by two: `XGSetVertexBufferHeader`,
  `port/sdk/d3d/xgraphics.cpp:604`). The module keeps every buffer on 4, as the retail parts do.

## What the module does, class by class

Declaration numbers and element formats stay; the descriptor's stride and size (and for an emptied buffer its
count) and the buffers' addresses in the fix-up list change. Offsets are in the big-endian file; the loader
swaps each element in place, so they are the offsets the renderer uses too.

| class | default | buffers | retail vertex | stripped vertex |
|---|---|---|---|---|
| `rigid` | on | declaration 2 owned by anything but the level ('mode') | 24: position +0 (4 x u16), texture coordinates +8 (2 x u16), normal +12, tangent +16, binormal +20 | **12**: position +0, texture coordinates +8 |
| `skinned` | on | declaration 3 | 32: position +0, texture coordinates +8, normal +12, tangent +16, binormal +20, node numbers +24 (4 bytes), weights +28 (4 bytes) | **20**: position +0, texture coordinates +8, node numbers **+12**, weights **+16** |
| `prt` | on | declarations 9, 10, 11 (4, 4, 12 bytes) | | **no vertices, no bytes**: count 0, size 0, stride and place in the list kept, address = the part's start |
| `world` | off | declaration 1 | 32: position +0 (3 floats), texture coordinates +12 (2 floats), normal +20, tangent +24, binormal +28 | **20**: position +0, texture coordinates +12 |
| `instances` | off | declaration 2 owned by the level ('sLdT', 'sbsp') | as rigid | **12** |
| `light-pairs` | off, not in `all` | declaration 6, with `light` and word 1 alone | 20 | **4 for two buffers**: a colour of 16 bits in either half; the descriptors' strides say which, 2 (the upper) and 3 |
| `decorators` | off, not in `all` | declaration 20 of the level | 16 | no vertices, no bytes |
| `light` | off | declaration 6 | 20: five words | `--geometry-light-words 1` (default): **4**, word 1 (the constant term) **at offset 0**; `0,1`: 8, both in place |

Why `prt` is a zero-vertex buffer and not a cleared reference: no code reads a PRT buffer's contents or count (it
is only ever bound as stream 2), `read_lock` answers NULL for no vertices, and the loader skips a buffer of no
bytes. Clearing the mesh's reference instead would change tags outside the zone tag, and would change what the
game does: `render_mesh_part` picks the entry point from the mesh's `prt_type`, the level's instance lighting
tests `vertex_buffer_indices[3]` (above); the buffer would still be in the list anyway.

Why `world`, `instances` and `light` are off: the geometry sampler (above). They are safe for the renderer and
the loader today; they wait for `geometry_sampling.cpp` (next section). `rigid`, `skinned` and `prt` touch only
models' buffers and PRT streams, which no code reads.

Guards. A world, rigid or skinned buffer is stripped only if every mesh that names it does so as its first
stream with the vertex type of its declaration (0, 1, 2), and at least one does; a PRT buffer only if no mesh
names it as anything but its fourth stream. A resource no tag names, or whose tables are not laid out as
described in the module's head, is left whole with the reason in the summary. In the two retail maps nothing
is left whole for any of these reasons.

Shared fix-up lists. The map compiler stored identical fix-up lists once: several resources' records name the
same list (riverworld: 26 lists shared by 98 geometry resources; mainmenu: 3 by 6). Their buffers have the
same retail offsets, so they are planned together: each buffer slot starts where the longest of the sharing
resources' buffers before it ends. In the two maps the sharing resources strip alike and nothing is lost to it.
A resource without data in the map (three in mainmenu) is left alone unless it shares a list with one that
has data; then only its tables are rewritten (`method == "tables"`).

Running the module on an already stripped map changes nothing (the strides are no longer the declarations').

## Using it from the converter

    import h3x_geometry
    h3x_geometry.add_arguments(parser)             # --geometry-strip, --geometry-light-words
    ...
    strips, patches = h3x_geometry.apply(m, parts, retail, options, log)    # beside cut_textures()
    tag_patches += patches
    ...
    h3x_geometry.summary(strips, required, log)    # required: as for h3x_cut.summary

`apply` sets `part.data` and `part.length` of the primary part of every resource it strips (as `cut_textures`
does; it needs `part.segment`, `part.tier` and `retail.part(part)`), and returns the patches for the tags.
Tested against `h3x_resources.collect_parts` / `Retail` on riverworld: 278 parts get new bytes, 21,336,820 ->
13,210,800 bytes with the default classes. Geometry has no secondary part, so no part goes away. `plan`,
`build` and `patches` are there for doing the same by hand; a strip's `method` is `None` (untouched),
`"strip"` or `"tables"` (patches only).

What the converter's own checks will see: `h3x_verify.py`'s "every part reads back as the retail bytes" and
`h3x_swapcheck.py`'s digests differ for the segments `{s.segment for s in strips if s.method == "strip"}`, and
the swap's vertex counters drop by the emptied PRT buffers (riverworld: 998,075 -> 732,809 vertices, 2,599 ->
1,945 buffers with bytes). `h3x_geometry_check.py` is the check of those parts.

## What the console side must do

1. **Loader** (`port/data/geometry_swap.cpp`): nothing more. The file in the tree takes all five stripped
   layouts; the check runs it on every stripped buffer of both maps (0 refused, 0 layout errors) and on the
   resources through `port_resource_swap_paged_data`.
2. **Renderer** (`port/xbox/render/xr_game.c`): nothing more. World and rigid already take any stride of at
   least 20 / 12 with the same offsets; skinned at stride 20 reads node numbers at 12 and weights at 16 (in the
   tree). The check confirms the bytes at +16 are the weights (they add up to 255 or 256 in 100% of Valhalla's
   241,918 skinned vertices; the four at +12 never do).
3. **For `world` and `instances`**: `tu/blamlibxbox/geometry_sampling.cpp` (an override copy) must take the
   stride from the buffer:
   - `extract_world_vertex_data` (:447) / `get_structure_triangle` (:460): vertex = base + index x
     `vertex_buffer->get_vertex_stride()` (the callers at :1271 and :1319 have the buffer; they pass its vertex
     count in a parameter nothing uses); position at +0 and texture coordinates at +12 in both layouts; the
     normal at +20 only when the stride is 32;
   - `extract_rigid_vertex_data` (:280) / `get_instance_triangle` (:309; callers :1200, :1224): the same with
     24 / 12, the normal at +12 only when the stride is 24;
   - without a stored normal, give all three corners the triangle's own: normalize((p1 - p0) x (p2 - p0)),
     corners in index order. Measured on Valhalla's level geometry (triangle lists): that vector is on the side
     of the stored vertex normals in 37,260 of 37,260 world triangles and 24,236 of 24,240 instance triangles.
     The normal only steers the bounce light of `geometry_sampling_sample_point_lighting` (:1562);
     `collision_get_surface_material` uses none.
4. **For `light`**: `geometry_sampling_compute_triangle_sample` (:783-808) must know a short vertex: with one
   word a vertex (stride 4) that word is the constant SH term (`linear_sh[c][0]`), the three linear terms are
   0 and there is no dominant light colour (0, or the constant term again); with `0,1` (stride 8) words 0 and 1
   are in place and terms 1-3 are 0. And the renderer reads the constant term at offset 0 (default) or 4.
5. Nothing has to be switched off. Decals are not affected (collision BSP). The level's lightmap coordinates
   (declaration 4) and index buffers are untouched.

## Checks and numbers

    cd port/xbox/tools
    python3 h3x_geometry_check.py ~/halo3-maps/retail/mainmenu.map ~/halo3-maps/retail/riverworld.map

(about 25 s; `--geometry-strip CLASSES` for one set, else the default set and then `all`; it compiles `port/data`
with g++ into a temporary folder.) All checks pass for both maps and both sets, 30 November:

- the patches change only vertex descriptors (count, stride, size) and buffer addresses in geometry fix-up
  lists (riverworld: 9,391 bytes of the tags; 10,373 with all classes), and never disagree about a byte;
- read back by the check's own reader: every buffer inside its part, on 4 bytes, apart from the others; all 791
  (229) index buffers and every buffer left whole hold the retail bytes; **every kept field of every stripped
  vertex is the retail vertex's**: riverworld 469,351 vertices / 7,567,556 bytes (all classes: 599,184 /
  8,888,224), mainmenu 129,960 / 2,101,416 (164,590 / 2,541,080);
- the console's loader: `port_geometry_swap_vertices` takes every stripped buffer and leaves in each kept field
  what it leaves in that field of the retail vertex; `port_cache_swap_tags` + `port_resource_swap_paged_data`
  over the patched tags and the new parts: 0 bounds errors, 0 layout errors, the counts of the new tables, the
  predicted bytes.

Bytes of vertex and index data (every geometry resource of both maps is required by its zone set, so "all" is
also "required"):

| riverworld | stride | buffers | vertices | retail MB | default (rigid, skinned, prt) | all classes |
|---|---|---|---|---|---|---|
| 1 world | 32 -> 20 | 23 | 35,256 | 1.08 | 1.08 | 0.67 |
| 2 rigid, level | 24 -> 12 | 75 | 29,655 | 0.68 | 0.68 | 0.34 |
| 2 rigid, models | 24 -> 12 | 472 | 227,433 | 5.21 | 2.60 | 2.60 |
| 3 skinned | 32 -> 20 | 210 | 241,918 | 7.38 | 4.61 | 4.61 |
| 4 lightmap coordinates | 4 | 245 | 89,215 | 0.34 | 0.34 | 0.34 |
| 6 per-vertex lighting | 20 -> 4 | 59 | 64,922 | 1.24 | 1.24 | 0.25 |
| 9 PRT ambient | 4 -> none | 454 | 61,633 | 0.24 | 0 | 0 |
| 10 PRT linear | 4 -> none | 82 | 51,683 | 0.20 | 0 | 0 |
| 11 PRT quadratic | 12 -> none | 118 | 151,950 | 1.74 | 0 | 0 |
| 14 per-vertex colour (mesh stream 2, 3 floats) | 12 | 9 | 3,365 | 0.04 | 0.04 | 0.04 |
| 20 decorator instances ('sbsp') | 16 | 11 | 25,966 | 0.40 | 0.40 | 0.40 |
| 24 decorator model | 16 | 11 | 5,886 | 0.09 | 0.09 | 0.09 |
| 25 particle model ('pmdf') | 16 | 17 | 4,895 | 0.07 | 0.07 | 0.07 |
| 26, 27 water (mesh streams 6, 7) | 12, 36 | 22 | 4,298 | 0.09 | 0.09 | 0.09 |
| index buffers | | 791 | | 1.94 | 1.94 | 1.94 |
| **all** | | 2,599 | 998,075 | **20.72** (21,730,752) | **13.18** (13,822,296) | **11.45** (12,004,612) |

| mainmenu | retail MB | default | all classes |
|---|---|---|---|
| world / rigid, level / rigid, models / skinned | 0.09 / 0.72 / 1.42 / 2.07 | 0.09 / 0.72 / 0.71 / 1.29 | 0.06 / 0.36 / 0.71 / 1.29 |
| PRT 9 / 10 / 11 | 0.00 / 0.11 / 0.86 | 0 | 0 |
| the rest (4, 14, 20, 24, 25, index buffers) | 0.85 | 0.85 | 0.85 |
| **all** | **6.15** (6,445,106) | **3.68** (3,857,490) | **3.28** (3,441,930) |

What the declarations of the small rows are: 11 is three DEC3N words (12 bytes, not 36); 14 is a per-vertex
colour of three floats, a mesh's third stream (meshes with flag 1 draw with the per-vertex colour entry
point); 20 is the BSP's decorator instances (position, a byte quadruple, a colour), named by the BSP's
decorator groups, not by a mesh; 24 and 25 are decorator and particle model vertices (position, texture
coordinates, normal: 16 bytes); 26 and 27 are the two extra streams of water meshes.

## Not verified, or assumed

- Nothing was run on the console or the emulator: the stripped layouts were checked against the loader's code
  on this computer and against the renderer's offsets by reading.
- That a vertex buffer header of length 0 at the part's start is harmless on the console's D3D layer
  (`XGSetVertexBufferHeader(0, ...)`, `XGOffsetResourceAddress`): read, not run. If it is not, the fallback is
  `--geometry-strip rigid,skinned`: the PRT buffers stay (2.17 MB on Valhalla).
- The survey is of the source tree; it assumes the game has no way to a vertex buffer other than the ones
  listed at its head.
- "Level" is by the owner tag's group ('sLdT', 'sbsp'), which is what the sampler's geometry comes from in
  these two maps; a campaign map was not looked at.
- Further bytes nobody was shown to need, left alone: the decorator instances (0.40 MB on Valhalla; only ever
  bound as a GPU instancing stream), the normals of decorator and particle models (0.04 MB).
