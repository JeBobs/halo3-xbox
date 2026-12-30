/*
NX_PAGER.C

The hard disk as memory for a console of 64 MB, and the census that measured whether that was worth doing
(port/xbox/SMALL_CONSOLE.md, "A level on 64 MB").

The census (HALO3_XBOX_PAGE_CENSUS=<milliseconds a sample>, off by default): which 4 KB pages of four ranges the
processor touches, from the page table entries' accessed and dirty bits. Each sample reads the bits, clears them and
flushes the translations, so the next touch of a page sets its bit again. The ranges:

- the map's tags, the pool's last block (stage 5, at the window's top), from the moment they are loaded;
- the program's code, the XBE's first executable section, in the kernel's own page tables (their accessed bits are
  not used by the kernel; the dirty bits are left alone there);
- the page cache's block (stage 6): the processor's touches only, since the GPU reads by physical address;
- the rest of the pool below it (the game state, the runtime state, the shell's, the network's and the interface's
  blocks, the language pack): accessed bits only, since the game state's copy to its mirror reads the dirty bits
  (nx_kernel.c xbox_mirror_copy).

For every range, every ten seconds, a line: the pages touched in one sample (on average, and the most), in the ten s,
the pages touched for the first time, the pages ever touched, the pages written; and how many pages would have had to
be read back from the disk had the range had only 0.5, 1, 2 ... 12 MB of memory, least recently used out. That last
is from each touch's reuse distance at the sample's granularity: the number of other pages touched since the page's
own previous touch (a page touched in the same sample counts as more recent), so it errs on the side of more reads.
Every map's tags start the census over.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"
#include "xbox_memory.h"

#define PAGER_PTE_BASE 0xC0000000UL
#define PAGER_PDE_BASE 0xC0300000UL
#define PAGER_PRESENT 0x001UL
#define PAGER_ACCESSED 0x020UL
#define PAGER_DIRTY 0x040UL
#define PAGER_LARGE 0x080UL
#define PAGER_GLOBAL 0x100UL

static volatile unsigned long *pager_pde(unsigned long address)
{
	return (volatile unsigned long *)(PAGER_PDE_BASE + ((address >> 22) << 2));
}

static volatile unsigned long *pager_pte(unsigned long address)
{
	return (volatile unsigned long *)(PAGER_PTE_BASE + ((address >> 12) << 2));
}

static void pager_flush_page(unsigned long address)
{
	__asm__ __volatile__("invlpg (%0)" : : "r"(address) : "memory");
}

static void pager_flush_all(void)
{
	unsigned long directory;

	__asm__ __volatile__("movl %%cr3, %0\n\tmovl %0, %%cr3" : "=&r"(directory) : : "memory");
}

/* ---------- the census */

#define CENSUS_SAMPLES 4096
/* reuse distances in steps of 256 KB, up to 32 MB */
#define CENSUS_STEP_PAGES 64
#define CENSUS_STEPS 128

struct census
{
	const char *name;
	unsigned long begin, pages;
	int clear_dirty;
	unsigned short *last;            /* the sample of each page's last touch; 0: none yet */
	unsigned char *written;          /* each page ever written (a byte a page) */
	unsigned long *touched;          /* this sample's pages: index << 12 | previous sample */
	unsigned long touched_count;
	unsigned long tree[CENSUS_SAMPLES + 1]; /* pages by the sample of their last touch (a Fenwick tree) */
	unsigned long ever, ever_written;
	unsigned long interval_start, interval_samples, interval_touches, interval_most, interval_new, interval_written;
	unsigned long interval_distance[CENSUS_STEPS + 1];
	unsigned long absent, global, large;
	int primed;                      /* the first pass only clears the bits (the entries were made with them set) */
};

static unsigned long census_milliseconds;
static int census_asked;
/* the ranges as the game sets them; the census thread takes them up at its next sample */
static volatile unsigned long census_tags_begin, census_tags_size, census_tags_generation;
static volatile unsigned long census_cache_begin, census_cache_size, census_cache_generation;
static char census_map[64];

static int census_wanted(void)
{
	if (!census_asked)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_PAGE_CENSUS");

		census_asked = 1;
		census_milliseconds = setting ? strtoul(setting, NULL, 10) : 0;
		if (census_milliseconds && census_milliseconds < 100)
			census_milliseconds = 100;
	}
	return census_milliseconds != 0;
}

static void tree_add(struct census *census, unsigned long sample, long amount)
{
	for (; sample <= CENSUS_SAMPLES; sample += sample & (~sample + 1))
		census->tree[sample] += (unsigned long)amount;
}

/* pages whose last touch was at or before the sample */
static unsigned long tree_prefix(const struct census *census, unsigned long sample)
{
	unsigned long sum = 0;

	for (; sample; sample -= sample & (~sample + 1))
		sum += census->tree[sample];
	return sum;
}

static void census_free(struct census *census)
{
	if (!census)
		return;
	free(census->last);
	free(census->written);
	free(census->touched);
	free(census);
}

static struct census *census_new(const char *name, unsigned long begin, unsigned long size, int clear_dirty)
{
	struct census *census = calloc(1, sizeof(*census));
	unsigned long pages = size >> 12;

	if (!census || !pages)
	{
		free(census);
		return NULL;
	}
	census->name = name;
	census->begin = begin & ~4095UL;
	census->pages = pages;
	census->clear_dirty = clear_dirty;
	census->last = calloc(pages, sizeof(*census->last));
	census->written = calloc(pages, 1);
	census->touched = calloc(pages, sizeof(*census->touched));
	if (!census->last || !census->written || !census->touched)
	{
		census_free(census);
		return NULL;
	}
	census->interval_start = 1;
	return census;
}

/* reads and clears the bits of every page; the touched pages are kept for census_account */
static void census_scan(struct census *census)
{
	unsigned long page;

	census->touched_count = 0;
	for (page = 0; page < census->pages; page++)
	{
		const unsigned long address = census->begin + (page << 12);
		const unsigned long directory = *pager_pde(address);
		volatile unsigned long *entry;
		unsigned long value, clear;

		if (!(directory & PAGER_PRESENT))
		{
			census->absent++;
			continue;
		}
		if (directory & PAGER_LARGE)
		{
			census->large++;
			continue;
		}
		entry = pager_pte(address);
		value = *entry;
		if (!(value & PAGER_PRESENT))
		{
			census->absent++;
			continue;
		}
		if (!(value & PAGER_ACCESSED))
			continue;
		clear = PAGER_ACCESSED | (census->clear_dirty ? PAGER_DIRTY : 0);
		value = __sync_fetch_and_and(entry, ~clear);
		if (value & PAGER_GLOBAL)
		{
			census->global++;
			pager_flush_page(address);
		}
		if (census->clear_dirty && (value & PAGER_DIRTY))
		{
			census->interval_written++;
			if (!census->written[page])
			{
				census->written[page] = 1;
				census->ever_written++;
			}
		}
		census->touched[census->touched_count++] = page << 12 | census->last[page];
	}
	if (!census->primed)
	{
		census->primed = 1;
		census->touched_count = 0;
		census->interval_written = census->ever_written = 0;
		memset(census->written, 0, census->pages);
	}
}

static void census_account(struct census *census, unsigned long sample)
{
	unsigned long index;

	/* the last touches first, then each touch's distance: the pages touched since its previous one */
	for (index = 0; index < census->touched_count; index++)
	{
		const unsigned long page = census->touched[index] >> 12, previous = census->touched[index] & 4095UL;

		if (previous)
			tree_add(census, previous, -1);
		else
		{
			census->ever++;
			census->interval_new++;
		}
		tree_add(census, sample, 1);
		census->last[page] = (unsigned short)sample;
	}
	for (index = 0; index < census->touched_count; index++)
	{
		const unsigned long previous = census->touched[index] & 4095UL;
		unsigned long distance, step;

		if (!previous)
			continue;
		distance = census->ever - tree_prefix(census, previous) - 1;
		step = distance / CENSUS_STEP_PAGES;
		census->interval_distance[step > CENSUS_STEPS ? CENSUS_STEPS : step]++;
	}
	census->interval_touches += census->touched_count;
	if (census->touched_count > census->interval_most)
		census->interval_most = census->touched_count;
	census->interval_samples++;
}

static const unsigned long census_sizes_kb[] = { 1024, 2048, 4096, 6144, 8192, 10240, 12288, 16384 };

static void census_report(struct census *census, unsigned long sample)
{
	char text[512];
	unsigned long set, misses[sizeof(census_sizes_kb) / sizeof(census_sizes_kb[0])], size, step;

	if (!census->interval_samples)
		return;
	set = census->ever - tree_prefix(census, census->interval_start - 1);
	for (size = 0; size < sizeof(census_sizes_kb) / sizeof(census_sizes_kb[0]); size++)
	{
		misses[size] = census->interval_new;
		for (step = census_sizes_kb[size] / 4 / CENSUS_STEP_PAGES; step <= CENSUS_STEPS; step++)
			misses[size] += census->interval_distance[step];
	}
	snprintf(text, sizeof(text), "halo3-xbox: census %s %lu s: a sample %lu KB (most %lu), %lu samples %lu KB, new %lu KB, "
		"ever %lu of %lu KB; written %lu KB (ever %lu); reads at 1 2 4 6 8 10 12 16 MB: %lu %lu %lu %lu %lu %lu %lu %lu\n",
		census->name, sample * census_milliseconds / 1000, census->interval_touches * 4 / census->interval_samples,
		census->interval_most * 4, census->interval_samples, set * 4, census->interval_new * 4, census->ever * 4,
		census->pages * 4, census->interval_written * 4, census->ever_written * 4, misses[0], misses[1], misses[2],
		misses[3], misses[4], misses[5], misses[6], misses[7]);
	nx_log_quiet(text);
	/* a range of 8 MB and more: also each megabyte's pages touched in the ten seconds and ever, in KB (which of the
	pool's blocks a game uses: the pool's log says where each block is) */
	if (census->pages >= 2048)
	{
		unsigned long chunk, page, length;

		length = (unsigned long)snprintf(text, sizeof(text), "halo3-xbox: census %s %lu s, each MB (10 s/ever KB):", census->name,
			sample * census_milliseconds / 1000);
		for (chunk = 0; chunk < (census->pages + 255) / 256 && length < sizeof(text) - 16; chunk++)
		{
			unsigned long recent = 0, ever = 0;

			for (page = chunk * 256; page < (chunk + 1) * 256 && page < census->pages; page++)
			{
				ever += census->last[page] != 0;
				recent += census->last[page] >= census->interval_start;
			}
			length += (unsigned long)snprintf(text + length, sizeof(text) - length, " %lu/%lu", recent * 4, ever * 4);
		}
		snprintf(text + length, sizeof(text) - length, "\n");
		nx_log_quiet(text);
	}
	census->interval_start = sample + 1;
	census->interval_samples = census->interval_touches = census->interval_most = census->interval_new = 0;
	census->interval_written = 0;
	memset(census->interval_distance, 0, sizeof(census->interval_distance));
}

static void census_describe(const struct census *census)
{
	char text[200];

	if (!census)
		return;
	snprintf(text, sizeof(text), "halo3-xbox: census %s: %08lx, %lu KB; at the first sample %lu pages had no entry, %lu were "
		"in large pages, %lu global\n", census->name, census->begin, census->pages * 4, census->absent, census->large,
		census->global);
	nx_log_quiet(text);
}

/* the XBE's first executable section (its header stays mapped at the base) */
static void census_code_range(unsigned long *begin, unsigned long *end)
{
	const unsigned char *image = (const unsigned char *)0x00010000UL;
	const unsigned char *section = (const unsigned char *)*(const unsigned long *)(image + 0x120);
	unsigned long count = *(const unsigned long *)(image + 0x11C), index;

	*begin = *end = 0;
	if (memcmp(image, "XBEH", 4))
		return;
	for (index = 0; index < count && index < 64; index++, section += 0x38)
	{
		if (!(*(const unsigned long *)section & 0x4))
			continue;
		*begin = *(const unsigned long *)(section + 4);
		*end = *begin + *(const unsigned long *)(section + 8);
		return;
	}
}

/* the ranges: the tags, the code, the page cache's block less its last 8 MB, those 8 MB (where the resource manager
keeps its tables, at the block's far end), and the pool below the block */
enum { CENSUS_TAGS, CENSUS_CODE, CENSUS_CACHE, CENSUS_CACHE_END, CENSUS_POOL, CENSUS_RANGES };
static struct census *census_list[CENSUS_RANGES];
#define CENSUS_END_BYTES 0x00800000UL

static void census_set(int index, struct census *census)
{
	census_free(census_list[index]);
	census_list[index] = census;
}

static void census_cache_ranges(void)
{
	const unsigned long begin = census_cache_begin, size = census_cache_size;
	unsigned long game_begin, game_end;

	census_set(CENSUS_CACHE, NULL);
	census_set(CENSUS_CACHE_END, NULL);
	census_set(CENSUS_POOL, NULL);
	if (!size)
		return;
	if (size > 2 * CENSUS_END_BYTES)
	{
		census_set(CENSUS_CACHE, census_new("cache", begin, size - CENSUS_END_BYTES, 1));
		census_set(CENSUS_CACHE_END, census_new("cache-end", begin + size - CENSUS_END_BYTES, CENSUS_END_BYTES, 1));
	}
	else
		census_set(CENSUS_CACHE, census_new("cache", begin, size, 1));
	if (xbox_pool_bounds(&game_begin, &game_end) && begin > XBOX_WINDOW_BASE + game_begin)
		census_set(CENSUS_POOL, census_new("pool", XBOX_WINDOW_BASE + game_begin, begin - (XBOX_WINDOW_BASE + game_begin), 0));
}

static int pager_paged;

static unsigned long __stdcall census_thread(void *parameter)
{
	unsigned long tags_generation = 0, cache_generation = 0, sample = 0, code_begin, code_end;
	int index;

	(void)parameter;
	census_code_range(&code_begin, &code_end);
	code_begin &= ~4095UL;
	code_end = (code_end + 4095UL) & ~4095UL;
	for (;;)
	{
		Sleep(census_milliseconds);
		/* (a paged map: the bits are the pager's, a written page's too, and it takes a census of its own) */
		if (pager_paged)
			continue;
		if (tags_generation != census_tags_generation)
		{
			char text[160];

			/* everything over from this map on */
			tags_generation = census_tags_generation;
			census_set(CENSUS_TAGS, census_new("tags", census_tags_begin, census_tags_size, 1));
			census_set(CENSUS_CODE, code_end > code_begin ? census_new("code", code_begin, code_end - code_begin, 0) : NULL);
			cache_generation = census_cache_generation;
			census_cache_ranges();
			sample = 0;
			snprintf(text, sizeof(text), "halo3-xbox: census: %s: a sample every %lu ms from here\n", census_map,
				census_milliseconds);
			nx_log_quiet(text);
		}
		if (cache_generation != census_cache_generation)
		{
			cache_generation = census_cache_generation;
			census_cache_ranges();
		}
		if (sample >= CENSUS_SAMPLES - 1)
			continue;
		sample++;
		for (index = 0; index < CENSUS_RANGES; index++)
			if (census_list[index])
				census_scan(census_list[index]);
		pager_flush_all();
		for (index = 0; index < CENSUS_RANGES; index++)
			if (census_list[index])
				census_account(census_list[index], sample);
		for (index = 0; index < CENSUS_RANGES; index++)
		{
			if (!census_list[index])
				continue;
			if (sample == 2 || sample == 30)
				census_describe(census_list[index]);
			if (sample % (census_milliseconds >= 10000 ? 1 : 10000 / census_milliseconds) == 0)
				census_report(census_list[index], sample);
		}
	}
	return 0;
}

static void census_start(void)
{
	static int started;
	HANDLE thread;

	if (started)
		return;
	started = 1;
	thread = nx_create_thread(16 * 1024, census_thread, NULL, 0, NULL);
	if (thread)
		SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
}

/* a map's tags are loaded (the override of cache_files.cpp): the census starts over on them (not on paged tags,
whose accessed bits are the pager's) */
void xbox_census_tags(const void *begin, unsigned long size, const char *path)
{
	if (!census_wanted())
		return;
	snprintf(census_map, sizeof(census_map), "%s", path ? path : "a map");
	census_tags_begin = (unsigned long)begin;
	census_tags_size = pager_paged ? 0 : size;
	census_tags_generation++;
	census_start();
}

/* the page cache's block (stage 6, from xbox_pool_log) */
void xbox_census_cache(const void *begin, unsigned long size)
{
	if (!census_wanted())
		return;
	census_cache_begin = (unsigned long)begin;
	census_cache_size = size;
	census_cache_generation++;
}

