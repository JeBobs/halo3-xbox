/*
 * RX_WIN32_THUNKS.CPP
 *
 * Bridges halo3_game / halo3_sdk (which strip __stdcall via -D__stdcall=""
 * and expect MSVC 2005+ safe CRT helpers) to stock RXDK xapilib.lib
 * (__stdcall Name@N) and libcmt.lib (MSVC 7.1 CRT).
 *
 * All 37 Win32/XAPI decorations below were verified against xapilib.lib.
 */
#include <xboxkrnl/xboxkrnl.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CDECL_THUNK(name) __asm__("_" #name)

extern "C" {

/* ---- cdecl -> __stdcall Win32/XAPI forwarders ---- */
BOOL   cdecl_CloseHandle(HANDLE h) CDECL_THUNK(CloseHandle);
BOOL   cdecl_CloseHandle(HANDLE h) { return CloseHandle(h); }

LONG   cdecl_CompareFileTime(const FILETIME *a, const FILETIME *b) CDECL_THUNK(CompareFileTime);
LONG   cdecl_CompareFileTime(const FILETIME *a, const FILETIME *b) { return CompareFileTime(a, b); }

HANDLE cdecl_CreateEventA(LPSECURITY_ATTRIBUTES s, BOOL mr, BOOL is, LPCSTR n) CDECL_THUNK(CreateEventA);
HANDLE cdecl_CreateEventA(LPSECURITY_ATTRIBUTES s, BOOL mr, BOOL is, LPCSTR n) { return CreateEventA(s, mr, is, n); }

HANDLE cdecl_CreateMutexA(LPSECURITY_ATTRIBUTES s, BOOL io, LPCSTR n) CDECL_THUNK(CreateMutexA);
HANDLE cdecl_CreateMutexA(LPSECURITY_ATTRIBUTES s, BOOL io, LPCSTR n) { return CreateMutexA(s, io, n); }

HANDLE cdecl_CreateThread(LPSECURITY_ATTRIBUTES s, SIZE_T st, LPTHREAD_START_ROUTINE fn, LPVOID p, DWORD fl, LPDWORD id) CDECL_THUNK(CreateThread);
HANDLE cdecl_CreateThread(LPSECURITY_ATTRIBUTES s, SIZE_T st, LPTHREAD_START_ROUTINE fn, LPVOID p, DWORD fl, LPDWORD id) { return CreateThread(s, st, fn, p, fl, id); }

BOOL   cdecl_FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA fd) CDECL_THUNK(FindNextFileA);
BOOL   cdecl_FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA fd) { return FindNextFileA(h, fd); }

DWORD  cdecl_GetCurrentThreadId(void) CDECL_THUNK(GetCurrentThreadId);
DWORD  cdecl_GetCurrentThreadId(void) { return GetCurrentThreadId(); }

BOOL   cdecl_GetExitCodeThread(HANDLE h, LPDWORD code) CDECL_THUNK(GetExitCodeThread);
BOOL   cdecl_GetExitCodeThread(HANDLE h, LPDWORD code) { return GetExitCodeThread(h, code); }

DWORD  cdecl_GetFileSize(HANDLE h, LPDWORD hi) CDECL_THUNK(GetFileSize);
DWORD  cdecl_GetFileSize(HANDLE h, LPDWORD hi) { return GetFileSize(h, hi); }

DWORD  cdecl_GetLastError(void) CDECL_THUNK(GetLastError);
DWORD  cdecl_GetLastError(void) { return GetLastError(); }

void   cdecl_GetLocalTime(LPSYSTEMTIME st) CDECL_THUNK(GetLocalTime);
void   cdecl_GetLocalTime(LPSYSTEMTIME st) { GetLocalTime(st); }

void   cdecl_GetSystemTimeAsFileTime(LPFILETIME ft) CDECL_THUNK(GetSystemTimeAsFileTime);
void   cdecl_GetSystemTimeAsFileTime(LPFILETIME ft) { GetSystemTimeAsFileTime(ft); }

DWORD  cdecl_GetTickCount(void) CDECL_THUNK(GetTickCount);
DWORD  cdecl_GetTickCount(void) { return GetTickCount(); }

BOOL   cdecl_QueryPerformanceCounter(LARGE_INTEGER *pc) CDECL_THUNK(QueryPerformanceCounter);
BOOL   cdecl_QueryPerformanceCounter(LARGE_INTEGER *pc) { return QueryPerformanceCounter(pc); }

BOOL   cdecl_QueryPerformanceFrequency(LARGE_INTEGER *pf) CDECL_THUNK(QueryPerformanceFrequency);
BOOL   cdecl_QueryPerformanceFrequency(LARGE_INTEGER *pf) { return QueryPerformanceFrequency(pf); }

