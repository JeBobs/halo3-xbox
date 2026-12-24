/*
 * RX_NET.CPP
 *
 * RXDK networking backend (replaces lwIP-based nx_net.c, nx_lan.c, nx_live.c).
 * MUST link xonline.lib (NEVER xonlineS.lib), with XNET_STARTUP_BYPASS_SECURITY,
 * mirroring Sunder's Engine/Platform/Xbox/XboxNet.cpp so untrusted PC hosts
 * (UDP logs, RemoteControl TCP port 1001, System Link LAN) work cleanly.
 */
#include <xboxkrnl/xboxkrnl.h>
#include <nxdk/net.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"
#include "posix.h"
#include "../../sdk/online/lan_host.h"
#include "../../sdk/online/live_host.h"

extern "C" {

static volatile LONG g_net_state = 0; /* 0 idle, 1 starting, 2 ready, -1 failed */
static int g_net_present = 0;

static int rx_net_ensure_started(void)
{
    if (InterlockedCompareExchange(&g_net_state, 1, 0) == 0)
    {
        XNetStartupParams xnsp;
        memset(&xnsp, 0, sizeof(xnsp));
        xnsp.cfgSizeOfStruct = sizeof(xnsp);
        xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
        INT xerr = XNetStartup(&xnsp);
        if (xerr != 0)
        {
            char line[96];
            snprintf(line, sizeof(line), "halo3-xbox: rxdk XNetStartup failed (%d)\n", xerr);
            nx_print(line);
            InterlockedExchange(&g_net_state, -1);
            return 0;
        }

        WSADATA wsa;
        int werr = WSAStartup(MAKEWORD(2, 2), &wsa);
        if (werr != 0)
        {
            char line[96];
            snprintf(line, sizeof(line), "halo3-xbox: rxdk WSAStartup failed (%d)\n", werr);
            nx_print(line);
            InterlockedExchange(&g_net_state, -1);
            return 0;
        }

        /* Briefly poll for link/DHCP acquisition (up to ~1.5 s) without blocking offline boot. */
        XNADDR xnaddr;
        DWORD status = XNET_GET_XNADDR_PENDING;
        for (int i = 0; i < 30; ++i)
        {
            status = XNetGetTitleXnAddr(&xnaddr);
            if (status != XNET_GET_XNADDR_PENDING)
                break;
            Sleep(50);
        }

        g_net_present = 1;
        InterlockedExchange(&g_net_state, 2);

        char line[128];
        const unsigned char *ip = (const unsigned char *)&xnaddr.ina.s_addr;
        snprintf(line, sizeof(line),
            "halo3-xbox: rxdk net ready (status=0x%lx ip=%u.%u.%u.%u)\n",
            (unsigned long)status, ip[0], ip[1], ip[2], ip[3]);
        nx_print(line);
        return 1;
    }

    while (g_net_state == 1)
        Sleep(10);
    return g_net_state == 2;
}

int nxNetInit(void *param)
{
    (void)param;
    return rx_net_ensure_started() ? 0 : -1;
}

int nx_network_present(void)
{
    return g_net_present;
}

/* ---- Monitors (critical section + semaphore condition) ---- */
#define MONITOR_COUNT 2

struct rx_monitor
{
    volatile LONG state;
    RTL_CRITICAL_SECTION lock;
    HANDLE semaphore;
    unsigned long waiters;
    unsigned long generation;
};

static rx_monitor g_monitors[MONITOR_COUNT];

static rx_monitor *monitor_get(int which)
{
    rx_monitor *m = &g_monitors[which];
    if (m->state == 2)
        return m;
    if (InterlockedCompareExchange(&m->state, 1, 0) == 0)
    {
        RtlInitializeCriticalSection(&m->lock);
        if (!NT_SUCCESS(NtCreateSemaphore(&m->semaphore, NULL, 0, 0x7FFFFFFF)))
            m->semaphore = NULL;
        InterlockedExchange(&m->state, 2);
        return m;
    }
    while (m->state != 2)
        NtYieldExecution();
    return m;
}

void nx_monitor_enter(int which)
{
    RtlEnterCriticalSection(&monitor_get(which)->lock);
}

void nx_monitor_leave(int which)
{
    RtlLeaveCriticalSection(&g_monitors[which].lock);
}

void nx_monitor_wait(int which, unsigned int timeout_ms)
{
    rx_monitor *m = &g_monitors[which];
    unsigned long gen = m->generation;
    LARGE_INTEGER timeout;

    if (!m->semaphore)
    {
        unsigned int slice = timeout_ms < 10 ? timeout_ms : 10;
        timeout.QuadPart = -10000LL * (LONGLONG)slice;
        RtlLeaveCriticalSection(&m->lock);
        KeDelayExecutionThread(UserMode, FALSE, &timeout);
        RtlEnterCriticalSection(&m->lock);
        return;
    }

    m->waiters++;
    RtlLeaveCriticalSection(&m->lock);
    timeout.QuadPart = -10000LL * (LONGLONG)timeout_ms;
    NTSTATUS status = NtWaitForSingleObjectEx(m->semaphore, UserMode, FALSE,
        timeout_ms == 0xFFFFFFFFU ? NULL : &timeout);
    RtlEnterCriticalSection(&m->lock);
    if (status != STATUS_SUCCESS && m->generation == gen && m->waiters > 0)
        m->waiters--;
}

void nx_monitor_wake_all(int which)
{
    rx_monitor *m = &g_monitors[which];
    if (m->waiters > 0 && m->semaphore)
        NtReleaseSemaphore(m->semaphore, (LONG)m->waiters, NULL);
    m->waiters = 0;
    m->generation++;
}

/* ---- Online thread helper ---- */
struct rx_thread_start
{
    void (*entry)(void *);
    void *arg;
};

static unsigned long __stdcall rx_thread_main(void *param)
{
    rx_thread_start start = *(rx_thread_start *)param;
    free(param);
    start.entry(start.arg);
    return 0;
}

void *nx_online_thread(void (*entry)(void *), void *argument, unsigned long stack_size)
{
    rx_thread_start *start = (rx_thread_start *)malloc(sizeof(*start));
    if (!start)
        return NULL;
    start->entry = entry;
    start->arg = argument;
    HANDLE h = (HANDLE)nx_create_thread(stack_size ? stack_size : 65536, rx_thread_main, start, 0, NULL);
    if (!h)
        free(start);
    return h;
}

/* ---- posix.h socket helpers over RXDK Winsock ---- */
static int g_last_wsa_error = 0;

int posix_socket_last_error(void)
{
    return g_last_wsa_error;
}

static int ws_fail(void)
{
    g_last_wsa_error = WSAGetLastError();
    return -1;
}

int posix_socket(int family, int type, int protocol)
{
    SOCKET s = socket(family, type, protocol);
    if (s == INVALID_SOCKET)
        return ws_fail();
    return (int)s;
}

int posix_socket_close(int sock)
{
    if (closesocket((SOCKET)sock) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_bind(int sock, const void *address, int address_length)
{
    if (bind((SOCKET)sock, (const struct sockaddr *)address, address_length) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_connect(int sock, const void *address, int address_length)
{
    if (connect((SOCKET)sock, (const struct sockaddr *)address, address_length) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_listen(int sock, int backlog)
{
    if (listen((SOCKET)sock, backlog) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_accept(int sock, void *address, int *address_length)
{
    SOCKET client = accept((SOCKET)sock, (struct sockaddr *)address, address_length);
    if (client == INVALID_SOCKET)
        return ws_fail();
    return (int)client;
}

int posix_socket_send(int sock, const void *buffer, int length, int flags)
{
    int sent = send((SOCKET)sock, (const char *)buffer, length, flags);
    if (sent == SOCKET_ERROR)
        return ws_fail();
    return sent;
}

int posix_socket_sendto(int sock, const void *buffer, int length, int flags,
    const void *address, int address_length)
{
    int sent = sendto((SOCKET)sock, (const char *)buffer, length, flags,
        (const struct sockaddr *)address, address_length);
    if (sent == SOCKET_ERROR)
        return ws_fail();
    return sent;
}

int posix_socket_recv(int sock, void *buffer, int length, int flags)
{
    int recvd = recv((SOCKET)sock, (char *)buffer, length, flags);
    if (recvd == SOCKET_ERROR)
        return ws_fail();
    return recvd;
}

int posix_socket_recvfrom(int sock, void *buffer, int length, int flags,
    void *address, int *address_length)
{
    int recvd = recvfrom((SOCKET)sock, (char *)buffer, length, flags,
        (struct sockaddr *)address, address_length);
    if (recvd == SOCKET_ERROR)
        return ws_fail();
    return recvd;
}

int posix_socket_shutdown(int sock, int how)
{
    if (shutdown((SOCKET)sock, how) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_set_nonblocking(int sock, int nonblocking)
{
    u_long mode = nonblocking ? 1UL : 0UL;
    if (ioctlsocket((SOCKET)sock, FIONBIO, &mode) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_bytes_available(int sock, posix_ulong *count)
{
    u_long avail = 0;
    if (ioctlsocket((SOCKET)sock, FIONREAD, &avail) == SOCKET_ERROR)
        return ws_fail();
    if (count)
        *count = (posix_ulong)avail;
    return 0;
}

int posix_socket_setsockopt(int sock, int level, int name, const void *value, int length)
{
    if (setsockopt((SOCKET)sock, level, name, (const char *)value, length) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_getsockopt(int sock, int level, int name, void *value, int *length)
{
    if (getsockopt((SOCKET)sock, level, name, (char *)value, length) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_getsockname(int sock, void *address, int *address_length)
{
    if (getsockname((SOCKET)sock, (struct sockaddr *)address, address_length) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_getpeername(int sock, void *address, int *address_length)
{
    if (getpeername((SOCKET)sock, (struct sockaddr *)address, address_length) == SOCKET_ERROR)
        return ws_fail();
    return 0;
}

int posix_socket_select(int *read_list, int *read_count, int *write_list, int *write_count,
    int *error_list, int *error_count, posix_long timeout_seconds,
    posix_long timeout_microseconds, int infinite)
{
    fd_set rset, wset, eset;
    FD_ZERO(&rset);
    FD_ZERO(&wset);
    FD_ZERO(&eset);

    int rc = read_count ? *read_count : 0;
    int wc = write_count ? *write_count : 0;
    int ec = error_count ? *error_count : 0;
    for (int i = 0; i < rc && i < FD_SETSIZE; ++i) FD_SET((SOCKET)read_list[i], &rset);
    for (int i = 0; i < wc && i < FD_SETSIZE; ++i) FD_SET((SOCKET)write_list[i], &wset);
    for (int i = 0; i < ec && i < FD_SETSIZE; ++i) FD_SET((SOCKET)error_list[i], &eset);

    struct timeval tv;
    tv.tv_sec = timeout_seconds;
    tv.tv_usec = timeout_microseconds;

    int ready = select(0, rc ? &rset : NULL, wc ? &wset : NULL, ec ? &eset : NULL,
        infinite ? NULL : &tv);
    if (ready == SOCKET_ERROR)
        return ws_fail();

    if (read_count)
    {
        int out = 0;
        for (int i = 0; i < rc && i < FD_SETSIZE; ++i)
            if (FD_ISSET((SOCKET)read_list[i], &rset))
                read_list[out++] = read_list[i];
        *read_count = out;
    }
    if (write_count)
    {
        int out = 0;
        for (int i = 0; i < wc && i < FD_SETSIZE; ++i)
            if (FD_ISSET((SOCKET)write_list[i], &wset))
                write_list[out++] = write_list[i];
        *write_count = out;
    }
    if (error_count)
    {
        int out = 0;
        for (int i = 0; i < ec && i < FD_SETSIZE; ++i)
            if (FD_ISSET((SOCKET)error_list[i], &eset))
                error_list[out++] = error_list[i];
        *error_count = out;
    }
    return ready;
}

posix_ulong posix_local_ipv4_address(void)
{
    if (!g_net_present)
        return 0;
    XNADDR xnaddr;
    DWORD status = XNetGetTitleXnAddr(&xnaddr);
    if (status == XNET_GET_XNADDR_PENDING || status == XNET_GET_XNADDR_NONE)
        return 0;
    return (posix_ulong)xnaddr.ina.s_addr;
}

int posix_network_link_up(void)
{
    return (g_net_present && (XNetGetEthernetLinkStatus() & XNET_ETHERNET_LINK_ACTIVE)) ? 1 : 0;
}

void posix_random_bytes(void *buffer, posix_ulong size)
{
    if (!buffer || !size)
        return;
    if (g_net_present && XNetRandom((BYTE *)buffer, (UINT)size) == 0)
        return;
    unsigned char *dst = (unsigned char *)buffer;
    for (posix_ulong i = 0; i < size; ++i)
        dst[i] = (unsigned char)(nx_random() & 0xFFUL);
}

posix_ulong posix_resolve_ipv4(const char *host)
{
    if (!host || !host[0])
        return 0;
    unsigned long addr = inet_addr(host);
    if (addr != INADDR_NONE)
        return (posix_ulong)addr;
    if (!g_net_present)
        return 0;

    WSAEVENT ev = WSACreateEvent();
    XNDNS *dns = NULL;
    INT err = XNetDnsLookup(host, ev, &dns);
    if (err != 0 || !dns)
    {
        if (ev != WSA_INVALID_EVENT)
            WSACloseEvent(ev);
        return 0;
    }
    if (ev != WSA_INVALID_EVENT)
        WaitForSingleObject(ev, 5000);
    posix_ulong result = 0;
    if (dns->iStatus == 0 && dns->cina > 0)
        result = (posix_ulong)dns->aina[0].s_addr;
    XNetDnsRelease(dns);
    if (ev != WSA_INVALID_EVENT)
        WSACloseEvent(ev);
    return result;
}

/* ---- System Link host side (lan_host.h) ---- */
static HANDLE g_lan_thread = NULL;

int lan_host_startup(void)
{
    if (!rx_net_ensure_started())
        return -1;
    /* DHCP still asking: the console's address in its XNADDR would be 127.0.0.1 for good, so wait a little for one */
    XNADDR xnaddr;
    for (int i = 0; i < 100 && posix_network_link_up() && XNetGetTitleXnAddr(&xnaddr) == XNET_GET_XNADDR_PENDING; ++i)
        Sleep(50);
    return 0;
}

/* The datagram the System Link thread waits for. Not select(): while one thread waits in it, XNet refuses every other
   thread's sendto on the socket (WSAEINPROGRESS), and the game's own threads send. */
static struct
{
    WSAOVERLAPPED overlapped;
    int waiting, arrived;
    DWORD size, flags;     /* (XNet writes both: neither may be NULL) */
    struct sockaddr_in from;
    int from_size;
    char data[1536];
} lan_in;

int lan_host_open(unsigned short port, lan_host_socket *socket_out)
{
    *socket_out = LAN_HOST_NO_SOCKET;
    /* XNet keeps UDP 3074 for its own secured traffic: what arrives there never reaches a socket. The next port is as
       good, every console and PC sends its broadcasts to all of the slots' ports. */
    if (port == 3074)
        return LAN_HOST_IN_USE;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return LAN_HOST_FAILED;
    BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof(on));
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(s, (const struct sockaddr *)&addr, sizeof(addr)) == SOCKET_ERROR)
    {
        int err = WSAGetLastError();
        closesocket(s);
        return err == WSAEADDRINUSE ? LAN_HOST_IN_USE : LAN_HOST_FAILED;
    }
    *socket_out = (lan_host_socket)s;
    return LAN_HOST_OK;
}

void lan_host_close(lan_host_socket sock)
{
    if (sock == LAN_HOST_NO_SOCKET)
        return;
    closesocket((SOCKET)sock);
    if (lan_in.waiting)      /* (given up with the socket) */
        WaitForSingleObject(lan_in.overlapped.hEvent, 1000);
    lan_in.waiting = lan_in.arrived = 0;
}

int lan_host_send(lan_host_socket sock, const void *data, unsigned int size,
    unsigned int address, unsigned short port)
{
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    dst.sin_addr.s_addr = htonl(address);
    int sent = sendto((SOCKET)sock, (const char *)data, (int)size, 0,
        (const struct sockaddr *)&dst, sizeof(dst));
    if (sent >= 0)
        return LAN_HOST_OK;
    int err = WSAGetLastError();
    if (err == WSAEWOULDBLOCK || err == WSAENOBUFS) return LAN_HOST_WOULD_BLOCK;
    if (err == WSAENETUNREACH || err == WSAEHOSTUNREACH || err == WSAEADDRNOTAVAIL) return LAN_HOST_UNREACHABLE;
    return LAN_HOST_FAILED;
}

int lan_host_wait_readable(lan_host_socket sock, unsigned int timeout_ms)
{
    if (!lan_in.waiting && !lan_in.arrived)
    {
        if (!lan_in.overlapped.hEvent && !(lan_in.overlapped.hEvent = CreateEvent(NULL, TRUE, FALSE, NULL)))
            return LAN_HOST_FAILED;
        ResetEvent(lan_in.overlapped.hEvent);
        WSABUF buffer = { sizeof(lan_in.data), lan_in.data };
        lan_in.flags = 0;
        lan_in.from_size = sizeof(lan_in.from);
        if (WSARecvFrom((SOCKET)sock, &buffer, 1, &lan_in.size, &lan_in.flags, (struct sockaddr *)&lan_in.from,
                &lan_in.from_size, &lan_in.overlapped, NULL) == SOCKET_ERROR && WSAGetLastError() != WSA_IO_PENDING)
            return LAN_HOST_FAILED;
        lan_in.waiting = 1;
    }
    if (lan_in.waiting)
    {
        /* (LAN_HOST_FOREVER is INFINITE) */
        if (WaitForSingleObject(lan_in.overlapped.hEvent, timeout_ms) != WAIT_OBJECT_0)
            return 0;
        lan_in.waiting = 0;
        lan_in.arrived = 1;
    }
    return 1;
}

int lan_host_receive(lan_host_socket sock, void *buffer, unsigned int size,
    unsigned int *address, unsigned short *port)
{
    struct sockaddr_in src;
    int srclen = sizeof(src);
    int n;
    if (lan_in.arrived)
    {
        DWORD got = 0, flags = 0;
        lan_in.arrived = 0;
        if (!WSAGetOverlappedResult((SOCKET)sock, &lan_in.overlapped, &got, FALSE, &flags))
            return LAN_HOST_FAILED;
        n = (int)(got < size ? got : size);
        memcpy(buffer, lan_in.data, n);
        src = lan_in.from;
    }
    else
        n = recvfrom((SOCKET)sock, (char *)buffer, (int)size, 0, (struct sockaddr *)&src, &srclen);
    if (n < 0)
    {
        int err = WSAGetLastError();
        if (err != WSAEMSGSIZE) /* (Winsock's word for a datagram cut to size) */
            return err == WSAEWOULDBLOCK ? LAN_HOST_WOULD_BLOCK : LAN_HOST_FAILED;
        n = (int)size;
    }
    if (address) *address = ntohl(src.sin_addr.s_addr);
    if (port)    *port = ntohs(src.sin_port);
    return n;
}

int lan_host_interfaces(lan_host_interface *interfaces, int capacity)
{
    if (!interfaces || capacity <= 0)
        return 0;
    unsigned long ip = ntohl(posix_local_ipv4_address());
    if (!ip)
        return 0;
    interfaces[0].address = ip;
    interfaces[0].netmask = 0xFFFFFF00U;
    interfaces[0].broadcast = (ip & 0xFFFFFF00U) | 0x000000FFU;
    return 1;
}

unsigned long long lan_host_microseconds(void) { return nx_microseconds(); }
const char *lan_host_getenv(const char *name) { return port_xbox_getenv(name); }
void lan_host_log(const char *text)
{
    char line[640];
    snprintf(line, sizeof(line), "port: %s\n", text ? text : "");
    nx_log_quiet(line);
}
void *lan_host_pages_alloc(unsigned int size) { return nx_cpu_alloc(size); }
void lan_host_pages_free(void *pages, unsigned int size) { (void)size; nx_cpu_free(pages); }
void lan_host_lock(void) { nx_monitor_enter(0); }
void lan_host_unlock(void) { nx_monitor_leave(0); }
void lan_host_wait(unsigned int timeout_ms) { nx_monitor_wait(0, timeout_ms); }
void lan_host_wake_all(void) { nx_monitor_wake_all(0); }

int lan_host_thread_start(void (*entry)(void *), void *argument)
{
    g_lan_thread = nx_online_thread(entry, argument, 65536);
    if (!g_lan_thread)
        return -1;
    /* above the game's threads: a busy frame does not hold up the answers to QoS probes and joins */
    SetThreadPriority(g_lan_thread, THREAD_PRIORITY_ABOVE_NORMAL);
    return 0;
}

void lan_host_thread_join(void)
{
    if (g_lan_thread)
    {
        WaitForSingleObject(g_lan_thread, INFINITE);
        CloseHandle(g_lan_thread);
        g_lan_thread = NULL;
    }
}

/* ---- Xbox Live host side (live_host.h) ---- */
static volatile unsigned long g_live_raises = 0;

void nx_live_blank(void) {}
unsigned long nx_live_raises(void) { return g_live_raises; }
void nx_live_probe_start(void) {}

int live_host_startup(void) { return g_net_present ? 0 : -1; }

int live_host_resolve(const char *host, unsigned int *ipv4_out)
{
    posix_ulong addr = posix_resolve_ipv4(host);
    if (!addr)
        return -1;
    *ipv4_out = ntohl(addr);
    return 0;
}

int live_host_tcp_set_nonblocking(live_host_socket sock, int nonblocking)
{
    u_long mode = nonblocking ? 1UL : 0UL;
    return ioctlsocket((SOCKET)sock, FIONBIO, &mode) == 0 ? LIVE_HOST_OK : LIVE_HOST_FAILED;
}

int live_host_tcp_open(int nonblocking, live_host_socket *sock_out)
{
    *sock_out = LIVE_HOST_NO_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return LIVE_HOST_FAILED;
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
    if (nonblocking && live_host_tcp_set_nonblocking((live_host_socket)s, 1) != LIVE_HOST_OK)
    {
        closesocket(s);
        return LIVE_HOST_FAILED;
    }
    *sock_out = (live_host_socket)s;
    return LIVE_HOST_OK;
}

int live_host_tcp_connect(live_host_socket sock, unsigned int ipv4, unsigned short port)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(ipv4);
    if (connect((SOCKET)sock, (const struct sockaddr *)&addr, sizeof(addr)) == 0)
        return LIVE_HOST_OK;
    int err = WSAGetLastError();
    if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS || err == WSAEALREADY)
        return LIVE_HOST_IN_PROGRESS;
    return LIVE_HOST_FAILED;
}

int live_host_tcp_send(live_host_socket sock, const void *data, int size)
{
    int n = send((SOCKET)sock, (const char *)data, size, 0);
    if (n >= 0) return n;
    return WSAGetLastError() == WSAEWOULDBLOCK ? LIVE_HOST_WOULD_BLOCK : LIVE_HOST_FAILED;
}

int live_host_tcp_recv(live_host_socket sock, void *buffer, int size)
{
    int n = recv((SOCKET)sock, (char *)buffer, size, 0);
    if (n >= 0) return n;
    return WSAGetLastError() == WSAEWOULDBLOCK ? LIVE_HOST_WOULD_BLOCK : LIVE_HOST_FAILED;
}

/* LIVE_HOST_OK however many of the three are ready: live.c takes anything else as a failed socket */
int live_host_tcp_poll(live_host_socket sock, int *readable, int *writable, int *error)
{
    fd_set r, w, e;
    FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&e);
    if (readable) FD_SET((SOCKET)sock, &r);
    if (writable) FD_SET((SOCKET)sock, &w);
    FD_SET((SOCKET)sock, &e);
    struct timeval tv = { 0, 0 };
    int ready = select(0, readable ? &r : NULL, writable ? &w : NULL, &e, &tv);
    if (ready < 0) return LIVE_HOST_FAILED;
    int failed = FD_ISSET((SOCKET)sock, &e) != 0;
    if (readable) *readable = failed || FD_ISSET((SOCKET)sock, &r) != 0;
    if (writable) *writable = FD_ISSET((SOCKET)sock, &w) != 0;
    if (error)    *error = failed;
    return LIVE_HOST_OK;
}

int live_host_tcp_wait_connect(live_host_socket sock, unsigned int timeout_ms)
{
    fd_set w, e;
    FD_ZERO(&w); FD_ZERO(&e);
    FD_SET((SOCKET)sock, &w);
    FD_SET((SOCKET)sock, &e);
    struct timeval tv;
    tv.tv_sec = (long)(timeout_ms / 1000);
    tv.tv_usec = (long)(timeout_ms % 1000) * 1000;
    int r = select(0, NULL, &w, &e, timeout_ms == LIVE_HOST_FOREVER ? NULL : &tv);
    if (r <= 0) return r == 0 ? LIVE_HOST_WOULD_BLOCK : LIVE_HOST_FAILED;
    if (FD_ISSET((SOCKET)sock, &e)) return LIVE_HOST_FAILED;
    return LIVE_HOST_OK;
}

int live_host_tcp_wait_readable(live_host_socket sock, unsigned int timeout_ms)
{
    fd_set r, e;
    FD_ZERO(&r); FD_ZERO(&e);
    FD_SET((SOCKET)sock, &r);
    FD_SET((SOCKET)sock, &e);
    struct timeval tv;
    tv.tv_sec = (long)(timeout_ms / 1000);
    tv.tv_usec = (long)(timeout_ms % 1000) * 1000;
    int ready = select(0, &r, NULL, &e, timeout_ms == LIVE_HOST_FOREVER ? NULL : &tv);
    if (ready < 0) return LIVE_HOST_FAILED;
    return ready > 0 ? 1 : 0;
}

int live_host_tcp_pending(live_host_socket sock, unsigned int *bytes_out)
{
    u_long avail = 0;
    if (ioctlsocket((SOCKET)sock, FIONREAD, &avail) != 0)
        return LIVE_HOST_FAILED;
    if (bytes_out) *bytes_out = (unsigned int)avail;
    return LIVE_HOST_OK;
}

int live_host_tcp_shutdown(live_host_socket sock, int how)
{
    return shutdown((SOCKET)sock, how) == 0 ? LIVE_HOST_OK : LIVE_HOST_FAILED;
}

void live_host_tcp_close(live_host_socket sock)
{
    if (sock != LIVE_HOST_NO_SOCKET)
        closesocket((SOCKET)sock);
}

void live_host_lock(void) { nx_monitor_enter(1); }
void live_host_unlock(void) { nx_monitor_leave(1); }
void live_host_wait(unsigned int timeout_ms) { nx_monitor_wait(1, timeout_ms); }
void live_host_wake_all(void) { nx_monitor_wake_all(1); }
int live_host_thread_start(void (*entry)(void *), void *arg)
{
    void *thread = nx_online_thread(entry, arg, 65536);
    if (!thread)
        return -1;
    CloseHandle(thread); /* detached: nobody joins it */
    return 0;
}
unsigned long live_host_thread_id(void) { return GetCurrentThreadId() ? GetCurrentThreadId() : 1UL; }
void live_host_sleep_ms(unsigned int ms) { Sleep(ms); }

/* ---- The account files (nx_live.c's, lost in the move to the RXDK). live.c names them under HALO3_DATA ("T:" on
the console, so "T:/live_account.<profile>.<hash>.json") */

/* The console's file system (FATX) takes names of at most 42 characters, and
live.c names a profile's account "live_account.<profile>.<16 hex digits>.json"
(up to 55): a longer name is kept as "live_<16 hex digits of its FNV-1a
hash>.json", the same name every time. */
#define FATX_NAME_LIMIT 42

static int native_path(const char *path, char *out, unsigned long size)
{
	unsigned long length = strlen(path), i, name_start = 0;

	if (length == 0 || length + 5 > size)
		return 0;
	for (i = 0; i <= length; i++)
	{
		out[i] = path[i] == '/' ? '\\' : path[i];
		if (out[i] == '\\')
			name_start = i + 1;
	}
	if (length - name_start > FATX_NAME_LIMIT)
	{
		unsigned long long hash = 0xcbf29ce484222325ULL;

		for (i = name_start; i < length; i++)
			hash = (hash ^ (unsigned char)out[i]) * 0x100000001b3ULL;
		snprintf(out + name_start, size - name_start, "live_%08lx%08lx.json", (unsigned long)(hash >> 32),
			(unsigned long)hash);
	}
	return 1;
}

int live_host_read_file(const char *path, char *buffer, unsigned int capacity)
{
	char name[MAX_PATH];
	HANDLE file;
	DWORD got = 0;
	unsigned int total = 0;

	if (capacity == 0 || !native_path(path, name, sizeof(name)))
		return -1;
	file = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return -1;
	while (total + 1 < capacity && ReadFile(file, buffer + total, capacity - 1 - total, &got, NULL) && got > 0)
		total += got;
	buffer[total] = 0;
	CloseHandle(file);
	return (int)total;
}

/* <path>.tmp written and flushed, then moved over the file: a reset leaves
the old account or the new one */
int live_host_write_file(const char *path, const char *data, unsigned int size)
{
	char name[MAX_PATH], temporary[MAX_PATH];
	HANDLE file;
	DWORD wrote = 0;
	int ok;

	if (!native_path(path, name, sizeof(name) - 4))
		return -1;
	/* the temporary name: "<name less json>tmp" (a name that fits the file system still fits), else <name>.tmp */
	snprintf(temporary, sizeof(temporary), "%s", name);
	if (strlen(temporary) > 5 && !strcmp(temporary + strlen(temporary) - 5, ".json"))
		strcpy(temporary + strlen(temporary) - 4, "tmp");
	else
		strcat(temporary, ".tmp");
	file = CreateFileA(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	ok = file != INVALID_HANDLE_VALUE;
	if (ok)
	{
		ok = WriteFile(file, data, size, &wrote, NULL) && wrote == size && nx_flush_file(file);
		CloseHandle(file);
	}
	if (ok)
	{
		DeleteFileA(name);
		ok = MoveFileA(temporary, name);
	}
	if (!ok)
	{
		char text[MAX_PATH + 80];

		snprintf(text, sizeof(text), "live: the account file %s cannot be written (error %lu)", name,
			(unsigned long)GetLastError());
		lan_host_log(text);
		DeleteFileA(temporary);
		return -1;
	}
	return (int)size;
}

/* LIVE UI: an account file the SlopBox Live screen forgets (nx_liveui.c) */
int live_host_delete_file(const char *path)
{
	char name[MAX_PATH];

	if (!native_path(path, name, sizeof(name)))
		return -1;
	return DeleteFileA(name) ? 0 : -1;
}

} /* extern "C" */
