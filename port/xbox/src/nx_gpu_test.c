/*
NX_GPU_TEST.C

The GPU's first frames in the console build: two seconds of colour bars
with a block moving across them, drawn by the NV2A through the same layer
the renderer builds on (nx_gpu.c: the push buffer, the frame buffers and
their flips at the vertical blank), then the text console again. It proves
the GPU starts in this build, that frames are drawn and shown at the
display's rate, and how long a frame of almost nothing takes; and it is the
shortest complete example of a frame: the render target bound to the back
buffer through the all-memory DMA window, cleared rectangles, the flip.

The target's set-up is the Halo CE console device's, register for register
(d3d8_nv2a.c, apply_render_target), which ran on a console: each surface
register between idle waits, the whole set twice; a linear X8R8G8B8 colour
surface with a 24-bit depth surface of its own behind it (never left at
offset 0 of the window, which is the kernel's memory).

Off with HALO3_XBOX_GPU_TEST=0 (halo3.ini, or the console's defaults in
xbox_runtime.c).
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "nx.h"

#define NV097_NO_OPERATION 0x0100
#define NV097_WAIT_FOR_IDLE 0x0110
#define NV097_SET_CONTEXT_DMA_COLOR 0x0194
#define NV097_SET_CONTEXT_DMA_ZETA 0x0198
#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_FORMAT 0x0208
#define NV097_SET_SURFACE_PITCH 0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET 0x0210
#define NV097_SET_SURFACE_ZETA_OFFSET 0x0214
#define NV097_SET_CONTROL0 0x0290
#define NV097_SET_DEPTH_TEST_ENABLE 0x030C
#define NV097_SET_STENCIL_TEST_ENABLE 0x032C
#define NV097_SET_ZSTENCIL_CLEAR_VALUE 0x1D8C
#define NV097_SET_CLEAR_RECT_HORIZONTAL 0x1D98

#define METHOD(count, method) (((unsigned long)(count) << 18) | (unsigned long)(method))

/* a linear X8R8G8B8 target (5) with a 24-bit depth and 8-bit stencil surface (2) */
#define SURFACE_FORMAT_LINEAR_X8R8G8B8_Z24S8 (5UL | (2UL << 4) | 0x100UL)
/* NV097_CLEAR_SURFACE: the four colour channels */
#define CLEAR_COLOUR 0xF0UL

/* (port_xbox_getenv: nx.h) */

static unsigned long *push1(unsigned long *p, unsigned long method, unsigned long value)
{
	p[0] = METHOD(1, method);
	p[1] = value;
	return p + 2;
}

/* the back buffer as the render target (67 words at most) */
static unsigned long *push_target(unsigned long *p, unsigned long colour, unsigned long depth, unsigned long pitch,
	unsigned long width, unsigned long height, int first)
{
	int repeat;

	if (first)
	{
		p = push1(p, NV097_SET_CONTEXT_DMA_COLOR, NX_GPU_MEMORY_CONTEXT_COLOR);
		p = push1(p, NV097_SET_CONTEXT_DMA_ZETA, NX_GPU_MEMORY_CONTEXT_COLOR);
	}
	for (repeat = 0; repeat < 2; repeat++)
	{
		p = push1(p, NV097_NO_OPERATION, 0);
		p = push1(p, NV097_SET_SURFACE_PITCH, (pitch & 0xffff) | (pitch << 16));
		p = push1(p, NV097_NO_OPERATION, 0);
		p = push1(p, NV097_WAIT_FOR_IDLE, 0);
		p = push1(p, NV097_NO_OPERATION, 0);
		p = push1(p, NV097_SET_SURFACE_COLOR_OFFSET, colour);
		p = push1(p, NV097_NO_OPERATION, 0);
		p = push1(p, NV097_WAIT_FOR_IDLE, 0);
		p = push1(p, NV097_NO_OPERATION, 0);
		p = push1(p, NV097_SET_SURFACE_ZETA_OFFSET, depth);
		p = push1(p, NV097_NO_OPERATION, 0);
		p = push1(p, NV097_WAIT_FOR_IDLE, 0);
	}
	p[0] = METHOD(2, NV097_SET_SURFACE_CLIP_HORIZONTAL);
	p[1] = width << 16;
	p[2] = height << 16;
	p += 3;
	p = push1(p, NV097_SET_CONTROL0, 0x00100001UL);
	p = push1(p, NV097_SET_DEPTH_TEST_ENABLE, 0);
	p = push1(p, NV097_SET_STENCIL_TEST_ENABLE, 0);
	p = push1(p, NV097_SET_SURFACE_FORMAT, SURFACE_FORMAT_LINEAR_X8R8G8B8_Z24S8);
	return p;
}

