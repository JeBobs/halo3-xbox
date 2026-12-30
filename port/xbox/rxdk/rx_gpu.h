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

/* Frees the pre-D3D boot framebuffer so CreateDevice gets ~1.2 MB of low contiguous RAM back. */
void rx_video_release_boot_fb(void);

/* Returns the live IDirect3DDevice8* (or NULL before nx_gpu_start succeeds). */
void *rx_gpu_device(void);

/* Captures the current front/back buffer as top-down 24bpp BGR pixels
 * (suitable for a 54-byte BMP header), from first_row on as many rows as max_bytes holds; at half
 * the size where the whole picture does not fit, unless full is set. The sizes returned are the whole picture's.
 * Returns 1 on success, 0 on failure. */
int rx_gpu_capture_screenshot_bgr(unsigned char *dst_bgr, unsigned long max_bytes, unsigned long first_row, int full,
    unsigned long *out_width, unsigned long *out_height);

/* Returns whether the active depth buffer uses D3DFMT_F24S8 float-Z. */
int rx_gpu_float_z_enabled(void);

/* Returns whether the depth buffer can be read as a texture (a float one, not compressed: HALO3_XBOX_AO). */
int rx_gpu_depth_readable(void);

/* Hardware fence wrappers over RXDK D3D8 (always flush active push chunk first). */
unsigned long rx_gpu_insert_fence(void);
int rx_gpu_is_fence_pending(unsigned long fence);
void rx_gpu_block_on_fence(unsigned long fence);

/* Full-target D3D8 clear (supports both D24S8 and F24S8). */
void rx_gpu_clear(unsigned long xr_flags, unsigned long color, float depth, unsigned long stencil);

/* Swizzles a linear image into NV2A Morton layout using xgraphics.lib's XGSwizzleRect. */
void rx_gpu_swizzle_rect(const void *src, unsigned long src_pitch, void *dst,
    unsigned long width, unsigned long height, unsigned long bytes_per_pixel);

#ifdef __cplusplus
}
#endif

#endif /* HALO3_RXDK_RX_GPU_H */
