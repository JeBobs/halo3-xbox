#!/usr/bin/env python3
"""The original Xbox's sound bank for one map: the map's sounds, transcoded to the console's ADPCM.

    h3x_sound.py <retail.map> <out.h3s> [--maps-dir DIR] [--report FILE] [--list] [--music-permutations N]
                 [--chatter all|families|none] [--chatter-rate HZ] [--no-streamed]

The console plays no XMA (decoding it took a quarter of the processor), and the converted maps carry no sound data
(h3x_resources.py --sound none). This tool picks the map's sounds (RULES below) out of the retail map, decodes their
XMA with the port's own decoder (port/sdk/audio/xma_decoder.c, built here for the host as h3x_sound_dsp.so with
h3x_sound_dsp.c), resamples them and writes them as 4-bit IMA ADPCM into maps\\<map>.h3s, which the console reads
beside the map (port/xbox/src/xbox_sound.c). The map itself is not touched: the game's sound system still runs on the
map's own sound tags, and the console's sound cache hands a voice a small token naming the bank's data instead of
reading the map (port/xbox/override/tu/blamlibxbox/xbox_sound_cache.cpp, port/sdk/audio/xaudio_engine.cpp).

RESIDENT sounds, in two sets, all mono. FULL (consoles with 128 MB, which keep it in the game's own sound cache block,
about 0.9 MB that held only tokens: FULL_ROOM): footsteps, gunfire (two permutations), melee, reloads, explosions,
plasma impacts, the shield's, pickups, the multiplayer beeps, then -- while the set still fits FULL_ROOM -- the
weapons' detonations (rocket, brute shot, laser...), bullet and grenade impacts on surfaces, scope zooms, weapon
switches, dry fire, the vehicles' detonations; 22050 Hz (16000 or 11025 for the later ones), each cut to its first
0.25 to 1.2 s (those that do not fit are streamed). A 64 MB console plays the full set too, and reads its sounds from the
disc like the streamed ones. SMALL (a 64 MB console without memory for that): footsteps, gunfire and the menu's clicks
only, one permutation each (every permutation of the tag plays it), 11025 Hz, gunfire cut to its first
0.25 s (a weapon's second fire sound left out, a fire loop's body cut to 0.4 s and blended to repeat seamlessly).

STREAMED sounds, never held whole: the console reads each from the disc as it plays through a ring (full set only,
but for the main menu's music, which the small set streams too). Music (the main menu's and the campaign's, stereo
MUSIC_PERMUTATIONS of each tag), mission and cinematic dialogue, the multiplayer announcer (English: the other
languages' tags play it), the AI's combat dialogue (16000 Hz at most, one permutation; with
--chatter families each family of voices -- marine1 to marine6 -- speaks with its first voice that has the line),
ambience (stereo where it is, two permutations), vehicle engines (two), looping objects (one), and -- "prompt",
dropped when no ring is free at once -- the weapons' actions (a grenade's throw, the laser's charge) and the extras the full set had no room for, the units' and vehicles' animations (getting in
and out, hatches), doors, overheating, and every sound no rule names (one). The streamed sounds are at 22050 Hz
(music, dialogue, ambience) or 16000 at most, and at 16000 or 11025 where they have little treble
(STREAM_RATES). A permutation left out plays a kept one, chunk by chunk in proportion.

Layout (little-endian), version 2:
  header   'H3SB', 2, resident stream count, full key count, small key count, offsets of the resident streams, the
           full keys, the small keys; the resident data of the small set (offset, bytes), of the full set (offset,
           bytes); then the streamed streams (count, how many are core: the rest are the combat dialogue's, offset),
           the full set's core keys (count, offset), its combat dialogue keys (count, offset), the small set's streamed
           keys (count, offset): 84 bytes
  stream   data offset (in the file), data bytes, samples, rate, channels, flags (1 streamed, 2 small, 4 full; bits 4-5
           a streamed stream's priority for a ring, 1 ambience to 3 music and dialogue; 0x40 prompt: a claim on a
           ring that is not met at once fails, xbox_sound.c CLAIM_PROMPT_MS; 0x80: the next stream, its data right
           after this one's, is the same line over the radio, for the console to play when that is most of what is
           heard of it; a line heard over the radio alone is kept as the radio leaves it): 16 bytes. Stream indices of
           the keys: the resident ones, then the streamed ones (resident count + i)
  key      the game's sound chunk it stands for (the chunk's file_offset, or 0xffffffff for any chunk of the tag;
           the sound tag's index), the stream, the stream's sample where the chunk begins, how many of its samples
           the chunk plays, the chunk's own first sample (PlayBegin) and its sound's sample rate: 20 bytes, each list
           sorted by (tag, chunk offset)
  data     64-frame ADPCM blocks (h3x_sound_dsp.c), each stream on 4-byte boundaries: the small set's, the full set's,
           the streamed core, the streamed combat dialogue
"""

import argparse
import array
import bisect
import ctypes
import fnmatch
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import h3x_cc  # noqa: E402
from h3x_map import MapError, MapFile  # noqa: E402
import h3x_resources  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
RATES = {0: 22050, 1: 44100, 2: 32000}   # sound_sample_rate_samples_per_second (sound_definitions.cpp)
STREAMED, SMALL, FULL = 1, 2, 4
PRIORITY_SHIFT = 4
WHOLE_BLOCKS_FROM = 3300   # (samples: 0.15 s) a stream this long is a whole number of 64-sample blocks
OVER_RADIO = 0x80   # (a streamed stream's flag: the next stream is the same line as it sounds over the radio)
PROMPT = 0x40   # (a streamed stream's flag: worth playing only on time, so a claim that gets no ring at once fails)

# Halo 3's sound classes (tu/blamlibxbox/sound_classes.cpp)
C_IMPACT, C_DETONATION, C_FIRE, C_READY, C_RELOAD, C_EMPTY, C_MELEE = 0, 1, 4, 5, 6, 7, 11
C_WEAPON_CHARGE, C_WEAPON_OVERHEAT, C_WEAPON_IDLE, C_WEAPON_ANIMATION = 8, 9, 10, 12
C_UNIT_DIALOG, C_UNIT_ANIMATION, C_VEHICLE_ENGINE, C_VEHICLE_ANIMATION, C_VEHICLE_ENGINE_LOD = 19, 20, 23, 24, 25
C_DEVICE_DOOR, C_HUGE_ASS, C_NO_PAD = 26, 36, 42
C_DEVICE_MACHINERY, C_DEVICE_STATIONARY, C_MUSIC = 28, 29, 32
C_AMBIENT_NATURE, C_AMBIENT_MACHINERY, C_AMBIENT_STATIONARY, C_OBJECT_LOOPING, C_CINEMATIC_MUSIC = 33, 34, 35, 37, 38
C_AMBIENT_FLOCK, C_MISSION_UNUSED0, C_CORTANA_MISSION, C_CORTANA_GRAVEMIND = 41, 44, 45, 46
C_MISSION_DIALOG, C_CINEMATIC_DIALOG, C_CINEMATIC_FOLEY, C_GAME_EVENT, C_UI = 47, 48, 49, 50, 51

