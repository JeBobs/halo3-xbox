#!/usr/bin/env python3
"""Packs an original-Xbox disc image of the console build: default.xbe and the game's
files, taken straight from the retail Halo 3 disc image (nothing of the game's data is
in the repository).

    xbox_disc.py --xbe build-xbox/xbe/default.xbe --retail <halo3.iso> --out halo3-xbox.iso
                 [--file maps/mainmenu.map ...] [--ini halo3.ini] [--extract-xiso PATH]
                 [--replace maps/mainmenu.map=local/h3x/mainmenu.map ...] [--without maps/shared.map ...]

Without --file it packs what the first goal needs: the main menu, the shared map,
Valhalla, the fonts and the menu's map pictures. --file takes wildcards
(maps/images/*). Run inside localhost/halo3-xbox-build (extract-xiso is nxdk's).
"""

import argparse
import fnmatch
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_mapinfo  # noqa: E402
import h3x_pictures  # noqa: E402
import iso_get  # noqa: E402

# default.xex: the game does not run it. Two of its resource sections are data the game needs at every map load
# ("00": the salt of the maps' checksums and the signatures' public key; "01": the network storage manifest), and
# the port reads them out of the file at run time (port/sdk/kernel/xex_crypt.c), on the console as on a PC. Without
# it no checksum can be computed, and the first one checked (the menu's string table) fails the whole load as an
# unreadable disc.
DEFAULT_FILES = [
    "default.xex",
    "maps/mainmenu.map",
    "maps/shared.map",
    "maps/riverworld.map",
    "maps/fonts/font_package.bin",
    "maps/images/*.blf",
    # what the menus list their maps from: one .mapinfo a map (without Valhalla's, Custom Games says there are
    # no maps), and the campaign's own file
    "maps/info/mainmenu.mapinfo",
    "maps/info/riverworld.mapinfo",
    "maps/info/halo3.campaign",
]


RETAIL_DIGEST_AT = 0x2FBC   # h3x_resources.py: "H3XD" and the retail map's digest
RETAIL_DIGEST_MAGIC = b"H3XD"


