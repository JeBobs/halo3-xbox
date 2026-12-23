/*
 * RXDK_COMPAT.H
 *
 * Force-included into RXDK-targeted translation units (port/xbox/rxdk,
 * port/xbox/src, port/xbox/render, halo3_runtime, halo3_bearssl) when
 * compiling with Clang against stock Xbox XDK 5849 (RXDK) headers.
 *
 * Mirrors Sunder's Tools/OXDK/shim/SunderOXDKCompat.h.
 * MSVC/XDK 5849 winbase.h hides Interlocked* behind !defined(_NTOS_).
 */
#pragma once

#ifndef HALO3_RXDK
#define HALO3_RXDK 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

long _InterlockedIncrement(long volatile *Addend);
long _InterlockedDecrement(long volatile *Addend);
long _InterlockedExchange(long volatile *Target, long Value);
long _InterlockedExchangeAdd(long volatile *Addend, long Value);
long _InterlockedCompareExchange(long volatile *Destination, long Exchange, long Comparand);

#ifdef __cplusplus
}
#endif

#ifndef InterlockedIncrement
#define InterlockedIncrement _InterlockedIncrement
#endif
#ifndef InterlockedDecrement
#define InterlockedDecrement _InterlockedDecrement
#endif
#ifndef InterlockedExchange
#define InterlockedExchange _InterlockedExchange
#endif
#ifndef InterlockedExchangeAdd
#define InterlockedExchangeAdd _InterlockedExchangeAdd
#endif
#ifndef InterlockedCompareExchange
#define InterlockedCompareExchange _InterlockedCompareExchange
#endif

/* XDK 5849 CRT (MSVC 7.1 / C89) declares _snprintf/_vsnprintf but not C99 snprintf.
 * Provide a C99-semantics snprintf wrapper when compiling C or C++ with RXDK headers. */
#ifndef HALO3_RXDK_SNPRINTF_DEFINED
#define HALO3_RXDK_SNPRINTF_DEFINED 1
#include <stdarg.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
int __cdecl _vsnprintf(char *buffer, size_t count, const char *format, va_list argptr);
#ifdef __cplusplus
}
#endif
static __inline int rxdk_snprintf(char *buffer, size_t count, const char *format, ...)
{
    va_list args;
    int len;
    if (!buffer || count == 0)
        return 0;
    va_start(args, format);
    len = _vsnprintf(buffer, count - 1, format, args);
    va_end(args);
    buffer[count - 1] = '\0';
    if (len < 0)
        return (int)(count - 1);
    return len;
}
static __inline int rxdk_vsnprintf(char *buffer, size_t count, const char *format, va_list args)
{
    int len;
    if (!buffer || count == 0)
        return 0;
    len = _vsnprintf(buffer, count - 1, format, args);
    buffer[count - 1] = '\0';
    if (len < 0)
        return (int)(count - 1);
    return len;
}
#ifndef snprintf
#define snprintf rxdk_snprintf
#endif
#ifndef vsnprintf
#define vsnprintf rxdk_vsnprintf
#endif
#endif

#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((unsigned long)-1)
#endif

#ifndef strtoll
#define strtoll _strtoi64
#endif

#if !defined(__cplusplus)
#include <math.h>
static __inline float rxdk_powf(float x, float y) { return (float)pow((double)x, (double)y); }
#ifndef powf
#define powf rxdk_powf
#endif
#endif

/* Clang supports _Static_assert in C11; ensure it is accepted in MS C mode. */
#if !defined(__cplusplus) && !defined(_Static_assert) && !defined(__clang__)
#define _Static_assert(expr, msg) typedef char _rxdk_static_assert_##__LINE__[(expr) ? 1 : -1]
#endif
