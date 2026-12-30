/*
NX_PROFILE.C

A sampling profiler for the console build: where the game's threads spend
their time, by address, in the log. Off unless HALO3_XBOX_PROFILE is set to a
number of seconds (the test disc's halo3-xbox.txt: xbox_disc.py --setting);
each period it logs the period's samples, most frequent first, and starts
again. port/xbox/tools/h3x_profile.py sums the lines by function with the
build's halo3.map.

How it samples. A thread above every other wakes each millisecond and looks
at the threads that registered themselves (the game's main thread, and each
of the game's own threads from its start routine). One that is not waiting
was running, or about to: the kernel took the processor from it at the timer
interrupt, and left on its stack the interrupt's frame, whose return address
is where the thread was. The frame is found by its shape: an address in the
executable's code, the kernel's code segment (8) and a flags word, in that
order, in the first words above the saved stack pointer. A thread that gave
the processor up by itself has no such frame; its first address in the
executable's code is counted instead (the call it is returning to), in a
separate count.

The machine has one processor, so the sampled threads do not run while this
one looks.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"

#define THREAD_MAXIMUM 12
#define TABLE_SIZE 16384 /* a power of two */
#define REPORT_ADDRESSES 6000
#define STACK_WORDS 160

/* KTHREAD.State */
#define THREAD_READY 1
#define THREAD_RUNNING 2
#define THREAD_STANDBY 3

struct profile_thread
{
	PKTHREAD thread;
	char name[20];
	unsigned long samples;      /* runnable at the tick, with an interrupt frame */
	unsigned long returning;    /* runnable, no interrupt frame: counted by its return address */
	unsigned long waiting;
	unsigned long time_before;  /* the kernel's count of the thread's milliseconds of processor, at the last report */
	unsigned long switches_before;
};

struct profile_entry
{
	unsigned long key;          /* the thread's index << 24 | address; 0 is empty */
	unsigned long count;
};

/* who called: the first address of the executable's code on the interrupted
thread's own stack, above the interrupt's frame. For a function that keeps
nothing on the stack (the copy and fill routines) that is its caller; for
others it is a caller further up or a stale word, which the sums make plain */
struct profile_pair
{
	unsigned long key, caller;
	unsigned long count;
};

static unsigned long code_low = 0x00010000UL, code_high = 0x01000000UL;

#define PAIR_TABLE_SIZE 8192
#define REPORT_PAIRS 600

static struct profile_pair *pairs;

static void count_pair(unsigned long key, unsigned long caller)
{
	unsigned long slot = ((key ^ (caller * 31UL)) * 2654435761UL) >> 19, probe;

	for (probe = 0; probe < 32; probe++)
	{
		struct profile_pair *pair = &pairs[(slot + probe) & (PAIR_TABLE_SIZE - 1)];

		if (pair->key == key && pair->caller == caller)
		{
			pair->count++;
			return;
		}
		if (!pair->key)
		{
			pair->key = key;
			pair->caller = caller;
			pair->count = 1;
			return;
		}
	}
}

/* HALO3_XBOX_PROFILE_STACK=1 (build 102): inclusive counts too: the share of the time spent under each call, however
deep (port/xbox/tools/h3x_stacks.py sums them). The program keeps no frame pointers, so the stack's words are walked: a
return address counts when the call before it goes to a function that begins at most STACK_FUNCTION bytes before the
address below it in the chain (the interrupted one first). A call through a pointer says nothing of where it went: it
counts once a call to the function it stands in is found above it. */
#define STACK_TABLE_SIZE 16384
#define STACK_REPORT 900
#define STACK_DEPTH_WORDS 6144

static struct profile_entry *stacks;
int nx_profile_detail; /* the game's own counts by object type (objects.cpp) go with the stacks */

#define STACK_FUNCTION 0x6000
#define STACK_PENDING 24

static int pointer_call_before(unsigned long address)
{
	const unsigned char *code = (const unsigned char *)address;
	int back;

	for (back = 2; back <= 7; back++)
		if (code[-back] == 0xFF && ((code[1 - back] >> 3) & 7) == 2)
			return 1;
	return 0;
}

