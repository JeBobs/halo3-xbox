/*
NX_KERNEL.C

The nxdk side of the Xbox platform layer (nx.h): the kernel services and
nxdk's hardware library, behind plain C types. Compiled against nxdk's
headers, never the XDK declarations.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>
#include <hal/debug.h>
#include <hal/video.h>
#include <nxdk/mount.h>
#include <nxdk/net.h>
#include <winsockx.h>
#define lwip_socket socket
#define lwip_sendto sendto
#include "../rxdk/rx_remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"
#include "../../sdk/input/port_input.h"

/* Halo 3's title identifier (4D5307E6): where the console keeps its saves */
#define TITLE_ID_TEXT "4d5307e6"

/* ---------- the log over the network

Each console line also goes by UDP to the machine beside an emulated
console (QEMU's user network, whose addresses are 10.0.2.x, reaches the
host at 10.0.2.2), where a listener keeps the log (tools/xbox_log.py). A
real console on any other network broadcasts it instead, so the listener
keeps it on any computer of that network. */

#define LOG_HOST "10.0.2.2"
#define LOG_PORT 9999

/* -1: none. A socket here is a kernel address (0x8...), negative as an int: compare with -1, never with < 0 */
static int log_socket = -1;
static struct sockaddr_in log_address;
static struct sockaddr_in log_broadcast_address;
static struct sockaddr_in log_custom_address;
static int log_has_custom_host;

unsigned long posix_local_ipv4_address(void); /* nx_net.c, network byte order */

/* where the log goes now, or NULL before the console has an address */
static const struct sockaddr_in *log_destination(void)
{
	unsigned long address = ntohl(posix_local_ipv4_address());

	if (!address)
		return NULL;
	if (log_has_custom_host)
		return &log_custom_address;
	if ((address & 0xFFFFFF00UL) == 0x0A000200UL)
		return &log_address;
	return &log_broadcast_address;
}

/* every line also goes into a ring in contiguous memory, at any IRQL and
without a lock, for reading out of a stopped emulator (pmemsave at the
physical address the start-up log gives), draining to the HDD log file,
and sending over UDP */
#define LOG_RING_BYTES 65536
#define LOG_RING_HEADER 16

static char *log_ring;
static HANDLE log_file = INVALID_HANDLE_VALUE;
static char log_file_path[64];
static unsigned long log_file_written;
static volatile long log_file_busy;
static volatile int log_boot_mode = 1;
static int log_thread_started;

unsigned long port_xbox_flush_volume(const char *folder); /* xbox_storage.c */

static void log_ring_start(void)
{
	log_ring = MmAllocateContiguousMemoryEx(LOG_RING_BYTES, 0, 0x03FFFFFF, 4096, PAGE_READWRITE);
	if (!log_ring)
		return;
	memset(log_ring, 0, LOG_RING_BYTES);
	memcpy(log_ring, "NXLG", 4);
}

static void log_ring_append(const char *text)
{
	unsigned long used, position;

	if (!log_ring)
		return;
	used = *(unsigned long *)(log_ring + 4);
	position = used % (LOG_RING_BYTES - LOG_RING_HEADER);
	while (*text)
	{
		log_ring[LOG_RING_HEADER + position] = *text++;
		used++;
		if (++position == LOG_RING_BYTES - LOG_RING_HEADER)
			position = 0;
	}
	*(unsigned long *)(log_ring + 4) = used;
}

unsigned long nx_log_ring_physical(void)
{
	return log_ring ? (unsigned long)log_ring & 0x03FFFFFFUL : 0;
}

/* The network log goes out from a thread of its own, every 50 ms, from the
ring: a send in every print cost the printing thread (often the game's) the
network stack's lock, and deadlocked a thread that printed while it held
that lock (an nxdk assertion inside lwIP). Lines are sent whole where they
fit a datagram. */
static unsigned long log_sent;
/* debug.network_log off (nx_log_network): the ring keeps the lines (the
exit screen's), nothing is sent */
static volatile int log_network_off;

void nx_log_network(int on)
{
	log_network_off = !on;
}

static void log_send_pending(void)
{
	const unsigned long size = LOG_RING_BYTES - LOG_RING_HEADER;
	unsigned long used = *(volatile unsigned long *)(log_ring + 4);
	const struct sockaddr_in *destination = log_destination();

	if (log_network_off)
	{
		log_sent = used;
		return;
	}
	if (log_socket == -1)
		return;
	/* (the ring keeps the lines until there is an address to send from) */
	if (!destination)
		return;
	if (used - log_sent > size)
		log_sent = used - size; /* overwritten before it went */
	while (log_sent != used)
	{
		char chunk[1400];
		unsigned long count = 0, start = log_sent;

		while (log_sent != used && count < sizeof(chunk))
			chunk[count++] = log_ring[LOG_RING_HEADER + log_sent++ % size];
		if (count == sizeof(chunk) && log_sent != used)
		{
			/* full: end it at its last line, and start there next */
			unsigned long end = count;

			while (end > 0 && chunk[end - 1] != '\n')
				end--;
			if (end > 0)
			{
				count = end;
				log_sent = start + end;
			}
		}
		lwip_sendto(log_socket, chunk, count, 0, (const struct sockaddr *)destination, sizeof(*destination));
	}
}

static void log_make_prev_path(const char *path, char *prev, size_t prev_size)
{
	const char *dot = strrchr(path, '.');
	const char *sep = strrchr(path, '\\');

	if (dot && (!sep || dot > sep) && !strcmp(dot, ".log"))
	{
		size_t base_len = (size_t)(dot - path);

		if (base_len + 10 < prev_size)
		{
			memcpy(prev, path, base_len);
			strcpy(prev + base_len, ".prev.log");
			return;
		}
	}
	snprintf(prev, prev_size, "%s.prev", path);
}

/* 0: another thread is at it */
static int log_file_drain(int force_flush)
{
	const unsigned long size = LOG_RING_BYTES - LOG_RING_HEADER;
	unsigned long used;
	int wrote_any = 0;

	if (log_file == INVALID_HANDLE_VALUE || !log_ring || KeGetCurrentIrql() != PASSIVE_LEVEL)
		return 1;
	/* non-blocking try-lock: never recurse or deadlock on a contended print */
	if (__atomic_exchange_n(&log_file_busy, 1, __ATOMIC_ACQUIRE))
		return 0;
	used = *(volatile unsigned long *)(log_ring + 4);
	if (used - log_file_written > size)
		log_file_written = used - size;
	while (log_file_written != used)
	{
		char chunk[1024];
		unsigned long count = 0;
		DWORD written = 0;

		while (log_file_written != used && count < sizeof(chunk))
			chunk[count++] = log_ring[LOG_RING_HEADER + log_file_written++ % size];
		if (!WriteFile(log_file, chunk, count, &written, NULL))
			break;
		wrote_any = 1;
	}
	if (force_flush && wrote_any)
		nx_flush_file(log_file);
	__atomic_store_n(&log_file_busy, 0, __ATOMIC_RELEASE);
	return 1;
}

static void log_file_start(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_LOG_FILE");
	const char *candidates[4] = { NULL, NULL, NULL, NULL };
	int count = 0, index;

	if (log_file != INVALID_HANDLE_VALUE)
		return;
	if (setting && setting[0] == '0' && setting[1] == 0)
	{
		nx_print("halo3-xbox: [boot] file logging disabled (HALO3_XBOX_LOG_FILE=0)\n");
		return;
	}
	if (setting && setting[0] && strcmp(setting, "auto") != 0)
		candidates[count++] = setting;
	candidates[count++] = "D:\\halo3.log";
	candidates[count++] = "T:\\halo3.log";
	candidates[count++] = "Z:\\halo3.log";
	for (index = 0; index < count; index++)
	{
		const char *path = candidates[index];
		char prev[80];
		HANDLE handle;

		log_make_prev_path(path, prev, sizeof(prev));
		DeleteFileA(prev);
		MoveFileA(path, prev);
		handle = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (handle != INVALID_HANDLE_VALUE)
		{
			char text[128];

			log_file = handle;
			strncpy(log_file_path, path, sizeof(log_file_path) - 1);
			log_file_path[sizeof(log_file_path) - 1] = 0;
			log_file_written = 0;
			log_file_drain(1);
			snprintf(text, sizeof(text), "halo3-xbox: [boot] file log opened: %s\n", log_file_path);
			nx_print(text);
			return;
		}
	}
	nx_print("halo3-xbox: [boot] WARNING: could not open HDD log file on T: or Z:\n");
}

void nx_log_set_boot_mode(int boot)
{
	log_boot_mode = boot != 0;
	if (!log_boot_mode)
		log_file_drain(1);
}

void nx_log_flush(void)
{
	if (KeGetCurrentIrql() == PASSIVE_LEVEL)
	{
		log_file_drain(1);
		if (log_file_path[0])
			port_xbox_flush_volume(log_file_path);
		if (log_socket != -1)
			log_send_pending();
	}
}

void nx_log_breadcrumb(const char *stage)
{
	char text[192];

	if (!stage)
		return;
	snprintf(text, sizeof(text), "halo3-xbox: [boot] %s\n", stage);
	nx_print(text);
	if (KeGetCurrentIrql() == PASSIVE_LEVEL)
		nx_log_flush();
}

static unsigned long ring_text(char *text, unsigned long cap);

