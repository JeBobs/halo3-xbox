/*
 * RX_VIDEO.CPP
 *
 * RXDK video mode detection and pre-D3D framebuffer backing (replaces nx_video.c).
 * Uses XGetVideoFlags(), XGetVideoStandard(), XGetAVPack(), and AvSendTVEncoderOption().
 */
#include <xboxkrnl/xboxkrnl.h>
#include <hal/video.h>

#include <stdio.h>
#include <string.h>

#include "nx.h"

extern "C" {

enum {
    VIDEO_BASE_ADDR = 0xFD000000UL,
    AV_OPTION_BLANK_SCREEN = 9,
    AV_OPTION_WIDESCREEN = 19,
    WIDESCREEN_LOGICAL_WIDTH = 854,
};

static unsigned long g_video_flags = 0;
static int g_configured = 0;
static int g_widescreen = 0;
static int g_progressive = 0;
static int g_high_definition = 0;
static int g_low_memory_hd = 0;
static unsigned long g_phys_width = 640;
static unsigned long g_phys_height = 480;
static char g_notice[160];

static VIDEO_MODE g_mode = { 640, 480, 32, 0 };
static void *g_boot_fb = NULL;
static unsigned long g_boot_fb_bytes = 0;

static int console_has_64_mb(void)
{
    unsigned long total_bytes = 0, available_bytes = 0;
    nx_memory_status(&total_bytes, &available_bytes);
    return total_bytes <= 0x4000000UL;
}

unsigned long nx_video_flags(void)
{
    return g_video_flags;
}

void nx_video_configure(void)
{
    DWORD flags = XGetVideoFlags();
    DWORD standard = XGetVideoStandard();
    DWORD avpack = XGetAVPack();

    g_video_flags = flags;
    g_widescreen = (flags & XC_VIDEO_FLAGS_WIDESCREEN) != 0;
    g_progressive = (avpack == XC_AV_PACK_HDTV) && (flags & XC_VIDEO_FLAGS_HDTV_480p) != 0 &&
        standard != XC_VIDEO_STANDARD_PAL_I;
    g_configured = 1;

    char line[160];
    snprintf(line, sizeof(line),
        "halo3-xbox: rxdk video flags=%08lx std=%lu avpack=%lu widescreen=%d 480p=%d\n",
        (unsigned long)flags, (unsigned long)standard, (unsigned long)avpack,
        g_widescreen, g_progressive);
    nx_print(line);
}

void nx_video_apply_widescreen(void)
{
    if (!g_configured)
        nx_video_configure();
    if (g_widescreen)
        AvSendTVEncoderOption((PVOID)VIDEO_BASE_ADDR, AV_OPTION_WIDESCREEN, TRUE, NULL);
}

int nx_video_widescreen(void)
{
    return g_widescreen;
}

int nx_video_upgrade_hd(int wanted)
{
    if (!g_configured)
        nx_video_configure();
    if (!wanted)
        return g_high_definition;

    DWORD avpack = XGetAVPack();
    DWORD standard = XGetVideoStandard();
    if (avpack != XC_AV_PACK_HDTV || standard == XC_VIDEO_STANDARD_PAL_I ||
        !(g_video_flags & XC_VIDEO_FLAGS_HDTV_720p))
    {
        snprintf(g_notice, sizeof(g_notice), "720p unavailable (no HDTV pack or disabled in dashboard)");
        return 0;
    }

    g_high_definition = 1;
    g_progressive = 1;
    g_phys_width = 1280;
    g_phys_height = 720;
    g_low_memory_hd = console_has_64_mb() || !nx_high_memory_available();
    snprintf(g_notice, sizeof(g_notice), "720p");
    return 1;
}

const char *nx_video_notice(void)
{
    return g_notice;
}

void nx_video_append_notice(const char *text)
{
    if (!text || !text[0])
        return;
    size_t len = strlen(g_notice);
    if (len + 2 >= sizeof(g_notice))
        return;
    if (len > 0)
        snprintf(g_notice + len, sizeof(g_notice) - len, " %s", text);
    else
        snprintf(g_notice, sizeof(g_notice), "%s", text);
}

unsigned long nx_video_physical_width(void)
{
    return g_phys_width;
}

unsigned long nx_video_logical_width(void)
{
    return g_widescreen ? WIDESCREEN_LOGICAL_WIDTH : 640;
}

unsigned long nx_video_physical_height(void)
{
    return g_phys_height;
}

int nx_video_low_memory_hd(void)
{
    return g_low_memory_hd;
}

unsigned long nx_video_hd_texture_cache_bytes(void)
{
    return console_has_64_mb() ? 0x900000UL : 0xA00000UL;
}

/* ---- Pre-D3D boot/crash framebuffer backing (hal/video.h) ---- */

int XVideoSetMode(int width, int height, int bpp, int refresh)
{
    if (width <= 0 || height <= 0)
        return 0;
    if (bpp <= 0)
        bpp = 32;
    unsigned long bytes = (unsigned long)width * (unsigned long)height * 4UL;
    if (!g_boot_fb || g_boot_fb_bytes < bytes)
    {
        if (g_boot_fb)
            MmFreeContiguousMemory(g_boot_fb);
        g_boot_fb = MmAllocateContiguousMemoryEx(bytes, 0, MAXRAM, 4096,
            PAGE_READWRITE | PAGE_WRITECOMBINE);
        g_boot_fb_bytes = g_boot_fb ? bytes : 0;
    }
    if (!g_boot_fb)
        return 0;
    memset(g_boot_fb, 0, bytes);
    g_mode.width = width;
    g_mode.height = height;
    g_mode.bpp = bpp;
    g_mode.refresh = refresh;

    DWORD avpack = XGetAVPack();
    DWORD standard = XGetVideoStandard();
    DWORD flags = XGetVideoFlags();
    ULONG av_mode = 0x04010101UL; /* 640x480i NTSC-M */
    if (avpack == XC_AV_PACK_HDTV && standard != XC_VIDEO_STANDARD_PAL_I &&
        (flags & XC_VIDEO_FLAGS_HDTV_480p))
    {
        av_mode = 0x88070701UL; /* 640x480p NTSC */
    }
    else if (standard == XC_VIDEO_STANDARD_PAL_I)
    {
        av_mode = (flags & XC_VIDEO_FLAGS_PAL_60Hz) ? 0x04010103UL : 0x04020203UL;
    }
    else if (standard == XC_VIDEO_STANDARD_NTSC_J)
    {
        av_mode = 0x04010102UL;
    }

    ULONG phys = (ULONG)MmGetPhysicalAddress(g_boot_fb);
    NTSTATUS st = AvSetDisplayMode((PVOID)VIDEO_BASE_ADDR, 0, av_mode,
        0x1E /* D3DFMT_LIN_X8R8G8B8 */, (ULONG)width * 4UL, phys);
    if (!NT_SUCCESS(st) && av_mode != 0x04010101UL)
    {
        AvSetDisplayMode((PVOID)VIDEO_BASE_ADDR, 0, 0x04010101UL,
            0x1E /* D3DFMT_LIN_X8R8G8B8 */, (ULONG)width * 4UL, phys);
    }
    AvSendTVEncoderOption((PVOID)VIDEO_BASE_ADDR, AV_OPTION_BLANK_SCREEN, FALSE, NULL);
    AvSetSavedDataAddress(g_boot_fb);
    return 1;
}

VIDEO_MODE XVideoGetMode(void)
{
    return g_mode;
}

void rx_video_release_boot_fb(void)
{
    if (g_boot_fb)
    {
        AvSendTVEncoderOption((PVOID)VIDEO_BASE_ADDR, AV_OPTION_BLANK_SCREEN, TRUE, NULL);
        if (AvGetSavedDataAddress() == g_boot_fb)
            AvSetSavedDataAddress(NULL);
        MmFreeContiguousMemory(g_boot_fb);
        g_boot_fb = NULL;
        g_boot_fb_bytes = 0;
    }
}

void *XVideoGetFB(void)
{
    return g_boot_fb;
}

void XVideoWaitForVBlank(void)
{
    /* Yield briefly when D3D8 is not yet active to avoid spinning the CPU. */
    LARGE_INTEGER delay;
    delay.QuadPart = -166667LL; /* ~16.6 ms */
    KeDelayExecutionThread(UserMode, FALSE, &delay);
}

} /* extern "C" */
