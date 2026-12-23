/*
NX_STRING.C

The block memory functions, a word at a time.

nxdk's C library (PDCLib) copies, fills, moves and compares memory one
byte per loop pass, and it was built without optimisation: some fifteen
instructions a byte, each byte a load and a store through the emulator's
software memory unit. The game, the graphics device, the mixer and nxdk's
own network and USB stacks all go through these, so they are defined
here, where the linker finds them before the library: copies and fills
from 16 bytes up go through the vector registers (in interrupt code, which
may not touch those, through rep movsl and rep stosl), and memcmp compares
four bytes at a time until they differ.

The direction flag is clear on entry, as the calling convention requires;
memmove sets it only inside the one block that copies backwards, and
clears it again there.
*/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint32_t __attribute__((__may_alias__, __aligned__(1))) unaligned_word;

/* The interrupt level (the byte at 0x24 of the processor's record): the
vector registers are a thread's own only at the lowest. The kernel does not
keep them for interrupt and deferred-call code, which copies through here
too. (A test build supplies its own.) */
#ifndef NX_STRING_VECTORS_ALLOWED
static inline __attribute__((always_inline)) int vectors_allowed(void)
{
	unsigned char level;

	__asm__ __volatile__("movb %%fs:0x24, %0" : "=q"(level));
	return level == 0;
}
#define NX_STRING_VECTORS_ALLOWED() vectors_allowed()
#endif

typedef float four_floats __attribute__((vector_size(16)));

