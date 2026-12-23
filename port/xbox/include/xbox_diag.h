/*
XBOX_DIAG.H

Backend-neutral diagnostics and logging contract for the original Xbox port.
Plain C types only: no NXDK, RXDK, or Xbox 360 SDK headers.

Implemented today in port/xbox/src/nx_kernel.c over nxdk; kept stable so
Phase 2's RXDK backend can provide the exact same entry points alongside:
  - xbox_remote_init / xbox_remote_poll / xbox_remote_shutdown (Sunder
    RemoteControl TCP port 1001: LOGS, SHOT, EXIT, PERF)
  - halo3.map crash symbolication and optional libsmb2 crash dump upload
*/

#ifndef __HALO_XBOX_DIAG_H
#define __HALO_XBOX_DIAG_H

/* Flush pending ring-buffer log lines to HDD, flush the volume, and drain
any queued UDP log packets (safe only at PASSIVE_LEVEL; no-op otherwise). */
void nx_log_flush(void);

/* Enable (1) or disable (0) synchronous flush-on-write for HDD logging.
Enabled during boot so the last line before a hard freeze survives power-off;
disabled once entering gameplay so the background log thread handles draining. */
void nx_log_set_boot_mode(int boot);

/* Emit a tagged "[boot]" progress line and flush it immediately to HDD. */
void nx_log_breadcrumb(const char *stage);

/* Write a crash/assert summary plus the trailing log ring to T:\crash_dump.txt
(fallback Z:\crash_dump.txt). Safe only at PASSIVE_LEVEL. */
void nx_log_write_crash_dump(const char *summary);

/* Copy up to max_bytes of the trailing ring-buffer log into dst (oldest first,
NUL-terminated when max_bytes > 0). Returns number of bytes written (excluding NUL). */
unsigned long nx_log_ring_snapshot(char *dst, unsigned long max_bytes);

#endif
