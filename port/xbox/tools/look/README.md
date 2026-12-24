# look: option sets for 128 MB consoles

Files of arguments for `h3x_resources.py` (`@FILE`: one argument a line, `#` lines are comments; H3X_RESOURCES.md,
"Sizes by path, the first person's floor, option files"). They only choose sizes and what is left out. The 64 MB
console's option sets are in `mb64/`, for the `h3x_resources.py` of [port/xbox/tools64](../../tools64) (they use
its options: `--cut`, `--keep`, `--repoint`, `--one-permutation`, ...). The disc converter ([port/xbox/converter/recipes.py](../../converter/recipes.py))
names which files each map of each disc is converted with.

| file | what |
|---|---|
| `menu_base.args` | the options the shipping `mainmenu.map` was converted with |
| `menu_look.args` | the main menu on 128 MB: Spartan and Elite at their retail sizes, the scene behind the menus at 256 |
| `valhalla_base.args` | the options the shipping `riverworld.map` was converted with, less the two switches below |
| `drop_elite.args` | no Elite in a level: its models, animations and textures (8.4 MB of Valhalla's page cache at tier a's sizes: animations 6.7, models 0.4, textures 1.1). A player who chose the Elite is then shown as a Spartan (`--drop-alias`, on by default: H3X_RESOURCES.md) |
| `drop_sky.args` | no sky model in Valhalla (the console draws its gradient) |
| `tier_a.args`, `tier_b.args`, `tier_c.args`, `tier_c_stretch.args`, `tier_d.args` | the sizes of each tier; every file is whole |
| `mp128.args`, `mp128_<map>.args` | the other multiplayer maps on 128 MB, around tier a (the order is in `recipes.py`; so are the light and the colours, one rule for every level) |
| `campaign_look.args` | Sierra 117's extras on 128 MB, after tier a: the campaign's characters at the Spartan's sizes |
| `mb64/` | the 64 MB console's main menu (`mainmenu64.args`) and multiplayer maps (`base64`, `cut64`, `<map>64`, `look68`, `weapons64`, `<map>68`) |

A level (the same files for any multiplayer map; only `drop_sky.args` names Valhalla's own sky). The page cache block
is what a 128 MB console gives a Valhalla game; each tier leaves about 1 MB of it for sound and 0.3 MB for the HUD's
sprite sheets:

    a          the block of today, 38,272 KB    @look/valhalla_base.args @look/drop_elite.args @look/drop_sky.args @look/tier_a.args
    b          about 5 MB more, 43,392 KB       @look/valhalla_base.args @look/drop_elite.args @look/drop_sky.args @look/tier_b.args
    c          the paging patch, 46,912 KB      @look/valhalla_base.args @look/drop_sky.args @look/tier_c.args
    c stretch  its working default, 48,832 KB   @look/valhalla_base.args @look/drop_sky.args @look/tier_c_stretch.args
    d          about 20 MB more, 58,752 KB      @look/valhalla_base.args @look/drop_sky.args @look/tier_d.args

Tier c is the shipping tier: tier a, the Elite, every first-person weapon at 256 and the ground's grain at 512
(45,288 KB necessary, measured; if it must shrink, the grain goes first: `--policy=terrain=256` after the file). The
Elite costs more than the step from a to b, so b spends its 5 MB on textures and still leaves the Elite out.

Measured by conversion (bytes necessary, zone set 0): a 35,560 KB; b 38,584 KB; c 45,288 KB; c stretch 46,120 KB; the
Elite alone +8,432 KB; the sky's model and textures (no `drop_sky.args`) +580 KB. d (about 55,500 KB) is worked out
from the converter's plan, not converted; the plan's figure for b was 2% over what the conversion gave.

The main menu, whatever the tier: `@look/menu_base.args @look/menu_look.args`.

Options given after a file win where an option holds one value (`--sound`, `--fp-budget`, `--lightmap-side`,
`--texture-side`, `--npot`); `--side`, `--raise`, `--drop` and `--policy` add up, and of several `--side` (or
`--raise`) that match a tag the first counts. So another agent's options go after these, and a `--side` that must
beat one of these goes before them.

`local/look/make_tiers.py` of the look agent's tree wrote b to d from a; edit the files themselves from here on.
What each tier needs, measured, is in the look agent's report (2026-12-01) and, for the tier in use, in the converted
map's `.report.txt`.