void nx_log_write_crash_dump(const char *summary)
{
	static const char *const paths[3] = { "D:\\crash_dump.txt", "T:\\crash_dump.txt", "Z:\\crash_dump.txt" };
	HANDLE file = INVALID_HANDLE_VALUE;
	const char *chosen = NULL;
	DWORD written = 0;
	int index;

	if (KeGetCurrentIrql() != PASSIVE_LEVEL)
		return;
	for (index = 0; index < 3; index++)
	{
		file = CreateFileA(paths[index], GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
		if (file != INVALID_HANDLE_VALUE)
		{
			chosen = paths[index];
			break;
		}
	}
	if (file == INVALID_HANDLE_VALUE)
		return;
	{
		static const char header[] = "=== HALO3-XBOX CRASH DUMP ===\n";

		WriteFile(file, header, sizeof(header) - 1, &written, NULL);
	}
	if (summary && summary[0])
	{
		WriteFile(file, summary, (DWORD)strlen(summary), &written, NULL);
		WriteFile(file, "\n", 1, &written, NULL);
	}
	if (log_ring)
	{
		const unsigned long ring_size = LOG_RING_BYTES - LOG_RING_HEADER;
		unsigned long used = *(volatile unsigned long *)(log_ring + 4);
		unsigned long avail = used > ring_size ? ring_size : used;
		unsigned long tail = avail > 16384UL ? 16384UL : avail;
		unsigned long pos = used - tail;
		char chunk[512];

		if (tail > 0)
		{
			static const char tail_hdr[] = "\n--- LOG TAIL ---\n";

			WriteFile(file, tail_hdr, sizeof(tail_hdr) - 1, &written, NULL);
			while (tail > 0)
			{
				unsigned long n = tail > sizeof(chunk) ? (unsigned long)sizeof(chunk) : tail;
				unsigned long i;

				for (i = 0; i < n; i++)
					chunk[i] = log_ring[LOG_RING_HEADER + (pos + i) % ring_size];
				WriteFile(file, chunk, (DWORD)n, &written, NULL);
				pos += n;
				tail -= n;
			}
		}
	}
	nx_flush_file(file);
	CloseHandle(file);
	if (chosen)
		port_xbox_flush_volume(chosen);
}

static unsigned long __stdcall log_thread(void *parameter)
{
	unsigned long ticks = 0;

	(void)parameter;
	for (;;)
	{
		Sleep(50);
		log_file_drain((++ticks % 20) == 0);
		if (log_socket != -1)
			log_send_pending();
		rx_remote_poll();
	}
	return 0;
}

static void log_thread_ensure(void)
{
	HANDLE thread;

	if (log_thread_started || !log_ring)
		return;
	log_thread_started = 1;
	/* above the game, so a busy game thread does not hold the log back */
	thread = nx_create_thread(16 * 1024, log_thread, NULL, 0, NULL);
	if (thread)
		SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
}

static void log_start(void)
{
	const char *net_setting = port_xbox_getenv("HALO3_XBOX_NETWORK");
	const char *host_setting = port_xbox_getenv("HALO3_XBOX_LOG_HOST");
	const char *port_setting = port_xbox_getenv("HALO3_XBOX_LOG_PORT");
	unsigned long port = LOG_PORT;
	int network;

	if (!log_ring)
		log_ring_start();
	log_thread_ensure();
	if (port_setting && port_setting[0])
	{
		unsigned long parsed = strtoul(port_setting, NULL, 10);

		if (parsed > 0 && parsed <= 65535UL)
			port = parsed;
	}
	if (net_setting && net_setting[0] == '0' && net_setting[1] == 0)
	{
		nx_print("halo3-xbox: [boot] network disabled (HALO3_XBOX_NETWORK=0); logging to HDD file only\n");
		return;
	}
	nx_log_breadcrumb("network init (nxNetInit) begin");
	/* -1: no network at all; -2: DHCP has not answered yet, but the
	interface is up and DHCP (and AutoIP after it) carries on, and the ring
	holds the lines until there is an address to send from */
	network = nxNetInit(NULL);
	{
		char text[96];

		snprintf(text, sizeof(text), "halo3-xbox: [boot] network init (nxNetInit) returned %d\n", network);
		nx_print(text);
	}
	if (network == -1)
	{
		nx_print("halo3-xbox: no network; the log stays on the screen and in HDD file\n");
		return;
	}
	if (network != 0)
		nx_print("halo3-xbox: no DHCP address yet; the log goes out once the console has one (DHCP or link-local)\n");
	log_socket = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (log_socket == -1)
		return;
	{
		BOOL broadcast = TRUE;

		setsockopt(log_socket, SOL_SOCKET, SO_BROADCAST, (const char *)&broadcast, sizeof(broadcast));
	}
	memset(&log_address, 0, sizeof(log_address));
	log_address.sin_family = AF_INET;
	log_address.sin_port = htons((unsigned short)port);
	log_address.sin_addr.s_addr = inet_addr(LOG_HOST);
	log_broadcast_address = log_address;
	log_broadcast_address.sin_addr.s_addr = htonl(0xFFFFFFFFUL);
	log_has_custom_host = 0;
	if (host_setting && host_setting[0])
	{
		unsigned long custom = inet_addr(host_setting);

		if (custom != INADDR_NONE)
		{
			log_custom_address = log_address;
			log_custom_address.sin_addr.s_addr = custom;
			log_has_custom_host = 1;
		}
	}
	{
		char text[160];

		if (log_has_custom_host)
			snprintf(text, sizeof(text), "halo3-xbox: logging UDP to %s:%lu\n", host_setting, port);
		else
			snprintf(text, sizeof(text), "halo3-xbox: logging UDP to " LOG_HOST ":%lu (in xemu), or by broadcast to port %lu\n",
				port, port);
		nx_print(text);
	}
	{
		char text[80];

		snprintf(text, sizeof(text), "halo3-xbox: log ring at physical %08lx\n", nx_log_ring_physical());
		nx_print(text);
		snprintf(text, sizeof(text), "halo3-xbox: main thread %p stack %p..%p\n", (void *)KeGetCurrentThread(),
			KeGetCurrentThread()->StackLimit, KeGetCurrentThread()->StackBase);
		nx_print(text);
	}
	{
		const char *remote_setting = port_xbox_getenv("HALO3_XBOX_REMOTE");

		if (!remote_setting || remote_setting[0] != '0')
			rx_remote_init();
	}
}

/* ---------- start-up */

static int started = 0;

static void screen_print(const char *text);
static void print_exit_summary(void);
static void report_free_space(char letter);

/* nxdk reboots the console when the game exits (a failed start-up, or the
game's own exit): what went wrong stays on the screen a while first. A
failed start-up ends in a second assertion (halt_and_catch_fire draws with a
device that is not there) and pages of stack walks, so the screen is
cleared for the first errors of the run and its last lines */
static void exit_notice(void)
{
	nx_gpu_show_console();
	debugClearScreen();
	nx_watchdog_quiet();
	screen_print("halo3-xbox: the game has exited; the console returns to the launcher in 30 seconds\n");
	{
		/* what most start-ups that end here ended on: a file the game could not make */
		char text[300];

		if (platform_last_failed_file()[0])
		{
			snprintf(text, sizeof(text), "halo3-xbox: last file not opened for writing: %s\n", platform_last_failed_file());
			screen_print(text);
		}
		if (xbox_storage_note()[0])
		{
			snprintf(text, sizeof(text), "halo3-xbox: %s\n", xbox_storage_note());
			screen_print(text);
		}
		report_free_space('E');
		report_free_space('Z');
	}
	print_exit_summary();
	nx_report_memory("at exit");
	/* flush the ring to T:\halo3.log (or Z:\halo3.log) before waiting */
	nx_log_flush();
	fflush(NULL);
	Sleep(30000);
	/* (what the C library does after its last handler left the console dark and off the network, seen 2026-12-29) */
	nx_exit_to_launcher();
}

static void mount(char letter, const char *path)
{
	if (!nxIsDriveMounted(letter) && !nxMountDrive(letter, path))
		debugPrint("halo3-xbox: cannot mount %c: as %s\n", letter, path);
}


/* writes a pattern to a file, reads it back through a fresh handle and
compares: the saves and the cache go through these calls */
static void file_self_test(const char *path)
{
	static unsigned char pattern[4096], readback[4096];
	HANDLE file;
	DWORD done = 0;
	unsigned long i;
	char text[128];
	const char *verdict = "ok";

	for (i = 0; i < sizeof(pattern); i++)
		pattern[i] = (unsigned char)(i * 7 + (i >> 8));
	file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		verdict = "cannot create";
	else
	{
		if (!WriteFile(file, pattern, sizeof(pattern), &done, NULL) || done != sizeof(pattern))
			verdict = "write failed";
		CloseHandle(file);
		file = CreateFileA(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (file == INVALID_HANDLE_VALUE)
			verdict = "cannot reopen";
		else
		{
			memset(readback, 0, sizeof(readback));
			if (!ReadFile(file, readback, sizeof(readback), &done, NULL) || done != sizeof(readback))
				verdict = "read failed";
			else if (memcmp(pattern, readback, sizeof(pattern)) != 0)
			{
				for (i = 0; i < sizeof(pattern) && pattern[i] == readback[i]; i++)
					;
				snprintf(text, sizeof(text), "halo3-xbox: file self-test %s: MISMATCH from byte %lu (%02x, read %02x)\n",
					path, i, pattern[i], readback[i]);
				nx_print(text);
				verdict = NULL;
			}
			CloseHandle(file);
		}
		DeleteFileA(path);
	}
	if (verdict)
	{
		snprintf(text, sizeof(text), "halo3-xbox: file self-test %s: %s (%lu bytes)\n", path, verdict, (unsigned long)done);
		nx_print(text);
	}
}

/* where the XBE was started from (the disc drive, or a folder of the hard
disk) and the free space of the partitions the game writes: the map cache
(above) and the saves and logs on Z: */
static void report_start_place(void)
{
	char text[160];

	snprintf(text, sizeof(text), "halo3-xbox: started from %.*s\n", (int)XeImageFileName->Length,
		XeImageFileName->Buffer ? XeImageFileName->Buffer : "");
	nx_print(text);
}

static void report_free_space(char letter)
{
	char root[4] = { letter, ':', '\\', 0 };
	ULARGE_INTEGER available, total, free;
	char text[128];

	if (GetDiskFreeSpaceExA(root, &available, &total, &free))
		snprintf(text, sizeof(text), "halo3-xbox: %c: has %lu MB free of %lu MB\n", letter,
			(unsigned long)(free.QuadPart >> 20), (unsigned long)(total.QuadPart >> 20));
	else
		snprintf(text, sizeof(text), "halo3-xbox: %c: free space unknown (%lu)\n", letter, (unsigned long)GetLastError());
	nx_print(text);
}

static void pending_lock_initialize(void);
void port_config_init(void);
static void reserve_pool(void);
static void report_pool(void);

/* ---------- progress marks

A row of squares along the bottom of the screen, one more for each step of
the start-up that has finished (NX_MARK_* in nx.h; every fifth is yellow,
to count by). They are written straight into the frame buffer, with none of
the text code (the C library's formatter, nxdk's debug console, the
kernel's debug print) between a step and its mark: a start-up that stops
without a line of text still shows how far it came. Before the first video
mode of our own they go on the kernel's start-up screen (640x480, 32 bits).
The text stays above them (debugLayout), and clears the whole screen now and
then, so every line printed redraws them. */

#define MARK_SIZE 20
#define MARK_PITCH 28
#define MARK_MARGIN 24
#define TEXT_MARGIN 16
#define TEXT_MARGIN_MARKS (MARK_MARGIN + MARK_SIZE + 8)     /* the text's, over the squares */

static int mark_count;

static void marks_draw(void)
{
	VIDEO_MODE mode;
	unsigned char *screen;
	int width, height, mark, x, y;

	if (!mark_count)
		return;
	mode = XVideoGetMode();
	screen = XVideoGetFB();
	width = mode.width;
	height = mode.height;
	/* only a frame buffer of our own, whose size is known: a mark written to
	the kernel's start-up screen (its saved data address, a size and format
	assumed) stopped the third test disc before the video mode */
	if (!screen || !width || !height || mode.bpp != 32)
		return;
	for (mark = 0; mark < mark_count; mark++)
	{
		const unsigned long colour = mark % 5 == 4 ? 0x00FFFF00UL : 0x0000FF00UL;
		const int left = MARK_MARGIN + mark * MARK_PITCH, top = height - MARK_MARGIN - MARK_SIZE;

		if (left + MARK_SIZE > width)
			break;
		for (y = 0; y < MARK_SIZE; y++)
		{
			volatile unsigned long *row = (volatile unsigned long *)(screen + ((top + y) * width + left) * 4);

			for (x = 0; x < MARK_SIZE; x++)
				row[x] = colour;
		}
	}
	__asm__ __volatile__("sfence");
}

void nx_mark(int count)
{
	if (count > mark_count)
		mark_count = count;
	marks_draw();
}

/* A fault's report in squares, for when the text path is what is broken:
under a red bar, each value as a row of 32 squares, the top bit on the left,
in groups of four (one hexadecimal digit a group), white for 1 and grey for
0. Slot 0 is the first fault, slot 1 a fault inside its report, slot 2 an
assertion of nxdk's. It sets the plain video mode itself if none is set
yet. */
#define FAULT_SQUARE 10
#define FAULT_PITCH 13
#define FAULT_GROUP_GAP 7
#define FAULT_ROW_PITCH 16

void nx_mark_fault(int slot, const unsigned long *values, int count)
{
	VIDEO_MODE mode = XVideoGetMode();
	unsigned char *screen = XVideoGetFB();
	int row, bit, x, y;

	if (!screen || !mode.width || !mode.height || mode.bpp != 32)
	{
		if (!XVideoSetMode(640, 480, 32, REFRESH_DEFAULT))
			return;
		mode = XVideoGetMode();
		screen = XVideoGetFB();
		if (!screen || mode.bpp != 32)
			return;
	}
	{
		const int top = 100 + slot * 110, left = MARK_MARGIN;

		if (top + 12 + count * FAULT_ROW_PITCH > mode.height || left + 32 * FAULT_PITCH + 8 * FAULT_GROUP_GAP > mode.width)
			return;
		for (y = 0; y < 6; y++)
		{
			volatile unsigned long *line = (volatile unsigned long *)(screen + ((top + y) * mode.width + left) * 4);

			for (x = 0; x < 32 * FAULT_PITCH + 7 * FAULT_GROUP_GAP; x++)
				line[x] = 0x00FF0000UL;
		}
		for (row = 0; row < count; row++)
		{
			for (bit = 0; bit < 32; bit++)
			{
				const unsigned long colour = (values[row] >> (31 - bit)) & 1 ? 0x00FFFFFFUL : 0x00505050UL;
				const int square_left = left + bit * FAULT_PITCH + (bit / 4) * FAULT_GROUP_GAP;
				const int square_top = top + 12 + row * FAULT_ROW_PITCH;

				for (y = 0; y < FAULT_SQUARE; y++)
				{
					volatile unsigned long *line = (volatile unsigned long *)(screen +
						((square_top + y) * mode.width + square_left) * 4);

					for (x = 0; x < FAULT_SQUARE; x++)
						line[x] = colour;
				}
			}
		}
	}
	__asm__ __volatile__("sfence");
}

/* The screen and the log's ring before anything else: a line printed before
the video mode is set goes to a frame buffer that is not there (a fault no
handler reports, and the boot logo stays up). nx_crash.c calls this first
of all, from the start-up that runs before the game's static constructors. */
static int screen_started = 0;

void nx_startup_screen(void)
{
	if (screen_started)
		return;
	screen_started = 1;
	XVideoSetMode(640, 480, 32, REFRESH_DEFAULT);
	nx_mark(NX_MARK_VIDEO_MODE);
	/* the dashboard's mode (widescreen: 720 columns) now, before the game
	asks how wide its screen is */
	nx_video_configure();
	nx_mark(NX_MARK_VIDEO_CONFIGURED);
	debugLayout(TEXT_MARGIN_MARKS, NULL);
	debugClearScreen();
	nx_mark(NX_MARK_SCREEN_CLEARED);
	log_ring_start();
	nx_mark(NX_MARK_LOG_RING);
	nx_print("halo3-xbox: starting (built " __DATE__ " " __TIME__ ")\n");
	nx_mark(NX_MARK_FIRST_LINE);
}

void nx_startup(void)
{
	if (started)
		return;
	started = 1;
	nx_startup_screen();
	/* 720p, if asked for: before the pool, which leaves its picture the room */
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_720P");

		if (setting && setting[0] == '1')
		{
			char line[200];

			nx_video_upgrade_hd(1);
			snprintf(line, sizeof(line), "halo3-xbox: HALO3_XBOX_720P=1: %s\n", nx_video_notice());
			nx_print(line);
		}
	}
	/* (the I/O lock before any thread can race to make it) */
	pending_lock_initialize();
	/* the game's pool before anything else takes memory (only the frame
	buffer and the log's ring are older) */
	nx_print("halo3-xbox: reserving the game's pool\n");
	reserve_pool();
	report_pool();
	nx_mark(NX_MARK_POOL);
	nx_print("halo3-xbox: mounting the drives\n");
	/* the console's drives, as the XAPI mounts them for a title: the
	saves (U:) and title data (T:) under its identifier on the data
	partition, the utility partition as Z:. The game's own drives
	(game:, cache:, ...) are upstream's storage layer over these
	(port/xbox/src/xbox_storage.c) */
	mount('E', "\\Device\\Harddisk0\\Partition1");
	CreateDirectoryA("E:\\UDATA", NULL);
	CreateDirectoryA("E:\\UDATA\\" TITLE_ID_TEXT, NULL);
	CreateDirectoryA("E:\\TDATA", NULL);
	CreateDirectoryA("E:\\TDATA\\" TITLE_ID_TEXT, NULL);
	mount('U', "\\Device\\Harddisk0\\Partition1\\UDATA\\" TITLE_ID_TEXT);
	mount('T', "\\Device\\Harddisk0\\Partition1\\TDATA\\" TITLE_ID_TEXT);
	mount('Z', "\\Device\\Harddisk0\\Partition3");
	/* (a second cache partition, for the game's data when neither E: nor Z: can take it: xbox_storage.c) */
	mount('Y', "\\Device\\Harddisk0\\Partition4");
	nx_mark(NX_MARK_DRIVES);
	/* open the flushed HDD log right after mounting drives so every subsequent
	step (settings, data-root probing, network init) is persisted before it runs */
	log_file_start();
	nx_log_breadcrumb("reading settings (port_config_init)");
	port_config_init();
	/* (before the network, the sound and the game's own graphics run) */
	nx_clock_start();
	nx_log_breadcrumb("starting network and UDP log");
	log_start();
	nx_mark(NX_MARK_LOG);
	{
		const char *fst = port_xbox_getenv("HALO3_XBOX_FILE_SELFTEST");

		if (fst && fst[0] == '1')
		{
			nx_log_breadcrumb("file self-tests (HALO3_XBOX_FILE_SELFTEST=1)");
			file_self_test("U:\\selftest.bin");
			file_self_test("Z:\\selftest.bin");
		}
		else
		{
			nx_print("halo3-xbox: [boot] file self-tests skipped (HALO3_XBOX_FILE_SELFTEST=0)\n");
		}
	}
	{
		/* (the folder was chosen before the network log started: once more where that log has it) */
		char text[220];

		snprintf(text, sizeof(text), "halo3-xbox: %s\n", xbox_storage_note()[0] ? xbox_storage_note() : "the game's data folder is not chosen yet");
		nx_print(text);
	}
	report_start_place();
	report_free_space('E');
	report_free_space('Z');
	nx_report_memory("at start-up");
	nx_mark(NX_MARK_SELF_TESTS);
	atexit(exit_notice);
	nx_mark(NX_MARK_STARTED);
}

/* (nx_startup runs from nx_crash.c's start-up, the first of the static
constructors nxdk runs from its start-up thread, after its own pre-initializers,
which mount D:, the disc or the folder the XBE runs from) */

/* a line for the log alone (the ring and the network, not the screen): the
start-up's record of each static constructor it runs */
void nx_log_quiet(const char *text)
{
	log_ring_append(text);
	if (log_boot_mode && log_file != INVALID_HANDLE_VALUE && KeGetCurrentIrql() == PASSIVE_LEVEL)
		log_file_drain(1);
}

/* once the GPU shows the game, nxdk's text screen is hidden: drawing each
line on it glyph by glyph (and clearing all 1.2 MB of it every page) and
the kernel's debug print trap cost the game's thread for nothing. The
lines still go to the ring and the network; a crash that shows the screen
again replays the ring's last lines on it (nx_print_screen_shown) */
static volatile int screen_hidden;

/* The hidden screen starts a new page: nxdk's text screen clears itself
when a page is full, and pbkit's report of a GPU error (drawn on it from its
interrupt handler, which then stops the console, so nothing here runs after
it) began wherever start-up had left the cursor. On a real console only
its last two lines showed. */
void nx_print_screen_hidden(void)
{
	screen_hidden = 1;
	debugClearScreen();
	debugPrint("halo3-xbox: the GPU shows the game. A GPU error (pbkit's report below) stops the console;\n"
		"the log's last lines are on the network (port/xbox/tools/xbox_log.py) and in T:\\halo3.log / T:\\crash_dump.txt.\n");
}

/* nxdk's debugPrint formats into 512 bytes and drops the rest: longer text
goes to the screen in pieces, ending at a line's end where one is near */
static void screen_print(const char *text)
{
	char piece[400];
	size_t length = strlen(text);

	while (length)
	{
		size_t count = length < sizeof(piece) - 1 ? length : sizeof(piece) - 1;

		if (count < length)
		{
			size_t end = count;

			while (end > 0 && text[end - 1] != '\n')
				end--;
			if (end > 0)
				count = end;
		}
		memcpy(piece, text, count);
		piece[count] = 0;
		debugPrint("%s", piece);
		text += count;
		length -= count;
	}
}

/* the ring's text, oldest first, for the screen (a crash report, the exit) */
/* Only kept for print_exit_summary's last 16 KB scan (was 64 KB). */
#define RING_SUMMARY_BYTES 16384
static char ring_copy[RING_SUMMARY_BYTES];

/* the ring's trailing text, oldest first, into text (at most cap bytes); its length */
static unsigned long ring_text(char *text, unsigned long cap)
{
	const unsigned long size = LOG_RING_BYTES - LOG_RING_HEADER;
	unsigned long used, start, avail, index, length = 0;

	if (!log_ring || cap == 0)
		return 0;
	used = *(volatile unsigned long *)(log_ring + 4);
	avail = used > size ? size : used;
	if (avail > cap - 1)
		avail = cap - 1;
	start = used - avail;
	for (index = start; index < used; index++)
		text[length++] = log_ring[LOG_RING_HEADER + index % size];
	text[length] = 0;
	return length;
}

unsigned long nx_log_ring_snapshot(char *dst, unsigned long max_bytes)
{
	const unsigned long size = LOG_RING_BYTES - LOG_RING_HEADER;
	unsigned long used, start, available, index, length = 0;

	if (!dst || max_bytes == 0)
		return 0;
	if (!log_ring)
	{
		dst[0] = 0;
		return 0;
	}
	used = *(volatile unsigned long *)(log_ring + 4);
	available = used > size ? size : used;
	if (available > max_bytes - 1)
		available = max_bytes - 1;
	start = used - available;
	for (index = start; index < used; index++)
		dst[length++] = log_ring[LOG_RING_HEADER + index % size];
	dst[length] = 0;
	return length;
}

void nx_print_screen_shown(void)
{
	enum { REPLAY_BYTES = 1600 };
	char *text = ring_copy;
	unsigned long length;
	char *first;

	screen_hidden = 0;
	/* (at 720p in the low 64 MB the screen was the depth buffer meanwhile,
	nx_gpu_depth_buffer); in the small font: a crash report is long */
	debugLayout(mark_count ? TEXT_MARGIN_MARKS : TEXT_MARGIN, NULL);
	debugClearScreen();
	length = ring_text(text, sizeof(ring_copy));
	/* the last lines, from the first whole one */
	first = length > REPLAY_BYTES ? strchr(text + length - REPLAY_BYTES, '\n') : NULL;
	screen_print(first ? first + 1 : text + (length > REPLAY_BYTES ? length - REPLAY_BYTES : 0));
}

void nx_print_screen_font(const unsigned char (*glyphs)[16])
{
	if (screen_hidden)
		return;
	mark_count = 0;
	debugLayout(TEXT_MARGIN, glyphs);
}

/* prints a line of the ring (without its line end), cut to two lines of the
screen */
static void print_ring_line(const char *line, size_t length)
{
	char text[144];

	if (length > sizeof(text) - 2)
		length = sizeof(text) - 2;
	memcpy(text, line, length);
	text[length] = '\n';
	text[length + 1] = 0;
	screen_print(text);
}

static int line_contains(const char *line, size_t length, const char *what)
{
	size_t what_length = strlen(what), index;

	for (index = 0; index + what_length <= length; index++)
	{
		if (!memcmp(line + index, what, what_length))
			return 1;
	}
	return 0;
}

static int line_matches(const char *line, size_t length, const char *const *patterns)
{
	for (; *patterns; patterns++)
	{
		if (line_contains(line, length, *patterns))
			return 1;
	}
	return 0;
}

/* prints the first lines (up to maximum) that match one of patterns and
none of excluded; returns how many */
static int print_first_matching(const char *text, const char *end, const char *const *patterns,
	const char *const *excluded, int maximum)
{
	const char *cursor;
	int found = 0;

	for (cursor = text; cursor < end && found < maximum;)
	{
		const char *line_end = memchr(cursor, '\n', end - cursor);
		size_t line_length = (line_end ? line_end : end) - cursor;

		if (line_matches(cursor, line_length, patterns) &&
			(!excluded || !line_matches(cursor, line_length, excluded)))
		{
			print_ring_line(cursor, line_length);
			found++;
		}
		cursor = line_end ? line_end + 1 : end;
	}
	return found;
}

/* the first lines of the run that name a failure (the game's fatal
assertions and nxdk's first, then the platform layer's reports of failed
calls), then the last lines */
static void print_exit_summary(void)
{
	static const char *const fatal[] = { "EXCEPTION halt", "ASSERTION", "halo3-xbox: EXCEPTION", NULL };
	static const char *const failures[] = {
		"### ERROR", "failed", "cannot ", "impossible", "couldn't", "EXCEPTION warn", NULL,
	};
	enum { MAXIMUM_FATAL = 3, MAXIMUM_FAILURES = 5, LAST_LINES = 7 };
	char *text = ring_copy;
	unsigned long length = ring_text(text, sizeof(ring_copy));
	const char *cursor, *end = text + length;
	int found, lines = 0;

	if (!length)
		return;
	screen_print("halo3-xbox: the first errors:\n");
	found = print_first_matching(text, end, fatal, NULL, MAXIMUM_FATAL);
	found += print_first_matching(text, end, failures, fatal, MAXIMUM_FAILURES - found);
	if (!found)
		screen_print("  (none in the log)\n");
	/* the last lines: back from the end to the start of the LAST_LINESth */
	screen_print("halo3-xbox: the last lines:\n");
	for (cursor = end; cursor > text; cursor--)
	{
		if (cursor[-1] == '\n' && cursor != end && ++lines >= LAST_LINES)
			break;
	}
	while (cursor < end)
	{
		const char *line_end = memchr(cursor, '\n', end - cursor);

		print_ring_line(cursor, (line_end ? line_end : end) - cursor);
		cursor = line_end ? line_end + 1 : end;
	}
}

void nx_print(const char *text)
{
	log_ring_append(text);
	if (log_boot_mode && log_file != INVALID_HANDLE_VALUE && KeGetCurrentIrql() == PASSIVE_LEVEL)
		log_file_drain(1);
	if (!screen_hidden)
	{
		DbgPrint("%s", text);
		screen_print(text);
		marks_draw();
	}
	/* without the ring (no memory for it), directly, as before; not from
	a raised IRQL, where the stack would wait on itself */
	if (!log_ring && log_socket != -1 && !log_network_off && KeGetCurrentIrql() == PASSIVE_LEVEL)
	{
		const struct sockaddr_in *destination = log_destination();

		if (destination)
			lwip_sendto(log_socket, text, strlen(text), 0, (const struct sockaddr *)destination, sizeof(*destination));
	}
}

/* ---------- memory */

void nx_report_memory(const char *when)
{
	MM_STATISTICS statistics;
	char text[256];

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	snprintf(text, sizeof(text),
		"halo3-xbox: memory %s: %lu of %lu pages free; KB committed %lu, cache %lu, pool %lu, stacks %lu, image %lu\n",
		when, statistics.AvailablePages, statistics.TotalPhysicalPages,
		statistics.VirtualMemoryBytesCommitted / 1024, statistics.CachePagesCommitted * 4,
		statistics.PoolPagesCommitted * 4, statistics.StackPagesCommitted * 4, statistics.ImagePagesCommitted * 4);
	nx_print(text);
}

/* The top 64 MB of a 128 MB console. The 720p disc's XBE leaves the
kernel's 64 MB limit off (tools/xbox_disc.py, tools/xbox_xbe_flags.py; the
others keep it), but a retail kernel may still keep the rest, and the page
count says 128 MB either way: a page there, allocated and freed, is the
answer. */
#define HIGH_MEMORY_BASE 0x04000000UL
#define HIGH_MEMORY_END 0x08000000UL
/* the top 20 KB are the GPU's (pbkit's MAXRAM leaves them out the same way) */
#define GPU_RESERVED_TOP 0x5000UL

static int high_memory_placement;

int nx_high_memory_available(void)
{
	static int probed, available;

	if (!probed)
	{
		void *page = MmAllocateContiguousMemoryEx(4096, HIGH_MEMORY_BASE, HIGH_MEMORY_END - 1, 4096, PAGE_READWRITE);
		char text[128];

		probed = 1;
		available = page != NULL;
		if (page)
			MmFreeContiguousMemory(page);
		snprintf(text, sizeof(text), "halo3-xbox: memory: the top 64 MB of a 128 MB console is %s\n",
			available ? "there" : "not there");
		nx_print(text);
	}
	return available;
}

unsigned long nx_physical_top(void)
{
	return nx_high_memory_available() ? HIGH_MEMORY_END : HIGH_MEMORY_BASE;
}

void nx_high_memory_placement(int on)
{
	high_memory_placement = on && nx_high_memory_available();
}

/* whether the low 64 MB still has these blocks (contiguous, where the GPU
can reach them): each taken, then all given back */
int nx_low_memory_room(const unsigned long *sizes, int count)
{
	void *blocks[16];
	int index, room = 1;

	for (index = 0; index < count && index < 16; index++)
	{
		blocks[index] = NULL;
		if (!sizes[index])
			continue;
		blocks[index] = MmAllocateContiguousMemoryEx(sizes[index], 0, HIGH_MEMORY_BASE - GPU_RESERVED_TOP - 1, 0x4000,
			PAGE_READWRITE);
		if (!blocks[index])
		{
			room = 0;
			break;
		}
	}
	while (index-- > 0)
	{
		if (blocks[index])
			MmFreeContiguousMemory(blocks[index]);
	}
	return room;
}

/* the physical address of a byte of mapped memory */
unsigned long nx_physical_address(const void *address)
{
	return (unsigned long)MmGetPhysicalAddress((PVOID)address);
}

/* ordinary memory, for what only the processor reads: the kernel may give
it from anywhere, the top 64 MB of a 128 MB console included */
void *nx_cpu_alloc(unsigned long size)
{
	PVOID base = NULL;
	SIZE_T region = size;

	if (!NT_SUCCESS(NtAllocateVirtualMemory(&base, 0, &region, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))
		return NULL;
	return base;
}

void nx_cpu_free(void *memory)
{
	PVOID base = memory;
	SIZE_T region = 0;

	if (memory)
		NtFreeVirtualMemory(&base, &region, MEM_RELEASE);
}

int nx_high_memory_placed(void)
{
	return high_memory_placement;
}

/* ---------- the game's pool

Halo 3 keeps almost everything in one physical pool, which its shell carves
into stages (game state, sound, rasterizer, tags, streamed resources:
tu/blamlibxbox/physical_memory_map.cpp), and reaches it through the 360's
window (0xA0000000 | pool address). Every map's tags are prelinked to the
window's top and hold absolute pointers to themselves (Havok objects and
shader microcode included), so the console keeps those addresses
(port/xbox/include/xbox_memory.h): the pool is the largest contiguous block
that leaves XBOX_POOL_FREE_MARGIN for everything else, placed wherever the
kernel has room, and mapped here with page tables of our own at the top of
the window. It is taken first thing at start-up, before the video mode, the
GPU, the network and the sound allocate anything; the game's shell asks
for its bounds in pool addresses (xbox_pool_bounds).

Titles run in the processor's kernel mode with the kernel's page tables
mapped at 0xC0000000 (the page directory at 0xC0300000), so the window's
page tables are written straight into them. The window's range must be
unused by the kernel: its page directory entries are checked first, and a
range in use is reported and left alone. */

#include "xbox_memory.h"

#define PAGE_TABLE_BASE 0xC0000000UL
#define PAGE_DIRECTORY_BASE 0xC0300000UL
#define PAGE_PRESENT 0x001UL
#define PAGE_WRITABLE 0x002UL
#define PAGE_WRITE_THROUGH 0x008UL
#define PAGE_CACHE_DISABLE 0x010UL
#define PAGE_ACCESSED 0x020UL
#define PAGE_DIRTY 0x040UL

static unsigned long pool_physical_begin, pool_size;
/* (of pool_size, the addresses above the memory on a console of 64 MB that pages its tags: nx_pager.c) */
static unsigned long pool_extra;
/* (on a console of 128 MB with HALO3_XBOX_LARGE_PAGING=1: the addresses the pool's window gets above its memory, for
the large paging, nx_pager.c; 0 when the pool was made without them) */
static unsigned long pool_large_extra;
static unsigned long pool_window_begin;
static unsigned long pool_available_at_start;
static const char *pool_failure;

static volatile unsigned long *page_directory_entry(unsigned long address)
{
	return (volatile unsigned long *)(PAGE_DIRECTORY_BASE + ((address >> 22) << 2));
}

static volatile unsigned long *page_table_entry(unsigned long address)
{
	return (volatile unsigned long *)(PAGE_TABLE_BASE + ((address >> 12) << 2));
}

static void flush_translation(unsigned long address)
{
	__asm__ __volatile__("invlpg (%0)" : : "r"(address) : "memory");
}

/* Page directory entries of ours carry a mark, in the three bits the
processor leaves to the system. The kernel restarts a title (after an exit,
or the crash screen's hold) without rebuilding its page directory, so the
next run finds the last run's entries still there, pointing at page tables
that were freed with everything else: it read them as the kernel's and went
without a pool (the eighteenth test disc's second and third boots). By the
mark they are known and removed. */
#define PAGE_OURS 0xE00UL

static int stale_window_entries;

static void flush_all_translations(void)
{
	unsigned long directory;

	__asm__ __volatile__("movl %%cr3, %0\n\tmovl %0, %%cr3" : "=&r"(directory) : : "memory");
}

/* whether a 4 MB range of addresses is free for a window: its page directory
entry empty, or a leftover of ours, which is cleared */
static int window_entry_free(unsigned long address)
{
	volatile unsigned long *entry = page_directory_entry(address);

	if (!(*entry & PAGE_PRESENT))
		return 1;
	if ((*entry & PAGE_OURS) != PAGE_OURS)
		return 0;
	*entry = 0;
	flush_all_translations();
	stale_window_entries++;
	return 1;
}

/* What every busy wait does between two looks (port_abi.h; the engine's own waits come here through SwitchToThread,
rx_win32_thunks.cpp). There is one processor: what is waited for changes only while another thread runs, so looking again
at once is of no use. The Xbox 360 had six, one a thread, whatever its priority; here a thread of a lower priority runs
only while this one sleeps, and giving up the turn (NtYieldExecution) lets those of the same or a higher one run, no
others. Above APC level nothing may sleep. */
void nx_spin_wait(void)
{
	LARGE_INTEGER one_ms;

	if (KeGetCurrentIrql() > APC_LEVEL)
		return;
	one_ms.QuadPart = -10000;
	KeDelayExecutionThread(KernelMode, FALSE, &one_ms);
}

/* the window's page tables, empty: its page directory entries must be
unused */
static int prepare_window(unsigned long window_begin, unsigned long size)
{
	unsigned long address;

	for (address = window_begin & ~0x3FFFFFUL; address < window_begin + size; address += 0x400000UL)
	{
		if (!window_entry_free(address))
		{
			pool_failure = "the 360's window range is in use by the kernel";
			return 0;
		}
	}
	if (stale_window_entries)
	{
		char text[128];

		snprintf(text, sizeof(text), "halo3-xbox:   %d page directory entries of this program's last run removed\n",
			stale_window_entries);
		nx_print(text);
		stale_window_entries = 0;
	}
	nx_print("halo3-xbox:   the window's page directory entries are free; adding page tables\n");
	for (address = window_begin & ~0x3FFFFFUL; address < window_begin + size; address += 0x400000UL)
	{
		void *table = MmAllocateContiguousMemoryEx(4096, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);

		if (!table)
		{
			pool_failure = "no memory for the window's page tables";
			return 0;
		}
		memset(table, 0, 4096);
		*page_directory_entry(address) = MmGetPhysicalAddress(table) | PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED |
				PAGE_OURS;
		flush_translation((unsigned long)page_table_entry(address));
	}
	nx_print("halo3-xbox:   page tables added; filling them\n");
	return 1;
}

/* a read and a write through the window, at both ends, before the game
relies on it; alias is the same first word by the memory's other address */
static int test_window(unsigned long window_begin, unsigned long size, volatile unsigned long *alias)
{
	volatile unsigned long *first = (volatile unsigned long *)window_begin;
	volatile unsigned long *last = (volatile unsigned long *)(window_begin + size - 4);

	nx_print("halo3-xbox:   testing the window\n");
	*first = 0x48334F47UL;
	*last = 0x58424F58UL;
	if (*first != 0x48334F47UL || *last != 0x58424F58UL || *alias != 0x48334F47UL)
	{
		pool_failure = "the window does not reach the memory (page tables not taken)";
		return 0;
	}
	*first = 0;
	*last = 0;
	return 1;
}

/* maps size bytes of contiguous physical memory at a window address */
static int map_window(unsigned long window_begin, unsigned long physical_begin, unsigned long size)
{
	unsigned long address;

	if (!prepare_window(window_begin, size))
		return 0;
	for (address = 0; address < size; address += 4096)
	{
		*page_table_entry(window_begin + address) = (physical_begin + address) | PAGE_PRESENT | PAGE_WRITABLE |
			PAGE_ACCESSED | PAGE_DIRTY;
		flush_translation(window_begin + address);
	}
	return test_window(window_begin, size, (volatile unsigned long *)(0x80000000UL | physical_begin));
}

/* maps the pages of a block of virtual memory, wherever each lies, at a
window address: the block's own page table entries name them. Counts the
pages above 64 MB. */
static int map_window_pages(unsigned long window_begin, unsigned long virtual_begin, unsigned long size,
	unsigned long *high_pages)
{
	unsigned long address;

	if (!prepare_window(window_begin, size))
		return 0;
	*high_pages = 0;
	for (address = 0; address < size; address += 4096)
	{
		unsigned long entry;

		/* (committed memory has its page; a touch makes sure of it) */
		*(volatile unsigned char *)(virtual_begin + address) = 0;
		entry = *page_table_entry(virtual_begin + address);
		if (!(entry & PAGE_PRESENT))
		{
			pool_failure = "a page of the virtual block has no page table entry";
			return 0;
		}
		if ((entry >> 12) >= 0x4000UL)
			++*high_pages;
		*page_table_entry(window_begin + address) = (entry & 0xFFFFF000UL) | PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED |
			PAGE_DIRTY;
		flush_translation(window_begin + address);
	}
	return test_window(window_begin, size, (volatile unsigned long *)virtual_begin);
}

/* ---------- memory above 64 MB that the kernel does not count

A kernel can report 64 MB on a machine that has 128 (the emulator's usual
BIOS, Complex 4627, with the emulator set to 128 MB and the executable's
64 MB limit cleared: 16384 pages). There are two ways that happens, told
apart by the kernel's own map of physical memory at 0x80000000, which it
builds of 4 MB pages over the memory it manages:

- the kernel manages 64 MB and never looks above. The upper 64 MB is real
  memory that nothing uses: no page of it is in the kernel's tables, so no
  allocation call can give it, but it can be mapped by its physical
  address, and it becomes the pool whole (reserve_pool_unmanaged). It is
  probed first, a page every 4 MB and the last one taken, through a page
  table of the probe's own: a word is flipped, read back and restored, with
  interrupts off, and the word 64 MB below it must not have changed (memory
  that is not there either ignores the write or is the lower 64 MB again);
- a development kernel that manages 128 MB but keeps the upper 64 for its
  debugger. Its map covers the upper memory, and the debugger's allocator
  (MmDbgAllocateMemory, looked up in the kernel's export table at run time:
  a kernel need not have it) gives those pages, which are mapped into the
  window one by one, as a 128 MB console's virtual block is
  (reserve_pool_debugger).

Either way the kernel's own 64 MB is all left to everything else. What was
found is logged whichever way it goes. */

#define UPPER_MEMORY_BEGIN 0x04000000UL
#define UPPER_MEMORY_END 0x08000000UL
/* the last 64 KB are left alone: a GPU that places its instance memory by
the machine's size, not the kernel's, keeps it there (the emulator's GPU
keeps its own apart; on a console whose kernel counts 64 MB of 128, more of
the top may have to be left) */
#define UPPER_MEMORY_TAKEN (UPPER_MEMORY_END - UPPER_MEMORY_BEGIN - 0x10000UL)
#define PROBE_WINDOW 0xB7C00000UL
#define KERNEL_IMAGE 0x80010000UL

/* 1: memory the kernel does not manage; 2: its debugger's */
static int pool_outside;
static unsigned long pool_virtual_begin;
static unsigned long pool_high_kilobytes;
static int pool_scattered;

/* a kernel function by its ordinal, from the kernel image's export table */
static void *kernel_export(unsigned long ordinal)
{
	const unsigned char *base = (const unsigned char *)KERNEL_IMAGE;
	const unsigned char *header, *exports;
	unsigned long offset, exports_at, first, count, functions_at, function;

	if (base[0] != 'M' || base[1] != 'Z')
		return NULL;
	offset = *(const unsigned long *)(base + 0x3C);
	if (offset < 0x40 || offset > 0x400)
		return NULL;
	header = base + offset;
	if (header[0] != 'P' || header[1] != 'E' || header[2] || header[3])
		return NULL;
	/* the first data directory of a 32-bit image's optional header */
	exports_at = *(const unsigned long *)(header + 0x78);
	if (!exports_at || exports_at > 0x400000UL)
		return NULL;
	exports = base + exports_at;
	first = *(const unsigned long *)(exports + 0x10);
	count = *(const unsigned long *)(exports + 0x14);
	functions_at = *(const unsigned long *)(exports + 0x1C);
	if (ordinal < first || ordinal - first >= count || !functions_at || functions_at > 0x400000UL)
		return NULL;
	function = *(const unsigned long *)(base + functions_at + (ordinal - first) * 4);
	return function && function < 0x400000UL ? (void *)(base + function) : NULL;
}

/* how many of the sixteen 4 MB pages over the upper 64 MB the kernel's map
of physical memory has */
static int kernel_maps_upper_memory(void)
{
	unsigned long address;
	int present = 0;

	for (address = 0x80000000UL + UPPER_MEMORY_BEGIN; address < 0x80000000UL + UPPER_MEMORY_END; address += 0x400000UL)
		present += (*page_directory_entry(address) & PAGE_PRESENT) != 0;
	return present;
}

static int probe_upper_page(volatile unsigned long *table, unsigned long physical)
{
	volatile unsigned long *high = (volatile unsigned long *)PROBE_WINDOW;
	volatile unsigned long *low = (volatile unsigned long *)(PROBE_WINDOW + 0x1000UL);
	unsigned long saved, flipped, low_before, read_back, low_after;

	/* Both pages through the probe's own table. The kernel's map of physical
	memory at 0x80000000 has only the pages it has given out: reading a free
	one through it faults, and a fault with interrupts off stops the kernel
	without a word (the seventeenth test disc). */
	/* Uncached, both: a cached write and read-back of the upper page meet in one cache line, and the word
	64 MB below, read through another line, never changes whether there is memory up there or not (a real
	64 MB console answered all seventeen probes so, 2026-12-03). */
	table[0] = physical | PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY | PAGE_WRITE_THROUGH |
		PAGE_CACHE_DISABLE;
	table[1] = (physical - UPPER_MEMORY_BEGIN) | PAGE_PRESENT | PAGE_ACCESSED | PAGE_WRITE_THROUGH |
		PAGE_CACHE_DISABLE;
	flush_translation((unsigned long)high);
	flush_translation((unsigned long)low);
	/* each read once with interrupts on, where a fault is reported like any
	other */
	saved = *high;
	low_before = *low;
	__asm__ __volatile__("cli");
	/* (what the caches hold of the lower page goes to memory first: the uncached reads see memory) */
	__asm__ __volatile__("wbinvd" : : : "memory");
	saved = *high;
	low_before = *low;
	flipped = saved ^ 0xA5C35A3CUL;
	*high = flipped;
	read_back = *high;
	low_after = *low;
	*high = saved;
	__asm__ __volatile__("sti");
	table[0] = 0;
	table[1] = 0;
	flush_translation((unsigned long)high);
	flush_translation((unsigned long)low);
	return read_back == flipped && low_after == low_before;
}

/* how many of the seventeen probed pages answer as memory of their own */
static int upper_memory_answers(void)
{
	volatile unsigned long *table;
	int i, answers = 0;

	if (!window_entry_free(PROBE_WINDOW))
		return 0;
	table = MmAllocateContiguousMemoryEx(4096, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
	if (!table)
		return 0;
	memset((void *)table, 0, 4096);
	*page_directory_entry(PROBE_WINDOW) = MmGetPhysicalAddress((PVOID)table) | PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED |
		PAGE_OURS;
	flush_translation((unsigned long)page_table_entry(PROBE_WINDOW));
	for (i = 0; i < 16; i++)
		answers += probe_upper_page(table, UPPER_MEMORY_BEGIN + (unsigned long)i * 0x400000UL);
	answers += probe_upper_page(table, UPPER_MEMORY_BEGIN + UPPER_MEMORY_TAKEN - 0x1000UL);
	*page_directory_entry(PROBE_WINDOW) = 0;
	flush_translation((unsigned long)page_table_entry(PROBE_WINDOW));
	flush_translation(PROBE_WINDOW);
	MmFreeContiguousMemory((PVOID)table);
	return answers;
}

/* The kernel's own 64 MB has more free than everything outside the pool
needs (40 MB at start-up; the GPU's buffers, the renderer's texture cache,
stacks and heaps take about 20), so a block of it goes in front of the upper
memory: the pool is the two, one after the other in the window. What the
game puts first in its pool is its game state, which only the processor
reads; what the GPU reads in place (the maps' vertex buffers) comes later,
in the upper block, which stays one run of physical memory.

19 MB: the retail main menu's required resources alone are 42.2 MB (the
twenty-second test disc's log), and with 10 MB here 9.9 MB of the kernel's
memory were still free when the menu's load ended, beside an 8 MB texture
cache that is 4 MB now. */
/* (19 MB at first; 22 since the renderer's texture cache went from 4 MB to 2 and a megabyte of the 5 that stayed
free in the low 64 MB was taken: every megabyte here is a megabyte of a map's resources) */
#define POOL_LOW_EXTRA 0x01600000UL

#define POOL_OUTSIDE_RESERVE 0x00E00000UL

static unsigned long pool_low_size, pool_low_physical;

static unsigned long free_bytes_now(void)
{
	MM_STATISTICS statistics;

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	return statistics.AvailablePages * 4096UL;
}

/* The most single pages at the window's start: what the game takes before the page cache, less a margin (the
emulator's log, every map; the game's fixed sizes do not change on a 128 MB console). Without the large paging that is
26,496 KB. With it 8.7 MB of those blocks are out of the pool (nx_pager.c: the runtime state, the network's heap and
shared world, the interface pool) and 19,584 KB are left: with 26,240 KB of single pages the page cache then began with
6.6 MB the GPU cannot read in place, and a map whose graphics pages needed that room had its largest page there, the
level's own vertices: Valhalla without its ground and cliffs on a real console (build 97; HALO3_XBOX_POOL_TEST=1,26240
shows it on the emulator), and Sierra 117 stopping at its zone set 11. */
#define POOL_SINGLE_FRONT (26240UL * 1024UL)
#define POOL_SINGLE_FRONT_PAGED (18432UL * 1024UL)

static unsigned long pool_single_front(void)
{
	return pool_large_extra ? POOL_SINGLE_FRONT_PAGED : POOL_SINGLE_FRONT;
}
/* the end of the pool's first single pages in the window (0: none), and where its last ones begin (the window's end:
none): the renderer checks a range in either page by page */
static unsigned long pool_single_pages_end, pool_single_pages_back = XBOX_WINDOW_END;

/* (build 97, a test) HALO3_XBOX_POOL_TEST=<layout>[,<front KB>]: the emulator's pool, which is one or two runs of
physical memory, laid out as reserve_pool_gathered lays it out on a real console whose kernel manages 128 MB: 47,104 KB
the GPU reads in place and 38,848 KB of single pages, no two of them neighbours (the start-up line of a tester's
Cerbios console). What only such a console showed before (ground, weapons and trees missing where their vertices lay in
single pages or across a join) then shows on the rig. Layout 1: the GPU's memory in one piece; 2: in five. The front:
the single pages at the window's start, pool_single_front unless given. */
#define POOL_TEST_RUN (47104UL * 1024UL)
#define POOL_TEST_SINGLES (38848UL * 1024UL)

static unsigned long pool_test_front;

static int pool_test_layout(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_POOL_TEST"), *comma;

	if (!setting || setting[0] < '1' || setting[0] > '2')
		return 0;
	comma = strchr(setting, ',');
	pool_test_front = comma ? strtoul(comma + 1, NULL, 10) * 1024UL : pool_single_front();
	if (pool_test_front > POOL_TEST_SINGLES)
		pool_test_front = POOL_TEST_SINGLES;
	return setting[0] - '0';
}

/* the physical page behind the test pool's byte offset; low: the kernel's own block */
static unsigned long pool_test_page(int layout, unsigned long offset, unsigned long low_physical)
{
	/* (five pieces: 6, 9, 11, 4 and 16 MB of the block, in this order in the window: the largest last) */
	static const unsigned char order[5] = { 3, 1, 4, 0, 2 }, megabytes[5] = { 4, 9, 16, 6, 11 };
	unsigned long upper = UPPER_MEMORY_TAKEN - POOL_TEST_RUN;
	unsigned long single;

	if (offset >= pool_test_front && offset < pool_test_front + POOL_TEST_RUN)
	{
		unsigned long at = offset - pool_test_front, begin;
		int piece, before;

		if (layout == 2)
			for (piece = 0; piece < 5; piece++)
			{
				const unsigned long size = (unsigned long)megabytes[order[piece]] << 20;

				if (at < size)
				{
					for (begin = 0, before = 0; before < order[piece]; before++)
						begin += (unsigned long)megabytes[before] << 20;
					return UPPER_MEMORY_BEGIN + begin + at;
				}
				at -= size;
			}
		return UPPER_MEMORY_BEGIN + at;
	}
	single = offset < pool_test_front ? offset : offset - POOL_TEST_RUN;
	/* (from the top down: a page's neighbour in the window is the page before it in memory) */
	if (single < upper)
		return UPPER_MEMORY_BEGIN + UPPER_MEMORY_TAKEN - 0x1000UL - single;
	return low_physical + POOL_TEST_SINGLES - upper - 0x1000UL - (single - upper);
}

static int reserve_pool_unmanaged(void)
{
	int layout = pool_test_layout();
	unsigned long low = POOL_LOW_EXTRA, size, window_begin, address;
	void *low_block = NULL;
	char text[200];

	/* d3d8.lib's DMA windows reach 07FFAFFF, so the GPU reads the upper block where it is (rx_gpu.cpp logs them at
	start-up). HALO3_XBOX_LOW_GPU_POOL=1 leaves the low block out, for a console short of low memory. */
	{
		const char *low_gpu = port_xbox_getenv("HALO3_XBOX_LOW_GPU_POOL");

		if (low_gpu && low_gpu[0] == '1')
			low = 0;
	}
	/* what D3D8, the heaps and the stacks take later stays free */
	size = free_bytes_now();
	size = size > POOL_OUTSIDE_RESERVE ? (size - POOL_OUTSIDE_RESERVE) & ~0xFFFFFUL : 0;
	if (low > size)
		low = size;
	for (; low >= 0x100000UL; low -= 0x100000UL)
	{
		low_block = MmAllocateContiguousMemoryEx(low, 0, XBOX_PHYSICAL_HIGHEST, XBOX_POOL_GRANULE, PAGE_READWRITE);
		if (low_block)
			break;
	}
	if (!low_block)
		low = 0;
	if (layout && low < POOL_TEST_SINGLES + POOL_TEST_RUN - UPPER_MEMORY_TAKEN)
		layout = 0;
	size = layout ? POOL_TEST_SINGLES + POOL_TEST_RUN : UPPER_MEMORY_TAKEN + low;
	window_begin = XBOX_WINDOW_END - pool_large_extra - size;
	snprintf(text, sizeof(text), "halo3-xbox:   taking the memory above the kernel's 64 MB: %lu KB at physical %08lx, and %lu KB "
		"of the kernel's at %08lx in front of it; mapping them at %08lx\n", UPPER_MEMORY_TAKEN / 1024, UPPER_MEMORY_BEGIN,
		low / 1024, low_block ? (unsigned long)MmGetPhysicalAddress(low_block) : 0UL, window_begin);
	nx_print(text);
	/* (the large paging: the window's addresses above the memory, empty) */
	if (pool_large_extra && !prepare_window(window_begin, size + pool_large_extra))
	{
		nx_print("halo3-xbox:   no page tables for the large paging's addresses: the pool without them\n");
		pool_large_extra = 0;
		window_begin = XBOX_WINDOW_END - size;
	}
	if (!pool_large_extra && !prepare_window(window_begin, size))
		return 0;
	if (layout)
	{
		const unsigned long low_physical = (unsigned long)MmGetPhysicalAddress(low_block);

		for (address = 0; address < size; address += 4096)
		{
			*page_table_entry(window_begin + address) = pool_test_page(layout, address, low_physical) | PAGE_PRESENT |
				PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY;
			flush_translation(window_begin + address);
		}
		pool_single_pages_end = window_begin + pool_test_front;
		pool_single_pages_back = window_begin + pool_test_front + POOL_TEST_RUN;
		snprintf(text, sizeof(text), "halo3-xbox:   A TEST (HALO3_XBOX_POOL_TEST): the pool laid out as a real 128 MB console's, "
			"layout %d: %lu KB of single pages, %lu KB for the GPU at %08lx, %lu KB of single pages\n", layout,
			pool_test_front / 1024, POOL_TEST_RUN / 1024, pool_single_pages_end, (POOL_TEST_SINGLES - pool_test_front) / 1024);
		nx_print(text);
	}
	else
	for (address = 0; address < low; address += 4096)
	{
		*page_table_entry(window_begin + address) = ((unsigned long)MmGetPhysicalAddress(low_block) + address) |
			PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY;
		flush_translation(window_begin + address);
	}
	for (address = 0; !layout && address < UPPER_MEMORY_TAKEN; address += 4096)
	{
		*page_table_entry(window_begin + low + address) = (UPPER_MEMORY_BEGIN + address) | PAGE_PRESENT | PAGE_WRITABLE |
			PAGE_ACCESSED | PAGE_DIRTY;
		flush_translation(window_begin + low + address);
	}
	/* (the kernel's map of physical memory stops at 64 MB: the test has the
	window alone to read back through) */
	if (!test_window(window_begin, size, (volatile unsigned long *)window_begin))
		return 0;
	/* whatever the machine left there: the game expects its pool clean
	where it does not clear it itself */
	memset((void *)window_begin, 0, size);
	pool_outside = 1;
	pool_physical_begin = UPPER_MEMORY_BEGIN;
	pool_low_size = low;
	pool_low_physical = low_block ? (unsigned long)MmGetPhysicalAddress(low_block) : 0;
	pool_size = size;
	pool_window_begin = window_begin;
	pool_high_kilobytes = UPPER_MEMORY_TAKEN / 1024;
	return 1;
}

static int reserve_pool_debugger(unsigned long debugger_pages)
{
	typedef void *(__stdcall *allocate_function)(unsigned long bytes, unsigned long protect);
	const allocate_function allocate = (allocate_function)kernel_export(374);
	unsigned long size, high_pages = 0;
	void *block = NULL;
	char text[200];

	/* (no large paging over the debugger's memory) */
	pool_large_extra = 0;
	if (!allocate)
		return 0;
	size = debugger_pages * 4096UL;
	if (size > UPPER_MEMORY_TAKEN + 0x100000UL)
		size = UPPER_MEMORY_TAKEN + 0x100000UL;
	/* (a megabyte of it left to the kernel) */
	size = (size - 0x100000UL) & ~(XBOX_POOL_STEP - 1UL);
	for (; size >= 0x02000000UL; size -= XBOX_POOL_STEP)
	{
		block = allocate(size, PAGE_READWRITE);
		if (block)
			break;
	}
	if (!block)
	{
		nx_print("halo3-xbox:   the kernel's debugger memory gave no block of 32 MB or more\n");
		return 0;
	}
	snprintf(text, sizeof(text), "halo3-xbox:   %lu KB of the kernel's debugger memory at %08lx; mapping its pages at %08lx\n",
		size / 1024, (unsigned long)block, XBOX_WINDOW_END - size);
	nx_print(text);
	if (!map_window_pages(XBOX_WINDOW_END - size, (unsigned long)block, size, &high_pages))
		return 0;
	memset((void *)(XBOX_WINDOW_END - size), 0, size);
	pool_outside = 2;
	pool_scattered = 1;
	pool_virtual_begin = (unsigned long)block;
	pool_physical_begin = 0;
	pool_size = size;
	pool_window_begin = XBOX_WINDOW_END - size;
	pool_high_kilobytes = high_pages * 4;
	return 1;
}

/* a kernel that reports 64 MB: is there more, and whose is it */
static int reserve_pool_above_kernel(unsigned long kernel_pages, unsigned long available_pages)
{
	typedef unsigned long (__stdcall *query_function)(void);
	query_function query = NULL;
	unsigned long debugger_pages = 0, memory_top = 0;
	/* NV_PFB_CSTATUS: the memory the console's memory controller was set up for */
	const unsigned long gpu_memory = *(volatile unsigned long *)0xFD10020CUL;
	int mapped, answers, shared;
	char text[320];

	/* (a line before each step: a step that stops the console is then the
	one after the last line on the screen) */
	nx_print("halo3-xbox:   the kernel reports 64 MB: looking above it\n");
	mapped = kernel_maps_upper_memory();
	/* the machine's size as its chipset has it: the host bridge's top of
	memory, and the GPU's own count */
	HalReadWritePCISpace(0, 0, 0x84, &memory_top, sizeof(memory_top), FALSE);
	snprintf(text, sizeof(text), "halo3-xbox:   the kernel (%u.%u.%u.%u) reports %lu pages, %lu free; the executable's flags "
		"are %08lx; the host bridge's top of memory is %08lx and the GPU counts %08lx bytes; the kernel's map of physical "
		"memory has %d of the 16 pages above 64 MB\n", (unsigned)XboxKrnlVersion.Major, (unsigned)XboxKrnlVersion.Minor,
		(unsigned)XboxKrnlVersion.Build, (unsigned)XboxKrnlVersion.Qfe, kernel_pages, available_pages,
		*(const unsigned long *)0x00010124UL, memory_top, gpu_memory, mapped);
	nx_print(text);
	/* A console the GPU counts 64 MB on has nothing above it (the host bridge's top says 64 MB on a 128 MB
	console too: it decides nothing). The emulator at 128 MB with a 64 MB kernel counts 08000000 here. A real
	64 MB console that went on to the probe took 63 MB that was not there (2026-12-03). */
	if (gpu_memory < UPPER_MEMORY_END)
	{
		nx_print("halo3-xbox:   the GPU counts 64 MB: a console of 64 MB, nothing above it\n");
		return 0;
	}
	/* (the debugger's allocator is asked only of a kernel whose map shows it
	knows the upper memory) */
	if (mapped)
	{
		query = (query_function)kernel_export(376);
		if (query)
			debugger_pages = query();
		snprintf(text, sizeof(text), "halo3-xbox:   the kernel's debugger allocator %s, with %lu pages\n",
			query && kernel_export(374) ? "is there" : "is not there", debugger_pages);
		nx_print(text);
		/* a region of its own: not the kernel's ordinary free pages under
		another name */
		if (query && debugger_pages >= 0x2000UL && debugger_pages > available_pages + 0x800UL)
			return reserve_pool_debugger(debugger_pages);
	}
	/* Taken by its physical address only where no allocator of the kernel's
	can be handing those pages out: a kernel that does not map them, or one
	that maps them with no debugger's region apart from its ordinary pages. */
	shared = !mapped || !query || (debugger_pages <= available_pages + 0x40UL && available_pages <= debugger_pages + 0x40UL);
	if (!shared)
	{
		nx_print("halo3-xbox:   the memory above 64 MB is the kernel's to give and it gives too little: left alone\n");
		return 0;
	}
	{
		const char *probe = port_xbox_getenv("HALO3_XBOX_MEM_PROBE");

		if (probe && probe[0] == '0' && probe[1] == 0)
		{
			nx_print("halo3-xbox:   upper memory physical probe skipped (HALO3_XBOX_MEM_PROBE=0)\n");
			return 0;
		}
	}
	nx_print("halo3-xbox:   probing the memory above 64 MB\n");
	answers = upper_memory_answers();
	snprintf(text, sizeof(text), "halo3-xbox:   %d of 17 probed pages there answer as memory of their own\n", answers);
	nx_print(text);
	if (answers == 17)
		return reserve_pool_unmanaged();
	return 0;
}

/* ---------- the pool on a 128 MB console

The upper 64 MB is the pool; the lower 64 MB, which the GPU's buffers, the
frame buffers and everything the kernel allocates contiguously live in,
stays free. Two ways to take the upper memory, tried in order:

- one contiguous block above 64 MB (what a development kit's kernel
  gives);
- a retail kernel keeps contiguous allocations below 64 MB whatever the
  console has (the Halo CE console build met this on a real 128 MB
  console), but hands out its upper pages to virtual memory. So: every
  large free block below 64 MB is held for a moment, a block of virtual
  memory takes what is left (the upper pages), the lower blocks are let go
  again, and the virtual block's pages are mapped into the window one by
  one. The pool is then scattered: not one physical run
  (xbox_pool_physical_address answers page by page). */

#define HIGH_MEMORY_BEGIN 0x04000000UL
#define LOW_HOLDS 24

static int pool_scattered;
static unsigned long pool_virtual_begin;
static unsigned long pool_high_kilobytes;
static unsigned long pool_total_pages;

/* A kernel that manages all 128 MB (the first tester's console: 128 MB with the Cerbios BIOS, 2026-11-30). Its
largest free block above 64 MB was 38.75 MB (the fixed stages took all but 128 KB of it: the game hung sizing its
page cache), and disc 34's join with ONE block of the lower 64 MB took nothing there (the tester's second photo: the
pool 64 KB smaller than before, which is the new rounding of the upper block alone; the main menu's 11.4 MB page
cache had 64 KB). Why is not known: the lower half's free memory in pieces, or less of it than 22 MB.

So the pool is gathered from every free block of 1 MB or more: above 64 MB first, then below it, the largest first,
up to the emulator's pool (POOL_JOIN_TARGET), leaving POOL_OUTSIDE_RESERVE free for the heaps, the stacks and the
GPU's buffers, with a run of LOW_RUN_KEPT below 64 MB among it (held while the pool is gathered). The pieces are
mapped one after the other in the window, the largest last: the window's end is the page cache, whose vertex
buffers and textures the GPU reads in place (one across a join is refused by the renderer, xr_core.c). The free
memory before and after and the pieces are pool_summary, which the start-up and the "does not fit" screen print. */
#define POOL_JOIN_TARGET (UPPER_MEMORY_TAKEN + POOL_LOW_EXTRA)
#define LOW_RUN_KEPT 0x00800000UL
/* Also held while the pool is gathered, then given back: a run for what the game makes after the pool, in memory
the GPU reads (its glyph cache for all text, 512x512; the particle queue; the decals; render targets). With the low
run alone, pbkit's frame buffers and the renderer's buffers used it up, the glyph cache's texture got no memory and
the text cache was never made: no text at all on the tester's console (disc 39). */
#define RUNTIME_RUN_KEPT 0x00800000UL
/* 720p: two frame buffers and a depth buffer of 3,600 KB each, for the 480 lines' four of 1,200 KB. The pool is 1 MB less for it,
not 6: the multiplayer maps leave no more of it than that, their resources' own tables (1.1 MB) counted (and a megabyte less of
their sounds is kept, xbox_sound_kept_bytes). 5 MB of the run kept for
later pay for it: with all of it kept 6.8 MB stayed free in a match, now 1.7 (a 64 MB console plays with 1). */
#define HD_PICTURE_MORE (nx_video_physical_height() > 480 ? 6384UL * 1024UL : 0UL)
#define HD_RUNTIME_LESS (nx_video_physical_height() > 480 ? 5120UL * 1024UL : 0UL)
/* and those three (10,800 KB) with Direct3D's push buffer in one run, held until Direct3D is started: single pages other threads
took of it left enough memory but no run, in one start of the menu of three, and CreateDevice crashes where it finds none */
#define HD_PICTURE_RUN (11776UL * 1024UL)
/* the renderer's texture cache with the cube maps after it (xr_texture_cache_start): one start in some twenty found no run for it
and drew without textures. No more than that: 2.7 MB are free at the tightest moment before Direct3D starts, and with 3 MB held
the menu ran out and hung */
#define HD_TEXTURE_RUN (2432UL * 1024UL)
static void *hd_runs[2];

void xbox_hd_run_release(int which)
{
	if (hd_runs[which])
		MmFreeContiguousMemory(hd_runs[which]);
	hd_runs[which] = NULL;
}
/* what the kernel's virtual memory keeps after the pool's single pages: the heaps and the stacks (the game commits a
couple of megabytes beyond its image) */
#define POOL_VIRTUAL_MARGIN 0x00400000UL

unsigned long xbox_pool_single_pages_end(void)
{
	return pool_single_pages_end;
}

unsigned long xbox_pool_single_pages_back(void)
{
	return pool_single_pages_back;
}

#define POOL_PIECES 32

static int pool_joined;
static char pool_summary[256];

struct pool_piece
{
	void *block;
	unsigned long physical, size;
};

/* blocks of physical lowest..highest, from the largest down to 1 MB, until limit bytes are gathered */
static void gather_pieces(struct pool_piece *pieces, int *count, unsigned long *total, unsigned long limit,
	unsigned long lowest, unsigned long highest)
{
	unsigned long size = (highest + 1 - lowest) & ~(XBOX_POOL_STEP - 1UL);

	while (size >= XBOX_POOL_STEP && *count < POOL_PIECES && *total + XBOX_POOL_STEP <= limit)
	{
		unsigned long wanted = size;
		void *block;

		if (wanted > limit - *total)
			wanted = (limit - *total) & ~(XBOX_POOL_STEP - 1UL);
		block = MmAllocateContiguousMemoryEx(wanted, lowest, highest, XBOX_POOL_GRANULE, PAGE_READWRITE);
		if (!block)
		{
			size = wanted - XBOX_POOL_STEP;
			continue;
		}
		pieces[*count].block = block;
		pieces[*count].physical = (unsigned long)MmGetPhysicalAddress(block);
		pieces[*count].size = wanted;
		(*count)++;
		*total += wanted;
	}
}

static int reserve_pool_gathered(unsigned long total_pages)
{
	const unsigned long top = (total_pages << 12) - 1;
	struct pool_piece pieces[POOL_PIECES];
	const unsigned long free_before = free_bytes_now();
	unsigned long limit, total = 0, high, window_begin, offset = 0, address, first_physical = 0;
	int count = 0, high_count, last = 0, i;
	void *kept, *kept_more, *virtual_block = NULL;
	unsigned long virtual_size = 0, whole, front = 0;
	char text[320];

	limit = free_before > POOL_OUTSIDE_RESERVE + HD_PICTURE_MORE ? free_before - POOL_OUTSIDE_RESERVE - HD_PICTURE_MORE : 0;
	if (limit > POOL_JOIN_TARGET)
		limit = POOL_JOIN_TARGET;
	kept = MmAllocateContiguousMemoryEx(LOW_RUN_KEPT + HD_PICTURE_MORE, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
	/* (below 64 MB as well: the tester's Cerbios kernel, like the retail one, gives no contiguous memory above it; disc
	40 tried there first, then took this run from the low blocks and the main menu no longer fitted) */
	kept_more = MmAllocateContiguousMemoryEx(RUNTIME_RUN_KEPT - HD_RUNTIME_LESS, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
	gather_pieces(pieces, &count, &total, limit, HIGH_MEMORY_BEGIN, top);
	high = total;
	high_count = count;
	gather_pieces(pieces, &count, &total, limit, 0, XBOX_PHYSICAL_HIGHEST);
	/* The rest of the way to the limit from the kernel's virtual memory: single pages, wherever the kernel has them (the
	top 64 MB, which it gives out no other way: the tester's console had 58 MB free beside a 46 MB pool, disc 40).
	POOL_VIRTUAL_MARGIN stays for the heaps and stacks. The runs below 64 MB are still held, so none of them goes. */
	{
		unsigned long free_now = free_bytes_now(), wanted = limit > total ? limit - total : 0;

		if (free_now <= POOL_VIRTUAL_MARGIN)
			wanted = 0;
		else if (wanted > free_now - POOL_VIRTUAL_MARGIN)
			wanted = free_now - POOL_VIRTUAL_MARGIN;
		wanted &= ~(XBOX_POOL_GRANULE - 1UL);
		for (; wanted >= XBOX_POOL_STEP; wanted -= XBOX_POOL_STEP)
		{
			PVOID base = NULL;
			SIZE_T bytes = wanted;

			if (NT_SUCCESS(NtAllocateVirtualMemory(&base, 0, &bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) && base)
			{
				virtual_block = base;
				virtual_size = wanted;
				break;
			}
		}
	}
	if (kept)
		MmFreeContiguousMemory(kept);
	if (kept_more)
		MmFreeContiguousMemory(kept_more);
	if (HD_PICTURE_MORE)
	{
		hd_runs[0] = MmAllocateContiguousMemoryEx(HD_PICTURE_RUN, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
		hd_runs[1] = MmAllocateContiguousMemoryEx(HD_TEXTURE_RUN, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
	}
	for (i = 1; i < count; i++)
		if (pieces[i].size > pieces[last].size)
			last = i;
	snprintf(pool_summary, sizeof(pool_summary), "memory: %lu pages, %lu KB free at start-up; pool %lu KB in %d pieces "
		"(%lu KB above 64 MB in %d, %lu KB below in %d; the largest %lu KB), %lu KB left free%s", total_pages,
		free_before / 1024, total / 1024, count, high / 1024, high_count, (total - high) / 1024, count - high_count,
		count ? pieces[last].size / 1024 : 0UL, free_bytes_now() / 1024, !kept ? "; NO 8 MB RUN BELOW 64 MB" :
		!kept_more ? "; NO SECOND 8 MB RUN" : "");
	snprintf(pool_summary + strlen(pool_summary), sizeof(pool_summary) - strlen(pool_summary),
		"; and %lu KB of single pages", virtual_size / 1024);
	snprintf(text, sizeof(text), "halo3-xbox:   128 MB console: %s\n", pool_summary);
	nx_print(text);
	{
		const char *pause = port_xbox_getenv("HALO3_XBOX_POOL_PAUSE");

		if (pause && pause[0] == '1')
		{
			LARGE_INTEGER wait;

			nx_print("halo3-xbox:   (pausing 8 seconds; HALO3_XBOX_POOL_PAUSE=1)\n");
			wait.QuadPart = -80000000LL;
			KeDelayExecutionThread(KernelMode, FALSE, &wait);
		}
	}
	whole = total + virtual_size;
	if (whole < 0x02000000UL)
		goto failed;
	window_begin = XBOX_WINDOW_END - pool_large_extra - whole;
	/* (the large paging: the window's addresses above the memory, empty) */
	if (pool_large_extra && !prepare_window(window_begin, whole + pool_large_extra))
	{
		nx_print("halo3-xbox:   no page tables for the large paging's addresses: the pool without them\n");
		pool_large_extra = 0;
		window_begin = XBOX_WINDOW_END - whole;
	}
	if (!pool_large_extra && !prepare_window(window_begin, whole))
		goto failed;
	/* single pages for the first stage (the processor's data), the contiguous blocks after it (stage 4, the page
	cache), the rest of the single pages at the window's end (the scenario's tags) */
	front = virtual_size < pool_single_front() ? virtual_size : pool_single_front();
	for (address = 0; address < front; address += 4096)
	{
		*page_table_entry(window_begin + address) =
			((unsigned long)MmGetPhysicalAddress((PVOID)((unsigned long)virtual_block + address)) & 0xFFFFF000UL) |
			PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY;
		flush_translation(window_begin + address);
	}
	offset = front;
	/* the pieces in the order taken, but the largest last */
	for (i = 0; i < count; i++)
	{
		const struct pool_piece *piece = &pieces[i == count - 1 ? last : (i < last ? i : i + 1)];

		for (address = 0; address < piece->size; address += 4096)
		{
			*page_table_entry(window_begin + offset + address) = (piece->physical + address) | PAGE_PRESENT |
				PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY;
			flush_translation(window_begin + offset + address);
		}
		if (i == 0)
			first_physical = piece->physical;
		offset += piece->size;
	}
	for (address = front; address < virtual_size; address += 4096)
	{
		*page_table_entry(window_begin + offset + address - front) =
			((unsigned long)MmGetPhysicalAddress((PVOID)((unsigned long)virtual_block + address)) & 0xFFFFF000UL) |
			PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY;
		flush_translation(window_begin + offset + address - front);
	}
	/* (through the window alone when it starts with single pages: the kernel's own map of physical memory may stop
	at 64 MB) */
	if (!test_window(window_begin, whole, virtual_size ? (volatile unsigned long *)window_begin :
		(volatile unsigned long *)(0x80000000UL | first_physical)))
		goto failed;
	/* whatever the machine left there: the game expects its pool clean where it does not clear it itself */
	memset((void *)window_begin, 0, whole);
	pool_joined = 1;
	pool_physical_begin = first_physical;
	pool_single_pages_end = window_begin + front;
	pool_single_pages_back = virtual_size > front ? XBOX_WINDOW_END - pool_large_extra - (virtual_size - front) :
		XBOX_WINDOW_END;
	pool_size = whole;
	pool_window_begin = window_begin;
	pool_high_kilobytes = high / 1024;
	return 1;

failed:
	for (i = 0; i < count; i++)
		MmFreeContiguousMemory(pieces[i].block);
	if (virtual_block)
	{
		PVOID base = virtual_block;
		SIZE_T bytes = 0;

		NtFreeVirtualMemory(&base, &bytes, MEM_RELEASE);
	}
	return 0;
}

static int reserve_pool_high(unsigned long total_pages)
{
	const unsigned long top = (total_pages << 12) - 1;
	unsigned long size, high_pages = 0;
	void *block = NULL, *holds[LOW_HOLDS];
	MM_STATISTICS statistics;
	char text[200];
	int held = 0, i;

	if (reserve_pool_gathered(total_pages))
		return 1;
	/* (no large paging over the kernel's virtual memory) */
	pool_large_extra = 0;
	nx_print("halo3-xbox:   128 MB console: no contiguous block above 64 MB; taking its upper pages as virtual memory\n");
	/* the free memory below 64 MB, held aside while the virtual block is made */
	for (size = 0x02000000UL; size >= 0x100000UL && held < LOW_HOLDS; )
	{
		void *hold = MmAllocateContiguousMemoryEx(size, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);

		if (hold)
			holds[held++] = hold;
		else
			size /= 2;
	}
	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	size = statistics.AvailablePages * 4096UL;
	size = size > 0x200000UL ? (size - 0x200000UL) & ~(XBOX_POOL_GRANULE - 1UL) : 0;
	block = NULL;
	for (; size >= 0x02000000UL; size -= XBOX_POOL_STEP)
	{
		PVOID base = NULL;
		SIZE_T bytes = size;

		if (NT_SUCCESS(NtAllocateVirtualMemory(&base, 0, &bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)) && base)
		{
			block = base;
			break;
		}
	}
	for (i = 0; i < held; i++)
		MmFreeContiguousMemory(holds[i]);
	if (!block)
	{
		snprintf(text, sizeof(text), "halo3-xbox:   128 MB console: no virtual block of 32 MB or more (%lu KB were free with %d "
			"low blocks held)\n", (unsigned long)statistics.AvailablePages * 4, held);
		nx_print(text);
		return 0;
	}
	snprintf(text, sizeof(text), "halo3-xbox:   128 MB console: %lu KB of virtual memory at %08lx (%d low blocks were held aside); "
		"mapping its pages at %08lx\n", size / 1024, (unsigned long)block, held, XBOX_WINDOW_END - size);
	nx_print(text);
	if (!map_window_pages(XBOX_WINDOW_END - size, (unsigned long)block, size, &high_pages))
		return 0;
	pool_scattered = 1;
	pool_virtual_begin = (unsigned long)block;
	pool_physical_begin = 0;
	pool_size = size;
	pool_window_begin = XBOX_WINDOW_END - size;
	pool_high_kilobytes = high_pages * 4;
	return 1;
}

/* ---------- a console of 64 MB

Where the kernel has 64 MB and there is no more (reserve_pool's own block: not a 128 MB console, not the
emulator's unmanaged upper memory), the game's fixed sizes are cut by its overrides, which ask xbox_memory_small:
one mirror of the shared game state instead of two, a smaller interface pool, a smaller map copy buffer, the
first 64 pages of Havok's runtime pool (multiplayer; a campaign level takes more as it needs them). HALO3_XBOX_SMALL=0 leaves everything as on a larger console.

The program's image is cut as well. 14 MB of it are zeroed data, and its largest piece is Havok's runtime pool,
450 pages of 8 KB inside the executable, of which such a console uses the first 64. The kernel commits a title's
image a page at a time and takes a page back the same way (XFreeSection: NtFreeVirtualMemory, MEM_DECOMMIT), so
the part of a buffer that will never be touched is given back to the kernel here, before the pool is measured.
Each range is named by the override that cuts its buffer down (xbox_havok_small_range): it alone knows what it
will not touch. A touch of a page given back is an access violation at its address, but on a campaign level, for
which the pager backs them (nx_pager.c lend_zeroes). */
static int pool_small;
static unsigned long pool_released;
#define RELEASED_MAXIMUM 8
static unsigned long released_from[RELEASED_MAXIMUM], released_to[RELEASED_MAXIMUM];
static int released_count;

/* MAP CHANGE ROOM: nxdk's C heap (dlmalloc, its pages from NtAllocateVirtualMemory) keeps every page it ever took:
the lobby's picture decodes grew it by 192 KB that no map gave back, and a console of 64 MB had 24-76 KB left when
the main menu loaded again (build 70). Before the game's constructors (nx_crash.c run_constructors): blocks of 128 KB
and more become the kernel's own pages, given back when freed. At every map's load (xbox_pager_tags_placed): the heap
gives back what it no longer uses. */
void nx_heap_room(const char *when)
{
	MM_STATISTICS statistics;
	char text[160];

	if (!when)
		return;
	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	snprintf(text, sizeof(text), "halo3-xbox: memory at %s: the kernel's free memory %lu KB\n",
		when, (unsigned long)statistics.AvailablePages * 4);
	nx_print(text);
}

int xbox_memory_small(void)
{
	return pool_small;
}

/* The blocks no console uses (the Xbox 360's command-buffer cache with its part of the runtime state, and the shell's
physical stage: no request in the menu or a game, on 64 or 128 MB), cut on every console since the 128 MB one wants
the room for its page cache too. HALO3_XBOX_TRIM_UNUSED=0 keeps them on all but a console of 64 MB, as before. */
int xbox_memory_trimmed(void)
{
	static int asked, trimmed;

	if (!asked)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_TRIM_UNUSED");

		asked = 1;
		trimmed = !(setting && setting[0] == '0');
	}
	return pool_small || trimmed;
}

/* the whole pages inside [begin, end), back to the kernel; returns the bytes given back */
unsigned long xbox_release_pages(void *begin, void *end, const char *what)
{
	unsigned long from = ((unsigned long)begin + 4095UL) & ~4095UL, to = (unsigned long)end & ~4095UL;
	PVOID base = (PVOID)from;
	SIZE_T size = to > from ? to - from : 0;
	MM_STATISTICS before, after;
	NTSTATUS status;
	char text[256];

	if (!size)
		return 0;
	memset(&before, 0, sizeof(before));
	before.Length = sizeof(before);
	MmQueryStatistics(&before);
	status = NtFreeVirtualMemory(&base, &size, MEM_DECOMMIT);
	memset(&after, 0, sizeof(after));
	after.Length = sizeof(after);
	MmQueryStatistics(&after);
	snprintf(text, sizeof(text), "halo3-xbox:   %lu KB of the program's own zeroed data given back to the kernel (%s, %08lx-%08lx): "
		"status %08lx; %lu pages were free, %lu are\n", (to - from) / 1024, what, from, to, (unsigned long)status,
		(unsigned long)before.AvailablePages, (unsigned long)after.AvailablePages);
	nx_print(text);
	if (!NT_SUCCESS(status))
		return 0;
	pool_released += to - from;
	if (released_count < RELEASED_MAXIMUM)
	{
		released_from[released_count] = from;
		released_to[released_count++] = to;
	}
	return to - from;
}

/* The pages of [begin, end) that were given back, taken again, for what takes them one after the other (the campaign's
physics: the override of havok_runtime_pool_class.h). 0: the kernel has none left. */
int xbox_commit_pages(void *begin, void *end)
{
	int index;

	for (index = 0; index < released_count; index++)
	{
		unsigned long to = ((unsigned long)end + 4095UL) & ~4095UL;
		PVOID base = (PVOID)released_from[index];
		SIZE_T size;

		if ((unsigned long)begin >= released_to[index] || (unsigned long)end <= released_from[index])
			continue;
		if (to > released_to[index])
			to = released_to[index];
		size = to - released_from[index];
		if (!NT_SUCCESS(NtAllocateVirtualMemory(&base, 0, &size, MEM_COMMIT, PAGE_READWRITE)))
			return 0;
		pool_released -= to - released_from[index];
		released_from[index] = to;
	}
	return 1;
}

/* The ranges that were given back, handed over one at a time to the pager, which gives their pages a frame of its own
as they are touched (nx_pager.c lend_zeroes, for a campaign level); xbox_commit_pages has nothing left to do in them.
0: no more. */
int xbox_released_take(unsigned long *from, unsigned long *to)
{
	if (!released_count)
		return 0;
	*from = released_from[--released_count];
	*to = released_to[released_count];
	return 1;
}

/* The executable's zeroed data that is still zero, in runs of whole pages of 64 KB and more: what else a console of
64 MB might give back, to be found in halo3.map and then read about. With the memory lines, once, at their third
(HALO3_XBOX_ZERO_PAGES=1). The XBE's header is at the image's base: the section count at 0x11c, the section
headers' address at 0x120, 0x38 bytes each (virtual address at 4, virtual size at 8, size in the file at 0x10). */
static void report_zero_pages(void)
{
	const unsigned char *image = (const unsigned char *)0x00010000UL;
	unsigned long sections = *(const unsigned long *)(image + 0x11C), section, lines = 0, total = 0;
	const unsigned long *header = *(const unsigned long *const *)(image + 0x120);
	char text[160];

	for (section = 0; section < sections && section < 32; section++, header += 0x38 / 4)
	{
		unsigned long begin = (header[1] + header[4] + 4095UL) & ~4095UL, end = (header[1] + header[2]) & ~4095UL;
		unsigned long page, run = 0;

		if (header[2] <= header[4])
			continue;
		for (page = begin; page <= end; page += 4096)
		{
			int zero = 0, index;

			if (page < end)
			{
				int given_back = !MmIsAddressValid((PVOID)page); /* (lent: nx_pager.c) */

				for (index = 0; index < released_count; index++)
					given_back |= page >= released_from[index] && page < released_to[index];
				if (!given_back)
				{
					const unsigned long *words = (const unsigned long *)page;

					for (index = 0; index < 1024 && !words[index]; index++)
						;
					zero = index == 1024;
				}
			}
			if (zero)
			{
				run += 4096;
				continue;
			}
			if (run >= 0x10000UL)
			{
				total += run;
				if (lines++ < 48)
				{
					snprintf(text, sizeof(text), "halo3-xbox: zeroed data still zero: %lu KB at %08lx-%08lx\n", run / 1024, page - run, page);
					nx_print(text);
				}
			}
			run = 0;
		}
	}
	snprintf(text, sizeof(text), "halo3-xbox: zeroed data still zero: %lu KB in %lu runs of 64 KB and more; %lu KB were given back at start-up\n",
		total / 1024, lines, pool_released / 1024);
	nx_print(text);
}

/* the overrides' ranges (port/xbox/override/tu/blamlibxbox/havok_memory.cpp) */
extern void xbox_havok_small_range(int index, void **begin, void **end);

static void release_for_small_console(void)
{
	int index;

	for (index = 0; index < 4; index++)
	{
		void *begin = NULL, *end = NULL;

		xbox_havok_small_range(index, &begin, &end);
		if (begin && end)
			xbox_release_pages(begin, end, index ? "Havok's overflow pool" : "Havok's runtime pool");
	}
}

/* what the game's own pools hold (the overrides' report functions), with the watchdog's memory lines: the first
four, then every tenth. The lines read the game's globals from the watchdog's thread, so they are made only where
asked for (HALO3_XBOX_MEMORY_REPORT=1): port/xbox/SMALL_CONSOLE.md says how they were used. */
extern void xbox_report_game_state(void);
extern void xbox_report_shell(void);
extern void xbox_report_interface(void);
extern void xbox_report_havok(void);
extern void xbox_report_rasterizer(void);

void xbox_game_memory_report(void)
{
	static unsigned long count;
	static int asked, wanted;

	if (!asked)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_MEMORY_REPORT");

		wanted = setting && setting[0] == '1';
		asked = 1;
	}
	if (!wanted)
		return;
	count++;
	if (count > 4 && count % 10)
		return;
	xbox_report_game_state();
	xbox_report_shell();
	xbox_report_interface();
	xbox_report_havok();
	xbox_report_rasterizer();
	if (count == 3)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_ZERO_PAGES");

		if (setting && setting[0] == '1')
			report_zero_pages();
	}
}

/* whether the game's main thread draws each frame itself (the override of game_state.cpp asks once, at the shell's
start): on a console of 64 MB, whose shared game state has one mirror; HALO3_XBOX_MAIN_THREAD_DRAWS=1 or 0 says
otherwise */
int xbox_main_thread_draws(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_MAIN_THREAD_DRAWS");
	int draws = setting && (setting[0] == '0' || setting[0] == '1') ? setting[0] == '1' : pool_small;

	nx_print(draws ? "halo3-xbox: the game's main thread draws its frames itself (HALO3_XBOX_MAIN_THREAD_DRAWS=0: the render thread)\n" :
		"halo3-xbox: the game's render thread draws its frames (HALO3_XBOX_MAIN_THREAD_DRAWS=1: the main thread)\n");
	return draws;
}

/* the pager's block area and a larger console's blocks (below, after the scratch window) */
static void scratch_window_below(unsigned long window_begin);
static unsigned long pager_block_area(unsigned long window_begin, unsigned long bytes);
static void pager_large_pool(void);

static void reserve_pool(void)
{
	MM_STATISTICS statistics;
	unsigned long size, extra = 0, blocks = 0, block_base = 0;
	void *block = NULL;

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	pool_available_at_start = statistics.AvailablePages * 4096UL;
	pool_total_pages = statistics.TotalPhysicalPages;
	/* a console of 128 MB with HALO3_XBOX_LARGE_PAGING=1: its pool's window larger than its memory (nx_pager.c; the
	gathered pool and the emulator's unmanaged one take it, the others set it to 0) */
	pool_large_extra = xbox_pager_extra_large();
	/* a 128 MB console (or the emulator set to it): the pool from the upper
	64 MB, and all of the lower left to everything else */
	if (statistics.TotalPhysicalPages > 0x4000UL + 0x100UL && reserve_pool_high(statistics.TotalPhysicalPages))
	{
		pager_large_pool();
		return;
	}
	/* a kernel that manages 64 MB on a machine with more: the rest, directly */
	if (statistics.TotalPhysicalPages <= 0x4000UL + 0x100UL &&
		reserve_pool_above_kernel(statistics.TotalPhysicalPages, statistics.AvailablePages))
	{
		pager_large_pool();
		return;
	}
	/* a console of 64 MB: its cuts (above), then what is free once more */
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_SMALL");

		if (!(setting && setting[0] == '0'))
		{
			pool_small = 1;
			nx_print("halo3-xbox:   a console of 64 MB: the game's fixed sizes are cut (HALO3_XBOX_SMALL=0: as on a larger one)\n");
			release_for_small_console();
			memset(&statistics, 0, sizeof(statistics));
			statistics.Length = sizeof(statistics);
			MmQueryStatistics(&statistics);
			pool_available_at_start = statistics.AvailablePages * 4096UL;
		}
	}
	{
		/* what stays out of the pool, in megabytes: the console's default
		(xbox_memory.h), or HALO3_XBOX_POOL_MARGIN_MB for a run that trades
		the GPU's buffers for pool (the memory probe: xbox_runtime.c) */
		const char *setting = port_xbox_getenv("HALO3_XBOX_POOL_MARGIN_MB");
		unsigned long margin = pool_small ? XBOX_POOL_FREE_MARGIN_SMALL : XBOX_POOL_FREE_MARGIN;

		if (setting && setting[0] >= '1' && setting[0] <= '9')
			margin = strtoul(setting, NULL, 10) << (strtoul(setting, NULL, 10) < 1024 ? 20 : 10); /* (from 1024 on: KB) */
		size = pool_available_at_start > margin ? pool_available_at_start - margin : 0;
	}
	size &= ~(XBOX_POOL_GRANULE - 1UL);
	for (; size >= XBOX_POOL_MINIMUM; size -= XBOX_POOL_STEP)
	{
		block = MmAllocateContiguousMemoryEx(size, 0, XBOX_PHYSICAL_HIGHEST, XBOX_POOL_GRANULE, PAGE_READWRITE);
		if (block)
			break;
	}
	if (!block)
	{
		pool_failure = "no contiguous block large enough";
		return;
	}
	/* a console of 64 MB that pages: the window larger than the memory, the addresses above it empty for the tags,
	and an area below it, outside the pool, for the blocks the pager takes (nx_pager.c) */
	if (pool_small && (extra = xbox_pager_extra()) && !prepare_window(XBOX_WINDOW_END - extra, extra))
	{
		nx_print("halo3-xbox:   no page tables for the tags' paging: the pool without it\n");
		extra = 0;
	}
	scratch_window_below(XBOX_WINDOW_END - extra - size);
	if (extra && (blocks = xbox_pager_blocks()))
	{
		block_base = pager_block_area(XBOX_WINDOW_END - extra - size, blocks);
		if (!prepare_window(block_base, blocks))
		{
			nx_print("halo3-xbox:   no page tables for the pager's block area: the blocks stay in the pool\n");
			block_base = 0;
		}
	}
	{
		char text[160];

		snprintf(text, sizeof(text), "halo3-xbox:   %lu KB of %lu KB free taken at physical %08lx; mapping it at %08lx\n",
			size / 1024, pool_available_at_start / 1024, MmGetPhysicalAddress(block), XBOX_WINDOW_END - extra - size);
		nx_print(text);
	}
	if (!map_window(XBOX_WINDOW_END - extra - size, MmGetPhysicalAddress(block), size))
	{
		MmFreeContiguousMemory(block);
		return;
	}
	pool_physical_begin = MmGetPhysicalAddress(block);
	pool_size = size + extra;
	pool_extra = extra;
	pool_window_begin = XBOX_WINDOW_END - extra - size;
	if (extra)
		xbox_pager_pool(pool_window_begin, pool_physical_begin, size, extra, block_base);
}

/* the pool in the game's pool addresses (the window address less 0xA0000000) */
int xbox_pool_bounds(unsigned long *game_begin, unsigned long *game_end)
{
	if (!pool_size)
		return 0;
	*game_begin = XBOX_GAME_POOL_END - pool_size;
	*game_end = XBOX_GAME_POOL_END;
	return 1;
}

/* whether an address is in the pool's window, and its real physical address
there (what the GPU is given) */
int xbox_pool_contains(const void *address)
{
	unsigned long where = (unsigned long)address;

	return pool_size && where >= pool_window_begin && where < XBOX_WINDOW_END;
}

unsigned long xbox_pool_physical_address(const void *address)
{
	/* by the window's own page table entry: on a 128 MB console the pool may
	be scattered pages, with no single base (reserve_pool_high) */
	const unsigned long entry = *page_table_entry((unsigned long)address);

	/* (a tag page of a console of 64 MB that is on the disk, or the hole below the tags, has none; the page cache's
	processor part, when the cache is split, has the pager's frames, lent and never the GPU's: nx_pager.c) */
	if (!(entry & PAGE_PRESENT) || xbox_pager_gpu_refused((unsigned long)address))
		return 0;
	return (entry & 0xFFFFF000UL) | ((unsigned long)address & 0xFFFUL);
}

/* The game's copy of its shared state for the render thread, a page at a
time (c_restricted_memory::mirror_contents; the override of tu/blamlibxbox/
restricted_memory.cpp calls this in place of its copy).

After every pass of its main loop the game copies the whole shared region
of its state (3.4 MB in use of 4) into one of two mirrors, which the render
thread then draws from. On the Xbox 360 that is a millisecond; here it was
a fifth of the main thread's time in the main menu. Most of the region does
not change from one pass to the next, and the processor says which pages
did: it sets the dirty bit of a page's table entry at the first write
through it. The region and its mirrors are in the pool, whose page tables
are ours, so:

- the primary's dirty pages are found and their bits cleared; each is from
  then on stale in every mirror;
- the pages of this mirror that something wrote since its last copy are
  stale too (the game's own fix-ups after a copy, and whatever the render
  thread writes into its copy: a whole copy would have overwritten them);
- the stale pages are copied, this mirror's dirty bits cleared, and the
  translations of every page whose bit was cleared dropped (invlpg), so
  that the next write to any of these pages sets its bit again. (One page's
  translation at a time, not the whole of them by reloading CR3: the rest
  of the game's translations stay, and only the pages that changed are
  touched; the processor caches a dirty bit with the translation, and
  without the invlpg a page written again would not be seen.)

What does not go through a page table entry of ours is not seen: the disc
and hard disk drivers write a read's bytes by physical address. The game
loads a saved state only with the render thread halted: the override reports
that load (game_state_prepare_for_load, xbox_mirror_all_stale) and the next
copy of each mirror is whole. Any other read into the primary is reported
by the file layer (xbox_mirror_note_read: xbox_win32.c, nx_read_file_ex):
its pages are stale in every mirror, and an overlapped read's are marked
again at each copy for a few seconds, while the drive may still be
writing them. HALO3_XBOX_MIRROR_PAGES=0 copies the region whole every time,
as the game did. */
#define MIRROR_MAXIMUM 4
#define MIRROR_PAGE_MAXIMUM 1024
#define MIRROR_READS 8

static unsigned char mirror_stale[MIRROR_MAXIMUM][MIRROR_PAGE_MAXIMUM];
static int mirror_mode; /* 0: not asked yet, 1: by pages, 2: whole */
static unsigned long mirror_copies, mirror_pages_copied, mirror_pages_seen, mirror_whole, mirror_reads_seen;
static unsigned long long mirror_time, mirror_time_from;
static int mirror_log_by_reports;
/* HALO3_XBOX_MIRROR_CHECK=1: each copy by pages compared with its primary afterwards (a test) */
static int mirror_check;
static unsigned long mirror_checked, mirror_check_failures;

static void mirror_log(void);
/* the primary the last copy was of (the first page of the copy's page numbering, and its bytes) */
static unsigned long mirror_primary_page, mirror_primary_begin, mirror_primary_end;
/* overlapped reads into the primary that may still be under way: their pages, and until when */
static struct
{
	unsigned long first, last;
	unsigned long long until;
} mirror_reads[MIRROR_READS];

void xbox_mirror_all_stale(void)
{
	memset(mirror_stale, 1, sizeof(mirror_stale));
}

static void mirror_pages_stale(unsigned long first, unsigned long last)
{
	unsigned long page, other;

	for (page = first; page <= last && page < MIRROR_PAGE_MAXIMUM; page++)
		for (other = 0; other < MIRROR_MAXIMUM; other++)
			mirror_stale[other][page] = 1;
}

/* the file layer: a read into memory that may be the primary's (pending: an overlapped read the drive is still
writing) */
void xbox_mirror_note_read(const void *buffer, unsigned long bytes, int pending)
{
	const unsigned long begin = (unsigned long)buffer, end = begin + bytes;
	unsigned long first, last;

	if (!bytes || end <= mirror_primary_begin || begin >= mirror_primary_end)
		return;
	first = ((begin > mirror_primary_begin ? begin : mirror_primary_begin) >> 12) - mirror_primary_page;
	last = (((end < mirror_primary_end ? end : mirror_primary_end) - 1) >> 12) - mirror_primary_page;
	mirror_pages_stale(first, last);
	mirror_reads_seen++;
	if (pending)
	{
		const unsigned long long now = KeQueryPerformanceCounter();
		int slot, chosen = 0;

		/* a free slot, or the one that ends first (in the processor's cycles, which the clock counts) */
		for (slot = 0; slot < MIRROR_READS; slot++)
		{
			if (mirror_reads[slot].until < now)
			{
				chosen = slot;
				break;
			}
			if (mirror_reads[slot].until < mirror_reads[chosen].until)
				chosen = slot;
		}
		mirror_reads[chosen].first = first;
		mirror_reads[chosen].last = last;
		mirror_reads[chosen].until = now + 5ULL * KeQueryPerformanceFrequency();
	}
}

void xbox_mirror_copy(void *mirror, const void *primary, unsigned long size, unsigned long mirror_index)
{
	const unsigned long from = (unsigned long)primary, to = (unsigned long)mirror;
	/* The region need not start on a page (the game's is at 0xE80 of one), but a mirror lies a whole number of pages
	from its primary, so a page of the one is a page of the other: the pages are counted from the one the region
	starts in, and of the first and the last only the region's own bytes are copied (their other bytes are a
	neighbouring region's; a write there only marks the page for nothing). */
	const unsigned long first_page = from >> 12, shift = to - from;
	const unsigned long pages = size ? ((from + size + 4095) >> 12) - first_page : 0;
	/* (the processor's cycle count: no division here; mirror_log scales it) */
	const unsigned long long started = KeQueryPerformanceCounter();
	unsigned long page;
	int by_pages;

	if (!mirror_mode)
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_MIRROR_PAGES");

		/* (ab: whole in an A/B run's phase A, by pages in phase B) */
		mirror_mode = setting && setting[0] == '0' ? 2 : setting && setting[0] == 'a' ? 3 : 1;
		setting = port_xbox_getenv("HALO3_XBOX_MIRROR_CHECK");
		mirror_check = setting && setting[0] == '1';
		xbox_mirror_all_stale();
		mirror_time_from = started;
	}
	by_pages = mirror_mode == 1 || (mirror_mode == 3 && nx_ab_phase);
	{
		/* (whole copies keep no account of stale pages: the first copy by pages after them is whole) */
		static int last_by_pages = 1;

		if (by_pages && !last_by_pages)
			xbox_mirror_all_stale();
		last_by_pages = by_pages;
	}
	if (mirror_primary_page != first_page || mirror_primary_begin != from || mirror_primary_end != from + size)
	{
		/* (another region, or the same at another size: what was noted against the last numbering is void) */
		if (mirror_primary_end)
			xbox_mirror_all_stale();
		mirror_primary_page = first_page;
		mirror_primary_begin = from;
		mirror_primary_end = from + size;
		memset(mirror_reads, 0, sizeof(mirror_reads));
	}
	{
		int slot;

		for (slot = 0; slot < MIRROR_READS; slot++)
			if (mirror_reads[slot].until >= started)
				mirror_pages_stale(mirror_reads[slot].first, mirror_reads[slot].last);
	}
	if (!by_pages || !size || mirror_index >= MIRROR_MAXIMUM || pages > MIRROR_PAGE_MAXIMUM || (shift & 4095) ||
		!xbox_pool_contains(primary) || !xbox_pool_contains((const char *)primary + size - 1) ||
		!xbox_pool_contains(mirror) || !xbox_pool_contains((const char *)mirror + size - 1))
	{
		static int said;

		if (!said && by_pages)
		{
			char text[200];

			said = 1;
			snprintf(text, sizeof(text), "halo3-xbox: game state mirror: copied whole (not by pages): primary %08lx, mirror %lu at %08lx, %lu bytes; "
				"directory entries %08lx and %08lx; the pool's window is from %08lx\n", from, mirror_index, to, size,
				*page_directory_entry(from), *page_directory_entry(to), pool_window_begin);
			nx_log_quiet(text);
		}
		memcpy(mirror, primary, size);
		mirror_whole++;
	}
	else
	{
		for (page = 0; page < pages; page++)
		{
			const unsigned long address = (first_page + page) << 12;
			volatile unsigned long *entry = page_table_entry(address);

			if (*entry & PAGE_DIRTY)
			{
				unsigned long other;

				__sync_fetch_and_and(entry, ~PAGE_DIRTY);
				flush_translation(address);
				for (other = 0; other < MIRROR_MAXIMUM; other++)
					mirror_stale[other][page] = 1;
			}
			if (*page_table_entry(address + shift) & PAGE_DIRTY)
				mirror_stale[mirror_index][page] = 1;
		}
		for (page = 0; page < pages; )
		{
			unsigned long first, begin, end;

			if (!mirror_stale[mirror_index][page])
			{
				page++;
				continue;
			}
			first = page;
			while (page < pages && mirror_stale[mirror_index][page])
				mirror_stale[mirror_index][page++] = 0;
			begin = (first_page + first) << 12;
			end = (first_page + page) << 12;
			if (begin < from)
				begin = from;
			if (end > from + size)
				end = from + size;
			nx_copy_pages((void *)(begin + shift), (const void *)begin, end - begin);
			mirror_pages_copied += page - first;
		}
		{
			static int said_way;
			unsigned long costs[3];
			int way;

			if (!said_way && (way = nx_copy_pages_way(costs)) >= 0)
			{
				static const char *const names[3] = { "past the caches", "through the registers", "by string" };
				char text[200];

				said_way = 1;
				snprintf(text, sizeof(text), "halo3-xbox: page copies: %lu cycles a KB past the caches, %lu through the registers, "
					"%lu by string; from now on %s\n", costs[0], costs[1], costs[2], names[way]);
				nx_log_quiet(text);
			}
		}
		if (mirror_check)
		{
			/* HALO3_XBOX_MIRROR_CHECK=1: the test of the whole scheme. Right after its copy a mirror must equal its
			primary (the game's fix-ups to the copy come after this returns); a page that differs is a write the dirty
			bits did not show. */
			unsigned long differing = 0, first_differing = 0;

			for (page = 0; page < pages; page++)
			{
				unsigned long begin = (first_page + page) << 12, end = begin + 4096;

				if (begin < from)
					begin = from;
				if (end > from + size)
					end = from + size;
				if (memcmp((const void *)(begin + shift), (const void *)begin, end - begin))
				{
					if (!differing++)
						first_differing = page;
				}
			}
			mirror_checked++;
			if (differing)
			{
				mirror_check_failures++;
				if (mirror_check_failures <= 20)
				{
					char text[200];

					snprintf(text, sizeof(text), "halo3-xbox: game state mirror CHECK: %lu pages of mirror %lu differ from the primary after a copy "
						"(the first: page %lu, %08lx)\n", differing, mirror_index, first_differing, (first_page + first_differing) << 12);
					nx_log_quiet(text);
				}
			}
		}
		/* this mirror's pages written since its last copy (by the copy just made, by the fix-ups after the last one,
		by the render thread): their bits cleared and their translations dropped */
		for (page = 0; page < pages; page++)
		{
			const unsigned long address = ((first_page + page) << 12) + shift;
			volatile unsigned long *entry = page_table_entry(address);

			if (*entry & PAGE_DIRTY)
			{
				__sync_fetch_and_and(entry, ~PAGE_DIRTY);
				flush_translation(address);
			}
		}
		mirror_pages_seen += pages;
	}
	mirror_time += KeQueryPerformanceCounter() - started;
	if (++mirror_copies == 1000 && !mirror_log_by_reports)
		mirror_log();
}

/* the copies' line, since the last: every thousand copies, or at each of the profiler's reports once it calls this */
void xbox_mirror_log_statistics(void)
{
	mirror_log_by_reports = 1;
	mirror_log();
}

static void mirror_log(void)
{
	/* (the times are the processor's cycles: KeQueryPerformanceCounter) */
	const unsigned long long now = KeQueryPerformanceCounter(), frequency = KeQueryPerformanceFrequency();
	const unsigned long long copying_microseconds = frequency ? mirror_time * 1000000ULL / frequency : 0;
	char text[300];

	if (!mirror_copies || !frequency)
		return;
	snprintf(text, sizeof(text), "halo3-xbox: game state mirror: %lu copies in %lu ms, %lu of them whole; of the others' %lu pages, %lu copied; "
		"%lu us a copy, %lu ms of copying in all; %lu reads into the primary",
		mirror_copies, (unsigned long)((now - mirror_time_from) * 1000ULL / frequency), mirror_whole, mirror_pages_seen,
		mirror_pages_copied, (unsigned long)(copying_microseconds / mirror_copies), (unsigned long)(copying_microseconds / 1000),
		mirror_reads_seen);
	if (mirror_check)
		snprintf(text + strlen(text), sizeof(text) - strlen(text), "; checked %lu copies by pages, %lu with differences in all",
			mirror_checked, mirror_check_failures);
	strcat(text, "\n");
	nx_log_quiet(text);
	mirror_copies = mirror_whole = mirror_pages_seen = mirror_pages_copied = mirror_reads_seen = 0;
	mirror_time = 0;
	mirror_time_from = now;
}

/* whether the pool is scattered pages rather than one physical run: a range
of it is then not one run for the GPU either */
int xbox_pool_is_scattered(void)
{
	return pool_scattered;
}

/* The end of the memory the GPU's window must reach (nx_gpu.c): the first
64 MB less its last pages, which are the kernel's; with the pool above 64 MB,
the pool's end, since the game's vertex buffers and textures are in it and
the GPU reads them where they are. */
unsigned long xbox_gpu_memory_top(void)
{
	if (pool_size && pool_outside == 1)
		return UPPER_MEMORY_BEGIN + UPPER_MEMORY_TAKEN;
	if (pool_size && pool_high_kilobytes)
		return UPPER_MEMORY_END - 0x5000UL;
	return XBOX_PHYSICAL_HIGHEST + 1UL;
}

/* whether the pool is (at least half) memory above 64 MB, so that the lower
64 MB is left to everything else: the renderer's texture cache can be large */
int xbox_pool_leaves_low_memory(void)
{
	return pool_size && (pool_outside || pool_high_kilobytes >= (pool_size - pool_extra) / 2048UL);
}

/* the steps of a map's tag load (the override of cache_files.cpp calls
this): a load that fails ends in the game's "disc unreadable" exit, which
says nothing of which step it was */
void xbox_tags_log(const char *step, unsigned long a, unsigned long b)
{
	char text[200];

	snprintf(text, sizeof(text), "halo3-xbox: tags: %s: %08lx, %08lx\n", step, a, b);
	nx_print(text);
	/* a map's tags: the pass of the main loop that reads them is a load, not a stall (nx_stall.c) */
	if (!strncmp(step, "memory for the tags", 19))
		xbox_stall_load();
}

/* A map's necessary resources do not fit the page cache (the override of
tag_resource_cache_external_access.cpp calls this when the cache cannot be
sized even without the optional pages). The game does not check: it starts
the level and reads through a null pointer a moment later, which on the
console looked like a crash with an address. This says what happened, on
the screen and in the log, and holds the thread. */
/* (the block the game last took for a map's resources: the pool's sixth stage, noted by xbox_pool_log) */
static unsigned long resources_room;

extern long xbox_page_cache_refusals(void); /* tag_resource_cache_paging.cpp */

/* the end of both reports below: they stay to be read, and START leaves (they asked for the console's reset) */
static void leave_on_start(void)
{
	port_input_gamepad pad;
	unsigned long user;

	nx_log_flush();
	for (;; Sleep(50))
		for (user = 0; user < 4; user++)
			if (port_input_hardware_state(user, &pad, user == 0) && (pad.buttons & PORT_XINPUT_START))
				nx_exit_to_launcher();
}

void xbox_map_does_not_fit(unsigned long necessary, unsigned long room)
{
	char text[400];

	/* (the cache's own window is what it last grew to, not what it may have; the graphics chip's pages have the memory's
	part of it alone) */
	if (resources_room > room && !xbox_page_cache_refusals())
		room = resources_room;

	snprintf(text, sizeof(text), "\nhalo3-xbox: THIS MAP DOES NOT FIT IN MEMORY YET.\n"
		"Its resources need %lu MB at once; the console has %lu MB for them.\n"
		"Nothing is wrong with the disc or the console: the map must be cut down further\n"
		"(port/xbox/tools/h3x_resources.py). Press START to leave.\n",
		(necessary + 1048575UL) >> 20, room >> 20);
	nx_watchdog_quiet();
	nx_gpu_show_console();
	nx_print(text);
	if (pool_summary[0])
	{
		nx_print("halo3-xbox: ");
		nx_print(pool_summary);
		nx_print("\n");
	}
	/* (the page cache split's pages for the GPU that found no memory: nx_pager.c) */
	xbox_pager_split_report(text, sizeof(text));
	if (text[0])
		nx_print(text);
	leave_on_start();
}

/* A map whose tags the pool has no room for (the override of cache_files.cpp calls this when the pool refuses
them): the game went on to report an unreadable disc and left. On a console of 64 MB that is every level today:
Valhalla's tags are 18 MB of a pool of 35, of which the game's fixed blocks take 22. */
void xbox_tags_do_not_fit(unsigned long tags, unsigned long room)
{
	char text[400];

	snprintf(text, sizeof(text), "\nhalo3-xbox: THIS MAP DOES NOT FIT IN MEMORY YET.\n"
		"Its tags need %lu MB; the console has %lu MB left for them and the map's resources.\n"
		"Nothing is wrong with the disc or the console. Press START to leave.\n",
		(tags + 1048575UL) >> 20, room >> 20);
	nx_watchdog_quiet();
	nx_gpu_show_console();
	nx_print(text);
	if (pool_summary[0])
	{
		nx_print("halo3-xbox: ");
		nx_print(pool_summary);
		nx_print("\n");
	}
	leave_on_start();
}

/* The page cache against the block the pool gave it (the override of tag_resource_cache_external_access.cpp calls
this each time the cache is sized). On the first tester's console the pool's last stage had 128 KB left, the game
"sized" its page cache to 19 MB all the same, and hung. (The cache's window is up to 212 KB more than the block on
the emulator: hence the allowance.) */
void xbox_page_cache_check(unsigned long necessary, unsigned long holds)
{
	if (resources_room && holds > resources_room + 0x400000UL)
		xbox_map_does_not_fit(necessary, resources_room);
}

/* the game's blocks from the pool, as they are carved (the override of
physical_memory_map.cpp calls this): the size, the flags (4 = from the
stage's end), which stage and what it has left, and who asked. A block the
pool cannot give is the line to look for: the game does not check. */
void xbox_pool_log(unsigned long size, unsigned long flags, void *result, long stage, unsigned long stage_begin,
	unsigned long stage_end, void *caller)
{
	/* (the last one, the current map's: the largest ever, as this was, kept the main menu's 9 MB for a level after
	it, and its message said so for a level that had 1.8 MB) */
	if (stage == 6 && result)
	{
		resources_room = size;
		xbox_census_cache(result, size);
	}
	static unsigned long given;
	char text[320];

	if (result)
		given += size;
	snprintf(text, sizeof(text), "halo3-xbox: pool: %lu KB %s (flags %lx, stage %ld) from %08lx; %lu KB given so far, %lu KB left in "
		"the stage", size / 1024, result ? "given" : "REFUSED: the pool is too small", flags, stage, (unsigned long)caller,
		given / 1024, (stage_end - stage_begin) / 1024);
	/* a megabyte or more, or a refusal: who is behind it (the direct caller
	is often a shared allocator object) */
	if (!result || size >= 0x100000UL)
	{
		strcat(text, "; stack:");
		nx_stack_addresses(text + strlen(text), sizeof(text) - strlen(text) - 2, 8);
	}
	strcat(text, "\n");
	nx_print(text);
}

/* the Xbox 360's "optional cache" pool, of which the console makes only the
map copy buffer's worth (the override of async_xoverlapped_memory.cpp) */
void xbox_optional_cache_declined(unsigned long asked, unsigned long made)
{
	char text[160];

	snprintf(text, sizeof(text), "halo3-xbox: optional cache: the game asked for a pool of %lu KB; the console makes %lu KB "
		"(the map copy's buffer)\n", asked / 1024, made / 1024);
	nx_print(text);
}

/* ---------- the scratch window

Sixteen megabytes of addresses, below the pool's window, that all map ONE
page of memory, readable and writable: memory for things the game insists
on having but the console never uses. The game's render surfaces are the
case (the override of rasterizer_render_targets.cpp): a dozen screen-sized
Xbox 360 targets, megabytes each, that the console's renderer never draws
to. A surface there can be locked, read and written within its size
without a fault and without costing more than the page and its one page
table (which all four directory entries share). What is read back is
whatever was last written anywhere in the window. */

#define SCRATCH_WINDOW_BASE_DEFAULT 0xB8000000UL
/* (moved below the pager's addresses by the large paging, whose pool window covers its usual place) */
static unsigned long scratch_window_base = SCRATCH_WINDOW_BASE_DEFAULT;
#define SCRATCH_WINDOW_BASE scratch_window_base
#define SCRATCH_WINDOW_BYTES 0x01000000UL

/* (a pool window that reaches into the scratch window: that one's page table would take the place of the pool's own) */
static void scratch_window_below(unsigned long window_begin)
{
	window_begin &= ~0x3FFFFFUL;
	if (window_begin < scratch_window_base + SCRATCH_WINDOW_BYTES)
		scratch_window_base = window_begin - SCRATCH_WINDOW_BYTES;
}

/* The pager's block area (nx_pager.c): below the pool's window, in page directory entries of its own (none shared
with the window's), and below the scratch window where the two would meet. */
static unsigned long pager_block_area(unsigned long window_begin, unsigned long bytes)
{
	unsigned long top = window_begin & ~0x3FFFFFUL;

	if (top > SCRATCH_WINDOW_BASE && top - bytes < SCRATCH_WINDOW_BASE + SCRATCH_WINDOW_BYTES)
		top = SCRATCH_WINDOW_BASE;
	return top - bytes;
}

/* A larger console's pool (upper memory): the pager's block area alone, for the processor-only blocks it moves out
of the pool (HALO3_XBOX_PAGED_BLOCKS=0: none); the tags are not paged there. */
static void pager_large_pool(void)
{
	const unsigned long blocks = xbox_pager_blocks_large();
	unsigned long base;

	if (!pool_size)
		return;
	/* The large paging (nx_pager.c, HALO3_XBOX_LARGE_PAGING=1): the window has pool_large_extra empty addresses above
	the memory, which end at its top; below it, 4 MB for the pager's view of a frame, then the block area; the scratch
	window below those. The pool's memory no longer ends at the window's end, so this must not fail: lower places are
	tried. */
	if (pool_large_extra)
	{
		const unsigned long area = blocks + 0x400000UL;
		int attempt;
		char text[200];

		base = pager_block_area(pool_window_begin, area);
		for (attempt = 0; attempt < 16 && !prepare_window(base, area); attempt++)
			base -= 0x400000UL;
		if (attempt == 16)
		{
			nx_print("halo3-xbox: THE LARGE PAGING FOUND NO ADDRESSES FOR ITS VIEW: reset the console and turn "
				"HALO3_XBOX_LARGE_PAGING off\n");
			for (;;)
				Sleep(1000);
		}
		pool_extra = pool_large_extra;
		pool_size += pool_large_extra;
		scratch_window_base = base - SCRATCH_WINDOW_BYTES;
		snprintf(text, sizeof(text), "halo3-xbox:   the large paging: %lu KB of addresses at %08lx-%08lx above the pool's "
			"memory; the pager's view and blocks at %08lx; the scratch window at %08lx\n", pool_extra / 1024,
			XBOX_WINDOW_END - pool_extra, XBOX_WINDOW_END - 1, base, scratch_window_base);
		nx_print(text);
		xbox_pager_temp_area(base);
		xbox_pager_pool(pool_window_begin, 0, pool_size - pool_extra, pool_extra, blocks ? base + 0x400000UL : 0);
		return;
	}
	if (!blocks)
		return;
	base = pager_block_area(pool_window_begin, blocks);
	if (!prepare_window(base, blocks))
	{
		nx_print("halo3-xbox:   no page tables for the pager's block area: the blocks stay in the pool\n");
		return;
	}
	xbox_pager_pool(pool_window_begin, 0, pool_size, 0, base);
}

/* whether an address is on the scratch window: memory that is not there */
int xbox_scratch_contains(const void *address)
{
	return (unsigned long)address >= SCRATCH_WINDOW_BASE && (unsigned long)address < SCRATCH_WINDOW_BASE + SCRATCH_WINDOW_BYTES;
}

void *xbox_scratch_window(unsigned long size)
{
	static int state; /* 0 not made yet, 1 ready, -1 not available */
	static unsigned long largest;
	char text[160];

	if (!size)
		return NULL;
	if (!state)
	{
		unsigned long address, *table;
		void *page;
		int index;

		state = -1;
		for (address = SCRATCH_WINDOW_BASE; address < SCRATCH_WINDOW_BASE + SCRATCH_WINDOW_BYTES; address += 0x400000UL)
		{
			if (!window_entry_free(address))
			{
				nx_print("halo3-xbox: no scratch window: its address range is in use by the kernel\n");
				return NULL;
			}
		}
		page = MmAllocateContiguousMemoryEx(4096, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
		table = MmAllocateContiguousMemoryEx(4096, 0, XBOX_PHYSICAL_HIGHEST, 4096, PAGE_READWRITE);
		if (!page || !table)
		{
			nx_print("halo3-xbox: no scratch window: no memory for its two pages\n");
			return NULL;
		}
		memset(page, 0, 4096);
		for (index = 0; index < 1024; index++)
			table[index] = MmGetPhysicalAddress(page) | PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED | PAGE_DIRTY;
		for (address = SCRATCH_WINDOW_BASE; address < SCRATCH_WINDOW_BASE + SCRATCH_WINDOW_BYTES; address += 0x400000UL)
		{
			*page_directory_entry(address) = MmGetPhysicalAddress(table) | PAGE_PRESENT | PAGE_WRITABLE | PAGE_ACCESSED |
				PAGE_OURS;
			flush_translation((unsigned long)page_table_entry(address));
		}
		*(volatile unsigned long *)SCRATCH_WINDOW_BASE = 0x53435248UL;
		if (*(volatile unsigned long *)(SCRATCH_WINDOW_BASE + SCRATCH_WINDOW_BYTES - 4096) != 0x53435248UL)
		{
			nx_print("halo3-xbox: no scratch window: its pages do not map (page tables not taken)\n");
			return NULL;
		}
		*(volatile unsigned long *)SCRATCH_WINDOW_BASE = 0;
		state = 1;
		snprintf(text, sizeof(text), "halo3-xbox: scratch window at %08lx-%08lx on one page (physical %08lx)\n", SCRATCH_WINDOW_BASE,
			SCRATCH_WINDOW_BASE + SCRATCH_WINDOW_BYTES - 1, (unsigned long)MmGetPhysicalAddress(page));
		nx_print(text);
	}
	if (state != 1)
		return NULL;
	if (size > SCRATCH_WINDOW_BYTES)
	{
		snprintf(text, sizeof(text), "halo3-xbox: %lu KB asked of the scratch window, which is %lu KB: real memory instead\n",
			size / 1024, SCRATCH_WINDOW_BYTES / 1024);
		nx_print(text);
		return NULL;
	}
	if (size > largest)
	{
		largest = size;
		snprintf(text, sizeof(text), "halo3-xbox: scratch window: a surface of %lu KB (the largest so far)\n", size / 1024);
		nx_print(text);
	}
	return (void *)SCRATCH_WINDOW_BASE;
}

/* which 64 KB pieces of a range are taken, as spans */
static void report_taken(unsigned long address, unsigned long size)
{
	enum { PIECE = 0x10000 };
	unsigned long piece, span_start = 0, spans = 0;
	int in_span = 0;
	char text[128];

	for (piece = address & ~(PIECE - 1UL); piece < address + size + PIECE; piece += PIECE)
	{
		int taken = 0;

		if (piece < address + size)
		{
			void *probe = MmAllocateContiguousMemoryEx(PIECE, piece, piece + PIECE - 1, 4096, PAGE_READWRITE);

			taken = probe == NULL;
			if (probe)
				MmFreeContiguousMemory(probe);
		}
		if (taken && !in_span)
		{
			span_start = piece;
			in_span = 1;
		}
		else if (!taken && in_span)
		{
			in_span = 0;
			if (spans++ < 8)
			{
				snprintf(text, sizeof(text), "halo3-xbox:   taken: %08lx-%08lx (%lu KB)\n", span_start, piece - 1,
					(piece - span_start) / 1024);
				nx_print(text);
			}
		}
	}
	snprintf(text, sizeof(text), "halo3-xbox:   %lu taken span(s) in %08lx-%08lx\n", spans, address, address + size - 1);
	nx_print(text);
}

/* the start-up's report: the pool, or why there is none */
static void report_pool(void)
{
	char text[224];

	snprintf(text, sizeof(text), "halo3-xbox: the console has %lu MB (%lu pages), %lu KB free at start-up\n",
		pool_total_pages / 256, pool_total_pages, pool_available_at_start / 1024);
	nx_print(text);
	if (pool_size && pool_outside == 1)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pool %lu KB mapped at %08lx-%08lx: %lu KB of the kernel's own memory "
			"(physical %08lx), then %lu KB above the 64 MB the kernel manages (physical %08lx); %lu KB of the kernel's "
			"free memory stays outside it\n", pool_size / 1024, pool_window_begin, XBOX_WINDOW_END - 1, pool_low_size / 1024,
			pool_low_physical, (pool_size - pool_low_size) / 1024, pool_physical_begin,
			(pool_available_at_start - pool_low_size) / 1024);
		nx_print(text);
		return;
	}
	if (pool_total_pages <= 0x4000UL + 0x100UL && !pool_outside)
		nx_print(pool_small ? "halo3-xbox: 64 MB: the main menu fits when it is the cut-down one (port/xbox/SMALL_CONSOLE.md); a level's "
			"map does not yet: for a game, set the emulator's memory to 128 MB (or use a 128 MB console)\n" :
			"halo3-xbox: 64 MB: THE RETAIL MAPS DO NOT FIT YET. Until the memory cuts and the map converter are done, "
			"set the emulator's memory to 128 MB (or use a 128 MB console)\n");
	if (pool_size && pool_scattered)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pool %lu KB of scattered pages (virtual memory at %08lx, %lu KB of it above 64 MB), "
			"mapped at %08lx-%08lx\n", pool_size / 1024, pool_virtual_begin, pool_high_kilobytes, pool_window_begin,
			XBOX_WINDOW_END - 1);
		nx_print(text);
		return;
	}
	if (pool_size && pool_joined)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pool %lu KB mapped at %08lx-%08lx\n", pool_size / 1024, pool_window_begin,
			XBOX_WINDOW_END - 1);
		nx_print(text);
		nx_print("halo3-xbox: ");
		nx_print(pool_summary);
		nx_print("\n");
		return;
	}
	if (pool_size)
	{
		snprintf(text, sizeof(text), "halo3-xbox: pool %lu KB at physical %08lx, mapped at %08lx-%08lx "
			"(%lu KB were free, %lu KB left)\n", (pool_size - pool_extra) / 1024, pool_physical_begin, pool_window_begin,
			XBOX_WINDOW_END - 1, pool_available_at_start / 1024, (pool_available_at_start - (pool_size - pool_extra)) / 1024);
		nx_print(text);
		return;
	}
	snprintf(text, sizeof(text), "halo3-xbox: no pool of at least %lu KB (%lu KB free): %s\n", XBOX_POOL_MINIMUM / 1024,
		pool_available_at_start / 1024, pool_failure ? pool_failure : "unknown");
	nx_print(text);
	if (pool_failure && !strcmp(pool_failure, "the 360's window range is in use by the kernel"))
	{
		unsigned long address;

		for (address = XBOX_WINDOW_END - 0x04000000UL; address < XBOX_WINDOW_END; address += 0x400000UL)
		{
			snprintf(text, sizeof(text), "halo3-xbox:   page directory entry for %08lx: %08lx\n", address,
				*page_directory_entry(address));
			nx_print(text);
		}
	}
}

