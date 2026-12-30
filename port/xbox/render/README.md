# port/xbox/render: the original Xbox's renderer

Our own renderer on the NV2A, in the Direct3D 8 style (port/xbox/RENDERER.md): fixed vertex programs and register
combiner set-ups, fed from the game's data at the game's own seams. It is not a Direct3D device and runs none of the
game's Xbox 360 shaders. Upstream's null device (`port/sdk/d3d/null_device.cpp`) stays as the shadow device the game
keeps its state in; a hooked game function hands the renderer what it has in hand and, where it needs more, what the
game recorded about that device.

The user's decisions it is built to (RENDERER.md, "Decisions"): one ordinary 8-bit frame straight to the back buffer
(no HDR targets, tone curve or bloom), 640x480, and none of the game's render surfaces is ever
read as a texture (they have no memory). The game's own exposure scales the light (`xr_exposure.c`); shadows are an option
on 128 MB (`xr_shadows.h`).

## Status

| Part | State |
|---|---|
| Core, 2D path, textures, stand-in font, test screen | **Run on xemu** (the user's, and the hidden test rig's: xemu 0.8.139 on Mesa's Direct3D 12 driver in WSL). Every cell of the test screen is as the table below says, seen in the rig's screenshots. Not run on a console. |
| The game's bitmaps (`xr_bitmap.c`), the game-side interface (`xr_game.c`), the frame and 2D hooks | **Run on the rig**: the retail main menu's text, highlight bar and logos draw correctly. |
| The mesh path: `xr_mesh.c`, the two mesh vertex programs, `xr_game_draw_mesh`, the hooks of `render.cpp`, `render_mesh.cpp` and `render_objects.cpp` | **Run on the rig (2026-11-30)**: the test screen's three cubes turn, and the main menu's 3D backdrop draws (the sky, the cloud layers, the fleet, the structures, with their textures; what has no diffuse map the renderer can find is a plain grey). Two things had kept it black, both found on the rig: see "What the rig found". Its arithmetic also passes the check on the build machine (`check/run.sh`). Not run on a console. |
| The HUD, lightmaps, exposure, terrain, fog, skies, water ([WATER.md](WATER.md)), particles ([PARTICLES.md](PARTICLES.md)), trails and beams, dynamic lights, glows, reflections, lens flares, active camouflage, shadows (128 MB, an option) | **Run on the console** and in xemu. |

### What the rig found

Nothing of the mesh path showed at first, in the test screen or in the game, while `xr_mesh_draw` accepted every
draw. Two separate causes:

1. **The frame's depth clear did nothing** (the cubes). Splitting the path on the rig (cubes with the depth test
   off: drawn; with it on: not; with the cell's depth cleared again just before: drawn) and then reading the depth
   buffer back after clears of several shapes showed that a clear of depth covering the WHOLE surface leaves the
   buffer as it was (zero, so "less or equal" failed everywhere), whatever its flags, while a clear that stops one
   line short of the surface is done. That is the emulator's host side (xemu's `glClear` of the whole depth
   attachment on Mesa's Direct3D 12 driver), not the NV2A. `xr_clear` now sends a whole-surface clear as two (all
   but the last line, then that line): the same clear on a console, and one the rig performs.
2. **The view and projection were zeros** (the game). The mesh hook read them from the shadow device's vertex shader
   constants 0 to 3, but the console's shadow device does not keep them: `render_setup_window` sets the four at once,
   and `D3DDevice_SetVertexShaderConstantFN` (port/sdk/d3d/null_device.cpp) returns at once when no renderer is behind
   the device. Constants set one at a time (the compression's 12 to 14) are kept, by the header's inline setter. A
   hook of `render_setup_window` (`hooks/tu/graphicslibxbox/render.cpp`) now hands the matrix to the renderer
   (`xr_game_set_view_projection`). Anything else read from the shadow device's constants has the same trap: only
   single-constant sets are there.

Neither the vertex programs, the vertex arrays in the game's memory above 64 MB (through the all-memory window the
main session bound for vertices), nor the culling needed changing.

## Files

Top level (globbed into the console build: it must compile at all times):

| File | What |
|---|---|
| `xr.h` | The public interface: plain C types only, includable from the console layer (nxdk's headers) and from game units (the Xbox 360 SDK's). |
| `xr_internal.h` | The NV2A's methods, push buffer helpers over `nx.h`, the core's state setters, the texture and mesh structures. |
| `xr_core.c` | Start, the frame (render target, flip), viewport, scissor, clear, vertex program loading, the state cache (render state, texture stages, constants, vertex arrays), fences, the statistics line, `xr_physical_run` (is this memory one run the GPU can read). |
| `xr_2d.c` | Screen geometry: the game's screen vertices (position, texture coordinate, colour) as NV2A draws. |
| `xr_mesh.c` | Meshes: indexed triangles whose vertices the GPU reads in the game's own buffers, one texture, the material's colour; world, rigid and skinned vertices. |
| `xr_lights.h` | (in `xr_mesh.c`) The game's dynamic lights over the level: a part's triangles near one again, `programs/xr_mesh_light.vp`. |
| `xr_texture.c` | NV2A textures (swizzled, linear, DXT) and the texture cache: first fit, least-recently-drawn eviction, fences; textures over the caller's own memory (`xr_texture_wrap`). |
| `xr_bitmap.c` | The game's Xbox 360 texture headers to NV2A textures, at their first draw. |
| `xr_game.h`, `xr_game.c` | What the hooked game units call, in the game's own numbers. |
| `xr_font.c` | A STAND-IN 5x7 font for the test screen and diagnostics. Not the game's text. |
| `xr_test.c` | `xr_draw_test_screen()`: one whole frame without the game. |

