# The disc converter

A program with a window that turns **your own** Halo 3 for Xbox 360 into a disc for the original Xbox. It
converts every map and sound bank the way the tested discs were made, adds the console program, and writes a
disc image (`.iso`), a folder for the console's hard disk, or both.

No game data comes with the converter. It reads everything from your copy of Halo 3.

![The converter's window](screenshot.png)

## What you need

- **Halo 3 for Xbox 360**: a disc image (`.iso`) of your disc, or a folder with the disc's files
  (`default.xex` and the `maps` folder).
- **A 64-bit PC** with Windows 7, 8, 10 or 11, Linux, or a Mac. Windows 7 needs Service Pack 1 and Microsoft's update
  KB2533623 (or KB3063858, which replaced it); one that was kept up to date has both. 4 GB of memory make one map at a
  time; each further one takes 1 to 3 GB more.
- **Free disk space**: about 8 GB for the whole game as a disc image (11 GB with the hard-disk folder as
  well), or 3 GB for a multiplayer disc. Many maps at once need more: about 12 GB with eight. The converter says how much
  it needs before it starts.
- **Time**: a little under two hours for the whole game on a laptop with two cores (a Core i7-7500U; worked out from the maps
  timed on it), about 20 minutes for multiplayer only. A PC with more cores makes more maps at once: eight cores and 16 GB of
  memory should need about half an hour.
  You can use the PC meanwhile. If you stop it, the maps already converted are kept, and the next run goes on
  from there.

## Running it

**Windows**: unzip `Halo3XboxConverter-<version>-windows.zip` anywhere and run `Halo3XboxConverter.exe`. The
program is not signed, so Windows may say it "protected your PC": click **More info**, then **Run anyway**.

**Linux and macOS**: unzip `Halo3XboxConverter-<version>-linux-macos.zip` and run

```sh
python3 Halo3XboxConverter.py
```

It needs Python 3.8 or newer with Tk (Debian and Ubuntu: `sudo apt install python3-tk`; macOS: the python.org
installer has it), and numpy and Pillow, which paint the levels' skies (Debian and Ubuntu: `sudo apt install python3-numpy
python3-pil`; elsewhere: `python3 -m pip install numpy pillow`).
The small native libraries come built for Linux. On macOS the converter builds them the
first time with the Xcode command line tools (`xcode-select --install`).

## In the window

1. **Your Halo 3 for Xbox 360**: choose the disc image (or drop it on the window), or the folder of its files.
   The line under it says whether all 23 maps were found.
2. **Your console**:
   - **128 MB**: campaign and multiplayer. This is for consoles with upgraded memory, or for xemu set to 128 MB
     (xemu: Machine, Settings, System, Memory 128 MiB).
   - **64 MB**: a console as it came from the shop. Campaign and multiplayer, with smaller textures. The game
     needs about 128 MB free on the console's `E:`.
   - **Processor**: keep **733 MHz** unless your console has a CPU upgrade. Then choose its speed, so that the
     game's clock runs at the right rate.
   - **Campaign** and **Multiplayer**: leave one out to make a smaller disc in less time.
3. **Where it goes**:
   - **Disc image**: an `.iso` for xemu, or to burn to a DVD.
   - **Folder for the console's hard disk**: copy it to the console by FTP (for example to `E:\Games\Halo 3`)
     and start `default.xbe` from your dashboard.
   - **Maps at once**: leave it on Automatic. Since 1.16.0 the converter makes several maps side by side: one for every two
     processors, or three for every four cores where a core has one thread, as far as the free memory and disk space go.
     A smaller number leaves more of the PC for other things.
   - **Work folder**: the converted maps are kept here, so a second disc (the other output, or after a stop)
     takes minutes, not hours.

Then click **Convert**. **Show the log** shows what is happening, and each map's full log is in the work folder's
`logs` folder.

## Command line

The same converter without the window:

```sh
python3 Halo3XboxConverter.py --cli halo3.iso --iso "Halo 3 Xbox.iso" --console 128
Halo3XboxConverter.exe --cli halo3.iso --folder "Halo 3 Xbox" --console 64 --log convert.log
```

Options: `--console 128|64`, `--cpu 733|933|1100|1400`, `--iso FILE`, `--folder DIR`, `--work DIR`,
`--no-campaign`, `--no-multiplayer`, `--at-once N` (maps converted at once), `--jobs N` (processes for each map's
own pools; default: the processors shared between the maps),
`--discard-work` (delete the work folder at the end). The Windows program has no console, so give it `--log`
to see its messages.

## How it works

Several maps are made at once ([lanes.py](lanes.py)), the longest first, each with its sound bank made beside it. Inside a map
its textures, skies, lightmaps, animations and pages go to a pool of processes ([h3x_many.py](../tools/h3x_many.py)). A map that
fails beside others gets a second try by itself, in case the memory or the disk was full. The tools run at a lower priority than
your other programs. How many maps and processes there are changes nothing in the maps.

The slowest work, unpacking and packing the textures' blocks, is done many blocks at a time with numpy
([h3x_fast.py](../tools/h3x_fast.py)), with the same bytes as the plain Python it stands for:
[h3x_fastcheck.py](../tools/h3x_fastcheck.py) compares the two, and `H3X_PLAIN=1` in the environment keeps the plain code.

For each map the converter runs the repository's own tools with the options the tested discs were made with
([recipes.py](recipes.py)):

- [h3x_resources.py](../tools/h3x_resources.py) cuts the textures down and re-tiles them for the NV2A, strips
  geometry, re-bakes the lightmaps and repacks the map's resources. On every map but the main menu it takes the colour
  and detail maps the Xbox 360 stores in linear light to the display's terms, as the console draws every texture
  (`--linear-colours display`, [h3x_display.py](../tools/h3x_display.py)): about half of a level's colour maps, which
  were far too dark before (the grass of The Covenant was black). The baked light goes with them, one rule for every
  level (`_LIGHT` in [recipes.py](recipes.py)): the exposure of the Xbox 360's camera, fitted to its pictures. Materials
  and terrains have one rule too (`_MATERIALS`): the mean colour of the maps the console does not draw, and the
  ground's grain. The
  option sets are in
  [port/xbox/tools/look](../tools/look). A 64 MB console's maps are made by
  [port/xbox/tools64](../tools64), the copy of the tools they were made and tested with, which also cuts objects
  out and trims the tag section (1.0.0 ran the 64 MB recipes with `tools/` and stopped at Valhalla). Since 1.5.0
  the 64 MB maps have the 128 MB game's look, and the sheen
  masks only where they fit (Guardian, Epitaph). Since 1.6.0 they have dual wielding again (its animations page
  from the hard disk like the rest) and the crosshairs at the 128 MB game's sizes; Last Resort's decorators, which
  the 64 MB disc never draws, keep their tags but no data. Since 2026-12-24 `tools64/` makes the 128 MB console's
  maps too: textures at 256 where they were 512, by the sharper filter, and the memory that frees keeps the map's
  sounds and tags from the hard disk ([SMALL_CONSOLE.md](../SMALL_CONSOLE.md); `tools/h3x_memory128.py`).
- Each multiplayer map then raises some textures into the memory its smaller animations leave: the guns players
  start with, the arms and the Spartan first, then the level's own (`look/raises`, chosen for each map and console
  by what was left; on 64 MB only Construct, Guardian and Epitaph have room since the crosshairs and dual wielding).
- [h3x_animpack.py](../tools/h3x_animpack.py) packs the map's animations smaller: multiplayer maps within 2 degrees
  and 10 mm of the original at every frame, first-person animations within a quarter of that (0.5 degree, 2.5 mm)
  (codec 10), the campaign and the main menu without loss (codec 9). Its arithmetic is plain Python, float32 step by
  step, so every computer writes the same bytes.
- [h3x_order.py](../tools/h3x_order.py), the last step of a map, puts its header, tags, pages and string tables in the console's
  byte order (the Xbox 360's is the other way round), so the console converts nothing while it loads. It runs the
  console's own code for it (`port/data`), which needs a C++ compiler or the package's library; without either the maps
  stay as they were and the console turns them round itself, some seconds of a campaign level's load. The programs of
  before 2026-12-24 cannot read maps made with this step.
- [h3x_sound.py](../tools/h3x_sound.py) transcodes the map's sounds into a bank the console streams.
- [h3x_cubes.py](../tools/h3x_cubes.py) makes the level's cube maps small, for what objects mirror (`.h3c`).
- [h3x_pictures.py](../tools/h3x_pictures.py) makes the menus' map pictures (`maps/images/*.blf`, JPEG and PNG files on
  the disc) textures the console draws as they are.
- [h3x_mapinfo.py](../tools/h3x_mapinfo.py) puts the menus' map list (`maps/info`) in the console's byte order.
- The checksum salt the converted maps need is read from your disc's `default.xex`
  ([xex_salt.py](xex_salt.py)).

The disc is your disc's `shared.map`, fonts, map pictures and map information, the converted maps and banks,
`default.xbe` (the console program for your choice of memory and processor, with Halo 3's title ID 4D5307E6 in its
certificate, as [xbe_flags.py](../tools/xbe_flags.py) writes it at link time), and `halo3-xbox.txt` (its settings).
[xiso_write.py](xiso_write.py) writes the image in the original Xbox's disc format, without other tools.

The pages are compressed with zlib 1.3 ([port/xbox/tools/zlib](../tools/zlib), zlib licence) on every system,
so every copy of the converter writes the same files. The converted maps and banks are byte for byte those of
the build 91, 93 and 94 discs (128 MB: build 91's multiplayer maps, build 88's campaign and main menu; 64 MB: build
91's multiplayer maps, build 88's main menu), except the 128 MB main menu, where a newer tool keeps one first-person
plasma rifle texture a little larger (20 KB). Since then the 64 MB maps' textures are made smaller by a sharper filter
(`--sharper`, [tools64/README.md](../tools64/README.md)), so those maps differ from the discs', and since 2026-12-24
the 128 MB ones do too.

## Building the packages

The converter runs from this folder as it is: `python3 converter_main.py`. It then takes the console program you built
(`build-xbox-rxdk/xbe/default.xbe`: [README.md](../../../README.md), "Building") where `port/xbox/programs` has none, and builds
its libraries with `cc`, `gcc` or `clang` ([h3x_cc.py](../tools/h3x_cc.py)). The packages add the console
programs (`port/xbox/programs/<128mb|128mb-933mhz|128mb-1.1ghz|128mb-1.4ghz|64mb>/default.xbe`: since 1.17.0
build 111's, which take the maps of 1.15.0 and later: with 1.14.0's campaign maps the larger pictures of the people, the glows and the shine are missing,
with older ones the new grounds and the round counters too; the 64 MB one goes with the 64 MB maps and the `halo3-xbox.txt` of 1.12.0 or later, and needs the 64 MB
campaign maps of 1.13.0; the 128 MB ones need the campaign maps of 1.10.0 or later, older ones give the wrong light; since 1.5.0 the programs read the packed animations, older ones cannot; the multiplayer maps of 1.8.0 and
the programs of 1.8.0 go together: either with an older one gives the wrong light and colours; maps with painted skies
([SKY.md](../render/SKY.md)) and the programs that draw them go together too: either with an older one gives a sky that is too bright or too dark) and the five
libraries (`port/xbox/lib`: `h3x_sound_dsp` from [h3x_sound_dsp.c](../tools/h3x_sound_dsp.c) with
`port/sdk/audio/xma_decoder.c`, `h3x_deflate` from [h3x_deflate.c](../tools/h3x_deflate.c) with the zlib
sources, `h3x_texels` from [h3x_texels.c](../tools/h3x_texels.c) with [stb](../tools/stb)'s headers, built with
`-ffp-contract=off`, `h3x_lod` from [h3x_lod.c](../tools/h3x_lod.c), built the same way, and `h3x_order` from [h3x_order.cpp](../tools/h3x_order.cpp) with two files of `port/data`, built
all as [h3x_cc.py](../tools/h3x_cc.py) does). The Windows package is made with Python 3.8 and numpy 1.24, the last ones for Windows 7, and carries the
Universal C Runtime of the Windows SDK, which Windows 7 has only with an update. It is a PyInstaller folder
(`--windowed --collect-all tkinterdnd2 --collect-data sv_ttk --hidden-import numpy --hidden-import PIL.Image`, with `port/` added as data).
`tkinterdnd2` (drag and drop) and `sv_ttk` (the dark theme) are optional.
