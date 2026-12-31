/*
NX.H

The bridge between the Xbox-facing platform layer (compiled with the XDK
declarations) and nxdk (whose headers declare the same Win32 and kernel
names differently): plain C types only, implemented in nx_kernel.c against
nxdk's headers.
*/

#ifndef __HALO_XBOX_NX_H
#define __HALO_XBOX_NX_H

#ifdef __cplusplus
extern "C" {
#endif

/* the video mode, the pool, the drives (U:, T:, Z:), the log and the
settings; once. nx_startup_screen is its first part alone (the video mode,
the screen console and the log's ring) */
/* (nx_string.c, build 94) whole pages, past the caches */
void nx_copy_pages(void *destination, const void *source, unsigned long size);
int nx_copy_pages_way(unsigned long costs[3]);
void nx_startup(void);
void nx_startup_screen(void);

/* The start-up's progress marks: squares along the bottom of the screen, as
many as the last step that finished (every fifth is yellow), drawn without
any of the text code. nx_mark(n) shows the first n. */
enum
{
	NX_MARK_ENTERED = 1,        /* our start-up runs (drawn on the kernel's start-up screen) */
	NX_MARK_VIDEO_MODE,         /* 2: the 640x480 mode is set */
	NX_MARK_VIDEO_CONFIGURED,   /* 3: the dashboard's flags are read */
	NX_MARK_SCREEN_CLEARED,     /* 4: the text console is cleared */
	NX_MARK_LOG_RING,           /* 5 (yellow): the log's ring is allocated */
	NX_MARK_FIRST_LINE,         /* 6: the first line of text is printed */
	NX_MARK_POOL,               /* 7: the game's pool is reserved and mapped (or refused) */
	NX_MARK_DRIVES,             /* 8: the hard disk's drives are mounted */
	NX_MARK_LOG,                /* 9: the network and the log are started */
	NX_MARK_SELF_TESTS,         /* 10 (yellow): the file self-tests are done */
	NX_MARK_STARTED,            /* 11: the settings are read: the console layer is up */
	NX_MARK_CONSTRUCTORS,       /* 12: the game's static constructors ran */
	NX_MARK_MAIN                /* 13: main is about to enter the game */
};
void nx_mark(int count);
/* a fault's values as rows of 32 squares under a red bar (the top bit left,
groups of four, white 1, grey 0): slot 0 the first fault, slot 1 a fault
inside its report. No text code. */
void nx_mark_fault(int slot, const unsigned long *values, int count);

/* text to the kernel's debug output and the screen console */
void nx_print(const char *text);
/* what every busy wait does between two looks: a millisecond's sleep (nx_kernel.c) */
void nx_spin_wait(void);
/* text to the log alone (the ring, the file log and the network) */
void nx_log_quiet(const char *text);
/* backend-neutral diagnostics contract (port/xbox/include/xbox_diag.h) */
#include "xbox_diag.h"
/* the name of the last Win32 call the platform layer traced (xbox_win32.c) */
const char *platform_last_call(void);
/* the last file the game could not open for writing, with its error ("" for none): xbox_win32.c */
const char *platform_last_failed_file(void);
/* what the game's data folder is, or why the first choice was not taken: xbox_storage.c */
const char *xbox_storage_note(void);
/* the watchdog says no more (an exit screen is up: its lines would push the summary off) */
void nx_watchdog_quiet(void);
/* the game's pool, reserved at start-up and mapped at the top of the 360's
window (nx_kernel.c, xbox_memory.h): its bounds in the game's pool addresses
(0 if there is none), whether an address is in the window, and the real
physical address of one that is (for the GPU) */
int xbox_pool_bounds(unsigned long *game_begin, unsigned long *game_end);
int xbox_pool_contains(const void *address);
unsigned long xbox_pool_physical_address(const void *address);
/* the game's copy of its shared state to a mirror for the render thread, only the pages that changed (nx_kernel.c),
and the notice that every mirror must be copied whole next time */
void xbox_mirror_copy(void *mirror, const void *primary, unsigned long size, unsigned long mirror_index);
void xbox_mirror_all_stale(void);
/* a file read into memory that may be the primary's, which the drive writes without the page tables seeing it
(pending: an overlapped read still under way) */
void xbox_mirror_note_read(const void *buffer, unsigned long bytes, int pending);
/* IO GUARD (nx_pager.c): around a file transfer whose bytes may be the pager's: begin (nonzero: pages kept),
the wait for an overlapped one's status, end (only after a nonzero begin) */
int xbox_pager_io_begin(const void *buffer, unsigned long bytes, int read);
void xbox_pager_io_wait(volatile long *status);
void xbox_pager_io_end(const void *buffer, unsigned long bytes, int read);
/* the copies' statistics line since the last (the profiler calls it at each report) */
void xbox_mirror_log_statistics(void);
/* an A/B run's phase (nx_profile.c, HALO3_XBOX_AB): 0 the old way, 1 the new */
extern int nx_ab_phase;
/* nonzero when the pool is scattered pages (a 128 MB console's upper memory
taken as virtual memory): a range of it is then not one physical run */
int xbox_pool_is_scattered(void);
int xbox_pool_leaves_low_memory(void);
int xbox_scratch_contains(const void *address);
/* the sampling profiler (nx_profile.c): off unless HALO3_XBOX_PROFILE is a number of seconds */
void nx_profile_start(void);
void nx_profile_register(const char *name);
void nx_profile_code_range(unsigned long low, unsigned long high);
unsigned long xbox_gpu_memory_top(void);
unsigned long nx_gpu_memory_top(void);
void xbox_tags_log(const char *step, unsigned long a, unsigned long b);
/* a map whose necessary resources have no room: says so on the screen and stops (the game itself would go on and
fault) */
void xbox_map_does_not_fit(unsigned long necessary, unsigned long room);
void nx_physical_refusals(unsigned long *count, unsigned long *largest);
const char *xbox_pool_summary(void);
void xbox_show_memory_report(void);
/* (h3_fpscounter.py) the frame counter in the top left shown or hidden (nx_pace.c) */
void xbox_pace_toggle_fps_counter(void);
/* (h3_fpscounter.py) the console's memory and how much of it is free, in bytes (nx_kernel.c) */
void xbox_memory_numbers(unsigned long *total, unsigned long *free_bytes);
/* the stall watch (nx_stall.c): the main loop's sign of life, the blank thread's look, a finished frame, a map's
load, the game's tick, a wait the code timed itself, slow file calls, Havok's weld penetrations, and the memory
report's lines */
void xbox_stall_start(unsigned long code_low, unsigned long code_high);
void xbox_stall_alive(void);
void xbox_stall_blank(void);
void xbox_stall_frame(void);
void xbox_stall_load(void);
void xbox_stall_game_time(long game_time);
void xbox_stall_note(const char *what, unsigned long long started);
void xbox_stall_file_opened(void *handle, const char *name);
void xbox_stall_file(const char *call, void *handle, unsigned long bytes, unsigned long long started);
unsigned long long xbox_stall_physics_begin(void);
void xbox_stall_physics_end(unsigned long long started, long x, long y, long z);
void xbox_stall_report(void);
/* whether the render thread runs below the main thread (nx_pace.c): the level of the game's background work */
int xbox_pace_render_below(void);
/* the HTTPS handshakes so far (nx_tls.c): [0] whole, [1] resumed; and the processor's milliseconds they took */
void nx_tls_handshakes(unsigned long counts[2], unsigned long processor_ms[2]);
/* (the stall watch again: every read and write, for its half-minute line of them) */
void xbox_stall_file_count(void *handle, unsigned long bytes, int write);
/* Live's threads below the main thread (nx_live.c): the blank thread's look at them, and how often one had gone
without the processor and was raised */
void nx_live_blank(void);
unsigned long nx_live_raises(void);
unsigned long xbox_pool_single_pages_end(void);
unsigned long xbox_pool_single_pages_back(void);
void xbox_page_cache_check(unsigned long necessary, unsigned long holds);
/* the page census (nx_pager.c, HALO3_XBOX_PAGE_CENSUS): a map's tags, and the page cache's block */
void xbox_census_tags(const void *begin, unsigned long size, const char *path);
void xbox_census_cache(const void *begin, unsigned long size);
/* the pager on a console of 64 MB (nx_pager.c): the addresses reserve_pool adds above the pool's memory and below
its window, and the pool it made */
unsigned long xbox_pager_extra(void);
void xbox_pager_check(const char *when); /* the pager's books and pages against the swap file: a line */
unsigned long xbox_map_memory_kb(const char *list, const char *path); /* "map=KB map=KB ...": the map's, or 0 */
unsigned long xbox_pager_blocks(void);
unsigned long xbox_pager_blocks_large(void);
void xbox_pager_pool(unsigned long window, unsigned long physical, unsigned long bytes, unsigned long extra,
	unsigned long blocks);
/* the page cache split (nx_pager.c): nonzero for an address of the cache's processor part, which the GPU is never
given (a line for the first few); the line about the pages for the GPU that did not fit, "" when none */
int xbox_pager_gpu_refused(unsigned long address);
/* the pager's faults since the start and the microseconds they took, on every thread (both wrap: take differences) */
void xbox_pager_totals(unsigned long *faults, unsigned long *microseconds);
void xbox_pager_frame(void);
void xbox_pager_split_report(char *text, unsigned long size);
/* the large paging on a console of 128 MB (nx_pager.c, HALO3_XBOX_LARGE_PAGING=1): the addresses reserve_pool adds
above the pool's memory (0: none), and the page of addresses with a page table of ours the pager reaches frames by */
unsigned long xbox_pager_extra_large(void);
void xbox_pager_temp_area(unsigned long base);

/* ---------- memory (MmAllocateContiguousMemoryEx and friends) */

/* physical_address 0xffffffff places the block anywhere; otherwise there */
void *nx_physical_alloc(unsigned long size, unsigned long physical_address, unsigned long alignment,
	unsigned long protect);
void nx_physical_free(void *address);
/* whether the title may use the top 64 MB of a 128 MB console (the XBE
leaves its 64 MB limit off: tools/xbox_build.py), tried once with a page */
int nx_high_memory_available(void);
/* the end of the physical memory the title may use: 64 or 128 MB */
unsigned long nx_physical_top(void);
/* on (720p): nx_physical_alloc places blocks that may go anywhere in the
top 64 MB first, keeping the low 64 MB for pbkit's larger frame buffers */
void nx_high_memory_placement(int on);
int nx_high_memory_placed(void);
/* whether the low 64 MB still has these contiguous blocks (tried, freed) */
int nx_low_memory_room(const unsigned long *sizes, int count);
/* the physical address of a byte of mapped memory */
unsigned long nx_physical_address(const void *address);
/* ordinary (virtual) memory, for what only the processor reads */
void *nx_cpu_alloc(unsigned long size);
void nx_cpu_free(void *memory);
unsigned long nx_query_protect(const void *address);
void nx_set_protect(void *address, unsigned long size, unsigned long protect);
int nx_virtual_protect(void *address, unsigned long size, unsigned long protect, unsigned long *old_protect);
void nx_memory_status(unsigned long *total_bytes, unsigned long *available_bytes);
/* prints the free pages to the console */
void nx_report_memory(const char *when);
/* MAP CHANGE ROOM: the C heap's settings (when NULL, before the constructors) and its trim at each map's load */
void nx_heap_room(const char *when);
/* the misaligned SSE fix-up (nx_crash.c): its count for a report; the game's exception filters ask it first */
void nx_report_sse_fixups(void);
int nx_fix_exception(void *exception_pointers);
/* debug.network_log: whether the log goes out over the network */
void nx_log_network(int on);

/* ---------- asynchronous reads and writes

The Win32 model, as the XAPI gave it: ReadFileEx and WriteFileEx start a
request whose completion routine runs on the requesting thread at its next
alertable wait (SleepEx, WaitForSingleObjectEx), which then returns
WAIT_IO_COMPLETION. Each request is an NtReadFile with an event; the
alertable waits below run the completions (nx_kernel.c). */

int nx_read_file_ex(void *file, void *buffer, unsigned long size, void *overlapped, void *completion_routine);
/* flush_on_completion: the file is flushed to the disk before the completion
routine runs (the saves) */
int nx_write_file_ex(void *file, const void *buffer, unsigned long size, void *overlapped, void *completion_routine,
	int flush_on_completion);
unsigned long nx_sleep_ex(unsigned long milliseconds, int alertable);
unsigned long nx_wait_for_single_object_ex(void *handle, unsigned long milliseconds, int alertable);

/* ---------- threads (CreateThread, whose nxdk version is cdecl)

Each thread starts under an exception handler frame (nx_crash.c), as does
the game's main; a fault prints a report and holds the thread. */

void *nx_create_thread(unsigned long stack_size, unsigned long (__stdcall *routine)(void *), void *parameter,
	unsigned long flags, unsigned long *thread_id);

/* ---------- system link and Xbox Live's host side (nx_lan.c, nx_live.c)

A lock with a condition each for upstream's port/sdk/online/lan.c (0) and
live.c (1): wait lets the lock go, sleeps until wake_all or the timeout in
milliseconds (0xffffffff: none) and takes it again; wake_all is called
under the lock. nx_online_thread starts entry(argument) on a thread of the
console layer's, its handle or NULL. */
void nx_monitor_enter(int which);
void nx_monitor_leave(int which);
void nx_monitor_wait(int which, unsigned int timeout_ms);
void nx_monitor_wake_all(int which);
void *nx_online_thread(void (*entry)(void *), void *argument, unsigned long stack_size);
/* whether nxdk's network started (an adapter and the network library) */
int nx_network_present(void);
/* HALO3_XBOX_LIVE_PROBE=<http(s) URL>: one logged GET of it, without signing in (nx_live.c) */
void nx_live_probe_start(void);

/* nxdk's FindFirstFileA handles are records of its own, closed by FindClose */
int nx_find_close(void *handle);

/* writes a file's cached data through to the disk (NtFlushBuffersFile) */
int nx_flush_file(void *handle);

/* ---------- the GPU (nxdk's pbkit; nx_gpu.c)

pbkit owns three rotating frame buffers, a depth buffer and the push
buffer, and flips at the vertical blank. The colour DMA context below spans
all of memory, so a render target can be any surface; depth goes through
the same window, to a depth buffer of the device's own
(nx_gpu_depth_buffer), so the game can name that memory as a colour
surface too. */

#define NX_GPU_MEMORY_CONTEXT_COLOR 20
#define NX_GPU_MEMORY_CONTEXT_REPORT 22

/* starts the GPU with a push buffer of at least this size; 0 on failure */
int nx_gpu_start(unsigned long push_buffer_size);
int nx_gpu_started(void);
/* the visibility reports' page (NX_GPU_REPORT_BYTES, uncached), which the
report DMA context spans: a report's offset is its offset in the page.
One page: the console's GPU refuses a larger DMA object as the fences'
semaphore context (a protection error on NV097_SET_CONTEXT_DMA_SEMAPHORE
with 16 KB; the emulator does not check) */
#define NX_GPU_REPORT_BYTES 4096
void *nx_gpu_reports(void);
/* the pixels drawn between the two that passed the depth test, counted into a slot (0 to 63) by the GPU; a later frame asks
for them: 0 while they are not there */
void nx_gpu_count_begin(void);
void nx_gpu_count_end(unsigned long slot);
int nx_gpu_count(unsigned long slot, unsigned long *pixels);
/* the GPU's clock when it has done everything pushed so far, into a slot (64 to 127; not between the two above) */
void nx_gpu_stamp(unsigned long slot);
int nx_gpu_stamped(unsigned long slot, unsigned long long *nanoseconds);
/* the text console back on the display, for a report after a failure */
void nx_gpu_show_console(void);
/* when the display first showed the game's frames (nx_microseconds's clock); 0 before that */
unsigned long long nx_gpu_frames_shown_at(void);
/* after nx_gpu_show_console: the push buffer free for any thread again
(release), and the frames back on the display as well (show_frames) */
void nx_gpu_release_console(void);
void nx_gpu_show_frames(void);
/* the frame buffer drawn next (physical), and its pitch */
unsigned long nx_gpu_back_buffer(void);
unsigned long nx_gpu_back_buffer_pitch(void);
unsigned long nx_gpu_back_buffer_width(void);
unsigned long nx_gpu_back_buffer_height(void);
/* a depth buffer of this many bytes in contiguous memory, allocated once;
its physical address, or 0 if there is no memory for it */
unsigned long nx_gpu_depth_buffer(unsigned long bytes);

/* the GPU's start-up test (nx_gpu_test.c): starts the GPU, draws five
seconds of colour bars with a moving block, and shows the text console
again; HALO3_XBOX_GPU_TEST=0 turns it off */
void nx_gpu_selftest(void);
/* ten seconds of the renderer's own test screen (port/xbox/render), on the
same thread; HALO3_XBOX_RENDER_TEST=0 turns it off */
void nx_renderer_selftest(void);
/* size the renderer's texture cache for this console (must run even when
HALO3_XBOX_RENDER_TEST=0 so 64 MB consoles keep their 512 KB cap) */
void nx_renderer_configure(void);
/* how many Win32 calls the platform layer traced (xbox_win32.c) */
unsigned long platform_call_count(void);
/* the first `count` addresses of the executable's code on the calling
thread's stack, as " xxxxxxxx" each, for a log line (nx_crash.c) */
void nx_stack_addresses(char *text, unsigned long size, int count);
/* a setting's value, or NULL: the console's defaults and what upstream's
configuration set (xbox_runtime.c; the game's getenv is this) */
char *port_xbox_getenv(const char *name);

/* the text screen (nx_kernel.c): hidden once the GPU shows the game, so
lines are not drawn on it; shown again for a crash report, with the last
lines replayed */
void nx_print_screen_hidden(void);
void nx_print_screen_shown(void);
/* the text in the game's own font from here (hal/debug.h's glyphs; shell_xenon.cpp), over the whole screen: the
start-up's squares are done */
void nx_print_screen_font(const unsigned char (*glyphs)[16]);

/* ---------- the display mode from the dashboard's settings (nx_video.c) */

/* the dashboard's video flags (nxdk's VIDEO_* bits) */
unsigned long nx_video_flags(void);
/* reads the flags and the mode the start-up set (480p where they allow
it); before the GPU starts */
void nx_video_configure(void);
/* tells the encoder the picture is 16:9 if the flags say widescreen; after
the GPU starts (and logs the mode) */
void nx_video_apply_widescreen(void);
/* whether the display is widescreen */
int nx_video_widescreen(void);
/* switches to 720p if wanted (HALO3_XBOX_720P=1) and the console can (the
HDTV pack with 720p on in the dashboard, NTSC, 128 MB); once, before the
game's pool is laid out. Returns whether the mode is 720p */
int nx_video_upgrade_hd(int wanted);
/* the runs of memory held for 720p given back, each right before it is asked for: 0 the pictures', for Direct3D; 1 the texture
cache's */
void xbox_hd_run_release(int which);
/* "720p", or why not, when it was asked for; empty otherwise */
const char *nx_video_notice(void);
/* the buffer's columns (640; 1280 at 720p) and the columns the game draws
(640, or 854 on a widescreen display, scaled into the buffer); the
buffer's lines (480, or 720) for the game's 480 */
unsigned long nx_video_physical_width(void);
unsigned long nx_video_logical_width(void);
unsigned long nx_video_physical_height(void);
/* more for the screen's line under the frame rate */
void nx_video_append_notice(const char *text);
/* the GPU (nx_gpu.c): a finished frame still waits for the vertical blank */
int nx_gpu_flip_pending(void);
/* the next frame's buffer is still on the screen or waiting to be */
int nx_gpu_back_buffer_in_use(void);
/* finished frames not on the screen yet */
int nx_gpu_frames_pending(void);
/* the push buffer: begin returns where to write, end submits what was
written; room is what is left before a reset is needed, and reset jumps
back to the head (waiting for the GPU to arrive there) */
unsigned long *nx_gpu_begin(void);
/* the write position and the fast path's bounds (nx_gpu.c): a reservation
that ends below room_end needs no checks, a block that ends at or past
kick_at is flushed; the slow paths count the room again, wrap the ring,
wait for the GPU and tell it about what was written */
extern unsigned long *nx_gpu_put;
extern unsigned long *nx_gpu_room_end;
extern unsigned long *nx_gpu_kick_at;
unsigned long *nx_gpu_reserve_slow(unsigned long dwords);
void nx_gpu_end_slow(unsigned long *end);
/* room for dwords words at the write position, after the GPU is past it */
static inline unsigned long *nx_gpu_reserve(unsigned long dwords)
{
	if (nx_gpu_put + dwords < nx_gpu_room_end)
		return nx_gpu_put;
	return nx_gpu_reserve_slow(dwords);
}
/* waits until the GPU has fetched and finished everything written */
void nx_gpu_drain(void);
/* the performance counter, in microseconds */
unsigned long long nx_microseconds(void);
/* tells the GPU about everything written so far */
void nx_gpu_flush(void);
/* the counters since the last call, which clears them */
void nx_gpu_stats(unsigned long *kicks, unsigned long *dwords, unsigned long *wait_microseconds);
/* (h3_opt3.py) the microseconds the renderer has waited for the GPU since the start (the ring full, a fence, the
flip queue): the frame counter's "gpu" share */
extern volatile unsigned long long nx_gpu_waited_microseconds;
/* what was written ends at end */
static inline void nx_gpu_end(unsigned long *end)
{
	if (end >= nx_gpu_kick_at)
		nx_gpu_end_slow(end);
	else
		nx_gpu_put = end;
}
unsigned long nx_gpu_room(void);
void nx_gpu_reset(void);
/* queues the flip to the frame just drawn at the next vertical blank and
moves on to the next buffer; nonzero when the queue is full (try again) */
int nx_gpu_finish(void);
/* the video output's table, from the next frame on: a pixel's value (0 to 1) to this power; 1: as it is. The frame buffer, and
so a picture taken of it (SHOT), is not changed */
void nx_gpu_gamma(float exponent);
/* the oldest finished frame (two or three back) at places spread evenly over it, a row after the other, 0x00RRGGBB; half of the
rows are new each frame. NULL before the first */
#define NX_PICTURE_COLUMNS 36
#define NX_PICTURE_ROWS 20
const unsigned long *nx_gpu_picture(void);
void nx_gpu_wait_for_vblank(void);
/* the same wait without the flush, for a thread other than the renderer */
void nx_gpu_wait_for_vblank_only(void);
unsigned long nx_gpu_vblank_count(void);
int nx_gpu_busy(void);
void nx_gpu_wait_until_idle(void);

/* ---------- controllers (nxdk's USB stack; nx_input.c)

The four ports' gamepads. The stack needs polling (from the game's device
change check, every frame); a gamepad's state is its last report, in the
XAPI's layout: the digital buttons, the eight analog ones (A, B, X, Y,
black, white, the triggers) and the sticks. */

#define NX_INPUT_PORTS 4

struct nx_gamepad_state
{
	unsigned short buttons;
	unsigned char analog_buttons[8];
	short thumb_left_x, thumb_left_y, thumb_right_x, thumb_right_y;
};

int nx_input_start(void);
void nx_input_poll(void);
/* nonzero with the state of the gamepad on the port (0 to 3), and the
count of its reports so far */
int nx_input_gamepad(unsigned long port, struct nx_gamepad_state *state, unsigned long *packet);
void nx_input_rumble(unsigned long port, unsigned short left, unsigned short right);

/* ---------- the console */

/* XC_LANGUAGE from the EEPROM: 1 English ... 6 Italian */
unsigned long nx_language(void);
/* the launch data page: returns nonzero when there is one, with its type
and 3072 bytes of data */
int nx_launch_info(unsigned long *type, void *data);
/* the next restart is no crash: no report on the screen (nx_crash.c) */
void nx_shutdown_expected(void);
void nx_restarting(void);
/* reboots to the dashboard; never returns */
void nx_launch_dashboard(void);
/* HALO3_XBOX_OVERCLOCK=1: the clock the memory test found for this console; and, once the game plays, its mark removed */
void nx_clock_start(void);
void nx_clock_played(void);
/* starts the launcher HALO3_XBOX_LAUNCHER names, or reboots to the dashboard without one; never returns */
void nx_exit_to_launcher(void);
/* the display's buffer (640x480, A8R8G8B8), or NULL */
void *nx_framebuffer(void);
/* the display's vertical blank */
void nx_wait_for_vblank(void);
/* a pseudo-random word, seeded from the clock */
unsigned long nx_random(void);

#ifdef __cplusplus
}
#endif

#endif
