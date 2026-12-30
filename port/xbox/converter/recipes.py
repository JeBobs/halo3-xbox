"""What the converter makes: the maps, the options each is converted with (those of the discs the port was tested
with), the console programs and the settings of each kind of disc.

Options are h3x_resources.py's (port/xbox/tools64: map_tool), run in port/xbox/tools
(option files are read from look/ there); then h3x_animpack.py packs the map's animations (animation_options) and
h3x_order.py puts it in the console's byte order. A
map's stamp in the work folder holds its options, environment and animation options, so a work folder from an
earlier version makes again only what changed; RECIPE_VERSION is for a change none of those show (it is in the
banks' stamps too: raising it makes every bank again)."""

RECIPE_VERSION = 1

MULTIPLAYER = [
    ("riverworld", "Valhalla"),
    ("chill", "Narrows"),
    ("snowbound", "Snowbound"),
    ("isolation", "Isolation"),
    ("construct", "Construct"),
    ("salvation", "Epitaph"),
    ("guardian", "Guardian"),
    ("cyberdyne", "The Pit"),
    ("shrine", "Sandtrap"),
    ("deadlock", "High Ground"),
    ("zanzibar", "Last Resort"),
]

CAMPAIGN = [
    ("005_intro", "Arrival"),
    ("010_jungle", "Sierra 117"),
    ("020_base", "Crow's Nest"),
    ("030_outskirts", "Tsavo Highway"),
    ("040_voi", "The Storm"),
    ("050_floodvoi", "Floodgate"),
    ("070_waste", "The Ark"),
    ("100_citadel", "The Covenant"),
    ("110_hc", "Cortana"),
    ("120_halo", "Halo"),
    ("130_epilogue", "Epilogue"),
]

NAMES = dict(MULTIPLAYER + CAMPAIGN + [("mainmenu", "Main menu")])

# the maps the converted ones are built against (h3x_resources reads their shared resources)
SHARED_MAPS = ["shared", "campaign", "mainmenu"]

# the retail files every disc carries as they are (xbox_disc.py DEFAULT_FILES): the executable the console's
# program reads its resources from, the fonts, the map list and the campaign's file; the menus' map pictures (*.blf)
# are made textures (tools/h3x_pictures.py)
RETAIL_FILES = [
    "default.xex",
    "maps/shared.map",
    "maps/fonts/font_package.bin",
    "maps/images/*.blf",
    "maps/info/mainmenu.mapinfo",
    "maps/info/halo3.campaign",
]

# 128 MB: the memory is for what would else be read from the hard disk in play (the tags, the processor's pages, the
# sounds: SETTINGS), not for the largest textures. Those that carry no alpha the console draws as DXT1 (half the
# bytes, the same colours), the baked light at half the retail lightmap's side. After the look's options: the last
# --lightmap-side counts. Of the light a vertex the drawn word alone, and two in one: it was up to 15 MB of an area.
# --sharper: "Bicubic Sharper" (tools64/h3x_sharper.py)
_LEAN128 = ["@look/mb64/look68.args", "--lightmap-side=512", "--geometry-strip", "all,light-pairs",
            "--geometry-light-words", "1", "--sharper=0.5", "--albedo-bake=on"]

_CAMPAIGN = ["--sound=none", "--ui-side=128", "--ui-halve=1", "--policy=bump=none",
             "--side=ui\\halox\\common\\common_bitmaps\\emblems=32",
             "--side=ui\\halox\\start_menu\\panes\\common\\start_menu_emblems_ui=32",
             "--drop-flocks", "--drop=objects\\characters\\dervish\\fp\\*",
             "@look/tier_a.args", "--half-pairs", "none"]

_CAMPAIGN_EXTRA = {
    # Sierra 117: the campaign look, and the 448 physics foliage crates neither placed nor kept (build 72)
    "010_jungle": ["@look/campaign_look.args",
                   "--unplace=objects\\levels\\solo\\010_jungle\\foliage\\*",
                   "--drop=objects\\levels\\solo\\010_jungle\\foliage\\*"],
}

# the foliage alone, without the 128 MB level's look
# (The Ark and The Covenant were 0.1 and 0.8 MB over with every triangle: tools64/h3x_reduce.py)
_CAMPAIGN64_EXTRA = {"010_jungle": _CAMPAIGN_EXTRA["010_jungle"][1:],
                     "070_waste": ["--geometry-reduce=0.005"], "100_citadel": ["--geometry-reduce=0.008"],
                     # (2 to 9 MB over: SMALL_CONSOLE.md, "Geometry drawn from copies")
                     **dict.fromkeys(("020_base", "030_outskirts", "040_voi", "050_floodvoi"), ["--draw-from-copies"])}

