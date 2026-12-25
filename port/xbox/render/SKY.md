# The sky's middle step

Setting `HALO3_XBOX_SKY`: `gradient` (the default: two colours behind the level, nothing of the level's sky),
`layers` (this: the gradient, with some layers of the level's sky model over it), `model` (the sky model as the mesh
path draws it, which is wrong: below).

## What a Halo 3 sky is (Valhalla's, `levels\multi\riverworld\sky\sky`, 13 materials)

- **The dome** (`skydome`): albedo option "constant colour" = (0.004, 0.004, 0.063), nearly black, and a star map as
  self-illumination. Its blue is not in the model: it is the atmosphere pass (Rayleigh and Mie scattering from the
  sun's direction and colour, `s_weighted_atmosphere_parameters`), which the console's renderer leaves out. Drawn by
  the mesh path it is a black dome.
- **Five cloud layers** (`clouds_cumulus`, `_fore_frontlit`, `_hazy_wisps`, `_horizon`, `_patchy`; alpha blended or
  additive): the base map is only a mask; the picture is in `detail_map` and `detail_map2` (tiled 4 to 10 times,
  each scrolled by one to four animated parameters) and mixed by the albedo option (detail_blend,
  two_detail_overlay, two_detail_black_point). The mesh path draws the base map times a colour: white bands with
  hard edges.
- **Two mountain layers** (`mountains_snow`, `mountains_terrain`; opaque, bump mapped, the second a
  three_detail_blend), lit by the sky's own light and hazed by the atmosphere pass.
- **A matte painting** (`matte_waypoint_reverse`; alpha blended, its base map the picture).
- **Four sun layers** (`sun_halves`, `sun_ring`, `sun_lines`, `sundisk`; additive; the disc self-illuminated 50
  times over, for the Xbox 360's bloom).

## The middle step

The gradient stays as the dome. Of the sky model, `render_mesh.cpp`'s hook draws only the parts whose diffuse map
IS their picture: the opaque ones (the mountains, base map only), the additive ones whose albedo option is the
default or two_detail (the sun's four), and the alpha-blended ones with the default albedo and the 1x1 default
detail map (the matte painting). The dome and the clouds are left out. `render_objects.cpp`'s hook lets the sky
object through and notes its model's materials, by which the mesh hook knows a part of the sky.

Such a part is drawn (`xr_game_draw_mesh`): its texture as it stands, times the material's colour, with none of the
level's light; reading the depth and writing none; an opaque layer at 68% over the gradient, which stands in for the
haze; an additive layer added by its texture's alpha, without the Xbox 360's factor of 50.

What the map must keep for it (the delivered maps drop `levels\multi\riverworld\sky\*` whole): the sky's model
('mode' `levels\multi\riverworld\sky\sky`) and seven bitmaps of `levels\multi\riverworld\sky\bitmaps\`:
`matte_waypoint_reverse`, `mountains_snow`, `mountains_terrain_base`, `sun_halves`, `sun_ring_base`,
`sun_lines_base`, `sundisk`. Not needed: every `clouds_*`, `smoke_billow`, `mountains_terrain_detail_1` to `_3`,
`sun_lines_detail`, and the two bitmaps of other levels the dome and a cloud layer use (`snowbound\sky\bitmaps\stars`,
`lighting_reference\sky\bitmaps\clouds_altocumulus`).

Cost in the map: Valhalla as delivered with those kept (the matte painting and `mountains_snow` at 512 a side,
`mountains_terrain_base` at 256, the sun's maps at 128 and 32) has 31.18 MB of "bytes necessary" against 30.95:
+240 KB (0x01f2f000 against 0x01ef3000). The conversion's options, in place of
`--drop 'levels\multi\riverworld\sky\*'`:

    --drop 'levels\multi\riverworld\sky\bitmaps\clouds_*' --drop 'levels\multi\riverworld\sky\bitmaps\smoke_billow'
    --drop 'levels\multi\riverworld\sky\bitmaps\mountains_terrain_detail_*'
    --drop 'levels\multi\riverworld\sky\bitmaps\sun_lines_detail'
    --side 'levels\multi\riverworld\sky\bitmaps\matte_waypoint_reverse=512'
    --side 'levels\multi\riverworld\sky\bitmaps\mountains_snow=512'
    --side 'levels\multi\riverworld\sky\bitmaps\mountains_terrain_base=256'
    --side 'levels\multi\riverworld\sky\bitmaps\sun_*=128' --side 'levels\multi\riverworld\sky\bitmaps\sundisk=32'

## The rest, not built

- The cloud layers: a draw of their own, as the water has: a vertex program giving two or three texture coordinates
  from the model's one (each with its own scale and animated offset), two or three stages, and a register combiner
  set-up per albedo option (mask alpha times detail; the detail blends).
- The dome's colour from the level's atmosphere instead of the two settings' colours: the scattering worked out
  once a dome vertex on the processor (the formula is not in the decompiled game: its shaders are microcode in the
  maps; it would be rebuilt from the parameters).
- Haze on the mountains by distance rather than one opacity; the mountains' detail maps and bump maps.
