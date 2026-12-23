/*
 * RX_GPU.H
 *
 * RXDK Direct3D8 extensions exported alongside nx.h's GPU contract so
 * Phase 2 RemoteControl (SHOT) and Phase 3 D3D8 shaders/shadows can
 * access the live IDirect3DDevice8 directly.
 */
#ifndef HALO3_RXDK_RX_GPU_H
#define HALO3_RXDK_RX_GPU_H

#ifdef __cplusplus
extern "C" {
#endif

/* Returns the live IDirect3DDevice8* (or NULL before nx_gpu_start succeeds). */
void *rx_gpu_device(void);

/* Captures the current front/back buffer as top-down 24bpp BGR pixels
 * (suitable for a 54-byte BMP header). Returns 1 on success, 0 on failure. */
int rx_gpu_capture_screenshot_bgr(unsigned char *dst_bgr, unsigned long max_bytes,
    unsigned long *out_width, unsigned long *out_height);

/* Returns whether the active depth buffer uses D3DFMT_F24S8 float-Z. */
int rx_gpu_float_z_enabled(void);

#ifdef __cplusplus
}
#endif

#endif /* HALO3_RXDK_RX_GPU_H */