# What is kept: (tag name glob, sound class(es) or None, kind). The first rule a tag matches decides; kind None leaves
# it out. LIMITS says how much of each kind each set keeps.
#   footstep   one footstep for every surface: every footstep tag of every character plays FOOTSTEP's
#   fire       the hand weapons' gunfire (weapon_fire; not the casings, the spartan laser's charge, the turret's spin;
#              the vehicles' guns are streamed as "late")
#   melee, reload, effect   the full set only
#   ui         the menus' sounds: full = mono, as they are; small = only SMALL_UI
#   impact, detonation, zoom, ready, empty, detonation_other   the full set only, while it fits FULL_ROOM
#              (EXTRA_ORDER, extra_rank); those that do not fit are streamed as "late" (but the impacts: the game drops
#              them, hence first)
#   music, dialog, announcer, chatter, ambience, vehicle, loop, late, minor   streamed (STREAMED_KINDS)
# A tag whose name has "_left\" or "_right\" where another tag has none (the SMG's dual-wield fire loops) plays that
# tag's streams. Where every permutation of a tag plays one stream, the tag has one key for any of its chunks.
# Everything no rule names -- the far gunfire and detonations, casings, particle and physics impacts, vehicle
# collisions, flybys -- is "minor": it plays when a ring is free at once and takes none from another sound. (Left out
# until a console of 64 MB read every sound as it plays: 284 of Sierra 117's tags were silent.)
RULES = [
    ("sound\\music\\*", None, "music"),
    ("sound\\characters\\footsteps\\*", None, "footstep"),
    ("sound\\weapons\\*eject*", None, "minor"),
    ("sound\\weapons\\*charging*", None, "late"),                        # (the spartan laser's charge)
    ("sound\\weapons\\chain_gun\\chain_spin\\*", None, "loop"),
    ("sound\\weapons\\energy_sword\\sword_on_sword", None, "minor"),
    ("sound\\weapons\\flag\\*", None, "minor"),
    ("sound\\weapons\\ball\\*", None, "minor"),
    ("sound\\weapons\\*lunge*", None, "minor"),
    ("sound\\weapons\\*shwoosh*", None, "minor"),
    ("sound\\weapons\\*_dual_*", C_FIRE, "late"),
    ("sound\\weapons\\*_dual_*", None, "late"),          # (dual wielding's ready, reload and poses: streamed)
    ("sound\\weapons\\*", C_FIRE, "fire"),                                # weapon_fire
    ("sound\\weapons\\*melee*", C_MELEE, "melee"),                        # weapon_melee
    ("sound\\weapons\\*reload*", C_RELOAD, "reload"),                     # weapon_reload
    ("sound\\weapons\\frag_grenade\\frag_expl", None, "effect"),
    ("sound\\weapons\\plasma_grenade\\plasma_expl_h3", None, "effect"),
    ("sound\\visual_fx\\h3_dist_explosion", None, "minor"),              # (the far one: the near ones play too)
    ("sound\\game_sfx\\multiplayer\\comm*", None, None),
    ("sound\\visual_fx\\h3_*explosion*", None, "effect"),
    ("sound\\visual_fx\\human_explosion_small", None, "effect"),
    ("sound\\weapons\\impacts_riccs\\plasma_impacts_h3*", None, "effect"),
    ("sound\\game_sfx\\ui\\shield_hit", None, "effect"),
    ("sound\\game_sfx\\ui\\shield_charge\\*", None, "effect"),
    ("sound\\weapons\\equipment\\equipment_pickup", None, "effect"),
    ("sound\\game_sfx\\multiplayer\\*", None, "effect"),
    ("sound\\game_sfx\\ui\\*", C_UI, "ui"),
    # streamed
    # (the in-game sounds filed with the menus': the shield's low and depleted alarms, the grenade switch's click, the
    # death gurgle, the binoculars, the teleporter's hum; a level's full set had none of them)
    ("sound\\game_sfx\\ui\\*", None, "late"),
    ("sound\\dialog\\multiplayer*", C_GAME_EVENT, "announcer"),
    # (a level's own lines -- Johnson's on Sierra 117 -- are the story whatever their class: unit_dialog for some)
    ("sound\\dialog\\*\\mission\\*", None, "dialog"),
    # (the radio squelch around a radioed line: the humans' radio_static is cinematic dialogue, the Covenant's
    # covy_radio game_event; both are the story's -- night camp 04)
    ("sound\\dsp_effects\\*", None, "dialog"),
    ("*", (C_MISSION_DIALOG, C_CINEMATIC_DIALOG, C_CORTANA_MISSION, C_CORTANA_GRAVEMIND, C_MISSION_UNUSED0,
           C_CINEMATIC_FOLEY), "dialog"),
    ("*", (C_CINEMATIC_MUSIC, C_MUSIC), "music"),
    ("*", C_UNIT_DIALOG, "chatter"),
    ("*", (C_AMBIENT_NATURE, C_AMBIENT_MACHINERY, C_AMBIENT_STATIONARY, C_AMBIENT_FLOCK, C_DEVICE_MACHINERY,
           C_DEVICE_STATIONARY), "ambience"),
    ("*", (C_VEHICLE_ENGINE, C_VEHICLE_ENGINE_LOD), "vehicle"),
    ("*", C_OBJECT_LOOPING, "loop"),
    ("*", C_WEAPON_ANIMATION, "late"),        # (a grenade's throw, the rocket launcher's and the shotgun's actions)
    # (the gunfire, reloads and melee of all but the hand weapons -- the vehicles' guns (Ghost, Banshee, Wraith,
    # Scorpion, Hornet, Chopper, the Phantom's and the Shade's turrets), the sentinels' beam, boarding a vehicle -- and
    # the weapon_reload class's other sounds: picking up ammunition and grenades, arming the equipment)
    ("*", (C_FIRE, C_RELOAD, C_MELEE), "late"),
    ("sound\\weapons\\*\\tracking_lock*", None, "late"),   # (the rocket launcher's lock-on tones)
    ("*", (C_UNIT_ANIMATION, C_VEHICLE_ANIMATION, C_DEVICE_DOOR, C_WEAPON_IDLE, C_WEAPON_OVERHEAT, C_WEAPON_CHARGE,
           C_NO_PAD, C_HUGE_ASS), "minor"),   # (getting in and out of vehicles, hatches, doors, overheating...)
    # resident while they fit
    ("*", C_DETONATION, "detonation"),
    ("sound\\weapons\\*zoom*", C_GAME_EVENT, "zoom"),
    ("*", C_READY, "ready"),
    ("*", C_EMPTY, "empty"),
    ("*", C_IMPACT, "impact"),
    ("sound\\dsp_effects\\*", None, None),    # (--radio-squelch off)
    ("*", None, "minor"),
]
FOOTSTEP = ["sound\\characters\\footsteps\\chief\\concrete_h3\\walk", "sound\\characters\\footsteps\\chief\\dirt\\walk",
            "sound\\characters\\footsteps\\chief\\*\\walk", "sound\\characters\\footsteps\\*"]
