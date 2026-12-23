#ifndef HALO3_RXDK_HAL_VIDEO_H
#define HALO3_RXDK_HAL_VIDEO_H

#ifdef __cplusplus
extern "C" {
#endif

#define REFRESH_DEFAULT 0

typedef struct _VIDEO_MODE {
    int width;
    int height;
    int bpp;
    int refresh;
} VIDEO_MODE;

#define VIDEO_WIDESCREEN 0x00010000
#define VIDEO_MODE_480P  0x00080000
#define VIDEO_MODE_720P  0x00020000
#define VIDEO_MODE_1080I 0x00040000

#define VIDEO_REGION_NTSCM 0x00000100
#define VIDEO_REGION_NTSCJ 0x00000200
#define VIDEO_REGION_PAL   0x00000400

int XVideoSetMode(int width, int height, int bpp, int refresh);
VIDEO_MODE XVideoGetMode(void);
void *XVideoGetFB(void);
void XVideoWaitForVBlank(void);

#ifdef __cplusplus
}
#endif

#endif