_LOOK128_OWN = {"chill", "construct", "cyberdyne", "deadlock", "guardian", "isolation", "salvation", "shrine",
                "snowbound", "zanzibar"}

# Every level's colours and light, on both consoles: about half of a level's colour maps are linear and were drawn as
# they are, far too dark (The Covenant's grass 19 of 255, The Ark's cliffs 12), so they are taken to the display's terms
# (h3x_display.py), and the baked light goes with them: at the exposure of the Xbox 360's camera, 0.39 times as bright
# as it was fitted to the dark colours. That is High Ground's 0.58 (build 87, fitted to pictures of the original) at the
# program's usual light gain of 1.8 instead of its own 1.5: (1.5 / 1.8) ^ 2.2 x 0.58, the same picture with more room
# above it before the light clips. High Ground and Sandtrap are at their camera fx's own lower limit; where that leaves
# the exposure free it is half a stop less than with the dark colours (the reference's k 1.866, not 2.6389): the
# original goes to a log-average luminance of 2 ^ the camera fx's adjustment (camera_fx_settings.cpp), and Valhalla,
# Guardian, Isolation and The Covenant come nearest to it so. The original's sunlit sand on Sandtrap is (185 165 125),
# its grass on Isolation (75 to 102, 75 to 109, 52 to 68) and on The Covenant (69 to 111, 75 to 117, 58 to 83); its
# median screen brightness on Guardian is 30 to 53, on High Ground 124 to 137.
_LIGHT = ["--linear-colours=display", "--lightmap-exposure=camera", "--lightmap-k-scale=0.39",
          "--lightmap-exposure-reference=1.866,-4.8365,0.4378"]
# Every level's materials (upstream's build 96 had both for Sandtrap): a terrain whose base map lies once over it gets its
# grain from the detail map, and a common shader's maps that the console does not draw give it their mean colour, on 128
# MB where they cannot be baked, on 64 MB always (h3x_albedo.py)
_MATERIALS = {128: ["--terrain-grain-detail=*"], 64: ["--terrain-grain-detail=*", "--albedo-bake=mean", "--albedo-texels=16384"]}
# Every level's sky: its model painted into one picture, as the Xbox 360 lights it and through the level's own air
# (h3x_sky.py). 128 MB: about a texel a pixel of the console's screen; 64 MB: the two skies full of stars alone
_SKY = {128: ["--sky-panorama=2048x256"],
        64: ["--sky-panorama=1024x128", "--sky-small=2048x256", "--sky-small-for=sky_night", "--sky-small-for=space"]}
_SKY_ALWAYS = ["--sky-own-light", "--sky-skip=fx_,lightning,waterfall_mist", "--drop-painted-skies"]
# (skies of rooms and cutscenes that are looked down into: the Ark's map room, the Citadel, Halo's hull, space)
_SKY_OWN = {"070_waste": ["--sky-elevation-for=sky_02=-30,34", "--sky-elevation-for=cinematic=-44,20"],
            "100_citadel": ["--sky-elevation-for=sky_02=-30,34"], "120_halo": ["--sky-elevation-for=sky_01=-30,34"],
            "130_epilogue": ["--sky-elevation-for=space=-32,32"]}
# (Epitaph's holograms and glass make the light the Xbox 360 measured far brighter than its lightmap says)
_LIGHT_OWN = {"salvation": ["--lightmap-exposure=percentile"]}

_MB64_OWN = {"chill", "construct", "cyberdyne", "deadlock", "guardian", "isolation", "riverworld", "salvation",
             "shrine", "snowbound", "zanzibar"}

# (builds 89 and 91) textures raised into the graphics memory the smaller animations leave: the guns players start
# with, the arms, the Spartan, then the level's own (look/raises/<map>.<console>.args). They go FIRST among a map's
# options, so that their --side and --weapon-side win as the first match. Build 91 chose them again: on 64 MB the
# sharper crosshairs and dual wielding took the room first, so only Construct, Guardian and Epitaph have any left.
_RAISES = {
    64: {"construct", "guardian", "salvation"},
}