/* BACK and both sticks held (nx_input.c): the text console instead of the game, with the memory's state. The game's
drawing parks; reset the console after. */
void xbox_show_memory_report(void)
{
	static volatile long shown;
	unsigned long refusals, largest;
	char text[200];

	if (__atomic_exchange_n(&shown, 1, __ATOMIC_ACQUIRE))
		return;
	nx_gpu_show_console();
	nx_physical_refusals(&refusals, &largest);
	snprintf(text, sizeof(text), "\nhalo3-xbox: MEMORY (BACK and both sticks): contiguous memory refused %lu times (the largest "
		"%lu KB)\n", refusals, largest / 1024);
	nx_print(text);
	if (pool_summary[0])
	{
		nx_print("halo3-xbox: ");
		nx_print(pool_summary);
		nx_print("\n");
	}
	nx_report_memory("now");
	/* (the page cache split's pages for the GPU that found no memory: nx_pager.c) */
	xbox_pager_split_report(text, sizeof(text));
	if (text[0])
		nx_print(text);
	nx_report_sse_fixups();
	xbox_stall_report();
	nx_print("halo3-xbox: the game is stopped; reset the console\n");
}

/* contiguous memory nx_physical_alloc could not give: how often, and the largest (the crash screen prints them) */
static unsigned long physical_refusals, physical_refused_largest;