void   cdecl_RaiseException(DWORD code, DWORD flags, DWORD n, const ULONG_PTR *args) CDECL_THUNK(RaiseException);
void   cdecl_RaiseException(DWORD code, DWORD flags, DWORD n, const ULONG_PTR *args) { RaiseException(code, flags, n, args); }

BOOL   cdecl_ReleaseMutex(HANDLE h) CDECL_THUNK(ReleaseMutex);
BOOL   cdecl_ReleaseMutex(HANDLE h) { return ReleaseMutex(h); }

BOOL   cdecl_ReleaseSemaphore(HANDLE h, LONG cnt, LPLONG prev) CDECL_THUNK(ReleaseSemaphore);
BOOL   cdecl_ReleaseSemaphore(HANDLE h, LONG cnt, LPLONG prev) { return ReleaseSemaphore(h, cnt, prev); }

BOOL   cdecl_ResetEvent(HANDLE h) CDECL_THUNK(ResetEvent);
BOOL   cdecl_ResetEvent(HANDLE h) { return ResetEvent(h); }

DWORD  cdecl_ResumeThread(HANDLE h) CDECL_THUNK(ResumeThread);
DWORD  cdecl_ResumeThread(HANDLE h) { return ResumeThread(h); }

BOOL   cdecl_SetEndOfFile(HANDLE h) CDECL_THUNK(SetEndOfFile);
BOOL   cdecl_SetEndOfFile(HANDLE h) { return SetEndOfFile(h); }

BOOL   cdecl_SetEvent(HANDLE h) CDECL_THUNK(SetEvent);
BOOL   cdecl_SetEvent(HANDLE h) { return SetEvent(h); }

DWORD  cdecl_SetFilePointer(HANDLE h, LONG lo, PLONG hi, DWORD method) CDECL_THUNK(SetFilePointer);
DWORD  cdecl_SetFilePointer(HANDLE h, LONG lo, PLONG hi, DWORD method) { return SetFilePointer(h, lo, hi, method); }

void   cdecl_SetLastError(DWORD err) CDECL_THUNK(SetLastError);
void   cdecl_SetLastError(DWORD err) { SetLastError(err); }

BOOL   cdecl_SetThreadPriority(HANDLE h, int prio) CDECL_THUNK(SetThreadPriority);
BOOL   cdecl_SetThreadPriority(HANDLE h, int prio) { return SetThreadPriority(h, prio); }

void   cdecl_Sleep(DWORD ms) CDECL_THUNK(Sleep);
void   cdecl_Sleep(DWORD ms) { Sleep(ms); }

DWORD  cdecl_SuspendThread(HANDLE h) CDECL_THUNK(SuspendThread);
DWORD  cdecl_SuspendThread(HANDLE h) { return SuspendThread(h); }

BOOL   cdecl_SwitchToThread(void) CDECL_THUNK(SwitchToThread);
BOOL   cdecl_SwitchToThread(void) { return SwitchToThread(); }

DWORD  cdecl_TlsAlloc(void) CDECL_THUNK(TlsAlloc);
DWORD  cdecl_TlsAlloc(void) { return TlsAlloc(); }

BOOL   cdecl_TlsFree(DWORD idx) CDECL_THUNK(TlsFree);
BOOL   cdecl_TlsFree(DWORD idx) { return TlsFree(idx); }

LPVOID cdecl_TlsGetValue(DWORD idx) CDECL_THUNK(TlsGetValue);
LPVOID cdecl_TlsGetValue(DWORD idx) { return TlsGetValue(idx); }

BOOL   cdecl_TlsSetValue(DWORD idx, LPVOID val) CDECL_THUNK(TlsSetValue);
BOOL   cdecl_TlsSetValue(DWORD idx, LPVOID val) { return TlsSetValue(idx, val); }

LPVOID cdecl_VirtualAlloc(LPVOID addr, SIZE_T sz, DWORD type, DWORD prot) CDECL_THUNK(VirtualAlloc);
LPVOID cdecl_VirtualAlloc(LPVOID addr, SIZE_T sz, DWORD type, DWORD prot) { return VirtualAlloc(addr, sz, type, prot); }

BOOL   cdecl_VirtualFree(LPVOID addr, SIZE_T sz, DWORD type) CDECL_THUNK(VirtualFree);
BOOL   cdecl_VirtualFree(LPVOID addr, SIZE_T sz, DWORD type) { return VirtualFree(addr, sz, type); }

DWORD  cdecl_WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms) CDECL_THUNK(WaitForMultipleObjects);
DWORD  cdecl_WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL all, DWORD ms) { return WaitForMultipleObjects(n, h, all, ms); }

