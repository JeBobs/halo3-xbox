# The sky, and how bright a view is

## The level's sky

On the Xbox 360 a sky is an object like any other: a dome, layers of cloud, mountains, a matte painting, each a blended surface over
much of the screen. That is too much for the NV2A, so the map converter paints it into one picture and the console draws that.
Nothing of it is chosen by hand for a level; it all comes from the map's own tags:

| What | Where |
|---|---|
| The sky model's light (nine spherical harmonics a colour, in its render model's tag), the level's air before it, where the eye is, which rooms see which sky | `tools/h3x_skylight.py` |
| The painter: a surface has albedo x E(normal) + self-illumination, in linear light, behind the air by its distance; then the tone curve | `tools/h3x_skybake.py` |
| The picture (DXT5) into the map, in the place of a bump map without data; the dome's word and the sun's two into the sky model's material references | `tools/h3x_sky.py` |
| The dome's colour (lit and hazed on the console, because the exposure moves), the picture over it, the sun and its glow | `xr_game.c` (`xr_game_sky_model`), `xr_fog.c` (`xr_fog_sky_surface`) |

A night's stars are not in the picture either: the game tiles single texels over the dome, about half a pixel each here. The painter
carries the brightest 2,047 to their places and lists them behind the picture (8 KB: `star_list`), and `sky_stars` in `xr_game.c`
draws each as a point of light. The dome's colour is stored as its square root, so that a dark night keeps its steps. Maps and
program go together: a map from before the stars shows a dome too bright or too dark.

Neither is a sea's depth. On the Xbox 360 a sky's sea is a surface like any other and hides what lies under it; in the picture it
is behind everything, so the bed of The Covenant's sea stood before it, and the feet of the rocks (28,000 triangles), and 18,000 of
Last Resort's. The converter lists the triangles of a sky's flat, opaque parts where the level stands, holes and all
(`h3x_skybake.py`, `sea_of`; 5 KB at most, behind the picture and its stars), and `xr_game_sky_sea` draws them into the depth alone,
right after the picture. Their colour as seen from above, in the sky model's fifth material reference, takes the dome's place
under the horizon, where the picture ends. A sky's hills hide nothing yet: their place in the picture is right for one eye only.

The sun is not in the picture: it is drawn at its own place and size, and its glow is as strong as the share of its pixels that is
seen (Direct3D's visibility tests).

`HALO3_XBOX_SKY`: `gradient` (the default: the above), `layers` and `model` (the sky model's own parts, for comparisons: the mesh path
knows neither its albedo options nor its light).

## Light

- **Tone curve.** The Xbox 360 shows light as x = 0.669 x exposed light, at most 1; 1.5x - 0.5x^3; then ^(1/2.2). The painter uses it as
  it is. The level's light is baked at an exposure of its own a BSP (`port_xbox_area_light` evens them out).
- **Exposure.** The game's own (`xr_exposure.c`), and in a cutscene the shot's with its `exposure_boost`.
- **An object without light is black.** The epilogue's ship is dark and exposed up by over two stops: whatever is not black there is lit
  by the cutscene's lamps. So there is no least light for objects, and a light of zero is a light, not one that is not known.
- **Cutscene lamps** come with a gel, a picture before the lamp: the converter keeps its mean colour (`h3x_albedo.py`, `gels`).
- **Contrast and saturation** of a screen effect: `xr_game_screen_filter`. Its combiners end in a way of their own, which the
  fog's state must leave alone (`state.final_own` in `xr_core.c`).
- **Field of view.** A cutscene's is the same width on 4:3 and 16:9, as in the engine.

## The glow (`xr_game_glow`)

The engine's bloom, from the camera effect's own numbers (point, inherent share, intensity, three colours): what is over the point is
taken from the frame into a small picture, that is made smaller twice, and the three are added back up over the frame. The engine adds
light before its tone curve and we add colours after it, so the constants are fitted to the engine's sum, over sixteen frames and
eight levels' settings. What is brighter than white is not in our frame: a lamp glows no more than a white wall. `HALO3_XBOX_GLOW=0`
leaves it out.

## Ambient occlusion (`xr_ao.h`) and shadows (`xr_shadows.h`)

The files say how each works. Both are for 128 MB (1 MB and 0.8 MB) and off unless asked for (`HALO3_XBOX_AO=1`,
`HALO3_XBOX_SHADOWS=stencil` or the SHADOWS row of the settings). The occlusion reads the depth buffer as a texture, so
`rx_gpu.cpp` takes the compression off its tile when it is on. The shadows of the level's own light have smoothed edges
(`xr_soft_draw`; `HALO3_XBOX_SHADOWS=stencil,hard` leaves them as the stencil has them); a lamp's have hard ones. **It does nothing in xemu**, which keeps a float depth buffer as
fixed point; `check/ao_check.c` runs its passes over a made scene.

What they cost on a console, by the GPU's own clock (`HALO3_XBOX_GPU_TIMES=1` puts it into the log every 150 frames): the glow
1.4 to 1.6 ms a frame; the occlusion 9.5 ms; the shadows 21 ms in a cutscene's close-up, 4 more with its lamps' (the GPU's waits
for the processor counted). So the last two stay an option, and 64 MB have neither: their texture cache is 512 KB
(`HALO3_XBOX_TEXTURE_CACHE_KB=2048` with `HALO3_XBOX_POOL_MARGIN_MB=13120` shows them there, in a level with memory to spare).