# (build 89) the sheen masks (base maps' alpha) a 64 MB map keeps: only where they fit; the others' base maps lose them
# (H3X_MASK_FLOOR=0) and the program takes a third of their specular instead (xr_game.c object_specular)
_MB64_MASKS = {m for m, _ in MULTIPLAYER} | {"005_intro"}


# the terrain without layer maps, its colour in the lightest layer's base map entry
_TERRAIN64 = ["--terrain-layer-side=0", "--terrain-colour-entry=base"]


def map_options(console, name):
    """h3x_resources.py's options for a map on a console of 128 or 64 MB: the texture raises first, then the
    recipe."""
    raises = [f"@look/raises/{name}.{console}.args"] if name in _RAISES.get(console, ()) else []
    # ("Bicubic Sharper" at its usual strength, tools64/h3x_sharper.py)
    # (the main menu's too: its camera fx holds one exposure, which the light is baked at)
    light = _LIGHT + _LIGHT_OWN.get(name, []) + (_MATERIALS[console] + _SKY[console] + _SKY_ALWAYS + _SKY_OWN.get(name, []) if name != "mainmenu" else [])
    # (what is small on the screen is drawn with fewer triangles, tools/h3x_lod.py)
    levels = ["--detail-levels"] if name != "mainmenu" else []
    return raises + _recipe(console, name) + light + levels + (["--sharper=0.5"] if console == 64 else [])


def _recipe(console, name):
    if console == 128:
        if name == "mainmenu":
            return ["@look/menu_base.args", "@look/menu_look.args"]
        if name == "riverworld":
            return (["@look/valhalla_base.args", "@look/drop_elite.args",
                     "--drop=levels\\multi\\riverworld\\sky\\*", "--raise=levels\\multi\\riverworld\\*=128",
                     "@look/tier_a.args"] + _LEAN128)
        if name in dict(MULTIPLAYER):
            options = ["@look/lean128.args", "@look/valhalla_base.args", "@look/drop_elite.args",
                       f"--drop=levels\\multi\\{name}\\sky\\*"]
            if name in _LOOK128_OWN:
                options.append(f"@look/mp128_{name}.args")
            options += ["@look/tier_a.args", "@look/mp128.args"]
            return options + _LEAN128 + ["--terrain-side=256", "--terrain-layer-side=256", "--albedo-texels=65536"]
        if name in dict(CAMPAIGN):
            # (twins, node-runs: no triangle changes; an officer's uniform and Truth's clothes have more bones than the
            # console's constants, marines, elites and the Arbiter more than its shaded program's)
            return (_CAMPAIGN + _CAMPAIGN_EXTRA.get(name, []) + _LEAN128 +
                    ["--geometry-strip", "all,light-pairs,twins,node-runs"])
    elif console == 64:
        if name == "mainmenu":
            return ["@look/mb64/mainmenu64.args"]
        if name in dict(MULTIPLAYER):
            options = ["@look/mb64/base64.args", "@look/mb64/cut64.args", f"--drop=levels\\multi\\{name}\\sky\\*"]
            if name in _MB64_OWN:
                options.append(f"@look/mb64/{name}64.args")
            options += ["@look/mb64/look68.args", "@look/mb64/weapons64.args"]
            if name in _MB64_OWN:
                options.append(f"@look/mb64/{name}68.args")
            return options + _TERRAIN64
        if name in dict(CAMPAIGN):
            return (["@look/mb64/campaign64.args"] + _CAMPAIGN64_EXTRA.get(name, []) +
                    ["@look/mb64/look68.args", "@look/mb64/weapons64.args"] + _TERRAIN64)
    raise KeyError(f"no recipe for {name} on {console} MB")


def map_environment(console, name):
    """Settings the map's converter reads from its environment: a 64 MB map's sheen masks (tools64 h3x_native.py:
    232, a mask this near white everywhere dropped; 0, every mask dropped)."""
    if console == 64 and name != "mainmenu":
        return {"H3X_MASK_FLOOR": "232" if name in _MB64_MASKS else "0"}
    if console == 128 and name != "mainmenu":
        return {"H3X_GLOW_NOISE": "1"}      # (the glows' grain, as port/xbox/tools has it)
    return {}


def animation_options(console, name):
    """h3x_animpack.py's options: multiplayer maps' animations within 2 degrees and 10 mm of the original, first-person
    ones within a quarter of that, 0.5 degree and 2.5 mm (codec 10, build 91), the campaign's and the main menu's packed
    without loss (codec 9, build 88)."""
    return ["--lossy", "2.0"] if name in dict(MULTIPLAYER) or (console == 64 and name != "mainmenu") else []