/* a rectangle of one colour (7 words): the clear rectangle's ends are its
last column and line */
static unsigned long *push_rectangle(unsigned long *p, unsigned long left, unsigned long top, unsigned long right,
	unsigned long bottom, unsigned long colour)
{
	p[0] = METHOD(2, NV097_SET_CLEAR_RECT_HORIZONTAL);
	p[1] = left | ((right - 1) << 16);
	p[2] = top | ((bottom - 1) << 16);
	p[3] = METHOD(3, NV097_SET_ZSTENCIL_CLEAR_VALUE);
	p[4] = 0;
	p[5] = colour;
	p[6] = CLEAR_COLOUR;
	return p + 7;
}

void nx_gpu_selftest(void)
{
	static const unsigned long bars[8] =
	{
		0x00FFFFFFUL, 0x00FFFF00UL, 0x0000FFFFUL, 0x0000FF00UL, 0x00FF00FFUL, 0x00FF0000UL, 0x000000FFUL, 0x00202020UL
	};
	enum { FRAMES = 120 };
	const char *setting = port_xbox_getenv("HALO3_XBOX_GPU_TEST");
	unsigned long width, height, pitch, depth, vblanks_from;
	unsigned long long started_at, ended_at;
	int frame, waits = 0, full = 0;
	char text[200];

	if (setting && setting[0] == '0')
		return;
	nx_print("halo3-xbox: GPU test: starting the NV2A (two seconds of colour bars)\n");
	if (!nx_gpu_start(512 * 1024))
	{
		nx_print("halo3-xbox: GPU test: the GPU did not start\n");
		return;
	}
	width = nx_gpu_back_buffer_width();
	height = nx_gpu_back_buffer_height();
	pitch = nx_gpu_back_buffer_pitch();
	depth = nx_gpu_depth_buffer(pitch * height);
	if (!depth || !width || !height)
	{
		nx_gpu_show_console();
		snprintf(text, sizeof(text), "halo3-xbox: GPU test: no depth buffer of %lu KB, or no back buffer (%lux%lu)\n",
			pitch * height / 1024, width, height);
		nx_print(text);
		return;
	}
	started_at = nx_microseconds();
	vblanks_from = nx_gpu_vblank_count();
	for (frame = 0; frame < FRAMES; frame++)
	{
		const unsigned long bar_width = width / 8, block = 48;
		const unsigned long block_left = ((unsigned long)frame * 4) % (width - block);
		const unsigned long block_top = height / 2 - block / 2;
		unsigned long *p;
		int bar, tries;

		/* the next buffer must have left the screen (three rotate) */
		for (tries = 0; nx_gpu_back_buffer_in_use() && tries < 100; tries++)
		{
			waits++;
			Sleep(1);
		}
		p = nx_gpu_reserve(160);
		p = push_target(p, nx_gpu_back_buffer(), depth, pitch, width, height, frame == 0);
		/* a dark blue ground, the bars across the top two thirds, a ramp of
		the frame's number below them, and the block */
		p = push_rectangle(p, 0, 0, width, height, 0x00000040UL);
		for (bar = 0; bar < 8; bar++)
			p = push_rectangle(p, (unsigned long)bar * bar_width, 0, (unsigned long)(bar + 1) * bar_width, height * 2 / 3,
				bars[bar]);
		p = push_rectangle(p, 0, height - 40, (unsigned long)(frame + 1) * width / FRAMES, height - 24, 0x0000C000UL);
		p = push_rectangle(p, block_left, block_top, block_left + block, block_top + block, 0x00000000UL);
		p = push_rectangle(p, block_left + 6, block_top + 6, block_left + block - 6, block_top + block - 6, 0x00FFFFFFUL);
		nx_gpu_end(p);
		nx_gpu_flush();
		/* the flip, at the next vertical blank; a full queue means the
		display has frames to show first */
		while (nx_gpu_finish() != 0)
		{
			full++;
			nx_gpu_wait_for_vblank();
		}
	}
	ended_at = nx_microseconds();
	{
		const unsigned long vblanks = nx_gpu_vblank_count() - vblanks_from;
		const unsigned long milliseconds = (unsigned long)((ended_at - started_at) / 1000);

		/* the text console again (the frames queued are shown first) */
		nx_gpu_show_console();
		snprintf(text, sizeof(text), "halo3-xbox: GPU test: %d frames of %lux%lu (pitch %lu) in %lu ms over %lu vertical blanks; "
			"waited %d ms for buffers, %d times for the flip queue\n", FRAMES, width, height, pitch, milliseconds, vblanks,
			waits, full);
		nx_print(text);
	}
	nx_report_memory("after the GPU test");
}

