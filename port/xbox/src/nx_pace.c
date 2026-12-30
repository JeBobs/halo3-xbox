/*
NX_PACE.C

The game's pace on the console: how many ticks one pass of the main loop may
run (tu/blamlibxbox/game_time.cpp's override asks here), which of the main
and render threads has the processor, and how fast the game runs against
real time (the log, and a line on the screen).

The game simulates 30 ticks a second. Each pass of its main loop measures the
time since the last one in vertical blanks (main_time_update: 60 a second,
counted by null_device.cpp's blank thread from the performance counter),
game_time_update turns that time into ticks, and the render thread draws the
state the pass published. On the Xbox 360 the two threads had processors of
their own and a pass took one or two blanks; here they share one 733 MHz
processor, and three things made the game's speed follow the frame rate:

1. game_time_update let a pass run at most two ticks (four at double speed)
   and dropped the rest of the time: a 250 ms pass played 67 ms of game.
   HALO3_XBOX_FRAME_TICKS is the console's ceiling instead (2 is the game's
   own). Under it a pass runs the ticks real time asks for, but no more than
   fit in HALO3_XBOX_FRAME_BUDGET_MS by the ticks' measured cost (at least
   two), so a pass stays short enough to read the controller and the network
   often. Time beyond the limit is still dropped, as the game dropped it: a
   pass never owes the next one more, so nothing spirals.
2. The blank thread ran at the game's priority, waited behind the main and
   render threads for whole time slices and, more than four blanks late, let
   the blanks go: the game measured less time than had passed. It now runs
   above the game's threads, sleeps between blanks and makes late ones up
   (null_device.cpp, xbox_runtime.c's port_sleep_until_counter).
3. The render thread drew every state the main thread published and, at the
   main thread's priority, took half the processor whenever it had a frame
   to draw: the simulation got the other half. With HALO3_XBOX_RENDER_FLOOR_MS
   the render thread runs below the main thread, so the simulation has the
   processor whenever it needs it and the frames take what is left (the main
   loop waits for the next blank whenever it is ahead of real time); a render
   thread that has finished no frame for that long is put back level with
   the main thread (the blank thread checks, 60 times a second) until it
   finishes one. The frame rate falls before the game's speed does.

Nothing here goes over the network or changes what is sent: each machine of a
distributed (multiplayer) game keeps its own clock, and a synchronous (co-op)
client follows its host's updates whatever the limit (game_time_update's
match_remote_time path takes none).

HALO3_XBOX_PACE_LOG (seconds; 0 off) logs every so often:
  pace: <real ms>: game <ms> (<percent> of real time, <ticks>), <passes> passes
  (<passes a second>, <ticks a pass>, at most <n>; <passes cut> cut by the
  limit of <n>, <ticks dropped>), <frames> frames drawn; a tick <ms>; the
  blank clock <ms>, the kernel's <ms>; processor: main <ms>, render <ms>,
  other threads <ms>, idle <ms>
HALO3_XBOX_PACE_SHOW=1 draws the same, every two seconds, in the top left of
the game's picture (xr_game.c), for a console whose log reaches nobody.
Real time is the performance counter's. A tick's cost is the time from one
tick to the next within a pass (game_time_update_water_ripples runs once in
every tick). The blank clock is the time the game measured; the kernel's
clock is its tick count (the emulator's runs slow under load). Processor
times are the kernel's counts (a tick to whichever thread the clock
interrupt finds running): they add up to the kernel's clock.

HALO3_XBOX_PACE_AB=<seconds> (a measuring aid, off) alternates the game's own
pacing (two ticks a pass, the render thread level with the main thread) and
the console's every so many seconds, for comparisons under the same load.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"

/* the console's defaults: xbox_runtime.c's settings */
#define PACE_DEFAULT_TICKS 8
#define PACE_MAXIMUM_TICKS 30
#define PACE_DEFAULT_BUDGET_MS 100
#define PACE_DEFAULT_FLOOR_MS 0   /* (h3_testers.py) 250 starved the frames: 2-5 a second where build 48 drew 15-30 */

