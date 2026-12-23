#ifndef HALO3_RXDK_HAL_DEBUG_H
#define HALO3_RXDK_HAL_DEBUG_H

#ifdef __cplusplus
extern "C" {
#endif

void debugClearScreen(void);
void debugPrint(const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif
