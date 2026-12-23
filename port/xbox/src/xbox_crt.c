/*
XBOX_CRT.C

The Microsoft C runtime names the game and upstream's runtime call that
nxdk's C library (PDCLib) lacks or answers differently, as on the PC port
where msvcrt.dll answers them:
  - the import slots (__imp__name) of the functions upstream's runtime
    declares imported, each pointing at PDCLib's function or at one here;
  - MSVC's printf family (crt_printf.c formats; the MS names and their
    return values are here) and a wide one;
  - small pieces: 64-bit time, case-blind wide compares, the FPU control
    word, _invalid_parameter, and the PowerPC timebase the game reads.
*/

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nx.h"

#define GAME_NAME(name) __asm__("_" #name)

typedef unsigned short wide;

int port_xbox_vsnprintf(char *buffer, size_t count, const char *format, va_list arguments);
int port_xbox_vsprintf(char *buffer, const char *format, va_list arguments);

/* ---------- MSVC's printf names */

#ifndef HALO3_RXDK
/* _vsnprintf: -1 when the text does not fit, and then no terminator */
int crt_vsnprintf(char *buffer, size_t count, const char *format, va_list arguments) GAME_NAME(_vsnprintf);
int crt_vsnprintf(char *buffer, size_t count, const char *format, va_list arguments)
{
	char *scratch;
	int length;

	if (!count)
		return -1;
	/* formatted whole first, so the untruncated part matches MSVC's */
	scratch = malloc(count + 1);
	if (!scratch)
		return -1;
	length = port_xbox_vsnprintf(scratch, count + 1, format, arguments);
	if (length < 0 || (size_t)length > count)
	{
		memcpy(buffer, scratch, count);
		free(scratch);
		return -1;
	}
	memcpy(buffer, scratch, (size_t)length + 1 > count ? count : (size_t)length + 1);
	free(scratch);
	return length;
}

/* vsprintf_s: an empty string and -1 when it does not fit */
int crt_vsprintf_s(char *buffer, size_t size, const char *format, va_list arguments) GAME_NAME(vsprintf_s);
int crt_vsprintf_s(char *buffer, size_t size, const char *format, va_list arguments)
{
	int length;

	if (!buffer || !size)
		return -1;
	length = port_xbox_vsnprintf(buffer, size, format, arguments);
	if (length < 0 || (size_t)length >= size)
	{
		buffer[0] = 0;
		return -1;
	}
	return length;
}

static int crt_sprintf_s(char *buffer, size_t size, const char *format, ...)
{
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = crt_vsprintf_s(buffer, size, format, arguments);
	va_end(arguments);
	return length;
}

static int crt_vsprintf(char *buffer, const char *format, va_list arguments)
{
	return port_xbox_vsprintf(buffer, format, arguments);
}
#else
static int crt_sprintf_s(char *buffer, size_t size, const char *format, ...)
{
	va_list arguments;
	int length;

	if (!buffer || !size)
		return -1;
	va_start(arguments, format);
	length = vsnprintf(buffer, size, format, arguments);
	va_end(arguments);
	return length;
}

static int crt_vsprintf(char *buffer, const char *format, va_list arguments)
{
	return vsprintf(buffer, format, arguments);
}
#endif /* HALO3_RXDK */

/* ---------- a wide printf: the conversions the game's text uses (%s and %ls
wide, %S and %hs narrow, %c and %C, integers, reals); the numbers go through
the narrow formatter */

static void wide_put(wide *buffer, size_t capacity, size_t *length, wide c)
{
	if (*length + 1 < capacity)
		buffer[*length] = c;
	(*length)++;
}

