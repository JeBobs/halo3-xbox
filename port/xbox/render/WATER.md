# Water on the original Xbox

`xr_water.c`, `programs/xr_water.vp`, `programs/xr_water_cheap.vp`, and the hook in
`hooks/tu/graphicslibxbox/render_water.cpp`. Setting: `HALO3_XBOX_WATER` = `0` off, `1` cheap, `2` full; unset or
`auto` is full, and cheap on a console of 64 MB (`xbox_memory_small()`).

This is not Halo 3's water. That tessellates the surface on the GPU, moves it with wave textures, runs a ripple
simulation in render targets, and shades from the frame and the depth buffer read back as textures: none of which
this console's renderer has (RENDERER.md). It is the water of the Direct3D 8 years, drawn on the level's own water
triangles.

## Why there was no water

1. `c_player_view::render` (the forward pass of `render_objects.cpp`'s hook) left out the whole water stage
   (`water_renderer_draw_composite`, `rasterizer_render_water`, `c_water_renderer::render_shading`), as passes into
   and out of render targets.
2. Nothing else draws a water part as water: the level's cluster parts flagged as water
   (`s_render_part::flags[0] & 8`) are only ever drawn by `c_water_renderer::render_water_part`, which fetches each
   corner by number from two vertex streams in an Xbox 360 vertex shader (`vfetch`).
3. The map converter gives the water's own textures no data (16 layers of wave slopes and of displacement, the
   level's 64x64 cube map, three 512-pixel paintings): bump maps, cubes and arrays are not kept.
4. What was on the screen instead: the mesh path (`render_mesh.cpp`'s hook) drew the water parts like any other
   part of the level, with a material ('rmw ') it has no textures for: one opaque, flat, dark green sheet with the
   lightmap over it, hiding the river's bed. The hook now leaves 'rmw ' materials to this unit.

The geometry was never missing: the converted maps carry the meshes' two water streams as they were (declarations
26 and 27: 0.09 MB in Valhalla). No converter change is needed and no bytes are added to a map.

## What the level has

A water part belongs to a cluster mesh of the level and has:

- stream 6 (declaration 26, 12 bytes): a triangle each: for every corner a vertex of the mesh's first stream (the
  position) and a "water vertex", two 16-bit numbers;
- stream 7 (declaration 27, 36 bytes): a water vertex each, nine floats. The second is the water's depth there
  (0 at the banks, 0.2 to 0.5 in Valhalla's river, up to 8 in its sea); the seventh and eighth are a flat
  mapping of the whole level (x / 65.5 - 0.63, -y / 130.9 - 0.15 in Valhalla) for the paintings; the fourth and
  fifth an artist's mapping that follows the river unevenly;
- `s_mesh::water_indices[part]`: the part's first corner in stream 6.

Valhalla: 11 meshes, 2,607 triangles, 1,691 water vertices, one material
(`levels\multi\riverworld\shaders\riverworld_water_rough`), two water levels (z 0.75 above the rapids, -0.37 below).

The NV2A fetches one vertex an index, so `xr_water.c` gathers each mesh once into an array of its own: a position
and a colour for each water vertex (16 bytes) and the triangles' indices into it (Valhalla: 27 KB of vertices, 16 KB
of indices, in one 64 KB block of contiguous memory; up to four such blocks).

## From the material