static void count_stack(int index, unsigned long at, const unsigned long *cursor, const unsigned long *end)
{
	unsigned long seen[96], pending[STACK_PENDING];
	int seen_count = 0, pending_count = 0, look;

	if (end - cursor > STACK_DEPTH_WORDS)
		end = cursor + STACK_DEPTH_WORDS;
	for (; cursor < end; cursor++)
	{
		const unsigned long value = *cursor;
		unsigned long keep[2], key, slot, probe;
		int kept = 0, one;

		if (value < code_low + 16 || value >= code_high)
			continue;
		if (((const unsigned char *)value)[-5] == 0xE8)
		{
			const unsigned long target = value + *(const unsigned long *)(value - 4);

			if (at - target < STACK_FUNCTION)
				;
			else
			{
				for (look = pending_count - 1; look >= 0 && pending[look] - target >= STACK_FUNCTION; look--)
					;
				if (look < 0)
					continue;
				keep[kept++] = pending[look];
			}
			keep[kept++] = value;
			at = value;
			pending_count = 0;
		}
		else
		{
			if (pointer_call_before(value) && pending_count < STACK_PENDING)
				pending[pending_count++] = value;
			continue;
		}
		for (one = 0; one < kept; one++)
		{
			for (look = 0; look < seen_count && seen[look] != keep[one]; look++)
				;
			if (look < seen_count || seen_count == 96)
				continue;
			seen[seen_count++] = keep[one];
			key = ((unsigned long)index << 24) | keep[one];
			slot = (key * 2654435761UL) >> 18;
			for (probe = 0; probe < 64; probe++)
			{
				struct profile_entry *entry = &stacks[(slot + probe) & (STACK_TABLE_SIZE - 1)];

				if (entry->key && entry->key != key)
					continue;
				entry->key = key;
				entry->count++;
				break;
			}
		}
	}
}

static struct profile_thread threads[THREAD_MAXIMUM];
static volatile long thread_count;
static struct profile_entry *table;
static unsigned long table_used, table_dropped, ticks;
static unsigned long period_seconds;

void nx_profile_code_range(unsigned long low, unsigned long high)
{
	code_low = low;
	code_high = high;
}

/* called by a thread for itself */
void nx_profile_register(const char *name)
{
	long index;

	if (!period_seconds)
		return;
	index = __sync_fetch_and_add(&thread_count, 1);
	if (index >= THREAD_MAXIMUM)
	{
		__sync_fetch_and_sub(&thread_count, 1);
		return;
	}
	strncpy(threads[index].name, name ? name : "?", sizeof(threads[index].name) - 1);
	threads[index].thread = KeGetCurrentThread();
}

static void count(unsigned long key)
{
	unsigned long slot = (key * 2654435761UL) >> 18, probe;

	for (probe = 0; probe < 64; probe++)
	{
		struct profile_entry *entry = &table[(slot + probe) & (TABLE_SIZE - 1)];

		if (entry->key == key)
		{
			entry->count++;
			return;
		}
		if (!entry->key)
		{
			entry->key = key;
			entry->count = 1;
			table_used++;
			return;
		}
	}
	table_dropped++;
}

static void sample(int index)
{
	struct profile_thread *entry = &threads[index];
	PKTHREAD thread = entry->thread;
	const unsigned long *cursor, *end;
	unsigned long first = 0;
	int words;

	if (thread->State != THREAD_READY && thread->State != THREAD_STANDBY && thread->State != THREAD_RUNNING)
	{
		entry->waiting++;
		return;
	}
	cursor = (const unsigned long *)thread->KernelStack;
	end = (const unsigned long *)thread->StackBase;
	/* (a thread stopped with its stack pointer off a word, seen once: its words would be read past the stack's end) */
	if ((unsigned long)cursor < (unsigned long)thread->StackLimit || cursor >= end || ((unsigned long)cursor & 3))
		return;
	for (words = 0; words < STACK_WORDS && cursor + 2 < end; words++, cursor++)
	{
		const unsigned long value = cursor[0];

		if (value < code_low || value >= code_high)
			continue;
		/* the interrupt's frame: address, code segment, flags (bit 1 always
		set, the interrupt flag set, nothing above the ID flag) */
		if (cursor[1] == 8 && (cursor[2] & 0xFFC08202UL) == 0x00000202UL)
		{
			int above;

			entry->samples++;
			count(((unsigned long)index << 24) | value);
			if (stacks)
				count_stack(index, value, cursor + 3, end);
			for (above = 3; above < 3 + 40 && cursor + above < end; above++)
			{
				const unsigned long caller = cursor[above];

				if (caller >= code_low && caller < code_high)
				{
					count_pair(((unsigned long)index << 24) | value, caller);
					break;
				}
			}
			return;
		}
		if (!first)
			first = value;
	}
	if (first)
	{
		entry->returning++;
		count(0x80000000UL | ((unsigned long)index << 24) | first);
	}
}