static long setting_number(const char *name, long fallback)
{
	const char *text = port_xbox_getenv(name);

	return text && *text ? strtol(text, NULL, 10) : fallback;
}

/* the settings, read at the first use */
static int settings_read;
static long limit_ticks, budget_us, floor_us, log_seconds, show, ab_seconds;
/* (h3_fpscounter.py) the frame counter shown (HALO3_XBOX_FPS_COUNTER; D-pad up and Y together flip it) */
static volatile int fps_visible;

static void read_settings(void)
{
	if (settings_read)
		return;
	limit_ticks = setting_number("HALO3_XBOX_FRAME_TICKS", PACE_DEFAULT_TICKS);
	if (limit_ticks < 1)
		limit_ticks = 1;
	if (limit_ticks > PACE_MAXIMUM_TICKS)
		limit_ticks = PACE_MAXIMUM_TICKS;
	budget_us = setting_number("HALO3_XBOX_FRAME_BUDGET_MS", PACE_DEFAULT_BUDGET_MS) * 1000L;
	floor_us = setting_number("HALO3_XBOX_RENDER_FLOOR_MS", PACE_DEFAULT_FLOOR_MS) * 1000L;
	log_seconds = setting_number("HALO3_XBOX_PACE_LOG", 0);
	show = setting_number("HALO3_XBOX_PACE_SHOW", 0);
	ab_seconds = setting_number("HALO3_XBOX_PACE_AB", 0);
	fps_visible = setting_number("HALO3_XBOX_FPS_COUNTER", 0) != 0;
	settings_read = 1;
}

/* the measuring aid's phase: 0 the game's own pacing, 1 the console's (always 1 without it) */
static unsigned long long ab_started;

static int console_pacing(void)
{
	unsigned long long now;

	read_settings();
	if (ab_seconds <= 0)
		return 1;
	now = nx_microseconds();
	if (!ab_started)
		ab_started = now;
	return (int)(((now - ab_started) / 1000000ULL / (unsigned long long)ab_seconds) & 1ULL);
}

/* ---------- the ticks' cost */

static unsigned long passes;            /* the main loop's passes so far */
static unsigned long tick_pass;         /* the pass of the last tick */
static unsigned long long tick_last;    /* nx_microseconds at the last tick */
static long tick_average_us;            /* a tick's cost, averaged (an eighth of each new one) */

/* every tick (game_time_update_water_ripples, at the same point of each): the time since the last tick of the same
pass is one tick's cost */
void xbox_pace_tick(void)
{
	const unsigned long long now = nx_microseconds();

	if (tick_last && tick_pass == passes)
	{
		/* (a tick of a second or more, a hitch, counts as a second) */
		const long sample = now - tick_last < 1000000ULL ? (long)(now - tick_last) : 1000000L;

		tick_average_us = tick_average_us ? tick_average_us + (sample - tick_average_us) / 8 : sample;
	}
	tick_pass = passes;
	tick_last = now;
}

/* the most ticks a pass of the main loop may run at normal speed (the game's own is two) */
long xbox_pace_frame_ticks(void)
{
	long limit;

	read_settings();
	if (!console_pacing())
		return 2;
	limit = limit_ticks;
	if (budget_us > 0 && tick_average_us > 0)
	{
		long fit = budget_us / tick_average_us;
		const long least = limit_ticks < 2 ? limit_ticks : 2;

		if (fit < least)
			fit = least;
		if (fit < limit)
			limit = fit;
	}
	return limit;
}

/* the most ticks a pass may run in a cutscene (game_time.cpp): what fits in a quarter of a second. That is a still picture
nobody minds, and room enough to catch up with the sound with ticks of up to about 26 ms (33 ms is one's time) and a
frame of 60 ms; a shorter one would leave a slow cutscene behind its sound for good */
long xbox_pace_cutscene_ticks(void)
{
	const long fit = tick_average_us > 0 ? 250000L / tick_average_us : limit_ticks;

	return !console_pacing() ? PACE_MAXIMUM_TICKS * 5 : fit < 2 ? 2 : fit;
}