/* ---------- the pager

On a console of 64 MB (xbox_memory_small) some of the pool's memory holds what only the processor reads, and little of
it at a time: a level's tags above all (the GPU never reads them, and nothing reads a disk into them after their load),
and blocks such as the network's heap, which a local game does not touch. Those live on the hard disk, in a swap file,
with a few megabytes of memory for the pages in use; the memory they leave goes to the map's page cache, which the GPU
reads and which must be memory. HALO3_XBOX_TAG_PAGING: "auto" (the default) pages every map's tags (the main menu's
too: how much of the 64 MB is free at the start depends on the console's BIOS, by more than 1 MB, and with its tags in
memory the menu had less than that to spare); "0" none, nothing else of this file's either, and the pool exactly as
before. ("all": the main menu's with the large paging of a 128 MB console too.)

The window (nx_kernel.c reserve_pool). The pool's window is made PAGER_EXTRA bytes larger than the memory under it, at
its top, where every map's tags are prelinked, and PAGER_BLOCKS more addresses lie below its start (outside the pool
the game knows) for the blocks. The window's pages are then of three kinds: from its start, each the pool's memory page
at the same offset ("the bottom", where the game's fixed blocks, the language pack and the page cache are); the tags'
pages at the top, each in one of the pager's frames or not present; and between the two a hole of pages that are never
present. The game's stage is told of the hole: after a map's tags the override of cache_files.cpp takes it out of the
stage as one more block (the filler), so the language pack and the page cache come from the bottom, memory.

The frames are the pool's last pages, counted from its end: the first PAGER_BLOCK_MEMORY_KB (256) are always the
blocks', the others the tags' (all of a map's tags while it loads, or for good when its tags are not paged), or the
blocks' and the tags' alike once a map's tags are paged (HALO3_XBOX_TAG_MEMORY_KB in all, 3072).

The blocks (the override of physical_memory_map.cpp asks xbox_pager_relocate at each of the pool's blocks): one the
pager takes is given addresses in the block area instead of the stage's, so the stage does not move and every block
after it comes PAGER's size lower in memory. Its pages start absent; the first touch of one is a page of zeros, and a
page written is written back to the swap file when the clock takes it. Taken today (HALO3_XBOX_PAGED_BLOCKS=0 keeps
them in the pool): the network's heap (network_memory_initialize, 1.5 MB), the network's shared world
(network_memory_shared_initialize, 704 KB, made again with each map) and a game's interface pool (1 MB, announced by
user_interface_memory.cpp; the main menu's stays, its screens use it all the time): a local game touches almost none
of them (the census, port/xbox/SMALL_CONSOLE.md).

A map's tags, in three steps (the override of cache_files.cpp):

  placed:    the tags' block is [END - T, END). For the load every tag page is in memory, page i in the i-th frame of a
             run of T bytes just below the blocks' frames, and the bottom ends below that run. If the stage's blocks
             reach past it, the map does not fit (xbox_tags_do_not_fit). The conversion's working tables get the
             bottom's free part only (xbox_pager_scratch).
             Tags larger than the memory there is (Sierra 117: 38 MB) are paged from their first byte instead
             (load_paged): no page is in memory, the frames are what is free but for PAGER_LOAD_TABLES, the file is read
             into the tags' addresses a piece at a time, and what the frames cannot hold goes out as it does in play.
  converted: the tags are read and in the processor's order. For a paged map they are written whole to the swap file
             (<utility drive>:\halo3x.swp), the frames shrink to HALO3_XBOX_TAG_MEMORY_KB (the tags' last pages stay
             in them) and the rest goes back to the bottom. The filler is the hole: [END - EXTRA - W, END - T).
  in play:   a touch of a page that is not present is a page fault. The fault's entry (the IDT's gate 14, ours in front
             of the kernel's) takes a fault in the block area, the hole or the tags and passes every other to the
             kernel. A page is read from the swap file on the faulting thread (it waits on the disk as any read
             would), with the absent pages after it, up to HALO3_XBOX_TAG_READ_KB (32) in one read, each into a
             frame; its entry is made, and the instruction runs again. A frame comes free, or from the clock over the
             frames: a page whose accessed bit is set has it cleared and is passed over, the first without it is taken
             out; one whose dirty bit is set is written back to the swap file first, the written pages beside it in
             the same write (HALO3_XBOX_TAG_WRITE_KB, 32). A fault where the thread cannot
             wait (interrupts off, a raised IRQL) and a touch of the hole go on to the kernel, whose access violation
             the crash report shows.

Why on the faulting thread, and through the IDT rather than the exception handlers: the kernel turns a fault it
cannot resolve into an access violation dispatched to the thread's chain of handler frames, innermost first, and the
game's own filters and the kernel's frames inside its calls see it before the console layer's; the fault's entry
sees every fault first, in any code, and costs no dispatch. Waiting there is what the NT kernel's own page fault does
(it enables interrupts and reads the page on the faulting thread).

The page cache split (HALO3_XBOX_PAGE_CACHE_SPLIT: "auto", on for a paged map on a console of 64 MB; "0" off; "1"
on). A paged map's hole is not a filler then: the stage's last block, the resource manager's, runs from the bottom's
free memory up to the tags, and the hole is the middle of it. Its top, just below the tags, is memory again
(HALO3_XBOX_SPLIT_TABLES_KB, 1024): the manager puts its tables at its block's far end, among them the buffer the disk
reads compressed pages into, which must be memory (a disk's transfer does not take a page fault). So the block is
[memory][the pager's][memory], and the page cache's buffer, from its start up to the tables, runs over the first two.
The override of tag_resource_cache_paging.cpp places a page only the processor reads (animations, collision) in the
pager's part first and one the GPU reads in place (textures, geometry) in the memory before it, never in the
pager's: xbox_page_cache_memory_end. The pager's part takes faults like the tags (zeros at first, then the swap
file), and xbox_pool_physical_address answers 0 there whether the page is present or not (a frame is lent, not given:
the renderer refuses, with a line). The swap file then holds the pages from PAGER_FRAMES_MAXIMUM below the extra
addresses up (the hole starts the frames' size below them). */

#define PAGER_EXTRA 0x01800000UL       /* 24 MB of addresses for the tags: more than any map's */
#define PAGER_EXTRA_SPLIT 0x06000000UL /* 96 MB with the split: the tags and the page cache's processor part (Sierra 117:
                                          38 MB and up to 23; Halo: 68 in all, The Covenant with a cutscene: 82.5; Tsavo
                                          Highway with its geometry there: 100, some of them below these: copies_bytes) */
#define PAGER_LOAD_TABLES 0x00800000UL /* a load paged from its first byte: the memory left for the conversion's tables */
#define PAGER_FRAMES_MAXIMUM 0x01400000UL /* the frames', the tables' and the copies' most with the split (the hole starts
                                             that far below) */
#define PAGER_SPLIT_TABLES_DEFAULT_KB 1024UL /* the tables touched 776 KB (Epitaph), 712 (Valhalla) */
#define PAGER_BLOCKS 0x00C00000UL      /* 12 MB of addresses for blocks, below the window (8 held the 128 MB console's
                                          runtime state, network heap and shared world, 4.4 MB, but not its 4 MB
                                          interface pool beside them) */
#define PAGER_MEMORY_DEFAULT_KB 3072UL
#define PAGER_BLOCK_MEMORY_DEFAULT_KB 256UL
#define PAGER_BLOCK_MEMORY_LARGE_KB 1024UL
#define PAGER_WRITABLE 0x002UL
#define PAGER_BLOCK_PAGES (PAGER_BLOCKS >> 12)
/* A console of 128 MB with HALO3_XBOX_LARGE_PAGING=1, for a campaign level (Sierra 117: tags of 38 MB and a zone set
of 62.7 MB of resources against a pool of 86 MB, 30 of it the game's fixed blocks): the same paging over its pool.
The extra addresses hold the tags and the page cache's processor part; the frames' most is the memory those may
keep (HALO3_XBOX_TAG_MEMORY_MAPS, a size for each level: all that its largest zone set's graphics leave, so that most of what
it reads stays; HALO3_XBOX_TAG_MEMORY_KB; 20 MB by default there). A map whose tags are under HALO3_XBOX_LARGE_PAGING_FROM_KB
(24 MB: every multiplayer map) is not paged, as on such a console without the setting. */
#define PAGER_EXTRA_LARGE 0x05000000UL
#define PAGER_FRAMES_MAXIMUM_LARGE 0x03000000UL
#define PAGER_MEMORY_LARGE_DEFAULT_KB 20480UL
#define PAGER_LARGE_FROM_DEFAULT_KB 24576UL
#define PAGER_PAGES ((PAGER_BLOCKS + PAGER_FRAMES_MAXIMUM_LARGE + PAGER_EXTRA_LARGE) >> 12)

/* the fault entry's range (the block area up to the window's end), the kernel's own entry, and the C side (all named
by the entry) */
unsigned long xbox_pager_range_begin, xbox_pager_range_size, xbox_pager_chain;
int __cdecl xbox_pager_fault(unsigned long address, unsigned long *frame);

static unsigned long __stdcall pager_report_thread(void *parameter);
static int pager_asked, pager_mode;     /* 0 off, 1 auto, 2 all */
static int blocks_wanted;
static unsigned long pool_window, pool_physical, pool_bytes, pool_extra, extra_base;
static unsigned long block_base, block_used;
static unsigned long tags_begin, tags_bytes;
static unsigned long frames_bytes;      /* the frames: the pool's last frames_bytes, counted from its end */
static unsigned long frame_count, block_frames, frame_maximum;
static unsigned short *frame_owner;     /* the page in each frame (page_id); 0 free */
static unsigned char page_valid[PAGER_PAGES / 8]; /* the swap file holds the page */
static HANDLE swap = INVALID_HANDLE_VALUE;
static char swap_path[48];
static RTL_CRITICAL_SECTION pager_lock;
static int entry_installed;
static HAL_SHUTDOWN_REGISTRATION pager_shutdown;
static unsigned long gate_low, gate_high;  /* the kernel's gate 14, restored at shutdown */
static char pager_map[64];
/* counters: since the map, and since the last line */
static unsigned long reads_total, writes_total, zeros_total, faults_line, block_faults_line, writes_line, read_us_line;
static unsigned long longest_us_line, read_ahead_line;
static volatile unsigned long faults_total, fault_us_total;
static unsigned long long line_at;
/* the split: wanted (0 off, 1 auto, 2 on), on now (a paged map's cache), the tag range's ids from paged_base (the
extra addresses, or PAGER_FRAMES_MAXIMUM below them with the split), the pager's part of the cache [split_begin,
split_end), the tables' memory at [split_end, tags_begin), counters */
static int split_wanted, split_active;
static unsigned long paged_base, split_begin, split_end, split_tables;
/* The large paging (a console of 128 MB, HALO3_XBOX_LARGE_PAGING=1): wanted, on; the frames' most; the pool's memory
pages by their offset in the window (the gathered pool is pieces of contiguous memory and single pages, some above
64 MB), and each pool page's offset + 1 by its physical page (pager_discard); a page of addresses of our own through
which a frame's bytes are reached (the kernel's map at 0x80000000 may stop at 64 MB), used under pager_lock one frame
at a time; contiguous buffers for every write to the swap file (a frame's page; the tags' first write) */
static int large_wanted, large_paging;
static unsigned long frames_most = PAGER_FRAMES_MAXIMUM;
static unsigned long *pool_pages, pool_page_count, pool_physical_pages;
static unsigned short *pool_page_of_physical;
static unsigned long temp_page;
static void *bulk_bounce;
static unsigned long cache_faults_line, refusals_logged;
/* the faults of each 64 KB of the pager's addresses since the last line (the line names the busiest: which of the
tags' and the page cache's pages are hot, for the converter's grouping and for what to keep resident) */
#define PAGER_CHUNK_SHIFT 4
static unsigned short chunk_faults[(PAGER_PAGES >> PAGER_CHUNK_SHIFT) + 1];
/* a fault's read: up to HALO3_XBOX_TAG_READ_KB of absent pages from the faulting one on (32 KB), through a buffer of
contiguous memory, then copied to their frames */
#define PAGER_READ_MAXIMUM_PAGES 16
static unsigned long read_pages = 8;
static void *read_buffer;
/* A page the clock takes out that was written to goes to the swap file with the written pages beside it, up to
HALO3_XBOX_TAG_WRITE_KB (32) in one write, as the kernels this one descends from write their modified pages: a disk's
cost is the seek, not the bytes, and the game writes memory in runs (a resource unpacked into the page cache, a heap's
blocks). The neighbours stay in their frames, clean, and the clock takes them later without a write. */
static unsigned long write_pages = 8, pages_written_total;
static unsigned char *write_buffer;
/* IO GUARD: the frames a file transfer keeps (a count each; the clock passes over them), all of them, and counters
for the lines: transfers kept, their pages, transfers left as they were (too large, or a page that could not be
kept), frames passed over because the kernel's own entry for them was not writable (a transfer of the kernel's still
holds them locked), the last of those */
static unsigned char frame_pins[PAGER_FRAMES_MAXIMUM_LARGE >> 12];
static volatile unsigned long pins_total;
static unsigned long io_kept, io_kept_pages, io_left, kernel_busy_skips, kernel_busy_frame, kernel_busy_entry;
/* WHICH PAGE GOES. At each frame of the game that had faults every page's accessed bit is read and cleared
(xbox_pager_frame), and frame_age counts the frames since the page's last use: the page unused for the most goes first.
A fight's actors think every third to twelfth tick, so what it needs is spread over many frames, and a clock over the
bits alone cannot tell a page used five frames ago from one of five seconds ago. When every page was used in the last
frame, more than fits, any goes, by chance: a frame walks its pages in the same order each time, so the oldest would be
the one needed next, and every page read back in every frame. */
static unsigned char frame_age[PAGER_FRAMES_MAXIMUM_LARGE >> 12];
static unsigned char frame_unused[PAGER_FRAMES_MAXIMUM_LARGE >> 12]; /* read ahead, and nothing touched it yet */
static unsigned long taken_since_frame, used_evicted, used_most, used_sum, used_frames;

static int pager_setting(void)
{
	if (!pager_asked)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_TAG_PAGING");

		pager_asked = 1;
		pager_mode = !setting || !setting[0] || !strcmp(setting, "auto") ? 1 : !strcmp(setting, "all") ? 2 : 0;
		/* HALO3_XBOX_PAGED_BLOCKS: "0" none, "1" all four on every console, "auto" all four on a console of 64 MB and
		on a larger one the runtime state and the interface pool (the network's heap and shared world stay in memory
		there: how often a network game touches them is not measured) */
		setting = port_xbox_getenv("HALO3_XBOX_PAGED_BLOCKS");
		blocks_wanted = setting && setting[0] == '0' ? 0 : setting && setting[0] == '1' ? 2 : 1;
		setting = port_xbox_getenv("HALO3_XBOX_PAGE_CACHE_SPLIT");
		split_wanted = setting && setting[0] == '0' ? 0 : setting && setting[0] == '1' ? 2 : 1;
		setting = port_xbox_getenv("HALO3_XBOX_LARGE_PAGING");
		large_wanted = setting && setting[0] == '1';
	}
	return pager_mode;
}

/* nx_kernel.c reserve_pool, on a console of 64 MB: the addresses to add above the pool's memory and below the window
(0: none) */
unsigned long xbox_pager_extra(void)
{
	return pager_setting() ? split_wanted ? PAGER_EXTRA_SPLIT : PAGER_EXTRA : 0;
}

unsigned long xbox_pager_blocks(void)
{
	return pager_setting() && blocks_wanted ? PAGER_BLOCKS : 0;
}

/* the same on a larger console (the pool in upper memory): the block area alone, HALO3_XBOX_PAGED_BLOCKS ("auto" or
"1": on; "0": off); the tags are not paged there */
unsigned long xbox_pager_blocks_large(void)
{
	pager_setting();
	return blocks_wanted ? PAGER_BLOCKS : 0;
}

/* nx_kernel.c reserve_pool, on a larger console: the addresses to add above the pool's memory for the large paging (0:
none; HALO3_XBOX_LARGE_PAGING=1, with the tags' paging and the page cache split not turned off) */
unsigned long xbox_pager_extra_large(void)
{
	return pager_setting() && large_wanted && split_wanted ? PAGER_EXTRA_LARGE : 0;
}

/* nx_kernel.c: a page of addresses with a page table of ours, for the large paging's view of a frame */
void xbox_pager_temp_area(unsigned long base)
{
	temp_page = base;
}

/* cache_files.cpp: the large paging is on for this boot (the tags' conversion then borrows the pool's free memory
for its tables, as on a console of 64 MB) */
int xbox_pager_large_active(void)
{
	return large_paging;
}

/* a page's number (block area, then the tags' addresses), 1 up; 0 for an address of neither; the swap file holds
page n at (n - 1) * 4096 */
static unsigned long page_id(unsigned long address)
{
	if (block_base && address - block_base < PAGER_BLOCKS)
		return ((address - block_base) >> 12) + 1;
	if (pool_extra && address - paged_base < XBOX_WINDOW_END - paged_base)
		return PAGER_BLOCK_PAGES + ((address - paged_base) >> 12) + 1;
	return 0;
}

static unsigned long page_address(unsigned long id)
{
	return id <= PAGER_BLOCK_PAGES ? block_base + ((id - 1) << 12) : paged_base + ((id - 1 - PAGER_BLOCK_PAGES) << 12);
}

static int page_is_tag(unsigned long id)
{
	return id > PAGER_BLOCK_PAGES && page_address(id) >= tags_begin;
}

/* a larger console's frames: a block of their own in the low 64 MB (its pool is upper memory, which the kernel does
not map at 0x80000000), its physical address; 0 on a console of 64 MB, whose frames are the pool's last pages */
static unsigned long frames_separate;

/* THE PROGRAM'S OWN ZEROES, LENT. Of the program's 14 MB of zeroed data some 7.5 MB are still zeroes in the middle of a
game (Snowbound and Guardian, 2026-12-23: buffers of modes not in play, tables sized for the most). After each map's
load those pages are taken out of the image, their memory goes to the frames behind the pool's, and the next touch of
one, in any code at any IRQL, is a page of zeroes again: from a reserve, which a touch at passive level fills up again
from the frames. The program cannot tell the difference: what it left was zeroes. What a device reaches by its physical
address must not be taken. The libraries' data never is (it holds the USB drivers' own, 20 KB in all), so
xbox_lent_range is the program's alone, written in at the link (tools/lent_range.py). The drives' transfers all come
through xbox_pager_io_begin: the last LENT_TRANSFERS into the image are remembered and their pages passed over, and a
page out is touched before one. HALO3_XBOX_LEND=0: none.

And the program's code that never ran. Half of its 7 MB is the Xbox 360's services, tools and rare cases; an Xbox title
is all in memory from its first instruction, where any system with paging reads a program as it runs. The link puts the
functions seen to run first (build/function-order.txt), and apart from them the parts that did not, and writes in which
pages hold only the game's own others. Their accessed bits are cleared at the start; what has not run by a map's load is
written to the swap file's end and lent as the zeroes are, and a page's first run reads it back, for good. So does what
only a campaign level runs when another map loads, and what only multiplayer or the menu does when a level loads: a load
brings its own kind's back, many pages a read. Never the console layer's or a library's code: that runs in the disk's own
path, and above APC level, where no page can be read. HALO3_XBOX_LEND_CODE=0: none. */
unsigned long xbox_lent_range[2] = { 1, 1 };
#define LENT_CODE_PAGES 2048UL /* of the image, from its first: 8 MB */
enum { CODE_NEVER_RAN, CODE_CAMPAIGN, CODE_OTHERS, CODE_KINDS };
unsigned char xbox_lent_code[CODE_KINDS][LENT_CODE_PAGES / 8] = { { 1 } }; /* a bit for each (the first is the tool's mark) */
#define LENT_MAXIMUM 4096UL /* pages */
#define LENT_RESERVE 32UL
#define LENT_EXPECTED 0x600000UL /* bytes, of the 8 MB seen */
#define PAGER_MEMORY_LEAST 0x100000UL
/* A console whose BIOS leaves the game less than the one the levels were played on (kernel 1.0.8008.135: 1,216 KB): a
level's pages for the graphics chip fit or they do not, while with fewer frames the pager only reads a little more. So
what is missing comes off the pager's own memory, down to 320 KB, then off the tables', down to 384. */
#define PAGER_POOL_SEEN (34048UL << 10)
#define PAGER_MEMORY_SHORT 0x50000UL
#define PAGER_TABLES_SHORT 0x60000UL

/* (bytes less what the pool is short of beyond what others gave up, but not under least) */
static unsigned long less_missing(unsigned long bytes, unsigned long least, unsigned long given)
{
	const unsigned long missing = pool_bytes + given < PAGER_POOL_SEEN ? PAGER_POOL_SEEN - pool_bytes - given : 0;

	return missing < bytes - least ? bytes - missing : least;
}

