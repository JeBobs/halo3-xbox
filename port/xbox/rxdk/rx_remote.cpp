/*
 * RX_REMOTE.CPP
 *
 * Sunder-compatible RemoteControl TCP server on port 1001.
 * Allows off-console health checks, live log tailing, screenshots, and clean
 * reboot to dashboard even if the main game thread stalls during boot/play.
 *
 * Protocol (line-oriented \r\n):
 *   PING             -> OK GAME halo3-xbox rxdk\r\n (Sunder's role word; its launcher says OK LAUNCHER)
 *   LOAD             -> ERR usage...\r\n (not supported; "usage" is how Sunder's tools tell a game from the launcher)
 *   STATUS | MEM     -> 200 STATUS mem_total=... mem_free=... gpu=... vbl=... calls=... last_call=...\r\n
 *   LOGS             -> 200 LOGS <bytes>\r\n<raw log tail bytes>
 *   SCREENSHOT | SHOT-> 200 BMP <bytes>\r\n<54-byte top-down 24bpp BMP header + BGR pixels>
 *   EXIT             -> OK EXITING\r\n (then starts the launcher: nx_exit_to_launcher)
 *   REBOOT           -> OK REBOOTING\r\n (then flushes log and reboots to dashboard)
 */
#include <xboxkrnl/xboxkrnl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"
#include "rx_gpu.h"
#include "rx_remote.h"