static int wide_vsnprintf(wide *buffer, size_t capacity, const wide *format, va_list arguments)
{
	size_t length = 0;

	while (*format)
	{
		char specification[32];
		size_t spec_length = 0;
		int narrow = 0, wide_text = 0, long_long = 0, width = -1, precision = -1, left = 0;
		wide conversion;

		if (*format != '%')
		{
			wide_put(buffer, capacity, &length, *format++);
			continue;
		}
		format++;
		if (*format == '%')
		{
			wide_put(buffer, capacity, &length, *format++);
			continue;
		}
		specification[spec_length++] = '%';
		/* flags, width, precision */
		while (*format && strchr("-+ #0", (char)*format) && spec_length < 16)
		{
			if (*format == '-')
				left = 1;
			specification[spec_length++] = (char)*format++;
		}
		if (*format == '*')
		{
			width = va_arg(arguments, int);
			spec_length += (size_t)snprintf(specification + spec_length, sizeof(specification) - spec_length, "%d", width);
			format++;
		}
		else
		{
			while (*format >= '0' && *format <= '9' && spec_length < 24)
				specification[spec_length++] = (char)*format++;
		}
		if (*format == '.')
		{
			specification[spec_length++] = (char)*format++;
			if (*format == '*')
			{
				precision = va_arg(arguments, int);
				spec_length += (size_t)snprintf(specification + spec_length, sizeof(specification) - spec_length, "%d",
					precision);
				format++;
			}
			else
			{
				precision = 0;
				while (*format >= '0' && *format <= '9' && spec_length < 28)
				{
					precision = precision * 10 + (*format - '0');
					specification[spec_length++] = (char)*format++;
				}
			}
		}
		/* size prefixes */
		for (;;)
		{
			if (*format == 'h')
				narrow = 1, format++;
			else if (*format == 'l' || *format == 'w')
			{
				wide_text = 1;
				format++;
				if (*format == 'l')
					long_long = 1, format++;
			}
			else if (*format == 'I' && format[1] == '6' && format[2] == '4')
				long_long = 1, format += 3;
			else if (*format == 'I' && format[1] == '3' && format[2] == '2')
				format += 3;
			else
				break;
		}
		conversion = *format ? *format++ : 0;
		if (conversion == 's' || conversion == 'S')
		{
			/* %s is wide in a wide format, %S narrow; h and l say which outright */
			int is_wide = conversion == 's' ? !narrow : wide_text;
			const void *text = va_arg(arguments, const void *);
			size_t count = 0, index, pad = 0;
			int field;

			if (!text)
				text = is_wide ? (const void *)L"(null)" : (const void *)"(null)";
			if (is_wide)
			{
				const wide *w = text;

				while (w[count] && (precision < 0 || count < (size_t)precision))
					count++;
			}
			else
			{
				const char *n = text;

				while (n[count] && (precision < 0 || count < (size_t)precision))
					count++;
			}
			field = 0;
			for (index = 1; index < spec_length; index++)
			{
				if (specification[index] >= '0' && specification[index] <= '9' && specification[index - 1] != '.')
				{
					field = atoi(specification + index);
					break;
				}
				if (specification[index] == '.')
					break;
			}
			if (field > 0 && (size_t)field > count)
				pad = (size_t)field - count;
			if (!left)
				for (index = 0; index < pad; index++)
					wide_put(buffer, capacity, &length, ' ');
			for (index = 0; index < count; index++)
				wide_put(buffer, capacity, &length, is_wide ? ((const wide *)text)[index] :
					(wide)(unsigned char)((const char *)text)[index]);
			if (left)
				for (index = 0; index < pad; index++)
					wide_put(buffer, capacity, &length, ' ');
			continue;
		}
		if (conversion == 'c' || conversion == 'C')
		{
			wide_put(buffer, capacity, &length, (wide)va_arg(arguments, int));
			continue;
		}
		{
			char text[128];
			size_t index;
			int count;

			if (strchr("diouxX", (char)conversion))
			{
				if (long_long)
				{
					specification[spec_length++] = 'l';
					specification[spec_length++] = 'l';
				}
				specification[spec_length++] = (char)conversion;
				specification[spec_length] = 0;
				count = long_long ? snprintf(text, sizeof(text), specification, va_arg(arguments, long long)) :
					snprintf(text, sizeof(text), specification, va_arg(arguments, int));
			}
			else if (strchr("feEgGaA", (char)conversion))
			{
				double value = va_arg(arguments, double);
				char real_format[40];

				specification[spec_length++] = (char)conversion;
				specification[spec_length] = 0;
				strcpy(real_format, specification);
				count = crt_sprintf_s(text, sizeof(text), real_format, value);
			}
			else if (conversion == 'p')
			{
				count = snprintf(text, sizeof(text), "%08lX", (unsigned long)va_arg(arguments, void *));
			}
			else
				continue;
			for (index = 0; count > 0 && index < (size_t)count && text[index]; index++)
				wide_put(buffer, capacity, &length, (wide)(unsigned char)text[index]);
		}
	}
	if (capacity)
		buffer[length < capacity ? length : capacity - 1] = 0;
	return (int)length;
}