/* ---------- a test aid (build 109): stand still at given ticks of a cutscene

HALO3_PROBE_HOLD=<tick>,<tick>,...: the game runs as fast as it can to each of these ticks and stands there for
HALO3_PROBE_HOLD_SECONDS (3) for each of HALO3_PROBE_PHASES (n), words of letters with commas between them: what the
renderer leaves out meanwhile (xbox_probe). So that two pictures of the same moment differ in one thing alone. */

static volatile const char *probe_word = "";

int xbox_probe(int letter)
{
	const volatile char *text = probe_word;

	for (; *text && *text != ','; text++)
		if (*text == letter)
			return 1;
	return 0;
}

/* (build 110) HALO3_PROBE_CUTSCENE's scene that plays now and its first tick (main.cpp); 0: none yet, no holds */
static long scene_number = -1, scene_begun, scene_changes;

void xbox_probe_scene(long number, long tick)
{
	scene_number = number;
	scene_begun = tick;
	scene_changes++;
}

/* (HALO3_PROBE_HOLD=shots) a shot of the scene has begun: its first tick and its length; the holds are in it */
static long shot_holds[256], shot_hold_count = -1;

void xbox_probe_shot(long tick, long length)
{
	static const short parts[3][3] = { { 50, 0, 0 }, { 30, 75, 0 }, { 20, 50, 85 } };
	const int row = length <= 240 ? 0 : length <= 600 ? 1 : 2;
	int part;

	if (shot_hold_count < 0)
		return;
	tick -= scene_begun;
	for (part = 0; part <= row; part++)
		if (shot_hold_count < 256)
			shot_holds[shot_hold_count++] = tick + length * parts[row][part] / 100;
}

static volatile long frames_shown;      /* (since the start) */