#define LENT_TRANSFERS 32
#define LENT_IMAGE_BASE 0x00010000UL
static struct
{
	unsigned long begin, size; /* the image's addresses; begin is never 0, so this structure's own page is never lent */
	unsigned long flags;       /* its pages' entries' low bits */
	unsigned long code_flags, code_at; /* the code's pages', and their place in the swap file */
	unsigned long code_out, code_back, code_longest_us;
	unsigned long *physical;   /* the memory lent: the frames' [0, frames) (0: given back), the reserve [frames, top) */
	unsigned long frames, top, lowest, returned;
	unsigned char *out;        /* a bit for each page of the image: absent, zeroes at its next touch */
	unsigned char *once;       /* a bit for each that ever was: its return can be taken again (lend_again) */
	unsigned long given;       /* the frames given back since the map's load, whose places are empty */
	unsigned short *frame_of;  /* a physical page's place in physical + 1, for the frames' */
	unsigned long view;        /* a page of addresses through which a lent frame is reached, under pager_lock */
	unsigned long pool_frames; /* the frames before the lent ones */
} __attribute__((aligned(64))) lent = { LENT_IMAGE_BASE };
static struct
{
	unsigned long begin, end;
} lent_transfers[LENT_TRANSFERS];
static volatile long lent_transfer_next;

/* THE GRAPHICS MEMORY A ZONE SET LEAVES FREE, BORROWED. The page cache's memory part is sized for the largest zone set;
what the present one's pages leave (Sierra 117: 1.5 to 9 MB) nothing used. After a load the override of
tag_resource_cache_paging.cpp names those ranges (xbox_pager_borrow): their pages leave the window and are frames
behind the lent ones, reached as those are, a few frames later (the GPU may still draw the frame before). Everything
goes back, written out, before the cache places or reads anything in that part or shrinks (xbox_pager_borrowed_back), and
at a touch of it that asked nobody. HALO3_XBOX_BORROW=0: none. */
#define BORROWED_MAXIMUM 1024UL /* pages */
static struct
{
	unsigned long *entry;      /* each page's table entry in the window: what it goes back to, and its memory */
	unsigned long count, frames; /* the pages out of the window; those in frame_count (0: not yet) */
	unsigned long waiting, times;
} borrowed;

static int lending_wanted(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_LEND");

	return !(setting && setting[0] == '0');
}

static int page_is_code(unsigned long page, int kind)
{
	const unsigned long index = (page - LENT_IMAGE_BASE) >> 12;

	return index && index < LENT_CODE_PAGES && (xbox_lent_code[kind][index >> 3] & (1 << (index & 7)));
}

static int page_is_lent_code(unsigned long page)
{
	return page_is_code(page, CODE_NEVER_RAN) || page_is_code(page, CODE_CAMPAIGN) || page_is_code(page, CODE_OTHERS);
}

static int lent_page_is_out(unsigned long page)
{
	return (lent.out[(page - lent.begin) >> 15] & (1 << (((page - lent.begin) >> 12) & 7))) != 0;
}

static int frame_is_lent(unsigned long frame)
{
	return lent.frames && frame >= lent.pool_frames;
}

static unsigned long frame_physical(unsigned long frame)
{
	if (frame_is_lent(frame))
		return frame - lent.pool_frames < lent.frames ? lent.physical[frame - lent.pool_frames] :
			borrowed.entry[frame - lent.pool_frames - lent.frames] & 0xFFFFF000UL;
	if (frames_separate)
		return frames_separate + (frame << 12);
	/* (the large paging: the pool's last pages by its table) */
	if (pool_pages)
		return pool_pages[pool_page_count - 1 - frame];
	return pool_physical + pool_bytes - ((frame + 1) << 12);
}

/* (frame_maximum: not a frame) */
static unsigned long frame_of_physical(unsigned long physical)
{
	if (frames_separate)
		return (physical - frames_separate) >> 12;
	if (pool_pages)
	{
		const unsigned long page = physical >> 12;

		return page < pool_physical_pages && pool_page_of_physical[page] ? pool_page_count - pool_page_of_physical[page] :
			frame_maximum;
	}
	if (lent.frames && physical < 0x04000000UL && lent.frame_of[physical >> 12])
		return lent.pool_frames + lent.frame_of[physical >> 12] - 1;
	if (physical - pool_physical >= pool_bytes)
		return frame_maximum;
	return ((pool_physical + pool_bytes - physical) >> 12) - 1;
}

static void *frame_memory(unsigned long frame)
{
	/* (the large paging: through the pager's own page, under pager_lock, one frame at a time) */
	if (pool_pages || frame_is_lent(frame))
	{
		const unsigned long view = pool_pages ? temp_page : lent.view;

		*pager_pte(view) = frame_physical(frame) | PAGER_PRESENT | PAGER_WRITABLE | PAGER_ACCESSED | PAGER_DIRTY;
		pager_flush_page(view);
		return (void *)view;
	}
	/* (the kernel maps all of memory at 0x80000000, as the pool block itself was given) */
	return (void *)(0x80000000UL | frame_physical(frame));
}

/* IO GUARD: whether the clock must pass over a frame: a file transfer keeps it, or the kernel's own entry for it in its
map at 0x80000000 (the page-frame database: a transfer's lock adds 2 to it, which clears the writable bit) is not
writable, so the pager's copy into it there would fault. Called under pager_lock, from a fault too: counts only. */
static int frame_kernel_busy(unsigned long frame)
{
	unsigned long address;

	/* (the large paging, and a lent frame, are reached through a page of their own) */
	if (pool_pages || frame_is_lent(frame))
		return 0;
	address = 0x80000000UL | frame_physical(frame);
	if (!(*pager_pde(address) & PAGER_PRESENT) || (*pager_pde(address) & PAGER_LARGE))
		return 0;
	return (*pager_pte(address) & (PAGER_PRESENT | PAGER_WRITABLE)) != (PAGER_PRESENT | PAGER_WRITABLE);
}

static int frame_kept(unsigned long frame)
{
	if (frame < sizeof(frame_pins) && frame_pins[frame])
		return 1;
	if (frame_kernel_busy(frame))
	{
		kernel_busy_skips++;
		kernel_busy_frame = frame;
		kernel_busy_entry = *pager_pte(0x80000000UL | frame_physical(frame));
		return 1;
	}
	return 0;
}

static void pager_pause_ms(unsigned long milliseconds)
{
	LARGE_INTEGER wait;

	wait.QuadPart = -(LONGLONG)milliseconds * 10000;
	KeDelayExecutionThread(KernelMode, FALSE, &wait);
}

/* a map's tags placed or converted: the frames change hands, so no transfer may keep one (they are short: up to 3 s);
also the line on frames the kernel held since the last */
static void pager_io_drain(const char *what)
{
	unsigned long waited = 0;
	char text[220];

	while (pins_total && waited < 3000)
	{
		pager_pause_ms(1);
		waited++;
	}
	if (waited)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: %s waited %lu ms for file transfers into the pager's addresses "
			"(%lu pages still kept) (IO GUARD)\n", what, waited, (unsigned long)pins_total);
		nx_print(text);
	}
	if (kernel_busy_skips)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: %lu times the clock passed over a frame the kernel held locked for a "
			"drive's transfer (the last: frame %lu, the kernel's entry %08lx) (IO GUARD)\n", kernel_busy_skips,
			kernel_busy_frame, kernel_busy_entry);
		nx_print(text);
		kernel_busy_skips = 0;
	}
}

/* the pool's memory page at an offset of its window */
static unsigned long pool_memory_at(unsigned long offset)
{
	return pool_pages ? pool_pages[offset >> 12] : pool_physical + offset;
}

/* the bottom: each window page from the start up to the pool's last frames_bytes on its own memory page; from there
to the tags, the hole. With the split on: the bottom's last split_tables bytes of memory at the hole's top instead
([split_end, tags_begin): the manager's tables), the rest of the hole the pager's part of the cache */
static void map_bottom(void)
{
	const unsigned long bottom_end = pool_window + pool_bytes - frames_bytes;
	unsigned long address;

	for (address = pool_window; address < tags_begin; address += 4096)
	{
		volatile unsigned long *entry = pager_pte(address);
		unsigned long memory = 0;

		if (split_active ? address < split_begin : address < bottom_end)
			memory = pool_memory_at(address - pool_window);
		else if (split_active && address >= split_end)
			memory = pool_memory_at((split_begin - pool_window) + (address - split_end));
		if (memory)
		{
			/* (the tables' pages without their accessed bit: the summary counts the ones the manager uses) */
			const unsigned long value = memory | PAGER_PRESENT | PAGER_WRITABLE |
				(split_active && address >= split_end ? 0 : PAGER_ACCESSED | PAGER_DIRTY);

			if ((*entry & 0xFFFFF001UL) != (value & 0xFFFFF001UL))
				*entry = value;
		}
		else
			*entry = 0;
	}
}

/* the split's answers: the first address of the page cache's pager part (0: no split now), for the override of
tag_resource_cache_paging.cpp; whether an address is in that part, for xbox_pool_physical_address (the GPU is never
given a page there: the first few asked about get a line) */
unsigned long xbox_page_cache_memory_end(void)
{
	if (!split_active)
		return 0;
	/* (the large paging: the GPU's pages in the gathered pool's contiguous pieces, not on its last single pages) */
	if (pool_pages)
	{
		const unsigned long back = xbox_pool_single_pages_back();

		if (back > pool_window && back < split_begin)
			return back;
	}
	return split_begin;
}

/* GEOMETRY DRAWN FROM COPIES (64 MB; SMALL_CONSOLE.md). A level whose largest area does not fit has its models' and its
own geometry in the pager's part, as its animations are (the converter marks those pages: tools64/h3x_resources.py
--draw-from-copies), and says in its header how much memory the pages that stay need ("H3XG", KB). What is left between
those and the tables is one block of memory in which the renderer keeps copies of the meshes it draws (render/xr_copies.c).
The block does not change hands before the next map. */
#define COPIES_MARK_AT 0x2FB0
#define COPIES_BEFORE 0x40000UL  /* what the pool gives between here and the page cache's start: 192 KB */
#define COPIES_LEAST 0x400000UL
static unsigned long copies_textures, copies_bytes, copies_serial;

/* the map being loaded, by its header (cache_files.cpp, before xbox_pager_tags_converted) */
void xbox_pager_copies_map(const unsigned char *header)
{
	const unsigned char *mark = header + COPIES_MARK_AT;
	const unsigned long kb = memcmp(mark, "H3XG", 4) ? 0 :
		(unsigned long)mark[4] << 24 | (unsigned long)mark[5] << 16 | (unsigned long)mark[6] << 8 | mark[7];

	copies_textures = kb < 0x10000UL ? ((kb << 10) + 0xFFFFUL) & ~0xFFFFUL : 0;
}

/* the block (0: none), its memory by the kernel's own map; the number changes with every block */
unsigned long xbox_pager_copies(unsigned char **memory, unsigned long *physical, unsigned long *bytes)
{
	if (!split_active || !copies_bytes)
		return 0;
	*physical = pool_memory_at(split_begin - pool_window + split_tables);
	*memory = (unsigned char *)(0x80000000UL | *physical);
	*bytes = copies_bytes;
	return copies_serial;
}

/* the pager's part of the page cache, for the renderer: [*begin, *begin + the answer) */
unsigned long xbox_pager_copies_from(unsigned long *begin)
{
	*begin = split_begin;
	return split_active && copies_bytes ? split_end - split_begin : 0;
}

/* The GPU's pages the split could not place in memory: how many, the largest, the largest free run of memory at the
time (the memory report and the "does not fit" report print them: xbox_pager_split_report) */
static unsigned long refused_pages, refused_largest, refused_free_run;

