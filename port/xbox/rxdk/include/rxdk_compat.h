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

/* XDK 5849 stdarg.h uses MSVC's _ADDRESSOF() arithmetic, which Clang -O2 can miscompile
 * (especially inside variadic wrappers). Always use Clang's own varargs builtins. */
#include <stdarg.h>
#include <stddef.h>
#undef va_start
#undef va_arg
#undef va_end
#undef va_copy
#define va_start(ap, param) __builtin_va_start((ap), (param))
#define va_arg(ap, type)    __builtin_va_arg((ap), type)
#define va_end(ap)          __builtin_va_end((ap))
#define va_copy(dst, src)   __builtin_va_copy((dst), (src))

/* XDK 5849 CRT (MSVC 7.1 / C89) declares _snprintf/_vsnprintf but not C99 snprintf/vsnprintf.
 * Declare non-inline C functions implemented in rx_platform.cpp (never static inline variadics). */
#ifndef HALO3_RXDK_SNPRINTF_DEFINED
#define HALO3_RXDK_SNPRINTF_DEFINED 1
#ifdef __cplusplus
extern "C" {
#endif
int __cdecl _vsnprintf(char *buffer, size_t count, const char *format, va_list argptr);
int __cdecl snprintf(char *buffer, size_t count, const char *format, ...);
int __cdecl vsnprintf(char *buffer, size_t count, const char *format, va_list args);
#ifdef __cplusplus
}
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
