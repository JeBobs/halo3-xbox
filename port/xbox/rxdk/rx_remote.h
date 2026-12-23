/*
 * RX_REMOTE.H
 *
 * Sunder-compatible RemoteControl TCP server (port 1001) for off-console
 * health checks, live log tailing, screenshots, and remote exit.
 */
#ifndef HALO3_RXDK_RX_REMOTE_H
#define HALO3_RXDK_RX_REMOTE_H

#ifdef __cplusplus
extern "C" {
#endif

#define RX_REMOTE_PORT 1001

int  rx_remote_init(void);
void rx_remote_poll(void);
void rx_remote_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* HALO3_RXDK_RX_REMOTE_H */