void nx_physical_refusals(unsigned long *count, unsigned long *largest)
{
	*count = physical_refusals;
	*largest = physical_refused_largest;
}

/* the pool's summary (reserve_pool_gathered), or "" */
const char *xbox_pool_summary(void)
{
	return pool_summary;
}

/* (h3_fpscounter.py) the frame counter's memory, in bytes: the console's (the kernel's pages, and on a console of
128 MB whose kernel keeps to 64 MB the memory above them the pool took) and what is free (the kernel's free
pages: the pool is the game's from the start) */
void xbox_memory_numbers(unsigned long *total, unsigned long *free_bytes)
{
	MM_STATISTICS statistics;

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	*total = statistics.TotalPhysicalPages * 4096UL;
	if (statistics.TotalPhysicalPages <= 0x4000UL + 0x100UL)
		*total += pool_high_kilobytes * 1024UL;
	*free_bytes = statistics.AvailablePages * 4096UL;
}

void *nx_physical_alloc(unsigned long size, unsigned long physical_address, unsigned long alignment,
	unsigned long protect)
{
	/* (below the GPU's DMA windows' limit, pbkit's MAXRAM: on a 128 MB
	console the top of the low 64 MB is ordinary memory the kernel would
	hand out, beyond the windows) */
	ULONG_PTR lowest = 0, highest = HIGH_MEMORY_BASE - GPU_RESERVED_TOP - 1;

	void *memory = NULL;

	if (physical_address != 0xffffffffUL)
	{
		lowest = physical_address;
		highest = physical_address + size - 1;
	}
	/* the kernel allocates pages: an alignment below a page (Direct3D's 128
	bytes) is a page's, and a power of two */
	if (alignment < 4096)
		alignment = 4096;
	/* the top 64 MB first at 720p, the low 64 MB when it is full */
	if (physical_address == 0xffffffffUL && high_memory_placement)
		memory = MmAllocateContiguousMemoryEx(size, HIGH_MEMORY_BASE, HIGH_MEMORY_END - GPU_RESERVED_TOP - 1, alignment,
			protect);
	if (!memory)
		memory = MmAllocateContiguousMemoryEx(size, lowest, highest, alignment, protect);
	/* A kernel that manages all 128 MB (the tester's Cerbios console, 2026-11-30): the pool gathered nearly all of the
	low 64 MB, and the game's own buffers (decals, the particle queue: 64 KB to a few hundred) found no block there
	and were written through null pointers. When the GPU's window reaches the top 64 MB (a pool there:
	xbox_gpu_memory_top), they come from there. */
	if (!memory && physical_address == 0xffffffffUL && xbox_gpu_memory_top() > HIGH_MEMORY_BASE)
		memory = MmAllocateContiguousMemoryEx(size, HIGH_MEMORY_BASE, xbox_gpu_memory_top() - 1, alignment, protect);
	if (!memory)
	{
		physical_refusals++;
		if (size > physical_refused_largest)
			physical_refused_largest = size;
	}
	if (size >= 0x100000)
	{
		char text[128];

		snprintf(text, sizeof(text), "halo3-xbox: %lu KB of contiguous memory at %p\n", size / 1024, memory);
		nx_print(text);
		nx_report_memory("now");
	}
	if (!memory)
	{
		char text[160];

		snprintf(text, sizeof(text), "halo3-xbox: MmAllocateContiguousMemoryEx(%lu bytes, %08lx-%08lx, align %lu, protect %lx) failed\n",
			size, lowest, highest, alignment, protect);
		nx_print(text);
		nx_report_memory("now");
	}
	return memory;
}

