/*
 * RX_GPU.CPP
 *
 * RXDK Direct3D8 backend (replaces pbkit-based nx_gpu.c).
 * Creates a real IDirect3DDevice8 and bridges nx.h's inline pushbuffer
 * fast-path (nx_gpu_reserve / nx_gpu_end) directly onto RXDK's
 * D3DDevice_BeginPush / D3DDevice_EndPush / D3DDevice_KickPushBuffer APIs.
 *
 * Also exposes rx_gpu_device() for Phase 3 D3D8 shaders/shadows and
 * rx_gpu_capture_screenshot_bgr() for RemoteControl SHOT on port 1001.
 */
#include <xboxkrnl/xboxkrnl.h>
#include <hal/video.h>
#include <xgraphics.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nx.h"
#include "rx_gpu.h"

extern "C" {

extern int xbox_memory_small(void);

/* Shared inline pushbuffer pointers (nx.h) */
unsigned long *nx_gpu_put = NULL;
unsigned long *nx_gpu_room_end = NULL;
unsigned long *nx_gpu_kick_at = NULL;
volatile unsigned long long nx_gpu_waited_microseconds = 0;

static IDirect3D8 *g_d3d = NULL;
static IDirect3DDevice8 *g_device = NULL;
static D3DPRESENT_PARAMETERS g_pp;
static int g_started = 0;
static int g_float_z = 0;
static int g_depth_readable = 0;
static void *g_reports = NULL;
static unsigned long g_memory_top = MAXRAM + 1UL;
static unsigned long long g_frames_shown_at = 0;

static volatile unsigned long g_vblank_count = 0;
static volatile LONG g_frames_pending = 0;
static volatile DWORD g_last_swap_fence = 0;

static unsigned long *g_chunk_head = NULL;
static unsigned long *g_chunk_end = NULL;
static unsigned long g_stat_kicks = 0;
static unsigned long g_stat_dwords = 0;
static ULONGLONG g_stat_wait_ticks = 0;

static PKTHREAD volatile g_console_owner = NULL;
static int g_console_visible = 0;

/* Cached backbuffer geometry/physical address */
static unsigned long g_bb_phys = 0;
static unsigned long g_bb_pitch = 0;
static unsigned long g_bb_width = 640;
static unsigned long g_bb_height = 480;

/* Optional custom depth buffer when requested via nx_gpu_depth_buffer() */
static void *g_extra_depth = NULL;
static unsigned long g_extra_depth_bytes = 0;

enum {
    RX_DEFAULT_PUSH_CHUNK = 1024,
    RX_ROOM_MARGIN        = 64,
};

static int setting_or(const char *name, int fallback)
{
    const char *v = port_xbox_getenv(name);
    if (v && (v[0] == '0' || v[0] == '1'))
        return v[0] == '1';
    return fallback;
}

static void note_wait(ULONGLONG ticks)
{
    ULONGLONG freq = KeQueryPerformanceFrequency();
    g_stat_wait_ticks += ticks;
    if (freq)
        nx_gpu_waited_microseconds += ticks * 1000000ULL / freq;
}

static void __cdecl on_vblank(D3DVBLANKDATA *data)
{
    (void)data;
    InterlockedIncrement((LONG volatile *)&g_vblank_count);
}

static void __cdecl on_swap(D3DSWAPDATA *data)
{
    (void)data;
    if (g_frames_pending > 0)
        InterlockedDecrement(&g_frames_pending);
}

static void park_unless_console_owner(void)
{
    PKTHREAD owner = g_console_owner;
    if (owner && owner != KeGetCurrentThread())
    {
        for (;;)
            Sleep(1000);
    }
}

static void close_active_chunk(void)
{
    if (g_chunk_head && g_device)
    {
        DWORD *put = (DWORD *)nx_gpu_put;
        if (put < (DWORD *)g_chunk_head)
            put = (DWORD *)g_chunk_head;
        if (put > (DWORD *)g_chunk_end)
            put = (DWORD *)g_chunk_end;
        g_stat_dwords += (unsigned long)(put - (DWORD *)g_chunk_head);
        D3DDevice_EndPush(put);
        g_stat_kicks++;
    }
    g_chunk_head = NULL;
    g_chunk_end = NULL;
    nx_gpu_room_end = nx_gpu_put;
    nx_gpu_kick_at = nx_gpu_put;
}

static void open_push_chunk(unsigned long min_dwords)
{
    if (!g_device)
        return;
    unsigned long want = min_dwords + RX_ROOM_MARGIN;
    if (want < RX_DEFAULT_PUSH_CHUNK)
        want = RX_DEFAULT_PUSH_CHUNK;
    ULONGLONG t0 = KeQueryPerformanceCounter();
    DWORD *ptr = D3DDevice_BeginStateBig(want);
    ULONGLONG elapsed = KeQueryPerformanceCounter() - t0;
    if (elapsed > 2000)
        note_wait(elapsed);
    if (!ptr)
        return;
    g_chunk_head = (unsigned long *)ptr;
    g_chunk_end = g_chunk_head + want;
    nx_gpu_put = g_chunk_head;
    nx_gpu_room_end = (want > RX_ROOM_MARGIN) ? (g_chunk_end - RX_ROOM_MARGIN) : g_chunk_head;
    nx_gpu_kick_at = g_chunk_end;
}

static void refresh_back_buffer_info(void)
{
    if (!g_device)
        return;
    IDirect3DSurface8 *bb = NULL;
    if (SUCCEEDED(g_device->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb)
    {
        D3DSURFACE_DESC desc;
        if (SUCCEEDED(bb->GetDesc(&desc)))
        {
            g_bb_width = desc.Width;
            g_bb_height = desc.Height;
        }
        D3DLOCKED_RECT locked;
        if (SUCCEEDED(bb->LockRect(&locked, NULL, D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY)))
        {
            g_bb_pitch = (unsigned long)locked.Pitch;
            g_bb_phys = (unsigned long)MmGetPhysicalAddress(locked.pBits) & 0x03FFFFFFUL;
            bb->UnlockRect();
        }
        bb->Release();
    }
}

/* Logs the DMA windows D3D8 made for the GPU (found through the GPU's own hash table of handles) and returns the end
   of the memory that its vertex, texture, colour and depth windows all reach; 0 when they are not found. */
static unsigned long log_dma_windows(void)
{
    /* D3D8's handles (CDevice::Init, InitializeKelvin): 3 textures and vertices, 9 colour, 10 depth */
    enum { NEEDED = 1 << 3 | 1 << 9 | 1 << 10 };
    const unsigned long ramht = *(volatile unsigned long *)0xFD002210UL;
    const unsigned long entries = 512UL << ((ramht >> 16) & 3);
    volatile unsigned long *table = (volatile unsigned long *)(0xFD700000UL + ((ramht & 0x1F0UL) << 8));
    unsigned long end = 0xFFFFFFFFUL, found = 0;

    for (unsigned long i = 0; i < entries; i++)
    {
        const unsigned long handle = table[i * 2], context = table[i * 2 + 1];
        if (!(context & 0x80000000UL) || !handle || handle > 12)
            continue;
        volatile unsigned long *object = (volatile unsigned long *)(0xFD700000UL + ((context & 0xFFFFUL) << 4));
        const unsigned long flags = object[0], limit = object[1], frame = object[2];
        char line[128];
        snprintf(line, sizeof(line), "gpu: D3D8 DMA window %lu: class %02lx, base %08lx, limit %08lx",
            handle, flags & 0xFFFUL, (frame & 0xFFFFF000UL) | (flags >> 20), limit);
        nx_log_breadcrumb(line);
        if (NEEDED & (1UL << handle))
        {
            found |= 1UL << handle;
            if (limit + 1 < end)
                end = limit + 1;
        }
    }
    return found == NEEDED ? end : 0;
}

/* The tiles D3D8 put its surfaces in: a surface drawn with a pitch other than its tile's is a GPU error. */
static void log_tiles(void)
{
    for (unsigned long i = 0; i < D3DTILE_MAXTILES; i++)
    {
        D3DTILE tile;
        char line[128];

        memset(&tile, 0, sizeof(tile));
        g_device->GetTile(i, &tile);
        if (!tile.pMemory)
            continue;
        snprintf(line, sizeof(line), "gpu: tile %lu: %08lx, %lu bytes, pitch %lu, flags %08lx, tags from %lu", i,
            (unsigned long)tile.pMemory, (unsigned long)tile.Size, (unsigned long)tile.Pitch,
            (unsigned long)tile.Flags, (unsigned long)tile.ZStartTag);
        nx_log_breadcrumb(line);
    }
}

int nx_gpu_start(unsigned long push_buffer_size)
{
    if (g_started)
        return 1;

    if (xbox_memory_small())
    {
        if (push_buffer_size > 256 * 1024 || push_buffer_size == 0)
            push_buffer_size = 256 * 1024;
    }
    else if (push_buffer_size < 512 * 1024)
    {
        push_buffer_size = 512 * 1024;
    }

    nx_video_configure();

    /* Free the ~1.2 MB boot framebuffer before D3D8 allocates backbuffers/pushbuffer on 64 MB consoles. */
    rx_video_release_boot_fb();
    xbox_hd_run_release(0);
    nx_log_breadcrumb("gpu: boot FB freed, calling Direct3DCreate8");

    Direct3D_SetPushBufferSize(push_buffer_size, 32 * 1024);
    g_d3d = Direct3DCreate8(D3D_SDK_VERSION);
    if (!g_d3d)
    {
        nx_print("halo3-xbox: rxdk Direct3DCreate8 failed\n");
        nx_log_flush();
        return 0;
    }

    int two_buf = nx_video_physical_height() > 480 || setting_or("HALO3_XBOX_TWO_BUFFERS", xbox_memory_small());
    g_float_z = setting_or("HALO3_XBOX_FLOAT_Z", 1);

    memset(&g_pp, 0, sizeof(g_pp));
    g_pp.BackBufferWidth = nx_video_physical_width();
    g_pp.BackBufferHeight = nx_video_physical_height();
    g_pp.BackBufferFormat = D3DFMT_LIN_A8R8G8B8;
    g_pp.BackBufferCount = two_buf ? 1 : 2;
    g_pp.MultiSampleType = D3DMULTISAMPLE_NONE;
    g_pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    g_pp.hDeviceWindow = NULL;
    g_pp.Windowed = FALSE;
    g_pp.EnableAutoDepthStencil = TRUE;
    g_pp.AutoDepthStencilFormat = g_float_z ? D3DFMT_LIN_F24S8 : D3DFMT_LIN_D24S8;
    g_pp.FullScreen_RefreshRateInHz = D3DPRESENT_RATE_DEFAULT;
    g_pp.FullScreen_PresentationInterval = D3DPRESENT_INTERVAL_ONE;

    DWORD vflags = nx_video_flags();
    if ((vflags & XC_VIDEO_FLAGS_WIDESCREEN) || g_pp.BackBufferHeight >= 720)
        g_pp.Flags |= D3DPRESENTFLAG_WIDESCREEN;
    if ((XGetAVPack() == XC_AV_PACK_HDTV) &&
        ((g_pp.BackBufferHeight >= 720 && (vflags & XC_VIDEO_FLAGS_HDTV_720p)) ||
         (g_pp.BackBufferHeight < 720 && (vflags & XC_VIDEO_FLAGS_HDTV_480p))))
        g_pp.Flags |= D3DPRESENTFLAG_PROGRESSIVE;

    {
        unsigned long total_b = 0, avail_b = 0;
        char crumb[160];
        nx_memory_status(&total_b, &avail_b);
        snprintf(crumb, sizeof(crumb),
            "gpu: calling CreateDevice (%lux%lu, %u bb, fmt=0x%lx, flags=0x%lx, push=%lu KB, free=%lu KB)",
            (unsigned long)g_pp.BackBufferWidth, (unsigned long)g_pp.BackBufferHeight,
            (unsigned)g_pp.BackBufferCount, (unsigned long)g_pp.AutoDepthStencilFormat,
            (unsigned long)g_pp.Flags, push_buffer_size / 1024UL, avail_b / 1024UL);
        nx_log_breadcrumb(crumb);
    }

    HRESULT hr = g_d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL,
        D3DCREATE_HARDWARE_VERTEXPROCESSING, &g_pp, &g_device);
    if (FAILED(hr) && g_float_z)
    {
        /* Fallback cleanly if F24S8 is rejected on any configuration. */
        g_float_z = 0;
        g_pp.AutoDepthStencilFormat = D3DFMT_LIN_D24S8;
        hr = g_d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL,
            D3DCREATE_HARDWARE_VERTEXPROCESSING, &g_pp, &g_device);
    }
    if (FAILED(hr))
    {
        /* Fallback to swizzled D24S8 if linear depth is ever rejected. */
        g_pp.AutoDepthStencilFormat = D3DFMT_D24S8;
        hr = g_d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL,
            D3DCREATE_HARDWARE_VERTEXPROCESSING, &g_pp, &g_device);
    }
    if (FAILED(hr) || !g_device)
    {
        char line[128];
        snprintf(line, sizeof(line), "halo3-xbox: rxdk CreateDevice failed (%08lx)\n", (unsigned long)hr);
        nx_print(line);
        nx_log_flush();
        g_d3d->Release();
        g_d3d = NULL;
        return 0;
    }

    D3DDevice_SetVerticalBlankCallback(on_vblank);
    D3DDevice_SetSwapCallback(on_swap);

    /* Exercise D3D8 clear+swap once to bring up the display cleanly and clear
       any stale boot framebuffer contents before raw NV2A pushbuffer draws. */
    nx_log_breadcrumb("gpu: testing initial D3D8 clear+swap");
    g_device->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
        0xFF001028UL, 1.0f, 0);
    (void)D3DDevice_Swap(D3DSWAP_DEFAULT);
    D3DDevice_BlockUntilIdle();
    g_frames_pending = 0;
    D3D__DirtyFlags = 0;
    nx_log_breadcrumb("gpu: initial D3D8 clear+swap ok");

    g_memory_top = xbox_gpu_memory_top();
    if (nx_high_memory_placed() && nx_physical_top() - 0x5000 > g_memory_top)
        g_memory_top = nx_physical_top() - 0x5000;
    if (g_memory_top < MAXRAM + 1UL)
        g_memory_top = MAXRAM + 1UL;
    {
        /* memory past D3D8's windows is not drawn from: xr_physical_run refuses it */
        const unsigned long reach = log_dma_windows();
        const unsigned long wanted = g_memory_top;
        char crumb[128];
        if (reach && reach < g_memory_top)
            g_memory_top = reach;
        snprintf(crumb, sizeof(crumb), "gpu: D3D8 reaches %08lx, the pool needs %08lx, the renderer uses up to %08lx%s",
            reach, wanted, g_memory_top, !reach ? " (WINDOWS NOT FOUND)" : reach < wanted ? " (TOO SHORT)" : "");
        nx_log_breadcrumb(crumb);
    }

    g_reports = MmAllocateContiguousMemoryEx(NX_GPU_REPORT_BYTES, 0, MAXRAM, 4096,
        PAGE_READWRITE | PAGE_NOCACHE);
    if (g_reports)
        memset(g_reports, 0, NX_GPU_REPORT_BYTES);

    /* The ambient occlusion (render/xr_ao.h) reads the depth buffer as a texture, and only the depth unit can undo the
     * compression: its tile again without it. A tile has to be off before it is set.
     * (Off unless asked for: it takes 9.5 ms a frame on a console (render/SKY.md).) */
    if (g_float_z && setting_or("HALO3_XBOX_AO", 0))
    {
        D3DTILE tile;
        memset(&tile, 0, sizeof(tile));
        g_device->BlockUntilIdle();
        g_device->GetTile(1, &tile);
        if (tile.pMemory && (tile.Flags & D3DTILE_FLAGS_ZCOMPRESS))
        {
            tile.Flags &= ~D3DTILE_FLAGS_ZCOMPRESS;
            g_device->SetTile(1, NULL);
            g_device->SetTile(1, &tile);
        }
        g_depth_readable = 1;
    }
    log_tiles();
    refresh_back_buffer_info();
    {
        char crumb[160];
        snprintf(crumb, sizeof(crumb),
            "gpu: CreateDevice ok (hr=%08lx, ds=0x%lx, bb_phys=%08lx, pitch=%lu)",
            (unsigned long)hr, (unsigned long)g_pp.AutoDepthStencilFormat, g_bb_phys, g_bb_pitch);
        nx_log_breadcrumb(crumb);
    }
    nx_video_apply_widescreen();
    AvSendTVEncoderOption((PVOID)0xFD000000UL, 9, FALSE, NULL);
    nx_print_screen_hidden();
    g_console_visible = 0;
    g_started = 1;

    char line[160];
    snprintf(line, sizeof(line),
        "halo3-xbox: rxdk D3D8 ready (%lux%lu, %u buffers, %s, push=%lu KB)\n",
        g_bb_width, g_bb_height, (unsigned)(g_pp.BackBufferCount + 1),
        g_float_z ? "F24S8" : "D24S8", push_buffer_size / 1024UL);
    nx_print(line);
    nx_log_breadcrumb("gpu: nx_gpu_start complete");
    return 1;
}