/* the ticks this pass may run: ticks, or what the holds make of them */
long xbox_probe_ticks(long time, long ticks)
{
	static long scene_seen;
	static long hold_list[96], count = -1, next, seconds, phase = -1;
	const long *holds = hold_list;
	static const char *phases;
	static unsigned long long begun;
	const char *word;
	long now_phase, index;

	if (count < 0)
	{
		const char *text = port_xbox_getenv("HALO3_PROBE_HOLD");
		char *end;

		if (text && *text == 's')
		{
			shot_hold_count = 0;
			text = "";
		}
		for (count = 0; text && *text && count < 96; text = *end == ',' ? end + 1 : "")
		{
			hold_list[count++] = strtol(text, &end, 10);
			if (end == text)
				break;
		}
		/* (every <n> ticks from the first of two on: <first>,-<n>) */
		if (count == 2 && hold_list[1] < 0)
			for (index = 1; index < 96; index++, count = index)
				hold_list[index] = hold_list[index - 1] - (index == 1 ? hold_list[1] : hold_list[0] - hold_list[1]);
		seconds = setting_number("HALO3_PROBE_HOLD_SECONDS", 3);
		phases = port_xbox_getenv("HALO3_PROBE_PHASES");
		if (!phases || !*phases)
			phases = "n";
	}
	if (scene_number == 0)
	{
		probe_word = "";
		return ticks;
	}
	if (scene_seen != scene_changes)
	{
		scene_seen = scene_changes;
		next = 0;
		begun = 0;
		if (shot_hold_count > 0)
			shot_hold_count = 0;
	}
	if (shot_hold_count >= 0)
	{
		holds = shot_holds;
		count = shot_hold_count;
	}
	time -= scene_begun;
	while (next < count && holds[next] < time)
		next++;
	if (next >= count)
	{
		probe_word = "";
		return shot_hold_count >= 0 ? 5 : ticks;   /* (between a shot's holds and the next shot: quickly on) */
	}
	if (time < holds[next])
	{
		probe_word = "";
		return holds[next] - time < 12 ? holds[next] - time : 12;
	}
	if (!begun)
	{
		static unsigned long long waiting;
		static long first_frame;
		const unsigned long long now = nx_microseconds();

		if (!waiting)
		{
			waiting = now;
			first_frame = frames_shown;
		}
		if (now - waiting < 15000000ULL && (now - waiting < 1200000ULL || frames_shown - first_frame < 8))
			return 0;
		waiting = 0;
		begun = now;
		phase = -1;
	}
	now_phase = (long)((nx_microseconds() - begun) / (1000000ULL * (unsigned long long)(seconds > 0 ? seconds : 1)));
	for (word = phases, index = 0; index < now_phase && word; index++)
	{
		word = strchr(word, ',');
		word = word ? word + 1 : NULL;
	}
	if (!word)
	{
		begun = 0;
		next++;
		return 1;
	}
	probe_word = word;
	/* (build 110) a phase is told of when three frames have been drawn in it, and lasts from then on: on a slow machine the
	picture taken at once was still the phase before's */
	{
		static long phase_frame, phase_waited = -1;
		const unsigned long long now = nx_microseconds();

		if (now_phase != phase && phase_waited != now_phase)
		{
			phase_waited = now_phase;
			phase_frame = frames_shown;
		}
		if (now_phase != phase)
		{
			begun = now - (unsigned long long)now_phase * 1000000ULL * (unsigned long long)(seconds > 0 ? seconds : 1);
			if (frames_shown - phase_frame < 3)
				return 0;
			phase_waited = -1;
		}
	}
	if (now_phase != phase)
	{
		char text[80];

		phase = now_phase;
		snprintf(text, sizeof(text), "halo3-xbox: probe: tick %ld phase %ld\n", time + (scene_number > 0 ? scene_number * 100000L : 0L), phase);
		nx_print(text);
	}
	return 0;
}

/* ---------- the render thread below the main thread */

static PKTHREAD main_thread, render_thread;
static volatile unsigned long long render_last;   /* nx_microseconds at the end of the last frame drawn */
static volatile int render_low;
static volatile unsigned long render_raises;

static long render_floor_us(void)
{
	return console_pacing() ? floor_us : 0;
}

static void frame_drawn(void);

/* (build 102) HALO3_XBOX_GOVERNOR=1 (the default): how hard pressed the processor is, from the frames' average time: 0
(under about 45 ms a frame), 1, 2 (over about 60 ms) or 3 (over about 75 ms: under 13 frames a second). In the campaign the levels of detail nobody watches come and go
take shorter steps while it lasts: far bipeds' and vehicles' poses (objects.cpp) and far actors' thoughts (actors.cpp).
It moves one step at most once a second, and back only when the frames are clearly faster. 0: it stays at 0 */
int nx_pace_strain;

/* (build 102) and the drawing with it: how far away the models' full detail, the level's small pieces and the grass
reach, 1 (all of it) down to 0.7. It moves a hundredth a frame, so that they go one by one. 1 in cinematics
(nx_pace_eases, set each tick by objects.cpp; build 104: in multiplayer too) */
float nx_draw_ease = 1.0f;
int nx_pace_eases;

/* (build 102) the ticks still to run before the next frame is drawn (game.cpp's game_update_ticks) */
int nx_ticks_left;

