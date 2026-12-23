/*
XBOX_SOUND.C

The console's sound: the map's sounds, played by the game's own sound
system.

The game's sounds are XMA, which only software could decode here (a
quarter of the processor for the main menu alone), and the converted maps
carry no sound data (h3x_resources.py --sound none). Instead each map has a
bank beside it, maps\<map>.h3s (port/xbox/tools/h3x_sound.py): its sounds
as 4-bit IMA ADPCM. The game's sound system runs as it always did: it
chooses what plays, where, how loud, and when it starts and stops. When it
asks its sound cache for a chunk that the bank has, the cache
(xbox_sound_cache.cpp) hands it a token naming the bank's data instead of
reading the map; any other sound is refused at once, as a full cache would
refuse it. The XAudio engine (port/sdk/audio/xaudio_engine.cpp) keeps time
for every voice as before, mixes the voices that hold a token into one
48 kHz stereo frame (the direct path's speaker volumes the game set, folded
to two speakers) and hands it to the output (nx_audio.c: the audio
processor's voice in the emulator, AC97 on a console).

Two kinds of sound in each bank. RESIDENT sounds (footsteps, gunfire,
explosions, impacts, the menus' clicks...: short, many at once, wanted at
once) are held in memory, in two sets. Consoles of 128 MB load the full one
into the game's own sound cache block (xbox_sound_cache_given: 928 KB of
its 1 MB, which held only tokens; a full set too large for it falls back to
the small one); a console of 64 MB (the pool in the lower 64 MB:
xbox_pool_leaves_low_memory) loads the small one into the system's heap:
footsteps, gunfire and the menu's clicks, one permutation each, 11025 Hz
mono.

STREAMED sounds (music, mission and cinematic dialogue, the multiplayer
announcer, the AI's combat dialogue, ambience, vehicle engines, looping
objects: long, few at once) are never held whole: each voice that plays one
reads it from the disc as it plays, through a ring of its own (12 rings of 32 KB in the game's sound cache block
on a console of 128 MB, 8 in the heap without it, HALO3_XBOX_SOUND_STREAMS; the menu's music
through 2 of 16 KB on a console of 64 MB, which streams nothing else). A
streamed sound's token claims a ring when the game asks for it and the
cache keeps the sound pending (the game waits for it, as it waits for a
read from the disc) until the ring has its first blocks; a queued packet
(the next chunk of a long sound, a loop's next turn) claims a ring ahead of
the voice. When every ring is taken, a sound of a higher priority (bank
flags: music and dialogue, then vehicles and combat dialogue, then
ambience) takes one from a lower one; a claim that gets no ring in 3 s
fails and the game stops that sound. The streamed sounds' tables (bank
version 2) are in the heap, the AI's combat dialogue's only when the
kernel's free memory stays above HALO3_XBOX_SOUND_RESERVE_KB with them.

Settings: HALO3_XBOX_AUDIO (1 sound, 0 none: the game then runs without an
XAudio engine at all), HALO3_XBOX_VOLUME (0 to 200, 100 as the game mixes),
HALO3_XBOX_SOUND_SET (auto, full, small), HALO3_XBOX_AUDIO_PATH (auto, apu,
ac97), HALO3_XBOX_SOUND_STREAMS (rings on a console of 128 MB, 2 to 12; (night camp 06) 12 in the sound cache block,
8 in the heap),
HALO3_XBOX_SOUND_RESERVE_KB (2560: the kernel's free memory the streamed
sound's rings and tables leave when they are in the heap),
HALO3_XBOX_SOUND_BLOCK_KB (the game's sound cache block on a console of
128 MB, 1024 to 4096, 1792: the streamed sound's tables and rings go in it,
in the game's pool, not the kernel's memory; 1024 puts them in the heap as
before), HALO3_XBOX_SOUND_VOICES (the voices mixed
in a frame at most, the loudest; 0 all; VOICE_BUDGET: each costs the
processor, and a quieter one under them is not heard); for tests,
HALO3_XBOX_SOUND_CAPTURE
(ip:port: the mix as UDP datagrams too), HALO3_XBOX_SOUND_AUDIT (1: the
log names the sound tags the game asked for, played or refused).
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HALO3_RXDK
#include <winsockx.h>
#define lwip_socket socket
#define lwip_sendto sendto
#else
#include <lwip/sockets.h>
#include <lwip/inet.h>
#endif

#include "nx.h"
#include "xbox_sound.h"

int port_audio_getenv(const char *name, char *value, unsigned capacity);
int xbox_pool_leaves_low_memory(void);
/* (xaudio_engine.cpp: what the mix cost since the last call) */
void xaudio_xs_statistics(unsigned long long *loop_cycles, unsigned long long *window_cycles, unsigned long *samples,
	unsigned long *skipped_samples, unsigned long *skipped, unsigned long *over_budget, unsigned long *calls,
	unsigned long *bands);

#define BANK_MAGIC 0x42533348UL /* "H3SB" */
#define VOICE_BUDGET 8 /* HALO3_XBOX_SOUND_VOICES: the voices mixed in a frame at most, the loudest of the last frame's */
#define STREAM_STREAMED 1
#define STREAM_SMALL 2
#define STREAM_FULL 4
#define STREAM_PRIORITY_SHIFT 4 /* bits 4-5 of a streamed stream's flags: its claim on a ring, 1 (ambience) to 3 */
#define STREAM_PROMPT 0x40      /* worth playing only on time (a weapon's switch, a vehicle's door): CLAIM_PROMPT_MS */
#define MAX_SLOTS 12
#define CLAIMS 64
#define IDLE_FRAMES 32          /* (engine frames of 256 at 48 kHz: 0.17 s) a ring its voice left this long is free */
#define CLAIM_FRAMES 750        /* (4 s) a ring claimed for a sound that never started is free */
#define CLAIM_WAIT_MS 3000      /* a claim that got no ring in this long fails: the game stops the sound */
#define CLAIM_LATE_MS 1500      /* a claimed ring still filling after this long: the sound starts anyway */
#define CLAIM_PROMPT_MS 400     /* a prompt stream's claim that got no ring in this long fails */

#pragma pack(push, 1)
typedef struct
{
	unsigned long magic, version, stream_count, full_key_count, small_key_count, streams_at, full_keys_at,
		small_keys_at, small_at, small_bytes, full_at, full_bytes;
	/* version 2: the streamed streams (stream index stream_count + i; the core ones first, then the AI's combat
	   dialogue's) and their keys in three lists: the full set's core, the full set's combat dialogue, the small set's */
	unsigned long streamed_count, streamed_core_count, streamed_at, core_key_count, core_keys_at, chatter_key_count,
		chatter_keys_at, streamed_small_key_count, streamed_small_keys_at;
} bank_header;
#define BANK_HEADER_V1 48UL
typedef struct
{
	unsigned long offset, bytes, samples;
	unsigned short rate;
	unsigned char channels, flags;
} bank_stream;
typedef struct
{
	unsigned long chunk_offset;
	unsigned short tag, stream;
	unsigned long first, count;
	unsigned short begin, rate;
} bank_key;
#pragma pack(pop)

/* a streamed stream's ring: whole blocks [first, first + count) of it, block b at (b % capacity); `whole` when the
   stream fits it (then it is read once from block 0 and never dropped: a short loop plays on without a read) */
typedef struct
{
	long stream;
	const void *owner;          /* the voice that reads it; NULL: claimed for a sound about to start */
	unsigned char *ring;
	unsigned long capacity, first, count, want, generation, last_frame, blocks, rate, block_bytes;
	int priority, whole;
} stream_slot;

/* a claim on a ring, made when the game asks for a streamed sound (from its sound thread, without the lock: the
   reader settles it); the token carries its ticket */
typedef struct
{
	volatile unsigned long ticket;
	unsigned long stream, block, serial, start_tick;
	int priority;
	volatile long state;        /* 0 waiting for a ring, 1 its ring is being filled, 2 ready, -1 failed */
	volatile long slot;
	volatile unsigned long generation;
} stream_claim;