int nx_gpu_started(void)
{
    return g_started;
}

void *rx_gpu_device(void)
{
    return g_device;
}

int rx_gpu_depth_readable(void)
{
    return g_depth_readable;
}

int rx_gpu_float_z_enabled(void)
{
    return g_float_z;
}

unsigned long rx_gpu_insert_fence(void)
{
    if (!g_started || !g_device)
        return 0;
    close_active_chunk();
    return (unsigned long)D3DDevice_InsertFence();
}

int rx_gpu_is_fence_pending(unsigned long fence)
{
    if (!g_started || !g_device || !fence)
        return 0;
    return D3DDevice_IsFencePending((DWORD)fence) ? 1 : 0;
}

void rx_gpu_block_on_fence(unsigned long fence)
{
    if (!g_started || !g_device || !fence)
        return;
    close_active_chunk();
    ULONGLONG t0 = KeQueryPerformanceCounter();
    D3DDevice_BlockOnFence((DWORD)fence);
    note_wait(KeQueryPerformanceCounter() - t0);
}

void rx_gpu_clear(unsigned long xr_flags, unsigned long color, float depth, unsigned long stencil)
{
    if (!g_started || !g_device)
        return;
    DWORD d3d_flags = 0;
    if (xr_flags & 0xF0UL) d3d_flags |= D3DCLEAR_TARGET;
    if (xr_flags & 0x01UL) d3d_flags |= D3DCLEAR_ZBUFFER;
    if (xr_flags & 0x02UL) d3d_flags |= D3DCLEAR_STENCIL;
    if (!d3d_flags)
        return;
    close_active_chunk();
    g_device->Clear(0, NULL, d3d_flags, (D3DCOLOR)color, depth, stencil & 0xFFUL);
}