/* _vsnwprintf_s(buffer, size, count, format, arguments): count _TRUNCATE
(-1) truncates and returns -1; otherwise text that does not fit empties the
buffer */
static int crt_vsnwprintf_s(wide *buffer, size_t size, size_t count, const wide *format, va_list arguments)
{
	size_t limit = count == (size_t)-1 ? size : (count + 1 < size ? count + 1 : size);
	int length;

	if (!buffer || !size)
		return -1;
	length = wide_vsnprintf(buffer, limit, format, arguments);
	if (length < 0 || (size_t)length >= limit)
	{
		if (count != (size_t)-1)
			buffer[0] = 0;
		return -1;
	}
	return length;
}

/* ---------- strings */

static wide wide_lower(wide c)
{
	return c >= 'A' && c <= 'Z' ? (wide)(c + 32) : c;
}

static int crt_wcsicmp(const wide *a, const wide *b)
{
	while (*a && wide_lower(*a) == wide_lower(*b))
		a++, b++;
	return (int)wide_lower(*a) - (int)wide_lower(*b);
}

static int crt_wcsnicmp(const wide *a, const wide *b, size_t count)
{
	for (; count; count--, a++, b++)
	{
		if (wide_lower(*a) != wide_lower(*b) || !*a)
			return (int)wide_lower(*a) - (int)wide_lower(*b);
	}
	return 0;
}

static int crt_iswalnum(unsigned int c)
{
	return c < 128 && isalnum((int)c);
}

static int crt_strcpy_s(char *destination, size_t size, const char *source)
{
	size_t length;

	if (!destination || !size)
		return EINVAL;
	if (!source)
	{
		destination[0] = 0;
		return EINVAL;
	}
	length = strlen(source);
	if (length >= size)
	{
		destination[0] = 0;
		return ERANGE;
	}
	memcpy(destination, source, length + 1);
	return 0;
}

static long long crt_atoi64(const char *text)
{
	return strtoll(text, NULL, 10);
}

static int *crt_errno(void)
{
	return &errno;
}

/* ---------- time (the console's clock taken as UTC: nxdk has no time zones) */

static struct tm *crt_localtime64(const long long *timer)
{
	time_t value = (time_t)*timer;

	return gmtime(&value);
}

static int crt_localtime64_s(struct tm *out, const long long *timer)
{
	struct tm *local;

	if (!out || !timer)
		return EINVAL;
	local = crt_localtime64(timer);
	if (!local)
		return EINVAL;
	*out = *local;
	return 0;
}

static char *crt_ctime64(const long long *timer)
{
	static char text[32];
	static const char *const days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
	static const char *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct",
		"Nov", "Dec" };
	struct tm *t = crt_localtime64(timer);

	if (!t)
		return NULL;
	snprintf(text, sizeof(text), "%s %s %2d %02d:%02d:%02d %d\n", days[t->tm_wday % 7], months[t->tm_mon % 12],
		t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec, t->tm_year + 1900);
	return text;
}

/* ---------- ldexp (nxdk's C library has no maths; nx_math.c builds scalbn on
this): x times 2 to the e, through powers of two made from exponent bits */