def map_tool(console, name):
    """The converter that makes a map: port/xbox/tools64 (the 64 MB work's own h3x_resources.py and the modules beside
    it, which have the options of look/mb64: --cut, --keep, --repoint, --one-permutation, ..., the light in pairs and
    --sharper), for every map of both consoles."""
    return "h3x_resources64"


def sound_options(name):
    """h3x_sound.py's options (a 64 MB disc's banks are the 128 MB disc's): the radio squelch around the story's
    radioed lines is the campaign's alone."""
    return [] if name in dict(CAMPAIGN) else ["--radio-squelch", "off"]


# the console programs (default.xbe), built from this repository: packaged beside the converter in programs/
PROGRAMS = {
    (128, 733): "programs/128mb/default.xbe",
    (128, 933): "programs/128mb-933mhz/default.xbe",
    (128, 1100): "programs/128mb-1.1ghz/default.xbe",
    (128, 1400): "programs/128mb-1.4ghz/default.xbe",
    (64, 733): "programs/64mb/default.xbe",
}

CPU_CHOICES = [
    (733, "733 MHz (a stock console)"),
    (933, "933 MHz (CPU upgrade)"),
    (1100, "1.1 GHz (CPU upgrade)"),
    (1400, "1.4 GHz (CPU upgrade)"),
]

# the console settings each disc carries (halo3-xbox.txt beside default.xbe)
SETTINGS = {
    # what each map's graphics leave free keeps its tags and its sounds from the hard disk: tools/h3x_memory128.py works
    # the lists out from the converted maps (again when a map's size changes)
    128: ["HALO3_XBOX_LARGE_PAGING=1",
         "HALO3_XBOX_TAG_MEMORY_MAPS=005_intro=37696 010_jungle=25600 020_base=24832 030_outskirts=17344 "
         "040_voi=21056 050_floodvoi=19456 070_waste=30016 100_citadel=23680 110_hc=34944 120_halo=29504 "
         "130_epilogue=32640",
         "HALO3_XBOX_SOUND_MEMORY_MAPS=mainmenu=7808 riverworld=17984 chill=17536 snowbound=6656 "
         "isolation=15744 construct=15488 salvation=16320 guardian=15488 cyberdyne=15552 shrine=14656 "
         "deadlock=7936 zanzibar=6912 005_intro=7936 130_epilogue=12992",
         "HALO3_XBOX_SOUND_MEMORY_KB=4096"],
    # (build 89) each map's tag memory from the 64 MB program's measured memory, never less than build 88 had but for
    # Last Resort; the decorators off (they halve the 64 MB program's frame rate)
    64: ["HALO3_XBOX_TAG_MEMORY_MAPS=chill=6720 construct=7168 cyberdyne=4928 deadlock=3840 guardian=6144 "
         "isolation=5440 riverworld=7168 salvation=7168 shrine=4992 snowbound=3456 zanzibar=2816",
         "HALO3_XBOX_OBJECT_SHADING=2",
         "HALO3_XBOX_DECORATORS=0"],
}

# about how big the converted files are (MB: map, bank), for the space check before a run
SIZES_MB = {
    "mainmenu": (34, 11), "riverworld": (38, 21), "chill": (43, 17), "snowbound": (46, 18),
    "isolation": (43, 19), "construct": (43, 15), "salvation": (38, 18), "guardian": (42, 15),
    "cyberdyne": (43, 16), "shrine": (45, 20), "deadlock": (46, 20), "zanzibar": (47, 18),
    "005_intro": (46, 23), "010_jungle": (118, 71), "020_base": (126, 108), "030_outskirts": (138, 80),
    "040_voi": (139, 92), "050_floodvoi": (137, 87), "070_waste": (129, 116), "100_citadel": (154, 134),
    "110_hc": (101, 69), "120_halo": (118, 87), "130_epilogue": (39, 28),
}


def maps_for(console, campaign=True, multiplayer=True):
    """The maps a disc holds, in the order they are made: the main menu and Valhalla always (the menus need
    them), then the rest of multiplayer and the campaign."""
    names = ["mainmenu", "riverworld"]
    if multiplayer:
        names += [m for m, _ in MULTIPLAYER if m != "riverworld"]
    if campaign:
        names += [m for m, _ in CAMPAIGN]
    return names