void rx_gpu_swizzle_rect(const void *src, unsigned long src_pitch, void *dst,
    unsigned long width, unsigned long height, unsigned long bytes_per_pixel)
{
    if (!src || !dst || !width || !height || !bytes_per_pixel)
        return;
    XGSwizzleRect(src, src_pitch, NULL, dst, width, height, NULL, bytes_per_pixel);
}

int nx_gpu_flip_pending(void)
{
    return g_started && g_frames_pending > 0;
}

int nx_gpu_back_buffer_in_use(void)
{
    if (!g_started)
        return 0;
    return g_frames_pending >= (LONG)g_pp.BackBufferCount;
}

int nx_gpu_frames_pending(void)
{
    return g_started ? (int)g_frames_pending : 0;
}

void *nx_gpu_reports(void)
{
    return g_reports;
}

/* (nx.h: Direct3D's own visibility tests; their answers' page is Direct3D's) */
void nx_gpu_count_begin(void)
{
    close_active_chunk();
    D3DDevice_BeginVisibilityTest();
}

void nx_gpu_count_end(unsigned long slot)
{
    close_active_chunk();
    D3DDevice_EndVisibilityTest(slot);
}

int nx_gpu_count(unsigned long slot, unsigned long *pixels)
{
    UINT count = 0;

    if (D3DDevice_GetVisibilityTestResult(slot, &count, NULL) != D3D_OK)
        return 0;
    *pixels = count;
    return 1;
}