/* ---------- the renderer's test screen

Three seconds of the renderer's own test screen (port/xbox/render, xr_test.c):
real textured, tinted and blended quads, text in its stand-in font, a
scissored block and a clip-space fan, drawn through the 2D path the game's
menus and HUD will use, before the game reaches its own draws. On the same
thread as the GPU test above, which owns the push buffer after showing the
console. Then the text console again, for the game's start-up log.

Off with HALO3_XBOX_RENDER_TEST=0; a number above 1 is that many seconds of
it instead of three (for a test rig's screenshot). */

#include "../render/xr.h"

void nx_renderer_configure(void)
{
	static int configured;
	unsigned long total = 0, available = 0;

	if (configured)
		return;
	configured = 1;
	nx_memory_status(&total, &available);
	/* (2 MB: with 3D textures capped at 64 texels a side the main menu and its lobbies use under 1 MB of it,
	and a converted map's textures are drawn where they lie, outside it) */
	{
		/* (HALO3_XBOX_TEXTURE_CACHE_KB: to look at what 128 MB have, the occlusion and the shadows' soft edges, on a console of
		64 MB, in a level with memory to spare; HALO3_XBOX_POOL_MARGIN_MB has to leave it out of the pool) */
		const char *text = port_xbox_getenv("HALO3_XBOX_TEXTURE_CACHE_KB");
		const unsigned long asked = text ? strtoul(text, NULL, 10) : 0;

		xr_set_texture_cache_bytes(asked >= 512 && asked <= 8192 ? asked * 1024UL :
			total > 80UL * 1024 * 1024 || xbox_pool_leaves_low_memory() ? 2UL * 1024 * 1024 : 512UL * 1024);
	}
}

void nx_renderer_selftest(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_RENDER_TEST");
	unsigned long long started_at, ended_at;
	char text[160];
	int frame, FRAMES = 180;

	nx_renderer_configure();
	if (!setting || setting[0] == '0')
		return;
	if (setting)
	{
		int seconds = 0, index;

		for (index = 0; setting[index] >= '0' && setting[index] <= '9' && index < 3; index++)
			seconds = seconds * 10 + (setting[index] - '0');
		if (seconds > 1)
			FRAMES = seconds * 60;
	}
	nx_print("halo3-xbox: renderer test: running the renderer's test screen\n");
	if (!xr_start())
	{
		nx_gpu_show_console();
		nx_print("halo3-xbox: renderer test: the renderer did not start\n");
		return;
	}
	started_at = nx_microseconds();
	for (frame = 0; frame < FRAMES; frame++)
		xr_draw_test_screen();
	ended_at = nx_microseconds();
	nx_gpu_show_console();
	snprintf(text, sizeof(text), "halo3-xbox: renderer test: %d frames of %lux%lu in %lu ms\n", FRAMES, xr_screen_width(),
		xr_screen_height(), (unsigned long)((ended_at - started_at) / 1000));
	nx_print(text);
	nx_report_memory("after the renderer test");
}