static struct
{
	int wanted, playing, small, volume, voices;
	CRITICAL_SECTION lock;
	char name[32], pending[32];
	HANDLE file;
	unsigned char *memory, *region, *index;
	unsigned long memory_bytes, serial, region_bytes, index_bytes;
	int memory_in_region;
	int index_in_region, region_rings; /* port (night camp 02): the streamed tables in the sound cache block, the rings at its end */
	bank_header header;
	bank_stream *streams, *streamed;
	unsigned long stream_count, streamed_loaded, total_streams;
	bank_key *keys, *stream_keys[2];
	unsigned long key_count, stream_key_count[2];
	unsigned char *resident;
	unsigned long resident_at;
	stream_slot slots[MAX_SLOTS];
	int slot_count;
	unsigned long ring_bytes;
	HANDLE reader;
	volatile int reading;
	volatile unsigned long frame;
	/* the five seconds' account */
	unsigned long window_frames, voices_total, voices_peak, refused_blocks;
	unsigned long reads, read_bytes, read_ms, read_ms_max, claims_made, claims_failed, claims_late, stolen, rings_peak;
	unsigned long engine_voices, engine_bytes;
	unsigned long long window_start;
} sound;

static stream_claim claims[CLAIMS];
static volatile unsigned long claim_next;