/* (IDirect3DDevice8::GetVisibilityTestResult: the time a test was completed is there for timing what lies between two) */
void nx_gpu_stamp(unsigned long slot)
{
    nx_gpu_count_begin();
    nx_gpu_count_end(slot);
}

int nx_gpu_stamped(unsigned long slot, unsigned long long *nanoseconds)
{
    UINT count = 0;
    ULONGLONG at = 0;

    if (D3DDevice_GetVisibilityTestResult(slot, &count, &at) != D3D_OK)
        return 0;
    *nanoseconds = at;
    return 1;
}

unsigned long nx_gpu_memory_top(void)
{
    return g_memory_top;
}

void nx_gpu_show_console(void)
{
    if (!g_started)
        return;
    if (!g_console_owner)
        g_console_owner = KeGetCurrentThread();
    close_active_chunk();
    if (KeGetCurrentIrql() == PASSIVE_LEVEL)
        D3DDevice_BlockOnFence(D3DDevice_InsertFence());
    XVideoSetMode(640, 480, 32, REFRESH_DEFAULT);
    g_console_visible = 1;
    nx_print_screen_shown();
}

void nx_gpu_release_console(void)
{
    g_console_owner = NULL;
}

unsigned long long nx_gpu_frames_shown_at(void)
{
    return g_frames_shown_at;
}

