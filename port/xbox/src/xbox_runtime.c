/*
XBOX_RUNTIME.C

The process hooks upstream's shared runtime asks of its host
(port/sdk/runtime/port_runtime.h, config_host.h, audio/audio_host.h,
input/port_input.h), for the console.

Settings: upstream reads them with getenv (the HALO3_* names) and from
halo3.ini (port/sdk/runtime/port_config.c). nxdk's C library has no
environment, so the Xbox build renames getenv to port_xbox_getenv
(port/xbox/build/xbox.cmake), which reads the table here: the console's
defaults below, then halo3.ini beside the XBE (D:\halo3.ini), which
port_config_init loads through setenv.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"
#include "nx_liveui.h" /* LIVE UI */
#include "../../sdk/audio/audio_host.h"
#include "../../sdk/input/port_input.h"

/* ---------- settings */

#define SETTING_COUNT 112
#define SETTING_NAME 48
#define SETTING_VALUE 240

static struct
{
	char name[SETTING_NAME];
	char value[SETTING_VALUE];
} settings[SETTING_COUNT];
static int setting_count;

/* the console's defaults (halo3.ini or the test disc's settings replace them):
no sound device yet (the engine still runs its voices: audio_output.c).
System link is on, as on the Xbox 360 (port/sdk/online/lan.c over
nx_lan.c): the console sees and joins the System Link games of the PC
port's builds and of other consoles, on UDP port 3074. HALO3_LAN_PEER
(ip[:port], comma-separated) also sends its broadcasts to machines a
broadcast does not reach (another subnet, an emulator's NAT).
HALO3_LIVE_SERVER (http://... or https://...) turns on Xbox Live through
that server (live.c over nx_live.c): off unless a disc or halo3.ini sets it */
static const char *const console_defaults[][2] =
{
	/* sound (xbox_sound.c): HALO3_XBOX_AUDIO 1 plays the map's sound bank (maps\<map>.h3s), 0 none (the game then
	makes no voices at all); HALO3_XBOX_VOLUME 0 to 200; HALO3_XBOX_SOUND_SET auto (every sound), full or small (a
	few, held in memory) */
	{ "HALO3_NO_AUDIO", "0" },
	{ "HALO3_XBOX_AUDIO", "1" },
	{ "HALO3_XBOX_VOLUME", "100" },
	{ "HALO3_XBOX_SOUND_SET", "auto" },
	{ "HALO3_LAN", "1" },
	/* XBOX LIVE, THE SWITCH. Upstream's client (port/sdk/online/live.c over nx_live.c and nx_tls.c) is on when this
	names a server and off when it is empty: then nothing of it runs and nothing leaves the console.
	"https://slopboxlive.com" is upstream's own server and the PC port's default, which port_config.c would apply
	here too were this line not here (it did, in the builds of discs 46 to 48). On, the console signs player 1's
	profile in by itself at start-up, which makes an account there under the profile's name, and tells the server
	it is there every 15 seconds: the player's to choose, so off until asked. A disc's halo3-xbox.txt
	(HALO3_LIVE_SERVER=...) or halo3.ini's live_server turns it on. */
	/* ON: the user's decision of 2026-12-01 (networking always on, no switch in the game). */
	{ "HALO3_LIVE_SERVER", "https://slopboxlive.com" },
	/* 0: the game's threads never wait for a Live sign-in nor run one: the Live worker does, and a server that
	cannot be reached costs the game nothing. 1: upstream's way: the first sign-in runs on the thread that asks and
	every caller waits while one runs (with no route to the server, a stop of the game for as long as each try
	takes, every 60 s) */
	{ "HALO3_XBOX_LIVE_WAIT", "0" },
	/* 1: Live's economies for one 733 MHz processor: a kept connection is used again for 18 s (the heartbeat every
	15 s and the invites' poll every 5 s then ride one connection instead of a TLS handshake each time), TLS sessions
	are resumed, and Live's threads run level with the render thread (below the main thread). 0: upstream's way in all
	three */
	{ "HALO3_XBOX_LIVE_LEAN", "1" },
	/* the stall watch (nx_stall.c): a pass of the main loop longer than this many milliseconds is a stall: logged
	with every thread's place, counted for the memory report (BACK and both sticks); 0 off.
	HALO3_XBOX_STALL_PHYSICS=1 also logs Havok's weld penetrations every five seconds (a measuring aid) */
	{ "HALO3_XBOX_STALL_MS", "1000" },
	{ "HALO3_XBOX_STALL_PHYSICS", "0" },
	{ "HALO3_FPS", "30" },
	{ "HALO3_INTERPOLATE", "0" },
	/* the start-up's tests (nx_gpu_test.c): off by default so boots go straight
	to the game without exercising untested GPU/SEH/file paths. Enable via
	halo3-xbox.txt or halo3.ini when diagnosing a console. */
	{ "HALO3_XBOX_GPU_TEST", "0" },
	{ "HALO3_XBOX_RENDER_TEST", "0" },
	{ "HALO3_XBOX_FILE_SELFTEST", "0" },
	{ "HALO3_XBOX_SSE_SELFTEST", "0" },
	{ "HALO3_XBOX_POOL_PAUSE", "0" },
	{ "HALO3_XBOX_MEM_PROBE", "1" },
	{ "HALO3_XBOX_NETWORK", "1" },
	{ "HALO3_XBOX_REMOTE", "1" },
	/* what the main menu's QUIT TO XBOX DASHBOARD and the network's EXIT start (nx_exit_to_launcher): an XBE on C:, E:, F: or G:;
	empty, or not there: the dashboard */
	{ "HALO3_XBOX_LAUNCHER", "E:\\DEVKIT\\0_NXLauncher\\default.xbe" },
	/* 1: the front side bus (and with it the processor and the memory) at the clock port/xbox/tools/ramtest found good
	on this console and left in T:\clock.txt; without that file nothing changes. 0: the console's own clock */
	{ "HALO3_XBOX_OVERCLOCK", "0" },
	{ "HALO3_XBOX_FLOAT_Z", "1" },
	{ "HALO3_XBOX_LOW_GPU_POOL", "0" },
	{ "HALO3_XBOX_WC_CACHE", "1" },
	{ "HALO3_XBOX_SHADOWS", "0" },
	/* the games Theater records until somebody chooses in the menu (Settings > THEATER): "multiplayer", "all" or "none" */
	{ "HALO3_XBOX_THEATER", "multiplayer" },
	/* persistent HDD log file ("auto": T:\halo3.log with Z:\halo3.log fallback,
	rotated to *.prev.log; "0": disabled) and optional UDP log target override */
	{ "HALO3_XBOX_LOG_FILE", "auto" },
	{ "HALO3_XBOX_LOG_HOST", "" },
	{ "HALO3_XBOX_LOG_PORT", "9999" },
	/* 1: force a full cache write-back (wbinvd) at the start of every frame;
	0: write back only after CPU writes to GPU-visible memory (default) */
	{ "HALO3_XBOX_FRAME_WBINVD", "0" },
	/* the game's picture: "auto" is the dashboard's (xbox_game_resolution): 640x480, or 854x480 (16:9, which the
	renderer squeezes into the same 640x480 frame buffer) when its video settings say widescreen; not the Xbox 360's
	1152x640. A WxH here is taken as it is. */
	{ "HALO3_RESOLUTION", "auto" },
	/* saves, profiles and the console's identity file go to the title's
	folder on the hard disk; beside the executable is the disc */
	/* (the folder chooser of xbox_storage.c is not wired in yet: without this the settings code takes the
	disc's folder, which cannot be written) */
	{ "HALO3_DATA", "T:" },
	/* the utility drive (cache0: the maps the game copies before it plays them, 65 + 190 + 256 MB slots for the menu,
	shared.map and a multiplayer map; cache1: the saved states): "auto" is a cache partition with room
	(xbox_storage.c xbox_utility_root), a folder forces one */
	{ "HALO3_UTILITY", "auto" },
	/* the sampling profiler (nx_profile.c): seconds a report; 0 is off */
	{ "HALO3_XBOX_PROFILE", "0" },
	/* the game state's copy for the render thread: 1 = only the pages that changed (nx_kernel.c's
	xbox_mirror_copy), 0 = the whole region every time, as the game did. By pages a copy moves about a tenth of
	what a whole one does, in the menu and in a game; whole copies were a fifth to a third of the main thread's
	time. (ab: whole and by pages in turn, for an A/B run with HALO3_XBOX_AB=1; HALO3_XBOX_MIRROR_CHECK=1
	compares each copy by pages with its primary, a test) */
	{ "HALO3_XBOX_MIRROR_PAGES", "1" },
	/* an aligned SSE access to a misaligned address (the game's vector types cast from memory the Xbox 360 had
	aligned only by its layout): 1 = done the slow way and the game goes on, counted and its places logged
	(nx_crash.c sse_fixup; a start-up test turns it off if it does not work), 0 = reported as a crash */
	{ "HALO3_XBOX_SSE_FIXUP", "1" },
	/* Sound. The console has no sound output yet (the sink in this file discards what it is given) and the game's
	sounds are XMA, which only software decodes here. HALO3_NO_AUDIO=1 (above) fails XAudioInitialize, but the game
	goes on creating and feeding voices all the same, and the engine went on decoding and mixing them: a quarter of
	the processor in the main menu for sound nobody heard. With HALO3_XBOX_SOUND=0 the engine only keeps time for the
	game's voices (their buffers, loops and callbacks, on the clock), decoding and mixing nothing
	(port/sdk/audio/xaudio_engine.cpp); 1 runs the whole engine. */
	{ "HALO3_XBOX_SOUND", "0" },
	/* the test rig's scripted controllers (port_input_hardware_state below); empty: none */
	{ "HALO3_XBOX_INPUT_SCRIPT", "" },
	/* a level's sky: "gradient" (two colours behind the level, RRGGBB; the converted maps carry no sky) or "model"
	(the map's sky object); the main menu always draws its own */
	{ "HALO3_XBOX_SKY", "gradient" },
	/* a level's flocks (its birds): 0 none are made (tu/ailibxbox/ai_flocks.cpp's override), 1 as the map has them */
	{ "HALO3_XBOX_FLOCKS", "0" },
	/* the AI's level of detail (tu/ailibxbox/actors.cpp's override): THROTTLE 1 is the engine's own throttled mode (5
	actors a tick refresh what they perceive instead of 10, a search for a firing position tests the line of sight from
	10 places instead of 40; PERCEPTION sets how many actors a tick re-check what they see: 3 since build 80, the
	throttled mode's own 5, the original 10); LOD 1 lets every actor think only every EVERY ticks however close it is
	(3: every third tick), one tick less often for each STEP world units between it and the nearest player (every fourth
	tick from 8 units, every fifth from 16, ...), and never less often than every MOST ticks (build 80; build 79 had 2,
	10 and 8; scripted actors and drivers think every tick); 0 turns either off. A world unit is about 3 m. */
	{ "HALO3_XBOX_AI_THROTTLE", "1" },
	{ "HALO3_XBOX_AI_PERCEPTION", "3" },
	{ "HALO3_XBOX_AI_LOD", "1" },
	{ "HALO3_XBOX_AI_EVERY", "3" },
	{ "HALO3_XBOX_AI_STEP", "8" },
	{ "HALO3_XBOX_AI_MOST", "12" },
	/* two more levels of detail for the campaign (build 82; tu/objectslibxbox/objects.cpp's override, havok.cpp's):
	PHYSICS_EVERY 2 would step the physics (Havok) every second tick, over both ticks' time, except while a player sits in
	a vehicle, while a cinematic plays and outside the campaign; measured on The Covenant it cost MORE (Havok's continuous
	collision splits a longer step at more impacts and solves again: its solver 60% busier), so 1, every tick as the game
	has it, is the default; ANIMATION_LOD 1 lets a
	biped farther than ANIMATION_NEAR world units from every player keep its animated pose for a tick instead of working
	it out again: every second tick from there, one tick less often each ANIMATION_STEP units farther, at least every
	ANIMATION_MOST ticks (where it stands, its hit boxes and what it carries still move every tick); 0 turns it off. */
	{ "HALO3_XBOX_PHYSICS_EVERY", "1" },
	{ "HALO3_XBOX_ANIMATION_LOD", "1" },
	{ "HALO3_XBOX_ANIMATION_NEAR", "5" },
	{ "HALO3_XBOX_ANIMATION_STEP", "8" },
	{ "HALO3_XBOX_ANIMATION_MOST", "4" },
	/* (build 102) a biped keeping its pose (above) keeps its node matrices too, moved along with its body, in place of
	working them all out again and setting its feet on the ground every tick; they are set with its next pose. 0: as
	build 101 */
	{ "HALO3_XBOX_POSE_CARRY", "1" },
	/* (build 102) how many lens flares a frame have the line to them tested against the level; only those in the picture
	are. 12: as build 101, those behind the camera too */
	{ "HALO3_XBOX_FLARE_TESTS", "4" },
	/* (build 102, the campaign) an actor that does not think this tick (AI_EVERY, AI_STEP) does not look itself over
	either; 0: every tick, as build 101 */
	{ "HALO3_XBOX_AI_INPUT", "1" },
	/* (build 102, the campaign) drivers and pilots more than 12 world units from the players think on every second tick,
	past 40 units on every third, nearer ones not on the first of two ticks before a frame (1: every tick, as build 101) */
	{ "HALO3_XBOX_AI_DRIVERS", "2" },
	/* (build 102, the campaign) actors under a script more than 20 world units from the players think on every second tick,
	but not in a cinematic (0: every tick, as build 101) */
	{ "HALO3_XBOX_AI_SCRIPTED", "1" },
	/* (build 102, the campaign) past this many world units from the players the hands and feet of men are not set exactly on
	what they hold or drive (0: at every distance, as build 101) */
	{ "HALO3_XBOX_FAR_HANDS", "10" },
	/* (build 102, the campaign) vehicles this many world units from the players (and not theirs) work out their moving
	parts on every second to ANIMATION_MOST-th tick, as the bipeds do (0: every tick); POSE_MIXING: what only a pose shows
	waits for it (0: every tick) */
	{ "HALO3_XBOX_VEHICLE_POSES", "12" },
	{ "HALO3_XBOX_POSE_MIXING", "1" },
	/* (build 102) a unit whose aim is at rest, with nothing changed that it depends on, keeps it (0: works it out again
	every tick) */
	{ "HALO3_XBOX_AIM_REST", "1" },
	/* (build 102, the campaign) a far unit's aim turns for two ticks on every second one while its pose waits (1: every
	tick) */
	{ "HALO3_XBOX_AIM_EVERY", "2" },
	/* (build 102, the campaign) the dust under aircraft on every third tick, and none 40 world units away (1: every tick) */
	{ "HALO3_XBOX_PLANE_EFFECTS", "3" },
	/* (build 102, the campaign) the ground under a far vehicle (more than 12 world units; no player aboard) and its springs
	are looked at on every fourth tick, a fast one's ground sooner, a near one's ground on every second, and what was found
	last used between (1: every tick, or by the vehicle's own period) */
	{ "HALO3_XBOX_VEHICLE_GROUND", "4" },
	/* (build 102, the campaign) what the ground under each biped is made of (the sound of its steps) is read from the
	terrain's blend map once in a square of so many hundredths of a world unit (0: for every biped on every tick) */
	{ "HALO3_XBOX_GROUND_MATERIAL", "25" },
	/* (build 102, the campaign) below 30 frames a second two ticks run before each frame: the first, which nobody sees,
	works out no poses but the players', and far riders stay a tick behind their vehicles in it (0: it does) */
	{ "HALO3_XBOX_UNSEEN_TICKS", "1" },
	/* (build 102, the campaign) while the frames are slow (over about 45 and 60 ms) the levels of detail above take
	shorter steps of distance: far bipeds' and vehicles' poses, far actors' thoughts (0: always the settings' own) */
	{ "HALO3_XBOX_GOVERNOR", "1" },
	/* (build 102) a bullet's or a blast's mark that would be less than this many pixels across is not made (0: made) */
	{ "HALO3_XBOX_SMALL_DECALS", "6" },
	/* (build 102) an object less than this many pixels across is not drawn (0: drawn) */
	{ "HALO3_XBOX_SMALL_OBJECTS", "4" },
	/* (build 102) a model gives way to its simpler one at this share (hundredths) of its tag's distance: 480 lines are
	three quarters of the 640 the distances were chosen for (100: at the tag's distance) */
	{ "HALO3_XBOX_MODEL_LOD", "75" },
	/* the game's pace (port/xbox/src/nx_pace.c): the most game ticks one pass of the main loop may run (2 is the
	game's own, which ran the console's games in slow motion), no more than fit in the budget's milliseconds by the
	ticks' measured cost (at least two; 0 no budget), and the render thread below the main thread unless it has
	finished no frame for the floor's milliseconds (0: level with it, as the game had it) */
	{ "HALO3_XBOX_FRAME_TICKS", "8" },
	{ "HALO3_XBOX_FRAME_BUDGET_MS", "100" },
	{ "HALO3_XBOX_RENDER_FLOOR_MS", "0" },   /* (h3_testers.py) 250 starved the frames: 2-5 a second */
	/* seconds between the log's pace lines (the game's speed against real time, passes, frames, a tick's cost, the
	processor's time by thread); 0 none. 1 to PACE_SHOW draws them on the screen, for a console whose log reaches
	nobody. PACE_AB (seconds) alternates the game's own pacing and the console's: a measuring aid. */
	{ "HALO3_XBOX_PACE_LOG", "10" },
	{ "HALO3_XBOX_PACE_SHOW", "0" },
	{ "HALO3_XBOX_PACE_AB", "0" },
	/* (h3_fpscounter.py) the frame counter in the top left (nx_pace.c): 0 hidden until D-pad up and Y are pressed
	together, which show and hide it; 1 shown from the start */
	{ "HALO3_XBOX_FPS_COUNTER", "0" },
	/* the level's baked lightmap as a second texture over its surfaces (a converted map's): 0 off */
	{ "HALO3_XBOX_LIGHTMAP", "1" },
	/* the first person arms' hand-on-the-weapon adjustment (first_person_weapons.cpp's override): 0 off */
	{ "HALO3_XBOX_FP_IK", "1" },
	/* the field of view a profile has until it chooses one in Settings > Game Controls > FIELD OF VIEW (xbox_fov.c):
	horizontal degrees, 60 to 110 in fives; 70 is the game's own */
	{ "HALO3_XBOX_FOV", "70" },
	/* whose detail settings the game draws with: a split screen's of this many players (1 the full detail, 4 the
	least: tu/blamlibxbox/main_render.cpp's override) */
	{ "HALO3_XBOX_DETAIL_PLAYERS", "4" },
	/* (build 86) the level's decorators (ferns, vines, grass: render_structure.cpp, xr_game.c) at the distance the game
	gives them on a split screen of this many players, whatever the detail above (1 the full distance, 4 none): 0 none */
	{ "HALO3_XBOX_DECORATORS", "3" },
	/* how bright a level under its lightmap is drawn (port/xbox/render/xr_game.c light_gain) */
	{ "HALO3_XBOX_LIGHT_GAIN", "1.8" },
	/* 1: the renderer logs each skinned vertex buffer once (xr_game.c skinned_debug) */
	{ "HALO3_XBOX_MESH_DEBUG", "0" },
	/* the sky's gradient (port/xbox/render/xr_game.c, xr_water.c), hex RGB: empty, the level's dome where the renderer's
	table has one (High Ground), else 2F5FA8 overhead and B9D2EC at the horizon. (Build 87: these were the defaults
	here, so the settings always won over the level's dome.) */
	{ "HALO3_XBOX_SKY_ZENITH", "" },
	{ "HALO3_XBOX_SKY_HORIZON", "" },
	/* a level's water (port/xbox/render/xr_water.c): 0 off, 1 cheap (a tinted surface under one ripple texture), 2
	full (moving waves that mirror the sky); "auto": full, cheap on a console of 64 MB */
	{ "HALO3_XBOX_WATER", "auto" },
	/* how many particles the renderer keeps and draws at a time (port/xbox/render/xr_particles.c): 0 none, up to
	512; "auto": 256, 96 on a console of 64 MB */
	{ "HALO3_XBOX_PARTICLES", "auto" },
};