void nx_physical_free(void *address)
{
	if (address)
		MmFreeContiguousMemory(address);
}

unsigned long nx_query_protect(const void *address)
{
	return MmQueryAddressProtect((PVOID)address);
}

void nx_set_protect(void *address, unsigned long size, unsigned long protect)
{
	MmSetAddressProtect(address, size, protect);
}

int nx_virtual_protect(void *address, unsigned long size, unsigned long protect, unsigned long *old_protect)
{
	PVOID base = address;
	SIZE_T region = size;
	ULONG old = 0;
	NTSTATUS status = NtProtectVirtualMemory(&base, &region, protect, &old);

	if (old_protect)
		*old_protect = old;
	return NT_SUCCESS(status);
}

void nx_memory_status(unsigned long *total_bytes, unsigned long *available_bytes)
{
	MM_STATISTICS statistics;

	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	*total_bytes = statistics.TotalPhysicalPages * 4096UL;
	*available_bytes = statistics.AvailablePages * 4096UL;
}

/* ---------- asynchronous file I/O

An OVERLAPPED starts with the IO_STATUS_BLOCK the kernel fills (Internal,
InternalHigh), then the offset. Each request gets an event the kernel
signals when it completes; the requesting thread's next alertable wait
runs the completion routines of its finished requests, as the XAPI's did
(the kernel queues those as APCs of the caller's mode, which the wait
functions here do not rely on). */