void nx_gpu_show_frames(void)
{
    if (!g_started)
        return;
    if (!g_frames_shown_at)
        g_frames_shown_at = nx_microseconds();
    g_console_owner = NULL;
    g_console_visible = 0;
    nx_print_screen_hidden();
}

unsigned long nx_gpu_back_buffer(void)
{
    if (!g_bb_phys && g_device)
        refresh_back_buffer_info();
    return g_bb_phys;
}

unsigned long nx_gpu_back_buffer_pitch(void)
{
    if (!g_bb_pitch && g_device)
        refresh_back_buffer_info();
    return g_bb_pitch;
}

unsigned long nx_gpu_back_buffer_width(void)
{
    return g_bb_width;
}

unsigned long nx_gpu_back_buffer_height(void)
{
    return g_bb_height;
}

unsigned long nx_gpu_depth_buffer(unsigned long bytes)
{
    if (g_device && bytes > 0)
    {
        IDirect3DSurface8 *ds = NULL;
        if (SUCCEEDED(g_device->GetDepthStencilSurface(&ds)) && ds)
        {
            D3DSURFACE_DESC desc;
            if (SUCCEEDED(ds->GetDesc(&desc)) && desc.Size >= bytes)
            {
                D3DLOCKED_RECT locked;
                if (SUCCEEDED(ds->LockRect(&locked, NULL, D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY)))
                {
                    unsigned long ds_pitch = (unsigned long)locked.Pitch;
                    unsigned long phys = (unsigned long)MmGetPhysicalAddress(locked.pBits) & 0x7FFFFFFFUL;
                    ds->UnlockRect();
                    ds->Release();
                    if (g_bb_pitch && ds_pitch != g_bb_pitch)
                    {
                        char warn[128];
                        snprintf(warn, sizeof(warn),
                            "gpu: WARNING depth pitch=%lu != bb pitch=%lu", ds_pitch, g_bb_pitch);
                        nx_log_breadcrumb(warn);
                    }
                    return phys;
                }
            }
            ds->Release();
        }
    }
    if (!g_extra_depth || g_extra_depth_bytes < bytes)
    {
        if (g_extra_depth)
            MmFreeContiguousMemory(g_extra_depth);
        g_extra_depth = nx_physical_alloc(bytes, 0xFFFFFFFFUL, 4096,
            PAGE_READWRITE | PAGE_WRITECOMBINE);
        g_extra_depth_bytes = g_extra_depth ? bytes : 0;
        if (g_extra_depth)
            memset(g_extra_depth, 0, bytes);
    }
    return g_extra_depth ? ((unsigned long)MmGetPhysicalAddress(g_extra_depth) & 0x7FFFFFFFUL) : 0;
}