def keep_retail_digest(iso, index, disc_path, dest):
    """A converted map made before h3x_resources.py kept the retail map's digest: the digest put in its header here,
    from the retail map's own header on the disc, so that the console's games are not closed by the PC port's builds
    for a map digest that is not theirs (simulation_view.cpp)."""
    if not disc_path.lower().endswith(".map"):
        return
    with open(dest, "r+b") as o:
        header = bytearray(o.read(0x3000))
        if len(header) != 0x3000 or header[:4] != b"head" or header[RETAIL_DIGEST_AT:RETAIL_DIGEST_AT + 4] == RETAIL_DIGEST_MAGIC:
            return
        retail = index.get(disc_path.lower())
        if retail is None:
            print(f"          {disc_path}: no retail map of that name to take the digest from; its games will not "
                  "start with the PC port's builds")
            return
        iso.seek(retail[1])
        retail_header = iso.read(0x3000)
        if retail_header[:4] != b"head" or any(header[RETAIL_DIGEST_AT:0x2FFC]):
            print(f"          {disc_path}: the digest could not be kept (not a map header, or that place is in use)")
            return
        o.seek(RETAIL_DIGEST_AT)
        o.write(RETAIL_DIGEST_MAGIC + retail_header[0x330:0x36C])
        print(f"          {disc_path}: the retail map's digest kept for network games")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--xbe", required=True)
    parser.add_argument("--retail", required=True, help="the retail Halo 3 disc image")
    parser.add_argument("--out", required=True)
    parser.add_argument("--file", action="append", help="a path on the retail disc to copy (repeatable)")
    parser.add_argument("--replace", action="append", default=[], metavar="DISC_PATH=LOCAL_FILE",
                        help="put a local file on the disc under this path, in place of the retail one if there is one: "
                             "a map converted by h3x_resources.py, maps/mainmenu.map=local/h3x/mainmenu.map (repeatable)")
    parser.add_argument("--without", action="append", default=[], metavar="DISC_PATH",
                        help="leave these out of what is copied from the retail disc (wildcards; repeatable)")
    parser.add_argument("--ini", help="a halo3.ini to put beside the XBE")
    parser.add_argument("--setting", action="append", default=[], metavar="NAME=VALUE",
                        help="a console setting for this disc (halo3-xbox.txt beside the XBE; repeatable)")
    parser.add_argument("--staging", default=None, help="the folder the disc is assembled in")
    parser.add_argument("--extract-xiso", default="/opt/nxdk/tools/extract-xiso/build/extract-xiso")
    args = parser.parse_args()

    staging = args.staging or os.path.join(os.path.dirname(os.path.abspath(args.out)), "disc")
    if os.path.isdir(staging):
        shutil.rmtree(staging)
    os.makedirs(staging)
    shutil.copyfile(args.xbe, os.path.join(staging, "default.xbe"))
    if args.ini:
        shutil.copyfile(args.ini, os.path.join(staging, "halo3.ini"))
    if args.setting:
        for setting in args.setting:
            if "=" not in setting:
                sys.exit(f"--setting wants NAME=VALUE, not {setting}")
        with open(os.path.join(staging, "halo3-xbox.txt"), "w", newline="\n") as out:
            out.write("\n".join(args.setting) + "\n")

    wanted = args.file or DEFAULT_FILES
    replaced = {}
    for replacement in args.replace:
        disc_path, _, local = replacement.partition("=")
        if not local or not os.path.isfile(local):
            sys.exit(f"--replace wants DISC_PATH=LOCAL_FILE with a file that is there, not {replacement}")
        replaced[disc_path.replace("\\", "/").lower()] = (disc_path.replace("\\", "/"), local)
    without = [pattern.replace("\\", "/").lower() for pattern in args.without]
    with open(args.retail, "rb") as f:
        _, files = iso_get.entries(f)
        index = {path.lower(): (path, pos, length) for path, pos, length in files}
        total = 0
        hits = []
        for want in wanted:
            pattern = want.replace("\\", "/").lower()
            found = [index[k] for k in sorted(index) if fnmatch.fnmatchcase(k, pattern)]
            if not found and pattern not in replaced:
                sys.exit(f"not on the retail disc: {want}")
            # (a replaced file is not read from the retail disc at all; one left out is not copied)
            hits.extend(hit for hit in found if hit[0].lower() not in replaced
                        and not any(fnmatch.fnmatchcase(hit[0].lower(), pattern) for pattern in without))
        # (h3_testers.py) every map on the disc with its .mapinfo from the retail disc: the menus list a map only
        # by its info file (without it a converted map is on the disc but in no list)
        have = {hit[0].lower() for hit in hits} | set(replaced)
        for name in sorted(have):
            if name.startswith("maps/") and name.endswith(".map") and name.count("/") == 1:
                info = "maps/info/" + name[len("maps/"):-len(".map")] + ".mapinfo"
                if info not in have and info in index and not any(fnmatch.fnmatchcase(info, pattern) for pattern in without):
                    hits.append(index[info])
                    have.add(info)
                    print(f"          {index[info][0]}: the menus list {name} by it")
        for disc_path, local in replaced.values():
            dest = os.path.join(staging, *disc_path.split("/"))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            shutil.copyfile(local, dest)
            total += os.path.getsize(local)
            print(f"{os.path.getsize(local) / 2**20:8.1f} MB  {disc_path}  <- {local}")
            keep_retail_digest(f, index, disc_path, dest)
        for path, pos, length in hits:
            dest = os.path.join(staging, *path.split("/"))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            f.seek(pos)
            with open(dest, "wb") as o:
                left = length
                while left:
                    chunk = f.read(min(left, 8 << 20))
                    if not chunk:
                        sys.exit(f"{path}: the image ends early")
                    o.write(chunk)
                    left -= len(chunk)
            if path.lower().endswith(".blf"):
                # a menu's map picture, as the console's own texture; none without the library ($H3X_TEXELS_LIB)
                with open(dest, "rb") as o:
                    picture = h3x_pictures.convert(o.read())
                if picture:
                    with open(dest, "wb") as o:
                        o.write(picture)
                else:
                    print(f"          {path}: left out (H3X_TEXELS_LIB names no library)")
                    os.remove(dest)
            elif path.lower().endswith((".mapinfo", ".campaign")):
                with open(dest, "rb") as o:         # the menus' map list, in the console's byte order
                    info = h3x_mapinfo.convert(o.read())
                with open(dest, "wb") as o:
                    o.write(info)
            total += length
            if length >= 1 << 20:
                print(f"{length / 2**20:8.1f} MB  {path}")
    if os.path.exists(args.out):
        os.remove(args.out)
    subprocess.run([args.extract_xiso, "-c", staging, args.out], check=True, stdout=subprocess.DEVNULL)
    shutil.rmtree(staging)
    print(f"{os.path.getsize(args.out) / 2**20:.1f} MB disc: {args.out} ({total / 2**20:.1f} MB of game files)")


if __name__ == "__main__":
    main()