/* Every thread's processor time, and the processor's own counts.

The kernel gives each clock tick (a millisecond) to one of: the thread it
interrupted (KTHREAD.KernelTime), deferred procedure calls (the processor
block's DpcTime) or interrupt handlers (its InterruptTime). The threads the
game registered are only some of the machine's: the console layer's own
(the log, the watchdog, the sound mixer, the network and USB stacks) and the
kernel's are found on the process's list of threads, with the address each
started at. The processor block is at fs:0x28 (its fields by offset: the
kernel's headers here do not declare it): the idle thread +8, the interrupt
count +0x10, DpcTime +0x14, InterruptTime +0x18. */
#define SYSTEM_THREAD_MAXIMUM 64

static struct
{
	PKTHREAD thread;
	unsigned long time, start;
	int seen;
} system_threads[SYSTEM_THREAD_MAXIMUM];
static unsigned long system_before[4];
static unsigned long long system_clock_before;
static unsigned long system_frames_before;

unsigned long xr_frame_count(void); /* port/xbox/render/xr_core.c */
unsigned long nx_pace_ticks(void); /* nx_pace.c: the game's ticks since the start */
static unsigned long system_ticks_before;

/* An A/B run (HALO3_XBOX_AB=1, with the profiler on): the code under test reads nx_ab_phase and takes the old way
in phase A (0), the new in phase B (1); the phase changes at each report, so that the two ways alternate through
one run and share its conditions (the emulator's speed swings with what else the computer runs). */
int nx_ab_phase = 1; /* (1 as well when no A/B run is on: a cut's code reads it as "on") */
static int ab_enabled;

static unsigned long processor_field(unsigned long offset)
{
	unsigned long value;

	__asm__ __volatile__("movl %%fs:(%1), %0" : "=r"(value) : "r"(0x28UL + offset));
	return value;
}