unsigned long *nx_gpu_begin(void)
{
    return nx_gpu_put;
}

unsigned long *nx_gpu_reserve_slow(unsigned long dwords)
{
    park_unless_console_owner();
    close_active_chunk();
    open_push_chunk(dwords);
    return nx_gpu_put;
}

void nx_gpu_end_slow(unsigned long *end)
{
    park_unless_console_owner();
    nx_gpu_put = end;
    close_active_chunk();
    if (g_device)
        D3DDevice_KickPushBuffer();
}

void nx_gpu_flush(void)
{
    park_unless_console_owner();
    close_active_chunk();
    if (g_device)
        D3DDevice_KickPushBuffer();
}

unsigned long nx_gpu_room(void)
{
    if (!g_chunk_end || !nx_gpu_put || nx_gpu_put >= g_chunk_end)
        return 0;
    return (unsigned long)(g_chunk_end - nx_gpu_put);
}

void nx_gpu_reset(void)
{
    close_active_chunk();
    if (g_device)
        D3DDevice_KickPushBuffer();
}

static int capture_back_buffer_bgr(unsigned char *dst_bgr, unsigned long max_bytes, unsigned long first_row, int full,
    unsigned long *out_width, unsigned long *out_height)
{
    if (!dst_bgr || !out_width || !out_height || !g_started || !g_device)
        return 0;

    IDirect3DSurface8 *surface = NULL;
    if (FAILED(g_device->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &surface)) || !surface)
        return 0;

    D3DSURFACE_DESC desc;
    if (FAILED(surface->GetDesc(&desc)))
    {
        surface->Release();
        return 0;
    }

    unsigned long w = desc.Width;
    unsigned long h = desc.Height;
    /* (a smaller buffer: half the size, unless the full size is wanted in parts) */
    const unsigned long step = !full && w * h * 3UL > max_bytes ? 2UL : 1UL;
    w /= step;
    h /= step;
    unsigned long end_row = w ? first_row + max_bytes / (w * 3UL) : 0;
    if (end_row > h)
        end_row = h;
    if (first_row >= end_row || ((w * 3UL) % 4UL) != 0)
    {
        surface->Release();
        return 0;
    }

    D3DLOCKED_RECT locked;
    if (FAILED(surface->LockRect(&locked, NULL, D3DLOCK_READONLY | D3DLOCK_TILED)))
    {
        surface->Release();
        return 0;
    }

    const unsigned char *src_rows = (const unsigned char *)locked.pBits;
    unsigned char *dst = dst_bgr;
    for (unsigned long y = first_row; y < end_row; ++y)
    {
        const unsigned char *row = src_rows + y * step * (unsigned long)locked.Pitch;
        for (unsigned long x = 0; x < w; ++x)
        {
            /* D3DFMT_LIN_A8R8G8B8 / X8R8G8B8 in little-endian memory is B, G, R, A. */
            dst[0] = row[x * step * 4 + 0];
            dst[1] = row[x * step * 4 + 1];
            dst[2] = row[x * step * 4 + 2];
            dst += 3;
        }
    }

    surface->UnlockRect();
    surface->Release();
    *out_width = w;
    *out_height = h;
    return 1;
}