struct overlapped_layout
{
	IO_STATUS_BLOCK status;
	unsigned long offset;
	unsigned long offset_high;
	void *event;
};

typedef void (__stdcall *completion_routine)(unsigned long error, unsigned long transferred, void *overlapped);

#define MAXIMUM_PENDING_REQUESTS 64

struct pending_request
{
	int used;
	PKTHREAD thread;
	HANDLE event;
	struct overlapped_layout *overlapped;
	completion_routine routine;
	unsigned long started;
	HANDLE flush_file; /* flushed before the completion runs, or NULL */
};

static struct pending_request pending_requests[MAXIMUM_PENDING_REQUESTS];
static RTL_CRITICAL_SECTION pending_lock;
static int pending_lock_ready;
static int io_reports;

static void pending_lock_initialize(void)
{
	if (!pending_lock_ready)
	{
		RtlInitializeCriticalSection(&pending_lock);
		pending_lock_ready = 1;
	}
}

static void pending_lock_enter(void)
{
	if (!pending_lock_ready)
	{
		RtlInitializeCriticalSection(&pending_lock);
		pending_lock_ready = 1;
	}
	RtlEnterCriticalSection(&pending_lock);
}

static void pending_lock_leave(void)
{
	RtlLeaveCriticalSection(&pending_lock);
}

