#!/usr/bin/env python3
"""How a 128 MB console divides its memory for each map: the two lists in converter/recipes.py's SETTINGS[128].

    h3x_memory128.py <folder of converted maps> <folder of sound banks>

HALO3_XBOX_TAG_MEMORY_MAPS (a campaign level's tags and the pages only the processor reads, paged from the hard disk)
and HALO3_XBOX_SOUND_MEMORY_MAPS (the part of a map's sound bank that stays in memory), KB. What the map's graphics
leave free goes to them, so that little is read from the disk in play. Make the lists again when a recipe changes a
map's size: a size too large stops the map ("THIS MAP DOES NOT FIT IN MEMORY YET").

The sums are the console's log's ("pool:" and "page cache split:" lines), the same in the emulator at 128 MB.
"""
import os
import sys
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(os.path.dirname(HERE), "converter")]
import h3x_verify  # noqa: E402
import recipes  # noqa: E402

# a campaign level: the graphics pages' memory, the tags' and the sounds' together, less the page cache's tables and
# small blocks (1,344), and 512 to spare: what the last zone set's objects still hold, and holes
CAMPAIGN = 65344 - 1344 - 512
CAMPAIGN_SOUND = 4096       # the least of a level's bank (54 to 113 MB: one area's sounds)
BLOCKS = 2048               # of the tag memory: the game's own blocks that are paged (nx_pager.c)
# a multiplayer map: its tags (not paged), all its resources and the sounds together, less 192 of small blocks and
# 1,536 for the page cache's tables (1,412 left was enough, 684 was not)
MULTIPLAYER = 65408 - 192 - 1536
STEP = 64                   # the sounds' blocks and the pager's grain


def measure(path):
    """(tags, graphics, processor's pages) in KB: the largest zone set, with every cutscene's resources on top."""
    reader = h3x_verify.Reader(path, os.path.dirname(path))
    resources, segments, sizes = reader.resources(), reader.segments(), {}

    def pages(indices):
        found = set()
        for index in indices:
            if index < len(resources):
                salt, _, _, segment, _ = resources[index]
                if salt != -1 and 0 <= segment < len(segments) and segments[segment][0] >= 0:
                    found.add(segments[segment][0])
        return found

    def kb(found, graphics):
        total = 0
        for page in found:
            if page not in sizes:
                record = reader.page(page)
                sizes[page] = (record["size"] + 0xFFF) & ~0xFFF, not record["flags"] & 0x80
            total += sizes[page][0] if sizes[page][1] == graphics else 0
        return total // 1024

    always = set()
    for field in (0x70, 0xD0):      # (the global zone; the cinematic zones)
        for manifest in reader.r.manifests(field):
            always |= pages(manifest["required"])
    sets = [pages(manifest["required"]) | always for manifest in reader.r.manifests(0xDC)]
    return len(reader.t) // 1024, max(kb(s, True) for s in sets), max(kb(s, False) for s in sets)


def up(kb):
    return -(-kb // STEP) * STEP


def divide(campaign, tags, graphics, processor, bank):
    """(tag memory or None, sound memory), KB; ValueError when the map cannot fit."""
    if campaign:
        room = CAMPAIGN - graphics
        sound = min(up(bank), max(CAMPAIGN_SOUND, room - up(tags + processor + BLOCKS))) // STEP * STEP
        memory = min((room - sound) // STEP * STEP, up(tags + processor + BLOCKS), 48 * 1024)
        if memory < 12288:
            raise ValueError(f"{memory} KB left for the tags")
        return memory, sound
    room = MULTIPLAYER - up(tags) - graphics - processor
    if room < 0:
        raise ValueError(f"{-room} KB over")
    return None, min(up(bank), room // STEP * STEP)


def main(maps, banks):
    campaign = [name for name, _ in recipes.CAMPAIGN]
    names = [n for n in ["mainmenu"] + [name for name, _ in recipes.MULTIPLAYER] + campaign
             if os.path.exists(os.path.join(maps, n + ".map"))]
    tag_list, sound_list = [], []
    with ProcessPoolExecutor(5) as pool:
        for name, (tags, graphics, processor) in zip(names, pool.map(measure, [os.path.join(maps, n + ".map") for n in names])):
            bank = -(-os.path.getsize(os.path.join(banks, name + ".h3s")) // 1024)
            memory, sound = divide(name in campaign, tags, graphics, processor, bank)
            print(f"{name:14s} tags {tags:6d}  graphics {graphics:6d}  processor {processor:6d}  bank {bank:6d}:  "
                  f"tag memory {memory or '-':>6}  sounds {sound:6d}", flush=True)
            if memory:
                tag_list.append(f"{name}={memory}")
            if sound and not (name in campaign and sound == CAMPAIGN_SOUND):
                sound_list.append(f"{name}={sound}")
    for name, values in (("TAG", tag_list), ("SOUND", sound_list)):
        text = " ".join(values)
        print(f"HALO3_XBOX_{name}_MEMORY_MAPS={text}\n({len(text)} characters of the 239 a setting may have)")
        assert len(text) < 240
    print(f"HALO3_XBOX_SOUND_MEMORY_KB={CAMPAIGN_SOUND}")


if __name__ == "__main__":
    # (what the emulator showed: Snowbound with 8,128 KB of sounds did not load, Last Resort with 6,912 did)
    assert divide(False, 19008, 24716, 12680, 18411)[1] < 8128
    assert 6656 <= divide(False, 18240, 31316, 7336, 17060)[1] <= 6912
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(*sys.argv[1:])