Read by the hook from the `rmw ` tag (a material's real constants are in the order of its template's names, which are
string ids, and those are each map's own: `render_mesh.cpp` finds them in the map's string table as it loads. Until
2026-12-25 Valhalla's were written in, so every other level's water had Valhalla's colour, murkiness and waves: The
Covenant's sea, murkiness 40, was drawn with 3 and showed its grey bed):

| Parameter | Use | Valhalla |
|---|---|---|
| `water_color_pure`, or the mean of `watercolor_texture` times `watercolor_coefficient` | the water's own colour, in linear light. The console does not keep the painting: the converter puts its mean in that coefficient, with a fourth number of 0 (`tools/h3x_albedo.py`, `water_colours`) | 0.002, 0.010, 0.012 |
| `water_diffuse` | what the surface scatters of the sun: 0.4 of it is added, and the sum taken to the display's terms (^ 1 / 2.2, times `HALO3_XBOX_WATER_GAIN`, 1) | 0.067, 0.114, 0.137 |
| `fresnel_coefficient` | the mirror's share seen straight down | 0.1 |
| `water_murkiness` | cover = 1 - exp(-murkiness * depth) | 3 |
| `bankalpha_infuence_depth` | the cover fades to none over this depth at the banks (a material without it: no such fade) | 0.22 |
| `wave_slope_array` scale | repeats of the wave texture: every 8 / scale world units (`HALO3_XBOX_WATER_TILE`) | 2, 2 |
| `wave_slope_array` translation functions | the wind: the waves' texture lies with its x along this drift and moves down it at its speed | -1/30, 1/20 a second |
| `time_warp` period | the waves' speed: a wave of one cycle a tile turns once in 3.5 periods (`HALO3_XBOX_WATER_SPEED`) | 0.8 s |

Not used: the wave height and choppiness (there is no displacement), the foam, the refraction, the paintings but for
the mean colour of one, the environment
map (the sky below stands in), `reflection_coefficient` (an HDR scale).

## Full (2)

Textures, made at the first water draw (55 KB of the texture cache):

- **The waves**: 64x64 X8R8G8B8 with all seven levels, 21,888 bytes. A normal map (red and green the surface's
  slope against the texture's x and y, 128 level, 127 a slope of 0.5; blue 255) of ten sine waves of four to ten
  cycles a tile (one to three metres long in Valhalla), each travelling at the speed of a deep-water wave of its
  length (frequency as the square root of its cycles), spread a good sixty degrees to either side of the texture's
  x, which the draw lays along the wind. Added up on the processor from 256-entry tables in integers (one
  addition a texel a wave: a table entry holds both slopes), its smaller levels the averages of the larger, so the
  short waves fade out with distance and far water lies flat. Made again when the game's clock has moved a
  thirtieth of a second: every frame at 30 frames a second, every other at 60. The texels go to memory with
  non-temporal stores (`movntps`, `sfence`), past the processor's caches, so the GPU, which reads memory, sees them
  without the caches being written back each time (`HALO3_XBOX_WATER_STREAM=0`: ordinary stores and a `wbinvd`).
- **The sky**: a 32x32x6 A8R8G8B8 cube map with six levels, 33,024 bytes: the two colours the renderer's own sky is
  drawn with (`HALO3_XBOX_SKY_HORIZON`, `HALO3_XBOX_SKY_ZENITH`), a glow and a sun: the level's own, which the hook
  asks of the game's atmosphere (`HALO3_XBOX_WATER_LEVEL_SUN=0`: not), or the settings'
  (`HALO3_XBOX_WATER_SUN_HEADING`, `_HEIGHT`, `_COLOR`). Below the horizon it is the horizon's colour: a wave
  tilted away from the eye mirrors far water, which is the colour of the horizon (darker there, and every such
  wave has a bright ring round it). Its ALPHA is the mirror's share for a reflection in that direction: Fresnel's
  term for flat water, f0 + (1 - f0) (1 - cos)^3, where the cosine of the viewing angle is the reflected ray's
  height; one for the sun, which therefore glints at every angle.

The wave set, the horizon and the mapping were tried on a PC model of this shader before the console saw them (the
first set, one to seven cycles spread 25 degrees about the wind, showed the tile's repeat from above as rows of
chevrons).

Vertex program (`xr_water.vp`, 16 instructions, loaded over the end of the program memory while water is drawn:
`xr_state_overlay_program`): the position to the screen as the mesh programs do it; texture coordinate 0 = the world
position turned so that x lies along the wind, times the tile scale, less the drift; coordinates 1 to 3 = the rows of
the matrix from the normal map to the world (the turn back, times s = 0.5 * `HALO3_XBOX_WATER_WAVES`; the third row
0, 0, 1) with the vector from the vertex to the eye in their fourth components; the vertex colour passed on.

Texture stages (the NV2A's texture shaders; Direct3D 8's `texm3x3pad`, `texm3x3pad`, `texm3x3vspec`):

| Stage | Program | Texture |
|---|---|---|
| 0 | 2D lookup | the waves |
| 1 | dot product (0x11) with stage 0's texel, read as -1 to 1 about 128 | (the waves, bound only so the stage is on) |
| 2 | dot product | (the same) |
| 3 | dot product, reflection of the eye's vector about the normal the three give, cube lookup (0x0C) | the sky |

One register combiner stage:

    colour = water colour (constant 0) * (1 - sky.alpha) + sky.rgb * sky.alpha
    alpha  = vertex cover * (1 - sky.alpha) + sky.alpha

Blend: source alpha / inverse source alpha over the bed; depth read, not written; both faces. Drawn where the Xbox
360 drew its water: after the opaque surfaces, before the transparents.

## Cheap (1)

One 64x64 L8 texture of the waves at one moment as light and dark, a fifth either way (5,504 bytes with its
levels), read twice: at two scales, the second a quarter turn from the first so that their repeats do not line up,
drifting two ways; no texture shader, no cube map, nothing remade per frame. Vertex program `xr_water_cheap.vp` (20
instructions): Fresnel's term a vertex (inexact across the sea's very large triangles). Two combiner stages:

    colour = (water colour * (1 - f) + sky colour * f) * (ripple a + ripple b)
    alpha  = cover * (1 - f) + f

The sky colour is the sky's a third of the way up from the horizon (5/8 horizon, 3/8 zenith), about what the full
water's waves mirror on the whole.

## Costs

Memory. Full: 54 KB of the texture cache (the log says so when they are made); cheap: 6 KB. Both: one 64 KB block
of contiguous memory for the water's vertices and indices (Valhalla uses 43 KB of it; up to four blocks for a level
with more water), and about 50 KB of the program's zeroed data (the wave tables, the levels' rows, the meshes'
table). Nothing is added to a map.