DWORD  cdecl_WaitForSingleObject(HANDLE h, DWORD ms) CDECL_THUNK(WaitForSingleObject);
DWORD  cdecl_WaitForSingleObject(HANDLE h, DWORD ms) { return WaitForSingleObject(h, ms); }

DWORD  cdecl_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alert) CDECL_THUNK(WaitForSingleObjectEx);
DWORD  cdecl_WaitForSingleObjectEx(HANDLE h, DWORD ms, BOOL alert) { return WaitForSingleObjectEx(h, ms, alert); }

/* ---- MSVC 2005+ safe CRT / C99 helpers missing from XDK 5849 libcmt.lib ---- */
int crt_snprintf_game(char *buf, size_t count, const char *fmt, ...) CDECL_THUNK(snprintf);
int crt_snprintf_game(char *buf, size_t count, const char *fmt, ...)
{
    if (!buf || count == 0)
        return 0;
    va_list args;
    va_start(args, fmt);
    int len = _vsnprintf(buf, count - 1, fmt, args);
    va_end(args);
    buf[count - 1] = '\0';
    return len < 0 ? (int)(count - 1) : len;
}

int crt_vsprintf_s_game(char *buf, size_t size, const char *fmt, va_list args) CDECL_THUNK(vsprintf_s);
int crt_vsprintf_s_game(char *buf, size_t size, const char *fmt, va_list args)
{
    if (!buf || size == 0)
        return -1;
    int len = _vsnprintf(buf, size - 1, fmt, args);
    buf[size - 1] = '\0';
    if (len < 0)
    {
        buf[0] = '\0';
        return -1;
    }
    return len;
}

int crt_vsprintf_s_l_game(char *buf, size_t size, const char *fmt, void *locale, va_list args) CDECL_THUNK(_vsprintf_s_l);
int crt_vsprintf_s_l_game(char *buf, size_t size, const char *fmt, void *locale, va_list args)
{
    (void)locale;
    return crt_vsprintf_s_game(buf, size, fmt, args);
}

int crt_vsnwprintf_s_game(wchar_t *buf, size_t size, size_t count, const wchar_t *fmt, va_list args) CDECL_THUNK(_vsnwprintf_s);
int crt_vsnwprintf_s_game(wchar_t *buf, size_t size, size_t count, const wchar_t *fmt, va_list args)
{
    if (!buf || size == 0)
        return -1;
    size_t limit = (count == (size_t)-1 || count >= size) ? (size - 1) : count;
    int len = _vsnwprintf(buf, limit, fmt, args);
    buf[size - 1] = L'\0';
    if (len < 0 && count == (size_t)-1)
        return -1;
    return len < 0 ? (int)limit : len;
}

int crt_strcpy_s_game(char *dst, size_t size, const char *src) CDECL_THUNK(strcpy_s);
int crt_strcpy_s_game(char *dst, size_t size, const char *src)
{
    if (!dst || size == 0)
        return EINVAL;
    if (!src)
    {
        dst[0] = '\0';
        return EINVAL;
    }
    size_t len = strlen(src);
    if (len >= size)
    {
        dst[0] = '\0';
        return ERANGE;
    }
    memcpy(dst, src, len + 1);
    return 0;
}

int crt_memcpy_s_game(void *dst, size_t dst_sz, const void *src, size_t count) CDECL_THUNK(memcpy_s);
int crt_memcpy_s_game(void *dst, size_t dst_sz, const void *src, size_t count)
{
    if (count == 0)
        return 0;
    if (!dst)
        return EINVAL;
    if (!src || dst_sz < count)
    {
        memset(dst, 0, dst_sz);
        return !src ? EINVAL : ERANGE;
    }
    memcpy(dst, src, count);
    return 0;
}

int crt_memmove_s_game(void *dst, size_t dst_sz, const void *src, size_t count) CDECL_THUNK(memmove_s);
int crt_memmove_s_game(void *dst, size_t dst_sz, const void *src, size_t count)
{
    if (count == 0)
        return 0;
    if (!dst)
        return EINVAL;
    if (!src || dst_sz < count)
    {
        memset(dst, 0, dst_sz);
        return !src ? EINVAL : ERANGE;
    }
    memmove(dst, src, count);
    return 0;
}

int crt_localtime64_s_game(struct tm *out, const __int64 *t) CDECL_THUNK(_localtime64_s);
int crt_localtime64_s_game(struct tm *out, const __int64 *t)
{
    if (!out || !t)
        return EINVAL;
    time_t narrow = (time_t)(*t);
    struct tm *res = localtime(&narrow);
    if (!res)
    {
        memset(out, 0, sizeof(*out));
        return EINVAL;
    }
    *out = *res;
    return 0;
}

} /* extern "C" */
