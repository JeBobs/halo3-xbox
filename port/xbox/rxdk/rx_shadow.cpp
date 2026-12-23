/*
 * RX_SHADOW.CPP
 *
 * 256x256 D3DFMT_D16 (128 KB) hardware depth-shadow render target over RXDK D3D8.
 * Gated behind HALO3_XBOX_SHADOWS=1 (off by default until shadow receiver shaders
 * are wired in xr_mesh.c).
 */
#include <xboxkrnl/xboxkrnl.h>

#include <stdio.h>

#include "nx.h"
#include "rx_gpu.h"
#include "rx_shadow.h"

extern "C" {

static IDirect3DTexture8 *g_shadow_tex = NULL;
static IDirect3DSurface8 *g_shadow_surf = NULL;
static IDirect3DSurface8 *g_saved_color = NULL;
static IDirect3DSurface8 *g_saved_depth = NULL;
static unsigned long g_shadow_phys = 0;
static int g_in_pass = 0;

int rx_shadow_init(void)
{
    if (g_shadow_tex && g_shadow_surf)
        return 1;
    IDirect3DDevice8 *dev = (IDirect3DDevice8 *)rx_gpu_device();
    if (!dev)
        return 0;

    HRESULT hr = dev->CreateTexture(RX_SHADOW_SIZE, RX_SHADOW_SIZE, 1,
        D3DUSAGE_DEPTHSTENCIL, D3DFMT_D16, D3DPOOL_DEFAULT, &g_shadow_tex);
    if (FAILED(hr) || !g_shadow_tex)
    {
        char line[128];
        snprintf(line, sizeof(line),
            "halo3-xbox: rxdk shadow CreateTexture(256x256 D16) failed (%08lx)\n",
            (unsigned long)hr);
        nx_print(line);
        g_shadow_tex = NULL;
        return 0;
    }

    hr = g_shadow_tex->GetSurfaceLevel(0, &g_shadow_surf);
    if (FAILED(hr) || !g_shadow_surf)
    {
        g_shadow_tex->Release();
        g_shadow_tex = NULL;
        g_shadow_surf = NULL;
        return 0;
    }

    D3DLOCKED_RECT locked;
    if (SUCCEEDED(g_shadow_tex->LockRect(0, &locked, NULL, D3DLOCK_READONLY)))
    {
        g_shadow_phys = (unsigned long)MmGetPhysicalAddress(locked.pBits) & 0x03FFFFFFUL;
        g_shadow_tex->UnlockRect(0);
    }

    nx_print("halo3-xbox: rxdk 256x256 D16 hardware shadow map ready (128 KB)\n");
    return 1;
}

int rx_shadow_available(void)
{
    return (g_shadow_tex && g_shadow_surf) ? 1 : 0;
}

int rx_shadow_begin(void)
{
    if (g_in_pass || !g_shadow_surf)
        return 0;
    IDirect3DDevice8 *dev = (IDirect3DDevice8 *)rx_gpu_device();
    if (!dev)
        return 0;

    nx_gpu_flush();
    g_saved_color = NULL;
    g_saved_depth = NULL;
    dev->GetRenderTarget(&g_saved_color);
    dev->GetDepthStencilSurface(&g_saved_depth);

    if (FAILED(dev->SetRenderTarget(NULL, g_shadow_surf)))
    {
        if (g_saved_color) { g_saved_color->Release(); g_saved_color = NULL; }
        if (g_saved_depth) { g_saved_depth->Release(); g_saved_depth = NULL; }
        return 0;
    }

    dev->Clear(0, NULL, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    g_in_pass = 1;
    return 1;
}

void rx_shadow_end(void)
{
    if (!g_in_pass)
        return;
    IDirect3DDevice8 *dev = (IDirect3DDevice8 *)rx_gpu_device();
    if (dev)
    {
        nx_gpu_flush();
        dev->SetRenderTarget(g_saved_color, g_saved_depth);
    }
    if (g_saved_color) { g_saved_color->Release(); g_saved_color = NULL; }
    if (g_saved_depth) { g_saved_depth->Release(); g_saved_depth = NULL; }
    g_in_pass = 0;
}

unsigned long rx_shadow_texture_physical(void)
{
    return g_shadow_phys;
}

void rx_shadow_shutdown(void)
{
    if (g_in_pass)
        rx_shadow_end();
    if (g_shadow_surf) { g_shadow_surf->Release(); g_shadow_surf = NULL; }
    if (g_shadow_tex)  { g_shadow_tex->Release();  g_shadow_tex = NULL; }
    g_shadow_phys = 0;
}

} /* extern "C" */
