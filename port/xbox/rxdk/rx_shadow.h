/*
 * RX_SHADOW.H
 *
 * 256x256 D3DFMT_D16 (128 KB) hardware depth shadow map target over RXDK
 * IDirect3DDevice8, mirroring Sunder's NV2A flashlight/dynamic shadow setup.
 */
#ifndef HALO3_RXDK_RX_SHADOW_H
#define HALO3_RXDK_RX_SHADOW_H

#ifdef __cplusplus
extern "C" {
#endif

#define RX_SHADOW_SIZE 256

int  rx_shadow_init(void);
int  rx_shadow_available(void);
int  rx_shadow_begin(void);
void rx_shadow_end(void);
unsigned long rx_shadow_texture_physical(void);
void rx_shadow_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* HALO3_RXDK_RX_SHADOW_H */