static struct pending_request *pending_request_new(struct overlapped_layout *overlapped, completion_routine routine,
	HANDLE flush_file)
{
	int index;

	pending_lock_enter();
	for (index = 0; index < MAXIMUM_PENDING_REQUESTS; index++)
	{
		struct pending_request *request = &pending_requests[index];

		if (!request->used)
		{
			if (!request->event)
				request->event = CreateEventA(NULL, TRUE, FALSE, NULL);
			if (!request->event)
				break;
			ResetEvent(request->event);
			request->used = 1;
			request->thread = KeGetCurrentThread();
			request->overlapped = overlapped;
			request->routine = routine;
			request->flush_file = flush_file;
			request->started = GetTickCount();
			pending_lock_leave();
			return request;
		}
	}
	pending_lock_leave();
	return NULL;
}

static int io_started(struct pending_request *request, NTSTATUS status)
{
	if (io_reports < 4)
	{
		char text[80];

		io_reports++;
		snprintf(text, sizeof(text), "halo3-xbox: NtReadFile/NtWriteFile: status %08lx\n", (unsigned long)status);
		nx_print(text);
	}
	if (NT_SUCCESS(status) || status == STATUS_PENDING)
		return 1;
	pending_lock_enter();
	request->used = 0;
	pending_lock_leave();
	SetLastError(RtlNtStatusToDosError(status));
	return 0;
}