Subfolders (not globbed):

| Folder | What |
|---|---|
| `programs/` | The vertex programs (`xr_2d.vp`, `xr_mesh.vp`, `xr_mesh_skinned.vp`: 5, 21 and 40 instructions of the NV2A's 136) and their compiled tables (`.inl`, checked in; included by `xr_core.c`). `build.py` regenerates the tables with the RXDK's xsasm. |
| `hooks/tu/` | Replacement game units, each at the path it has under `tu/` (see "Hooks"). |
| `hooks/base/` | The unit each hook was made from, unchanged, as it stood when the hook was made. |
| `hooks/patches/` | `diff -u base hook`: the whole of each change, for review and for re-applying when a base moves on. |
| `check/` | `run.sh` and `mesh_check.c`: the mesh path's arithmetic checked on the build machine, with no GPU (`bash port/xbox/render/check/run.sh`). It compiles the real `xr_mesh.c` and `xr_test.c` for the host, stubs what is under them, and runs each test cube's vertex program in a small interpreter of the NV2A's instruction words over the constants and vertices the real code set; every vertex's output is compared with the vertex worked out directly. Run it after changing a mesh program, its constants or `xr_mesh.c`. |

## Building it in

- Sources: `port/xbox/render/*.c`, compiled exactly as `port/xbox/src/*.c` are (the `halo3_xbox` target's flags). No
  defines of their own.
- Include paths: `port/xbox/src` (for `nx.h`). `xr_bitmap.c` includes `port/sdk/d3d/d3d_port_texture.h` and through
  it `port/data/texture_convert.h` by relative path.
- They call, from the console layer: `nx_gpu_*`, `nx_print`, `nx_log_quiet`, `nx_print_screen_hidden`,
  `nx_microseconds`, `nx_physical_alloc`, `nx_physical_address`, `xbox_pool_contains`,
  `xbox_pool_physical_address`; from pbkit `pb_show_front_screen`; from upstream's port layer
  `port_d3d_texture_get_source` (port/sdk/d3d/xgraphics.cpp), `xenos_texture_get_layout` and
  `xenos_tiled_offset_2d` (port/data/texture_convert.cpp); from the kernel and nxdk `Sleep`, `NtYieldExecution`,
  `snprintf`, `vsnprintf`, `mem*`, `strlen`.
- `port_vk_memory_streamed` (the game's pager reporting a rewritten resource page) forwards to
  `xr_game_memory_streamed` (done in `port/xbox/src/xbox_zero.c`).
- Compile check used here (never the project's build): every `.c` with the flags of `port/xbox/src/nx_gpu.c` from
  `build-xbox/build.ninja` plus `-Wall -Wextra`; every hook unit with its own unit's DEFINES / INCLUDES / FLAGS from
  the same file, composed as `port/xbox/build/link-xbox.sh` composes an override (with a header overlay of the same
  kind); all inside `localhost/halo3-xbox-build`, objects in `build-xbox-render/`. No warnings from our files.

### Threads

One thread draws at a time; nothing in the renderer is tied to a thread, so the test screen may run on the main
thread and the game's frames later on its render thread. `nx_gpu.c` is tied to one, though: after
`nx_gpu_show_console` every thread but the caller parks at its next push. That has to be undone before another
thread draws (a call in `nx_gpu.c` that clears its `console_owner`; the ring's fast path reopens by itself at the
next push).

## Using it without the game

```c
#include "xr.h"
for (;;)
	xr_draw_test_screen();   /* starts the renderer at the first call; one frame a call, paced by the flip */
```

What the screen should show (640x480; labels are in the stand-in font):

| Cell | Expect |
|---|---|
| Yellow lines | One pixel along each edge of the picture (a television's overscan may hide them). |
| TEXTURE 64X64 | A light/dark 8x8 checker with a red one-texel border and a green "F", upright and unmirrored, top left; each texel a sharp 2x2 block. A scrambled picture means the swizzle is wrong. |
| TINT + LINEAR | The same, orange, smoothed. |
| VERTEX COLOURS | The same shaded red (left top), green (right top), blue (right bottom), white (left bottom). |
| WRAP 3X3 | Nine copies. |
| ALPHA BLEND | Half transparent red, green and blue squares over a white bar and the background. |
| ADDITIVE | Red, green, blue rectangles; yellow/cyan/magenta where two overlap, white where three do. |
| MULTIPLY | The checker, its right half at half brightness. |
| LINEAR 100X60 | Blue and orange diagonal stripes with a white line along the top and left; 100x60 pixels, sharp. |
| DXT1 32X32 | An 8x8 grid of squares, each four horizontal bands from bright to dark, red at the left to blue at the right. |
| MIP LEVELS | Five squares of 64, 32, 16, 8, 4 pixels: green checker, yellow, orange, red, magenta. |
| SCISSOR | An 80x48 magenta rectangle (the draw is 160x120). |
| CLIP SPACE FAN | The checker 128x64 with a white outline exactly one pixel wide all round: the game's clip-space positions land on the pixels they should. |
| MESH (top right) | Three cubes 20 to 30 pixels across, each in a 40x40 cell, turning together about the vertical once in 8 seconds, tipped a little towards the viewer, every face the checker with its "F" upright and readable. Left: world vertices (floats), a triangle list. Middle: rigid vertices (16-bit, unpacked by the vertex program; one node), triangle strips with restarts. Right: skinned (two nodes): its top face is twisted about a quarter of a right angle ahead of its base, so its sides lean. What a fault looks like: a cube missing = its program, constants or vertex memory; a cube shown from the inside (far faces only, the F mirrored) = the cull direction; a cube collapsed towards one corner or half its size = the 16-bit sign repair; faces drawn through each other = depth; the right cube's top not twisted or flung away = the address register or the node table. |
| Bottom | A white block moving right, two pixels a frame; the frame counter at the top counts. |

The log line every 600 frames: `frame N: X ms/frame over V vertical blanks, L long frames (worst W ms), ... F frames
waited for their buffer, G waits for the GPU; textures ...`. One frame a blank is V near 600 and L 0; the first line
also holds the start (the test textures made, and under the emulator its shaders compiled at each first use).

## Hooks

Each file under `hooks/tu/` replaces the unit of the same path: copy it to `port/xbox/override/tu/<same path>`, where
`link-xbox.sh` picks it up ahead of `port/probe/tu` and `tu`. Every change is under `#ifdef PORT_XBOX_RENDER`
(defined in the file) and declares the few `xr_game_*` functions it calls itself, so no header of ours has to be on
a game unit's include path.

| Hook | Made from | What it changes |
|---|---|---|
| `hooks/tu/graphicslibxbox/rasterizer_xenon_main.cpp` | `port/probe/tu/graphicslibxbox/rasterizer_xenon_main.cpp` (the playable build's unit, which the console build compiles today) | `c_rasterizer::begin_frame` calls `xr_game_frame_begin()` first (the back buffer bound and cleared); `c_rasterizer::end_frame` calls `xr_game_frame_end()` first (the flip queued, before the game's own pacing waits). The Xbox 360 device calls stay. 15 lines. |
| `hooks/tu/graphicslibxbox/rasterizer_dx9_dynamic_geometry.cpp` | `tu/graphicslibxbox/rasterizer_dx9_dynamic_geometry.cpp` (upstream's; no override exists) | `rasterizer_draw_dynamic_screen_quad` (the GUI's bitmap widgets; screen fades, letterbox bars and window dimming through `rasterizer_quad_screenspace`): normalises its four vertices as before, then `xr_game_set_window` + `xr_game_draw_screen` with the caller's first texture, blend mode, addressing, filtering and explicit shader index; the Xbox 360 shader pair is not looked up and nothing is set on the shadow device. `c_rasterizer::draw_textured_screen_triangle_list` (text; its only caller is `render_glyphs_with_color_and_offset`): `xr_game_set_window` + `xr_game_draw_screen` with the texture the game recorded for sampler 0 (`x_last_sampler_textures[0]`), `g_current_alpha_blend_mode`, `g_rasterizer_sampler_filter_modes[0]` and `g_rasterizer_sampler_address_modes[0]`; the original device calls stay. 66 lines. |

| `hooks/tu/graphicslibxbox/render.cpp` | `tu/graphicslibxbox/render.cpp` (upstream's; no other override exists) | `render_setup_window` also hands the view and projection it has just combined to the renderer (`xr_game_set_view_projection`): the shadow device does not keep them ("What the rig found"). 13 lines. |
| `hooks/tu/graphicslibxbox/render_mesh.cpp` | `port/probe/tu/graphicslibxbox/render_mesh.cpp` | `render_mesh_part` hands the part to `xr_game_draw_mesh` and does nothing else: no `render_method_submit` (the material's Xbox 360 shaders, constants and textures), no vertex streams, no `DrawIndexedPrimitive` on the shadow device. It decides whether the part is drawn at this entry point (below), reads the material's diffuse map, blend mode and alpha test, the compression (vertex constants 12 to 14) from the shadow device's constants, the cull mode and depth state from its render states, and sets the player view's window; the view and projection are the ones `render.cpp`'s hook gave. `render_mesh_submit_rigid_matrix` and `render_mesh_submit_skinning` also remember the nodes they are given. Parts submitted while a texture camera renders (`g_texture_camera_render_active`) are not drawn. `c_decal::render` and `render_dynamic_mesh` are unchanged (shadow device only). 237 lines. |
| `hooks/tu/graphicslibxbox/render_objects.cpp` | `port/probe/tu/graphicslibxbox/render_objects.cpp` | `c_player_view::render` as one forward pass: the stages listed under "What the forward pass drops" are compiled out; the albedo stage, the static lighting stage, the transparents, the game engine's drawing, the first person effects and the 2D on top stay, in the game's order. `g_render_hiz_stencil_enabled` starts false, so `render_method_submit_draw_mesh_part` never replays a recorded command buffer and always reaches `render_mesh_part`. 84 lines. |

All five are in `port/xbox/override/tu/graphicslibxbox` (identical copies; a hook changed here has to be copied
there again). They can be wired in one at a time, with two dependencies: the `render_mesh.cpp` hook needs the view
and projection from the `render.cpp` hook (without it no mesh is drawn: "the game set no transform"), and it needs
`g_render_hiz_stencil_enabled` false (the `render_objects.cpp` hook's second change), or the opaque passes replay
recorded command buffers and never reach it. With that flag cleared some other way (as the shell override clears
`render_lightmap_shadows_enabled`), the `render_mesh.cpp` hook also works without the forward pass: the game then
runs all its stages on the shadow device and the same surfaces are drawn at the same entry points, with more work
for the processor, and the distortion pass's parts possibly drawn twice.

### Which pass draws a surface

The Xbox 360 drew an opaque surface twice (its albedo into one buffer, at the entry point `albedo`; then its lighting
into the frame, at one of the `static_*` entry points, reading the albedo back) and everything else once, later. Here
each surface is drawn once, with its diffuse map (`port_xbox_mesh_draws_at` in the `render_mesh.cpp` hook):

- never at the entry points of passes this renderer does not have: `dynamic_light`, `dynamic_light_cinematic`,
  `shadow_generate`, `shadow_apply`, `lightmap_debug_mode`, `water_tessellation`;
- never at an entry point the material's template has no shader for (`entry_point_mask`: the game's own test);
- an opaque material (`alpha_blend_mode` 0) whose template has an albedo shader: at `albedo` only;
- any material at `active_camo`: as the picture behind it (`xr_game.c`, "active camouflage");
- any other material: at whichever other entry point the game submits it (the transparents' pass, the lighting
  stage for opaque materials without an albedo shader, `default` for the decal-like object parts).

Consequences to know: a material with no diffuse map is drawn
in a middle grey if opaque and left out if blended (so is any whose texture is not there yet).

### What the forward pass drops

By the user's decisions (no HDR) and because their results only fed the Xbox 360's render targets. In
`c_player_view::render`, in order:

| Dropped | Why |
|---|---|
| The water's ripple simulation (`ripple_apply`, `ripple_slope`); later the water itself (`water_renderer_draw_composite`, `rasterizer_render_water`, `c_water_renderer::render_shading`) | Passes into and out of render targets. Water is to come back as a plain semi-transparent surface. |
| `render_objects_compute_screen_effect` | Screen effects' settings: inputs of the post-processing only. NO HDR. (The exposure is worked out by the game from a picture `xr_game_meter` measures.) |
| The atmosphere constants (`populate_atmosphere_parameters`, `render_objects_set_*atmosphere_constants`) | Shader constants; `xr_fog.c` reads the atmosphere's tag itself. |
| `player_view_render_distortion` (both places) | Refraction offsets into a buffer of their own. Active camouflage takes the picture behind it instead (`xr_game.c`). |
| `submit_occlusion_tests` (both), `render_lens_flares` | They read occlusion tests back from the GPU. `port_xbox_lens_flares_render` draws the same flares, hidden by a line through the level. |
| `player_view_render_lightmap_shadows` | Shadow maps. On 128 MB `xr_game_shadows` draws stencil shadows here, if they are on. |
| `setup_targets_static_lighting` (four places), `rasterizer_main_setup_hdr_render_targets` (three), `resolve_frame_buffers`, `player_view_resolve_depth_of_field_source`, `player_view_draw_static_lighting_composite`, the exposure constants and render target before the HUD's damage arrows | The two-exposure HDR targets and their resolves. NO HDR. |
| `render_objects_submit_patchy_fog` | A full-screen volume effect. |
| `c_screen_postprocess::postprocess_player_view` | Bloom, the exposures' combination, the tone curve. NO HDR. |
| `screen_postprocess_render_view` | The last full-screen pass into the display buffer: screen effects, depth of field, motion blur, the antialiasing resolve. The frame is already in the back buffer. |

Kept though they draw nothing here yet (shadow device only): the decorators, the particles and decals inside the
albedo and lighting stages, `player_view_render_first_person_effects`, `render_objects_render_game_engine`, the HUD's
damage arrows. Kept as it was: everything before the albedo stage that is the game's bookkeeping (visible decals,
clip planes, draw counts, tiling begin and end), `render_setup_window`, `effect_update_camera`, and the whole 2D
block at the end.

Not hooked, on purpose:

- `rasterizer_draw_quads` (`rasterizer_states.cpp`): the built-in debug font draws through it, but so do the loading
  screen's composite (`chud_loading_draw_screen`, a full-screen quad of a render target, its vertex colours never
  set) and the loading screen's emblems. Hooked blind it would paint the whole screen.
- `c_rasterizer::draw_textured_screen_quad` on its own: its other callers are the lens flares' screen bitmaps
  (which depend on occlusion tests nothing runs) and Bink.
- The full-screen passes (`draw_fullscreen_quad*`, `rasterizer_draw_fullscreen_pass`, the tiling and screenshot
  code): the Xbox 360's post-processing. Dropped.

If a base unit changes or gains an override of the main session's, re-apply `hooks/patches/<unit>.diff` to the new
base.

## What the game submits for its screen draws

Established by reading the code; file and line as of this tree.

**GUI bitmap widgets** (`tu/interfacelibxbox/c_gui_bitmap_widget.cpp:483`, `c_gui_bitmap_widget_render`).
- Four `rasterizer_vertex_screen` (20 bytes: `float x, y, u, v; unsigned long color`,
  `include/rasterizer/rasterizer_vertex_screen_types.h`), positions in the game's pixels, the colour the widget's
  cumulative tint (ARGB) on all four, the texture coordinates the sprite's bounds plus the widget's texture offset.
  Order: corners 0, 2, 3, 1 of the widget's projected bounds, a fan.
- Passed to `rasterizer_draw_dynamic_screen_quad` (`rasterizer_dx9_dynamic_geometry.cpp:1055`) with
  `rasterizer_dynamic_screen_geometry_parameters`: `textures[0]` (and `[1]` for emblems), `texture_address[0]` (true
  when the texture offset is not zero: the texture then repeats, otherwise it clamps), `alpha_blend_mode` (the
  widget's blend method, 0 to 12, the values of `c_rasterizer::e_alpha_blend_mode`), `point_sampled`,
  `explicit_shader_index` (NONE, which means the rasterizer globals' explicit shader 2; 63 for emblems; 88 for
  custom bitmaps, i.e. screenshots and film thumbnails).
- That function sets the shader pair, sampler 0 (and 1), pixel constant 2 to (1, 1, 1, the render target's alpha
  multiplier), the blend mode, then turns the vertices to clip space against the current player view's
  `window_pixel_bounds` (or the whole screen): `x' = ((x - x0) - 0.5) * 2 / width - 1`, `y' = 1 - ((y - y0) - 0.5)
  * 2 / height`, and draws a 4-vertex triangle fan with depth off and no culling
  (`c_rasterizer::draw_textured_screen_quad`).
- Other sources of the texture, by the widget's flags: bit 1 the model widget's render target (nothing to show
  without targets), bit 2 a blurred copy of the display (dropped), bit 3 an emblem (two textures and constants from
  `emblem_set_render_constants_for_emblem`; drawn here as its first texture only).
- `rasterizer_quad_screenspace` and `_explicit` (`:220`, `:248`) feed the same function with the rasterizer globals'
  default (white) texture and a colour: screen fades (`interface.cpp:84`), window dimming
  (`user_interface_window_manager.cpp:562`), letterbox bars (`cinematics.cpp:202`), player effects' screen flashes.

**Text** (`port/probe/tu/graphicslibxbox/rasterizer_text.cpp`).
- The glyph cache is one 512x512 texture of bitmap format 17, which the game's format table
  (`rasterizer_textures.cpp:17`) makes a 16-bit A4R4G4B4, created at run time (`rasterizer_text_cache_initialize`,
  `:656`: `bitmap_2d_initialize(.., 0x200, 0x200, 0, 17, ..)` and `c_rasterizer_texture_ref::allocate`), not tiled
  (`bitmap_2d_initialize` clears the tiled flag for it). Glyphs are written into it through a lock, 16 bits a
  texel in the processor's byte order, at a moving cursor (`rasterizer_text_allocate_and_upload_glyph`, `:1120`).
- `c_rasterizer_draw_string::begin_rendering` (`:979`) sets the shared shader pair 0, sampler 0 to the glyph
  texture, clamped, bilinear, pixel constant 1 to (1, 1, 1, alpha multiplier), blend mode alpha, no culling.
- `render_glyphs_with_color_and_offset` (`:1278`) builds two triangles a glyph (corner order 0 1 3, 1 2 3), all four
  corners one colour (ARGB), texture coordinates the glyph's cell in the cache over 512, positions turned to clip
  space against the window like the GUI's, optionally rotated about an origin; up to 64 glyphs a draw
  (`c_rasterizer::draw_textured_screen_triangle_list`, a triangle list of 20-byte screen vertices). Shadows and
  outlines are the same glyphs drawn first with the shadow colour at an offset.
- The playable build's unit also has a high-definition text path (`port_ui_hd_text_*`); the console's runtime
  leaves it out, and the function that enables it is a stub that answers no.
- The built-in debug font (`simple_font`, two 8-bit textures filled at start) draws quads through
  `rasterizer_draw_quads`: not hooked (above).

**HUD** (`port/probe/tu/interfacelibxbox/chud_draw.cpp`, `chud.cpp`; from a research pass over those units, not
re-read line by line; in a level only: `chud_draw_screen` is called from `c_player_view::render` for a HUD user).
- Every HUD element (bitmap and text widgets, navpoints, messages, medals, damage arrows) ends in
  `chud_draw_widget_geometry` (`chud_draw.cpp:1844`): `D3DDevice_DrawVerticesUP(QUADLIST, character_count * 4,
  characters, 16)`, 16-byte vertices `{ real_point2d position; real_point2d texcoord; }`
  (`include/interface/chud/chud_draw_types.h`), drawn 1, 2 or 4 times for mirrored widgets. Positions are
  widget-local pixels; the vertex shader places them with vertex constants 19 (the pivot), 20 to 22 (a 3x4 matrix:
  the anchor basis times the widget's transform) and the curved-HUD constants 23 to 29 (`c_curved_hud_test`,
  set once in `chud_initialize_draw_state`), and reads a "curvature" texture in the vertex shader.
- `chud_apply_render_data` (`:719`) sets, before each draw: the shader pair `chud_globals->shaders[shader_type]`,
  vertex constant 32 (the texture transform, default (1, 1, 0, 0)), pixel constants 24 to 29 (six colours), 30
  (scalars a to d) and 31 (e, f, 0, alpha), and skips the draw when that alpha is 0. Sampler 0 is the widget's
  texture, point filtered, addressed by the widget's render type (wrap, clamp or border).
- The motion sensor draws 24-byte vertices `{ real_point3d position; unsigned long color; real_point2d texcoord }`
  as quad lists (`:1949`, `:1960`).
- The text widgets are first drawn into a render target and composited; the damage overlay and the "curvature"
  pass sample render targets. Those need targets of our own or a different way.
- The loading screen (`chud_loading_draw_screen`, `:2885`) is a separate set of line, point and quad lists into
  render targets, then composited. Dropped for now (a black screen while a map loads).

## The mesh path: what it stands on

How it works is in `xr_mesh.c`'s and the two programs' opening comments. In short: the game's vertex buffers are
drawn where they are (nothing is copied or converted: the NV2A fetches floats, bytes and signed 16-bit numbers, and
the vertex program repairs the sign of the game's unsigned ones and unpacks them); the indices go into the push
buffer; a rigid mesh's node is three program constants and a skinned mesh's nodes fill the constant table from its
entry 0 (57 at most; a model with more is not drawn, and logged); the material is its diffuse map times one colour
(the family's brightness, `xr_game_set_material_scale`: opaque, blended, added; all 1 until set from a screenshot).
No lighting, no fog, no second texture.

What it rests on in the game, from a research pass over the compiled units
(`port/probe/tu/graphicslibxbox/render_mesh.cpp`, `render_method_submit.cpp`, `render_structure.cpp`,
`render_objects.cpp`, `render_player_view.cpp`, `render_cameras.cpp`) and my own reading of the functions named:

- **One draw function**: `render_mesh_part(geometry, mesh, part, entry point, subpart selection, materials)`
  (`render_mesh.cpp:134`), reached through `render_method_submit_draw_mesh_part` (`render_method_submit.cpp:530`)
  from structure clusters (`render_structure.cpp:2136`), instanced geometry (`:1819`), objects
  (`render_objects.cpp:1070`) and object instances (`:2090`). `render_method_submit_draw_mesh_part` first tries a
  cached command buffer (`render_method_submit_try_submit_cached`, when `g_render_hiz_stencil_enabled` and the entry
  point is 1 to 8), which never reaches `render_mesh_part`: hence the flag in the `render_objects.cpp` hook.
- **Buffers**: the mesh's first vertex buffer and index buffer come from the geometry's resource block
  (`c_rasterizer_vertex_buffer`: declaration, stride, count, the D3D vertex buffer, whose `Format.BaseAddress << 2`
  is the data; `c_rasterizer_index_buffer`: primitive type 3 a triangle list or 5 a strip, the D3D index buffer's
  `Address` and `Size`). Indices are 16 bits. Vertex and index data were byte-swapped to little-endian when their
  page was read (`port/data/resource_swap.cpp`), element by element; packed elements stay packed.
- **Vertex layouts** (`rasterizer_vertex_definitions.cpp`): declaration 1 "world": float3 position, float2 texture
  coordinate, three packed normals, 32 bytes; 2 "rigid": four unsigned 16-bit normalised position, two unsigned
  16-bit normalised texture coordinate, three packed normals, 24 bytes; 3 "skinned": rigid plus four node indices
  and four weights as bytes, 32 bytes; lightmap coordinates in a second buffer (two unsigned 16-bit normalised).
  The NV2A reads 16-bit values only as signed: a vertex program adds 65536 to the negative ones (a compare and a
  multiply-add), so the game's buffers can be drawn where they are.
- **Constants** (set on the shadow device; readable there as `m_Constants.VertexShaderF[n]` ONLY where the game
  sets them one at a time: the console's device drops a set of several at once, so 0 to 3 are not there and come
  through `xr_game_set_view_projection`, "What the rig found"): 0 to 3 the
  view-projection, one column a register (`clip.x = dot(float4(world, 1), c0)`, `render.cpp:433`); 4 to 7 the
  camera's forward, left, up and position; 12 to 14 the position's and texture coordinate's decompression
  (`position = raw * c12.xyz + c13.xyz`, `uv = raw * c14.xy + c14.zw`, `model_skinning.cpp:162`; not set for world
  geometry, which is not compressed); 16 on the node matrices, three rows of four a node (`render_mesh.cpp:71`:
  `world[r] = dot(row[r], float4(position, 1))`), one for a rigid mesh. When "the skinning constants are owned" the
  matrices go through `GpuBeginVertexShaderConstantF4` and are not in the shadow: `render_mesh_submit_rigid_matrix`
  and `render_mesh_submit_skinning` are in the same unit as `render_mesh_part` and can hand them over directly.
- **Material**: `materials[part->material_index].render_method.index` is a render method tag; its postprocess
  definition gives `query_texture_transform(_runtime_queryable_property_diffuse_map, &transform, &bitmap_tag,
  &bitmap_index)` (`render_method_definitions.cpp:57`: the texture coordinate's scale and offset), `alpha_blend_mode`
  (the same enumeration as the screen draws') and `flags & 2` (alpha test, reference 128). The bitmap's texture
  header comes from `bitmap_group_get_xenon_hardware_format(tag, index, &texture_ref, &bitmap, 0)`.
- **Depth and culling**: the camera's projection maps the near plane to clip depth 1 and the far one to 0, always
  (`render_camera_build_projection`, `render_cameras.cpp:306`; the "floating point Z" flag only picks the compare
  and the clear value). The mesh programs turn that round into the depth buffer's units, near at 0, for the one
  less-or-equal test. Ordinary opaque geometry culls clockwise triangles (`CullMode 2`), mirrored instances
  counter-clockwise (6), two-sided structure sets none; the hook reads the mode the pass set
  (`D3DDevice_GetRenderState_CullMode` on the shadow device), and the depth test and write flags likewise.
- **Passes**: the game calls `render_mesh_part` for the same part once per pass with a different entry point
  (`e_entry_point`, `render_method_definitions.h:35`): `c_player_view::render_albedo`
  (`render_player_view.cpp:2114`: first person, objects, structure at `albedo`; then the decal-like object parts at
  `default`), `render_static_lighting` (`:2239`: objects at `static_prt_quadratic`, which `render_mesh_part` turns
  into `static_sh`, the `static_prt_*` or `static_per_vertex_color` by the mesh; the structure's lighting), the
  transparents (`c_transparency_renderer::render`, depth read-only, clockwise culling). "Which pass draws a surface"
  above is what the hook makes of them.
- **Where the nodes come from**: only `render_mesh_submit_rigid_matrix` (instanced geometry) and
  `render_mesh_submit_skinning` (objects: a model's node array for a skinned mesh, one node of it for a rigid one;
  object instances: one composed matrix). The game resubmits when the array's address or count changes and at every
  frame's start (`c_rasterizer::begin_frame` clears its record), which is what the hook's serial number follows.
- **Other views that submit the scene**: a texture camera's view (`render_texture_camera_view.cpp`, flagged by
  `g_texture_camera_render_active`): the first one's is drawn before the frame, into the frame's buffer, and copied to a
  texture of the cache (`xr_game_camera_begin`); the reflection's and the refraction's are not. The lightmap shadows' views
  use `shadow_generate`: not drawn.

## Textures

`xr_bitmap.c` converts nothing. The map converter (`tools64/h3x_native.py`, `h3x_cut.py`) writes a map's textures in the
NV2A's own formats and order, at the sizes that fit, and the GPU reads them in the map's pages. A map's texture still in
the Xbox 360's layout is not drawn, and the log has `ERROR: bitmap ... is not drawn` with its format and size; only the
terrain's blend maps stay so (`xr_bitmap_terrain_weights` works the layers' weights out of them). Normal maps, floating
point, cube maps, arrays and volumes are not drawn through it.

A texture the game made at run time and fills itself (the glyph cache) is read by the GPU where it is, if its rows are
plain and its format one the NV2A has; any other run-time texture is one of the Xbox 360 renderer's targets and is not
drawn.

## Unverified

Ran on xemu, not on a console: everything in the test screen. Not run at all: everything else. In particular:

- **Scissor** (`NV097_SET_WINDOW_CLIP_*`, all eight rectangles set to the scissor): not from the Halo CE device, which
  never scissored. The encoding is pbkit's start-up code's.
- **Vertex programs of our own**: the Halo CE device ran that game's Direct3D-compiled programs, which scale to the
  screen with constants -38/-37; ours scale with their own constants. Compiled by nxdk's vp20compiler.
- **Texture memory is ordinary cached memory**, not write-combined, and the glyph cache is sampled from the game's
  own memory in place: both rest on the GPU's reads seeing what the processor's cache holds.
- **What the Xbox 360's screen shaders compute**: the decompiled game has only their use, not their code. Explicit
  shader 2 (GUI) and the text shader are drawn as texture times vertex colour; the alpha multiplier constant is
  taken as 1 (our target is plain 8-bit). Emblems (shader 63) are drawn as their first texture only.
- **Alpha-only textures**: the Xbox 360 gives one black or white colour as its header says, the NV2A white.
- **Gamma**: texture colours go to the screen in the Xbox 360's piecewise gamma encoding, which is close to a
  television's, with no conversion.
- **The game's render size against the frame buffer**: the hooks scale the game's window to the frame buffer. Seen
  on the rig at 640x480 against 640x480 and, on a widescreen console (the dashboard's flag: the game draws 854x480,
  port/xbox/src/nx_video.c), at 854x480 against 640x480. The 2D path's half-pixel shift (`xr_2d.c`) is in the
  buffer's pixels, so a squeezed draw is an eighth of a pixel right of where the game meant it.
- **The texture conversion against real maps**: `xr_bitmap.c` uses upstream's level layout (which upstream checked
  against every retail bitmap) but moves the blocks itself; no retail bitmap has been through it.

The mesh path has run on the rig's emulator only (the cubes, and the main menu's scene: world and rigid meshes with
textures from the map; whether that scene has a skinned mesh in it I have not checked, so the skinned program is
seen only on the test cube). On a console nothing of it has run. Its arithmetic has been checked on the build
machine (`check/run.sh`): for the three test cubes at five
angles, the compiled programs, run by an interpreter over the constants, vertex arrays and indices the real code
set, give every vertex the position, depth, w and texture coordinates worked out directly (to the last bit of a
pixel; within one of the depth buffer's 16.7 million units), 12 triangles each (the strips' restarts included), and
the triangles that turn counterclockwise on the screen are the near faces, the ones the game's cull mode keeps. That
covers the constants' layout, the 16-bit sign repair, the nodes' addressing and the screen mapping; it says nothing
of how the hardware fetches, rounds, clips or culls:

- **The mesh vertex programs on the GPU**: the skinned one gives the address register 3 * node - 32, so -32 to 136,
  and relies on it rounding down (`ARL` as NV_vertex_program defines it) and on the table index being that plus the
  instruction's constant: true in the emulator's source and in the check's interpreter (written from the same field
  layout); on the console untested, and the register's range there is not known to me.
- **The sign repair of 16-bit numbers** (a compare, then 65536 added): exact in the check, if the NV2A hands the
  numbers over as the integers they are (array type 5, the retail runtime's SHORT), and bytes as 0 to 1 in memory
  order (type 4, its PBYTE).
- **Vertex arrays read in the game's memory**: through the all-memory window `xr_start` binds for vertices and
  textures (the game's pool is above 64 MB on a 128 MB console, beyond pbkit's own windows). Drawn from on the rig. While a frame that drew from a
  page is still in the push buffer, the game's pager may reuse the page: wrong triangles for that frame. Nothing
  holds the pager back yet (textures are copied, so they are safe; vertices are not).
- **Triangle facing**: that "clockwise" in the game's cull mode and in the NV2A's front face register mean the same
  triangles is from the Halo CE device's mapping, not from a picture.
- **Depth precision**: 24 bits, the game's near and far planes as they are. The main menu's camera has its near
  plane at about 0.007 world units (the logged projection: clip depth is 0.007 for every point, w the distance), so
  the buffer's units run out fast: about 12 a world unit at a distance of 100, 0.1 at 1000. The menu's scene comes
  out in the right order all the same; surfaces close together far away will flicker. The Xbox 360 had a floating
  point reversed depth buffer for exactly this; the NV2A's W buffering (depth linear in distance) or its floating
  point depth format is the fix, not tried.
- **The split clear**: `xr_clear` sends a whole-surface clear as two rectangles because the rig's emulator drops
  a whole-surface depth clear ("What the rig found"). On a console the two add up to the one; not seen there.
- **The node table against pbkit**: the table's entries 58 and 59 are the ones the viewport registers load on this
  GPU; nothing pushes those registers once the renderer runs, and the nodes are sent again every frame.
- **The pass rule** ("Which pass draws a surface"): from the code, not from a frame. If the scene comes out with
  holes, or with surfaces drawn twice, the log's counts and that rule are the first place to look.
- **Texture camera views and anything else that renders the scene elsewhere**: only the two cases named above are
  kept off the frame.
- **The forward pass** (`c_player_view::render` with stages removed): the stages kept are the game's own functions,
  unchanged, so the risk is in what the removed ones did besides drawing; none was found to do anything else, by
  reading their callers' side, not their bodies.

## Next

1. (Done on the rig: the cubes, and the main menu's scene behind its 2D.)
2. The grey surfaces. About a quarter of the menu scene's parts have no texture the renderer finds: their material
   has no "diffuse map" among its queryable properties (three of the first ten parts of a logged frame came with no
   texture header at all), or the map is of a format not drawn (the log names several DXN bitmaps), or it had not
   been paged in. The template names every texture parameter (`base_map`, `base_map_m_0`, `detail_map`, ...): binding
   by those names, per kind of render method, is the next step for materials, with a second texture stage for the
   detail map. The log's `game:` lines every 600 frames say how many parts were drawn, grey, or left out and why.
3. Lighting, the cheap way: the structure's lightmap as a second texture (its coordinates are a second vertex
   buffer, two unsigned 16-bit numbers; what the lightmap bitmaps hold, and how to reduce it to one colour texture
   when converting, is still to be read out of the game), a constant ambient and one direction for objects. Then
   fog as the NV2A's own fog from the vertex program's distance.
4. The HUD: `chud_draw_widget_geometry` with the anchor transform on the CPU or in a vertex program, flat rather
   than curved at first.
5. Decals (`c_decal::render`: world vertices, a strip of four or an indexed list) and particles through the same
   mesh draw; water as a plain blended surface.
6. (Done: split screen.) Each view of a split screen starts at its own surface's corner on the Xbox 360
   (`c_player_view::setup_camera` moves `window_pixel_bounds` to (0, 0) and keeps the view's place in
   `window_offset`; `screen_postprocess_blit_player_view` copied the view there). Every hook that hands
   `xr_game_set_window` a player view's window adds that offset, and `xr_game_set_window` sets the scissor to the
   window, so nothing a view draws lands in another (xr_game.h).
7. Speed: the albedo and lighting stages still walk the scene twice (the second walk draws almost nothing here);
   one walk needs the lighting stage's few draws moved or found another way. On a console: `NV097_INLINE_ARRAY`
   for the 2D vertices (half the push buffer words).