/* a tag's name, from the map file's own table of names (the header's tag_name_* fields and its first section's
address-to-offset delta, in host order: the release game keeps no names in memory); "?" when it cannot be read */
static void pager_tag_name(const unsigned char *header, unsigned long tag_index, char *out, unsigned long size)
{
	char path[96];
	HANDLE file;
	unsigned char word[4];
	unsigned long count, buffer_at, buffer_size, indices_at, offset;
	long delta;
	DWORD got = 0;

	snprintf(out, size, "?");
	if (!header || !pager_map[0] || size < 2)
		return;
	count = *(const unsigned long *)(header + 0x2b4);
	buffer_at = *(const unsigned long *)(header + 0x2b8);
	buffer_size = *(const unsigned long *)(header + 0x2bc);
	indices_at = *(const unsigned long *)(header + 0x2c0);
	delta = *(const long *)(header + 0x46c);
	if ((tag_index & 0xFFFFUL) >= count)
		return;
	snprintf(path, sizeof(path), "%s.map", pager_map);
	file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return;
	if (SetFilePointer(file, (LONG)(indices_at + delta + 4 * (tag_index & 0xFFFFUL)), NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
		ReadFile(file, word, 4, &got, NULL) && got == 4)
	{
		/* (the file's words are big-endian) */
		offset = ((unsigned long)word[0] << 24) | ((unsigned long)word[1] << 16) | ((unsigned long)word[2] << 8) | word[3];
		if (offset < buffer_size &&
			SetFilePointer(file, (LONG)(buffer_at + delta + offset), NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
			ReadFile(file, out, size - 1, &got, NULL))
			out[got < size ? got : size - 1] = 0;
	}
	CloseHandle(file);
}

/* the override's lines (tag_resource_cache_paging.cpp: its unit has no printf of its own). A refused page of the
GPU's: counted always, a line for the first ones (header non-NULL) naming its tag */
void xbox_page_cache_refused(long page, unsigned long bytes, unsigned long resource, unsigned long group,
	unsigned long tag_index, unsigned long memory_bytes, unsigned long cache_bytes, unsigned long largest_free,
	const void *header)
{
	char text[400], name[160];

	refused_pages++;
	if (bytes > refused_largest)
	{
		refused_largest = bytes;
		refused_free_run = largest_free;
	}
	if (!header)
		return;
	pager_tag_name((const unsigned char *)header, tag_index, name, sizeof(name));
	snprintf(text, sizeof(text), "halo3-xbox: page cache split: A PAGE FOR THE GRAPHICS CHIP DID NOT FIT IN MEMORY: page %ld, "
		"%lu KB, resource %lu of %c%c%c%c %s; the memory part %lu KB of the cache's %lu KB, its largest free run %lu KB "
		"(%lu refused so far)\n", page, bytes / 1024, resource, (int)(group >> 24) & 0xFF, (int)(group >> 16) & 0xFF,
		(int)(group >> 8) & 0xFF, (int)group & 0xFF, name, memory_bytes / 1024, cache_bytes / 1024, largest_free / 1024,
		refused_pages);
	nx_print(text);
}

/* HALO3_XBOX_SPLIT_LIST=1: after each load, a line for each of the page cache's blocks (where, how large, its tag), to
tell which page the pager's busiest addresses belong to */
int xbox_pager_split_list(void)
{
	static int asked, wanted;

	if (!asked)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_SPLIT_LIST");

		asked = 1;
		wanted = setting && setting[0] == '1';
	}
	return wanted;
}

void xbox_page_cache_block_line(unsigned long address, unsigned long bytes, long page, int processor, unsigned long group,
	unsigned long tag_index, const void *header)
{
	char text[260], name[160];

	pager_tag_name((const unsigned char *)header, tag_index, name, sizeof(name));
	snprintf(text, sizeof(text), "halo3-xbox: page cache split: block %08lx-%08lx (%lu KB), page %ld, %s, %c%c%c%c %s\n", address,
		address + bytes - 1, bytes / 1024, page, processor ? "the processor's" : "the GPU's", (int)(group >> 24) & 0xFF,
		(int)(group >> 16) & 0xFF, (int)(group >> 8) & 0xFF, (int)group & 0xFF, name);
	nx_log_quiet(text);
}

/* (h3_seams) After a load: the page cache's memory part in runs of physical memory (the pool's pieces on a console whose
kernel manages 128 MB; one run in the emulator) and the GPU's pages placed so far, inside one run or across a join (no
run had room: the renderer copies those or leaves them out); test: HALO3_XBOX_SEAM_TEST's pretend walls */
void xbox_page_cache_seams_line(int runs, unsigned long largest, unsigned long smallest, long short_runs,
	long placed_inside, long placed_across, unsigned long test_bytes)
{
	char text[320], test[48];

	test[0] = 0;
	if (test_bytes)
		snprintf(test, sizeof(test), " with test walls every %lu KB", test_bytes / 1024);
	snprintf(text, sizeof(text), "halo3-xbox: page cache seams: the memory part is %d run%s of physical memory (the largest "
		"%lu KB, the smallest %lu KB, %ld too short or past the slots)%s; the GPU's pages kept inside one run %ld, placed "
		"ACROSS A JOIN %ld%s\n", runs, runs == 1 ? "" : "s", largest / 1024, smallest / 1024, short_runs, test,
		placed_inside, placed_across, placed_across ? " (the renderer copies those or leaves them out)" : "");
	nx_print(text);
}

/* for the memory report and the "does not fit" report (nx_kernel.c): one line, or "" when nothing was refused */
void xbox_pager_split_report(char *text, unsigned long size)
{
	if (!refused_pages)
	{
		if (size)
			text[0] = 0;
		return;
	}
	snprintf(text, size, "halo3-xbox: %lu pages for the graphics chip did not fit (the page cache split): the largest %lu KB, "
		"the largest free run of memory then %lu KB\n", refused_pages, refused_largest / 1024, refused_free_run / 1024);
}

/* a page of the GPU's refused while a map's required pages loaded: the map does not fit (nx_kernel.c's report, which
stops the game), not a load that succeeded */
void xbox_page_cache_required_refused(unsigned long necessary, unsigned long memory_bytes, long refused)
{
	char text[200];

	snprintf(text, sizeof(text), "halo3-xbox: page cache split: %ld of the map's REQUIRED pages for the graphics chip did not "
		"fit: all of them are %lu KB, its memory %lu KB\n", refused, necessary / 1024, memory_bytes / 1024);
	nx_print(text);
	xbox_map_does_not_fit(necessary, memory_bytes);
}

/* what held the memory then without being a required page of the GPU's, in KB: by the page's reservation */
void xbox_page_cache_required_others(unsigned long processor, const unsigned long *states)
{
	char text[240];

	snprintf(text, sizeof(text), "halo3-xbox: page cache split: in that memory and not required: the processor's pages %lu KB, the "
		"GPU's by reservation 0-6 %lu %lu %lu %lu %lu %lu %lu KB\n", processor, states[0], states[1], states[2], states[3], states[4],
		states[5], states[6]);
	nx_print(text);
}

/* the pages read ahead that were let go before a load (xbox_page_cache_forget_later) */
void xbox_page_cache_forgotten(unsigned long now, unsigned long later, unsigned long memory)
{
	char text[240];

	snprintf(text, sizeof(text), "halo3-xbox: page cache split: %lu KB of graphics pages for later let go: the zone set needs %lu KB "
		"now, the memory is %lu KB\n", later / 1024, now / 1024, memory / 1024);
	nx_print(text);
}

/* the graphics pages moved together before a load (xbox_page_cache_join) */
void xbox_page_cache_joined(unsigned long pages, unsigned long bytes, unsigned long free_run, unsigned long microseconds)
{
	char text[200];

	snprintf(text, sizeof(text), "halo3-xbox: page cache split: %lu graphics pages moved together (%lu KB, %lu ms): %lu KB "
		"free in one run\n", pages, bytes / 1024, microseconds / 1000, free_run / 1024);
	nx_print(text);
}

/* PAGE INDEX FIT: the resource swap could not build its page index (the heap refused it): the converter's marks
place the pages instead, and the pages' byte swap cannot be made (port_resource_swap_page needs the index) */
void xbox_page_cache_index_missing(int marks_present)
{
	MM_STATISTICS statistics;
	char text[260];

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	snprintf(text, sizeof(text), "halo3-xbox: page cache split: NO PAGE INDEX (the heap had no room for it; the kernel's "
		"free memory %lu KB): %s\n", (unsigned long)statistics.AvailablePages * 4, marks_present ?
		"the converter's marks place the pages" : "the map has no marks: every page is placed as the GPU's");
	nx_print(text);
}

void xbox_page_cache_mismatch(long page, int marked, unsigned long resource)
{
	char text[240];

	snprintf(text, sizeof(text), "halo3-xbox: page cache split: PAGE %ld IS %s FOR THE PROCESSOR BY THE CONVERTER, BUT ITS "
		"RESOURCES SAY OTHERWISE (resource %lu): placed by its resources' types; convert the map again\n", page,
		marked ? "MARKED" : "NOT MARKED", resource);
	nx_print(text);
}

void xbox_page_cache_misplaced(long page, unsigned long resource, long cache_page, long memory_pages)
{
	char text[200];

	snprintf(text, sizeof(text), "halo3-xbox: page cache split: A PAGE OF THE GPU'S WAS READ INTO THE PAGER'S PART: page %ld "
		"(resource %lu) at the cache's page %ld, %ld of them memory\n", page, resource, cache_page, memory_pages);
	nx_print(text);
}

void xbox_page_cache_summary(unsigned long memory, unsigned long gpu, unsigned long processor_memory,
	unsigned long free_bytes, unsigned long largest_free, unsigned long pager_part, unsigned long processor_pager,
	unsigned long gpu_pager, long refused, unsigned long buffer, unsigned long buffer_size)
{
	char text[560];
	unsigned long address, tables_used = 0, spilled = 0;

	/* the tables' memory the manager has touched, and the pager's pages past the cache's buffer it touched (its tables
	beyond that memory) */
	for (address = split_end; split_active && address < tags_begin; address += 4096)
		if (*pager_pte(address) & PAGER_ACCESSED)
			tables_used++;
	for (address = (buffer + buffer_size + 4095) & ~4095UL; split_active && address < split_end; address += 4096)
	{
		const unsigned long id = page_id(address);

		if ((*pager_pte(address) & PAGER_PRESENT) || (id && (page_valid[(id - 1) >> 3] & (1 << ((id - 1) & 7)))))
			spilled++;
	}
	snprintf(text, sizeof(text), "halo3-xbox: page cache split: memory %lu KB (the GPU's pages %lu KB, the processor's %lu KB; "
		"free %lu KB, the largest free run %lu KB), the pager's part %lu KB (the processor's pages %lu KB); the GPU's in the "
		"pager's part %lu KB; refused for want of memory %ld; the pager's memory %lu KB; the cache's buffer %08lx-%08lx; "
		"the tables' memory %lu KB, %lu KB of it used, %lu KB of the tables in the pager's part\n", memory / 1024, gpu / 1024,
		processor_memory / 1024, free_bytes / 1024, largest_free / 1024, pager_part / 1024, processor_pager / 1024,
		gpu_pager / 1024, refused, frames_bytes / 1024, buffer, buffer + buffer_size, split_tables / 1024, tables_used * 4,
		spilled * 4);
	nx_print(text);
}

int xbox_pager_gpu_refused(unsigned long address)
{
	if (!split_active || address - split_begin >= split_end - split_begin)
		return 0;
	if (refusals_logged < 8)
	{
		char text[160];

		refusals_logged++;
		snprintf(text, sizeof(text), "halo3-xbox: pager: THE GPU WAS ASKED TO READ THE PAGE CACHE'S PROCESSOR PART at %08lx: "
			"refused (a page of the GPU's placed there?)\n", address);
		nx_log_quiet(text);
	}
	return 1;
}

static int swap_io(int write, unsigned long offset, void *memory, unsigned long bytes)
{
	IO_STATUS_BLOCK io;
	LARGE_INTEGER at;
	NTSTATUS status;

	at.QuadPart = (LONGLONG)offset;
	io.Status = 0;
	io.Information = 0;
	status = write ? NtWriteFile(swap, NULL, NULL, NULL, &io, memory, bytes, &at) :
		NtReadFile(swap, NULL, NULL, NULL, &io, memory, bytes, &at);
	if (NT_SUCCESS(status) && io.Information == bytes)
		return 1;
	/* MAP CHANGE ROOM: a failed swap read or write is a line (the first 16) */
	{
		static unsigned long failures;

		failures++;
		if (failures <= 16)
		{
			char text[200];

			snprintf(text, sizeof(text), "halo3-xbox: pager: swap %s of %lu bytes at %lu FAILED (status %08lx, %lu bytes "
				"done; %lu so far)\n", write ? "write" : "read", bytes, offset, (unsigned long)status,
				(unsigned long)io.Information, failures);
			nx_log_quiet(text);
		}
	}
	return 0;
}

/* (at passive level, outside a fault: the first block or the first paged map) */
static int swap_open(void)
{
	FILE_END_OF_FILE_INFORMATION end;
	IO_STATUS_BLOCK io;
	extern const char *xbox_utility_root(void);
	const char *root;
	int attempt;

	if (swap != INVALID_HANDLE_VALUE)
		return 1;
	lent.code_at = PAGER_BLOCKS + (pool_extra ? XBOX_WINDOW_END - paged_base : PAGER_EXTRA);
	end.EndOfFile.QuadPart = (LONGLONG)lent.code_at + (LENT_CODE_PAGES << 12);
	/* (the file is about 100 MB: the title's data folder first, T: on E:, since the utility drive's 750 MB hold the
	console's map cache; a drive that cannot make it that long is passed over) */
	for (attempt = 0; attempt < 2; attempt++)
	{
		NTSTATUS status;

		if (attempt == 0)
			snprintf(swap_path, sizeof(swap_path), "T:\\halo3x.swp");
		else
		{
			/* beside the game's folder on the utility drive, not in it: the game empties its folder when it mounts it */
			root = xbox_utility_root();
			snprintf(swap_path, sizeof(swap_path), "%c:\\halo3x.swp", root && root[0] && root[1] == ':' ? root[0] : 'Z');
		}
		swap = CreateFileA(swap_path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS,
			FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING, NULL);
		if (swap == INVALID_HANDLE_VALUE)
			continue;
		memset(&io, 0, sizeof(io));
		status = NtSetInformationFile(swap, &io, &end, sizeof(end), FileEndOfFileInformation);
		if (NT_SUCCESS(status) && attempt == 0)
			DeleteFileA("Z:\\halo3x.swp"); /* (an older build's, 84 MB the map cache can use) */
		if (NT_SUCCESS(status) || attempt == 1)
			return 1;
		CloseHandle(swap);
		swap = INVALID_HANDLE_VALUE;
		DeleteFileA(swap_path);
	}
	return 0;
}

/* the fault entry: a gate of ours for the page fault, in front of the kernel's */
__attribute__((naked)) static void pager_fault_entry(void)
{
	__asm__ __volatile__(
		"pushl %eax\n\t"
		"movl %cr2, %eax\n\t"
		"subl _xbox_pager_range_begin, %eax\n\t"
		"cmpl _xbox_pager_range_size, %eax\n\t"
		"jae 1f\n\t"
		"pushl %ecx\n\t"
		"pushl %edx\n\t"
		"leal 12(%esp), %eax\n\t"
		"pushl %eax\n\t"
		"movl %cr2, %eax\n\t"
		"pushl %eax\n\t"
		"cld\n\t"
		"call _xbox_pager_fault\n\t"
		"addl $8, %esp\n\t"
		"popl %edx\n\t"
		"popl %ecx\n\t"
		"testl %eax, %eax\n\t"
		"jz 1f\n\t"
		"popl %eax\n\t"
		"addl $4, %esp\n\t"
		"iret\n"
		"1:\n\t"
		"popl %eax\n\t"
		"jmp *_xbox_pager_chain\n\t");
}

struct gate_register
{
	unsigned short limit;
	unsigned long base;
} __attribute__((packed));

static void gate_write(unsigned long low, unsigned long high)
{
	struct gate_register idt;
	volatile unsigned long *gate;
	unsigned long flags, control;

	__asm__ __volatile__("sidt %0" : "=m"(idt));
	gate = (volatile unsigned long *)(idt.base + 14 * 8);
	__asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
	/* (the kernel's pages may be read-only to the processor: write protection off for the two words) */
	__asm__ __volatile__("movl %%cr0, %0" : "=r"(control));
	if (control & 0x10000UL)
		__asm__ __volatile__("movl %0, %%cr0" : : "r"(control & ~0x10000UL) : "memory");
	gate[0] = low;
	gate[1] = high;
	if (control & 0x10000UL)
		__asm__ __volatile__("movl %0, %%cr0" : : "r"(control) : "memory");
	__asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
}

static void lent_page_in(unsigned long page, unsigned long physical, unsigned long fill)
{
	unsigned long *at = (unsigned long *)page, count = 1024;

	*pager_pte(page) = physical | lent.flags;
	pager_flush_page(page);
	/* (no vector register: the fault may be anywhere) */
	__asm__ __volatile__("cld\n\trep stosl" : "+D"(at), "+c"(count) : "a"(fill) : "memory", "cc");
	lent.out[(page - lent.begin) >> 15] &= (unsigned char)~(1 << (((page - lent.begin) >> 12) & 7));
}

/* a restart (interrupts off): every page of the image that is out has memory again, as many as were lent; the tags and
blocks that were in it lose it, and whoever still touches them waits in the exception handler (nx_restarting) */
static void lent_back(void)
{
	unsigned long frame, page;

	if (!lent.physical)
		return;
	for (frame = 0; frame < lent.frames; frame++)
		if (lent.physical[frame] && frame_owner[lent.pool_frames + frame])
			*pager_pte(page_address(frame_owner[lent.pool_frames + frame])) = 0;
	pager_flush_all();
	for (page = 0; page < lent.size >> 12; page++)
	{
		if (!(lent.out[page >> 3] & (1 << (page & 7))))
			continue;
		while (lent.top && !lent.physical[lent.top - 1])
			lent.top--;
		if (!lent.top)
			break;
		/* (code: breakpoints, so that a thread that runs it waits as well) */
		lent_page_in(lent.begin + (page << 12), lent.physical[--lent.top], page_is_lent_code(lent.begin + (page << 12)) ?
			0xCCCCCCCCUL : 0);
	}
	lent.frames = 0;
}

static void NTAPI pager_shutdown_notification(PHAL_SHUTDOWN_REGISTRATION registration)
{
	(void)registration;
	unsigned long flags;

	/* the kernel's own gate back, before this program's code is gone; the program's lent pages first */
	nx_restarting();
	__asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
	lent_back();
	xbox_pager_range_size = 0;
	if (entry_installed)
		gate_write(gate_low, gate_high);
	__asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
}

static void install_fault_entry(void)
{
	struct gate_register idt;
	const volatile unsigned long *gate;
	const unsigned long handler = (unsigned long)pager_fault_entry;
	char text[224];

	if (entry_installed)
		return;
	__asm__ __volatile__("sidt %0" : "=m"(idt));
	gate = (const volatile unsigned long *)(idt.base + 14 * 8);
	gate_low = gate[0];
	gate_high = gate[1];
	xbox_pager_chain = (gate_low & 0xFFFFUL) | (gate_high & 0xFFFF0000UL);
	pager_shutdown.NotificationRoutine = pager_shutdown_notification;
	pager_shutdown.Priority = 200;
	HalRegisterShutdownNotification(&pager_shutdown, TRUE);
	/* every fault from the block area to the window's end comes to the C side, which takes its own */
	/* (without blocks: from the split's lowest page, the frames' most below the extra addresses) */
	xbox_pager_range_begin = block_base ? block_base : paged_base;
	xbox_pager_range_size = XBOX_WINDOW_END - xbox_pager_range_begin;
	gate_write((gate_low & 0xFFFF0000UL) | (handler & 0xFFFFUL), (handler & 0xFFFF0000UL) | (gate_high & 0xFFFFUL));
	entry_installed = 1;
	{
		HANDLE thread = nx_create_thread(16 * 1024, pager_report_thread, NULL, 0, NULL);

		if (thread)
			SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
	}
	{
		/* (cr0's write protection bit says whether a read-only page stops this program's writes: kernel mode) */
		unsigned long control;

		__asm__ __volatile__("movl %%cr0, %0" : "=r"(control));
		snprintf(text, sizeof(text), "halo3-xbox: pager: the page fault's gate is ours (%08lx; the kernel's %08lx, gate words %08lx "
			"%08lx, IDT at %08lx; cr0 %08lx)\n", handler, xbox_pager_chain, gate_low, gate_high, idt.base, control);
	}
	nx_print(text);
}

/* nx_kernel.c: the pool's window [window, END) over memory [physical, physical + bytes), extra bytes of addresses at
its top and the block area's PAGER_BLOCKS at blocks (0: none) below it; their page tables are there and empty */
void xbox_pager_pool(unsigned long window, unsigned long physical, unsigned long bytes, unsigned long extra,
	unsigned long blocks)
{
	const char *setting;
	unsigned long page;
	char text[256];

	pool_window = window;
	pool_physical = physical;
	pool_bytes = bytes;
	pool_extra = extra;
	extra_base = XBOX_WINDOW_END - extra;
	/* the large paging (a console of 128 MB: no physical base, the pool's pages wherever they are): the pool's pages by
	their window entries, which the kernel layer just made */
	large_paging = extra && !physical;
	frames_most = large_paging ? PAGER_FRAMES_MAXIMUM_LARGE : PAGER_FRAMES_MAXIMUM;
	if (large_paging)
	{
		unsigned long page, highest = 0;

		pool_page_count = bytes >> 12;
		pool_pages = calloc(pool_page_count, sizeof(*pool_pages));
		for (page = 0; pool_pages && page < pool_page_count; page++)
		{
			pool_pages[page] = *pager_pte(window + (page << 12)) & 0xFFFFF000UL;
			if (pool_pages[page] > highest)
				highest = pool_pages[page];
		}
		pool_physical_pages = (highest >> 12) + 1;
		pool_page_of_physical = calloc(pool_physical_pages, sizeof(*pool_page_of_physical));
		for (page = 0; pool_page_of_physical && page < pool_page_count; page++)
			pool_page_of_physical[pool_pages[page] >> 12] = (unsigned short)(page + 1);
		bulk_bounce = MmAllocateContiguousMemoryEx(0x10000UL, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
		snprintf(text, sizeof(text), "halo3-xbox:   the large paging (HALO3_XBOX_LARGE_PAGING): %lu pool pages, the highest at physical "
			"%08lx; the view page at %08lx; %s\n", pool_page_count, highest, temp_page,
			pool_pages && pool_page_of_physical && bulk_bounce && temp_page ? "ready" : "NO MEMORY FOR ITS TABLES");
		nx_print(text);
	}
	/* (with the split the ids start the frames' most below the extra addresses: the hole starts there at the lowest) */
	paged_base = extra && split_wanted && extra_base - window >= frames_most ? extra_base - frames_most : extra_base;
	block_base = blocks;
	tags_begin = XBOX_WINDOW_END;
	tags_bytes = 0;
	setting = port_xbox_getenv("HALO3_XBOX_SPLIT_TABLES_KB");
	split_tables = (setting && setting[0] >= '1' && setting[0] <= '9' ? strtoul(setting, NULL, 10) << 10 :
		less_missing(PAGER_SPLIT_TABLES_DEFAULT_KB << 10, PAGER_TABLES_SHORT, PAGER_MEMORY_LEAST - PAGER_MEMORY_SHORT)) & ~0xFFFFUL;
	RtlInitializeCriticalSection(&pager_lock);
	/* (whatever read the code before, the loader's check of it: what has run from here on is what counts) */
	for (page = LENT_IMAGE_BASE; extra && !large_paging && page < LENT_IMAGE_BASE + (LENT_CODE_PAGES << 12); page += 4096)
		if (page_is_lent_code(page) && (*pager_pde(page) & (PAGER_PRESENT | PAGER_LARGE)) == PAGER_PRESENT)
			__sync_fetch_and_and(pager_pte(page), ~PAGER_ACCESSED);
	pager_flush_all();
	setting = port_xbox_getenv("HALO3_XBOX_TAG_WRITE_KB");
	if (setting && setting[0] >= '0' && setting[0] <= '9')
		write_pages = strtoul(setting, NULL, 10) / 4;
	write_pages = write_pages < 1 ? 1 : write_pages > PAGER_READ_MAXIMUM_PAGES ? PAGER_READ_MAXIMUM_PAGES : write_pages;
	write_buffer = MmAllocateContiguousMemoryEx(write_pages << 12, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
	setting = port_xbox_getenv("HALO3_XBOX_TAG_READ_KB");
	if (setting && setting[0] >= '0' && setting[0] <= '9')
		read_pages = strtoul(setting, NULL, 10) / 4;
	if (read_pages < 1)
		read_pages = 1;
	if (read_pages > PAGER_READ_MAXIMUM_PAGES)
		read_pages = PAGER_READ_MAXIMUM_PAGES;
	/* (the large paging reads only through it: a frame may be a page the kernel's map does not reach) */
	if (read_pages > 1 || large_paging)
		read_buffer = MmAllocateContiguousMemoryEx(read_pages << 12, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
	/* the frames: on a console of 64 MB the pool's last pages, the blocks' own for good; on a larger one (no extra
	addresses: the blocks alone) a block of their own in the low 64 MB, 1 MB by default */
	setting = port_xbox_getenv("HALO3_XBOX_BLOCK_MEMORY_KB");
	block_frames = (setting && setting[0] >= '1' && setting[0] <= '9' ? strtoul(setting, NULL, 10) :
		extra && !large_paging ? PAGER_BLOCK_MEMORY_DEFAULT_KB : PAGER_BLOCK_MEMORY_LARGE_KB) >> 2;
	block_frames = (block_frames + 15) & ~15UL;
	if (extra)
		frame_maximum = bytes >> 12;
	else
	{
		void *frames = block_base ? MmAllocateContiguousMemoryEx(block_frames << 12, 0, XBOX_PHYSICAL_HIGHEST, 4096,
			PAGE_READWRITE) : NULL;

		frames_separate = frames ? MmGetPhysicalAddress(frames) : 0;
		frame_maximum = frames ? block_frames : 0;
	}
	frame_owner = frame_maximum ? calloc(frame_maximum, sizeof(*frame_owner)) : NULL;
	if (!frame_owner)
	{
		block_base = 0;
		block_frames = 0;
	}
	frame_count = block_frames;
	frames_bytes = frame_count << 12;
	if (extra)
	{
		map_bottom();
		pager_flush_all();
	}
	if (extra)
		snprintf(text, sizeof(text), "halo3-xbox:   the pager (nx_pager.c): %lu KB of addresses at %08lx-%08lx for the tags, %lu KB at "
			"%08lx for blocks moved out of the pool, %lu KB of the pool's memory for those blocks' pages "
			"(HALO3_XBOX_TAG_PAGING=0: none)\n", extra / 1024, extra_base, XBOX_WINDOW_END - 1, block_base ? PAGER_BLOCKS / 1024 : 0,
			block_base, frames_bytes / 1024);
	else
		snprintf(text, sizeof(text), "halo3-xbox:   the pager (nx_pager.c): %lu KB of addresses at %08lx for blocks moved out of the pool, "
			"%lu KB of memory at physical %08lx for their pages (HALO3_XBOX_PAGED_BLOCKS=0: none)\n",
			block_base ? PAGER_BLOCKS / 1024 : 0, block_base, frames_bytes / 1024, frames_separate);
	nx_print(text);
}

/* the blocks taken, each at the same addresses whenever it is made again (the per-map ones: stage 4), its old pages
wiped then */
#define PAGER_SLOTS 8
static struct
{
	const char *what;
	unsigned long address, size;
} slots[PAGER_SLOTS];
static int slot_count;
/* the next block of the pool of at least this size is this one (its owner says so: xbox_pager_announce) */
static const char *announced_what;
static unsigned long announced_size;

void xbox_pager_announce(const char *what, unsigned long size)
{
	announced_what = block_base ? what : NULL;
	announced_size = size;
}

/* a block's pages out of memory and forgotten: the next touch of each is a page of zeros */
static void pager_discard(unsigned long address, unsigned long size)
{
	unsigned long at;

	RtlEnterCriticalSection(&pager_lock);
	for (at = address; at < address + size; at += 4096)
	{
		volatile unsigned long *entry = pager_pte(at);
		const unsigned long id = page_id(at);

		if (*entry & PAGER_PRESENT)
		{
			const unsigned long frame = frame_of_physical(*entry & 0xFFFFF000UL);

			if (frame < frame_maximum && frame_owner[frame] == id)
				frame_owner[frame] = 0;
			*entry = 0;
			pager_flush_page(at);
		}
		if (id)
			page_valid[(id - 1) >> 3] &= (unsigned char)~(1 << ((id - 1) & 7));
	}
	RtlLeaveCriticalSection(&pager_lock);
}

/* the override of physical_memory_map.cpp, at each block the pool is asked for: a block the pager takes gets
addresses in the block area instead of the stage's (NULL: the stage's, as always). Taken: the network's heap (the
large block of network_memory_initialize; its views, 64 KB, stay), the network's shared world (the large block of
network_memory_shared_initialize, made again with each map), and what an owner announces (a game's interface pool:
user_interface_memory.cpp). */
extern void network_memory_initialize(void);
extern void network_memory_shared_initialize(void);

void *xbox_pager_relocate(unsigned long size, long stage, void *caller)
{
	const unsigned long from = (unsigned long)caller;
	const char *what = NULL;
	unsigned long address;
	char text[200];
	int slot;

	if (!block_base)
		return NULL;
	if (announced_what && size >= announced_size)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_PAGED_RUNTIME");

		what = announced_what;
		announced_what = NULL;
		if (!strcmp(what, "the runtime state") && setting && setting[0] == '0')
			return NULL;
	}
	else if (stage == 1 && from - (unsigned long)network_memory_initialize < 0x400UL && size >= 0x40000UL)
		what = "the network's heap";
	else if (from - (unsigned long)network_memory_shared_initialize < 0x400UL && size >= 0x40000UL)
		what = "the network's shared world";
	if (!what)
		return NULL;
	/* (on a larger console the network's two stay unless HALO3_XBOX_PAGED_BLOCKS=1) */
	if (!pool_extra && blocks_wanted == 1 && !strncmp(what, "the network", 11))
		return NULL;
	size = (size + 0xFFFFUL) & ~0xFFFFUL;
	for (slot = 0; slot < slot_count; slot++)
	{
		if (slots[slot].what == what && size <= slots[slot].size)
		{
			pager_discard(slots[slot].address, slots[slot].size);
			return (void *)slots[slot].address;
		}
	}
	if (slot_count == PAGER_SLOTS || block_used + size > PAGER_BLOCKS || !swap_open())
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: %s (%lu KB) stays in the pool: %s\n", what, size / 1024,
			slot_count == PAGER_SLOTS || block_used + size > PAGER_BLOCKS ? "the block area is full" : "no swap file");
		nx_print(text);
		return NULL;
	}
	address = block_base + block_used;
	block_used += size;
	slots[slot_count].what = what;
	slots[slot_count].address = address;
	slots[slot_count++].size = size;
	install_fault_entry();
	snprintf(text, sizeof(text), "halo3-xbox: pager: %s, %lu KB, is out of the pool's memory at %08lx (paged, from %s)\n", what,
		size / 1024, address, swap_path);
	nx_print(text);
	return (void *)address;
}

/* the memory a map's tags could have for their load: from the stage's free part to the blocks' frames */
static unsigned long room_from(unsigned long free_begin)
{
	const unsigned long end = pool_window + pool_bytes - (block_frames << 12);

	return free_begin < end ? end - free_begin : 0;
}

static unsigned long pager_room_kept, free_begin_kept;
/* (night camp 05) the last map's pages found in the blocks' frames at a map change, and evictions whose page's entry
maps another frame or memory now: both are logged at the next map change */
static unsigned long stale_dropped, stale_skipped;

unsigned long xbox_pager_room(void)
{
	return pager_room_kept;
}

/* the map being loaded has more tags than memory: paged from the first byte (above). Its file is read in pieces the
frames can hold (cache_files.cpp) */
static int load_paged;

int xbox_pager_load_paged(void)
{
	return load_paged;
}

/* a neighbour of the page being written back that can go with it: in a frame of its own, written to since the swap file
had it, and in no transfer */
static int page_joins_write(unsigned long id, unsigned long address)
{
	unsigned long entry, frame;

	/* (page_id is 0 past the window's end, where there is no page table to look in) */
	if (!id || page_id(address) != id || (!pager_paged && page_is_tag(id)))
		return 0;
	entry = *pager_pte(address);
	if ((entry & (PAGER_PRESENT | PAGER_DIRTY)) != (PAGER_PRESENT | PAGER_DIRTY))
		return 0;
	frame = frame_of_physical(entry & 0xFFFFF000UL);
	return frame < frame_count && frame_owner[frame] == id && !frame_kept(frame);
}

/* the page (out of its address already, in this frame) and the neighbours that can go with it, into the swap file; under
pager_lock */
static int pages_write(unsigned long frame, unsigned long id, unsigned long address)
{
	unsigned long first = id, count = 1, index;
	int written;

	/* (no buffer: the page alone, from its frame, if the drive can read that) */
	if (!write_buffer)
		written = !pool_pages && !frame_is_lent(frame) && swap_io(1, (id - 1) << 12, frame_memory(frame), 4096);
	else
	{
		while (count < write_pages && page_joins_write(first - 1, address - ((id - first + 1) << 12)))
			first--, count++;
		while (count < write_pages && page_joins_write(first + count, address + ((first + count - id) << 12)))
			count++;
		for (index = 0; index < count; index++)
		{
			volatile unsigned long *entry = pager_pte(address + ((first + index - id) << 12));
			unsigned long from = frame;

			if (first + index != id)
			{
				/* (the mark off before the copy: a write from here on marks the page again, and it goes out again) */
				__sync_fetch_and_and(entry, ~PAGER_DIRTY);
				pager_flush_page(address + ((first + index - id) << 12));
				from = frame_of_physical(*entry & 0xFFFFF000UL);
			}
			/* (through its frame: a look at the page itself would mark it as used) */
			memcpy(write_buffer + (index << 12), frame_memory(from), 4096);
		}
		written = swap_io(1, (first - 1) << 12, write_buffer, count << 12);
	}
	for (index = first; index < first + count; index++)
	{
		if (written)
			page_valid[(index - 1) >> 3] |= (unsigned char)(1 << ((index - 1) & 7));
		else if (index != id)
			__sync_fetch_and_or(pager_pte(address + ((index - id) << 12)), PAGER_DIRTY);
	}
	if (written)
	{
		writes_total++;
		writes_line++;
		pages_written_total += count;
	}
	return written;
}

/* a page out of its frame: written back first if its dirty bit says it was written (0: it could not be, and stays) */
static void pager_census_touch(unsigned long id);

static int frame_evict(unsigned long frame)
{
	const unsigned long id = frame_owner[frame], address = page_address(id);
	volatile unsigned long *entry = pager_pte(address);
	unsigned long flags, old;

	/* (night camp 05) an owner whose address another frame or memory has now is stale (a map change): forget it and
	leave the entry, and the swap file's copy, alone */
	if ((*entry & PAGER_PRESENT) && frame_of_physical(*entry & 0xFFFFF000UL) != frame)
	{
		frame_owner[frame] = 0;
		stale_skipped++;
		return 1;
	}
	/* out, with no other thread between the look and the removal */
	__asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
	old = __sync_lock_test_and_set(entry, 0UL);
	pager_flush_page(address);
	__asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
	if (old & PAGER_ACCESSED)
	{
		used_evicted++;
		pager_census_touch(id);
	}
	if ((old & PAGER_DIRTY) && !pages_write(frame, id, address))
	{
		*entry = old;
		return 0;
	}
	frame_owner[frame] = 0;
	return 1;
}

/* BUILD 75: every map's load counts here. What keeps pointers into a map's tags or page cache from frame to frame
(the renderer's particle looks hold texture headers) lets them go when the count moves on. */
static volatile unsigned long map_generation;

unsigned long xbox_map_generation(void)
{
	return map_generation;
}

/* that map's path on the disc, without its ".map" (xr_cubes.c finds the file beside it) */
const char *xbox_map_path(void)
{
	return pager_map;
}

void xbox_pager_borrowed_back(const char *why);

/* a map's load begins, under pager_lock, its frames emptied: every lent page is the reserve's */
static void lent_frames_off(void)
{
	unsigned long from, to = 0, flags;

	if (!lent.frames)
		return;
	/* (before the list is packed: a page of frame_pins may be lent itself, and its return takes the list's last. Done
	between the packing and the new top, that memory stayed on the list and went to a second page of the program too:
	transfers' pages were not kept, and a save on the 64 MB console stopped the kernel) */
	memset(frame_pins + lent.pool_frames, 0, lent.frames);
	__asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
	for (from = 0; from < lent.top; from++)
	{
		if (lent.physical[from])
		{
			lent.frame_of[lent.physical[from] >> 12] = 0;
			lent.physical[to++] = lent.physical[from];
		}
	}
	lent.top = to;
	lent.frames = lent.given = 0;
	frame_count = lent.pool_frames;
	__asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
}

/* a map's tags have their block [tags, END), and the stage's free part starts at free_begin: every tag page in memory
for the load. 0: there is not memory enough for that. */
int xbox_pager_tags_placed(void *tags, unsigned long size, void *free_begin, const char *path)
{
	unsigned long frame, page, pages;

	map_generation++;
	snprintf(pager_map, sizeof(pager_map), "%s", path ? path : "a map");
	/* MAP CHANGE ROOM: the C heap gives back what the last map left unused */
	nx_heap_room(path ? path : "a map");
	if (!pool_extra)
		return 1;
	(void)size;
	pager_io_drain("a map's tags placed");
	xbox_pager_borrowed_back("a map");
	RtlEnterCriticalSection(&pager_lock);
	/* the last map's paging off; a late touch of its tags is then the kernel's fault, not a stale frame (its page cache's
	pager part too: the frames below drop its pages, as the tags') */
	pager_paged = 0;
	split_active = 0;
	free_begin_kept = (unsigned long)free_begin;
	/* (night camp 05) the blocks' own frames too: the clock gives any page any frame, so one of them may hold a page of
	the last map (a tag, or one of its page cache's pager part), dead now as the others. Left there, its owner outlived
	the map, and the clock's eviction of the frame emptied the entry of that old address, whatever the new map had
	there (Sierra 117 -> Crow's Nest: the split tables' memory, and an access violation in the resource manager's
	initialize_for_new_map) */
	for (frame = 0; frame < block_frames && frame < frame_count; frame++)
	{
		const unsigned long id = frame_owner[frame];
		volatile unsigned long *entry;

		if (id <= PAGER_BLOCK_PAGES)
			continue;
		entry = pager_pte(page_address(id));
		if ((*entry & PAGER_PRESENT) && frame_of_physical(*entry & 0xFFFFF000UL) == frame)
			*entry = 0;
		frame_owner[frame] = 0;
		stale_dropped++;
	}
	/* every frame past the blocks' own emptied: the last map's tags (dead now) and blocks' pages the clock put there
	(written back) */
	for (frame = block_frames; frame < frame_count; frame++)
	{
		if (!frame_owner[frame])
			continue;
		if (frame_owner[frame] <= PAGER_BLOCK_PAGES && !frame_evict(frame))
			nx_print("halo3-xbox: pager: A BLOCK'S PAGE COULD NOT BE WRITTEN TO THE SWAP FILE: its contents are lost\n");
		if (frame_owner[frame])
			*pager_pte(page_address(frame_owner[frame])) = 0;
		frame_owner[frame] = 0;
	}
	lent_frames_off();
	/* the last map's tag pages that were out: the swap file's copies are stale from here */
	memset(page_valid + PAGER_BLOCK_PAGES / 8, 0, sizeof(page_valid) - PAGER_BLOCK_PAGES / 8);
	tags_begin = (unsigned long)tags;
	tags_bytes = XBOX_WINDOW_END - tags_begin;
	pager_room_kept = room_from((unsigned long)free_begin);
	load_paged = 0;
	if (tags_bytes > pager_room_kept || tags_begin < extra_base || ((block_frames << 12) + tags_bytes) >> 12 > frame_maximum)
	{
		load_paged = pager_mode && split_wanted && !large_paging && tags_begin >= extra_base &&
			pager_room_kept > 2 * PAGER_LOAD_TABLES && swap_open();
		if (load_paged)
		{
			frames_bytes = (block_frames << 12) + ((pager_room_kept - PAGER_LOAD_TABLES) & ~0xFFFFUL);
			if (frames_bytes > sizeof(frame_pins) << 12)
				frames_bytes = sizeof(frame_pins) << 12;
			frame_count = frames_bytes >> 12;
			map_bottom();
			for (page = tags_begin; page < XBOX_WINDOW_END; page += 4096)
				*pager_pte(page) = 0;
			pager_flush_all();
			pager_paged = 1;
		}
		RtlLeaveCriticalSection(&pager_lock);
		if (load_paged)
		{
			char text[200];

			install_fault_entry();
			snprintf(text, sizeof(text), "halo3-xbox: pager: %s: %lu KB of tags, %lu KB of memory: paged from the first byte, "
				"%lu KB of frames for the load\n", pager_map, tags_bytes / 1024, pager_room_kept / 1024, frames_bytes / 1024);
			nx_print(text);
		}
		return load_paged;
	}
	/* page i of the tags in the frame (blocks' + tags' frames) - 1 - i: one ascending run, just below the blocks' */
	frames_bytes = (block_frames << 12) + tags_bytes;
	frame_count = frames_bytes >> 12;
	pages = tags_bytes >> 12;
	map_bottom();
	for (page = 0; page < pages; page++)
	{
		frame = frame_count - 1 - page;
		frame_owner[frame] = (unsigned short)page_id(tags_begin + (page << 12));
		*pager_pte(tags_begin + (page << 12)) = frame_physical(frame) | PAGER_PRESENT | PAGER_WRITABLE | PAGER_ACCESSED |
			PAGER_DIRTY;
	}
	pager_flush_all();
	RtlLeaveCriticalSection(&pager_lock);
	if (stale_dropped || stale_skipped)
	{
		char text[160];

		snprintf(text, sizeof(text), "halo3-xbox: pager: %lu pages of the last map in the blocks' frames dropped, %lu stale "
			"evictions skipped (night camp 05)\n", stale_dropped, stale_skipped);
		nx_print(text);
		stale_dropped = stale_skipped = 0;
	}
	return 1;
}

/* the conversion's working tables: the part of [begin, begin + size) that is memory */
unsigned long xbox_pager_scratch(void *begin, unsigned long size)
{
	const unsigned long bottom_end = pool_window + pool_bytes - frames_bytes, from = (unsigned long)begin;

	if (!pool_extra)
		return size;
	if (from >= bottom_end)
		return 0;
	return size < bottom_end - from ? size : bottom_end - from;
}

/* BUILD 76: whether the map placed last is a campaign level: its file's name starts with a digit (005_intro ...
130_epilogue; the multiplayer maps and the main menu are words) */
int xbox_campaign_map(void)
{
	const char *name = pager_map, *at;

	for (at = pager_map; *at; at++)
		if (*at == '\\' || *at == '/' || *at == ':')
			name = at + 1;
	return *name >= '0' && *name <= '9';
}

/* a map's own tag memory, KB, from HALO3_XBOX_TAG_MEMORY_MAPS ("snowbound=3456 guardian=6144 ...": what the converter
(port/xbox/converter/recipes.py) worked out each map's graphics pages leave free); 0: the map is not in the list */
unsigned long xbox_map_memory_kb(const char *list, const char *path)
{
	const char *name = path, *at;
	unsigned long length;

	for (at = path; *at; at++)
		if (*at == '\\' || *at == '/' || *at == ':')
			name = at + 1;
	length = strlen(name);
	for (at = list; at && *at && length; at = strchr(at, ' '))
	{
		while (*at == ' ')
			at++;
		if (!_strnicmp(at, name, length) && at[length] == '=')
			return strtoul(at + length + 1, NULL, 10);
	}
	return 0;
}

static int lent_page_in_transfer(unsigned long page)
{
	int index;

	for (index = 0; index < LENT_TRANSFERS; index++)
		if (page + 4096 > lent_transfers[index].begin && page < lent_transfers[index].end)
			return 1;
	return 0;
}

extern int xbox_released_take(unsigned long *from, unsigned long *to); /* nx_kernel.c */

/* a page of the image out of its address, its memory lent; interrupts off */
static void lent_page_out(unsigned long page)
{
	volatile unsigned long *entry = pager_pte(page);

	lent.physical[lent.top++] = *entry & 0xFFFFF000UL;
	*entry = 0;
	pager_flush_page(page);
	lent.out[(page - lent.begin) >> 15] |= (unsigned char)(1 << (((page - lent.begin) >> 12) & 7));
}

/* a page of the lent code there again, filled before any thread can run it, in memory taken from the reserve's end;
under pager_lock */
static int lent_code_place(unsigned long page, const void *code)
{
	unsigned long physical = 0;

	__asm__ __volatile__("cli" : : : "memory");
	if (lent.top > lent.frames)
		physical = lent.physical[--lent.top];
	__asm__ __volatile__("sti" : : : "memory");
	if (!physical)
		return 0;
	*pager_pte(lent.view) = physical | PAGER_PRESENT | PAGER_WRITABLE | PAGER_ACCESSED | PAGER_DIRTY;
	pager_flush_page(lent.view);
	memcpy((void *)lent.view, code, 4096);
	__asm__ __volatile__("cli" : : : "memory");
	*pager_pte(page) = physical | lent.code_flags | PAGER_ACCESSED;
	pager_flush_page(page);
	lent.out[(page - lent.begin) >> 15] &= (unsigned char)~(1 << (((page - lent.begin) >> 12) & 7));
	__asm__ __volatile__("sti" : : : "memory");
	return 1;
}

/* the code of the kind of game that loads, back before it runs; under pager_lock, with no frames lent yet */
static void code_of_kind_back(int kind)
{
	unsigned long page, run, index;

	for (page = LENT_IMAGE_BASE; page < LENT_IMAGE_BASE + (LENT_CODE_PAGES << 12); page += run << 12)
	{
		for (run = 0; run < write_pages && page_is_code(page + (run << 12), kind) && lent_page_is_out(page + (run << 12)); run++)
			;
		if (!run)
		{
			run = 1;
			continue;
		}
		if (!swap_io(0, lent.code_at + page - LENT_IMAGE_BASE, write_buffer, run << 12))
			return;
		for (index = 0; index < run; index++)
			if (lent_code_place(page + (index << 12), write_buffer + (index << 12)))
				lent.code_out--;
	}
}

/* (code that never ran, or that only the other kind of game runs: of that, after a map of the same kind as this one, what
ran all the same stays) */
static int code_can_go(unsigned long page, int other, int changed)
{
	return (page_is_code(page, CODE_NEVER_RAN) || page_is_code(page, other)) &&
		(*pager_pde(page) & (PAGER_PRESENT | PAGER_LARGE)) == PAGER_PRESENT && (*pager_pte(page) & PAGER_PRESENT) &&
		(!(*pager_pte(page) & PAGER_ACCESSED) || (changed && page_is_code(page, other)));
}

/* the code that has not run since the start or that this kind of game does not run, to the swap file and out of memory;
under pager_lock */
static void lend_code(void)
{
	static int last_kind = -1;
	const int kind = xbox_campaign_map() ? CODE_CAMPAIGN : CODE_OTHERS;
	const int other = kind == CODE_CAMPAIGN ? CODE_OTHERS : CODE_CAMPAIGN;
	const int changed = kind != last_kind;
	const char *setting = port_xbox_getenv("HALO3_XBOX_LEND_CODE");
	unsigned long page, run, index;

	if ((setting && setting[0] == '0') || !swap_open())
		return;
	last_kind = kind;
	code_of_kind_back(kind);
	for (page = LENT_IMAGE_BASE; page < LENT_IMAGE_BASE + (LENT_CODE_PAGES << 12); page += run << 12)
	{
		for (run = 0; run < write_pages && lent.top + run < LENT_MAXIMUM && code_can_go(page + (run << 12), other, changed); run++)
			;
		if (!run)
		{
			run = 1;
			continue;
		}
		memcpy(write_buffer, (const void *)page, run << 12);
		if (!swap_io(1, lent.code_at + page - LENT_IMAGE_BASE, write_buffer, run << 12))
			return;
		for (index = 0; index < run; index++)
		{
			/* (locked for good, as the zeroes' below) */
			MmLockUnlockBufferPages((PVOID)(page + (index << 12)), 4096, FALSE);
			lent.code_flags = *pager_pte(page + (index << 12)) & 0xFFFUL & ~PAGER_DIRTY;
			__asm__ __volatile__("cli" : : : "memory");
			lent_page_out(page + (index << 12));
			__asm__ __volatile__("sti" : : : "memory");
			lent.code_out++;
		}
	}
}

/* a map's tags are in place and its frames are the pool's: the image's pages that are zeroes join them */
static void lend_zeroes(void)
{
	const unsigned char *header = (const unsigned char *)LENT_IMAGE_BASE;
	const unsigned long before = lent.top;
	unsigned long index, frame, flags, room, page, end;
	char text[360];

	if (!lending_wanted() || !pool_extra || large_paging || !entry_installed || !read_buffer || lent.frames)
		return;
	if (!lent.physical)
	{
		unsigned long *physical = calloc(LENT_MAXIMUM, sizeof(*physical));

		lent.size = *(const unsigned long *)(header + 0x10C) & ~4095UL;
		lent.out = calloc((lent.size >> 15) + 1, 1);
		lent.once = calloc((lent.size >> 15) + 1, 1);
		lent.frame_of = calloc(0x4000, sizeof(*lent.frame_of));
		lent.view = (unsigned long)MmAllocateSystemMemory(4096, PAGE_READWRITE);
		if (!physical || !lent.out || !lent.once || !lent.frame_of || !lent.view || !write_buffer)
		{
			nx_print("halo3-xbox: pager: no memory for the tables of the program's lent pages: none are\n");
			free(physical);
			return;
		}
		/* (locked as the lent pages are, below: its entry maps a frame, not its own memory) */
		MmLockUnlockBufferPages((PVOID)lent.view, 4096, FALSE);
		lent.lowest = LENT_RESERVE;
		/* the fault's entry takes the image's addresses too (what lies between goes on to the kernel) */
		__asm__ __volatile__("cli" : : : "memory");
		lent.physical = physical;
		xbox_pager_range_size += xbox_pager_range_begin - lent.begin;
		xbox_pager_range_begin = lent.begin;
		__asm__ __volatile__("sti" : : : "memory");
	}
	RtlEnterCriticalSection(&pager_lock);
	for (page = (xbox_lent_range[0] + 4095UL) & ~4095UL; page + 4096 <= xbox_lent_range[1] && lent.top < LENT_MAXIMUM; page += 4096)
	{
		volatile unsigned long *entry = pager_pte(page);
		const unsigned long *words = (const unsigned long *)page;
		unsigned long word;

		if (!(*pager_pde(page) & PAGER_PRESENT) || !(*entry & PAGER_PRESENT) || lent_page_in_transfer(page))
			continue;
		for (word = 0; word < 1024 && !words[word]; word++)
			;
		if (word < 1024)
			continue;
		/* Locked for good. To make room for contiguous memory (CreateDevice's) the kernel moves pages that are not, and
		looks for the entry that maps each through all the page tables, without an end: an entry of ours is not it. */
		MmLockUnlockBufferPages((PVOID)page, 4096, FALSE);
		__asm__ __volatile__("cli" : : : "memory");
		for (word = 0; word < 1024 && !words[word]; word++)
			;
		if (word == 1024)
		{
			lent.flags = *entry & 0xFFFUL;
			lent_page_out(page);
		}
		__asm__ __volatile__("sti" : : : "memory");
		if (word < 1024)
			MmLockUnlockBufferPages((PVOID)page, 4096, TRUE);
	}
	/* A campaign level uses what a multiplayer map does without and nx_kernel.c gave back to the kernel: more of the
	physics' pages, and the overflow pool, which path finding borrows for its two searches (ai_scratch_allocate; Sierra
	117 stopped at its first). They count as lent and out: a frame each when they are touched. */
	while (xbox_campaign_map() && xbox_released_take(&page, &end))
		for (; page < end; page += 4096)
			if (!(*pager_pte(page) & PAGER_PRESENT))
				lent.out[(page - lent.begin) >> 15] |= (unsigned char)(1 << (((page - lent.begin) >> 12) & 7));
	for (index = 0; index <= lent.size >> 15; index++)
		lent.once[index] |= lent.out[index];
	lend_code();
	/* all but the reserve are frames, behind the pool's */
	room = frame_maximum < sizeof(frame_pins) ? frame_maximum : sizeof(frame_pins);
	room = frame_count < room ? room - frame_count : 0;
	__asm__ __volatile__("pushfl\n\tpopl %0\n\tcli" : "=r"(flags) : : "memory");
	frame = lent.top > LENT_RESERVE ? lent.top - LENT_RESERVE : 0;
	frame = frame < room ? frame : room;
	for (index = 0; index < frame; index++)
	{
		lent.frame_of[lent.physical[index] >> 12] = (unsigned short)(index + 1);
		frame_owner[frame_count + index] = 0;
	}
	lent.pool_frames = frame_count;
	lent.frames = frame;
	frame_count += frame;
	__asm__ __volatile__("pushl %0\n\tpopfl" : : "r"(flags) : "memory", "cc");
	RtlLeaveCriticalSection(&pager_lock);
	snprintf(text, sizeof(text), "halo3-xbox: pager: %lu KB of the program are zeroes, or code this kind of game does not run (%lu KB), and lent: "
		"%lu KB more for the map's pages, %lu KB in all (%lu KB were lent before the load; %lu KB given back so far, the "
		"reserve's lowest %lu pages) (HALO3_XBOX_LEND)\n", lent.top * 4, (lent.code_out - lent.code_back) * 4, frame * 4,
		frame_count * 4, before * 4, lent.returned * 4, lent.lowest);
	nx_print(text);
}

static unsigned long tags_converted(void);

/* the map's tags are read and in the processor's order: for a paged map, to the swap file and down to their working
set. Returns the filler's size (the hole), for the stage; 0 when the pool has no extra addresses. */
unsigned long xbox_pager_tags_converted(void)
{
	const unsigned long filler = tags_converted();

	lend_zeroes();
	return filler;
}

static unsigned long tags_converted(void)
{
	unsigned long memory_bytes, frame, kept, began, offset, page, map_kb;
	const char *setting;
	char text[256];
	int campaign = 0;

	if (!pool_extra)
		return 0;
	pager_io_drain("a map's tags converted");
	pager_setting();
	setting = port_xbox_getenv("HALO3_XBOX_TAG_MEMORY_KB");
	memory_bytes = (setting && setting[0] >= '1' && setting[0] <= '9' ? strtoul(setting, NULL, 10) :
		large_paging ? PAGER_MEMORY_LARGE_DEFAULT_KB : PAGER_MEMORY_DEFAULT_KB) << 10;
	/* (one size for every map, given by hand, wins) */
	map_kb = setting ? 0 : xbox_map_memory_kb(port_xbox_getenv("HALO3_XBOX_TAG_MEMORY_MAPS"), pager_map);
	if (map_kb)
		memory_bytes = map_kb << 10;
	/* (what the lent pages will add comes off, so it is the page cache's: 6 of some 8 MB, and 1 MB stays, which Snowbound
	and Last Resort were played with, less what the pool is short of; a size given by hand stands) */
	if (!setting && !large_paging && lending_wanted())
	{
		const unsigned long least = less_missing(PAGER_MEMORY_LEAST, PAGER_MEMORY_SHORT, 0);

		memory_bytes = memory_bytes > LENT_EXPECTED + least ? memory_bytes - LENT_EXPECTED : least;
	}
	memory_bytes = (memory_bytes + 0xFFFFUL) & ~0xFFFFUL;
	if (memory_bytes < (block_frames << 12) + 0x10000UL)
		memory_bytes = (block_frames << 12) + 0x10000UL;
	/* (with the split the hole starts at most the frames' most below the extra addresses: the swap file's ids) */
	if (paged_base < extra_base && memory_bytes > extra_base - paged_base)
		memory_bytes = extra_base - paged_base;
	/* (the large paging: a map whose tags are under HALO3_XBOX_LARGE_PAGING_FROM_KB, every multiplayer map, stays as on
	such a console without the setting -- but not a campaign level (BUILD 76): Arrival's tags are 14.75 MB, and its
	resources, 51.2 MB at once, did not fit a page cache that was all memory. A campaign level whose tags fit the tag
	memory keeps every tag page there (memory_bytes = frames_bytes: nothing goes out) and is paged for the split
	alone; where HALO3_XBOX_TAG_MEMORY_MAPS gives it more, the frames below the tags', free until the page cache is
	made, are for the processor's pages.) */
	if (large_paging)
	{
		const char *from = port_xbox_getenv("HALO3_XBOX_LARGE_PAGING_FROM_KB");
		const unsigned long from_bytes = (from && from[0] >= '0' && from[0] <= '9' ? strtoul(from, NULL, 10) :
			PAGER_LARGE_FROM_DEFAULT_KB) << 10;

		campaign = xbox_campaign_map();
		if (tags_bytes < from_bytes && !campaign)
			return (XBOX_WINDOW_END - tags_bytes) - (pool_window + pool_bytes - frames_bytes);
		if (campaign && memory_bytes > frames_bytes && (!map_kb || memory_bytes >> 12 > frame_maximum))
			memory_bytes = frames_bytes;
	}
	if (pager_mode == 0 || (pager_mode == 1 && large_paging && strstr(pager_map, "mainmenu")) ||
		(memory_bytes >= frames_bytes && !campaign))
		return (XBOX_WINDOW_END - tags_bytes) - (pool_window + pool_bytes - frames_bytes);
	if (!swap_open())
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: no swap file (%s): the tags stay in memory\n", swap_path);
		nx_print(text);
		return (XBOX_WINDOW_END - tags_bytes) - (pool_window + pool_bytes - frames_bytes);
	}
	/* the whole of the tags, from their frames (one run: the load's), 256 KB a write */
	began = (unsigned long)(nx_microseconds() / 1000);
	for (offset = 0; !load_paged && offset < tags_bytes; offset += large_paging ? 0x10000UL : 0x40000UL)
	{
		const unsigned long chunk = large_paging ? 0x10000UL : 0x40000UL;
		const unsigned long bytes = tags_bytes - offset < chunk ? tags_bytes - offset : chunk;
		void *from = (void *)(0x80000000UL | (pool_physical + pool_bytes - frames_bytes + offset));

		/* (the large paging: from the tags' own addresses, all in their frames now, through contiguous memory) */
		if (large_paging)
		{
			memcpy(bulk_bounce, (const void *)(tags_begin + offset), bytes);
			from = bulk_bounce;
		}
		if (!swap_io(1, ((page_id(tags_begin) - 1) << 12) + offset, from, bytes))
		{
			snprintf(text, sizeof(text), "halo3-xbox: pager: the swap file %s could not be written at %lu KB: the tags stay in memory\n",
				swap_path, offset / 1024);
			nx_print(text);
			return (XBOX_WINDOW_END - tags_bytes) - (pool_window + pool_bytes - frames_bytes);
		}
	}
	RtlEnterCriticalSection(&pager_lock);
	for (page = 0; !load_paged && page < tags_bytes >> 12; page++)
	{
		const unsigned long id = page_id(tags_begin + (page << 12));

		page_valid[(id - 1) >> 3] |= (unsigned char)(1 << ((id - 1) & 7));
	}
	/* the frames down to memory_bytes: the frames past it held the tags' first pages, which go out (a load paged from its
	first byte: whatever pages they hold, written if they were) */
	kept = memory_bytes >> 12;
	for (frame = kept; frame < frame_count; frame++)
	{
		if (load_paged && frame_owner[frame] && !frame_evict(frame))
			nx_print("halo3-xbox: pager: A TAG PAGE COULD NOT BE WRITTEN TO THE SWAP FILE: its contents are lost\n");
		if (frame_owner[frame])
			*pager_pte(page_address(frame_owner[frame])) = 0;
		frame_owner[frame] = 0;
	}
	for (frame = block_frames; !load_paged && frame < kept; frame++)
	{
		/* (the tags' pages kept: no access since the load, and as on the disk, so they go first) */
		if (frame_owner[frame])
			*pager_pte(page_address(frame_owner[frame])) = frame_physical(frame) | PAGER_PRESENT | PAGER_WRITABLE;
	}
	frames_bytes = memory_bytes;
	frame_count = kept;
	/* the split: the hole is the page cache's from here (no filler), its top memory for the manager's tables */
	if (paged_base < extra_base && split_wanted)
	{
		const unsigned long bottom_end = pool_window + pool_bytes - frames_bytes;

		split_begin = bottom_end - split_tables;
		split_end = tags_begin - split_tables;
		copies_bytes = 0;
		if (copies_textures && !large_paging && split_begin > free_begin_kept + COPIES_BEFORE + copies_textures + COPIES_LEAST)
		{
			copies_bytes = split_begin - (free_begin_kept + COPIES_BEFORE + copies_textures);
			if (split_begin - copies_bytes < paged_base)
				copies_bytes = split_begin - paged_base;
			split_begin -= copies_bytes;
			copies_serial++;
		}
		split_active = split_begin > free_begin_kept && split_begin >= paged_base && split_end > split_begin;
	}
	map_bottom();
	pager_flush_all();
	reads_total = writes_total = pages_written_total = zeros_total = faults_line = block_faults_line = writes_line = read_us_line = 0;
	longest_us_line = read_ahead_line = cache_faults_line = 0;
	line_at = nx_microseconds();
	pager_paged = 1;
	RtlLeaveCriticalSection(&pager_lock);
	install_fault_entry();
	snprintf(text, sizeof(text), "halo3-xbox: pager: %s: its %lu KB of tags written to %s in %lu ms; %lu KB of memory keep "
		"them and the blocks (HALO3_XBOX_TAG_MEMORY_KB), %lu KB go back to the pool for the page cache\n", pager_map,
		tags_bytes / 1024, swap_path, (unsigned long)(nx_microseconds() / 1000) - began, frames_bytes / 1024,
		(tags_bytes + (block_frames << 12) - frames_bytes) / 1024);
	nx_print(text);
	if (split_active)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: the page cache split (HALO3_XBOX_PAGE_CACHE_SPLIT): its memory up to "
			"%08lx, the pager's part %08lx-%08lx (%lu KB, the processor's pages), the tables' memory %08lx-%08lx (%lu KB, "
			"HALO3_XBOX_SPLIT_TABLES_KB)\n", split_begin, split_begin, split_end - 1, (split_end - split_begin) / 1024,
			split_end, tags_begin - 1, split_tables / 1024);
		nx_print(text);
		if (copies_bytes)
		{
			snprintf(text, sizeof(text), "halo3-xbox: pager: this level's geometry is in the pager's part; %lu KB of memory at physical "
				"%08lx for the copies it is drawn from, %lu KB for its textures\n", copies_bytes / 1024,
				pool_memory_at(split_begin - pool_window + split_tables), copies_textures / 1024);
			nx_print(text);
		}
		return 0;
	}
	return (XBOX_WINDOW_END - tags_bytes) - (pool_window + pool_bytes - frames_bytes);
}