SMALL_UI = {"sound\\game_sfx\\ui\\button_based_ui_sounds\\cursor_vertical",
            "sound\\game_sfx\\ui\\button_based_ui_sounds\\cursor_horzontal",
            "sound\\game_sfx\\ui\\button_based_ui_sounds\\a_button",
            "sound\\game_sfx\\ui\\button_based_ui_sounds\\b_button", "sound\\game_sfx\\ui\\back1"}
SMALL_RATE, MUSIC_RATE = 11025, 22050
# A streamed sound's rate is its kind's or a lower one of these, never a higher: the lowest that loses nothing to speak
# of, by the loudest 50 ms of what is over the rate's reach against the loudest 50 ms of the sound, in dB. A console of
# 64 MB reads every sound as it plays, and a stereo ambience at 11025 Hz takes 2.6 times fewer reads than at 22050; in a
# fight ambience and loops were three reads of four, so those may lose more, and the music and the story's lines next to
# nothing. (The resident sounds keep their kind's: each is one read at any.)
STREAM_RATES = (11025, 16000)
RATE_LOSS = {"ambience": -15, "loop": -15, "music": -35, "dialog": -35, "announcer": -35}
RATE_LOSS_OTHERS = -25
LIMITS = {  # kind: (full permutations, full seconds, full rate, small permutations, small seconds); a sound named
    # ...\loop (a looping sound's body: the SMG's fire) is never cut in the full set, and cut to SMALL_LOOP in the
    # small one. The full set is sized for FULL_ROOM.
    "footstep": (1, 0.5, 22050, 1, 0.3), "fire": (2, 0.6, 22050, 1, 0.25), "ui": (99, 0.8, 22050, 1, 0.25),
    "melee": (1, 0.5, 16000, 0, 0), "reload": (1, 1.2, 16000, 0, 0), "effect": (1, 1.0, 22050, 0, 0),
    # (the extras, while the full set fits: bullet and grenade impacts on surfaces (short noisy transients: 11025 Hz;
    # first, as the game drops an impact whose data is not at hand, so they cannot be streamed), the weapons'
    # detonations (the rocket's, the brute shot's, the laser's...), scope zooms, weapon switches, dry fire, then the
    # vehicles' and the scenery's detonations)
    "detonation": (1, 0.8, 16000, 0, 0), "impact": (1, 0.25, SMALL_RATE, 0, 0), "zoom": (1, 0.4, 16000, 0, 0),
    "ready": (1, 0.5, 16000, 0, 0), "empty": (1, 0.3, 16000, 0, 0), "detonation_other": (1, 0.8, 16000, 0, 0),
}
EXTRA_ORDER = ["impact", "detonation", "zoom", "ready", "empty", "detonation_other"]   # what a player misses first, first


def extra_rank(sound):
    """Within an extra kind, what a player hears most first: the weapons' own (bullets on stone, metal, dirt...), then
    the rest (snow particles, a phantom's bolt, a sentinel's laser, equipment), then those in water (most maps have
    little or none); the map's order within each."""
    name = sound.name
    return (2 if "_water" in name else 0 if name.startswith("sound\\weapons\\") and "\\equipment\\" not in name else 1,
            sound.index)
# streamed kinds: (permutations, highest rate, channels (0: as the sound has, mono or stereo), priority for a ring, flags)
STREAMED_KINDS = {
    "music": (2, MUSIC_RATE, 0, 3, 0), "dialog": (99, 22050, 1, 3, 0), "announcer": (99, 22050, 1, 3, 0),
    "chatter": (1, 16000, 1, 2, 0), "vehicle": (2, 16000, 1, 2, 0), "ambience": (2, 22050, 0, 1, 0),
    "loop": (1, 16000, 1, 1, 0),
    "late": (1, 16000, 1, 2, PROMPT),    # (the extras the full set had no room for, the weapons' actions)
    "minor": (1, 16000, 1, 1, PROMPT),   # (the units' and vehicles' animations, doors, overheating...)
}
STREAMED_ORDER = ["music", "dialog", "announcer", "vehicle", "late", "ambience", "loop", "minor", "chatter"]
SMALL_LOOP = 0.4   # seconds of a loop's body in the small set (it repeats sooner)
SMALL_LEFT_OUT = ["*chargefire", "*fire_animation", "*flak_just_burst*"]   # a weapon's second fire sound: small set none
# where a 128 MB console keeps the full set: the game's sound cache block (1 MB) less its tokens' 96 KB
# (port/xbox/src/xbox_sound.c); a full set larger than this plays the small one there
FULL_ROOM = 1024 * 1024 - 96 * 1024
EXTRA_MARGIN = 4 * 1024   # (the extras stop this far under FULL_ROOM)
ANY_CHUNK = 0xFFFFFFFF   # a key for any chunk of its tag
FADE = 0.03   # seconds of fade-out where a sound is cut
ANNOUNCER_LANGUAGE = "en"


def dsp():
    """h3x_sound_dsp.so, built (again when a source is newer) with the host's C compiler; or the library
    $H3X_SOUND_LIB names, built beforehand (the converter's packages: h3x_sound_dsp.dll on Windows)."""
    sources = [os.path.join(HERE, "h3x_sound_dsp.c"),
               os.path.join(HERE, "..", "..", "sdk", "audio", "xma_decoder.c")]
    out = os.environ.get("H3X_SOUND_LIB") or os.path.join(os.environ.get("H3X_SOUND_BUILD", HERE), "h3x_sound_dsp.so")
    if not os.environ.get("H3X_SOUND_LIB"):
        h3x_cc.build(out, sources, ["-DPORT_MS_ABI=", "-I", os.path.dirname(sources[1])])
    lib = ctypes.CDLL(out)
    lib.h3s_decode.restype = ctypes.c_long
    lib.h3s_decode.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_uint), ctypes.c_uint, ctypes.c_uint,
                               ctypes.c_uint, ctypes.POINTER(ctypes.c_float), ctypes.c_ulong]
    lib.h3s_decode_folded.restype = ctypes.c_long
    lib.h3s_decode_folded.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_uint), ctypes.c_uint, ctypes.c_uint,
                                      ctypes.c_uint, ctypes.POINTER(ctypes.c_float), ctypes.c_ulong]
    lib.h3s_frame_count.restype = ctypes.c_long
    lib.h3s_frame_count.argtypes = [ctypes.c_char_p, ctypes.c_uint]
    lib.h3s_resample.restype = ctypes.c_long
    lib.h3s_resample.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_long, ctypes.c_double, ctypes.c_double,
                                 ctypes.POINTER(ctypes.c_float), ctypes.c_long]
    lib.h3s_treble.restype = ctypes.c_double
    lib.h3s_treble.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_long, ctypes.c_double, ctypes.c_double]
    lib.h3s_radio.restype = None
    lib.h3s_radio.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_long]
    lib.h3s_adpcm.restype = ctypes.c_long
    lib.h3s_adpcm.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_long, ctypes.c_uint, ctypes.c_long,
                              ctypes.c_char_p]
    return lib