static void strain_update(unsigned long long now)
{
	static long average_us, wanted = -1;
	static unsigned long long moved;
	const unsigned long long frame = now - render_last;

	if (wanted < 0)
		wanted = setting_number("HALO3_XBOX_GOVERNOR", 1) != 0;
	if (!wanted || !render_last || frame > 400000ULL)   /* (a load, a hitch) */
		return;
	average_us = average_us ? average_us + ((long)frame - average_us) / 16 : (long)frame;
	{
		static const float reach[4] = { 1.0f, 0.92f, 0.8f, 0.7f };
		const float target = reach[nx_pace_strain];

		if (!nx_pace_eases)
			nx_draw_ease = 1.0f;
		else if (nx_draw_ease < target - 0.01f)
			nx_draw_ease += 0.01f;
		else if (nx_draw_ease > target + 0.01f)
			nx_draw_ease -= 0.01f;
	}
	if (now - moved < 1000000ULL)
		return;
	{
		/* (up past the step's own limit, down only when clearly under the one below) */
		static const long up[3] = { 45000, 60000, 75000 }, down[3] = { 37000, 50000, 62000 };

		if (nx_pace_strain < 3 && average_us > up[nx_pace_strain])
			nx_pace_strain++;
		else if (nx_pace_strain > 0 && average_us < down[nx_pace_strain - 1])
			nx_pace_strain--;
		else
			return;
	}
	moved = now;
}

/* each frame the render thread finishes (main_render, after it is presented) */
void xbox_pace_render_frame(void)
{
	if (!render_thread)
		render_thread = KeGetCurrentThread();
	frames_shown++;
	{
		const unsigned long long now = nx_microseconds();

		strain_update(now);
		render_last = now;
	}
	frame_drawn();
	xbox_stall_frame();
	/* (AUDIT 72: not when the main thread draws the frames itself) */
	if (render_floor_us() > 0 && render_thread != main_thread)
	{
		if (!render_low)
		{
			render_low = 1;
			KeSetBasePriorityThread(render_thread, -1);
		}
	}
	else if (render_low)
	{
		render_low = 0;
		KeSetBasePriorityThread(render_thread, 0);
	}
}

/* each vertical blank (null_device.cpp's blank thread, above the game's threads): a render thread below the main
thread that has finished no frame for the floor's time goes back level with it until it finishes one */
void xbox_pace_blank(void)
{
	long floor;

	/* the stall watch looks from here: this thread runs above the game's */
	xbox_stall_blank();
	/* and Live's threads get the processor when they have gone without (nx_live.c) */
	nx_live_blank();
	if (!render_low || !render_thread)
		return;
	floor = render_floor_us();
	if (floor <= 0 || nx_microseconds() - render_last > (unsigned long long)floor)
	{
		render_low = 0;
		render_raises++;
		KeSetBasePriorityThread(render_thread, 0);
	}
}

/* whether the render thread runs below the main thread: background work that must not take the simulation's time
(the Live threads: nx_live.c) runs at the render thread's level then, and at the game's own otherwise (nothing below
two threads that are always ready would ever run) */
int xbox_pace_render_below(void)
{
	read_settings();
	return floor_us > 0;
}

/* ---------- the statistics: the log's window and the screen's */

struct pace_window
{
	int open, pacing;
	unsigned long long started, last;   /* nx_microseconds */
	long game_time;                     /* game_time_globals->time at the start */
	long limit;
	unsigned long running, renders, limited, most, raises;
	unsigned long long dropped_hundredths, blank_microseconds;
	unsigned long main_time, render_time, idle_time, threads_time, kernel_clock;
	unsigned long long gpu_waited;      /* (h3_opt3.py) nx_gpu_waited_microseconds at the start */
};

static struct pace_window log_window, show_window;
static char show_text[2][200];
static volatile int show_current = -1;
/* (h3_fpscounter.py) the frame counter's window (a second) and its line */
static struct pace_window fps_window;
static char fps_text[2][200];
static volatile int fps_current = -1;

static unsigned long processor_field(unsigned long offset)
{
	unsigned long value;

	__asm__ __volatile__("movl %%fs:(%1), %0" : "=r"(value) : "r"(0x28UL + offset));
	return value;
}

static unsigned long idle_time_now(void)
{
	const PKTHREAD idle = (PKTHREAD)processor_field(8);

	return idle ? idle->KernelTime : 0;
}