/* A screenshot is asked for on the remote control's thread and taken by the renderer, at the end of a frame: D3D8 has no
 * lock, and a call into it from another thread while a push chunk is open writes its fence over the chunk's first words
 * (the GPU then ran indices as commands). state: 0 none, 1 asked, 2 being taken, 3 taken, 4 failed. */
static struct
{
    volatile LONG state;
    unsigned char *dst;
    unsigned long max_bytes, first_row, width, height;
    int full;
} g_shot;

static void take_asked_screenshot(void)
{
    if (g_shot.state == 1 && InterlockedCompareExchange(&g_shot.state, 2, 1) == 1)
        g_shot.state = capture_back_buffer_bgr(g_shot.dst, g_shot.max_bytes, g_shot.first_row, g_shot.full, &g_shot.width, &g_shot.height) ? 3 : 4;
}

/* (nx.h) The buffer the flip has just given back, before anything is drawn over it: the GPU was done with it long ago, so
 * nothing waits. The processor reads it past its caches, one bus transaction a place. */
static unsigned long g_picture[NX_PICTURE_ROWS * NX_PICTURE_COLUMNS];
static int g_picture_taken;

static void take_picture(void)
{
    static unsigned long half, reads, ticks;
    const unsigned long start = (unsigned long)nx_microseconds();
    IDirect3DSurface8 *surface = NULL;
    D3DLOCKED_RECT locked;
    unsigned long row, column;

    if (!g_bb_width || !g_bb_height || FAILED(g_device->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &surface)) || !surface)
        return;
    if (SUCCEEDED(surface->LockRect(&locked, NULL, D3DLOCK_NOOVERWRITE | D3DLOCK_READONLY | D3DLOCK_TILED)))
    {
        half ^= 1;
        for (row = half; row < NX_PICTURE_ROWS; row += 2)
        {
            const unsigned long *line = (const unsigned long *)((const unsigned char *)locked.pBits +
                (2 * row + 1) * g_bb_height / (2 * NX_PICTURE_ROWS) * (unsigned long)locked.Pitch);

            for (column = 0; column < NX_PICTURE_COLUMNS; column++)
                g_picture[row * NX_PICTURE_COLUMNS + column] =
                    line[(2 * column + 1) * g_bb_width / (2 * NX_PICTURE_COLUMNS)] & 0xFFFFFFUL;
        }
        surface->UnlockRect();
        g_picture_taken = 1;
        ticks += (unsigned long)nx_microseconds() - start;
        if (++reads == 600)
        {
            char line[96];

            snprintf(line, sizeof(line), "halo3-xbox: display: reading the picture takes %lu microseconds a frame\n", ticks / reads);
            nx_print(line);
        }
    }
    surface->Release();
}

const unsigned long *nx_gpu_picture(void)
{
    return g_picture_taken ? g_picture : NULL;
}