/* (build 94) From 16 bytes up: moves through the vector registers, the last
16 bytes as one unaligned move that may overlap the ones before it. The
string instructions this replaces cost some tens of cycles each to start,
and a copy made three of them (bytes to align, words, bytes left over).
The blocks must not overlap: the caller has checked. */
static inline __attribute__((always_inline)) void copy_apart(void *to, const void *from, size_t size)
{
	if (size <= 32)
	{
		__asm__ __volatile__(
			"movups (%1), %%xmm0\n\t"
			"movups -16(%1,%2), %%xmm1\n\t"
			"movups %%xmm0, (%0)\n\t"
			"movups %%xmm1, -16(%0,%2)\n\t"
			: : "r"(to), "r"(from), "r"(size) : "xmm0", "xmm1", "memory");
	}
	else if (size <= 64)
	{
		__asm__ __volatile__(
			"movups (%1), %%xmm0\n\t"
			"movups 16(%1), %%xmm1\n\t"
			"movups -32(%1,%2), %%xmm2\n\t"
			"movups -16(%1,%2), %%xmm3\n\t"
			"movups %%xmm0, (%0)\n\t"
			"movups %%xmm1, 16(%0)\n\t"
			"movups %%xmm2, -32(%0,%2)\n\t"
			"movups %%xmm3, -16(%0,%2)\n\t"
			: : "r"(to), "r"(from), "r"(size) : "xmm0", "xmm1", "xmm2", "xmm3", "memory");
	}
	else
	{
		/* the first 16 bytes, then from the destination's next 16-byte
		boundary 64 and 16 at a time, then the last 16 bytes. The Pentium III
		fetches nothing ahead by itself: a large copy asks for the lines it
		comes to (a prefetch of an address that is not there does nothing). */
		const size_t head = 16 - ((uintptr_t)to & 15);
		char *last_to = (char *)to + size - 16;
		const char *last_from = (const char *)from + size - 16;
		size_t blocks, sixteens;

		__asm__ __volatile__(
			"movups (%1), %%xmm0\n\t"
			"movups %%xmm0, (%0)\n\t"
			: : "r"(to), "r"(from) : "xmm0", "memory");
		to = (char *)to + head;
		from = (const char *)from + head;
		size -= head;
		blocks = size >> 6;
		sixteens = (size & 63) >> 4;
		if (blocks)
			__asm__ __volatile__(
				"1:\n\t"
				"prefetcht0 256(%1)\n\t"
				"prefetcht0 288(%1)\n\t"
				"movups (%1), %%xmm0\n\t"
				"movups 16(%1), %%xmm1\n\t"
				"movups 32(%1), %%xmm2\n\t"
				"movups 48(%1), %%xmm3\n\t"
				"movaps %%xmm0, (%0)\n\t"
				"movaps %%xmm1, 16(%0)\n\t"
				"movaps %%xmm2, 32(%0)\n\t"
				"movaps %%xmm3, 48(%0)\n\t"
				"addl $64, %1\n\t"
				"addl $64, %0\n\t"
				"decl %2\n\t"
				"jnz 1b\n\t"
				: "+r"(to), "+r"(from), "+r"(blocks) : : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
		for (; sixteens; sixteens--)
		{
			__asm__ __volatile__(
				"movups (%1), %%xmm0\n\t"
				"movaps %%xmm0, (%0)\n\t"
				: : "r"(to), "r"(from) : "xmm0", "memory");
			to = (char *)to + 16;
			from = (const char *)from + 16;
		}
		__asm__ __volatile__(
			"movups (%1), %%xmm0\n\t"
			"movups %%xmm0, (%0)\n\t"
			: : "r"(last_to), "r"(last_from) : "xmm0", "memory");
	}
}

/* set when this console's own copies showed the string instruction to be the
fastest for large blocks (nx_copy_pages) */
static int large_by_string;


/* (build 94) Whole pages (nx_kernel.c, xbox_mirror_copy: some hundreds of
kilobytes a frame, several times the second-level cache), both 16-byte
aligned and a multiple of 64 bytes long: the source fetched ahead, the
destination written past the caches. A store through the caches first reads
the line it is about to overwrite, and pushes something useful out. */
static void copy_past_caches(void *destination, const void *source, unsigned long size)
{
	size >>= 6;
	__asm__ __volatile__(
		"1:\n\t"
		"prefetchnta 256(%1)\n\t"
		"prefetchnta 288(%1)\n\t"
		"movaps (%1), %%xmm0\n\t"
		"movaps 16(%1), %%xmm1\n\t"
		"movaps 32(%1), %%xmm2\n\t"
		"movaps 48(%1), %%xmm3\n\t"
		"movntps %%xmm0, (%0)\n\t"
		"movntps %%xmm1, 16(%0)\n\t"
		"movntps %%xmm2, 32(%0)\n\t"
		"movntps %%xmm3, 48(%0)\n\t"
		"addl $64, %1\n\t"
		"addl $64, %0\n\t"
		"decl %2\n\t"
		"jnz 1b\n\t"
		"sfence\n\t"
		: "+r"(destination), "+r"(source), "+r"(size) : : "xmm0", "xmm1", "xmm2", "xmm3", "memory", "cc");
}

/* Which way is the fastest depends on the processor and its memory (the
emulator's order is not the console's): the first copies take the three ways
in turn, each timed, and the rest take the one with the lowest median cost.
Every way copies the same bytes. (One thread copies pages: the main one.) */
enum
{
	COPY_PAST_CACHES,
	COPY_REGISTERS,
	COPY_STRING,
	NUMBER_OF_COPY_WAYS,
	COPY_TRIALS = 31
};

static int copy_way = -1;
static unsigned long copy_costs[NUMBER_OF_COPY_WAYS];

static void copy_pages_by(int way, void *destination, const void *source, unsigned long size)
{
	if (way == COPY_PAST_CACHES)
		copy_past_caches(destination, source, size);
	else if (way == COPY_REGISTERS)
		copy_apart(destination, source, size);
	else
	{
		unsigned long words = size >> 2;

		__asm__ __volatile__("rep movsl" : "+D"(destination), "+S"(source), "+c"(words) : : "memory");
	}
}

/* the way in use and what each cost, in cycles a kilobyte; -1 while still measuring */
int nx_copy_pages_way(unsigned long costs[3])
{
	int way;

	for (way = 0; way < NUMBER_OF_COPY_WAYS; way++)
		costs[way] = copy_costs[way];
	return copy_way;
}

void nx_copy_pages(void *destination, const void *source, unsigned long size)
{
	if ((((uintptr_t)destination | (uintptr_t)source) & 15) || (size & 63) || !size || !NX_STRING_VECTORS_ALLOWED() ||
		(uintptr_t)destination - (uintptr_t)source < size || (uintptr_t)source - (uintptr_t)destination < size)
	{
		memcpy(destination, source, size);
		return;
	}
	if (copy_way >= 0 || size < 4096)
	{
		copy_pages_by(copy_way < 0 ? COPY_STRING : copy_way, destination, source, size);
		return;
	}
	{
		static unsigned long trials[NUMBER_OF_COPY_WAYS][COPY_TRIALS];
		static int count;
		const int way = count % NUMBER_OF_COPY_WAYS, trial = count / NUMBER_OF_COPY_WAYS;
		const unsigned long started = (unsigned long)__builtin_ia32_rdtsc();
		unsigned long cost;
		int at;

		copy_pages_by(way, destination, source, size);
		cost = ((unsigned long)__builtin_ia32_rdtsc() - started) / (size >> 10);
		/* kept in order: the middle one is the median */
		for (at = trial; at > 0 && trials[way][at - 1] > cost; at--)
			trials[way][at] = trials[way][at - 1];
		trials[way][at] = cost;
		if (++count == NUMBER_OF_COPY_WAYS * COPY_TRIALS)
		{
			int best = 0;

			for (at = 0; at < NUMBER_OF_COPY_WAYS; at++)
			{
				copy_costs[at] = trials[at][COPY_TRIALS / 2];
				if (copy_costs[at] < copy_costs[best])
					best = at;
			}
			large_by_string = copy_costs[COPY_STRING] < copy_costs[COPY_REGISTERS];
			copy_way = best;
		}
	}
}