/* the processor time of every thread of the game's process (the kernel's counts), the main and render threads'
among them; walked at DPC level, where no thread can come or go */
static unsigned long threads_time_now(void)
{
	PKPROCESS process = KeGetCurrentThread()->ApcState.Process;
	PLIST_ENTRY head = &process->ThreadListHead, entry;
	unsigned long total = 0;
	int walked = 0;
	KIRQL irql = KeRaiseIrqlToDpcLevel();

	for (entry = head->Flink; entry && entry != head && walked < 200; entry = entry->Flink, walked++)
		total += CONTAINING_RECORD(entry, KTHREAD, ThreadListEntry)->KernelTime;
	KfLowerIrql(irql);
	return total;
}

static void window_open(struct pace_window *window, unsigned long long now, long game_time)
{
	memset(window, 0, sizeof(*window));
	window->open = 1;
	window->pacing = console_pacing();
	window->limit = xbox_pace_frame_ticks();
	window->started = window->last = now;
	window->game_time = game_time;
	window->raises = render_raises;
	window->main_time = main_thread ? main_thread->KernelTime : 0;
	window->render_time = render_thread ? render_thread->KernelTime : 0;
	window->idle_time = idle_time_now();
	window->threads_time = threads_time_now();
	window->kernel_clock = GetTickCount();
	window->gpu_waited = nx_gpu_waited_microseconds;
}

struct pace_report
{
	unsigned long real_ms, game_ms, percent, passes_tenths, ticks_hundredths, frames_tenths, tick_tenths_ms;
	unsigned long main_ms, render_ms, others_ms, idle_ms, kernel_ms, blank_ms, raises;
	long ticks;
};

static void window_measure(const struct pace_window *window, unsigned long long now, long game_time,
	struct pace_report *report)
{
	long others;

	report->real_ms = (unsigned long)((now - window->started) / 1000ULL);
	report->ticks = game_time - window->game_time;
	report->game_ms = (unsigned long)(report->ticks * 1000L / 30L);
	report->percent = report->real_ms ? report->game_ms * 100UL / report->real_ms : 0;
	report->passes_tenths = report->real_ms ? window->running * 10000UL / report->real_ms : 0;
	report->ticks_hundredths = window->running ? (unsigned long)(report->ticks * 100L) / window->running : 0;
	report->frames_tenths = report->real_ms ? window->renders * 10000UL / report->real_ms : 0;
	report->tick_tenths_ms = (unsigned long)(tick_average_us / 100L);
	report->main_ms = main_thread ? main_thread->KernelTime - window->main_time : 0;
	/* (AUDIT 72: the main thread drawing the frames is counted once, as the main thread) */
	report->render_ms = render_thread && render_thread != main_thread ?
		render_thread->KernelTime - window->render_time : 0;
	others = (long)(threads_time_now() - window->threads_time - report->main_ms - report->render_ms);
	report->others_ms = others > 0 ? (unsigned long)others : 0;
	report->idle_ms = idle_time_now() - window->idle_time;
	report->kernel_ms = GetTickCount() - window->kernel_clock;
	report->blank_ms = (unsigned long)(window->blank_microseconds / 1000ULL);
	report->raises = render_raises - window->raises;
}

static void log_report(const struct pace_window *window, unsigned long long now, long game_time)
{
	struct pace_report r;
	char text[600];

	window_measure(window, now, game_time, &r);
	snprintf(text, sizeof(text), "halo3-xbox: pace: %lu ms: game %lu ms (%lu%% of real time, %ld ticks), %lu passes "
		"(%lu.%lu a second, %lu.%02lu ticks a pass, at most %lu; %lu cut by the limit of %ld, %lu.%02lu ticks dropped), "
		"%lu frames drawn (%lu render thread raises); a tick %lu.%lu ms; the blank clock %lu ms, the kernel's %lu ms; "
		"processor: main %lu ms, render %lu ms, other threads %lu ms, idle %lu ms%s\n",
		r.real_ms, r.game_ms, r.percent, r.ticks, window->running, r.passes_tenths / 10UL, r.passes_tenths % 10UL,
		r.ticks_hundredths / 100UL, r.ticks_hundredths % 100UL, window->most, window->limited, window->limit,
		(unsigned long)(window->dropped_hundredths / 100ULL), (unsigned long)(window->dropped_hundredths % 100ULL),
		window->renders, r.raises, r.tick_tenths_ms / 10UL, r.tick_tenths_ms % 10UL, r.blank_ms, r.kernel_ms,
		r.main_ms, r.render_ms, r.others_ms, r.idle_ms,
		ab_seconds > 0 ? (window->pacing ? " [the console's pacing]" : " [the game's own pacing]") : "");
	nx_log_quiet(text);
}