class Sound:
    """A snd! tag through the sound gestalt (include/sound/sound_cache_file_gestalt.h)."""

    def __init__(self, m, gestalt, index):
        o = m.at(m.tag_addresses[index], 0x1C)
        self.index, self.name = index, m.tag_names.get(index, f"tag {index}")
        _, self.sound_class, pitch_range_count, codec, pitch_range_index = struct.unpack_from(">Hbbhh", m.tags, o)
        self.resource = m.u32(o + 0x18) & 0xFFFF
        rate, self.encoding, self.compression = struct.unpack_from(">bBB", m.tags, gestalt["codecs"].offset(codec))
        self.rate = RATES.get(rate, 0)
        # (quad and 5.1 sounds -- a level's surround bed, Cortana's visions, a cinematic's foley -- are two or three
        # stereo XMA streams; they are folded to stereo as they are decoded: Bank.decode, h3s_decode_folded)
        self.channels = {0: 1, 1: 2, 2: 2, 3: 2}.get(self.encoding, 0)
        self.xma_streams = {0: 1, 1: 1, 2: 2, 3: 3}.get(self.encoding, 0)
        self.permutations = []   # [(samples, [(file_offset, size, flags, first_sample, last_sample), ...])]
        for p in range(pitch_range_count):
            info = m.u32(gestalt["pitch_ranges"].offset(pitch_range_index + p) + 8)
            first, count = info & 0xFFFFF, (info >> 20) & 63
            for k in range(count):
                q = gestalt["permutations"].offset(first + k)
                samples, first_chunk, chunk_count = struct.unpack_from(">IiH", m.tags, q + 4)
                chunks = []
                for c in range(chunk_count):
                    co = gestalt["chunks"].offset(first_chunk + c)
                    file_offset, flags_size, _, first_sample, last_sample = struct.unpack_from(">iIiII", m.tags, co)
                    chunks.append((file_offset, flags_size & 0x3FFFFFF, flags_size >> 26, first_sample, last_sample))
                self.permutations.append((samples, chunks))

    def data(self, m, sources, starts):
        """The sound's resource bytes: its parts placed by their size records' spans."""
        record = m.resource(self.resource)
        out = bytearray()
        if not record["valid"] or record["segment"] < 0:
            return b""
        for tier, (page, offset, size_record) in enumerate(m.segment(record["segment"])):
            if page < 0:
                continue
            raw = sources.read_page(page)
            if size_record >= 0:
                total, spans = m.size_record(size_record)
            else:
                ordered = starts[page]
                spans = [(0, ordered[ordered.index(offset) + 1] - offset)]
            at = offset
            for start, length in spans:
                if len(out) < start + length:
                    out.extend(bytes(start + length - len(out)))
                out[start:start + length] = raw[at:at + length]
                at += length
        return bytes(out)


RADIO_SQUELCH = True    # (--radio-squelch off: the multiplayer maps' banks leave the dsp_effects rule out, as they were made)


def rule_for(sound):
    for pattern, sound_class, kind in RULES:
        if not RADIO_SQUELCH and pattern == "sound\\dsp_effects\\*":
            continue
        classes = sound_class if isinstance(sound_class, tuple) else (sound_class,)
        if fnmatch.fnmatchcase(sound.name, pattern) and (sound_class is None or sound.sound_class in classes):
            if kind in LIMITS and kind not in ("footstep", "fire", "ui", "melee", "reload", "effect"):
                # (an extra that loops -- a missile's flight, a tripmine's wind-up -- cut short would repeat with a
                # gap: streamed as a looping object instead; a detonation that is not a weapon's comes last)
                if sound.name.endswith("\\loop"):
                    return "loop"
                if kind == "detonation" and not sound.name.startswith("sound\\weapons\\"):
                    return "detonation_other"
            return kind
    return None


def play_range(chunk, frames):
    """The samples a chunk plays in its own timeline: [PlayBegin, PlayEnd) (sound_xaudio_xenon_packet_controller_default.cpp:
    first_sample when flag 3, last_sample when flag 4, else the whole of its frames)."""
    _, _, flags, first_sample, last_sample = chunk
    begin = first_sample if flags & 8 else 0
    end = last_sample if flags & 16 else frames * 512
    return begin, min(end, frames * 512)


def radio_lines(m):
    """The lines the game sends over its radio: {sound tag's index: {"radio"} heard over it alone, {"radio", "place"} from
    their speaker's place too (or both ways in different scenes)}. An effect (sfx+) goes there when its channel is 1, and
    keeps its place with its flag 0; the mission's lines (mdlg) and the cinematics' (cine) name theirs."""
    ways, lines = {}, {}
    for t, group in m.tag_groups.items():
        if group == "sfx+":
            effects = m.block(m.at(m.tag_addresses[t]), 0x4C)
            for i in range(effects.count):
                name, flags, channel = struct.unpack_from(">I12xII", m.tags, effects.offset(i))
                ways.setdefault(name, {"radio", "place"} if channel == 1 and flags & 1 else
                                {"radio"} if channel == 1 else {"place"})
    for t, group in m.tag_groups.items():
        if group == "mdlg":
            block = m.block(m.at(m.tag_addresses[t]), 0x14)
            for i in range(block.count):
                o = block.offset(i)
                variants = m.block(o + 4, 0x18)
                for j in range(variants.count):
                    v = variants.offset(j)
                    lines.setdefault(m.u32(v + 16) & 0xFFFF, set()).update(
                        ways.get(m.u32(v + 20) or m.u32(o + 16), {"place"}))
    ends = sorted(m.at(a) for a in m.tag_addresses.values()) + [len(m.tags)]
    for t, group in m.tag_groups.items():
        if group == "cine":
            # (ponytail: a line's record is found by its sound reference and the effect 28 bytes on, not by the tag's layout)
            at = m.at(m.tag_addresses[t])
            end = ends[bisect.bisect_right(ends, at)]
            o = m.tags.find(b"snd!", at, end)
            while o >= 0 and o + 32 <= end:
                if m.u32(o + 28) in ways:
                    lines.setdefault(m.u32(o + 12) & 0xFFFF, set()).update(ways[m.u32(o + 28)])
                o = m.tags.find(b"snd!", o + 4, end)
    return {sound: way for sound, way in lines.items() if "radio" in way}


class Bank:
    def __init__(self, lib):
        self.lib, self.streams = lib, []
        # key lists: the resident sets' ("full", "small") and the streamed sound's ("core", "chatter", "streamed_small")
        self.keys = {"full": [], "small": [], "core": [], "chatter": [], "streamed_small": []}

    def decode(self, sound, data, permutation):
        """A permutation as planar float lists, the chunks' played parts one after another, and where each chunk's
        part begins in it: ([channel samples], [(chunk, begin, played)])."""
        _, chunks = permutation
        blob = b"".join(data[c[0]:c[0] + c[1]] for c in chunks)
        if any(c[0] + c[1] > len(data) for c in chunks) or not blob:
            return None
        sizes = (ctypes.c_uint * len(chunks))(*[c[1] for c in chunks])
        frames = [self.lib.h3s_frame_count(data[c[0]:c[0] + c[1]], c[1]) for c in chunks]
        capacity = sum(frames) * 512 + 512
        out = array.array("f", bytes(4 * capacity * sound.channels))
        if sound.xma_streams > 1:
            got = self.lib.h3s_decode_folded(blob, sizes, len(chunks), sound.rate, sound.xma_streams,
                                             (ctypes.c_float * len(out)).from_buffer(out), capacity)
        else:
            got = self.lib.h3s_decode(blob, sizes, len(chunks), sound.rate, sound.channels,
                                      (ctypes.c_float * len(out)).from_buffer(out), capacity)
        if got <= 0:
            return None
        played, timeline, layout = [array.array("f") for _ in range(sound.channels)], 0, []
        for chunk, count in zip(chunks, frames):
            begin, end = play_range(chunk, count)
            layout.append((chunk, begin, len(played[0])))
            for c in range(sound.channels):
                base = c * capacity
                played[c].extend(out[base + timeline + begin:base + min(timeline + end, got)])
            timeline += count * 512
        return played, layout

    def rate_for(self, pcm, rate_in, highest, kind):
        """The rate a sound needs (STREAM_RATES). (One too short for whole blocks at a lower rate stays: it is one read
        at any.)"""
        loss = 10 ** (RATE_LOSS.get(kind, RATE_LOSS_OTHERS) / 10)
        count = len(pcm[0])
        for rate in STREAM_RATES:
            if rate < highest and count * rate / rate_in >= WHOLE_BLOCKS_FROM and all(
                    self.lib.h3s_treble((ctypes.c_float * count).from_buffer(ch), count, float(rate_in), rate * 0.475) < loss
                    for ch in pcm):
                return rate
        return highest

    def radio(self, pcm, rate):
        """A line as the game's radio leaves it, as long as it was."""
        out = []
        for ch in pcm:
            up = array.array("f", bytes(4 * (int(len(ch) * 48000 / rate) + 1)))
            floats = (ctypes.c_float * len(up)).from_buffer(up)
            n = self.lib.h3s_resample((ctypes.c_float * len(ch)).from_buffer(ch), len(ch), float(rate), 48000.0, floats, len(up))
            self.lib.h3s_radio(floats, n)
            down = array.array("f", bytes(4 * len(ch)))
            self.lib.h3s_resample(floats, n, 48000.0, float(rate), (ctypes.c_float * len(down)).from_buffer(down), len(down))
            out.append(down)
        return out

    def add_stream(self, pcm, rate_in, rate, channels, seconds, flags, label, loop=False, own_rate=True):
        """Resamples (and downmixes or cuts) a permutation's samples (arrays of floats, one a channel) into a new
        stream, at `rate` or a lower one that does for it (rate_for); returns its index and the ratio of its samples to
        the source's. A cut sound fades out; a cut loop instead blends what followed the cut into its start, so that it repeats without a seam."""
        if channels == 1 and len(pcm) == 2:
            left, right = pcm
            mono = array.array("f", left)
            for i in range(len(mono)):
                mono[i] = (mono[i] + right[i]) * 0.5
            pcm = [mono]
        if seconds:
            limit = int(seconds * rate_in)
            fade = int(FADE * rate_in)
            if loop and len(pcm[0]) > limit + fade:
                for ch in pcm:
                    for i in range(fade):
                        w = (i + 1) / fade
                        ch[i] = ch[i] * w + ch[limit + i] * (1.0 - w)
                pcm = [ch[:limit] for ch in pcm]
            elif len(pcm[0]) > limit:
                pcm = [ch[:limit] for ch in pcm]
                for ch in pcm:
                    for i in range(fade):
                        ch[limit - fade + i] *= 1.0 - (i + 1) / fade
        if flags & STREAMED and own_rate:
            rate = self.rate_for(pcm, rate_in, rate, label.split(" ", 1)[0])
        count = len(pcm[0])
        capacity = int(count * rate / rate_in) + 2
        ratio = rate / rate_in
        if capacity >= WHOLE_BLOCKS_FROM:
            # the sound chip plays and repeats whole blocks: the length is brought to them (by at most 32 samples, under
            # 1% of the pitch), or a loop would have a gap of up to 3 ms in every turn
            capacity = int(count * ratio / 64 + 0.5) * 64
            ratio = capacity / count
        planar = array.array("f", bytes(4 * capacity * len(pcm)))
        frames = 0
        for c, ch in enumerate(pcm):
            dst = (ctypes.c_float * capacity).from_buffer(planar, 4 * c * capacity)
            frames = self.lib.h3s_resample((ctypes.c_float * count).from_buffer(ch), count, 1.0, ratio * (1 + 1e-9),
                                           dst, capacity)
        out = ctypes.create_string_buffer((frames + 63) // 64 * 36 * len(pcm))
        written = self.lib.h3s_adpcm((ctypes.c_float * len(planar)).from_buffer(planar), capacity, len(pcm), frames, out)
        self.streams.append({"data": out.raw[:written], "samples": frames, "rate": rate, "channels": len(pcm),
                             "flags": flags, "label": label})
        return len(self.streams) - 1, ratio

    def key(self, lists, sound, chunk, stream, first, count):
        begin = chunk[3] if chunk[2] & 8 else 0
        for name in lists:
            self.keys[name].append((sound.index, chunk[0], stream, first, count, begin, sound.rate))

    def drop_streams_from(self, index):
        """Forgets the streams from `index` on and their keys (an extra that did not fit)."""
        del self.streams[index:]
        for name in self.keys:
            self.keys[name] = [k for k in self.keys[name] if k[2] < index]

    def full_memory(self):
        """The full set in the console's memory: the resident streams' table, the full keys, the full data."""
        resident = [s for s in self.streams if not s["flags"] & STREAMED]
        data = sum((len(s["data"]) + 3) & ~3 for s in resident if s["flags"] & FULL)
        return 16 * len(resident) + 20 * len(self.keys["full"]) + data

    def write(self, path):
        header_size, stream_size, key_size = 84, 16, 20
        # the final order of the streams: the resident ones, then the streamed core, then the streamed combat dialogue
        resident = [i for i, s in enumerate(self.streams) if not s["flags"] & STREAMED]
        core = [i for i, s in enumerate(self.streams) if s["flags"] & STREAMED and not s.get("chatter")]
        chatter = [i for i, s in enumerate(self.streams) if s["flags"] & STREAMED and s.get("chatter")]
        order = resident + core + chatter
        number = {old: new for new, old in enumerate(order)}
        keys = {name: sorted(((k[0], k[1], number[k[2]]) + tuple(k[3:]) for k in self.keys[name]),
                             key=lambda k: (k[0], k[1])) for name in self.keys}
        at = header_size
        tables = {}
        for name, count in (("resident", len(resident)), ("full", len(keys["full"])), ("small", len(keys["small"])),
                            ("streamed", len(core) + len(chatter)), ("core", len(keys["core"])),
                            ("chatter", len(keys["chatter"])), ("streamed_small", len(keys["streamed_small"]))):
            tables[name] = at
            at += count * (stream_size if name in ("resident", "streamed") else key_size)
        regions = {}
        # the small set's resident data, then the full set's, then what is streamed: each set reads one run
        for name, pick in (("small", lambda s: not s["flags"] & STREAMED and s["flags"] & SMALL),
                           ("full", lambda s: not s["flags"] & STREAMED and s["flags"] & FULL and not s["flags"] & SMALL),
                           ("streamed", lambda s: s["flags"] & STREAMED and not s.get("chatter")),
                           ("chatter", lambda s: s["flags"] & STREAMED and s.get("chatter"))):
            start = at = (at + 3) & ~3
            for i in order:
                s = self.streams[i]
                if pick(s):
                    s["offset"] = at
                    at = (at + len(s["data"]) + 3) & ~3
            regions[name] = (start, at - start)
        # (a stream in both resident sets is in the small run, which the full set's run then also covers: the full
        # run starts at the small one's start when the small set has streams the full set also has)
        both = any(not s["flags"] & STREAMED and s["flags"] & SMALL and s["flags"] & FULL for s in self.streams)
        full_region = (regions["small"][0], regions["full"][0] + regions["full"][1] - regions["small"][0]) if both \
            else regions["full"]
        blob = bytearray(at)
        struct.pack_into("<4s7I", blob, 0, b"H3SB", 2, len(resident), len(keys["full"]), len(keys["small"]),
                         tables["resident"], tables["full"], tables["small"])
        struct.pack_into("<2I", blob, 32, *regions["small"])
        struct.pack_into("<2I", blob, 40, *full_region)
        struct.pack_into("<9I", blob, 48, len(core) + len(chatter), len(core), tables["streamed"],
                         len(keys["core"]), tables["core"], len(keys["chatter"]), tables["chatter"],
                         len(keys["streamed_small"]), tables["streamed_small"])
        for new, old in enumerate(order):
            s = self.streams[old]
            base = tables["resident"] + new * stream_size if new < len(resident) else \
                tables["streamed"] + (new - len(resident)) * stream_size
            struct.pack_into("<IIIHBB", blob, base, s["offset"], len(s["data"]), s["samples"], s["rate"],
                             s["channels"], s["flags"])
            blob[s["offset"]:s["offset"] + len(s["data"])] = s["data"]
        for name in keys:
            for i, k in enumerate(keys[name]):
                struct.pack_into("<IHHIIHH", blob, tables[name] + i * key_size, k[1], k[0], k[2], k[3], k[4], k[5], k[6])
        with open(path, "wb") as f:
            f.write(blob)
        regions["full"] = full_region
        return regions


def choose(sounds, patterns):
    for pattern in patterns:
        for s in sounds:
            if fnmatch.fnmatchcase(s.name, pattern) and s.permutations and s.channels:
                return s
    return None


def chunk_shares(permutation):
    """Where each chunk of a permutation begins and ends, as shares of it (by the chunks' sizes): for a permutation
    that plays another one's stream."""
    _, chunks = permutation
    total = sum(c[1] for c in chunks) or 1
    shares, at = [], 0
    for c in chunks:
        shares.append((at / total, (at + c[1]) / total))
        at += c[1]
    return shares


def alias_name(sound, kind, names, chatter_mode):
    """The tag whose streams this one plays instead of its own (None: its own): the announcer's other languages play
    English; with chatter_mode "families" a voice of a family (marine1..marine6, grunt1..grunt4...) plays the line of
    the family's first voice that has it."""
    if kind == "announcer":
        m = re.match(r"(sound\\dialog\\multiplayer_)([a-z]+)(\\.*)$", sound.name)
        if m and m.group(2) != ANNOUNCER_LANGUAGE:
            target = m.group(1) + ANNOUNCER_LANGUAGE + m.group(3)
            return target if target in names else None
        return None
    if kind == "chatter" and chatter_mode == "families":
        m = re.match(r"(sound\\dialog\\combat\\)([a-z_]+?)(\d*)(\\.*)$", sound.name)
        if not m:
            return None
        family = [v for v in names.get(("family", m.group(1) + m.group(2)), [])]
        for voice in sorted(family):
            target = m.group(1) + voice + m.group(4)
            if target in names:
                return target if target != sound.name else None
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("input")
    parser.add_argument("output")
    parser.add_argument("--maps-dir", help="where the shared files are (default: the input's folder)")
    parser.add_argument("--report", help="also write the report here")
    parser.add_argument("--list", action="store_true", help="list every sound tag and the rule it matches, write nothing")
    parser.add_argument("--music-permutations", type=int, default=STREAMED_KINDS["music"][0],
                        help="permutations of each campaign music tag kept (the others play them; the main menu "
                             "keeps every one)")
    parser.add_argument("--chatter", choices=["all", "families", "none"], default="families",
                        help="the AI's combat dialogue: every voice, each family's first voice, or none")
    parser.add_argument("--chatter-rate", type=int, default=STREAMED_KINDS["chatter"][1])
    parser.add_argument("--no-streamed", action="store_true", help="the resident sets and the menu's music only")
    parser.add_argument("--radio-squelch", choices=["on", "off"], default="on",
                        help="keep the radio squelch around radioed lines (sound\\dsp_effects: the campaign's story); "
                             "the multiplayer maps' and the main menu's banks were made without it")
    options = parser.parse_args()
    global RADIO_SQUELCH
    RADIO_SQUELCH = options.radio_squelch == "on"
    lines = []

    def log(text):
        print(text, flush=True)
        lines.append(text)

    try:
        m = MapFile(options.input)
        maps_dir = options.maps_dir or os.path.dirname(os.path.abspath(options.input))
        sources = h3x_resources.Sources(m, maps_dir, None)
        parts, _ = h3x_resources.collect_parts(m)
        starts = {}
        for part in parts:
            starts.setdefault(part.page, set()).add(part.offset)
        starts = {page: sorted(offsets) + [m.page(page)["size"]] for page, offsets in starts.items()}
        ugh = [i for i, g in m.tag_groups.items() if g == "ugh!"]
        if not ugh:
            raise MapError("no sound gestalt ('ugh!') tag")
        g = m.at(m.tag_addresses[ugh[0]], 0xB8)
        gestalt = {"codecs": m.block(g + 0x00, 3), "pitch_ranges": m.block(g + 0x3C, 12),
                   "permutations": m.block(g + 0x48, 16), "chunks": m.block(g + 0x94, 20)}
        sounds = [Sound(m, gestalt, i) for i, group in sorted(m.tag_groups.items()) if group == "snd!"]
        if options.list:
            for s in sounds:
                print(f"{s.index:5d} {rule_for(s) or '-':10s} class {s.sound_class:3d} {s.rate} Hz x{s.channels} "
                      f"{len(s.permutations)} permutations  {s.name}")
            return 0
        lib = dsp()
        bank = Bank(lib)
        radio, radio_made = radio_lines(m), [0, 0]
        cache = {}

        def data_of(sound):
            if sound.index not in cache:
                cache[sound.index] = sound.data(m, sources, starts)
            return cache[sound.index]

        made_by_name = {}

        def key_tag(name, sound, made):
            """The keys of a tag's chunks in one resident set: every permutation plays one of `made` in turn (its first
            chunk does: a longer one plays the stream from there and is silent after it); with one stream, one key for
            any chunk of the tag."""
            if not made:
                return
            if len(made) == 1:
                first_chunk = sound.permutations[0][1][0]
                bank.key([name], sound, (ANY_CHUNK,) + tuple(first_chunk[1:]), made[0], 0,
                         bank.streams[made[0]]["samples"])
                return
            for p, (_, chunks) in enumerate(sound.permutations):
                stream = made[p % len(made)]
                bank.key([name], sound, chunks[0], stream, 0, bank.streams[stream]["samples"])

        def key_streamed(lists, sound, made):
            """The keys of a streamed tag: `made` is [(stream, [(chunk's first sample, its count), ...])] for the
            permutations made; permutation p plays made[p % len(made)], its chunks in proportion when it is not that
            permutation; a tag whose every permutation plays one single-chunk stream has one key for any chunk."""
            if not made:
                return 0
            if len(made) == 1 and len(made[0][1]) == 1 and all(len(c) == 1 for _, c in sound.permutations):
                stream, spans = made[0]
                bank.key(lists, sound, (ANY_CHUNK,) + tuple(sound.permutations[0][1][0][1:]), stream, spans[0][0],
                         spans[0][1])
                return 1
            count = 0
            for p, permutation in enumerate(sound.permutations):
                stream, spans = made[p % len(made)]
                chunks = permutation[1]
                if p < len(made) and len(spans) == len(chunks) and made_own[0]:
                    pieces = spans
                else:
                    total = sum(n for _, n in spans) if spans else bank.streams[stream]["samples"]
                    start = spans[0][0] if spans else 0
                    pieces = [(start + int(round(a * total)), int(round(b * total)) - int(round(a * total)))
                              for a, b in chunk_shares(permutation)]
                for chunk, (first, n) in zip(chunks, pieces):
                    bank.key(lists, sound, chunk, stream, first, max(0, n))
                    count += 1
            return count

        made_own = [True]
        log(f"{os.path.basename(options.input)}: {len(sounds)} sound tags (scenario type {m.scenario_type})")
        footstep = choose(sounds, FOOTSTEP)
        footstep_streams = {}
        names = {s.name: s for s in sounds}
        for s in sounds:
            fm = re.match(r"(sound\\dialog\\combat\\)([a-z_]+?)(\d*)\\", s.name)
            if fm:
                names.setdefault(("family", fm.group(1) + fm.group(2)), set()).add(fm.group(2) + fm.group(3))
        kinds = {s.index: rule_for(s) for s in sounds}
        # (the tags named _left or _right after the ones they are twins of)
        sounds.sort(key=lambda s: ("_left\\" in s.name or "_right\\" in s.name, s.index))
        streamed_sounds = {kind: [] for kind in STREAMED_KINDS}
        extras = {kind: [] for kind in EXTRA_ORDER}
        for sound in sounds:
            kind = kinds[sound.index]
            if kind is None:
                continue
            if not sound.channels or not sound.rate:
                log(f"  left out (encoding {sound.encoding}, rate {sound.rate}: not mono, stereo, quad or 5.1): "
                    f"{sound.name}")
                continue
            if sound.xma_streams > 1:
                log(f"  folded to stereo ({'quad' if sound.encoding == 2 else '5.1'}, {kind}): {sound.name}")
            if kind in STREAMED_KINDS:
                streamed_sounds[kind].append(sound)
                continue
            if kind in extras:
                extras[kind].append(sound)
                continue
            if kind == "footstep":
                if footstep is None:
                    continue
                if not footstep_streams:
                    data = data_of(footstep)
                    full_n, full_s, full_rate, small_n, small_s = LIMITS["footstep"]
                    for name, n, seconds, rate, flag in (("full", full_n, full_s, full_rate, FULL),
                                                         ("small", small_n, small_s, SMALL_RATE, SMALL)):
                        made = []
                        for p in footstep.permutations[:n]:
                            decoded = bank.decode(footstep, data, p)
                            if decoded:
                                made.append(bank.add_stream(decoded[0], footstep.rate, rate, 1, seconds, flag,
                                                            "footstep " + footstep.name)[0])
                        footstep_streams[name] = made
                    log(f"  footstep for every surface: {footstep.name} ({len(footstep_streams['full'])} permutations "
                        f"full, {len(footstep_streams['small'])} small)")
                for name in ("full", "small"):
                    key_tag(name, sound, footstep_streams[name])
                continue
            twin = sound.name.replace("_left\\", "\\").replace("_right\\", "\\")
            if twin != sound.name and any((twin, name) in made_by_name for name in ("full", "small")):
                for name in ("full", "small"):
                    key_tag(name, sound, made_by_name.get((twin, name), []))
                continue
            data = data_of(sound)
            if not data:
                log(f"  no sound data in the map: {sound.name}")
                continue
            full_n, full_s, full_rate, small_n, small_s = LIMITS[kind]
            if kind == "ui" and sound.name not in SMALL_UI:
                small_n = 0
                if m.scenario_type != 2:
                    full_n = 0   # (a level's full set has the menus' clicks only: the pause menu's)
            loop = sound.name.endswith("\\loop")
            if loop:
                full_s, small_s = 0, SMALL_LOOP
            if any(fnmatch.fnmatchcase(sound.name, glob) for glob in SMALL_LEFT_OUT):
                small_n = 0
            for name, n, seconds, rate, flag in (("full", full_n, full_s, full_rate, FULL),
                                                 ("small", small_n, small_s, SMALL_RATE, SMALL)):
                made = []
                for p in sound.permutations[:n]:
                    decoded = bank.decode(sound, data, p)
                    if decoded:
                        made.append(bank.add_stream(decoded[0], sound.rate, rate, 1, seconds, flag,
                                                    kind + " " + sound.name, loop)[0])
                made_by_name[(sound.name, name)] = made
                key_tag(name, sound, made)
        base_full = bank.full_memory()
        log(f"  the full set before the extras: {base_full / 1024:.1f} KB of {FULL_ROOM / 1024:.0f} KB")

        # ---- the extras, while the full set fits
        extra_counts = {}
        for kind in EXTRA_ORDER:
            n_kept = n_left = 0
            n, seconds, rate, _, _ = LIMITS[kind]
            for sound in sorted(extras[kind], key=extra_rank):
                data = data_of(sound)
                if not data:
                    continue
                mark = len(bank.streams)
                made = []
                for p in sound.permutations[:n]:
                    decoded = bank.decode(sound, data, p)
                    if decoded:
                        made.append(bank.add_stream(decoded[0], sound.rate, rate, 1, seconds, FULL,
                                                    kind + " " + sound.name)[0])
                key_tag("full", sound, made)
                if bank.full_memory() > FULL_ROOM - EXTRA_MARGIN:
                    bank.drop_streams_from(mark)
                    n_left += 1
                    # (streamed instead: it starts a little later, from a ring)
                    streamed_sounds["minor" if kind == "impact" else "late"].append(sound)
                    continue
                n_kept += made != []
            extra_counts[kind] = (n_kept, n_left)
            log(f"  extra {kind}: {n_kept} tags kept, {n_left} left out (no room); the full set "
                f"{bank.full_memory() / 1024:.1f} KB")

        # ---- the streamed sound
        streamed_stats = {}
        for kind in STREAMED_ORDER:
            if options.no_streamed and kind != "music":
                continue
            permutations, rate, channels, priority, kind_flags = STREAMED_KINDS[kind]
            if kind == "music":
                # (the main menu's music keeps every permutation, as the version 1 banks did: it is all there is)
                permutations = options.music_permutations if m.scenario_type != 2 else 99
                if m.scenario_type == 1:
                    continue   # (the multiplayer maps carry the menu's music too; their games play none)
                if options.no_streamed and m.scenario_type != 2:
                    continue
            if kind == "chatter":
                if options.chatter == "none":
                    continue
                rate = options.chatter_rate
            menu_music = kind == "music" and m.scenario_type == 2
            flags = STREAMED | FULL | (SMALL if menu_music else 0) | (priority << PRIORITY_SHIFT) | kind_flags
            lists = ["chatter"] if kind == "chatter" else ["core"] + (["streamed_small"] if menu_music else [])
            made_streamed = {}
            aliased = []
            tags = keys_made = 0
            seconds_total = 0.0
            for sound in streamed_sounds[kind]:
                target = alias_name(sound, kind, names, options.chatter)
                if target is not None:
                    aliased.append((sound, target))
                    continue
                data = data_of(sound)
                if not data:
                    continue
                made = []
                for p in sound.permutations[:max(1, permutations)]:
                    decoded = bank.decode(sound, data, p)
                    if not decoded:
                        continue
                    pcm, layout = decoded
                    way = radio.get(sound.index, ()) if flags & STREAMED else ()
                    line_rate = rate
                    if way == {"radio"}:
                        # (the rate is the line's own: the radio's distortion must not raise it)
                        line_rate = bank.rate_for(pcm, sound.rate, rate, kind)
                        pcm = bank.radio(pcm, sound.rate)
                    stream, ratio = bank.add_stream(pcm, sound.rate, line_rate, channels or sound.channels, 0, flags,
                                                    kind + " " + sound.name, own_rate=way != {"radio"})
                    if "place" in way:
                        # (the same line over the radio right behind it, block for block the same length)
                        twin, _ = bank.add_stream(bank.radio(pcm, sound.rate), sound.rate, bank.streams[stream]["rate"],
                                                  channels or sound.channels, 0, flags, kind + " " + sound.name + " (radio)",
                                                  own_rate=False)
                        assert twin == stream + 1 and bank.streams[twin]["samples"] == bank.streams[stream]["samples"]
                        bank.streams[stream]["flags"] |= OVER_RADIO
                        if kind == "chatter":
                            bank.streams[twin]["chatter"] = True
                    if way:
                        radio_made["place" in way] += 1
                    if kind == "chatter":
                        bank.streams[stream]["chatter"] = True
                    total = bank.streams[stream]["samples"]
                    seconds_total += total / bank.streams[stream]["rate"]
                    spans = []
                    for i, (chunk, begin, at) in enumerate(layout):
                        first = int(round(at * ratio))
                        last = int(round(layout[i + 1][2] * ratio)) if i + 1 < len(layout) else total
                        spans.append((first, max(0, min(last, total) - first)))
                    made.append((stream, spans))
                if made:
                    made_streamed[sound.name] = made
                    made_own[0] = True
                    keys_made += key_streamed(lists, sound, made)
                    tags += 1
            aliases = 0
            for sound, target in aliased:
                made = made_streamed.get(target)
                if not made:
                    continue
                made_own[0] = False
                keys_made += key_streamed(lists, sound, made)
                made_own[0] = True
                aliases += 1
            data_bytes = sum(len(s["data"]) for s in bank.streams if s["label"].split(" ", 1)[0] == kind and
                             s["flags"] & STREAMED)
            streamed_stats[kind] = (tags, aliases, keys_made, seconds_total, data_bytes)
            log(f"  streamed {kind}: {tags} tags ({aliases} more play another's), {keys_made} keys, "
                f"{seconds_total:.0f} s, {data_bytes / 1048576:.1f} MB")

        log(f"  over the radio: {radio_made[0]} lines alone, {radio_made[1]} from their place too (each kept both ways)")
        regions = bank.write(options.output)
        # the report: every stream, by set
        log("")
        log(f"{'set':8s} {'kind':10s} {'rate':>6s} ch {'seconds':>7s} {'bytes':>8s}  sound")
        for s in bank.streams:
            which = "stream" if s["flags"] & STREAMED else ("full" if s["flags"] & FULL else "small")
            kind, name = s["label"].split(" ", 1)
            log(f"{which:8s} {kind:10s} {s['rate']:6d} {s['channels']:2d} {s['samples'] / s['rate']:7.2f} "
                f"{len(s['data']):8d}  {name}")
        log("")
        totals = {}
        for s in bank.streams:
            which = "streamed" if s["flags"] & STREAMED else ("full" if s["flags"] & FULL else "small")
            kind = s["label"].split(" ", 1)[0]
            count, size = totals.get((which, kind), (0, 0))
            totals[(which, kind)] = (count + 1, size + len(s["data"]))
        for (which, kind), (count, size) in sorted(totals.items()):
            log(f"  {which:8s} {kind:10s} {count:5d} streams {size / 1024:9.1f} KB")
        for name in ("small", "full", "streamed", "chatter"):
            log(f"{name}: {regions[name][1]} bytes of data ({regions[name][1] / 1024:.1f} KB)")
        n_resident = sum(1 for s in bank.streams if not s["flags"] & STREAMED)
        n_core = sum(1 for s in bank.streams if s["flags"] & STREAMED and not s.get("chatter"))
        n_chatter = sum(1 for s in bank.streams if s.get("chatter"))
        log(f"keys: {len(bank.keys['full'])} full, {len(bank.keys['small'])} small; streamed: "
            f"{len(bank.keys['core'])} core, {len(bank.keys['chatter'])} combat dialogue, "
            f"{len(bank.keys['streamed_small'])} small")
        table = 16 * n_resident
        full_memory = table + 20 * len(bank.keys["full"]) + regions["full"][1]
        small_memory = table + 20 * len(bank.keys["small"]) + regions["small"][1]
        core_index = 16 * n_core + 20 * len(bank.keys["core"])
        chatter_index = 16 * n_chatter + 20 * len(bank.keys["chatter"])
        small_index = (16 * n_core + 20 * len(bank.keys["streamed_small"])) if bank.keys["streamed_small"] else 0
        log(f"in the console's memory: the full set {full_memory / 1024:.1f} KB (room for {FULL_ROOM / 1024:.0f} KB in "
            f"the game's sound cache block on a 128 MB console{'' if full_memory <= FULL_ROOM else ': TOO LARGE, the small set plays'}), "
            f"the small set {small_memory / 1024:.1f} KB (the heap of a 64 MB console)")
        log(f"streamed tables in the heap of a 128 MB console: {core_index / 1024:.1f} KB, with the combat dialogue "
            f"{(core_index + chatter_index) / 1024:.1f} KB; of a 64 MB console {small_index / 1024:.1f} KB")
        log(f"wrote {options.output}: {os.path.getsize(options.output)} bytes "
            f"({os.path.getsize(options.output) / 1048576:.1f} MB)")
    except MapError as error:
        sys.exit(f"h3x_sound: {error}")
    if options.report:
        with open(options.report, "w", newline="\n") as out:
            out.write("\n".join(lines) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
