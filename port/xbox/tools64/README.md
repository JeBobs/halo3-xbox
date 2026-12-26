# tools64: the converter of the 64 MB maps, and of the 128 MB levels

The maps of the 64 MB disc (build 75: the main menu and the eleven multiplayer maps) were made by a copy of
`port/xbox/tools` that grew apart from it while the 64 MB console was fitted: it cuts objects out of a map
(`--cut`, `--cut-forge-only`, `--keep`, `--repoint`, h3x_objcut.py), keeps one permutation of each model
(`--one-permutation`), trims the tag section (`--tags-trim`, `--drop-list`, h3x_trim.py), leaves out animations and
dual wielding (`--drop-animations`, `--no-dual-wield`), and has the 64 MB look's `--dxt1`, `--weapon-side` and
`--one-level`. The option files in `tools/look/mb64` are written for it.

This folder is that copy as it made those maps, with two changes. `h3x_hash.py` is `tools/h3x_hash.py`, which deflates
through zlib 1.3 when `$H3X_DEFLATE_LIB` names the converter's library, so that every computer writes the same
bytes. And `--sharper N` (below) makes the smaller textures from the largest. Without it the output is the tested disc's,
byte for byte. The disc converter runs this folder for a 64 MB console (`converter/recipes.py`, `map_tool`), with
`--sharper=0.5`.

Since 2026-12-24 it also makes the 128 MB console's levels, multiplayer and campaign, for `--sharper` and the baked light
in pairs (`--geometry-strip all,light-pairs`), with what only `tools/` had: the baked albedos (`tools/h3x_albedo.py`,
`--albedo-bake=on`; off here unless asked for; the 64 MB maps have `mean`, colours without textures), the terrain layers' maps at the
side chosen for them, and the glows' grain (`$H3X_GLOW_NOISE`). And the campaign's models have their equal vertices
joined (`twins`), their bones in runs (`node-runs`), a shorter list of triangles for when they are far
(`--detail-levels`, `tools/h3x_lod.py`; the multiplayer maps' too), and for two levels fewer triangles (`--geometry-reduce`,
`h3x_reduce.py`): "All eleven levels at 64 MB" in [SMALL_CONSOLE.md](../SMALL_CONSOLE.md). `tools/` still makes the 128 MB main menu.

## `--sharper N`: how a texture is made smaller

A 64 MB map holds most textures at an eighth of their size. The Xbox 360's own smaller levels, which were used for that,
were averaged again and again and are soft. With `--sharper` every level comes straight from the largest one, as
Sunder's cooker does it ("Bicubic Sharper"; N is its strength, Sunder's own is 0.5): a Catmull-Rom filter in linear
light, then an unsharp mask. The sizes, and so the memory, stay the same. `tools/h3x_texels.c` does the work, for
`h3x_sharper.py`; the converter builds it (`$H3X_TEXELS_LIB`), and without a C compiler the retail levels are used.

- Linear light only where the texture's format says its colours are gamma-encoded: the retail levels follow that too.
- **Cut-outs** (leaves, grass): a colour counts by its alpha, or the black round a leaf darkens it. The retail levels
  tell which textures those are: their visible colour stays the same from level to level.
- **Glow maps** (the lights of weapons, vehicles, armour) fade to black over the retail levels, so a map that began at a
  smaller level had them dark. The largest level kept here has the full light, and the ones below fade as Bungie's do.
- Left as they were: lightmaps, the interface, textures of 4 texels a side, DXT1 with see-through texels.
- `python h3x_sharper.py` (with `$H3X_TEXELS_LIB`) checks the filter. `h3x_nativecheck.py --sharper` checks only the
  layout of these textures.

Run it as `tools/` is run, from `port/xbox/tools` (the option files' paths are relative to it), for example:

    cd port/xbox/tools
    python3 ../tools64/h3x_resources.py retail/riverworld.map out/riverworld.map --maps-dir retail \
        @look/mb64/base64.args @look/mb64/cut64.args ...