static void disc_settings(void);

static int setting_find(const char *name)
{
	int index;

	for (index = 0; index < setting_count; index++)
	{
		if (!strcmp(settings[index].name, name))
			return index;
	}
	return -1;
}

int port_config_host_setenv(const char *name, const char *value)
{
	int index;

	if (!name || strlen(name) >= SETTING_NAME || (value && strlen(value) >= SETTING_VALUE))
		return 0;
	index = setting_find(name);
	if (index < 0)
	{
		if (!value)
			return 1;
		if (setting_count >= SETTING_COUNT)
			return 0;
		index = setting_count++;
		strcpy(settings[index].name, name);
	}
	if (!value)
	{
		/* unset: the last entry takes its place */
		settings[index] = settings[--setting_count];
		return 1;
	}
	strcpy(settings[index].value, value);
	return 1;
}

static void settings_initialize(void)
{
	static int initialized;
	unsigned index;

	if (initialized)
		return;
	initialized = 1;
	for (index = 0; index < sizeof(console_defaults) / sizeof(console_defaults[0]); index++)
		port_config_host_setenv(console_defaults[index][0], console_defaults[index][1]);
	disc_settings();
}

/* The console layer's own settings for one disc: halo3-xbox.txt beside the
executable, a NAME=value on each line (port/xbox/tools/xbox_disc.py
--setting). halo3.ini is upstream's file and knows only upstream's keys; a
test disc sets the console's here (the profiler, the texture size). */
static void disc_settings(void)
{
	static char text[2048];
	HANDLE file = CreateFileA("D:\\halo3-xbox.txt", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	DWORD size = 0;
	char *line;

	if (file == INVALID_HANDLE_VALUE)
		return;
	if (!ReadFile(file, text, sizeof(text) - 1, &size, NULL))
		size = 0;
	CloseHandle(file);
	text[size] = 0;
	for (line = text; *line; )
	{
		char *end = line, *equals;

		while (*end && *end != '\n' && *end != '\r')
			end++;
		if (*end)
			*end++ = 0;
		while (*end == '\n' || *end == '\r')
			end++;
		equals = strchr(line, '=');
		if (equals && equals > line && line[0] != '#' && line[0] != ';')
		{
			*equals = 0;
			port_config_host_setenv(line, equals + 1);
		}
		line = end;
	}
}

const char *xbox_utility_root(void);   /* xbox_storage.c */

/* HALO3_RESOLUTION "auto": the size the game renders at, from the dashboard's video settings (nx_video.c). 640x480 on
a 4:3 display. On a widescreen one, 854x480: 480 lines' worth of 16:9 in square pixels, the display XGetVideoMode then
reports (port/sdk/xam/xconfig.c), so the game lays out its 16:9 picture itself (Hor+ views, the widescreen HUD and
menus); the renderer scales every window of the game's to the 640-column frame buffer, and the encoder's widescreen
signal has the television stretch it back. */
static const char *xbox_game_resolution(void)
{
	static char text[16];

	if (!text[0])
		snprintf(text, sizeof(text), "%lux480", nx_video_logical_width());
	return text;
}

char *port_xbox_getenv(const char *name)
{
	int index;

	settings_initialize();
	index = name ? setting_find(name) : -1;
	if (index >= 0 && !strcmp(name, "HALO3_UTILITY") && !strcmp(settings[index].value, "auto"))
		return (char *)xbox_utility_root();
	if (index >= 0 && !strcmp(name, "HALO3_RESOLUTION") && !strcmp(settings[index].value, "auto"))
		return (char *)xbox_game_resolution();
	return index >= 0 ? settings[index].value : NULL;
}

const char *port_config_host_getenv(const char *name)
{
	return port_xbox_getenv(name);
}

/* halo3.ini lives beside the XBE */
int port_config_host_config_directory(char *path, unsigned long size)
{
	if (size < 3)
		return 0;
	strcpy(path, "D:");
	return 1;
}

int port_config_host_current_directory(char *path, unsigned long size)
{
	return port_config_host_config_directory(path, size);
}

int port_config_host_absolute(const char *path)
{
	return path && (path[0] == '\\' || (path[0] && path[1] == ':'));
}

int port_config_host_file_exists(const char *path)
{
	return path && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

/* the console always has its television */
int port_config_host_display(void)
{
	return 1;
}

int port_audio_getenv(const char *name, char *value, unsigned capacity)
{
	const char *found = port_xbox_getenv(name);

	if (!found || !capacity)
		return 0;
	strncpy(value, found, capacity - 1);
	value[capacity - 1] = 0;
	return 1;
}

/* ---------- the process */

void port_write_error(const char *text)
{
	if (text)
		nx_print(text);
}

void port_exit(int code)
{
	char text[64];
	unsigned long port;

	snprintf(text, sizeof(text), "halo3-xbox: exit %d\n", code);
	nx_print(text);
	nx_log_flush();
	for (port = 0; port < NX_INPUT_PORTS; port++)
		nx_input_rumble(port, 0, 0);
	/* the player left; anything else is a failure, whose notice exit shows (nx_kernel.c exit_notice) */
	if (code == 0)
		nx_exit_to_launcher();
	exit(code);
}

/* nxdk's C library runs the atexit handlers in exit */
void port_run_atexit(void)
{
}

/* the crash frames are nx_crash.c's (main and each thread) */
void port_install_crash_handler(void)
{
}

/* no poisoned retail data on the console: stubgen's data stubs are plain */
typedef struct
{
	void *address;
	unsigned int size;
	const char *name;
} port_poisoned_datum;

const port_poisoned_datum port_poison_table[1] = { { 0, 0, 0 } };
const unsigned int port_poison_count = 0;

void port_protect_poisoned_data(void)
{
}

int port_poisoned_access(const void *address)
{
	(void)address;
	return 0;
}

void port_set_page_access(void *address, unsigned long size, int accessible)
{
	(void)address;
	(void)size;
	(void)accessible;
}

void port_set_page_protection(void *address, unsigned long size, int access)
{
	(void)address;
	(void)size;
	(void)access;
}

int port_host_random(void *buffer, unsigned long size)
{
	unsigned char *bytes = buffer;
	unsigned long index;

	for (index = 0; index < size; index++)
		bytes[index] = (unsigned char)(nx_random() >> 13);
	return 1;
}

int port_window_is_focused(void)
{
	return 1;
}

/* waits until the performance counter reaches a value (the null device paces
its vertical blanks by it): asleep, whole milliseconds at a time, never
spinning. The blank thread runs above the game's threads (null_device.cpp),
so a spin there would take the processor from the game for up to two
milliseconds a blank; a blank comes up to a clock tick late instead, and the
clock still counts every one. */
void port_sleep_until_counter(long long counter)
{
	LARGE_INTEGER now, frequency;

	QueryPerformanceFrequency(&frequency);
	for (;;)
	{
		long long left, milliseconds;

		QueryPerformanceCounter(&now);
		left = counter - now.QuadPart;
		if (left <= 0)
			return;
		/* (the kernel ends a sleep at a clock tick: up to one late, so one less than the whole milliseconds left) */
		milliseconds = left * 1000 / frequency.QuadPart;
		Sleep(milliseconds > 1 ? (DWORD)(milliseconds - 1) : 1);
	}
}

/* the dashboard's language (XC_LANGUAGE: 1 English .. 6 Italian, 7 Korean,
8 traditional Chinese, 9 Portuguese), as the 360's XGetLanguage numbers
them: the same order */
unsigned long port_host_language(void)
{
	unsigned long language = nx_language();

	return language ? language : 1;
}

/* ---------- sound: a sink that takes the frames and plays nothing yet
(the APU path comes with the sound converter: port/xbox/PLAN.md) */

static int null_sink_write(const float *frames, unsigned count)
{
	(void)frames;
	(void)count;
	return 1;
}

static void null_sink_close(void)
{
}

int port_audio_host_open(const char *forced, unsigned channels, port_audio_sink *sink)
{
	(void)forced;
	sink->name = "silent";
	sink->channels = channels;
	sink->exact = 1;
	sink->write = null_sink_write;
	sink->close = null_sink_close;
	return 1;
}

static void (*audio_thread_main)(void);
static HANDLE audio_thread;

static unsigned long __stdcall audio_thread_entry(void *parameter)
{
	(void)parameter;
	audio_thread_main();
	return 0;
}

void port_audio_host_thread_start(void (*main_routine)(void))
{
	audio_thread_main = main_routine;
	audio_thread = nx_create_thread(0x10000, audio_thread_entry, NULL, 0, NULL);
}

void port_audio_host_thread_join(void)
{
	if (audio_thread)
	{
		WaitForSingleObject(audio_thread, INFINITE);
		CloseHandle(audio_thread);
		audio_thread = NULL;
	}
}

void port_audio_host_sleep_us(unsigned microseconds)
{
	Sleep(microseconds >= 1000 ? microseconds / 1000 : 1);
}

unsigned long long port_audio_host_time_us(void)
{
	return nx_microseconds();
}

/* sound capture to a file is a PC tool */
void *port_audio_host_file_create(const char *path)
{
	(void)path;
	return NULL;
}

int port_audio_host_file_write(void *file, const void *data, unsigned bytes)
{
	(void)file;
	(void)data;
	(void)bytes;
	return 0;
}

void port_audio_host_file_update_header(void *file, const void *header, unsigned bytes)
{
	(void)file;
	(void)header;
	(void)bytes;
}

void port_audio_host_file_close(void *file)
{
	(void)file;
}

void port_audio_log(const char *text)
{
	port_write_error(text);
}

int port_audio_trace_enabled(void)
{
	return 0;
}

unsigned port_audio_trace_time_ms(void)
{
	return (unsigned)(nx_microseconds() / 1000);
}

/* ---------- controllers: the console's gamepads in the 360's layout */

#define XAPI_ANALOG_THRESHOLD 0x20
static int input_started;

static void input_start(void)
{
	if (!input_started)
	{
		input_started = 1;
		nx_input_start();
	}
}

/* Scripted controllers, for the test rig: HALO3_XBOX_INPUT_SCRIPT="<seconds>:<button>[@<controller>][:<hold ms>],..."
(the test disc's halo3-xbox.txt). The seconds count from the first frame the game showed (nx_gpu_show_frames: the
logos start there), so a script reaches the same menu whatever the load took. Buttons: up down left right (the
D-pad), a b x y, start back guide, lb rb, lt rt, and the sticks pushed all the way: lsup lsdown lsleft lsright rsup
rsdown rsleft rsright; "none" presses nothing (an entry that only names a controller). A press is held 300 ms unless
it says otherwise. The controller is the game's number for it, 0 to 3, as upstream's HALO3_INPUT_SCRIPT numbers them
("a@1" is the second controller's A); an entry without one is the first controller's. The presses are added to what
a real controller in that port does; a port with no controller in it that the script names (any script names the
first) has the script alone as its controller: a split screen's players 2 to 4 on a machine with one pad. Off unless
the setting is given. */
#define SCRIPT_MAXIMUM 48

static struct
{
	unsigned long at, until;       /* milliseconds after the first shown frame */
	unsigned short buttons;
	unsigned char left_trigger, right_trigger;
	unsigned char logged;
	unsigned char polls;            /* reads of the controller that saw the press */
	unsigned char controller;       /* 0 to 3 */
	short lx, ly, rx, ry;
} script[SCRIPT_MAXIMUM];
static int script_count = -1;
static unsigned script_controllers;    /* a bit for each controller the script names */

static void script_parse(void)
{
	const char *text = port_xbox_getenv("HALO3_XBOX_INPUT_SCRIPT");

	script_count = 0;
	script_controllers = 0;
	while (text && *text && script_count < SCRIPT_MAXIMUM)
	{
		char name[12];
		unsigned long seconds = 0, tenths = 0, hold = 300, controller = 0;
		int length = 0;

		while (*text == ',' || *text == ' ')
			text++;
		while (*text >= '0' && *text <= '9')
			seconds = seconds * 10 + (unsigned long)(*text++ - '0');
		if (*text == '.')
		{
			text++;
			if (*text >= '0' && *text <= '9')
				tenths = (unsigned long)(*text++ - '0');
			while (*text >= '0' && *text <= '9')
				text++;
		}
		if (*text != ':')
			break;
		text++;
		while (*text && *text != ':' && *text != ',' && *text != '@' && length < (int)sizeof(name) - 1)
			name[length++] = *text++;
		name[length] = 0;
		if (*text == '@')
		{
			text++;
			while (*text >= '0' && *text <= '9')
				controller = controller * 10 + (unsigned long)(*text++ - '0');
		}
		if (*text == ':')
		{
			text++;
			hold = 0;
			while (*text >= '0' && *text <= '9')
				hold = hold * 10 + (unsigned long)(*text++ - '0');
		}
		if (controller >= NX_INPUT_PORTS)
			continue;
		memset(&script[script_count], 0, sizeof(script[0]));
		script[script_count].at = seconds * 1000 + tenths * 100;
		script[script_count].until = script[script_count].at + hold;
		script[script_count].controller = (unsigned char)controller;
		if (!strcmp(name, "up")) script[script_count].buttons = 0x0001;
		else if (!strcmp(name, "down")) script[script_count].buttons = 0x0002;
		else if (!strcmp(name, "left")) script[script_count].buttons = 0x0004;
		else if (!strcmp(name, "right")) script[script_count].buttons = 0x0008;
		else if (!strcmp(name, "start")) script[script_count].buttons = 0x0010;
		else if (!strcmp(name, "back")) script[script_count].buttons = 0x0020;
		else if (!strcmp(name, "guide")) script[script_count].buttons = PORT_XINPUT_GUIDE;
		else if (!strcmp(name, "lb")) script[script_count].buttons = PORT_XINPUT_LEFT_SHOULDER;
		else if (!strcmp(name, "rb")) script[script_count].buttons = PORT_XINPUT_RIGHT_SHOULDER;
		else if (!strcmp(name, "a")) script[script_count].buttons = PORT_XINPUT_A;
		else if (!strcmp(name, "b")) script[script_count].buttons = PORT_XINPUT_B;
		else if (!strcmp(name, "x")) script[script_count].buttons = PORT_XINPUT_X;
		else if (!strcmp(name, "y")) script[script_count].buttons = 0x8000u;
		else if (!strcmp(name, "lt")) script[script_count].left_trigger = 255;
		else if (!strcmp(name, "rt")) script[script_count].right_trigger = 255;
		else if (!strcmp(name, "lsup")) script[script_count].ly = 32767;
		else if (!strcmp(name, "lsdown")) script[script_count].ly = -32767;
		else if (!strcmp(name, "lsleft")) script[script_count].lx = -32767;
		else if (!strcmp(name, "lsright")) script[script_count].lx = 32767;
		else if (!strcmp(name, "rsup")) script[script_count].ry = 32767;
		else if (!strcmp(name, "rsdown")) script[script_count].ry = -32767;
		else if (!strcmp(name, "rsleft")) script[script_count].rx = -32767;
		else if (!strcmp(name, "rsright")) script[script_count].rx = 32767;
		else if (strcmp(name, "none"))
			continue;
		script_controllers |= 1u << controller;
		script_count++;
	}
	/* (any script makes the first controller one, as before controllers were named) */
	if (script_count)
		script_controllers |= 1u;
}

/* adds the script's presses of this moment for a controller; nonzero if the script names that controller */
static int script_apply(unsigned long controller, port_input_gamepad *out)
{
	unsigned long long shown = nx_gpu_frames_shown_at();
	unsigned long now;
	int index;

	if (script_count < 0)
		script_parse();
	if (controller >= NX_INPUT_PORTS || !(script_controllers & (1u << controller)))
		return 0;
	if (!shown)
		return 1;
	now = (unsigned long)((nx_microseconds() - shown) / 1000);
	for (index = 0; index < script_count; index++)
	{
		/* (a press lasts its time, and at least until four reads of the controller have seen it: a frame that
		takes longer than the press, a profile report's for one, would otherwise never see it; five seconds on
		it is given up) */
		if (script[index].controller != controller || now < script[index].at ||
			(now >= script[index].until && script[index].polls >= 4) || now >= script[index].until + 5000)
			continue;
		if (script[index].polls < 255)
			script[index].polls++;
		if (!script[index].logged)
		{
			char text[96];

			script[index].logged = 1;
			snprintf(text, sizeof(text), "halo3-xbox: input script: press %d of %d (controller %lu) at %lu ms\n", index + 1,
				script_count, controller, now);
			nx_log_quiet(text);
		}
		out->buttons |= script[index].buttons;
		if (script[index].left_trigger) out->left_trigger = script[index].left_trigger;
		if (script[index].right_trigger) out->right_trigger = script[index].right_trigger;
		if (script[index].lx) out->thumb_lx = script[index].lx;
		if (script[index].ly) out->thumb_ly = script[index].ly;
		if (script[index].rx) out->thumb_rx = script[index].rx;
		if (script[index].ry) out->thumb_ry = script[index].ry;
	}
	return 1;
}

/* HALO3_XBOX_MEMORY_LOG=<seconds> (tests; 0 off): the free memory in the log that often, from the game's input,
with the game's frames since the last line (its polls of the first controller, one a frame) */
static void memory_log_tick(void)
{
	static unsigned long every = 1, last, polls;
	unsigned long now = GetTickCount();
	MM_STATISTICS statistics;
	char text[192];

	if (every == 1)
	{
		const char *value = port_xbox_getenv("HALO3_XBOX_MEMORY_LOG");

		every = value && value[0] >= '1' && value[0] <= '9' ? strtoul(value, NULL, 10) * 1000 : 0;
		last = now;
	}
	polls++;
	if (!every || now - last < every)
		return;
	memset(&statistics, 0, sizeof(statistics));
	statistics.Length = sizeof(statistics);
	MmQueryStatistics(&statistics);
	snprintf(text, sizeof(text), "halo3-xbox: memory: %lu KB free of %lu pages; pool %lu KB, stacks %lu KB; "
		"%lu frames in %lu ms (%lu.%lu ms a frame)\n", statistics.AvailablePages * 4, statistics.TotalPhysicalPages,
		statistics.PoolPagesCommitted * 4, statistics.StackPagesCommitted * 4, polls, now - last,
		polls ? (now - last) / polls : 0UL, polls ? (now - last) * 10 / polls % 10 : 0UL);
	nx_log_quiet(text);
	polls = 0;
	last = now;
}

/* D-pad up and Y together: the frame counter (nx_pace.c) shown or hidden, once a press; the game sees neither. (The
call was in nx_input.c, which RXDK's rx_input.cpp replaced; here the rig's script can press them too.) */
static void counter_buttons(unsigned long user, port_input_gamepad *out)
{
	static unsigned char down[NX_INPUT_PORTS];
	const unsigned short both = 0x8001;
	const int pressed = (out->buttons & both) == both;

	if (user >= NX_INPUT_PORTS)
		return;
	if (pressed)
	{
		out->buttons &= (unsigned short)~both;
		if (!down[user])
			xbox_pace_toggle_fps_counter();
	}
	down[user] = (unsigned char)pressed;
}

int port_input_hardware_state(unsigned long user, port_input_gamepad *out, int poll)
{
	struct nx_gamepad_state state;
	unsigned long packet;
	unsigned short buttons;

	input_start();
	if (user == 0)
		memory_log_tick();
	if (poll)
	{
		nx_input_poll();
		/* the stall watch's sign of life: the main loop reads the controllers at the top of every pass */
		xbox_stall_alive();
	}
	memset(out, 0, sizeof(*out));
	if (user >= NX_INPUT_PORTS || !nx_input_gamepad(user, &state, &packet))
	{
		/* (no controller there: the rig's script is one, if it names this controller) */
		const int scripted = script_apply(user, out);

		counter_buttons(user, out);
		return scripted;
	}
	/* d-pad, start, back and the stick clicks are the same bits */
	buttons = state.buttons & 0x00ff;
	if (state.analog_buttons[0] > XAPI_ANALOG_THRESHOLD)
		buttons |= PORT_XINPUT_A;
	if (state.analog_buttons[1] > XAPI_ANALOG_THRESHOLD)
		buttons |= PORT_XINPUT_B;
	if (state.analog_buttons[2] > XAPI_ANALOG_THRESHOLD)
		buttons |= PORT_XINPUT_X;
	if (state.analog_buttons[3] > XAPI_ANALOG_THRESHOLD)
		buttons |= 0x8000u; /* Y */
	/* the black and white buttons where the 360 has its shoulders */
	if (state.analog_buttons[4] > XAPI_ANALOG_THRESHOLD)
		buttons |= PORT_XINPUT_RIGHT_SHOULDER;
	if (state.analog_buttons[5] > XAPI_ANALOG_THRESHOLD)
		buttons |= PORT_XINPUT_LEFT_SHOULDER;
	/* LIVE UI: BACK and START together are the Guide button the console's controllers lack (the SlopBox Live screen,
	nx_liveui.c); the game sees neither while both are held */
	if ((buttons & (PORT_XINPUT_BACK | PORT_XINPUT_START)) == (PORT_XINPUT_BACK | PORT_XINPUT_START))
		buttons = (unsigned short)((buttons & ~(PORT_XINPUT_BACK | PORT_XINPUT_START)) | PORT_XINPUT_GUIDE);
	out->buttons = buttons;
	out->left_trigger = state.analog_buttons[6];
	out->right_trigger = state.analog_buttons[7];
	out->thumb_lx = state.thumb_left_x;
	out->thumb_ly = state.thumb_left_y;
	out->thumb_rx = state.thumb_right_x;
	out->thumb_ry = state.thumb_right_y;
	script_apply(user, out);
	counter_buttons(user, out);
	return 1;
}

int port_input_hardware_vibration(unsigned long user, unsigned short left, unsigned short right)
{
	if (user >= NX_INPUT_PORTS)
		return 0;
	nx_input_rumble(user, left, right);
	return 1;
}

void port_input_hardware_shutdown(void)
{
	unsigned long port;

	for (port = 0; port < NX_INPUT_PORTS; port++)
		nx_input_rumble(port, 0, 0);
}

/* ---------- signing in a second, third, fourth player

XShowSigninUI. The console has no guide (port/sdk/xam/guide.c is left out: xbox.cmake), so a request completes at once,
as upstream's does when nobody operates the guide (guide.c complete_at_once), with one difference: the controller that
asked (the one used last: it answered the title's prompt) signs in to its own built-in profile ("Player <n+1>"), or the
first free one, and only when it cannot does every connected controller whose user is not signed in, as upstream's
does: on a console the other pads plugged in belong to people who did not ask to play. None signs in when only Xbox
Live profiles may (XSSUI_FLAGS_SHOWONLYONLINEENABLED). The title sees the guide open and close around it (XN_SYS_UI,
port_xam_guide_pulse) and the change of sign-in (XN_SYS_SIGNINCHANGED), as on a console. It was a stub that returned
success and posted nothing: Halo 3's lobby, when a second controller pressed START and chose "Choose a gamer
profile...", then waited for that guide for good (user_interface_networking.cpp sign_in_requested, cleared only by
XN_SYS_UI), so that player never joined and no sign-in prompt showed again. */
int port_xam_guide_pulse(void);                        /* port/sdk/xam/xam_ui.h */
void port_xam_signin_changed(unsigned long changed);
unsigned int port_xam_last_used_controller(void);
int port_profile_signed_in(unsigned long user_index);  /* port/sdk/xam/xam_profile.h */
unsigned long port_profile_sign_in(unsigned long user_index, unsigned long profile, unsigned long *changed);
unsigned long port_profile_count(void);
long port_profile_signed_in_on(unsigned long index);

#define SIGNIN_SHOW_ONLY_ONLINE_ENABLED 0x00000002UL   /* XSSUI_FLAGS_SHOWONLYONLINEENABLED */

/* signs a connected controller's user in to its own built-in profile or the first free one; the users signed in */
static unsigned long signin_user(unsigned long user)
{
	port_input_gamepad pad;
	unsigned long count = port_profile_count(), profile, bits = 0;

	if (user >= NX_INPUT_PORTS || port_profile_signed_in(user) || !port_input_hardware_state(user, &pad, 0))
		return 0;
	if (user < count && port_profile_signed_in_on(user) < 0)
		port_profile_sign_in(user, user, &bits);
	for (profile = 0; profile < count && !bits; profile++)
		if (port_profile_signed_in_on(profile) < 0)
			port_profile_sign_in(user, profile, &bits);
	return bits;
}

/* LIVE UI: the SlopBox Live screen signs a controller's player in to a profile on the console before its account
(nx_liveui.c); the users signed in, told to the title */
unsigned long xbox_signin_controller(unsigned long controller)
{
	const unsigned long changed = signin_user(controller);

	if (changed)
		port_xam_signin_changed(changed);
	return changed;
}

/* Where to save. The hard disk is the console's one content device (port/sdk/kernel/content.c), so it is chosen at once,
as the guide does with one device. This was a stub that returned success and named no device: the game took that for no
storage at all, so it kept no campaign, film or game type of the player's, and asked for a device over and over. */
unsigned long XShowDeviceSelectorUI(unsigned long user, unsigned long type, unsigned long flags, unsigned long long bytes,
	unsigned long *device, void *overlapped)
{
	(void)user; (void)type; (void)flags; (void)bytes; (void)overlapped;
	if (!device)
		return 87;                                     /* ERROR_INVALID_PARAMETER */
	*device = 1;                                       /* PORT_CONTENT_DEVICE_HARD_DRIVE (content.h) */
	return 0;
}

int port_live_enabled(void);                           /* port/sdk/online/live.h */

unsigned long XShowSigninUI(unsigned long panes, unsigned long flags)
{
	const unsigned long asking = port_xam_last_used_controller();
	unsigned long user, changed = 0;
	char text[112];

	if (panes != 1 && panes != 2 && panes != 4)
		return 87;                                     /* ERROR_INVALID_PARAMETER */
	/* LIVE UI: an Xbox Live sign-in: the SlopBox Live screen, for the controller that asked (nx_liveui.c). The title
	sees the guide open (XN_SYS_UI) until the player closes it, and the sign-in when the server has answered. */
	if ((flags & SIGNIN_SHOW_ONLY_ONLINE_ENABLED) && port_live_enabled())
	{
		const int opened = nx_liveui_open_for_signin(asking < NX_INPUT_PORTS ? asking : 0);

		snprintf(text, sizeof(text), "halo3-xbox: sign-in to Xbox Live (%lu panes, flags %08lx, asked by %lu): %s\n",
			panes, flags, asking, opened ? "the SlopBox Live screen" : "a guide dialog shows already");
		nx_log_quiet(text);
		return opened ? 0 : 5;                         /* ERROR_ACCESS_DENIED */
	}
	/* (a guide dialog shows already) */
	if (!port_xam_guide_pulse())
		return 5;                                      /* ERROR_ACCESS_DENIED */
	if (!(flags & SIGNIN_SHOW_ONLY_ONLINE_ENABLED))
	{
		changed = signin_user(asking);
		if (!changed && panes > 1)
			for (user = 0; user < NX_INPUT_PORTS; user++)
				changed |= signin_user(user);
	}
	snprintf(text, sizeof(text), "halo3-xbox: sign-in (%lu panes, flags %08lx, asked by %lu): users %02lx signed in now\n",
		panes, flags, asking, changed);
	nx_log_quiet(text);
	port_xam_signin_changed(changed);
	/* LIVE UI: each player signed in now takes up the SlopBox Live account they chose before */
	for (user = 0; user < NX_INPUT_PORTS; user++)
		if (changed & (1UL << user))
			nx_liveui_player_signed_in(user);
	return 0;
}

/* (system link's host side, lan_host_startup and the rest, is nx_lan.c) */