/* the filler the override took out of the stage: where the hole is, or something is wrong */
void xbox_pager_filler(void *block, unsigned long size)
{
	const unsigned long expected = pool_window + pool_bytes - frames_bytes;

	if ((unsigned long)block != expected)
	{
		char text[200];

		snprintf(text, sizeof(text), "halo3-xbox: pager: THE FILLER IS NOT WHERE THE HOLE IS: %08lx (%lu KB), the hole at %08lx\n",
			(unsigned long)block, size / 1024, expected);
		nx_print(text);
	}
}

/* (HALO3_XBOX_PAGE_CENSUS) the pager's own pages, whose accessed bits are its own: a sample is a frame of the game */
static struct census *pager_census;
static unsigned long pager_census_sample;

static void pager_census_touch(unsigned long id)
{
	if (pager_census && pager_census->touched_count < pager_census->pages)
		pager_census->touched[pager_census->touched_count++] = id << 12 | pager_census->last[id];
}

/* every page a game's frame older, or as new if it was used in it; the pages used, counted */
static void pager_age(void)
{
	unsigned long frame, used = used_evicted;

	for (frame = 0; frame < frame_count && frame < sizeof(frame_age); frame++)
	{
		const unsigned long id = frame_owner[frame];
		volatile unsigned long *entry;

		if (!id)
			continue;
		entry = pager_pte(page_address(id));
		if (*entry & PAGER_ACCESSED)
		{
			__sync_fetch_and_and(entry, ~PAGER_ACCESSED);
			frame_age[frame] = frame_unused[frame] = 0;
			used++;
			pager_census_touch(id);
		}
		else if (frame_age[frame] < 255)
			frame_age[frame]++;
	}
	pager_flush_all();
	if (pager_census && pager_census_sample < CENSUS_SAMPLES - 1)
	{
		census_account(pager_census, ++pager_census_sample);
		if (pager_census_sample % 300 == 0)
			census_report(pager_census, pager_census_sample);
		pager_census->touched_count = 0;
	}
	taken_since_frame = used_evicted = 0;
	used_sum += used;
	used_frames++;
	if (used > used_most)
		used_most = used;
}

