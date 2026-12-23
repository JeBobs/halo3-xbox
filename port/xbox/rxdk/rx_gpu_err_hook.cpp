/*
 * RX_GPU_ERR_HOOK.CPP
 *
 * Overrides RXDK d3d8.lib's D3D::ReportHardwareError (?ReportHardwareError@D3D@@YGXKKKK@Z)
 * so NV2A PGRAPH/PFIFO hardware errors log their exact method/data words into the
 * lock-free log ring instead of hitting an int3 breakpoint at DIRQL.
 *
 * Excluded from the standalone --smoke link (which does not use /force:multiple).
 */
#include <xboxkrnl/xboxkrnl.h>

extern "C" void nx_log_quiet(const char *text);

static volatile LONG g_hw_err_count = 0;

static char *append_str(char *dst, char *end, const char *s)
{
    while (*s && dst < end)
        *dst++ = *s++;
    return dst;
}

static char *append_hex(char *dst, char *end, unsigned long v)
{
    static const char hex[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0 && dst < end; shift -= 4)
        *dst++ = hex[(v >> shift) & 0xFUL];
    return dst;
}

extern "C" unsigned long rx_gpu_hw_error_count(void)
{
    return (unsigned long)g_hw_err_count;
}

namespace D3D {

void __stdcall ReportHardwareError(unsigned long type, unsigned long source,
    unsigned long method, unsigned long data)
{
    LONG count = InterlockedIncrement(&g_hw_err_count);
    /* the first 16, then each doubling: whether they go on */
    if (count > 16 && (count & (count - 1)))
        return;

    unsigned long cls = (*(volatile unsigned long *)0xFD40014CUL) & 0xFFUL;

    char buf[160];
    char *p = buf;
    char *end = buf + sizeof(buf) - 1;
    p = append_str(p, end, "halo3-xbox: GPU HW ERROR #");
    p = append_hex(p, end, (unsigned long)count);
    p = append_str(p, end, " type=");
    p = append_hex(p, end, type);
    p = append_str(p, end, " source=");
    p = append_hex(p, end, source);
    p = append_str(p, end, " class=");
    p = append_hex(p, end, cls);
    p = append_str(p, end, " method=");
    p = append_hex(p, end, method);
    p = append_str(p, end, " data=");
    p = append_hex(p, end, data);
    p = append_str(p, end, "\n");
    *p = '\0';

    nx_log_quiet(buf);
}

} /* namespace D3D */