int nx_gpu_finish(void)
{
    if (!g_started || !g_device)
        return 0;
    park_unless_console_owner();
    close_active_chunk();
    take_asked_screenshot();
    InterlockedIncrement(&g_frames_pending);
    (void)D3DDevice_Swap(D3DSWAP_DEFAULT);
    D3D__DirtyFlags = 0;
    g_last_swap_fence = D3DDevice_InsertFence();
    refresh_back_buffer_info();
    take_picture();
    return 0;
}

void nx_gpu_gamma(float exponent)
{
    D3DGAMMARAMP ramp;
    char line[96];
    int i;

    if (!g_device)
        return;
    for (i = 0; i < 256; i++)
        ramp.red[i] = ramp.green[i] = ramp.blue[i] = (BYTE)(255.0 * pow(i / 255.0, (double)exponent) + 0.5);
    D3DDevice_SetGammaRamp(exponent == 1.0f ? D3DSGR_IMMEDIATE : 0, &ramp);
    snprintf(line, sizeof(line), "halo3-xbox: display: a pixel's value to the power %ld/1000\n", (long)(exponent * 1000.0f + 0.5f));
    nx_print(line);
}

void nx_gpu_wait_for_vblank(void)
{
    if (g_device)
    {
        close_active_chunk();
        D3DDevice_KickPushBuffer();
    }
    nx_gpu_wait_for_vblank_only();
}

void nx_gpu_wait_for_vblank_only(void)
{
    if (!g_started)
    {
        XVideoWaitForVBlank();
        return;
    }
    unsigned long start = g_vblank_count;
    ULONGLONG t0 = KeQueryPerformanceCounter();
    ULONGLONG limit = KeQueryPerformanceFrequency() / 20; /* 50 ms safety cap */
    while (g_vblank_count == start)
    {
        if (KeQueryPerformanceCounter() - t0 > limit)
            break;
        if (KeGetCurrentIrql() == PASSIVE_LEVEL)
            NtYieldExecution();
        else
            __asm__ __volatile__("pause");
    }
}

unsigned long nx_gpu_vblank_count(void)
{
    return g_vblank_count;
}

int nx_gpu_busy(void)
{
    if (!g_started || !g_device)
        return 0;
    close_active_chunk();
    D3DDevice_KickPushBuffer();
    return g_last_swap_fence ? (D3DDevice_IsFencePending(g_last_swap_fence) ? 1 : 0) : 0;
}

void nx_gpu_wait_until_idle(void)
{
    if (!g_started || !g_device)
        return;
    close_active_chunk();
    DWORD fence = D3DDevice_InsertFence();
    ULONGLONG t0 = KeQueryPerformanceCounter();
    D3DDevice_BlockOnFence(fence);
    note_wait(KeQueryPerformanceCounter() - t0);
}

void nx_gpu_drain(void)
{
    nx_gpu_wait_until_idle();
}

unsigned long long nx_microseconds(void)
{
    ULONGLONG freq = KeQueryPerformanceFrequency();
    return freq ? (KeQueryPerformanceCounter() * 1000000ULL / freq) : 0;
}

void nx_gpu_stats(unsigned long *kicks, unsigned long *dwords, unsigned long *wait_microseconds)
{
    ULONGLONG freq = KeQueryPerformanceFrequency();
    if (kicks) *kicks = g_stat_kicks;
    if (dwords) *dwords = g_stat_dwords;
    if (wait_microseconds)
        *wait_microseconds = freq ? (unsigned long)(g_stat_wait_ticks * 1000000ULL / freq) : 0;
    g_stat_kicks = 0;
    g_stat_dwords = 0;
    g_stat_wait_ticks = 0;
}

int rx_gpu_capture_screenshot_bgr(unsigned char *dst_bgr, unsigned long max_bytes, unsigned long first_row, int full,
    unsigned long *out_width, unsigned long *out_height)
{
    if (!dst_bgr || !out_width || !out_height || !g_started || g_shot.state)
        return 0;
    g_shot.dst = dst_bgr;
    g_shot.max_bytes = max_bytes;
    g_shot.first_row = first_row;
    g_shot.full = full;
    InterlockedExchange(&g_shot.state, 1);
    for (int waited = 0; g_shot.state < 3; waited += 5)
    {
        /* (no frame for 8 s: a load, or a stop) */
        if (waited >= 8000 && InterlockedCompareExchange(&g_shot.state, 0, 1) == 1)
            return 0;
        Sleep(5);
    }
    int taken = g_shot.state == 3;
    *out_width = g_shot.width;
    *out_height = g_shot.height;
    g_shot.state = 0;
    return taken;
}

} /* extern "C" */