/* Every few seconds, at passive level: the pages the program took back that are zeroes again and that nothing touched
since the last look are lent again, into the empty places of the frames given back. Without this a level only ever lost
frames: a buffer cleared once at a checkpoint kept its memory until the next load (Sierra 117, 2026-12-23: 2.7 of 9.8 MB
gone after a minute's play). */
static void lend_again(void)
{
	static unsigned long long next;
	unsigned long page, place = 0, word;

	if (!lent.given || nx_microseconds() < next)
		return;
	next = nx_microseconds() + 3000000;
	RtlEnterCriticalSection(&pager_lock);
	for (page = 0; page < lent.size >> 12 && lent.given; page++)
	{
		const unsigned long address = lent.begin + (page << 12), *words = (const unsigned long *)address;
		volatile unsigned long *entry;

		if (!(lent.once[page >> 3] & (1 << (page & 7))) || (lent.out[page >> 3] & (1 << (page & 7))) ||
			lent_page_in_transfer(address) || page_is_lent_code(address))
			continue;
		entry = pager_pte(address);
		if (__sync_fetch_and_and(entry, ~PAGER_ACCESSED) & PAGER_ACCESSED)
			continue;
		while (place < lent.frames && lent.physical[place])
			place++;
		if (place == lent.frames)
			break;
		__asm__ __volatile__("cli" : : : "memory");
		for (word = 0; word < 1024 && !words[word]; word++)
			;
		if (word == 1024)
		{
			lent.physical[place] = *entry & 0xFFFFF000UL;
			*entry = 0;
			pager_flush_page(address);
			lent.out[page >> 3] |= (unsigned char)(1 << (page & 7));
		}
		__asm__ __volatile__("sti" : : : "memory");
		if (word < 1024)
			continue;
		lent.frame_of[lent.physical[place] >> 12] = (unsigned short)(place + 1);
		frame_owner[lent.pool_frames + place] = 0;
		frame_pins[lent.pool_frames + place] = 0;
		lent.given--;
	}
	pager_flush_all();
	RtlLeaveCriticalSection(&pager_lock);
}