static void report_system(void)
{
	const unsigned long long now = nx_microseconds();
	const PKTHREAD idle = (PKTHREAD)processor_field(8);
	const unsigned long counts[4] = { idle ? idle->KernelTime : 0, processor_field(0x10), processor_field(0x14), processor_field(0x18) };
	PKPROCESS process = KeGetCurrentThread()->ApcState.Process;
	PLIST_ENTRY head = &process->ThreadListHead, entry;
	char text[900];
	int index, walked = 0;

	const unsigned long frames = xr_frame_count(), game_ticks = nx_pace_ticks();

	/* (the frames the renderer finished in the period: with the elapsed time, the period's frame rate; and, for an
	A/B run, which of the two ways the period ran) */
	snprintf(text, sizeof(text), "halo3-xbox: profile: system: %lu ms elapsed, %lu frames, %lu game ticks%s; idle %lu ms, deferred calls %lu ms, interrupt handlers %lu ms, %lu interrupts; threads by start address:",
		(unsigned long)((now - system_clock_before) / 1000), frames - system_frames_before, game_ticks - system_ticks_before,
		!ab_enabled ? "" : nx_ab_phase ? ", phase B" : ", phase A", counts[0] - system_before[0],
		counts[2] - system_before[2], counts[3] - system_before[3], counts[1] - system_before[1]);
	{
		/* (BUILD 77) the profiler's own cost: this thread's time in the period (it reports from its own thread) */
		static unsigned long own_before;
		const unsigned long own = KeGetCurrentThread()->KernelTime;
		char own_text[120];

		snprintf(own_text, sizeof(own_text), "halo3-xbox: profile: the profiler's own thread: %lu ms of the period\n",
			own - own_before);
		own_before = own;
		nx_log_quiet(own_text);
	}
	xbox_mirror_log_statistics();
	if (ab_enabled)
		nx_ab_phase ^= 1;
	system_frames_before = frames;
	system_ticks_before = game_ticks;
	memcpy(system_before, counts, sizeof(system_before));
	system_clock_before = now;
	for (index = 0; index < SYSTEM_THREAD_MAXIMUM; index++)
		system_threads[index].seen = 0;
	for (entry = head->Flink; entry && entry != head && walked < 200; entry = entry->Flink, walked++)
	{
		PKTHREAD thread = CONTAINING_RECORD(entry, KTHREAD, ThreadListEntry);
		int slot = -1;

		for (index = 0; index < SYSTEM_THREAD_MAXIMUM; index++)
		{
			if (system_threads[index].thread == thread)
			{
				slot = index;
				break;
			}
			if (slot < 0 && !system_threads[index].thread)
				slot = index;
		}
		if (slot < 0)
			continue;
		if (system_threads[slot].thread != thread)
		{
			system_threads[slot].thread = thread;
			system_threads[slot].time = 0;
			system_threads[slot].start = (unsigned long)((PETHREAD)thread)->StartAddress;
		}
		system_threads[slot].seen = 1;
		if (thread->KernelTime != system_threads[slot].time)
			snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx=%lu", system_threads[slot].start,
				thread->KernelTime - system_threads[slot].time);
		system_threads[slot].time = thread->KernelTime;
	}
	for (index = 0; index < SYSTEM_THREAD_MAXIMUM; index++)
		if (!system_threads[index].seen)
			system_threads[index].thread = NULL;
	snprintf(text + strlen(text), sizeof(text) - strlen(text), " (%d threads)\n", walked);
	nx_log_quiet(text);
}

static int by_count(const void *a, const void *b)
{
	const struct profile_entry *x = a, *y = b;

	return x->count < y->count ? 1 : x->count > y->count ? -1 : 0;
}