static double power_of_two(int exponent)
{
	union
	{
		double value;
		unsigned long long bits;
	} power;

	power.bits = (unsigned long long)(exponent + 1023) << 52;
	return power.value;
}

double ldexp(double x, int exponent)
{
	if (x == 0.0 || x != x)
		return x;
	while (exponent > 1023)
	{
		x *= power_of_two(1023);
		exponent -= 1023;
	}
	while (exponent < -1022)
	{
		x *= power_of_two(-1022);
		exponent += 1022;
	}
	return x * power_of_two(exponent);
}

/* ---------- the FPU and the CRT's error hook */

/* the game sets the FPU's precision and exceptions through _controlfp; its
floats are SSE code here and its doubles x87 at the console's default
(double precision), which stays */
unsigned int crt_controlfp(unsigned int new_value, unsigned int mask) GAME_NAME(_controlfp);
unsigned int crt_controlfp(unsigned int new_value, unsigned int mask)
{
	(void)new_value;
	(void)mask;
	return 0x0009001F; /* _PC_53 | _RC_NEAR | all exceptions masked */
}

unsigned int crt_clearfp(void) GAME_NAME(_clearfp);
unsigned int crt_clearfp(void)
{
	return 0;
}

void crt_invalid_parameter(const wide *expression, const wide *function, const wide *file, unsigned int line,
	unsigned long reserved) GAME_NAME(_invalid_parameter);
void crt_invalid_parameter(const wide *expression, const wide *function, const wide *file, unsigned int line,
	unsigned long reserved)
{
	(void)expression;
	(void)function;
	(void)file;
	(void)line;
	(void)reserved;
	nx_print("halo3-xbox: the C runtime was given an invalid parameter\n");
}

/* the PowerPC timebase (49.875 MHz on the 360), which the game reads with
mftb: the console's cycle counter, scaled to the same rate */
unsigned long long crt_mftb(void) GAME_NAME(__mftb);
unsigned long long crt_mftb(void)
{
	return nx_microseconds() * 49875 / 1000;
}

/* LIVE UI fix (build 73 fix): strpbrk, which the game's path and script helpers call (cseries.cpp, async_helpers.cpp,
game.cpp) through an import slot nothing filled: the link's generated stand-in stopped the game */
static char *crt_strpbrk(const char *text, const char *accept)
{
	for (; *text; text++)
	{
		const char *candidate;

		for (candidate = accept; *candidate; candidate++)
			if (*text == *candidate)
				return (char *)text;
	}
	return 0;
}

/* ---------- the import slots */

#define IMPORT(name, function) void *const crt_import_##name __asm__("__imp__" #name) = (void *)(function)

IMPORT(_atoi64, crt_atoi64);
IMPORT(_controlfp, crt_controlfp);
IMPORT(_ctime64, crt_ctime64);
IMPORT(_errno, crt_errno);
IMPORT(_localtime64, crt_localtime64);
IMPORT(_localtime64_s, crt_localtime64_s);
IMPORT(_vsnwprintf_s, crt_vsnwprintf_s);
IMPORT(_wcsicmp, crt_wcsicmp);
IMPORT(_wcsnicmp, crt_wcsnicmp);
IMPORT(fflush, fflush);
IMPORT(fgets, fgets);
IMPORT(fopen, fopen);
IMPORT(fread, fread);
IMPORT(fscanf, fscanf);
IMPORT(fseek, fseek);
IMPORT(ftell, ftell);
IMPORT(fwrite, fwrite);
IMPORT(iswalnum, crt_iswalnum);
IMPORT(ldexp, ldexp);
IMPORT(rand, rand);
IMPORT(sprintf_s, crt_sprintf_s);
IMPORT(srand, srand);
IMPORT(strchr, strchr);
IMPORT(strcpy_s, crt_strcpy_s);
IMPORT(strcspn, strcspn);
IMPORT(strncat, strncat);
IMPORT(strpbrk, crt_strpbrk);
IMPORT(vsprintf, crt_vsprintf);