/* pages [begin, end) of the page cache's memory part, which hold nothing: frames, from the fourth frame on */
void xbox_pager_borrow(unsigned long begin, unsigned long end)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_BORROW");
	const unsigned long room = frame_maximum < sizeof(frame_pins) ? frame_maximum : sizeof(frame_pins);
	unsigned long page;

	if (!pager_paged || !split_active || !lent.frames || pool_pages || borrowed.frames || (setting && setting[0] == '0'))
		return;
	if (!borrowed.entry)
		borrowed.entry = calloc(BORROWED_MAXIMUM, sizeof(*borrowed.entry));
	if (!borrowed.entry)
		return;
	begin = (begin + 4095UL) & ~4095UL;
	if (end > split_begin)
		end = split_begin;
	RtlEnterCriticalSection(&pager_lock);
	for (page = begin; begin >= pool_window && page + 4096 <= end && borrowed.count < BORROWED_MAXIMUM &&
		frame_count + borrowed.count < room; page += 4096)
	{
		volatile unsigned long *entry = pager_pte(page);

		if (!(*entry & PAGER_PRESENT))
			continue;
		borrowed.entry[borrowed.count] = *entry;
		*entry = 0;
		borrowed.count++;
	}
	borrowed.waiting = 4;
	pager_flush_all();
	RtlLeaveCriticalSection(&pager_lock);
}

/* at a frame of the game: the borrowed pages are frames once the GPU is past what they held */
static void borrowed_join(void)
{
	unsigned long index;
	char text[160];

	if (!borrowed.waiting)
		return;
	RtlEnterCriticalSection(&pager_lock);
	/* (looked at again: the main thread may have had them back since) */
	if (!borrowed.waiting || --borrowed.waiting || !borrowed.count)
	{
		RtlLeaveCriticalSection(&pager_lock);
		return;
	}
	__asm__ __volatile__("wbinvd" : : : "memory");
	for (index = 0; index < borrowed.count; index++)
	{
		lent.frame_of[borrowed.entry[index] >> 12] = (unsigned short)(lent.frames + index + 1);
		frame_owner[frame_count + index] = 0;
		frame_pins[frame_count + index] = 0;
	}
	frame_count += borrowed.frames = borrowed.count;
	RtlLeaveCriticalSection(&pager_lock);
	if (borrowed.times++ < 32)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: %lu KB of free graphics memory borrowed: %lu KB in all "
			"(HALO3_XBOX_BORROW)\n", borrowed.count * 4, frame_count * 4);
		nx_log_quiet(text);
	}
}

/* all of it back, at passive level: the cache is about to use its memory part */
void xbox_pager_borrowed_back(const char *why)
{
	unsigned long index, waited = 0, lost = 0, count;
	char text[200];

	if (!borrowed.count)
		return;
	RtlEnterCriticalSection(&pager_lock);
	for (index = 0; index < borrowed.frames; index++)
	{
		const unsigned long frame = lent.pool_frames + lent.frames + index;

		/* (IO GUARD: a transfer into it ends first; they are short) */
		while (frame_pins[frame] && frame_pins[frame] != 0xFF && waited < 3000)
		{
			RtlLeaveCriticalSection(&pager_lock);
			pager_pause_ms(1);
			waited++;
			RtlEnterCriticalSection(&pager_lock);
		}
		if (frame_owner[frame] && !frame_evict(frame) && !frame_evict(frame))
		{
			*pager_pte(page_address(frame_owner[frame])) = 0;
			frame_owner[frame] = 0;
			lost++;
		}
		/* (nothing more into it) */
		frame_pins[frame] = 0xFF;
	}
	/* (what the processor's caches hold of them goes to memory now, not over what is put there next) */
	__asm__ __volatile__("wbinvd" : : : "memory");
	/* (0, if another thread was here while this one waited) */
	count = borrowed.count;
	frame_count -= borrowed.frames;
	for (index = 0; index < count; index++)
	{
		const unsigned long physical = borrowed.entry[index] & 0xFFFFF000UL;

		lent.frame_of[physical >> 12] = 0;
		*pager_pte(pool_window + (physical - pool_physical)) = borrowed.entry[index];
		if (borrowed.frames)
			frame_pins[lent.pool_frames + lent.frames + index] = 0;
	}
	borrowed.count = borrowed.frames = borrowed.waiting = 0;
	pager_flush_all();
	RtlLeaveCriticalSection(&pager_lock);
	if (count && (borrowed.times <= 32 || lost))
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: %lu KB of borrowed graphics memory given back for %s (%lu ms waited for "
			"transfers; %lu PAGES LOST)\n", count * 4, why, waited, lost);
		nx_log_quiet(text);
	}
}

static void lent_refill(void);

/* a frame of the game begins (xr_core.c xr_frame_begin) */
void xbox_pager_frame(void)
{
	static unsigned long quiet, check_ms, checked;

	if (!checked)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_PAGER_CHECK");

		checked = 1;
		check_ms = setting ? strtoul(setting, NULL, 10) * 1000 : 0;
	}
	if (check_ms && GetTickCount() - checked >= check_ms)
	{
		xbox_pager_check("a frame");
		checked = GetTickCount();
	}
	borrowed_join();
	/* (the reserve full, for a touch where nothing can wait) */
	if (lent.frames && lent.top - lent.frames < LENT_RESERVE)
		lent_refill();
	lend_again();
	if (census_wanted() && !pager_census)
		pager_census = census_new("pager", 0, (PAGER_PAGES + 1) << 12, 0);
	if (!pager_paged || (!taken_since_frame && !pager_census && ++quiet % 16))
		return;
	RtlEnterCriticalSection(&pager_lock);
	pager_age();
	RtlLeaveCriticalSection(&pager_lock);
}

/* a frame of [first, end) for a page: a free one, else that of the page unused for the most frames of the game (WHICH PAGE
GOES), written back if it was written. A frame holding a tag page while the map's tags are not paged is passed over. */
static long take_frame_of(unsigned long first, unsigned long end)
{
	static unsigned long chance = 1;
	unsigned long frame, looked, id, age = 1;
	long oldest = -1;

	/* (a console of 128 MB loads tags into more frames than have an age: they stay, as all tags in a load) */
	if (end > sizeof(frame_age))
		end = sizeof(frame_age);
	/* (a load draws no frames) */
	if (++taken_since_frame > frame_count / 2)
		pager_age();
	for (frame = first; frame < end; frame++)
	{
		id = frame_owner[frame];
		if (id && frame_age[frame] < age)
			continue;
		/* (IO GUARD) a frame a file transfer keeps, or one the kernel holds locked for a drive's transfer */
		if (frame_kept(frame))
			continue;
		if (!id)
			return (long)frame;
		if ((!pager_paged && page_is_tag(id)) || (*pager_pte(page_address(id)) & PAGER_ACCESSED))
			continue;
		oldest = (long)frame;
		age = frame_age[frame] + 1UL;
	}
	if (oldest >= 0 && frame_evict((unsigned long)oldest))
		return oldest;
	/* (by chance: one that needs no writing back, if a few tries find it; then the first that can go) */
	for (looked = 0; first < end && looked < 64 + end - first; looked++)
	{
		chance = chance * 1103515245UL + 12345UL;
		frame = looked < 64 ? first + (chance >> 12) % (end - first) : first + looked - 64;
		id = frame_owner[frame];
		if (frame_kept(frame))
			continue;
		if (!id)
			return (long)frame;
		if ((!pager_paged && page_is_tag(id)) || (looked < 6 && (*pager_pte(page_address(id)) & PAGER_DIRTY)))
			continue;
		if (frame_evict(frame))
			return (long)frame;
	}
	return -1;
}

static long take_frame(void)
{
	return take_frame_of(0, frame_count);
}

/* the reserve full again from the lent frames (the program wants its pages back); at passive level, interrupts on */
static void lent_refill(void)
{
	RtlEnterCriticalSection(&pager_lock);
	while (lent.frames && lent.top - lent.frames < LENT_RESERVE)
	{
		const long frame = take_frame_of(lent.pool_frames, lent.pool_frames + lent.frames);
		unsigned long *slot;

		if (frame < 0)
			break;
		slot = &lent.physical[(unsigned long)frame - lent.pool_frames];
		/* (its place among the frames stays, empty: kept, so the clock passes over it, until the next map) */
		frame_pins[frame] = 0xFF;
		lent.given++;
		lent.frame_of[*slot >> 12] = 0;
		__asm__ __volatile__("cli" : : : "memory");
		lent.physical[lent.top++] = *slot;
		*slot = 0;
		__asm__ __volatile__("sti" : : : "memory");
	}
	RtlLeaveCriticalSection(&pager_lock);
}

/* The pages read ahead that nothing has touched yet keep at most PAGER_AHEAD_FRAMES frames (256 KB): past that, one more
takes the oldest's frame, not the clock's. Through the clock, the up to 7 pages that came with each fault pushed out
pages in use: on Snowbound every frame read the same 250 pages back from the disk (2026-12-23: 15,195 faults in ten
seconds of standing still, 45 with less read ahead). */
#define PAGER_AHEAD_FRAMES 64
static struct
{
	unsigned short frame, id;
} ahead[PAGER_AHEAD_FRAMES];
static unsigned long ahead_next;

static long take_ahead_frame(void)
{
	const unsigned long frame = ahead[ahead_next].frame, id = ahead[ahead_next].id;

	/* (a page touched since is the clock's from here; an entry whose frame has another page by now says nothing) */
	if (id && frame < frame_count && frame_owner[frame] == id && frame_unused[frame] && !frame_kept(frame) &&
		(*pager_pte(page_address(id)) & (PAGER_PRESENT | PAGER_ACCESSED)) == PAGER_PRESENT && frame_evict(frame))
		return (long)frame;
	return take_frame();
}

/* Every ten seconds with faults in them, a line, from a thread of its own: the log is not written from a fault, whose
thread may be inside the log's own code (a line made from a tag's text) */
static unsigned long __stdcall pager_report_thread(void *parameter)
{
	(void)parameter;
	for (;;)
	{
		unsigned long faults, block_faults, cache_faults, writes, reading, longest, ahead, reads, written, pages, zeros, seconds;
		unsigned long hot[4] = { 0, 0, 0, 0 }, hot_count[4] = { 0, 0, 0, 0 }, chunk, rank;
		unsigned long used, most;
		char text[640];

		Sleep(10000);
		if (!faults_line && !writes_line)
			continue;
		RtlEnterCriticalSection(&pager_lock);
		faults = faults_line;
		block_faults = block_faults_line;
		cache_faults = cache_faults_line;
		writes = writes_line;
		reading = read_us_line;
		longest = longest_us_line;
		ahead = read_ahead_line;
		reads = reads_total;
		written = writes_total;
		pages = pages_written_total;
		zeros = zeros_total;
		used = used_frames ? used_sum / used_frames : 0;
		most = used_most;
		used_sum = used_frames = used_most = 0;
		seconds = (unsigned long)((nx_microseconds() - line_at) / 1000000);
		faults_line = block_faults_line = cache_faults_line = writes_line = read_us_line = longest_us_line = read_ahead_line = 0;
		line_at = nx_microseconds();
		/* the four busiest 64 KB of addresses, and the counts cleared */
		for (chunk = 0; chunk < sizeof(chunk_faults) / sizeof(chunk_faults[0]); chunk++)
		{
			const unsigned long count = chunk_faults[chunk];

			chunk_faults[chunk] = 0;
			for (rank = 0; rank < 4 && count; rank++)
			{
				if (count > hot_count[rank])
				{
					unsigned long move;

					for (move = 3; move > rank; move--)
					{
						hot[move] = hot[move - 1];
						hot_count[move] = hot_count[move - 1];
					}
					hot[rank] = page_address((chunk << PAGER_CHUNK_SHIFT) + 1);
					hot_count[rank] = count;
					break;
				}
			}
		}
		RtlLeaveCriticalSection(&pager_lock);
		snprintf(text, sizeof(text), "halo3-xbox: pager: %lu faults in the last %lu s, %lu of them blocks', %lu the page cache's (%lu ms "
			"reading, the longest %lu us; %lu pages more read ahead), %lu writes; %lu reads, %lu writes (%lu pages) and %lu pages of "
			"zeros since the map; the busiest 64 KB: %08lx %lu, %08lx %lu, %08lx %lu, %08lx %lu; a frame uses %lu KB (most %lu) of the "
			"%lu; %lu KB of code read back, the longest %lu us\n", faults, seconds, block_faults,
			cache_faults, reading / 1000, longest, ahead, writes, reads, written, pages, zeros, hot[0], hot_count[0], hot[1], hot_count[1],
			hot[2], hot_count[2], hot[3], hot_count[3], used * 4, most * 4, (frame_count - lent.given) * 4,
			lent.code_back * 4, lent.code_longest_us);
		nx_log_quiet(text);
	}
	return 0;
}

void xbox_pager_totals(unsigned long *faults, unsigned long *microseconds)
{
	*faults = faults_total;
	*microseconds = fault_us_total;
}

/* a page into memory; on the faulting thread, interrupts on */
static int pager_take(unsigned long id)
{
	const unsigned long address = page_address(id);
	volatile unsigned long *entry = pager_pte(address);
	unsigned long long began = nx_microseconds();
	unsigned long took, run = 1, index;
	long frame;
	int done = 0;

	RtlEnterCriticalSection(&pager_lock);
	if (*entry & PAGER_PRESENT)
		done = 1; /* (another thread brought it in) */
	else if (!(page_valid[(id - 1) >> 3] & (1 << ((id - 1) & 7))))
	{
		/* never written out: a page of zeros (a block's first touch) */
		if ((frame = take_frame()) >= 0)
		{
			memset(frame_memory((unsigned long)frame), 0, 4096);
			frame_owner[frame] = (unsigned short)id;
			frame_age[frame] = 0;
			*entry = frame_physical((unsigned long)frame) | PAGER_PRESENT | PAGER_WRITABLE | PAGER_ACCESSED;
			pager_flush_page(address);
			zeros_total++;
			done = 1;
		}
	}
	else
	{
		/* The page and the absent ones after it that the swap file holds, up to the read's size, in one read: a disk's
		cost is its seek, and pages are touched in runs (a map's load walks its tags). The others come in without
		their accessed bit, so the clock takes them first unless they are used. */
		while (run < read_pages && id + run <= PAGER_PAGES && run < frame_count / 4 &&
			(page_valid[(id + run - 1) >> 3] & (1 << ((id + run - 1) & 7))) &&
			!(*pager_pte(page_address(id + run)) & PAGER_PRESENT) && page_address(id + run) == address + (run << 12))
			run++;
		if (read_buffer && swap_io(0, (id - 1) << 12, read_buffer, run << 12))
		{
			for (index = 0; index < run; index++)
			{
				volatile unsigned long *other = pager_pte(address + (index << 12));

				/* (a frame's eviction may wait on a write: another thread may have faulted the page in meanwhile) */
				if (index && (*other & PAGER_PRESENT))
					continue;
				if ((frame = index ? take_ahead_frame() : take_frame()) < 0)
					break;
				memcpy(frame_memory((unsigned long)frame), (const char *)read_buffer + (index << 12), 4096);
				frame_owner[frame] = (unsigned short)(id + index);
				frame_age[frame] = 0;
				frame_unused[frame] = index != 0;
				*other = frame_physical((unsigned long)frame) | PAGER_PRESENT | PAGER_WRITABLE | (index ? 0 : PAGER_ACCESSED);
				pager_flush_page(address + (index << 12));
				if (!index)
					done = 1;
				else
				{
					ahead[ahead_next].frame = (unsigned short)frame;
					ahead[ahead_next].id = (unsigned short)(id + index);
					ahead_next = (ahead_next + 1) % PAGER_AHEAD_FRAMES;
					read_ahead_line++;
				}
			}
			reads_total++;
		}
		else if ((frame = take_frame()) >= 0 && swap_io(0, (id - 1) << 12, frame_memory((unsigned long)frame), 4096))
		{
			/* (no read buffer: the page alone, straight into its frame) */
			frame_owner[frame] = (unsigned short)id;
			frame_age[frame] = 0;
			*entry = frame_physical((unsigned long)frame) | PAGER_PRESENT | PAGER_WRITABLE | PAGER_ACCESSED;
			pager_flush_page(address);
			reads_total++;
			done = 1;
		}
	}
	if (done)
	{
		took = (unsigned long)(nx_microseconds() - began);
		faults_line++;
		faults_total++;
		fault_us_total += took;
		if (id <= PAGER_BLOCK_PAGES)
			block_faults_line++;
		else if (address < tags_begin)
			cache_faults_line++;
		if (chunk_faults[(id - 1) >> PAGER_CHUNK_SHIFT] < 0xFFFFU)
			chunk_faults[(id - 1) >> PAGER_CHUNK_SHIFT]++;
		read_us_line += took;
		if (took > longest_us_line)
			longest_us_line = took;
	}
	RtlLeaveCriticalSection(&pager_lock);
	return done;
}