extern "C" {

static SOCKET g_listen = INVALID_SOCKET;
static volatile LONG g_initialized = 0;

static void put_u16_le(unsigned char *p, unsigned short v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void put_u32_le(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static unsigned long write_bmp_header(unsigned char *hdr, unsigned long w, unsigned long h)
{
    unsigned long pixel_bytes = w * h * 3UL;
    unsigned long file_bytes = 54UL + pixel_bytes;
    memset(hdr, 0, 54);
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_u32_le(hdr + 2, file_bytes);
    put_u32_le(hdr + 10, 54);
    put_u32_le(hdr + 14, 40);
    put_u32_le(hdr + 18, w);
    /* Negative height = top-down BMP matching D3D8 linear row order. */
    put_u32_le(hdr + 22, (unsigned long)(-(long)h));
    put_u16_le(hdr + 26, 1);
    put_u16_le(hdr + 28, 24);
    put_u32_le(hdr + 34, pixel_bytes);
    return file_bytes;
}

static int send_all(SOCKET s, const void *data, unsigned long bytes)
{
    const unsigned char *p = (const unsigned char *)data;
    unsigned long sent = 0;
    unsigned long start = GetTickCount();
    while (sent < bytes && (GetTickCount() - start) < 15000UL)
    {
        unsigned long chunk = bytes - sent;
        if (chunk > 4096UL)
            chunk = 4096UL;
        int n = send(s, (const char *)(p + sent), (int)chunk, 0);
        if (n > 0)
        {
            sent += (unsigned long)n;
            continue;
        }
        if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
        {
            Sleep(1);
            continue;
        }
        return 0;
    }
    return sent == bytes;
}

/* whether the kernel has 128 KB left: the network takes a picture's packets from it (with 20 KB left the picture
stopped after 10 KB) */
static bool packets_have_room(void)
{
    MM_STATISTICS memory;

    memset(&memory, 0, sizeof(memory));
    memory.Length = sizeof(memory);
    return MmQueryStatistics(&memory) >= 0 && memory.AvailablePages >= 32;
}

static void send_line(SOCKET s, const char *line)
{
    send_all(s, line, (unsigned long)strlen(line));
}

static int recv_line(SOCKET s, char *buf, unsigned long cap)
{
    unsigned long used = 0;
    unsigned long start = GetTickCount();
    while (used + 1 < cap && (GetTickCount() - start) < 5000UL)
    {
        char ch = 0;
        int n = recv(s, &ch, 1, 0);
        if (n == 1)
        {
            if (ch == '\r')
                continue;
            if (ch == '\n')
                break;
            buf[used++] = ch;
            continue;
        }
        if (n == 0)
            break;
        if (WSAGetLastError() == WSAEWOULDBLOCK)
        {
            Sleep(1);
            continue;
        }
        return 0;
    }
    buf[used] = '\0';
    return used > 0;
}

static void handle_client(SOCKET client)
{
    u_long nb = 1;
    ioctlsocket(client, FIONBIO, &nb);

    char cmd[128];
    if (!recv_line(client, cmd, sizeof(cmd)))
    {
        closesocket(client);
        return;
    }

    if (_stricmp(cmd, "PING") == 0)
    {
        send_line(client, "OK GAME halo3-xbox rxdk\r\n");
    }
    else if (_stricmp(cmd, "STATUS") == 0 || _stricmp(cmd, "MEM") == 0)
    {
        unsigned long total = 0, avail = 0;
        nx_memory_status(&total, &avail);
        char reply[320];
        snprintf(reply, sizeof(reply),
            "200 STATUS mem_total=%lu mem_free=%lu gpu=%d vbl=%lu calls=%lu last_call=%s\r\n",
            total, avail, nx_gpu_started(), nx_gpu_vblank_count(),
            platform_call_count(), platform_last_call() ? platform_last_call() : "none");
        send_line(client, reply);
    }
    else if (_stricmp(cmd, "LOGS") == 0)
    {
        const unsigned long max_log = 65536UL;
        char *buf = (char *)malloc(max_log);
        if (!buf)
        {
            send_line(client, "ERR out of memory\r\n");
        }
        else
        {
            unsigned long n = nx_log_ring_snapshot(buf, max_log);
            char hdr[64];
            snprintf(hdr, sizeof(hdr), "200 LOGS %lu\r\n", n);
            if (send_all(client, hdr, (unsigned long)strlen(hdr)) && n > 0)
                send_all(client, buf, n);
            free(buf);
        }
    }
    else if (_stricmp(cmd, "SHOT") == 0 || _stricmp(cmd, "SCREENSHOT") == 0 || _stricmp(cmd, "SHOT FULL") == 0)
    {
        /* (FULL: every pixel, in strips, each from a frame of its own, however little memory there is) */
        const int full = _stricmp(cmd, "SHOT FULL") == 0;
        unsigned long w = nx_gpu_back_buffer_width();
        unsigned long h = nx_gpu_back_buffer_height();
        if (w == 0 || h == 0 || w > 1280 || h > 720)
        {
            send_line(client, "ERR no active framebuffer\r\n");
        }
        else
        {
            unsigned long max_bytes = w * h * 3UL;
            unsigned char *bmp = full ? NULL : (unsigned char *)malloc(54UL + max_bytes);
            if (!full && (!bmp || !packets_have_room()))   /* half the size, every second pixel, then */
            {
                free(bmp);
                bmp = (unsigned char *)malloc(54UL + (max_bytes /= 4UL));
            }
            if (!bmp)   /* a big level: in strips, each from a frame of its own */
                bmp = (unsigned char *)malloc(54UL + (max_bytes = 24UL * 1024UL));
            if (!bmp)
            {
                send_line(client, "ERR out of memory\r\n");
            }
            else
            {
                unsigned long out_w = 0, out_h = 0, row = 0;
                if (rx_gpu_capture_screenshot_bgr(bmp + 54, max_bytes, 0, full, &out_w, &out_h))
                {
                    char hdr[64];
                    snprintf(hdr, sizeof(hdr), "200 BMP %lu\r\n", write_bmp_header(bmp, out_w, out_h));
                    int sent = send_all(client, hdr, (unsigned long)strlen(hdr)) && send_all(client, bmp, 54UL);
                    while (sent)
                    {
                        unsigned long rows = max_bytes / (out_w * 3UL);
                        if (rows > out_h - row)
                            rows = out_h - row;
                        sent = send_all(client, bmp + 54, rows * out_w * 3UL) && (row += rows) < out_h &&
                            rx_gpu_capture_screenshot_bgr(bmp + 54, max_bytes, row, full, &out_w, &out_h);
                    }
                }
                else
                {
                    send_line(client, "ERR capture failed\r\n");
                }
                free(bmp);
            }
        }
    }
    else if (_strnicmp(cmd, "LOAD", 4) == 0)
    {
        send_line(client, "ERR usage: halo3-xbox has no LOAD\r\n");
    }
    else if (_stricmp(cmd, "EXIT") == 0)
    {
        send_line(client, "OK EXITING\r\n");
        closesocket(client);
        nx_exit_to_launcher();
        return;
    }
    else if (_stricmp(cmd, "REBOOT") == 0)
    {
        send_line(client, "OK REBOOTING\r\n");
        closesocket(client);
        nx_log_flush();
        nx_launch_dashboard();
        return;
    }
    else
    {
        send_line(client, "ERR unknown command\r\n");
    }

    closesocket(client);
}

int rx_remote_init(void)
{
    if (g_initialized)
        return g_listen != INVALID_SOCKET;
    if (!nx_network_present())
        return 0;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return 0;

    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(RX_REMOTE_PORT);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(s, (const struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR ||
        listen(s, 2) == SOCKET_ERROR)
    {
        closesocket(s);
        return 0;
    }

    g_listen = s;
    g_initialized = 1;
    nx_print("halo3-xbox: rxdk RemoteControl listening on TCP port 1001\n");
    return 1;
}

void rx_remote_poll(void)
{
    if (!g_initialized || g_listen == INVALID_SOCKET)
        return;

    for (int i = 0; i < 4; ++i)
    {
        SOCKET client = accept(g_listen, NULL, NULL);
        if (client == INVALID_SOCKET)
            break;
        handle_client(client);
    }
}

void rx_remote_shutdown(void)
{
    if (g_listen != INVALID_SOCKET)
    {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    g_initialized = 0;
}

} /* extern "C" */