Processor, on the rig (xemu, the sampling profiler `HALO3_XBOX_PROFILE`, a session of Valhalla whose water
alternated full and cheap, about 540 full frames): making the waves again took 121 of the render thread's 25,297
running samples, 0.9% of that thread's work and 0.44% of all the game's processor work in a full-water frame; by
count it is about 0.45 million instructions a time, some 0.6 ms of a 733 MHz Pentium III, thirty times a second at
most. The draw itself (the program, twelve constants, the state, the indices) took 16 samples, 0.03%. Cheap and off
cost nothing a frame beyond that draw. (The log's "the waves took N microseconds a frame" is the wall clock across
the work, with whatever other thread took the processor meanwhile: not a cost.)

GPU, not measurable on an emulator: full is one blended pass of four texture stages, three of them dependent on the
first, over the water's pixels; cheap one pass of two plain stages.

Split screen and wide screens: each view draws the water with its own camera (the eye's position in the vertex
program's constants, its own window and scissor); the waves are made once a frame for all views. Tried with two
players at 854x480.

A console of 64 MB gets cheap unless `HALO3_XBOX_WATER=2`: full would cost it 48 KB more of the texture cache and
the same processor time; nobody has run it there.

## Hardware

Nothing here has run on a console. Used, and emulated by xemu 0.8.139 (its `psh.c` and `pgraph.c` were read):
`NV097_SET_SHADER_STAGE_PROGRAM` modes 1, 0x11 and 0x0C, `NV097_SET_DOT_RGBMAPPING` (1: -1 to 1, Direct3D's),
`NV097_SET_SHADER_OTHER_STAGE_INPUT`, a cube map (format bit 2, six swizzled faces each rounded up to 128 bytes),
`NV097_SET_COMBINER_FACTOR0/1`, a vertex program loaded during a frame (as the retail runtime did at every
`SetVertexShader`). Unverified on a console:

- that a dot-product stage needs a texture bound to be on (one is bound, to be safe), and that nothing objects to
  the same texture in three stages;
- the order the stage programs and the textures are sent in (textures first, then the programs; back to a plain
  lookup before the cube map is unbound);
- that texels written with `movntps` into the texture cache (ordinary cached memory) reach memory without a cache
  write-back when the lines are not in the cache (they are written once with ordinary stores when the texture is
  made, and the next bind's `wbinvd` empties the caches). If the waves stand still or look torn on a console:
  `HALO3_XBOX_WATER_STREAM=0`;
- the cube map's face layout and filtering at face edges (the sky is smooth, so a seam would be faint);
- the vertex arrays in `nx_physical_alloc` memory (written once, then a `wbinvd` through the texture bind).

If the dot-product reflection misbehaves on a console, `HALO3_XBOX_WATER=1` is the way out today. A middle mode by
bump-environment mapping (the NV2A's BUMPENVMAP stage: the normal map shifting the lookup into a small 2D picture of
the sky) was weighed and not built: it wants the slopes in a signed texture format, and for those the emulator and
the hardware cannot be told to agree from here (xemu 0.8.139 reads an unsigned source's blue and green as two's
complement bytes after filtering, and treats only one signed format as signed), so it could not have been proven on
the rig any better than the reflection, which the emulator does plainly and Xbox games used widely (Direct3D 8's
`texm3x3vspec`).

## Sources and licences

No code was copied from any source; `xr_water.c` and the two programs are written for this renderer.

- The technique of the full mode (a normal map, the three dot-product stages, the reflected cube lookup) is the
  standard Direct3D 8 "texm3x3vspec" environment-mapped bump mapping, as Microsoft's DirectX 8 SDK documents it and
  as NVIDIA's NV_texture_shader specification defines the operation (DOT_PRODUCT_REFLECT_CUBE_MAP); the register
  combiner words follow NV_register_combiners as the renderer's own `xr_core.c` already uses them.
- The look aimed at (a reflection through the bump, mixed with a water tint by a Fresnel term) is that of the
  ps.1.4 program of the user's own Halo CE port for DOS and Windows 95 (JackTulli/halo-dos, GPL-3.0:
  `port/dos/win95/w95_d3d.c` `draw_water` programs 1 and 2, `port/dos/game/dos_water.c`), whose program 2 follows
  Mahmoud Galal's Irrlicht_Water_Shader (MIT licence; after ATI RenderMonkey's ocean water sample). Those files were
  not on this machine when this was written; the design was taken from the project's notes about them, and none of
  their code or of Galal's is in this renderer. The MIT text for Galal's shader is in the halo-dos repository
  (`port/dos/release/WATER_SHADER.TXT`).
- The waves' speeds use the deep-water dispersion relation (frequency squared proportional to wave number), which
  is physics, not anyone's code.
- Halo 3's own parameters come from the level's `rmw ` tag at run time; no Halo 3 shader code is used (the
  decompiled game has none: the shaders are microcode in the maps).
