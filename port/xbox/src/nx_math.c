/*
NX_MATH.C

The C library's math functions nxdk only stubs: its PDCLib objects for
these assert (and stop the console) when called. The game reaches lrintf
from its HUD; the rest are here so that nothing else can stop it the same
way. Each family defines the same names as the object it replaces, so the
linker never pulls that object in. The x87 does the rounding; the others
are the plain formulas, precise enough for a game.
*/

#include <math.h>
#include <stdint.h>

/* ---------- rounding to integers (the x87's current mode: to nearest) */

static long round_to_long(double value)
{
	long result;

	__asm__ __volatile__("fistpl %0" : "=m"(result) : "t"(value) : "st");
	return result;
}

static long long round_to_long_long(double value)
{
	long long result;

	__asm__ __volatile__("fistpll %0" : "=m"(result) : "t"(value) : "st");
	return result;
}

long lrint(double value) { return round_to_long(value); }
long lrintf(float value) { return round_to_long(value); }
long lrintl(long double value) { return round_to_long((double)value); }
long long llrint(double value) { return round_to_long_long(value); }
long long llrintf(float value) { return round_to_long_long(value); }
long long llrintl(long double value) { return round_to_long_long((double)value); }

