/* Checks nx_string.c's memcpy, memset and memcmp against the C library's, on the build machine:
   clang -m32 -O2 -fno-builtin port/xbox/tests/nx_string_test.c -o nx_string_test.exe && ./nx_string_test.exe */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *(*volatile library_copy)(void *, const void *, size_t) = memcpy;
static void *(*volatile library_fill)(void *, int, size_t) = memset;
static int (*volatile library_compare)(const void *, const void *, size_t) = memcmp;

#define NX_STRING_VECTORS_ALLOWED() vectors
static int vectors = 1;
#define memcpy nx_memcpy
#define memset nx_memset
#define memcmp nx_memcmp
#include "../src/nx_string.c"

#define SIZE 8192
static unsigned char a[SIZE], b[SIZE], c[SIZE], d[SIZE];

static int sign(int value) { return (value > 0) - (value < 0); }

int main(void)
{
	long round;
	int i;

	for (round = 0; round < 400000; round++)
	{
		const size_t size = rand() % (round & 1 ? 100 : round & 2 ? 700 : 3000);
		const size_t to = rand() % 4000, from = rand() % 4000;   /* (overlapping ones too) */

		vectors = round % 5 != 0;
		large_by_string = round % 7 == 0;
		if (round % 1000 == 0)
		{
			for (i = 0; i < SIZE; i++)
				a[i] = b[i] = (unsigned char)rand();
			library_copy(c, a, SIZE);
		}
		nx_memcpy(a + to, a + from, size);
		memmove(b + to, b + from, size);
		if (round % 3 == 0)
		{
			nx_memset(a + from, (int)round, size);
			library_fill(b + from, (int)round, size);
		}
		if (round % 16 == 0 && library_compare(a, b, SIZE))
			return printf("round %ld: different (%u bytes from %u to %u)\n", round, (unsigned)size, (unsigned)from, (unsigned)to), 1;
		library_copy(d, c, SIZE);
		d[from + size / 2] ^= (unsigned char)(round % 4);
		if (sign(nx_memcmp(c + from, d + from, size)) != sign(library_compare(c + from, d + from, size)))
			return printf("round %ld: memcmp\n", round), 1;
	}
	printf("nx_string: ok\n");
	return 0;
}