/* a line of the report, and a pause for the log to send it: at once, most of them were dropped */
static void report_line(const char *text)
{
	LARGE_INTEGER interval;

	nx_log_quiet(text);
	interval.QuadPart = -10 * 10000; /* ten milliseconds */
	KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static void report(void)
{
	struct profile_entry *sorted = nx_cpu_alloc(TABLE_SIZE * sizeof(struct profile_entry));
	unsigned long used = 0, index, shown;
	char text[900];
	long thread;

	if (!sorted)
		return;

	for (index = 0; index < TABLE_SIZE; index++)
		if (table[index].key)
			sorted[used++] = table[index];
	qsort(sorted, used, sizeof(sorted[0]), by_count);
	snprintf(text, sizeof(text), "halo3-xbox: profile: %lu ticks, %lu addresses%s;", ticks, used, table_dropped ? " (table full)" : "");
	for (thread = 0; thread < thread_count; thread++)
	{
		/* the processor each thread had, by the kernel's own count (a millisecond to whichever thread the clock
		interrupt found running), and how often it was switched to: the counts above say where a thread was
		while it could run, this says how much it did run */
		const unsigned long time_now = threads[thread].thread->KernelTime;
		const unsigned long switches_now = threads[thread].thread->ContextSwitches;

		snprintf(text + strlen(text), sizeof(text) - strlen(text), " %ld %s: %lu running, %lu returning, %lu waiting, %lu ms, %lu switches;",
			thread, threads[thread].name, threads[thread].samples, threads[thread].returning, threads[thread].waiting,
			time_now - threads[thread].time_before, switches_now - threads[thread].switches_before);
		threads[thread].time_before = time_now;
		threads[thread].switches_before = switches_now;
	}
	strcat(text, "\n");
	report_line(text);
	shown = used < REPORT_ADDRESSES ? used : REPORT_ADDRESSES;
	for (index = 0; index < shown; )
	{
		int in_line;

		strcpy(text, "halo3-xbox: profile:");
		for (in_line = 0; in_line < 16 && index < shown; in_line++, index++)
			snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx=%lu", sorted[index].key, sorted[index].count);
		strcat(text, "\n");
		report_line(text);
	}
	/* the pairs: the most frequent, unsorted beyond a threshold found by halving */
	if (!stacks)
	{
		unsigned long threshold = 1, above, pair_index;

		for (;;)
		{
			above = 0;
			for (pair_index = 0; pair_index < PAIR_TABLE_SIZE; pair_index++)
				above += pairs[pair_index].count >= threshold;
			if (above <= REPORT_PAIRS)
				break;
			threshold *= 2;
		}
		for (pair_index = 0; pair_index < PAIR_TABLE_SIZE; )
		{
			int in_line = 0;

			strcpy(text, "halo3-xbox: profile: pairs:");
			for (; in_line < 10 && pair_index < PAIR_TABLE_SIZE; pair_index++)
			{
				if (pairs[pair_index].count < threshold || !pairs[pair_index].key)
					continue;
				snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx>%08lx=%lu", pairs[pair_index].key,
					pairs[pair_index].caller, pairs[pair_index].count);
				in_line++;
			}
			if (in_line)
			{
				strcat(text, "\n");
				report_line(text);
			}
		}
		memset(pairs, 0, PAIR_TABLE_SIZE * sizeof(pairs[0]));
	}
	if (stacks)
	{
		used = 0;
		for (index = 0; index < STACK_TABLE_SIZE; index++)
			if (stacks[index].key)
				sorted[used++] = stacks[index];
		qsort(sorted, used, sizeof(sorted[0]), by_count);
		shown = used < STACK_REPORT ? used : STACK_REPORT;
		for (index = 0; index < shown; )
		{
			int in_line;

			strcpy(text, "halo3-xbox: profile: stack:");
			for (in_line = 0; in_line < 16 && index < shown; in_line++, index++)
				snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx=%lu", sorted[index].key, sorted[index].count);
			strcat(text, "\n");
			report_line(text);
		}
		memset(stacks, 0, STACK_TABLE_SIZE * sizeof(stacks[0]));
	}
	report_system();
	memset(table, 0, TABLE_SIZE * sizeof(table[0]));
	table_used = table_dropped = ticks = 0;
	for (thread = 0; thread < thread_count; thread++)
		threads[thread].samples = threads[thread].returning = threads[thread].waiting = 0;
	nx_cpu_free(sorted);
}

/* HALO3_XBOX_COUNTERS=1: what the processor waits for, by its own two event counters (the P6 family's: Intel's SDM,
volume 3): each report counts the next pair of events over its period, in everything that runs. Divide by the period's
"clocks" (not counted while the processor sleeps). A console's processor only: the emulator does not count. */
static const struct { const char *name; unsigned long event; } counter_events[] =
{
	{ "clocks", 0x0079 }, { "instructions", 0x00C0 },
	{ "clocks waiting for code", 0x0086 }, { "misses of the code TLB", 0x0085 },
	{ "clocks with data misses open (each counted)", 0x0048 }, { "clocks stalled for resources", 0x00A2 },
	{ "code asked of L2", 0x0F28 }, { "data asked of L2", 0x0F29 },
	{ "lines into L2", 0x0024 }, { "code from memory", 0x0068 },
	{ "branches", 0x00C4 }, { "branches guessed wrong", 0x00C5 },
};
static int counter_pair = -1;

static void counters_next(void)
{
	unsigned long low, high, selected[2], index;
	char text[200];

	if (counter_pair < 0)
		return;
	text[0] = 0;
	for (index = 0; index < 2; index++)
	{
		__asm__ __volatile__("rdpmc" : "=a"(low), "=d"(high) : "c"(index));
		snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s %s %lu thousand", index ? "," : "",
			counter_events[counter_pair * 2 + index].name, (unsigned long)((((unsigned long long)(high & 0xFF) << 32) | low) / 1000));
	}
	nx_print("halo3-xbox: counters:");
	nx_print(text);
	nx_print("\n");
	counter_pair = (counter_pair + 1) % (int)(sizeof(counter_events) / sizeof(counter_events[0]) / 2);
	for (index = 0; index < 2; index++)     /* (USR, OS; bit 22 of the first enables both) */
		selected[index] = counter_events[counter_pair * 2 + index].event | 0x30000UL | (index ? 0 : 0x400000UL);
	__asm__ __volatile__("wrmsr" : : "a"(0), "d"(0), "c"(0x186));
	for (index = 0; index < 2; index++)
		__asm__ __volatile__("wrmsr" : : "a"(0), "d"(0), "c"(0xC1 + index));
	__asm__ __volatile__("wrmsr" : : "a"(selected[1]), "d"(0), "c"(0x187));
	__asm__ __volatile__("wrmsr" : : "a"(selected[0]), "d"(0), "c"(0x186));
}