int nx_read_file_ex(void *file, void *buffer, unsigned long size, void *overlapped, void *completion)
{
	struct overlapped_layout *layout = overlapped;
	struct pending_request *request = pending_request_new(layout, (completion_routine)completion, NULL);
	LARGE_INTEGER offset;

	if (!request)
	{
		SetLastError(ERROR_NO_SYSTEM_RESOURCES);
		return 0;
	}
	layout->status.Status = STATUS_PENDING;
	layout->status.Information = 0;
	offset.LowPart = layout->offset;
	offset.HighPart = (LONG)layout->offset_high;
	/* (the drive writes the bytes without the page tables seeing it: xbox_mirror_copy) */
	xbox_mirror_note_read(buffer, size, 1);
	/* IO GUARD (nx_pager.c xbox_pager_io_begin): a read into the pager's addresses keeps their pages in their frames
	until the drive is done, waited for here; its completion routine runs as before */
	if (xbox_pager_io_begin(buffer, size, 1))
	{
		const NTSTATUS status = NtReadFile(file, request->event, NULL, NULL, &layout->status, buffer, size, &offset);

		if (status == STATUS_PENDING)
			xbox_pager_io_wait((volatile long *)&layout->status.Status);
		xbox_pager_io_end(buffer, size, 1);
		return io_started(request, status);
	}
	return io_started(request, NtReadFile(file, request->event, NULL, NULL, &layout->status, buffer, size, &offset));
}

int nx_write_file_ex(void *file, const void *buffer, unsigned long size, void *overlapped, void *completion,
	int flush_on_completion)
{
	struct overlapped_layout *layout = overlapped;
	struct pending_request *request = pending_request_new(layout, (completion_routine)completion,
		flush_on_completion ? file : NULL);
	LARGE_INTEGER offset;

	if (!request)
	{
		SetLastError(ERROR_NO_SYSTEM_RESOURCES);
		return 0;
	}
	layout->status.Status = STATUS_PENDING;
	layout->status.Information = 0;
	offset.LowPart = layout->offset;
	offset.HighPart = (LONG)layout->offset_high;
	/* (IO GUARD: as a read's) */
	if (xbox_pager_io_begin(buffer, size, 0))
	{
		const NTSTATUS status = NtWriteFile(file, request->event, NULL, NULL, &layout->status, (PVOID)buffer, size,
			&offset);

		if (status == STATUS_PENDING)
			xbox_pager_io_wait((volatile long *)&layout->status.Status);
		xbox_pager_io_end(buffer, size, 0);
		return io_started(request, status);
	}
	return io_started(request, NtWriteFile(file, request->event, NULL, NULL, &layout->status, (PVOID)buffer, size, &offset));
}

/* runs the completion routines of this thread's finished requests;
returns how many ran */
static int run_completions(void)
{
	PKTHREAD thread = KeGetCurrentThread();
	int ran = 0;
	int index;

	for (index = 0; index < MAXIMUM_PENDING_REQUESTS; index++)
	{
		struct pending_request *request = &pending_requests[index];
		struct overlapped_layout *overlapped;
		completion_routine routine;
		HANDLE flush_file;
		LARGE_INTEGER zero;

		/* most of the 64 slots are free or another thread's: skip them
		without the lock (the answer is checked again under it) */
		if (!request->used || request->thread != thread)
			continue;
		pending_lock_enter();
		zero.QuadPart = 0;
		if (!request->used || request->thread != thread ||
			NtWaitForSingleObject(request->event, FALSE, &zero) != STATUS_SUCCESS)
		{
			pending_lock_leave();
			continue;
		}
		overlapped = request->overlapped;
		routine = request->routine;
		flush_file = request->flush_file;
		request->used = 0;
		pending_lock_leave();
		if (flush_file && NT_SUCCESS(overlapped->status.Status))
			nx_flush_file(flush_file);
		if (io_reports < 8)
		{
			char text[80];

			io_reports++;
			snprintf(text, sizeof(text), "halo3-xbox: completion: status %08lx, %lu bytes\n",
				(unsigned long)overlapped->status.Status, (unsigned long)overlapped->status.Information);
			nx_print(text);
		}
		routine(NT_SUCCESS(overlapped->status.Status) ? 0 : RtlNtStatusToDosError(overlapped->status.Status),
			(unsigned long)overlapped->status.Information, overlapped);
		ran++;
	}
	return ran;
}

/* this thread's pending requests' events, for a wait; returns their count */
static int pending_events(HANDLE *events, int maximum_count)
{
	PKTHREAD thread = KeGetCurrentThread();
	int count = 0;
	int index;

	pending_lock_enter();
	for (index = 0; index < MAXIMUM_PENDING_REQUESTS && count < maximum_count; index++)
	{
		if (pending_requests[index].used && pending_requests[index].thread == thread)
		{
			events[count++] = pending_requests[index].event;
			if (GetTickCount() - pending_requests[index].started > 10000 && io_reports < 12)
			{
				char text[96];

				io_reports++;
				snprintf(text, sizeof(text), "halo3-xbox: a request is still pending after 10 s (status %08lx)\n",
					(unsigned long)pending_requests[index].overlapped->status.Status);
				nx_print(text);
				pending_requests[index].started = GetTickCount();
			}
		}
	}
	pending_lock_leave();
	return count;
}

/* the Win32 wait results */
#define NX_WAIT_OBJECT_0 0UL
#define NX_WAIT_ABANDONED 0x80UL
#define NX_WAIT_IO_COMPLETION 0xC0UL
#define NX_WAIT_TIMEOUT 0x102UL
#define NX_WAIT_FAILED 0xFFFFFFFFUL
#define NX_INFINITE 0xFFFFFFFFUL

/* waits up to milliseconds for one of the events (the object, if any,
first): the index signaled, -1 on a timeout, -2 on failure */
static int wait_for_events(HANDLE *events, int count, unsigned long milliseconds)
{
	LARGE_INTEGER timeout;
	NTSTATUS status;

	timeout.QuadPart = -(LONGLONG)milliseconds * 10000;
	status = NtWaitForMultipleObjectsEx((ULONG)count, events, WaitAny, UserMode, FALSE,
		milliseconds == NX_INFINITE ? NULL : &timeout);
	if (status == STATUS_TIMEOUT)
		return -1;
	if (!NT_SUCCESS(status))
		return -2;
	return (int)status;
}

unsigned long nx_sleep_ex(unsigned long milliseconds, int alertable)
{
	unsigned long started = GetTickCount();

	if (!alertable)
		return SleepEx(milliseconds, FALSE);
	for (;;)
	{
		HANDLE events[MAXIMUM_PENDING_REQUESTS];
		int count;
		unsigned long elapsed, remaining;

		if (run_completions())
			return NX_WAIT_IO_COMPLETION;
		elapsed = GetTickCount() - started;
		if (milliseconds != NX_INFINITE && elapsed >= milliseconds)
		{
			/* SleepEx(0, TRUE) gives up the rest of the time slice, as
			on Windows (the cache's busy waits poll with it) */
			if (!milliseconds)
				SwitchToThread();
			return 0;
		}
		remaining = milliseconds == NX_INFINITE ? NX_INFINITE : milliseconds - elapsed;
		count = pending_events(events, MAXIMUM_PENDING_REQUESTS);
		if (!count)
		{
			/* nothing to complete: sleep it out */
			if (milliseconds != NX_INFINITE)
				SleepEx(remaining, FALSE);
			else
				SleepEx(100, FALSE);
			if (milliseconds != NX_INFINITE)
				return 0;
			continue;
		}
		if (wait_for_events(events, count, remaining > 1000 ? 1000 : remaining) == -2)
			return 0;
	}
}

unsigned long nx_wait_for_single_object_ex(void *handle, unsigned long milliseconds, int alertable)
{
	unsigned long started = GetTickCount();

	if (!alertable)
		return WaitForSingleObjectEx(handle, milliseconds, FALSE);
	for (;;)
	{
		HANDLE events[MAXIMUM_PENDING_REQUESTS + 1];
		int count, result;
		unsigned long elapsed, remaining;

		if (run_completions())
			return NX_WAIT_IO_COMPLETION;
		elapsed = GetTickCount() - started;
		if (milliseconds != NX_INFINITE && elapsed >= milliseconds)
			return NX_WAIT_TIMEOUT;
		remaining = milliseconds == NX_INFINITE ? NX_INFINITE : milliseconds - elapsed;
		events[0] = handle;
		/* (the object and 63 requests at most: the kernel waits on 64) */
		count = 1 + pending_events(events + 1, MAXIMUM_PENDING_REQUESTS - 1);
		result = wait_for_events(events, count, remaining > 1000 ? 1000 : remaining);
		if (result == -2)
			return NX_WAIT_FAILED;
		if (result == 0)
			return NX_WAIT_OBJECT_0;
		/* a request's event, or the second of waiting: round again */
	}
}

/* ---------- threads (nxdk's start routines are __stdcall, as the game's) */

int nx_find_close(void *handle)
{
	return FindClose(handle);
}

int nx_flush_file(void *handle)
{
	IO_STATUS_BLOCK status;

	return NT_SUCCESS(NtFlushBuffersFile(handle, &status));
}

/* ---------- the console */

unsigned long nx_language(void)
{
	ULONG type = 0, value = 0, length = 0;

	if (NT_SUCCESS(ExQueryNonVolatileSetting(XC_LANGUAGE, &type, &value, sizeof(value), &length)) &&
		value >= 1 && value <= 6)
		return value;
	return 1;
}

int nx_launch_info(unsigned long *type, void *data)
{
	if (!LaunchDataPage)
	{
		*type = 2; /* LDT_FROM_DASHBOARD */
		memset(data, 0, 3072);
		return 0;
	}
	*type = LaunchDataPage->Header.dwLaunchDataType;
	memcpy(data, LaunchDataPage->LaunchData, 3072);
	return 1;
}

/* ---------- the overclock (HALO3_XBOX_OVERCLOCK)

The nForce's clock coefficients: PCI bus 0, device 0, function 3, register 0x6C: bits 0-7 the divider M, 8-15 the
multiplier N, then the dividers of the bus and of the memory. The bus is 16.667 MHz / M x N; the processor runs at 5.5
times it, the memory at 1.5 times it. The console's own setting (M 1, N 8: 133 MHz) is M 4, N 32 in finer steps, and the
clock moves one of them (4.17 MHz) at a time. It is outside every other clock: the timer behind nx_microseconds, the
picture's and the sound's stay as they are.
How far a console goes is its own, so the number is not a setting: port/xbox/tools/ramtest finds it and writes it to
T:\\clock.txt ("bus <N> ..."), on this console's drive and not beside the game. T:\\clock.on is there from before the change
to the game's first played frame: a start that finds it knows that the last one got no further, and leaves the clock
alone, until the memory test, which removes it, has run again. */
#define CLOCK_OWN 0x230801UL      /* the low 24 bits of the console's own setting */
#define CLOCK_LOWEST 32
#define CLOCK_HIGHEST 36          /* 225 MHz of memory: the most the memory test gives */
static unsigned long clock_own;   /* the register as found; 0: not changed */
static int clock_n = CLOCK_LOWEST;
static char clock_line[128];      /* what became of it: said at the start, before the network's log runs, and once more when the game plays */

static void clock_say(const char *text)
{
	snprintf(clock_line, sizeof(clock_line), "halo3-xbox: overclock: %s\n", text);
	nx_print(clock_line);
	nx_log_flush();
}

static unsigned long clock_read(void)
{
	unsigned long value = 0;

	HalReadWritePCISpace(0, 0x60, 0x6C, &value, sizeof(value), FALSE);
	return value;
}

static void clock_put(unsigned long value)
{
	KIRQL irql = KeRaiseIrqlToDpcLevel();

	__asm__ __volatile__("cli; sfence; nop; nop; nop; nop; nop" ::: "memory");
	HalReadWritePCISpace(0, 0x60, 0x6C, &value, sizeof(value), TRUE);
	__asm__ __volatile__("nop; nop; nop; nop; nop; sfence; sti" ::: "memory");
	KfLowerIrql(irql);
	KeStallExecutionProcessor(50000);
}

static void clock_to(int n)
{
	while (clock_n != n)
	{
		clock_n += clock_n < n ? 1 : -1;
		clock_put((clock_own & 0xFFFF0000UL) | (unsigned long)clock_n << 8 | 4);
	}
}

void nx_clock_start(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_OVERCLOCK");
	char text[200] = "";
	DWORD size = 0;
	HANDLE file;
	int n = 0;

	if (!setting || atoi(setting) != 1)
		return;
	file = CreateFileA("T:\\clock.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file != INVALID_HANDLE_VALUE)
	{
		if (!ReadFile(file, text, 100, &size, NULL))
			size = 0;
		CloseHandle(file);
	}
	text[size] = 0;
	if (!strncmp(text, "bus ", 4))
		n = atoi(text + 4);
	if ((clock_read() & 0xFFFFFF) != CLOCK_OWN)
	{
		clock_say("the clock is not the console's own already (only switching off resets it): left as it is");
		return;
	}
	if (n <= CLOCK_LOWEST || n > CLOCK_HIGHEST)
	{
		clock_say("no clock found for this console (run the memory test): its own is used");
		return;
	}
	if (GetFileAttributesA("T:\\clock.on") != INVALID_FILE_ATTRIBUTES)
	{
		clock_say("off: the last start with it did not reach the game (run the memory test again)");
		return;
	}
	file = CreateFileA("T:\\clock.on", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return;
	FlushFileBuffers(file);
	CloseHandle(file);
	snprintf(text, sizeof(text), "processor %d MHz, memory %d MHz", (n * 2292 + 50) / 100, (n * 625 + 50) / 100);
	clock_say(text);
	Sleep(100);
	clock_own = clock_read();
	clock_put((clock_own & 0xFFFF0000UL) | CLOCK_LOWEST << 8 | 4);
	clock_to(n);
}

void nx_clock_played(void)
{
	if (clock_own)
		DeleteFileA("T:\\clock.on");
	if (clock_line[0])
		nx_print(clock_line);
}

/* The next program gets the console as it was (the power button alone resets the register). The clock may move only while
nothing runs: from here on no other thread does, and the graphics chip has emptied its push buffer and drawn it (PFIFO's
put and get, PGRAPH's status; a chip that hangs is not waited for longer than 200 ms). */
static void clock_back(void)
{
	volatile unsigned long *const put = (volatile unsigned long *)0xFD003240, *const get = (volatile unsigned long *)0xFD003244;
	volatile unsigned long *const graphics = (volatile unsigned long *)0xFD400700;
	KIRQL irql;
	int wait;

	if (!clock_own)
		return;
	irql = KeRaiseIrqlToDpcLevel();
	for (wait = 0; wait < 2000 && (*put != *get || *graphics); wait++)
		KeStallExecutionProcessor(100);
	clock_to(CLOCK_LOWEST);
	clock_put(clock_own);
	clock_own = 0;
	KfLowerIrql(irql);
	clock_say((clock_read() & 0xFFFFFF) == CLOCK_OWN ? "the console's own clock is back" : "THE CLOCK IS NOT BACK");
}

void nx_launch_dashboard(void)
{
	clock_back();
	nx_shutdown_expected();
	HalReturnToFirmware(HalQuickRebootRoutine);
}

/* XLaunchNewImage takes only paths on D:, so D: is pointed at the launcher's folder first.
Everything that can be found wrong is found before D: moves; after that the console
restarts one way or the other, so D: is never put back. */
void nx_exit_to_launcher(void)
{
	static const struct { char letter; const char *device; } partitions[] = {
		{ 'C', "\\Device\\Harddisk0\\Partition2" }, { 'E', "\\Device\\Harddisk0\\Partition1" },
		{ 'F', "\\Device\\Harddisk0\\Partition6" }, { 'G', "\\Device\\Harddisk0\\Partition7" },
	};
	static volatile LONG leaving = 0;
	const char *path = port_xbox_getenv("HALO3_XBOX_LAUNCHER");
	const char *device = NULL;
	char target[260], image[80], text[340];
	char *name;
	unsigned long index;
	ANSI_STRING link, string;
	OBJECT_ATTRIBUTES attributes;
	IO_STATUS_BLOCK io;
	HANDLE file;
	NTSTATUS status;

	/* the menu's exit and the network's can meet: the second waits for the first's restart */
	if (InterlockedExchange((LONG *)&leaving, 1))
		Sleep(INFINITE);
	for (index = 0; path && index < sizeof(partitions) / sizeof(partitions[0]); index++)
	{
		if ((path[0] & ~0x20) == partitions[index].letter && path[1] == ':' && path[2] == '\\')
			device = partitions[index].device;
	}
	if (!device || strlen(path) >= 200)
	{
		snprintf(text, sizeof(text), "halo3-xbox: no launcher to exit to (HALO3_XBOX_LAUNCHER=%.200s); restarting\n",
			path ? path : "");
		goto dashboard;
	}
	snprintf(target, sizeof(target), "%s%s", device, path + 2);
	name = strrchr(target, '\\') + 1;
	RtlInitAnsiString(&string, target);
	InitializeObjectAttributes(&attributes, &string, OBJ_CASE_INSENSITIVE, NULL, NULL);
	status = NtOpenFile(&file, GENERIC_READ | SYNCHRONIZE, &attributes, &io, FILE_SHARE_READ,
		FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
	if (!NT_SUCCESS(status) || strlen(name) >= sizeof(image) - 3)
	{
		snprintf(text, sizeof(text), "halo3-xbox: launcher %s does not open (%08lx); restarting\n", path,
			(unsigned long)status);
		goto dashboard;
	}
	NtClose(file);
	snprintf(image, sizeof(image), "D:\\%s", name);
	name[-1] = 0;
	snprintf(text, sizeof(text), "halo3-xbox: exiting to the launcher %s\n", path);
	nx_gpu_gamma(1.0f);     /* (the next program gets the video output as it was) */
	nx_print(text);
	/* (the log's own thread may be writing: without the wait the last lines, this one too, are not on the disk) */
	for (index = 0; index < 50 && !log_file_drain(1); index++)
		Sleep(10);
	nx_log_flush();
	clock_back();
	RtlInitAnsiString(&link, "\\??\\D:");
	RtlInitAnsiString(&string, target);
	IoDeleteSymbolicLink(&link);
	nx_shutdown_expected();
	if (NT_SUCCESS(IoCreateSymbolicLink(&link, &string)))
		XLaunchNewImageA(image, NULL); /* returns only if it fails */
	snprintf(text, sizeof(text), "halo3-xbox: the launcher did not start (%lu); restarting\n", (unsigned long)GetLastError());
dashboard:
	nx_print(text);
	nx_log_flush();
	nx_launch_dashboard();
}

void *nx_framebuffer(void)
{
	return XVideoGetFB();
}

void nx_wait_for_vblank(void)
{
	XVideoWaitForVBlank();
}

unsigned long nx_random(void)
{
	static unsigned long state = 0;

	if (!state)
	{
		/* the cycle counter too: two emulated consoles started alike can
		read the same performance counter, and their internet play
		identifiers and tokens (p2p.c) must differ */
		unsigned long long cycles = __builtin_ia32_rdtsc();

		state = ((unsigned long)KeQueryPerformanceCounter() ^ (unsigned long)cycles ^
			(unsigned long)(cycles >> 32) ^ (GetTickCount() << 16)) | 1;
	}
	state = state * 1664525UL + 1013904223UL;
	return state;
}