static void show_report(const struct pace_window *window, unsigned long long now, long game_time)
{
	struct pace_report r;
	const int next = show_current == 0 ? 1 : 0;

	window_measure(window, now, game_time, &r);
	if (!r.kernel_ms)
		r.kernel_ms = 1;
	snprintf(show_text[next], sizeof(show_text[next]),
		"game %lu%% of real time  %lu.%lu frames/s\n%lu.%lu ticks a pass (at most %lu)  a tick %lu.%lu ms\n"
		"main %lu%%  render %lu%%  idle %lu%%  clock %lu%%",
		r.percent, r.frames_tenths / 10UL, r.frames_tenths % 10UL, r.ticks_hundredths / 100UL,
		r.ticks_hundredths % 100UL / 10UL, window->most, r.tick_tenths_ms / 10UL, r.tick_tenths_ms % 10UL,
		r.main_ms * 100UL / r.kernel_ms, r.render_ms * 100UL / r.kernel_ms, r.idle_ms * 100UL / r.kernel_ms,
		r.real_ms ? r.blank_ms * 100UL / r.real_ms : 0);
	show_current = next;
}

/* (h3_fpscounter.py) the frame counter's line: the frames finished over the second, and the memory in use and
free (nx_kernel.c xbox_memory_numbers), in tenths of a megabyte */
static void fps_report(const struct pace_window *window, unsigned long long now, long game_time)
{
	const unsigned long real_ms = (unsigned long)((now - window->started) / 1000ULL);
	const unsigned long tenths = real_ms ? window->renders * 10000UL / real_ms : 0;
	const int next = fps_current == 0 ? 1 : 0;
	unsigned long total = 0, free_bytes = 0, used_tenths, free_tenths;

	(void)game_time;
	xbox_memory_numbers(&total, &free_bytes);
	if (free_bytes > total)
		free_bytes = total;
	used_tenths = (unsigned long)((unsigned long long)(total - free_bytes) * 10ULL / 1048576ULL);
	free_tenths = (unsigned long)((unsigned long long)free_bytes * 10ULL / 1048576ULL);
	/* (h3_opt3.py) and the processor's shares over the second (the main thread's "game", the render thread's
	"draw", idle), the share of it the render thread waited for the GPU, and a tick's length */
	{
		struct pace_report r;
		unsigned long gpu_percent;

		window_measure(window, now, game_time, &r);
		if (!r.kernel_ms)
			r.kernel_ms = 1;
		gpu_percent = real_ms ? (unsigned long)((nx_gpu_waited_microseconds - window->gpu_waited) / 10ULL / real_ms) : 0;
		snprintf(fps_text[next], sizeof(fps_text[next]), "%lu.%lu fps  used %lu.%lu MB  free %lu.%lu MB\n"
			"game %lu%%  draw %lu%%  idle %lu%%  gpu %lu%%\na tick %lu.%lu ms",
			tenths / 10UL, tenths % 10UL, used_tenths / 10UL, used_tenths % 10UL, free_tenths / 10UL, free_tenths % 10UL,
			r.main_ms * 100UL / r.kernel_ms, r.render_ms * 100UL / r.kernel_ms, r.idle_ms * 100UL / r.kernel_ms, gpu_percent,
			r.tick_tenths_ms / 10UL, r.tick_tenths_ms % 10UL);
	}
	fps_current = next;
}