/* Every page against the pager's books and, unless it was written to, the swap file's copy: at an exception, and every
HALO3_XBOX_PAGER_CHECK seconds (a test). For the console's stop in Sandtrap's load (2026-12-23): a page of the tags held
another page's bytes, and the dump could not say whether the whole page or a part, nor whose frame it was. */
void xbox_pager_check(const char *when)
{
	unsigned long id, frame, entry, address, word, present = 0, strays = 0, compared = 0, wrong = 0, first = 0, last = 0;
	unsigned long stray_id = 0, stray_frame = 0, wrong_id = 0, wrong_frame = 0, differ = 0;
	char text[400];

	/* (another thread inside the pager may never leave it now) */
	if (!pool_extra || !read_buffer || !pager_paged || pager_lock.OwningThread)
		return;
	RtlEnterCriticalSection(&pager_lock);
	for (id = 1; id <= PAGER_PAGES; id++)
	{
		address = page_address(id);
		if (id <= PAGER_BLOCK_PAGES ? address - block_base >= block_used : address < tags_begin &&
			!(split_active && address - split_begin < split_end - split_begin))
			continue;
		if (address >= XBOX_WINDOW_END)
			break;
		entry = *pager_pte(address);
		if (!(entry & PAGER_PRESENT))
			continue;
		present++;
		frame = frame_of_physical(entry & 0xFFFFF000UL);
		if (frame >= frame_count || frame_owner[frame] != id)
		{
			if (!strays++)
			{
				stray_id = id;
				stray_frame = frame;
			}
		}
		if ((entry & PAGER_DIRTY) || !(page_valid[(id - 1) >> 3] & (1 << ((id - 1) & 7))) ||
			!swap_io(0, (id - 1) << 12, read_buffer, 4096))
			continue;
		compared++;
		if (!memcmp((const void *)address, read_buffer, 4096))
			continue;
		if (!wrong++)
		{
			wrong_id = id;
			wrong_frame = frame;
			for (word = 0; word < 1024; word++)
			{
				if (((const unsigned long *)address)[word] == ((const unsigned long *)read_buffer)[word])
					continue;
				if (!differ++)
					first = word * 4;
				last = word * 4;
			}
		}
	}
	RtlLeaveCriticalSection(&pager_lock);
	snprintf(text, sizeof(text), "halo3-xbox: pager check at %s: %lu pages present, %lu NOT THEIR FRAME'S (the first %08lx, frame "
		"%lu, whose page is %lu), %lu compared with the swap file, %lu WRONG (the first %08lx, frame %lu of %lu + %lu lent: %lu "
		"words differ, from byte %lu to %lu)\n", when, present, strays, stray_id ? page_address(stray_id) : 0, stray_frame,
		stray_id && stray_frame < frame_maximum ? frame_owner[stray_frame] : 0UL, compared, wrong,
		wrong_id ? page_address(wrong_id) : 0, wrong_frame, lent.pool_frames, lent.frames, differ, first, last);
	nx_print(text);
}

/* one line on how the pager holds an address, for a report from the game's code (collision_bsp.cpp's bad edge
rings): which part, its page table entry, its frame and that frame's owner, whether the swap file holds a copy */
void xbox_pager_describe(unsigned long address, char *text, unsigned long size)
{
	const unsigned long id = page_id(address);
	unsigned long entry, frame = 0xFFFFFFFFUL, owner = 0;
	const char *part;

	if (!id || !pool_extra)
	{
		snprintf(text, size, "%08lx not the pager's", address);
		return;
	}
	if (id <= PAGER_BLOCK_PAGES)
		part = "the blocks'";
	else if (address >= tags_begin)
		part = "the tags'";
	else if (split_active && address - split_begin < split_end - split_begin)
		part = "the page cache's processor part";
	else
		part = "the hole";
	entry = *pager_pte(address);
	if (entry & PAGER_PRESENT)
	{
		frame = frame_of_physical(entry & 0xFFFFF000UL);
		owner = frame < frame_maximum ? frame_owner[frame] : 0xFFFFFFFFUL;
	}
	snprintf(text, size, "%08lx page %lu (%s), entry %08lx%s%s, frame %ld owned by page %ld, %s", address, id, part, entry,
		entry & PAGER_PRESENT ? (entry & PAGER_DIRTY ? " present dirty" : " present") : " absent",
		entry & PAGER_ACCESSED ? " accessed" : "", (long)frame, (long)owner,
		page_valid[(id - 1) >> 3] & (1 << ((id - 1) & 7)) ? "the swap file has a copy" : "no copy in the swap file");
}

/* the fault entry's C side, on the faulting thread with interrupts off: frame is the processor's error code, eip, cs
and eflags. 1: the page is there now, run the instruction again; 0: the kernel's (with cr2 as it was). */
/* (fpu_guard.py) the handler's work, between the wrapper's saving of the faulting thread's x87/MMX/SSE state and
its restoring: the work copies and clears pages through memcpy/memset's vector registers */
static int borrowed_address(unsigned long address)
{
	return borrowed.count && address - pool_window < split_begin - pool_window;
}

static __attribute__((noinline)) int pager_fault_work(unsigned long address, unsigned long *frame, unsigned long id)
{
	int done = 0;

	if (borrowed_address(address))
	{
		xbox_pager_borrowed_back("a touch");
		return (*pager_pte(address) & PAGER_PRESENT) != 0;
	}
	if (id <= PAGER_BLOCK_PAGES ? address - block_base < block_used : pager_paged && (address >= tags_begin ||
		(split_active && address - split_begin < split_end - split_begin)))
		done = pager_take(id);
	else
	{
		char text[200];

		snprintf(text, sizeof(text), "halo3-xbox: pager: a touch of addresses with no memory (the pool's hole, between the page "
			"cache and the tags, or the block area's unused part) at %08lx from %08lx\n", address, frame[1]);
		nx_print(text);
	}
	return done;
}

/* a page of the lent code there again, filled before any thread can run it; on the faulting thread, interrupts on */
static int lent_code_in(unsigned long page)
{
	const unsigned long long began = nx_microseconds();
	unsigned long took;
	int done;

	RtlEnterCriticalSection(&pager_lock);
	done = !lent_page_is_out(page); /* (another thread brought it in) */
	if (!done && swap_io(0, lent.code_at + page - LENT_IMAGE_BASE, read_buffer, 4096))
	{
		lent_refill();
		if (lent_code_place(page, read_buffer))
		{
			took = (unsigned long)(nx_microseconds() - began);
			lent.code_back++;
			if (took > lent.code_longest_us)
				lent.code_longest_us = took;
			done = 1;
		}
	}
	RtlLeaveCriticalSection(&pager_lock);
	return done;
}

int __cdecl xbox_pager_fault(unsigned long address, unsigned long *frame)
{
	const unsigned long id = page_id(address);
	/* the faulting thread's x87, MMX and SSE registers: memcpy's 64-byte loop holds a block in xmm0-xmm3 between
	its loads and its stores, and the game keeps floats there; the handler's own copies would overwrite them */
	unsigned char registers[512 + 16] __attribute__((uninitialized)); /* (not zero-filled on entry: memset's vector loop
	would overwrite xmm0 before the fxsave) */
	unsigned char *saved = (unsigned char *)(((unsigned long)registers + 15) & ~15UL);
	int done;

	if (address - lent.begin < lent.size)
	{
		const unsigned long index = (address - lent.begin) >> 12;

		if ((frame[0] & 1) || !lent.physical || !(lent.out[index >> 3] & (1 << (index & 7))))
			return 0;
		if (page_is_lent_code(address & ~4095UL))
		{
			if (!(frame[3] & 0x200UL) || KeGetCurrentIrql() > APC_LEVEL)
				return 0;
			__asm__ __volatile__("sti" : : : "memory");
			__asm__ __volatile__("fxsave (%0)" : : "r"(saved) : "memory");
			done = lent_code_in(address & ~4095UL);
			__asm__ __volatile__("fxrstor (%0)" : : "r"(saved) : "memory");
			__asm__ __volatile__("cli" : : : "memory");
			if (!done)
				__asm__ __volatile__("movl %0, %%cr2" : : "r"(address) : "memory");
			return done;
		}
		/* (not from inside the pager: its lists are in the middle of a change) */
		if (lent.frames && lent.top - lent.frames < LENT_RESERVE && (frame[3] & 0x200UL) &&
			KeGetCurrentIrql() <= APC_LEVEL && pager_lock.OwningThread != (void *)KeGetCurrentThread())
		{
			__asm__ __volatile__("sti" : : : "memory");
			__asm__ __volatile__("fxsave (%0)" : : "r"(saved) : "memory");
			lent_refill();
			__asm__ __volatile__("fxrstor (%0)" : : "r"(saved) : "memory");
			__asm__ __volatile__("cli" : : : "memory");
		}
		/* (interrupts off; another thread may have had it back meanwhile) */
		if (!(lent.out[index >> 3] & (1 << (index & 7))))
			return 1;
		if (lent.top == lent.frames)
			return 0;
		lent_page_in(lent.begin + (index << 12), lent.physical[--lent.top], 0);
		lent.returned++;
		if (lent.top - lent.frames < lent.lowest)
			lent.lowest = lent.top - lent.frames;
		return 1;
	}
	/* (not a page of ours, a protection fault on a page that is present, a fault with interrupts off or above APC
	level: the kernel's) */
	if ((!id && !borrowed_address(address)) || (frame[0] & 1) || !(frame[3] & 0x200UL) || KeGetCurrentIrql() > APC_LEVEL)
		return 0;
	__asm__ __volatile__("sti" : : : "memory");
	__asm__ __volatile__("fxsave (%0)" : : "r"(saved) : "memory");
	done = pager_fault_work(address, frame, id);
	__asm__ __volatile__("fxrstor (%0)" : : "r"(saved) : "memory");
	__asm__ __volatile__("cli" : : : "memory");
	if (!done)
		__asm__ __volatile__("movl %0, %%cr2" : : "r"(address) : "memory");
	return done;
}


/* IO GUARD. A drive moves a transfer's bytes by their physical addresses, and the kernel locks the transfer's pages
first (2 more in each one's entry of its page-frame database, which for the pool's memory is also its map at
0x80000000: not writable there while locked) and unlocks them as the transfer completes, finding the pages through
the page tables each time. A page of ours that the clock took out between the two was written by the drive after it
had another owner, its unlock went to whatever frame held the address by then, and the pager's next copy into a
frame left locked faulted (the 64 MB rig: Last Resort after two games of Epitaph; END GAME after Last Resort). So the
file layer asks here first: each of the transfer's pages that is the pager's is brought in (a read's written to, so
the clock writes it back: the drive's own writes set no dirty bit) and kept in its frame, which the clock then passes
over, until xbox_pager_io_end; an overlapped transfer is waited for on the thread that started it (xbox_pager_io_wait:
it completes as it would have, its event and completion port as the kernel gives them). Only the pager's addresses:
every other transfer goes as before. */
static int pager_servable(unsigned long address, unsigned long id)
{
	return id <= PAGER_BLOCK_PAGES ? address - block_base < block_used : pager_paged && (address >= tags_begin ||
		(split_active && address - split_begin < split_end - split_begin));
}

static const char *pager_part(unsigned long address)
{
	const unsigned long id = page_id(address);

	if (id <= PAGER_BLOCK_PAGES)
		return "the blocks'";
	if (address >= tags_begin)
		return "the tags'";
	if (split_active && address - split_begin < split_end - split_begin)
		return "the page cache's processor part";
	return "the split's tables or the hole";
}

static int pager_io_touches(unsigned long begin, unsigned long end)
{
	if (block_base && end > block_base && begin < block_base + PAGER_BLOCKS)
		return 1;
	return pool_extra && end > paged_base && begin < XBOX_WINDOW_END;
}

/* 1: kept in its frame; 2: nothing to keep (not the pager's, or memory of its own); 0: could not be kept */
static int pager_page_keep(unsigned long page, int read)
{
	const unsigned long id = page_id(page);
	int tries;

	if (!id)
		return 2;
	for (tries = 0; tries < 16; tries++)
	{
		unsigned long entry = *pager_pte(page), frame;

		if (!(entry & PAGER_PRESENT))
		{
			if (!pager_servable(page, id))
				return 0;
			/* (a touch brings it in as any other would; a read's page is written to (an atomic or of 0: its bytes stay),
			so its dirty bit is set) */
			if (read)
				__asm__ __volatile__("lock orb $0, (%0)" : : "r"(page) : "memory", "cc");
			else
				(void)*(volatile const unsigned char *)page;
		}
		RtlEnterCriticalSection(&pager_lock);
		entry = *pager_pte(page);
		if (entry & PAGER_PRESENT)
		{
			frame = frame_of_physical(entry & 0xFFFFF000UL);
			if (frame >= frame_count || frame_owner[frame] != id)
			{
				RtlLeaveCriticalSection(&pager_lock);
				return 2;
			}
			if (frame >= sizeof(frame_pins) || frame_pins[frame] == 0xFF)
			{
				RtlLeaveCriticalSection(&pager_lock);
				return 0;
			}
			frame_pins[frame]++;
			pins_total++;
			if (read)
				__sync_fetch_and_or(pager_pte(page), PAGER_ACCESSED | PAGER_DIRTY);
			RtlLeaveCriticalSection(&pager_lock);
			return 1;
		}
		RtlLeaveCriticalSection(&pager_lock);
	}
	return 0;
}

/* the page kept by xbox_pager_io_begin let go, once the kernel has unlocked its frame (its entry writable again: a
short wait, *waited ms of a 20 ms budget for the transfer) */
static void pager_page_release(unsigned long page, int read, unsigned long *waited)
{
	const unsigned long id = page_id(page);
	unsigned long entry, frame;

	if (!id)
		return;
	entry = *pager_pte(page);
	if (!(entry & PAGER_PRESENT))
		return;
	frame = frame_of_physical(entry & 0xFFFFF000UL);
	if (frame >= frame_count || frame >= sizeof(frame_pins) || frame_owner[frame] != id || !frame_pins[frame])
		return;
	while (frame_kernel_busy(frame) && *waited < 20)
	{
		pager_pause_ms(1);
		(*waited)++;
	}
	RtlEnterCriticalSection(&pager_lock);
	if (frame_pins[frame])
	{
		frame_pins[frame]--;
		pins_total--;
	}
	if (read && (*pager_pte(page) & PAGER_PRESENT))
		__sync_fetch_and_or(pager_pte(page), PAGER_DIRTY);
	RtlLeaveCriticalSection(&pager_lock);
}

int xbox_pager_io_begin(const void *buffer, unsigned long bytes, int read)
{
	const unsigned long begin = (unsigned long)buffer, end = begin + bytes;
	unsigned long page, pages, waited = 0, kept = 0;
	char text[240];

	/* (into the program's own data: the drive needs the pages there, and they are not lent while it may still write) */
	if (bytes && end >= begin && begin < 0x04000000UL)
	{
		const unsigned long slot = (unsigned long)InterlockedIncrement((LONG *)&lent_transfer_next) % LENT_TRANSFERS;

		lent_transfers[slot].begin = begin;
		lent_transfers[slot].end = end;
		for (page = begin & ~4095UL; page < end; page += 4096)
			(void)*(volatile const unsigned char *)page;
		return 0;
	}
	if (!bytes || end < begin || !pager_io_touches(begin, end))
		return 0;
	pages = ((end + 4095) >> 12) - (begin >> 12);
	/* (more than a quarter of the frames: left as it was; the clock must keep frames to give) */
	if (pages > frame_count / 4)
	{
		io_left++;
		if (io_left <= 8 || !(io_left & (io_left - 1)))
		{
			snprintf(text, sizeof(text), "halo3-xbox: pager: a %s of %lu KB at %08lx (%s) is more than a quarter of the "
				"pager's %lu frames: not kept (%lu such) (IO GUARD)\n", read ? "read" : "write", bytes >> 10, begin,
				pager_part(begin), frame_count, io_left);
			nx_print(text);
		}
		return 0;
	}
	/* (other transfers' pages first: at most a third of the frames kept at once) */
	while (pins_total + pages > frame_count / 3 && waited < 2000)
	{
		pager_pause_ms(1);
		waited++;
	}
	for (page = begin & ~4095UL; page < end; page += 4096)
	{
		const int result = pager_page_keep(page, read);

		if (result == 1)
			kept++;
		else if (!result)
		{
			unsigned long back, ignored = 20;

			for (back = begin & ~4095UL; back < page; back += 4096)
				pager_page_release(back, read, &ignored);
			io_left++;
			snprintf(text, sizeof(text), "halo3-xbox: pager: a %s of %lu KB at %08lx (%s): its page %08lx could not be kept "
				"in memory, so the transfer goes as it was (IO GUARD)\n", read ? "read" : "write", bytes >> 10, begin,
				pager_part(begin), page);
			nx_print(text);
			return 0;
		}
	}
	if (!kept)
		return 0;
	io_kept++;
	io_kept_pages += kept;
	if (io_kept <= 12 || !(io_kept & (io_kept - 1)))
	{
		snprintf(text, sizeof(text), "halo3-xbox: pager: a %s of %lu bytes at %08lx (%s): %lu of its pages kept in their "
			"frames until the drive is done (%lu transfers, %lu pages so far; %lu not kept) (IO GUARD)\n",
			read ? "read" : "write", bytes, begin, pager_part(begin), kept, io_kept, io_kept_pages, io_left);
		nx_print(text);
	}
	return 1;
}

/* an overlapped transfer that began kept: the thread that started it waits for its status (the kernel writes it once
the drive is done, in a kernel APC, which a wait that is not alertable still lets run) */
void xbox_pager_io_wait(volatile long *status)
{
	unsigned long waited = 0;

	while (*status == STATUS_PENDING && waited < 60000)
	{
		pager_pause_ms(1);
		waited++;
	}
	if (*status == STATUS_PENDING)
		nx_print("halo3-xbox: pager: a kept transfer still pending after 60 s: its pages let go (IO GUARD)\n");
}

void xbox_pager_io_end(const void *buffer, unsigned long bytes, int read)
{
	const unsigned long begin = (unsigned long)buffer, end = begin + bytes;
	unsigned long page, waited = 0;

	for (page = begin & ~4095UL; page < end; page += 4096)
		pager_page_release(page, read, &waited);
}
