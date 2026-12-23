#ifndef HALO3_RXDK_NXDK_MOUNT_H
#define HALO3_RXDK_NXDK_MOUNT_H

#ifdef __cplusplus
extern "C" {
#endif

int nxIsDriveMounted(char drive);
int nxMountDrive(char drive, const char *target);

#ifdef __cplusplus
}
#endif

#endif