static void window_pass(struct pace_window *window, unsigned long long now, long game_time, int running, long ticks,
	int limited, long dropped_hundredths, long blank_microseconds, unsigned long long seconds,
	void (*report)(const struct pace_window *, unsigned long long, long))
{
	/* a loading screen or a new map (no passes for ten seconds, or the clock went back), or the measuring aid's next
	phase: a new window; a window's report covers its passes up to this one, whose ticks run after this call */
	if (!window->open || now - window->last > 10000000ULL || game_time < window->game_time ||
		window->pacing != console_pacing())
		window_open(window, now, game_time);
	else if (now - window->started >= seconds * 1000000ULL)
	{
		report(window, now, game_time);
		window_open(window, now, game_time);
	}
	window->last = now;
	if (running)
		window->running++;
	if (limited)
		window->limited++;
	if ((unsigned long)ticks > window->most)
		window->most = (unsigned long)ticks;
	if (dropped_hundredths > 0)
		window->dropped_hundredths += (unsigned long long)dropped_hundredths;
	if (blank_microseconds > 0)
		window->blank_microseconds += (unsigned long long)blank_microseconds;
}

/* each pass of the main loop that measured game time (game_time_update, on the main thread): the game's tick count
before the pass's ticks (they run after this), whether time ran, the ticks the pass runs, whether the limit cut it,
the ticks of real time it dropped (hundredths), and the blank clock's microseconds */
static unsigned long ticks_run; /* the ticks the passes ran since the start (nx_profile.c's reports) */

unsigned long nx_pace_ticks(void)
{
	return ticks_run;
}

void xbox_pace_frame(long game_time, int running, long ticks, int limited, long dropped_hundredths,
	long blank_microseconds)
{
	unsigned long long now;

	if (running && ticks > 0)
		ticks_run += (unsigned long)ticks;
	read_settings();
	passes++;
	xbox_stall_game_time(game_time);
	if (!main_thread)
		main_thread = KeGetCurrentThread();
	if (log_seconds <= 0 && !show && !fps_visible)
		return;
	now = nx_microseconds();
	if (log_seconds > 0)
		window_pass(&log_window, now, game_time, running, ticks, limited, dropped_hundredths, blank_microseconds,
			(unsigned long long)log_seconds, log_report);
	if (show)
		window_pass(&show_window, now, game_time, running, ticks, limited, dropped_hundredths, blank_microseconds,
			2ULL, show_report);
	if (fps_visible)
		window_pass(&fps_window, now, game_time, running, ticks, limited, dropped_hundredths, blank_microseconds,
			1ULL, fps_report);
}

/* (each frame drawn, for both windows) */
static void frame_drawn(void)
{
	log_window.renders++;
	show_window.renders++;
	fps_window.renders++;
}

/* the screen's lines (xr_game.c draws them over each frame), or NULL: HALO3_XBOX_PACE_SHOW off, or nothing measured
yet */
const char *xbox_pace_overlay(void)
{
	const int current = show_current;

	if (show && current >= 0)
		return show_text[current];
	/* (h3_fpscounter.py) else the frame counter, when it is shown */
	{
		const int fps = fps_current;

		return fps_visible && fps >= 0 ? fps_text[fps] : NULL;
	}
}

/* (h3_fpscounter.py) D-pad up and Y pressed together (nx_input.c): the frame counter shown or hidden; a new
second's count starts when it is shown */
void xbox_pace_toggle_fps_counter(void)
{
	read_settings();
	fps_current = -1;
	fps_window.open = 0;
	fps_visible = !fps_visible;
	nx_log_quiet(fps_visible ? "halo3-xbox: pace: the frame counter shown (D-pad up and Y)\n" :
		"halo3-xbox: pace: the frame counter hidden (D-pad up and Y)\n");
}