static const int step_table[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767 };
static const signed char index_table[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

/* the kernel's free memory, KB (the log's account of what each piece took) */
static unsigned long free_kb(void)
{
	MM_STATISTICS statistics;

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	return statistics.AvailablePages * 4;
}

static int setting(const char *name, char *value, unsigned capacity, const char *otherwise)
{
	if (port_audio_getenv(name, value, capacity) && value[0])
		return 1;
	strncpy(value, otherwise, capacity - 1);
	value[capacity - 1] = 0;
	return 0;
}

static long setting_number(const char *name, long otherwise, long low, long high)
{
	char value[16];
	long number;

	if (!setting(name, value, sizeof(value), ""))
		return otherwise;
	number = atol(value);
	return number < low ? low : number > high ? high : number;
}

int xbox_sound_wanted(void)
{
	static int known;

	if (!known)
	{
		char value[16];

		setting("HALO3_XBOX_AUDIO", value, sizeof(value), "1");
		sound.wanted = value[0] != '0';
		setting("HALO3_XBOX_VOLUME", value, sizeof(value), "100");
		sound.volume = atoi(value) * 256 / 100;
		if (sound.volume < 0)
			sound.volume = 0;
		if (sound.volume > 512)
			sound.volume = 512;
		setting("HALO3_XBOX_SOUND_SET", value, sizeof(value), "auto");
		sound.small = !strcmp(value, "small") || (strcmp(value, "full") && !xbox_pool_leaves_low_memory());
		sound.voices = (int)setting_number("HALO3_XBOX_SOUND_VOICES", VOICE_BUDGET, 0, 64);
		known = 1;
	}
	return sound.wanted;
}

/* the voices mixed in a frame at most, the loudest (0: all): xaudio_engine.cpp xs_budget */
int xbox_sound_voice_budget(void)
{
	return sound.voices;
}

int xbox_sound_playing(void)
{
	return sound.playing;
}

int xbox_sound_small(void)
{
	xbox_sound_wanted();
	return sound.small;
}

/* ---------- the game's sound cache block

With the sound on, the game's sound cache holds no sound data, only the bank's tokens (44 bytes each, one in a page):
its first 96 KB are its pages, 1 KB each (96 chunks at once), and the rest of the block is the bank's: about 0.9 MB on
a console of 128 MB, whose block is 1 MB. A console of 64 MB has a block of 64 KB, all tokens (64), and its small set
goes in the heap. */
#define TOKEN_AREA (96UL * 1024)

unsigned long xbox_sound_cache_pages(unsigned long block_bytes)
{
	if (!xbox_sound_wanted())
		return block_bytes >> 14;
	return (block_bytes < TOKEN_AREA ? block_bytes : TOKEN_AREA) >> 10;
}

/* port (night camp 02): the game's sound cache block on a console of 128 MB (xbox_sound_cache.cpp sound_cache_new):
its first 96 KB the tokens, then the map's full set (at most 928 KB, as before), then the streamed sound's tables, and
at its end the streamed sound's rings: in the game's pool, not the kernel's memory. A campaign level leaves the kernel
2.2 to 2.6 MB, under HALO3_XBOX_SOUND_RESERVE_KB with the tables and rings in the heap, so those were refused and every
streamed sound of a campaign level was silent: the music, the dialogue, the cinematics' voices and foley.
HALO3_XBOX_SOUND_BLOCK_KB: 1024 to 4096, 1792; 1024 the old block (the tables and rings in the heap, under the
reserve) */
#define BANK_ROOM_MIN (928UL * 1024)
unsigned long xbox_sound_cache_block_bytes(unsigned long block_bytes)
{
	if (!xbox_sound_wanted() || sound.small || block_bytes < 1024UL * 1024)
		return block_bytes;
	return ((unsigned long)setting_number("HALO3_XBOX_SOUND_BLOCK_KB", 1792, 1024, 4096) * 1024UL) & ~16383UL;
}

/* the block's room for a map's full set and its streamed tables: all of it but the rings at its end */
static unsigned long region_bank_room(void)
{
	return sound.region ? sound.region_bytes - (unsigned long)sound.region_rings * sound.ring_bytes : 0;
}

/* ring i in the block, or NULL */
static unsigned char *region_ring(int i)
{
	return sound.region && i < sound.region_rings ?
		sound.region + sound.region_bytes - (unsigned long)(i + 1) * sound.ring_bytes : NULL;
}

static int ring_in_region(const unsigned char *ring)
{
	return sound.region && ring >= sound.region && ring < sound.region + sound.region_bytes;
}

void xbox_sound_cache_given(void *block, unsigned long block_bytes)
{
	char text[160];

	if (!xbox_sound_wanted() || !block || block_bytes <= TOKEN_AREA)
		return;
	sound.region = (unsigned char *)block + TOKEN_AREA;
	sound.region_bytes = block_bytes - TOKEN_AREA;
	snprintf(text, sizeof(text), "halo3-xbox: sound: the game's sound cache block: %lu KB of tokens, %lu KB for the "
		"sound bank at %p\n", TOKEN_AREA / 1024, sound.region_bytes / 1024, (void *)sound.region);
	nx_print(text);
}

int xbox_sound_volume(void)
{
	return sound.volume;
}

/* ---------- what the game asked for (HALO3_XBOX_SOUND_AUDIT=1, a test setting: off by default)

Every sound chunk the game asks its sound cache for comes through xbox_sound_cache.cpp, which hands out a token when
the bank has it and refuses it otherwise. With the audit on, the log says once for each sound tag (its absolute index:
h3x_sound.py --list and the converter's report name it) that it played or was refused, and every 30 seconds how many
requests were played and refused and which tags were refused most. (Called from the game's sound thread only.) */
#define AUDIT_ENTRIES 2048
static struct { unsigned short tag, logged; unsigned long played, refused; } audit[AUDIT_ENTRIES];
static unsigned long audit_played, audit_refused, audit_start, audit_lines;
static int audit_on = -1;

void xbox_sound_audit(unsigned long tag_index, int played)
{
	unsigned long i, now;
	char text[400];

	if (audit_on < 0)
	{
		char value[8];

		setting("HALO3_XBOX_SOUND_AUDIT", value, sizeof(value), "0");
		audit_on = value[0] == '1';
		audit_start = GetTickCount();
	}
	if (!audit_on)
		return;
	for (i = (tag_index * 2654435761UL) % AUDIT_ENTRIES; audit[i].tag && audit[i].tag != (unsigned short)(tag_index + 1);
		i = (i + 1) % AUDIT_ENTRIES)
		;
	audit[i].tag = (unsigned short)(tag_index + 1);
	if (played)
	{
		audit[i].played++;
		audit_played++;
	}
	else
	{
		audit[i].refused++;
		audit_refused++;
	}
	if (!(audit[i].logged & (played ? 1 : 2)) && audit_lines < 1500)
	{
		audit[i].logged |= played ? 1 : 2;
		audit_lines++;
		snprintf(text, sizeof(text), "halo3-xbox: sound: audit: tag %lu %s (map %s)\n", tag_index,
			played ? "plays" : "MISSING", sound.name[0] ? sound.name : "-");
		nx_log_quiet(text);
	}
	now = GetTickCount();
	if (now - audit_start >= 30000)
	{
		unsigned long best[8] = { 0 }, best_count[8] = { 0 }, j, k;
		int at;

		for (j = 0; j < AUDIT_ENTRIES; j++)
		{
			if (!audit[j].tag || !audit[j].refused)
				continue;
			for (k = 0; k < 8 && best_count[k] >= audit[j].refused; k++)
				;
			if (k == 8)
				continue;
			memmove(&best[k + 1], &best[k], (7 - k) * sizeof(best[0]));
			memmove(&best_count[k + 1], &best_count[k], (7 - k) * sizeof(best_count[0]));
			best[k] = audit[j].tag - 1UL;
			best_count[k] = audit[j].refused;
		}
		at = snprintf(text, sizeof(text), "halo3-xbox: sound: audit: %lu s: %lu requests played, %lu refused; refused "
			"most (tag x count, since the start):", (now - audit_start) / 1000, audit_played, audit_refused);
		for (k = 0; k < 8 && best_count[k] && at > 0 && at < (int)sizeof(text) - 24; k++)
			at += snprintf(text + at, sizeof(text) - at, " %lu x%lu", best[k], best_count[k]);
		if (at > 0 && at < (int)sizeof(text) - 2)
			strcpy(text + at, "\n");
		nx_log_quiet(text);
		audit_start = now;
		audit_played = audit_refused = 0;
	}
}

/* How deep the output's thread (32 KB of stack on a 64 MB console, 64 KB on 128 MB) and the reader's (16 KB) go: at
their first call each paints a stretch of its stack below where it is with a pattern, and the five-second line says
how much of it has been written over since (the engine's frames, the game's callbacks, interrupts) */
#define STACK_PATTERN 0x5A3C96E1UL
typedef struct { unsigned long *low, *top; } stack_paint;
static stack_paint output_stack, reader_stack; /* (reader_stack under sound.lock: the reader may end) */
static unsigned long reader_stack_kept;

static __attribute__((noinline)) void stack_paint_below(stack_paint *paint, unsigned long bytes)
{
	volatile unsigned long here = 0;
	unsigned long *p;

	paint->top = (unsigned long *)(((unsigned long)&here - 256) & ~3UL);
	paint->low = paint->top - bytes / 4;
	for (p = paint->low; p < paint->top; p++)
		*(volatile unsigned long *)p = STACK_PATTERN;
	(void)here;
}

static unsigned long stack_used(const stack_paint *paint)
{
	const unsigned long *p = paint->low;

	if (!p)
		return 0;
	while (p < paint->top && *(volatile const unsigned long *)p == STACK_PATTERN)
		p++;
	return (unsigned long)((const char *)paint->top - (const char *)p) + 256;
}

/* ---------- streams and their rings */

/* a stream of the loaded bank (resident table, then the streamed one), or NULL */
static const bank_stream *stream_get(unsigned long stream)
{
	if (stream < sound.stream_count)
		return sound.streams ? &sound.streams[stream] : NULL;
	stream -= sound.stream_count;
	return sound.streamed && stream < sound.streamed_loaded ? &sound.streamed[stream] : NULL;
}

static int stream_priority(const bank_stream *stream)
{
	int priority = (stream->flags >> STREAM_PRIORITY_SHIFT) & 3;

	return priority ? priority : 3; /* (a version 1 bank's music) */
}

static int slot_covers(const stream_slot *slot, unsigned long block)
{
	return block >= slot->first && block < slot->first + slot->count;
}

/* the ring gets to the block as it is read on (or has the whole stream) */
static int slot_reaches(const stream_slot *slot, unsigned long block)
{
	return slot->whole || (block >= slot->first && block <= slot->first + slot->count + slot->capacity / 2);
}

/* (under the lock) a ring for a stream from a block: its voice's, NULL for a claim */
static void slot_start(stream_slot *slot, unsigned long stream, unsigned long block, const void *owner, int priority)
{
	const bank_stream *s = stream_get(stream);

	slot->stream = (long)stream;
	slot->owner = owner;
	slot->block_bytes = 36UL * s->channels;
	slot->capacity = sound.ring_bytes / slot->block_bytes;
	slot->blocks = (s->samples + XBOX_SOUND_BLOCK_FRAMES - 1) / XBOX_SOUND_BLOCK_FRAMES;
	slot->rate = s->rate ? s->rate : 22050;
	slot->whole = slot->blocks <= slot->capacity;
	slot->first = slot->whole ? 0 : block;
	slot->want = block;
	slot->count = 0;
	slot->generation++;
	slot->last_frame = sound.frame;
	slot->priority = priority;
}

static void slot_free(stream_slot *slot)
{
	slot->stream = -1;
	slot->owner = NULL;
	slot->count = 0;
	slot->generation++;
}

/* (under the lock) a ring for a sound of this priority: a free one, one its voice has left or whose claim was never
   played, else the least of those below the priority (taken from a lower sound: it goes silent), else none */
static stream_slot *slot_take(int priority)
{
	stream_slot *best = NULL;
	int i, used = 0;

	for (i = 0; i < sound.slot_count; i++)
		if (sound.slots[i].stream < 0)
		{
			best = &sound.slots[i];
			break;
		}
	for (i = 0; i < sound.slot_count && !best; i++)
	{
		stream_slot *s = &sound.slots[i];
		unsigned long age = sound.frame - s->last_frame;

		if ((s->owner && age > IDLE_FRAMES) || (!s->owner && age > CLAIM_FRAMES))
			best = s;
	}
	if (!best)
	{
		for (i = 0; i < sound.slot_count; i++)
		{
			stream_slot *s = &sound.slots[i];

			if (s->priority < priority && (!best || s->priority < best->priority ||
				(s->priority == best->priority && s->last_frame < best->last_frame)))
				best = s;
		}
		if (best)
			sound.stolen++;
	}
	for (i = 0; i < sound.slot_count; i++)
		used += sound.slots[i].stream >= 0;
	if (best && best->stream < 0)
		used++;
	if ((unsigned long)used > sound.rings_peak)
		sound.rings_peak = used;
	return best;
}

/* (under the lock) the voice's ring for a stream at a block: a ring with the whole stream (any voice's: it is never
   dropped or started over, so voices share it), else its own that has the block, else one claimed for it that gets
   there (with `adopt` it becomes the voice's, and the voice's other ring of that stream is freed), else its own
   (which the reader then starts over at the block) */
static stream_slot *slot_find(const void *owner, unsigned long stream, unsigned long block, int adopt)
{
	stream_slot *mine = NULL, *claimed = NULL;
	int i;

	for (i = 0; i < sound.slot_count; i++)
	{
		stream_slot *s = &sound.slots[i];

		if (s->stream != (long)stream)
			continue;
		if (s->whole)
			return s;
		if (owner && s->owner == owner)
		{
			if (!mine || slot_covers(s, block))
				mine = s;
		}
		else if (!s->owner && !claimed && slot_reaches(s, block))
			claimed = s;
	}
	if (mine && slot_covers(mine, block))
		return mine;
	if (claimed)
	{
		if (adopt)
		{
			if (mine)
				slot_free(mine);
			claimed->owner = owner;
			claimed->last_frame = sound.frame;
		}
		return claimed;
	}
	return mine;
}

/* under the lock: what the reader reads next for a ring (0: nothing), as blocks from `from` */
static unsigned long slot_room(const stream_slot *slot, unsigned long *from)
{
	unsigned long next = slot->first + slot->count, room = slot->capacity - slot->count, ahead, to_end;

	*from = next;
	if (next >= slot->blocks)
		return 0;
	if (room > slot->blocks - next)
		room = slot->blocks - next;
	/* up to the ring's end: a read does not wrap */
	to_end = slot->capacity - next % slot->capacity;
	if (room > to_end)
		room = to_end;
	if (slot->whole || !room)
		return room;
	/* reads of half the ring at least (a console's DVD drive spends ~0.1 s on each seek), unless the ring is down to a
	   quarter of it, the read goes to the ring's end, or the stream ends: when one starts, a quarter of the ring
	   (0.33 s of stereo music, 0.66 s of mono at 22050 Hz, more at lower rates) is still there to play */
	ahead = next - (slot->want > slot->first ? slot->want : slot->first);
	if (room < slot->capacity / 2 && ahead >= slot->capacity / 4 && next + room < slot->blocks &&
		!(room == to_end && room >= slot->capacity / 4))
		return 0;
	return room;
}

/* ---------- claims */

static unsigned long claim_new(unsigned long stream, unsigned long block, int priority)
{
	unsigned long ticket = __sync_add_and_fetch(&claim_next, 1);
	stream_claim *c;

	if (!ticket)
		ticket = __sync_add_and_fetch(&claim_next, 1);
	c = &claims[ticket % CLAIMS];
	/* (all 64 still waiting: the sound starts unclaimed, and its ring is filled as it plays) */
	if (c->ticket && (c->state == 0 || c->state == 1) && GetTickCount() - c->start_tick < 4000)
		return 0;
	c->ticket = 0;
	__sync_synchronize();
	c->stream = stream;
	c->block = block;
	c->serial = sound.serial;
	c->priority = priority;
	c->start_tick = GetTickCount();
	c->slot = -1;
	c->generation = 0;
	c->state = 0;
	__sync_synchronize();
	c->ticket = ticket;
	sound.claims_made++;
	return ticket;
}

int xbox_sound_token_state(const xbox_sound_token *token)
{
	const stream_claim *c;
	long state;

	if (!token->ticket)
		return 1;
	if (token->serial != sound.serial)
		return -1;
	c = &claims[token->ticket % CLAIMS];
	if (c->ticket != token->ticket)
		return 1; /* (its entry has gone to a later claim: it was settled long ago) */
	state = c->state;
	if (state == 2)
		return 1;
	if (state < 0)
		return -1;
	if (GetTickCount() - c->start_tick > CLAIM_WAIT_MS + 500)
		return state == 1 ? 1 : -1;
	return 0;
}

/* under the lock: the claims settled, each with a ring (an existing one that has or gets its block: the voice's that
   plays on into it, one claimed for the same start; else a new one), ready when the ring has its first blocks */
static void claims_update(void)
{
	unsigned long now = GetTickCount();
	int i;

	for (i = 0; i < CLAIMS; i++)
	{
		stream_claim *c = &claims[i];
		unsigned long ticket = c->ticket, need;
		const bank_stream *s;
		stream_slot *slot = NULL;
		long state = c->state, j;

		if (!ticket || state == 2 || state < 0)
			continue;
		s = stream_get(c->stream);
		if (c->serial != sound.serial || !s || !(s->flags & STREAM_STREAMED) || !sound.slot_count)
			state = -1;
		else if (state == 1)
		{
			slot = &sound.slots[c->slot];
			if (slot->stream != (long)c->stream || slot->generation != c->generation)
			{
				slot = NULL;
				state = 0; /* (its ring was taken: another) */
			}
		}
		if (state == 0)
		{
			for (j = 0; j < sound.slot_count && !slot; j++)
			{
				stream_slot *t = &sound.slots[j];

				if (t->stream != (long)c->stream)
					continue;
				/* a voice that plays on into the block (a long sound's next chunk): ready now */
				if (t->owner && !t->whole && c->block >= t->want)
				{
					state = 2;
					break;
				}
				if ((!t->owner || t->whole) && slot_reaches(t, c->block))
					slot = t;
			}
			if (state == 0 && !slot)
			{
				slot = slot_take(c->priority);
				if (slot)
					slot_start(slot, c->stream, c->block, NULL, c->priority);
			}
			if (slot)
			{
				c->slot = (long)(slot - sound.slots);
				c->generation = slot->generation;
				state = 1;
			}
			else if (state == 0 && now - c->start_tick > ((s->flags & STREAM_PROMPT) ? CLAIM_PROMPT_MS : CLAIM_WAIT_MS))
				state = -1;
		}
		if (state == 1)
		{
			need = slot->blocks > c->block ? slot->blocks - c->block : 1;
			if (need > slot->capacity / 4)
				need = slot->capacity / 4;
			if (!need)
				need = 1;
			if (slot_covers(slot, c->block) && slot->first + slot->count - c->block >= need)
				state = 2;
			else if (now - c->start_tick > CLAIM_LATE_MS)
			{
				state = 2;
				sound.claims_late++;
			}
		}
		if (state < 0)
			sound.claims_failed++;
		if (c->ticket == ticket)
			c->state = state;
	}
}

/* ---------- the streams' reader */

static unsigned long __stdcall reader_thread(void *parameter)
{
	stack_paint painted;

	(void)parameter;
	stack_paint_below(&painted, 10 * 1024);
	EnterCriticalSection(&sound.lock);
	reader_stack = painted;
	LeaveCriticalSection(&sound.lock);
	for (;;)
	{
		stream_slot *slot = NULL;
		unsigned long from = 0, room = 0, generation = 0, bytes = 0, offset = 0, best = 0xFFFFFFFFUL;
		unsigned char *into = NULL;
		HANDLE file;
		int i;

		/* no rings (a bank without streamed sound): the reader ends and its 16 KB of stack go back; rings_ready
		starts another for the next bank with streamed sound */
		EnterCriticalSection(&sound.lock);
		if (!sound.slot_count)
		{
			/* (what it used is kept: the stack itself goes with the thread, and the report must not read it) */
			reader_stack_kept = stack_used(&reader_stack);
			reader_stack.low = NULL;
			CloseHandle(sound.reader);
			sound.reader = NULL;
			LeaveCriticalSection(&sound.lock);
			return 0;
		}
		claims_update();
		/* the ring with the least time left to play, of those that have room for a read */
		for (i = 0; i < sound.slot_count && sound.file; i++)
		{
			stream_slot *s = &sound.slots[i];
			unsigned long at, r, ahead, left;

			if (s->stream < 0)
				continue;
			/* blocks the voice has gone past are dropped; a want before the ring or beyond what it can reach starts
			the ring over there (a ring with the whole stream keeps it) */
			if (!s->whole)
			{
				if (s->want < s->first || s->want > s->first + s->count + s->capacity / 2)
				{
					s->first = s->want;
					s->count = 0;
					s->generation++;
				}
				else if (s->want > s->first)
				{
					unsigned long drop = s->want - s->first;

					if (drop > s->count)
						drop = s->count;
					s->first += drop;
					s->count -= drop;
					if (!s->count)
						s->first = s->want;
				}
			}
			r = slot_room(s, &at);
			if (!r)
				continue;
			/* (ms of it left to play, and 50 ms more for each step down in priority) */
			ahead = s->first + s->count > s->want ? s->first + s->count - (s->want > s->first ? s->want : s->first) : 0;
			left = ahead * (XBOX_SOUND_BLOCK_FRAMES * 1000UL) / s->rate + (unsigned long)(3 - s->priority) * 50;
			if (left < best)
			{
				best = left;
				slot = s;
				from = at;
				room = r;
			}
		}
		if (slot)
		{
			const bank_stream *s = stream_get((unsigned long)slot->stream);

			generation = slot->generation;
			bytes = room * slot->block_bytes;
			offset = s->offset + from * slot->block_bytes;
			into = slot->ring + (from % slot->capacity) * slot->block_bytes;
			sound.reading = 1; /* (a map's load waits for this before it frees the rings) */
		}
		file = sound.file;
		LeaveCriticalSection(&sound.lock);
		if (!slot)
		{
			Sleep(10);
			continue;
		}
		/* outside the lock: the blocks read are past the ring's count, which the mixer does not look at */
		{
			DWORD read = 0, took, start = GetTickCount();
			LARGE_INTEGER at;

			at.QuadPart = offset;
			if (!SetFilePointerEx(file, at, NULL, FILE_BEGIN) || !ReadFile(file, into, bytes, &read, NULL))
				read = 0;
			took = GetTickCount() - start;
			EnterCriticalSection(&sound.lock);
			if (slot->generation == generation && read == bytes && slot->first + slot->count == from)
				slot->count += room;
			sound.reading = 0;
			sound.reads++;
			sound.read_bytes += read;
			sound.read_ms += took;
			if (took > sound.read_ms_max)
				sound.read_ms_max = took;
			LeaveCriticalSection(&sound.lock);
		}
	}
	return 0;
}

void xbox_sound_prefetch(const void *owner, unsigned long stream, unsigned long block, int ahead)
{
	const bank_stream *s;
	stream_slot *slot;

	if (!sound.slot_count)
		return;
	EnterCriticalSection(&sound.lock);
	s = stream_get(stream);
	if (!s || !(s->flags & STREAM_STREAMED) || !sound.slot_count)
	{
		LeaveCriticalSection(&sound.lock);
		return;
	}
	if (ahead)
	{
		/* a packet queued behind the one the voice plays (a loop's next turn, the next chunk): unless the voice's ring
		or a claimed one gets to its block, a ring is claimed for it now */
		slot = slot_find(owner, stream, block, 0);
		if (!slot || !(slot_reaches(slot, block) || (slot->owner == owner && block >= slot->want)))
		{
			slot = slot_take(stream_priority(s));
			if (slot)
				slot_start(slot, stream, block, NULL, stream_priority(s));
		}
	}
	else
	{
		slot = slot_find(owner, stream, block, 1);
		if (!slot)
		{
			/* (a sound that started without a claim: its ring now, its first blocks silent until they are read) */
			slot = slot_take(stream_priority(s));
			if (slot)
				slot_start(slot, stream, block, owner, stream_priority(s));
		}
		if (slot)
		{
			slot->owner = owner;
			slot->want = block;
			slot->last_frame = sound.frame;
		}
	}
	LeaveCriticalSection(&sound.lock);
}

/* ---------- blocks */

/* IMA ADPCM by tables: a sample's difference (signed) and the next step index, by step index x 16 + code -- the
   reference decoder's shifts and sums done once for all 89 x 16 cases (made by xbox_sound_output_start), so a sample
   costs two lookups and a clamp without branches, about half the instructions it took (the same samples: checked
   against the shifts and sums on 2 million random blocks, scratchpad sound2/adpcmtest.c) */
static int adpcm_difference[89 * 16];
static unsigned char adpcm_next[89 * 16];

static void adpcm_tables(void)
{
	int index, code;

	for (index = 0; index < 89; index++)
		for (code = 0; code < 16; code++)
		{
			int step = step_table[index], diff = step >> 3, next = index + index_table[code];

			if (code & 4)
				diff += step;
			if (code & 2)
				diff += step >> 1;
			if (code & 1)
				diff += step >> 2;
			adpcm_difference[index * 16 + code] = (code & 8) ? -diff : diff;
			adpcm_next[index * 16 + code] = (unsigned char)(next < 0 ? 0 : next > 88 ? 88 : next);
		}
}

static void decode_block(const unsigned char *in, unsigned channels, short *out)
{
	unsigned c;

	for (c = 0; c < channels; c++, in += 36)
	{
		const unsigned char *code = in + 4, *end = code + XBOX_SOUND_BLOCK_FRAMES / 2;
		int predictor = (short)(in[0] | in[1] << 8);
		unsigned state = (unsigned)in[2] * 16; /* (the step index x 16) */
		short *to = out + c;

		/* (two samples a byte, the low nibble first) */
		for (; code < end; code++, to += 2 * channels)
		{
			const unsigned two = *code;

			predictor += adpcm_difference[state + (two & 15)];
			predictor = predictor > 32767 ? 32767 : predictor < -32768 ? -32768 : predictor;
			state = (unsigned)adpcm_next[state + (two & 15)] * 16;
			to[0] = (short)predictor;
			predictor += adpcm_difference[state + (two >> 4)];
			predictor = predictor > 32767 ? 32767 : predictor < -32768 ? -32768 : predictor;
			state = (unsigned)adpcm_next[state + (two >> 4)] * 16;
			to[channels] = (short)predictor;
		}
	}
}

/* (under the lock: the engine's frame holds it) */
int xbox_sound_block(const void *owner, unsigned long stream, unsigned long block, short *out)
{
	const bank_stream *s = stream_get(stream);

	if (!s || block * XBOX_SOUND_BLOCK_FRAMES >= s->samples)
		return 0;
	if (s->flags & STREAM_STREAMED)
	{
		stream_slot *slot = slot_find(owner, stream, block, 1);

		if (!slot || !slot_covers(slot, block))
		{
			sound.refused_blocks++;
			return 0;
		}
		slot->last_frame = sound.frame;
		decode_block(slot->ring + (block % slot->capacity) * slot->block_bytes, s->channels, out);
		return 1;
	}
	if (stream >= sound.stream_count || s->offset < sound.resident_at)
		return 0;
	decode_block(sound.resident + (s->offset - sound.resident_at) + block * 36UL * s->channels, s->channels, out);
	return 1;
}

/* ---------- the bank */

static int read_at(HANDLE file, unsigned long offset, void *into, unsigned long bytes)
{
	LARGE_INTEGER at;
	DWORD read = 0;

	at.QuadPart = offset;
	return SetFilePointerEx(file, at, NULL, FILE_BEGIN) && ReadFile(file, into, bytes, &read, NULL) && read == bytes;
}

static void bank_close(void)
{
	int i;

	for (i = 0; i < sound.slot_count; i++)
		slot_free(&sound.slots[i]);
	if (sound.file)
		CloseHandle(sound.file);
	if (!sound.memory_in_region)
		free(sound.memory);
	if (!sound.index_in_region) /* port (night camp 02) */
		free(sound.index);
	sound.memory_in_region = sound.index_in_region = 0;
	sound.file = NULL;
	sound.memory = NULL;
	sound.index = NULL;
	sound.index_bytes = 0;
	sound.streams = NULL;
	sound.streamed = NULL;
	sound.stream_count = sound.streamed_loaded = sound.total_streams = 0;
	sound.keys = NULL;
	sound.key_count = 0;
	sound.stream_keys[0] = sound.stream_keys[1] = NULL;
	sound.stream_key_count[0] = sound.stream_key_count[1] = 0;
	sound.name[0] = 0;
	sound.serial++;
}

/* the streamed sound's rings and their reader, made for a bank that has streamed sound in the loaded set, and both
dropped with a bank that has none (a level's on a console of 64 MB costs no ring and no reader). (Under the lock: the
reader ends itself when it finds no ring.) `wanted` rings, as many as the memory allows: a console of 64 MB makes
its two whatever is left (the menu's music, as before), a console of 128 MB only while the kernel's free memory stays
above `reserve_kb` */
static int rings_ready(int wanted, unsigned long reserve_kb)
{
	int i, made = 0;

	EnterCriticalSection(&sound.lock);
	for (i = 0; i < MAX_SLOTS; i++)
	{
		stream_slot *slot = &sound.slots[i];

		if (i < wanted && !slot->ring && region_ring(i))
			slot->ring = region_ring(i); /* port (night camp 02): in the sound cache block */
		else if (i < wanted && !slot->ring && (!reserve_kb || free_kb() >= reserve_kb + sound.ring_bytes / 1024))
			slot->ring = malloc(sound.ring_bytes);
		else if (i >= wanted && slot->ring)
		{
			if (!ring_in_region(slot->ring))
				free(slot->ring);
			slot->ring = NULL;
		}
		if (i < wanted && !slot->ring)
			wanted = i; /* (the memory ran out here: as many as were made) */
		slot_free(slot);
	}
	for (i = 0; i < MAX_SLOTS; i++)
		made += sound.slots[i].ring != NULL;
	sound.slot_count = made;
	if (made && !sound.reader)
	{
		/* above the game's threads, like the output's: it only asks for reads and waits for them, and a ring that
		waits for a busy main thread's quantum runs dry */
		sound.reader = nx_create_thread(16 * 1024, reader_thread, NULL, 0, NULL);
		if (sound.reader)
			SetThreadPriority(sound.reader, THREAD_PRIORITY_ABOVE_NORMAL);
	}
	if (made && !sound.reader)
	{
		for (i = 0; i < MAX_SLOTS; i++)
		{
			if (!ring_in_region(sound.slots[i].ring)) /* port (night camp 02) */
				free(sound.slots[i].ring);
			sound.slots[i].ring = NULL;
		}
		sound.slot_count = made = 0;
	}
	LeaveCriticalSection(&sound.lock);
	return made;
}

/* version 2: the streamed streams' table and keys into the heap (the small set: its own keys, the menu's music; the
full set: the core keys, and the AI's combat dialogue's when the memory allows), before the rings, so that both leave
the reserve; 0 if there is none or no room for it */
static int index_load(HANDLE file, const bank_header *header, int use_small, unsigned long reserve_kb,
	unsigned long rings_bytes, int *with_chatter)
{
	unsigned long table_count, table_bytes, keys_bytes[2], keys_at[2] = { 0, 0 }, key_count[2] = { 0, 0 }, bytes, kb;
	int lists = 1, i, in_region;
	/* port (night camp 02): the room in the sound cache block after the full set (16-byte aligned) */
	unsigned long region_used = (sound.memory_bytes + 15) & ~15UL;
	unsigned long region_room = !use_small && sound.memory_in_region && region_bank_room() > region_used ?
		region_bank_room() - region_used : 0;

	*with_chatter = 0;
	if (header->version < 2 || !header->streamed_count)
		return 0;
	if (use_small)
	{
		key_count[0] = header->streamed_small_key_count;
		keys_at[0] = header->streamed_small_keys_at;
		table_count = header->streamed_core_count;
	}
	else
	{
		key_count[0] = header->core_key_count;
		keys_at[0] = header->core_keys_at;
		key_count[1] = header->chatter_key_count;
		keys_at[1] = header->chatter_keys_at;
		table_count = header->streamed_core_count;
		if (key_count[1])
		{
			/* with the combat dialogue: every stream, both lists */
			bytes = header->streamed_count * sizeof(bank_stream) + (key_count[0] + key_count[1]) * sizeof(bank_key);
			kb = free_kb();
			if (bytes + 16 <= region_room || kb * 1024UL >= (reserve_kb * 1024UL) + bytes + rings_bytes)
			{
				table_count = header->streamed_count;
				lists = 2;
				*with_chatter = 1;
			}
		}
	}
	if (!key_count[0] && lists == 1)
		return 0;
	table_bytes = table_count * sizeof(bank_stream);
	keys_bytes[0] = key_count[0] * sizeof(bank_key);
	keys_bytes[1] = lists == 2 ? key_count[1] * sizeof(bank_key) : 0;
	bytes = table_bytes + keys_bytes[0] + keys_bytes[1];
	in_region = bytes + 16 <= region_room; /* port (night camp 02): the block's room needs no reserve */
	if (!use_small && !in_region && free_kb() * 1024UL < (reserve_kb * 1024UL) + bytes + rings_bytes)
		return 0;
	sound.index = in_region ? sound.region + region_used : malloc(bytes + 4);
	sound.index_in_region = in_region;
	if (!sound.index)
		return 0;
	if (!read_at(file, header->streamed_at, sound.index, table_bytes) ||
		(keys_bytes[0] && !read_at(file, keys_at[0], sound.index + table_bytes, keys_bytes[0])) ||
		(keys_bytes[1] && !read_at(file, keys_at[1], sound.index + table_bytes + keys_bytes[0], keys_bytes[1])))
	{
		if (!sound.index_in_region) /* port (night camp 02) */
			free(sound.index);
		sound.index = NULL;
		sound.index_in_region = 0;
		*with_chatter = 0;
		return 0;
	}
	sound.index_bytes = bytes;
	sound.streamed = (bank_stream *)sound.index;
	sound.streamed_loaded = table_count;
	for (i = 0; i < lists; i++)
	{
		sound.stream_keys[i] = (bank_key *)(sound.index + table_bytes + (i ? keys_bytes[0] : 0));
		sound.stream_key_count[i] = key_count[i];
	}
	return 1;
}

void xbox_sound_map_loaded(const char *name)
{
	char path[96], text[400];
	HANDLE file;
	bank_header header;
	unsigned long streams_bytes, keys_at, keys_bytes, key_count, resident_at, resident_bytes, i, streamed = 0;
	unsigned long free_before, reserve_kb, rings_bytes;
	int use_small, wanted_rings, with_chatter = 0, indexed = 0;

	if (!sound.playing)
	{
		/* (a map that loads before the game starts its sound: its bank is read when the output starts) */
		strncpy(sound.pending, name ? name : "", sizeof(sound.pending) - 1);
		return;
	}
	EnterCriticalSection(&sound.lock);
	bank_close();
	while (sound.reading)
	{
		/* the reader is filling a ring: it finds its ring gone when it is done */
		LeaveCriticalSection(&sound.lock);
		Sleep(5);
		EnterCriticalSection(&sound.lock);
	}
	LeaveCriticalSection(&sound.lock);
	if (!name || !name[0])
		return;
	free_before = free_kb();
	snprintf(path, sizeof(path), "D:\\maps\\%s.h3s", name);
	file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
	{
		snprintf(text, sizeof(text), "halo3-xbox: sound: no bank for %s (%s): its sounds are silent\n", name, path);
		nx_print(text);
		rings_ready(0, 0);
		return;
	}
	memset(&header, 0, sizeof(header));
	if (!read_at(file, 0, &header, BANK_HEADER_V1) || header.magic != BANK_MAGIC || header.version < 1 ||
		header.version > 2 || (header.version == 2 && !read_at(file, 0, &header, sizeof(header))))
	{
		snprintf(text, sizeof(text), "halo3-xbox: sound: %s is not a sound bank of version 1 or 2\n", path);
		nx_print(text);
		CloseHandle(file);
		rings_ready(0, 0);
		return;
	}
	/* one block: the streams' table, the set's keys, the set's resident data. The full set goes in the rest of the
	game's sound cache block (xbox_sound_cache_given: the 1 MB of a 128 MB console, which held only tokens); a full
	set too large for it falls back to the small one, which goes in the heap */
	use_small = sound.small;
	/* port (night camp 02): the rings at the end of the sound cache block, decided once (their addresses stay) */
	if (!sound.small && sound.region && !sound.region_rings && sound.ring_bytes)
	{
		int rings = (int)setting_number("HALO3_XBOX_SOUND_STREAMS", 12, 2, MAX_SLOTS); /* (night camp 06) 8 were too few */

		while (rings && sound.region_bytes < (unsigned long)rings * sound.ring_bytes + BANK_ROOM_MIN)
			rings--;
		sound.region_rings = rings;
		if (rings)
		{
			snprintf(text, sizeof(text), "halo3-xbox: sound: the streamed sound's %d rings (%lu KB) at the end of the "
				"sound cache block; the full set and the streamed tables have %lu KB of it\n", rings,
				(unsigned long)rings * sound.ring_bytes / 1024, region_bank_room() / 1024);
			nx_print(text);
		}
	}
	for (;;)
	{
		streams_bytes = header.stream_count * sizeof(bank_stream);
		key_count = use_small ? header.small_key_count : header.full_key_count;
		keys_at = use_small ? header.small_keys_at : header.full_keys_at;
		keys_bytes = key_count * sizeof(bank_key);
		resident_at = use_small ? header.small_at : header.full_at;
		resident_bytes = use_small ? header.small_bytes : header.full_bytes;
		sound.memory_bytes = streams_bytes + keys_bytes + resident_bytes;
		if (use_small || (sound.region && sound.memory_bytes <= region_bank_room())) /* port (night camp 02) */
			break;
		snprintf(text, sizeof(text), "halo3-xbox: sound: %s: the full set (%lu KB) is larger than its room (%lu KB): "
			"the small set\n", path, sound.memory_bytes / 1024, region_bank_room() / 1024);
		nx_print(text);
		use_small = 1;
	}
	sound.memory_in_region = !use_small;
	sound.memory = sound.memory_in_region ? sound.region : malloc(sound.memory_bytes + 4);
	if (!sound.memory || !read_at(file, header.streams_at, sound.memory, streams_bytes) ||
		!read_at(file, keys_at, sound.memory + streams_bytes, keys_bytes) ||
		(resident_bytes && !read_at(file, resident_at, sound.memory + streams_bytes + keys_bytes, resident_bytes)))
	{
		snprintf(text, sizeof(text), "halo3-xbox: sound: %s: %s (%lu bytes)\n", path,
			sound.memory ? "cannot be read" : "no memory for it", sound.memory_bytes);
		nx_print(text);
		if (!sound.memory_in_region)
			free(sound.memory);
		sound.memory = NULL;
		sound.memory_in_region = 0;
		CloseHandle(file);
		rings_ready(0, 0);
		return;
	}
	/* the streamed sound: a version 1 bank's (the menu's music) is in the resident table; a version 2 bank's is
	apart, its table and keys loaded here if there is room for them and the rings */
	for (i = 0; i < header.stream_count; i++)
		if (((bank_stream *)sound.memory)[i].flags & STREAM_STREAMED)
			streamed++;
	reserve_kb = use_small ? 0 : (unsigned long)setting_number("HALO3_XBOX_SOUND_RESERVE_KB", 2560, 0, 32768);
	/* (night camp 06) by default as many as the block has (12), 8 when they would be in the heap */
	wanted_rings = use_small ? 2 : (int)setting_number("HALO3_XBOX_SOUND_STREAMS",
		sound.region_rings > 8 ? sound.region_rings : 8, 2, MAX_SLOTS);
	/* port (night camp 02): the heap's part (the block's rings cost the kernel nothing) */
	rings_bytes = (unsigned long)(wanted_rings > sound.region_rings ? wanted_rings - sound.region_rings : 0) *
		sound.ring_bytes;
	sound.stream_count = header.stream_count;
	if (header.version >= 2)
	{
		indexed = index_load(file, &header, use_small, reserve_kb, rings_bytes, &with_chatter);
		if (indexed)
			streamed += sound.streamed_loaded;
	}
	/* (the rings are empty and the reader idle: bank_close above) */
	if (streamed && !rings_ready(wanted_rings, reserve_kb))
		nx_print("halo3-xbox: sound: no memory for the streamed sound's rings: music, dialogue and ambience are silent\n");
	if (!streamed)
		rings_ready(0, 0);
	EnterCriticalSection(&sound.lock);
	sound.header = header;
	sound.streams = (bank_stream *)sound.memory;
	sound.total_streams = sound.stream_count + sound.streamed_loaded;
	sound.keys = (bank_key *)(sound.memory + streams_bytes);
	sound.key_count = key_count;
	sound.resident = sound.memory + streams_bytes + keys_bytes;
	sound.resident_at = resident_at;
	sound.file = file;
	strncpy(sound.name, name, sizeof(sound.name) - 1);
	LeaveCriticalSection(&sound.lock);
	snprintf(text, sizeof(text), "halo3-xbox: sound: bank %s (version %lu), the %s set in %s: %lu keys (%lu KB), %lu KB "
		"of sound in memory; streamed: %lu streams, %lu+%lu keys, %lu KB of tables in the %s%s, %d rings of %lu KB; "
		"%lu KB in all\n", path, header.version, use_small ? "small" : "full",
		sound.memory_in_region ? "the game's sound cache block" : "the heap", key_count, keys_bytes / 1024,
		resident_bytes / 1024, streamed, sound.stream_key_count[0], sound.stream_key_count[1], sound.index_bytes / 1024,
		sound.index_in_region ? "sound cache block" : "heap", header.version < 2 || use_small ? "" : with_chatter ? " (with the combat dialogue)" :
		header.chatter_key_count ? " (WITHOUT the combat dialogue: no room)" : "", sound.slot_count,
		sound.ring_bytes / 1024, (sound.memory_bytes + sound.index_bytes + sound.slot_count * sound.ring_bytes) / 1024);
	nx_print(text);
	snprintf(text, sizeof(text), "halo3-xbox: sound: the kernel's free memory %lu KB before the bank, %lu KB after\n",
		free_before, free_kb());
	nx_print(text);
}

static int key_token(const bank_key *keys, unsigned long count, unsigned long tag_index, unsigned long chunk_offset,
	xbox_sound_token *token);

int xbox_sound_token_make(unsigned long tag_index, unsigned long chunk_offset, xbox_sound_token *token)
{
	int list;

	if (!sound.playing || !sound.keys)
		return 0;
	/* the chunk's own key, else its tag's key for any chunk (a tag all of whose permutations play one stream): the
	resident set's, then the streamed sound's */
	if (!key_token(sound.keys, sound.key_count, tag_index, chunk_offset, token) &&
		!key_token(sound.keys, sound.key_count, tag_index, 0xFFFFFFFFUL, token))
	{
		for (list = 0; list < 2; list++)
			if (key_token(sound.stream_keys[list], sound.stream_key_count[list], tag_index, chunk_offset, token) ||
				key_token(sound.stream_keys[list], sound.stream_key_count[list], tag_index, 0xFFFFFFFFUL, token))
				break;
		if (list == 2)
			return 0;
	}
	token->ticket = 0;
	{
		const bank_stream *s = stream_get(token->stream);

		/* a streamed sound claims a ring for its first blocks (the cache keeps it pending until they are in) */
		if (s && (s->flags & STREAM_STREAMED) && sound.slot_count)
			token->ticket = claim_new(token->stream, token->first / XBOX_SOUND_BLOCK_FRAMES, stream_priority(s));
	}
	return 1;
}

static int key_token(const bank_key *keys, unsigned long count, unsigned long tag_index, unsigned long chunk_offset,
	xbox_sound_token *token)
{
	unsigned long low = 0, high = count;
	unsigned long long wanted = ((unsigned long long)tag_index << 32) | chunk_offset;

	while (keys && low < high)
	{
		unsigned long middle = (low + high) / 2;
		const bank_key *key = &keys[middle];
		unsigned long long at = ((unsigned long long)key->tag << 32) | key->chunk_offset;

		if (at == wanted)
		{
			const bank_stream *stream = stream_get(key->stream);

			if (!stream)
				return 0;
			token->magic = XBOX_SOUND_TOKEN_MAGIC;
			token->check = ~XBOX_SOUND_TOKEN_MAGIC;
			token->stream = key->stream;
			token->first = key->first;
			token->count = key->count;
			token->begin = key->begin;
			token->native_rate = key->rate;
			token->data_rate = stream->rate;
			token->channels = stream->channels;
			token->serial = sound.serial;
			token->ticket = 0;
			return 1;
		}
		if (at < wanted)
			low = middle + 1;
		else
			high = middle;
	}
	return 0;
}

int xbox_sound_token_current(const xbox_sound_token *token)
{
	return token->serial == sound.serial && sound.streams && token->stream < sound.total_streams;
}

/* ---------- the engine's frame */

static volatile unsigned long long engine_cycles; /* the XAudio engine's frames and the mix, alone (fill_and_capture) */

void xbox_sound_frame_begin(void)
{
	EnterCriticalSection(&sound.lock);
}

void xbox_sound_engine_memory(unsigned long voices, unsigned long bytes)
{
	sound.engine_voices = voices;
	sound.engine_bytes = bytes;
}

void xbox_sound_frame_end(unsigned long voices_mixed)
{
	sound.frame++;
	LeaveCriticalSection(&sound.lock);
	sound.window_frames++;
	sound.voices_total += voices_mixed;
	if (voices_mixed > sound.voices_peak)
		sound.voices_peak = voices_mixed;
	/* every five seconds (937.5 frames of 256 at 48 kHz): what the sound cost */
	if (sound.window_frames >= 938)
	{
		unsigned long played, late, output_bytes, reads, read_kb, read_ms, read_max, made, failed, claims_late;
		unsigned long stolen, peak;
		unsigned long long cycles, now = __builtin_ia32_rdtsc(), window = now - sound.window_start;
		static unsigned long long last_cycles, last_engine;
		unsigned long long engine = engine_cycles;
		unsigned long reader_used;
		char text[560];
		int i, filled = 0, in_use = 0, reader_alive;

		nx_audio_statistics(&played, &late, &cycles, &output_bytes);
		EnterCriticalSection(&sound.lock);
		for (i = 0; i < sound.slot_count; i++)
			if (sound.slots[i].stream >= 0)
			{
				filled += (int)sound.slots[i].count;
				in_use++;
			}
		reads = sound.reads;
		read_kb = sound.read_bytes / 1024;
		read_ms = sound.read_ms;
		read_max = sound.read_ms_max;
		made = sound.claims_made;
		failed = sound.claims_failed;
		claims_late = sound.claims_late;
		stolen = sound.stolen;
		peak = sound.rings_peak;
		sound.reads = sound.read_bytes = sound.read_ms = sound.read_ms_max = 0;
		sound.claims_made = sound.claims_failed = sound.claims_late = sound.stolen = 0;
		sound.rings_peak = (unsigned long)in_use;
		LeaveCriticalSection(&sound.lock);
		if (!window)
			window = 1;
		snprintf(text, sizeof(text),
			"halo3-xbox: sound: 5 s: %lu frames, voices mixed %lu.%lu a frame (at most %lu), the engine's frames and the mix "
			"%lu.%lu%% of the processor (the output's thread in all %lu.%lu%%), played %lu frames, late %lu, streamed blocks "
			"missing %lu, in the rings %d blocks; streams: %d of %d rings in use (at most %lu), %lu claims (%lu failed, "
			"%lu late, %lu rings taken from lower sounds), %lu reads of %lu KB (%lu ms in all, the longest %lu ms)\n",
			sound.window_frames, sound.voices_total / sound.window_frames, sound.voices_total * 10 / sound.window_frames % 10,
			sound.voices_peak, (unsigned long)((engine - last_engine) * 100 / window),
			(unsigned long)((engine - last_engine) * 1000 / window % 10),
			(unsigned long)((cycles - last_cycles) * 100 / window),
			(unsigned long)((cycles - last_cycles) * 1000 / window % 10), played, late,
			sound.refused_blocks, filled, in_use, sound.slot_count, peak, made, failed, claims_late, stolen, reads,
			read_kb, read_ms, read_max);
		nx_log_quiet(text);
		{
			unsigned long long loop_cycles, window_cycles;
			unsigned long samples, skipped_samples, skipped, over_budget, calls, bands[5];

			xaudio_xs_statistics(&loop_cycles, &window_cycles, &samples, &skipped_samples, &skipped, &over_budget,
				&calls, bands);
			snprintf(text, sizeof(text),
				"halo3-xbox: sound: the mix: the voices' sample loops %lu.%lu%% of the processor (their blocks, fetched and "
				"decoded, %lu.%lu%%), %lu thousand frames of 48 kHz mixed and %lu thousand left silent (blocks not read "
				"yet); of %lu calls %lu too quiet to mix and %lu over the voice budget (%d); loudness of the rest, from "
				"-12/-24/-36/-48/-60 dB: %lu/%lu/%lu/%lu/%lu\n",
				(unsigned long)(loop_cycles * 100 / window), (unsigned long)(loop_cycles * 1000 / window % 10),
				(unsigned long)(window_cycles * 100 / window), (unsigned long)(window_cycles * 1000 / window % 10),
				(samples - skipped_samples) / 1000, skipped_samples / 1000, calls, skipped, over_budget, sound.voices,
				bands[0], bands[1], bands[2], bands[3], bands[4]);
			nx_log_quiet(text);
		}
		EnterCriticalSection(&sound.lock);
		reader_used = reader_stack.low ? stack_used(&reader_stack) : reader_stack_kept;
		reader_alive = sound.reader != NULL;
		LeaveCriticalSection(&sound.lock);
		snprintf(text, sizeof(text),
			"halo3-xbox: sound: memory: the engine's %lu voices %lu KB, bank %lu KB, streamed tables %lu KB, rings %d x %lu "
			"KB, output %lu KB, reader %s; stack used: the output's thread %lu KB, the reader's %lu KB; the kernel's free "
			"memory %lu KB\n",
			sound.engine_voices, sound.engine_bytes / 1024, sound.memory ? sound.memory_bytes / 1024 : 0UL,
			sound.index_bytes / 1024, sound.slot_count, sound.ring_bytes / 1024, output_bytes / 1024,
			reader_alive ? "running (16 KB stack)" : "none", (stack_used(&output_stack) + 1023) / 1024,
			(reader_used + 1023) / 1024, free_kb());
		nx_log_quiet(text);
		last_cycles = cycles;
		last_engine = engine;
		sound.window_start = now;
		sound.window_frames = 0;
		sound.voices_total = 0;
		sound.voices_peak = 0;
		sound.refused_blocks = 0;
	}
}

/* HALO3_XBOX_SOUND_CAPTURE=<ip>:<port> (tests; off unless set): every frame of the mix, as the output gets it, also
goes out as a UDP datagram (a 4-byte count, then 256 frames of 16-bit stereo), so a test rig hears exactly what the
console mixed whatever its emulator's own sound does (scratchpad sound/capture_receiver.py) */
static void (*engine_fill)(short *stereo, unsigned long frames);
static int capture_socket = -1;
static struct sockaddr_in capture_to;
static unsigned long capture_count;

static void fill_and_capture(short *stereo, unsigned long frames)
{
	unsigned long done;
	unsigned long long start;

	if (!output_stack.low)
		stack_paint_below(&output_stack, 20 * 1024);
	start = __builtin_ia32_rdtsc();
	engine_fill(stereo, frames);
	engine_cycles += __builtin_ia32_rdtsc() - start;
	if (capture_socket < 0)
		return;
	for (done = 0; done < frames; done += 256)
	{
		unsigned char packet[4 + 256 * 4];

		memcpy(packet, &capture_count, 4);
		memcpy(packet + 4, stereo + done * 2, 256 * 4);
		lwip_sendto(capture_socket, packet, sizeof(packet), 0, (const struct sockaddr *)&capture_to, sizeof(capture_to));
		capture_count++;
	}
}

static void (*capture_start(void (*fill)(short *stereo, unsigned long frames)))(short *, unsigned long)
{
	char value[48], *colon;

	/* (the engine's own time is measured in every case: fill_and_capture sends only when the setting asks) */
	engine_fill = fill;
	if (!setting("HALO3_XBOX_SOUND_CAPTURE", value, sizeof(value), "") || !(colon = strchr(value, ':')))
		return fill_and_capture;
	*colon = 0;
	capture_socket = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (capture_socket < 0)
		return fill_and_capture;
	memset(&capture_to, 0, sizeof(capture_to));
	capture_to.sin_family = AF_INET;
	capture_to.sin_port = htons((unsigned short)atoi(colon + 1));
	capture_to.sin_addr.s_addr = inet_addr(value);
	nx_print("halo3-xbox: sound: the mix also goes to HALO3_XBOX_SOUND_CAPTURE\n");
	return fill_and_capture;
}

int xbox_sound_output_start(void (*fill)(short *stereo, unsigned long frames))
{
	char path[16];
	unsigned long free_before;
	int i;

	if (sound.playing)
		return 1;
	if (!xbox_sound_wanted())
		return 0;
	adpcm_tables();
	InitializeCriticalSection(&sound.lock);
	sound.ring_bytes = sound.small ? 16384 : 32768;
	for (i = 0; i < MAX_SLOTS; i++)
		sound.slots[i].stream = -1;
	sound.window_start = __builtin_ia32_rdtsc();
	setting("HALO3_XBOX_AUDIO_PATH", path, sizeof(path), "auto");
	free_before = free_kb();
	if (!nx_audio_start(capture_start(fill), path, sound.small))
	{
		nx_print("halo3-xbox: sound: no output: no sound\n");
		return 0;
	}
	sound.playing = 1;
	{
		char text[200];

		snprintf(text, sizeof(text), "halo3-xbox: sound: on, the %s set (HALO3_XBOX_SOUND_SET), volume %d of 256; the "
			"kernel's free memory %lu KB before the output, %lu KB after (its buffers and thread)\n",
			sound.small ? "small" : "full", sound.volume, free_before, free_kb());
		nx_print(text);
	}
	if (sound.pending[0])
	{
		char name[32];

		strcpy(name, sound.pending);
		sound.pending[0] = 0;
		xbox_sound_map_loaded(name);
	}
	return 1;
}