static unsigned long __stdcall profile_thread_main(void *parameter)
{
	LARGE_INTEGER interval;
	unsigned long long report_at = nx_microseconds() + (unsigned long long)period_seconds * 1000000ULL;

	(void)parameter;
	interval.QuadPart = -10000; /* a millisecond */
	for (;;)
	{
		long index, counted = thread_count;

		KeDelayExecutionThread(KernelMode, FALSE, &interval);
		ticks++;
		for (index = 0; index < counted; index++)
			sample((int)index);
		if (nx_microseconds() >= report_at)
		{
			counters_next();
			report();
			report_at = nx_microseconds() + (unsigned long long)period_seconds * 1000000ULL;
		}
	}
	return 0;
}

/* on the game's main thread, before the game starts */
void nx_profile_start(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_PROFILE");
	HANDLE thread;
	char text[120];

	period_seconds = setting ? strtoul(setting, NULL, 10) : 0;
	if (!period_seconds)
		return;
	setting = port_xbox_getenv("HALO3_XBOX_AB");
	ab_enabled = setting && setting[0] == '1';
	if (ab_enabled)
		nx_ab_phase = 0;
	table = calloc(TABLE_SIZE, sizeof(table[0]));
	pairs = calloc(PAIR_TABLE_SIZE, sizeof(pairs[0]));
	if (!table || !pairs)
	{
		period_seconds = 0;
		return;
	}
	setting = port_xbox_getenv("HALO3_XBOX_PROFILE_STACK");
	if (setting && setting[0] == '1')
		stacks = calloc(STACK_TABLE_SIZE, sizeof(stacks[0]));
	nx_profile_detail = stacks != NULL;
	setting = port_xbox_getenv("HALO3_XBOX_COUNTERS");
	if (setting && setting[0] == '1')
		counter_pair = 0;
	nx_profile_register("main");
	thread = nx_create_thread(32 * 1024, profile_thread_main, NULL, 0, NULL);
	if (thread)
		SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL);
	{
		/* (and the main thread's x87 control word: its precision bits, 8-9, say how the library's double
		arithmetic rounds) */
		unsigned short control;

		__asm__ __volatile__("fnstcw %0" : "=m"(control));
		snprintf(text, sizeof(text), "halo3-xbox: profile: sampling every millisecond, a report every %lu s; x87 control word %04x\n",
			period_seconds, (unsigned)control);
	}
	nx_print(text);
}

#ifdef HALO3_PROFILE_GENERATE
/* The program that records the compiler's profile (build/xbox.cmake, tools/profile_raw.py): the ends of its tables, which
the link sorts $A, $M, $Z, and the name that would bring the compiler's own library in. */
int __llvm_profile_runtime;
#pragma section(".lprfd$A", read, write)
#pragma section(".lprfd$Z", read, write)
#pragma section(".lprfc$A", read, write)
#pragma section(".lprfc$Z", read, write)
#pragma section(".lprfn$A", read)
#pragma section(".lprfn$Z", read)
#define PROFILE_END(section, name) __declspec(allocate(section)) __attribute__((used)) name = 1
PROFILE_END(".lprfd$A", unsigned long long h3prof_data_a);
PROFILE_END(".lprfd$Z", unsigned long long h3prof_data_z);
PROFILE_END(".lprfc$A", unsigned long long h3prof_counters_a);
PROFILE_END(".lprfc$Z", unsigned long long h3prof_counters_z);
PROFILE_END(".lprfn$A", const unsigned long long h3prof_names_a);
PROFILE_END(".lprfn$Z", const unsigned long long h3prof_names_z);
#endif
