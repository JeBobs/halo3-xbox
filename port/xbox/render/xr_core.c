/*
XR_CORE.C

The renderer's core on the NV2A: the frame (the back buffer bound as the
render target, the flip), the viewport, the scissor and clears, the vertex
programs, and the state the draws share, each register sent only when its
value changes.

It stands on the console layer (nx_gpu.c): pbkit starts the GPU and owns the
frame buffers and their flips at the vertical blank; the commands go into
its ring, told to the GPU in batches. What is pushed, and in what order,
follows the Halo CE console device (port/xbox/src/d3d8_nv2a.c), which ran on
a console: the render target's registers between idle waits and twice over,
a fence a frame, the texture stage's filter before or after its format as
the level counts need, the filter's convolution bits always set. Where this
unit does something that device did not (the scissor, programs of our own
with their own viewport constants), the comment says so.

Vertex programs. The NV2A in program mode takes the position a program
outputs as final: pixels across the frame buffer, depth in the depth
buffer's units, w for the textures' perspective. Direct3D appended that
scaling to every program from two constants it kept for the viewport; our
programs do it themselves from constants each path loads (xr_2d.c).
*/

#include <math.h>
#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "xr_internal.h"
#include "../rxdk/rx_gpu.h"

/* pbkit's ring: a power of two. A frame of menus is a few tens of KB. */
#define XR_PUSH_BUFFER_BYTES (512 * 1024)
#define XR_DEFAULT_TEXTURE_CACHE_BYTES (2 * 1024 * 1024)

/* the report page's last slot is the fences' (the rest is for visibility
tests, which nothing asks for yet) */
#define FENCE_OFFSET (NX_GPU_REPORT_BYTES - 16)

/* a linear A8R8G8B8 target (8) with a 24-bit depth and 8-bit stencil
surface (2): the Halo CE device's back buffer */
#define SURFACE_FORMAT_LINEAR_A8R8G8B8_Z24S8 (8UL | (2UL << 4) | 0x100UL)
#define DEPTH_SCALE 16777215.0f
/* the same of a float depth buffer: the SDK's D3DZ_MAX_F24S8. A float loses nothing by it, and xemu, which keeps a
float depth as 24-bit integers of this range, has every depth at 0 with a smaller one */
#define FLOAT_DEPTH_SCALE 1.0e30f

#define UNKNOWN 0xfffffffeUL

static struct
{
	int started, failed;
	int in_frame;
	/* the last frame's flip is queued: the next frame's buffer may still be
	on the screen (xr_frame_begin waits for it to leave) */
	int present_pending;
	unsigned long frames;
	unsigned long width, height, pitch;
	unsigned long back_buffer, depth_buffer; /* physical addresses */
	int contexts_bound;
	struct xr_viewport viewport;
	int scissor_empty;
	/* the rectangle the GPU's window clip holds (scissor_known: it was sent since the frame began), so a scissor set
	again to the same rectangle sends nothing: the game's split screen views set it at every mesh draw */
	int scissor_known;
	long scissor_left, scissor_top, scissor_right, scissor_bottom;
	unsigned long texture_cache_bytes;
	int frame_wbinvd; /* 1: force full wbinvd every frame (HALO3_XBOX_FRAME_WBINVD=1) */
	/* fences */
	unsigned long fence_time;                /* the last fence pushed */
	volatile unsigned long *fence_done;      /* the last one the GPU passed */
	unsigned long previous_frame_fence;
	unsigned long rx_epoch_fences[64];       /* epoch % 64 -> D3D8 fence handle */
	unsigned long rx_fence_active;
	/* the statistics' line */
	unsigned long long stats_from, last_frame_end;
	unsigned long stats_from_vblank;
	unsigned long buffer_waits;
	unsigned long long_frames, worst_frame_microseconds, fence_waits;
	unsigned long write_backs; /* wbinvd since the start */
	unsigned long long frame_from;
} core;

/* ---------- the log */

void xr_log(const char *format, ...)
{
	char text[256];
	va_list arguments;
	int length;

	length = snprintf(text, sizeof(text), "halo3-xbox: renderer: ");
	va_start(arguments, format);
	vsnprintf(text + length, sizeof(text) - (size_t)length - 2, format, arguments);
	va_end(arguments);
	length = (int)strlen(text);
	text[length] = '\n';
	text[length + 1] = 0;
	nx_print(text);
}

/* ---------- fences

As the Halo CE device's: the GPU writes the counting time into the report
page when it reaches a fence in the push buffer, after everything before it
has drawn. A texture carries the time of the fence after its last draw, and
its memory is not reused before the GPU has passed it (xr_texture.c); the
frame's end waits for the frame before, so the CPU never runs more than a
frame ahead of the GPU. */

static void push_fence(void)
{
	unsigned long handle;

	if (!core.rx_fence_active)
		return;
	handle = rx_gpu_insert_fence();
	core.fence_time++;
	core.rx_epoch_fences[core.fence_time & 63UL] = handle;
}

unsigned long xr_fence_after_draws(void)
{
	return core.rx_fence_active ? core.fence_time + 1 : 0;
}

int xr_fence_passed(unsigned long fence)
{
	if (!core.rx_fence_active || !fence || (long)(fence - (core.fence_time + 1)) > 0)
		return 1;
	if ((long)(fence - core.fence_time) > 0)
		return 0;
	if (core.fence_time - fence >= 64UL)
		return 1;
	return !rx_gpu_is_fence_pending(core.rx_epoch_fences[fence & 63UL]);
}

void xr_fence_wait(unsigned long fence)
{
	if (xr_fence_passed(fence))
		return;
	core.fence_waits++;
	if ((long)(fence - core.fence_time) > 0)
		push_fence();
	if (core.fence_time - fence < 64UL)
		rx_gpu_block_on_fence(core.rx_epoch_fences[fence & 63UL]);
}

/* ---------- what the registers hold

~0-ish (UNKNOWN) is "not known": no register holds it, so the first setter
sends its value. Nothing else pushes 3D state once the renderer runs (pbkit's
flip leaves it alone: nx_gpu.c, pb_set_retarget_on_finish), so the cache
holds from frame to frame. */

/* every constant a program names as c[n] is remembered */
#define CACHED_CONSTANTS (XR_CONSTANT_TABLE - XR_CONSTANT_BASE)

static struct
{
	unsigned long program;
	unsigned long blend;
	unsigned long depth;
	unsigned long cull, stencil;
	unsigned long alpha_test;
	unsigned long combine;
	unsigned long stage_program;
	struct
	{
		unsigned long offset, format, address, control0, filter, control1, rectangle;
	} stage[XR_TEXTURE_STAGES];
	const struct xr_texture *texture[XR_TEXTURE_STAGES];
	/* the vertex attribute arrays: each slot's format and first element */
	unsigned long array_format[XR_SLOT_COUNT], array_offset[XR_SLOT_COUNT];
	int arrays_disabled;
	unsigned long constants[CACHED_CONSTANTS][4];
	unsigned char constant_known[CACHED_CONSTANTS];
	unsigned long node_table_writes;
	/* the combiner stages' own constants the change colours last sent (factors_known 0: none sent since a reset) */
	unsigned long factors[2][8];
	int factors_known;
	/* (mpvis: h3_tintgain.py) the terrain colour map's gain asked for, and the output shift the combiners now have */
	int terrain_gain;
	unsigned long combine_shift;
	int bright, combine_bright;     /* xr_state_bright's, and what the combiners were set up with */
	/* (build 84) the fog's mode (xr_state_fog) and the constant fog it last sent; the final combiner's second word the
	combiners' set-up asks for, and the two words the GPU has (final_sent0 UNKNOWN: not known) */
	int fog_mode;
	unsigned long fog_constant;
	int fog_constant_known;
	unsigned long final1, final_sent0, final_sent1;
	int final_own;                          /* a set-up that ends in its own way: the fog leaves it as it is */
} state;

/* (mpvis: h3_tintgain.py) The terrain's first product, 4 * T0 * T2 (XR_COMBINE_TERRAIN's first stage, the layers'
first pass's second stage), as the stage's output mapping (bits 15 to 17): shift left by two (0x20000) for a colour map
stored as it is, by one (0x10000) for one stored twice as bright, none for four times. */
static unsigned long terrain_shift(void)
{
	return state.terrain_gain >= 4 ? 0UL : state.terrain_gain >= 2 ? 0x10000UL : 0x20000UL;
}

void xr_state_terrain_gain(int gain)
{
	state.terrain_gain = gain;
}

/* A surface lit more than the colour, one at most, can say: from here the set-ups of the level's surfaces (twice the
texture times the colour, the lightmap's, the terrains') double once more, for a colour of half the light */
void xr_state_bright(int bright)
{
	state.bright = bright;
}

static unsigned long brightened(unsigned long outputs)
{
	return state.bright ? (outputs & ~0x38000UL) | 0x20000UL : outputs;
}

static void forget_state(void)
{
	memset(&state, 0, sizeof(state));
	state.program = state.blend = state.depth = state.cull = state.alpha_test = state.combine = state.stencil = UNKNOWN;
	state.stage_program = UNKNOWN;
	memset(state.stage, 0xfe, sizeof(state.stage));
	memset(state.array_format, 0xfe, sizeof(state.array_format));
	memset(state.array_offset, 0xfe, sizeof(state.array_offset));
	state.fog_mode = XR_FOG_NONE;
	state.final1 = 0x00001C80UL;
	state.final_sent0 = state.final_sent1 = UNKNOWN;
	state.final_own = 0;
}

/* ---------- (build 84) the fog in the final combiner

The final combiner's first word for each fog mode (xr_internal.h, enum xr_fog): A * B + (1 - A) * C + D, A the fog's
alpha (the fog register's, 0x13: the program's o[FOGC] through the fog unit; or the final combiner's first constant's,
0x11), B R0 (0x0C), C what the fog fades toward: the fog's colour (the specular colour, 0x05, the program's o[COL1]; or
the first constant, 0x01), zero, one (zero inverted, 0x20), grey (the fog register's colour, 0x03; or the second
constant, 0x02: both grey, xr_core.c's baseline). Without fog, D alone: R0 (0x0C), as the Halo CE device had it. The
second word (each set-up's) takes the alpha (R0's, mostly) and sets the specular clamp. */
static const unsigned long fog_final0[XR_FOG_COUNT] =
{
	0x0000000CUL,
	0x130C0500UL, 0x130C0000UL, 0x130C2000UL, 0x130C0300UL,
	0x110C0100UL, 0x110C0000UL, 0x110C2000UL, 0x110C0200UL,
};

/* the final combiner as a set-up of the stages asks for it (its second word), with the fog's mode: two words */
static unsigned long *push_final(unsigned long *p, unsigned long final1)
{
	const unsigned long final0 = fog_final0[state.fog_mode];

	state.final1 = final1;
	state.final_sent0 = final0;
	state.final_sent1 = final1;
	state.final_own = 0;
	return xr_push2(p, NV097_SET_COMBINER_SPECULAR_FOG_CW0, final0, final1);
}

void xr_state_fog(int mode, unsigned long constant)
{
	unsigned long *p;

	if (mode < 0 || mode >= XR_FOG_COUNT)
		mode = XR_FOG_NONE;
	if (mode >= XR_FOG_CONSTANT && (!state.fog_constant_known || state.fog_constant != constant))
	{
		p = xr_push_begin(2);
		xr_push_end(xr_push1(p, NV097_SET_SPECULAR_FOG_FACTOR, constant));
		state.fog_constant = constant;
		state.fog_constant_known = 1;
	}
	state.fog_mode = mode;
	if (!state.final_own && (state.final_sent0 != fog_final0[mode] || state.final_sent1 != state.final1))
	{
		p = xr_push_begin(3);
		xr_push_end(push_final(p, state.final1));
	}
}

/* ---------- the vertex programs */

static const unsigned long program_2d[] =
{
#include "programs/xr_2d.inl"
};

static const unsigned long program_mesh[] =
{
#include "programs/xr_mesh.inl"
};

static const unsigned long program_mesh_skinned[] =
{
#include "programs/xr_mesh_skinned.inl"
};

/* (build 84: xr_mesh_lit.vp and xr_mesh_color.vp are xr_mesh.vp's now, with the fog: see that program) */

/* (h3_terrain.py) */
static const unsigned long program_mesh_terrain[] =
{
#include "programs/xr_mesh_terrain.inl"
};

static struct
{
	const unsigned long *words;
	unsigned long count; /* words: four an instruction */
	unsigned long start; /* its first instruction's slot in the program memory */
} programs[XR_PROGRAM_COUNT] =
{
	{ program_mesh, sizeof(program_mesh) / sizeof(program_mesh[0]), 0 },
	{ program_2d, sizeof(program_2d) / sizeof(program_2d[0]), 0 },
	{ program_mesh_skinned, sizeof(program_mesh_skinned) / sizeof(program_mesh_skinned[0]), 0 },
	{ program_mesh_terrain, sizeof(program_mesh_terrain) / sizeof(program_mesh_terrain[0]), 0 },
};

/* an effect's own program at the end of the program memory (xr_state_overlay_program, below): whose words, from
which instruction, and which built-in programs it was loaded over */
#define XR_PROGRAM_OVERLAY 0x7000UL
static struct
{
	const unsigned long *words;
	unsigned long start;
	unsigned char clobbered[XR_PROGRAM_COUNT];
} overlay;
static void overlay_restore(int program);

/* every program into the NV2A's program memory (136 instructions), one
after another; a draw then only names its program's start */
static void load_programs(void)
{
	unsigned long slot = 0;
	int index;

	memset(&overlay, 0, sizeof(overlay));
	for (index = 0; index < XR_PROGRAM_COUNT; index++)
	{
		unsigned long done = 0, count = programs[index].count;
		unsigned long *p = xr_push_begin(count + count / 32 + 4);

		programs[index].start = slot;
		p = xr_push1(p, NV097_SET_TRANSFORM_PROGRAM_LOAD, slot);
		while (done < count)
		{
			unsigned long batch = count - done > 32 ? 32 : count - done;

			p[0] = XR_METHOD(batch, NV097_SET_TRANSFORM_PROGRAM);
			memcpy(p + 1, programs[index].words + done, batch * sizeof(unsigned long));
			p += batch + 1;
			done += batch;
		}
		xr_push_end(p);
		slot += count / 4;
	}
	if (slot > 136)
		xr_log("the vertex programs need %lu instruction slots: the NV2A has 136", slot);
}

void xr_state_program(int program)
{
	if (overlay.clobbered[program])
		overlay_restore(program);
	if (state.program != (unsigned long)program)
	{
		unsigned long *p = xr_push_begin(2);

		state.program = (unsigned long)program;
		xr_push_end(xr_push1(p, NV097_SET_TRANSFORM_PROGRAM_START, programs[program].start));
	}
}

void xr_state_constants(unsigned long first, const float *values, unsigned long count)
{
	const unsigned long *words = (const unsigned long *)values;
	unsigned long index, from = count, to = 0;
	unsigned long *p;

	/* the run from the first changed constant to the last: one load (the
	paths set the same few constants before every draw, mostly unchanged) */
	for (index = 0; index < count; index++)
	{
		unsigned long slot = first + index;
		/* (h3_opt3.py) four words compared and copied in place: memcmp and memcpy are calls in this freestanding
		unit, a thousand a frame here */
		const unsigned long *want = words + index * 4;
		unsigned long *have = slot < CACHED_CONSTANTS ? state.constants[slot] : NULL;

		if (!have || !state.constant_known[slot] ||
			((have[0] ^ want[0]) | (have[1] ^ want[1]) | (have[2] ^ want[2]) | (have[3] ^ want[3])))
		{
			if (from == count)
				from = index;
			to = index + 1;
			if (have)
			{
				have[0] = want[0];
				have[1] = want[1];
				have[2] = want[2];
				have[3] = want[3];
				state.constant_known[slot] = 1;
			}
		}
	}
	if (from == count)
		return;
	/* (the skinned meshes' nodes are kept in the entries below the mesh
	programs' constants: xr_mesh.c sends them again after a write there) */
	if (first + from < XR_MESH_CONSTANT_FIRST)
		state.node_table_writes++;
	count = (to - from) * 4;
	words += from * 4;
	p = xr_push_begin(count + count / 32 + 4);
	p = xr_push1(p, NV097_SET_TRANSFORM_CONSTANT_LOAD, XR_CONSTANT_BASE + first + from);
	while (count)
	{
		unsigned long batch = count > 32 ? 32 : count;

		p[0] = XR_METHOD(batch, NV097_SET_TRANSFORM_CONSTANT);
		memcpy(p + 1, words, batch * sizeof(unsigned long));
		p += batch + 1;
		words += batch;
		count -= batch;
	}
	xr_push_end(p);
}

void xr_state_table_constants(unsigned long first, const float *values, unsigned long count)
{
	const unsigned long *words = (const unsigned long *)values;
	unsigned long index, dwords;
	unsigned long *p;

	if (!count || first >= XR_CONSTANT_TABLE)
		return;
	if (count > XR_CONSTANT_TABLE - first)
		count = XR_CONSTANT_TABLE - first;
	/* what the programs' c[] numbers had in these entries is gone */
	for (index = first; index < first + count; index++)
	{
		if (index >= XR_CONSTANT_BASE)
			state.constant_known[index - XR_CONSTANT_BASE] = 0;
	}
	dwords = count * 4;
	p = xr_push_begin(dwords + dwords / 32 + 4);
	p = xr_push1(p, NV097_SET_TRANSFORM_CONSTANT_LOAD, first);
	while (dwords)
	{
		unsigned long batch = dwords > 32 ? 32 : dwords;

		p[0] = XR_METHOD(batch, NV097_SET_TRANSFORM_CONSTANT);
		memcpy(p + 1, words, batch * sizeof(unsigned long));
		p += batch + 1;
		words += batch;
		dwords -= batch;
	}
	xr_push_end(p);
}

unsigned long xr_state_node_table_writes(void)
{
	return state.node_table_writes;
}

/* ---------- blending, depth, culling, the alpha test */

static const struct
{
	unsigned long enable, source, destination, equation;
} blends[XR_BLEND_COUNT] =
{
	/* the factors and equations are OpenGL's numbers */
	{ 0, 0x0001, 0x0000, 0x8006 }, /* opaque */
	{ 1, 0x0001, 0x0001, 0x8006 }, /* additive: one, one */
	{ 1, 0x0306, 0x0000, 0x8006 }, /* multiply: destination colour, zero */
	{ 1, 0x0302, 0x0303, 0x8006 }, /* alpha: source alpha, its inverse */
	{ 1, 0x0306, 0x0300, 0x8006 }, /* double multiply: destination colour, source colour */
	{ 1, 0x0001, 0x0303, 0x8006 }, /* premultiplied alpha: one, inverse source alpha */
	{ 1, 0x0001, 0x0001, 0x8008 }, /* maximum */
	{ 1, 0x0001, 0x0303, 0x8006 }, /* multiply add (the game's device call gives it these) */
	{ 1, 0x0304, 0x0001, 0x8006 }, /* destination alpha, one */
	{ 1, 0x0302, 0x0001, 0x8006 }, /* source alpha, one */
	{ 1, 0x0303, 0x0302, 0x8006 }, /* inverse alpha: inverse source alpha, source alpha */
	{ 0, 0x0001, 0x0000, 0x8006 }, /* (the motion blur modes: opaque) */
	{ 0, 0x0001, 0x0000, 0x8006 },
	{ 1, 0x0001, 0x0001, 0x800B }, /* subtract: one, one, destination less source */
	{ 1, 0x0306, 0x0303, 0x8006 }, /* multiply, faded: destination colour, inverse source alpha */
	{ 1, 0x0307, 0x0001, 0x8006 }, /* screen: inverse destination colour, one */
};

void xr_state_blend(int blend)
{
	unsigned long *p;

	if (blend < 0 || blend >= XR_BLEND_COUNT)
		blend = XR_BLEND_OPAQUE;
	if (state.blend == (unsigned long)blend)
		return;
	state.blend = (unsigned long)blend;
	p = xr_push_begin(8);
	p = xr_push1(p, NV097_SET_BLEND_ENABLE, blends[blend].enable);
	if (blends[blend].enable)
	{
		p = xr_push2(p, NV097_SET_BLEND_FUNC_SFACTOR, blends[blend].source, blends[blend].destination);
		p = xr_push1(p, NV097_SET_BLEND_EQUATION, blends[blend].equation);
	}
	xr_push_end(p);
}

void xr_state_depth(int mode)
{
	unsigned long *p;

	if (state.depth == (unsigned long)mode)
		return;
	state.depth = (unsigned long)mode;
	p = xr_push_begin(4);
	p = xr_push1(p, NV097_SET_DEPTH_TEST_ENABLE, mode != XR_DEPTH_OFF);
	if (mode != XR_DEPTH_OFF)
		p = xr_push1(p, NV097_SET_DEPTH_MASK, mode == XR_DEPTH_READ_WRITE);
	xr_push_end(p);
}

void xr_state_stencil(int mode)
{
	/* the colour's mask, the stencil's, the function, its reference, its mask, and what a fail of the depth and a pass do:
	keep 0x1E00, replace 0x1E01, count up 0x8507 and down 0x8508 (past the end they begin again), nothing 0 */
	static const unsigned long modes[10][7] =
	{
		{ 0x01010101UL, 0xFFUL, 0x0207UL, 0x00UL, 0xFFUL, 0x1E00UL, 0x1E00UL },
		{ 0x01010101UL, 0xFFUL, 0x0207UL, 0x00UL, 0xFFUL, 0x1E00UL, 0x1E01UL },
		{ 0x01010101UL, 0xFFUL, 0x0207UL, 0x80UL, 0xFFUL, 0x1E00UL, 0x1E01UL },
		{ 0x00000000UL, 0x7FUL, 0x0202UL, 0x00UL, 0x80UL, 0x8507UL, 0x1E00UL },
		{ 0x00000000UL, 0x7FUL, 0x0202UL, 0x00UL, 0x80UL, 0x8508UL, 0x1E00UL },
		{ 0x01010101UL, 0x00UL, 0x0205UL, 0x00UL, 0x7FUL, 0x1E00UL, 0x1E00UL },
		{ 0x01010101UL, 0x7FUL, 0x0205UL, 0x00UL, 0x7FUL, 0x1E00UL, 0x0000UL },
		{ 0x01010101UL, 0x00UL, 0x0202UL, 0x00UL, 0x7FUL, 0x1E00UL, 0x1E00UL },
		{ 0x01000000UL, 0x7FUL, 0x0205UL, 0x00UL, 0x7FUL, 0x1E00UL, 0x0000UL },
		{ 0x01000000UL, 0x00UL, 0x0207UL, 0x00UL, 0x7FUL, 0x1E00UL, 0x1E00UL },
	};
	const unsigned long *now = modes[mode];
	unsigned long *p;

	if (state.stencil == (unsigned long)mode)
		return;
	state.stencil = (unsigned long)mode;
	p = xr_push_begin(20);
	p = xr_push1(p, NV097_SET_STENCIL_TEST_ENABLE, mode != XR_STENCIL_OFF);
	p = xr_push1(p, NV097_SET_COLOR_MASK, now[0]);
	p = xr_push1(p, NV097_SET_STENCIL_MASK, now[1]);
	p = xr_push1(p, NV097_SET_STENCIL_FUNC, now[2]);
	p = xr_push1(p, NV097_SET_STENCIL_FUNC_REF, now[3]);
	p = xr_push1(p, NV097_SET_STENCIL_FUNC_MASK, now[4]);
	p = xr_push1(p, NV097_SET_STENCIL_OP_FAIL, 0x1E00UL);
	p = xr_push1(p, NV097_SET_STENCIL_OP_ZFAIL, now[5]);
	p = xr_push1(p, NV097_SET_STENCIL_OP_ZPASS, now[6]);
	xr_push_end(p);
}

void xr_state_cull(int cull)
{
	unsigned long *p;

	if (state.cull == (unsigned long)cull)
		return;
	state.cull = (unsigned long)cull;
	p = xr_push_begin(4);
	if (cull == XR_CULL_NONE)
	{
		p = xr_push1(p, NV097_SET_CULL_FACE_ENABLE, 0);
	}
	else
	{
		/* the front face is the clockwise one (the baseline): dropping the
		clockwise triangles drops the front (0x404), the others the back */
		p = xr_push1(p, NV097_SET_CULL_FACE_ENABLE, 1);
		p = xr_push1(p, NV097_SET_CULL_FACE, cull == XR_CULL_CLOCKWISE ? 0x404 : 0x405);
	}
	xr_push_end(p);
}

void xr_state_alpha_test(long reference)
{
	unsigned long value = reference < 0 ? 0x100UL : (unsigned long)(reference > 255 ? 255 : reference);
	unsigned long *p;

	if (state.alpha_test == value)
		return;
	state.alpha_test = value;
	p = xr_push_begin(6);
	if (reference < 0)
	{
		p = xr_push1(p, NV097_SET_ALPHA_TEST_ENABLE, 0);
	}
	else
	{
		p = xr_push1(p, NV097_SET_ALPHA_TEST_ENABLE, 1);
		p = xr_push2(p, NV097_SET_ALPHA_FUNC, 0x0206, value); /* greater or equal; the reference */
	}
	xr_push_end(p);
}

/* ---------- the register combiners

One combiner stage each, into R0, which the final combiner passes on with
R0's alpha. An input is a byte: the source in its low four bits (0 zero, 4
the vertex colour, 8 the first texture, 0xC R0), 0x10 its alpha, and above
that how it is mapped (0x20: one minus it, so 0x20 alone is one). The
colour and alpha input words are A, B, C, D from the top byte down, and a
stage computes A*B + C*D; the output words name where A*B goes (0xC0: R0),
with the colour's 0x10000 doubling it. */

static const struct
{
	unsigned long color_inputs, alpha_inputs, color_outputs, alpha_outputs;
} combiners[XR_COMBINE_COUNT] =
{
	{ 0x08040000UL, 0x18140000UL, 0x000000C0UL, 0x000000C0UL }, /* texture * colour */
	{ 0x04200000UL, 0x14300000UL, 0x000000C0UL, 0x000000C0UL }, /* colour * one */
	{ 0x04200000UL, 0x18140000UL, 0x000000C0UL, 0x000000C0UL }, /* colour; texture alpha * colour alpha */
	{ 0x08040000UL, 0x18140000UL, 0x000100C0UL, 0x000000C0UL }, /* 2 * texture * colour */
	/* the lightmap's first stage: texture * second texture (source 9); its second is below */
	{ 0x08090000UL, 0x18140000UL, 0x000000C0UL, 0x000000C0UL },
	/* the terrain's first stage: 4 * texture * third texture (source 0xA; 0x20000: two bits up); then below */
	{ 0x080A0000UL, 0x18140000UL, 0x000200C0UL, 0x000000C0UL },
	/* (the change colours' stages are their own: below) */
	{ 0, 0, 0, 0 },
	{ 0, 0, 0, 0 },
	/* black: zero times zero; the alpha the texture's times the colour's */
	{ 0x00000000UL, 0x18140000UL, 0x000000C0UL, 0x000000C0UL },
	/* (the meters' stages are their own: below; the HUD's too) */
	{ 0, 0, 0, 0 },
	{ 0, 0, 0, 0 },
	[XR_COMBINE_COLOR_ALPHA] = { 0x04200000UL, 0x04300000UL, 0x000000C0UL, 0x000000C0UL },
};
/* XR_COMBINE_TERRAIN's second stage: R0 * second texture; the alpha is R0's */
static const unsigned long terrain_second[4] = { 0x0C090000UL, 0x1C300000UL, 0x000000C0UL, 0x000000C0UL };
/* XR_COMBINE_CHANGE_COLOR_2 and _4: the Xbox 360's "two change colour" and "four change colour" albedo
(render_method 'rmsh' option albedo 3 and 4): the base map times, for each change colour c and its weight w in the
change colour map (red the primary, green the secondary, blue and alpha the tertiary and quaternary), (1 - w + w * c)
= 1 - w * (1 - c). A weight comes out of the map by a dot product with a stage constant (1, 0, 0) or (0, 1, 0) or (0,
0, 1), which puts it in all three channels (the alpha comes as it is); it is multiplied by one minus its colour (the
stage's constants, xr_state_combine_change_colors) and the "one minus" input mapping turns the products into the
factors. Each stage: colour ICW, alpha ICW, colour OCW, alpha OCW (OCW: CD output in bits 0-3, AB in 4-7, 0x1000 and
0x2000 the CD and AB dot products, 0x10000 times two). Temporaries: R0, R1 and the third texture's register (T2: its
stage is off here). The alpha is the base map's times the colour's, from the first stage. */
static const unsigned long change_color_2[4][4] =
{
	{ 0x09010902UL, 0x18140000UL, 0x000030DCUL, 0x000000C0UL }, /* R1 = T1.(1,0,0), R0 = T1.(0,1,0); R0.a = T0.a * V0.a */
	{ 0x0D010C02UL, 0, 0x000000DCUL, 0 },                        /* R1 *= 1 - primary, R0 *= 1 - secondary */
	{ 0x2D2C0804UL, 0, 0x000000DCUL, 0 },                        /* R1 = (1 - R1)(1 - R0), R0 = T0 * V0 */
	{ 0x0C0D0000UL, 0, 0x000100C0UL, 0 },                        /* R0 = 2 * R0 * R1 */
};
static const unsigned long change_color_4[7][4] =
{
	{ 0x09010902UL, 0x18140000UL, 0x000030DAUL, 0x000000C0UL }, /* R1 = T1.(1,0,0), T2 = T1.(0,1,0); R0.a = T0.a * V0.a */
	{ 0x0D010A02UL, 0, 0x000000DAUL, 0 },                        /* R1 *= 1 - primary, T2 *= 1 - secondary */
	{ 0x2D2A0902UL, 0, 0x000010DCUL, 0 },                        /* R1 = (1 - R1)(1 - T2), R0 = T1.(0,0,1) */
	{ 0x0C011902UL, 0, 0x000000CAUL, 0 },                        /* R0 *= 1 - tertiary, T2 = T1.a * (1 - quaternary) */
	{ 0x2C2A0804UL, 0, 0x000000ACUL, 0 },                        /* T2 = (1 - R0)(1 - T2), R0 = T0 * V0 */
	{ 0x0D0A0000UL, 0, 0x000000D0UL, 0 },                        /* R1 *= T2 */
	{ 0x0C0D0000UL, 0, 0x000100C0UL, 0 },                        /* R0 = 2 * R0 * R1 */
};

/* each stage's own two constants (the set-ups with 0x1000 and 0x10000 in their control word) */
static void push_factors(unsigned long factors[2][8])
{
	unsigned long *p;
	int stage, index;

	if (state.factors_known && !memcmp(factors, state.factors, sizeof(state.factors)))
		return;
	memcpy(state.factors, factors, sizeof(state.factors));
	state.factors_known = 1;
	p = xr_push_begin(20);
	for (index = 0; index < 2; index++)
	{
		p[0] = XR_METHOD(8, index ? NV097_SET_COMBINER_FACTOR1 : NV097_SET_COMBINER_FACTOR0);
		for (stage = 0; stage < 8; stage++)
			p[1 + stage] = factors[index][stage];
		p += 9;
	}
	xr_push_end(p);
}

static void change_color_factors(int count, const float colors[4][3], unsigned long factors[2][8], int first)
{
	/* (a colour's complement as a D3DCOLOR) */
#define XR_COMPLEMENT(color) \
	((0xFFUL << 24) | ((unsigned long)((1.0f - ((color)[0] < 0.0f ? 0.0f : (color)[0] > 1.0f ? 1.0f : (color)[0])) * 255.0f + 0.5f) << 16) | \
	((unsigned long)((1.0f - ((color)[1] < 0.0f ? 0.0f : (color)[1] > 1.0f ? 1.0f : (color)[1])) * 255.0f + 0.5f) << 8) | \
	(unsigned long)((1.0f - ((color)[2] < 0.0f ? 0.0f : (color)[2] > 1.0f ? 1.0f : (color)[2])) * 255.0f + 0.5f))
	factors[0][first] = 0xFFFF0000UL;   /* the dot products' (1, 0, 0) and (0, 1, 0) */
	factors[1][first] = 0xFF00FF00UL;
	factors[0][first + 1] = XR_COMPLEMENT(colors[0]);
	factors[1][first + 1] = XR_COMPLEMENT(colors[1]);
	if (count > 2)
	{
		factors[1][first + 2] = 0xFF0000FFUL;   /* (0, 0, 1) */
		factors[0][first + 3] = XR_COMPLEMENT(colors[2]);
		factors[1][first + 3] = XR_COMPLEMENT(colors[3]);
	}
#undef XR_COMPLEMENT
}

/* the change colours' stage constants: two colours (count 2) or four, red, green, blue, 0 to 1 */
void xr_state_combine_change_colors(int count, const float colors[4][3])
{
	unsigned long factors[2][8];

	memset(factors, 0, sizeof(factors));
	change_color_factors(count, colors, factors, 0);
	push_factors(factors);
}

/* A shaded object's surface with its specular (xr_game.c, "the specular"): XR_COMBINE_MODULATE_2X's stage, or the
change colours', or the texture times a detail map (T1), after two that make T3 = the level's cube map (T3) *
reflection's colour + the vertices' highlight (V1), the colour between reflection[0] (the surface seen face on) and [1]
(along it) by V1's alpha; four change colours leave one stage for it: reflection[2] then. The last stage, which doubles
its product into R0, adds T3 to it (doubled too), times the base map's alpha when masked. With the detail map the last
stage takes its sum four times, and the stage that makes T3 halves it (0x30000). */
void xr_state_combine_specular(int combine, int detail, int masked, const unsigned long reflection[3], int count,
	const float colors[4][3])
{
	static const unsigned long modulate[1][4] = { { 0x08040000UL, 0x18140000UL, 0x000100C0UL, 0x000000C0UL } };
	static const unsigned long modulate_detail[2][4] =
	{
		{ 0x08090000UL, 0x18140000UL, 0x000000D0UL, 0x000000C0UL }, /* R1 = T0 * T1; R0.a = T0.a * V0.a */
		{ 0x0D040000UL, 0x1C300000UL, 0x000200C0UL, 0x000000C0UL }, /* R0 = 4 * R1 * V0 */
	};
	const unsigned long (*base)[4] = combine == XR_COMBINE_CHANGE_COLOR_4 ? change_color_4 :
		combine == XR_COMBINE_CHANGE_COLOR_2 ? change_color_2 : detail ? modulate_detail : modulate;
	const unsigned long base_count = combine == XR_COMBINE_CHANGE_COLOR_4 ? 7 : combine == XR_COMBINE_CHANGE_COLOR_2 ? 4 :
		detail ? 2 : 1;
	const unsigned long id = 0x2000UL | base_count << 1 | (masked ? 1UL : 0UL), first = base_count < 7 ? 2 : 1;
	unsigned long factors[2][8], stage, *p;

	if (state.combine != id)
	{
		state.combine = id;
		p = xr_push_begin(5 + 8 * (base_count + first));
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, (base_count + first) | 0x1000UL | 0x10000UL);
		if (first == 2)
		{
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW, 0x15023501UL);   /* R1 = V1.a * C1 + (1 - V1.a) * C0 */
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW, 0);
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW, 0x00000D00UL);
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW, 0);
		}
		stage = 4 * (first - 1);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + stage, first == 2 ? 0x0B0D0520UL : 0x0B010520UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + stage, 0);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + stage, base == modulate_detail ? 0x00030B00UL : 0x00000B00UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + stage, 0);
		for (stage = 0; stage < base_count; stage++)
		{
			const int last = stage + 1 == base_count;
			const unsigned long at = 4 * (stage + first);

			p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + at, base[stage][0] | (!last ? 0 : masked ? 0x0B18UL : 0x0B20UL));
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + at, base[stage][1]);
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + at, last ? (base[stage][2] & 0x38000UL) | 0xC00UL : base[stage][2]);
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + at, base[stage][3]);
		}
		p = push_final(p, 0x00001C80UL);
		xr_push_end(p);
	}
	memset(factors, 0, sizeof(factors));
	factors[0][0] = reflection[first == 2 ? 0 : 2];
	factors[1][0] = reflection[1];
	if (base == change_color_2 || base == change_color_4)
		change_color_factors(count, colors, factors, (int)first);
	push_factors(factors);
}
/* 0xAARRGGBB */
static unsigned long chud_constant(const float *color, float alpha)
{
	unsigned long packed = 0;
	int channel;

	for (channel = 0; channel < 4; channel++)
	{
		float value = channel ? color[channel - 1] : alpha;

		value = !(value > 0.0f) ? 0.0f : value > 1.0f ? 1.0f : value;
		packed = packed << 8 | (unsigned long)(value * 255.0f + 0.5f);
	}
	return packed;
}

/* (build 93) XR_COMBINE_CHUD_SIMPLE's stage constants: stage 0 the dot products' (0, 1, 0) and (0, 0, 1), stage 1
the primary (its alpha the fade) and secondary colours, stage 2 the highlight */
void xr_state_combine_chud_colors(const float colors[3][3], float fade)
{
	unsigned long factors[2][8];

	memset(factors, 0, sizeof(factors));
	factors[0][0] = 0xFF00FF00UL;
	factors[1][0] = 0xFF0000FFUL;
	factors[0][1] = chud_constant(colors[0], fade);
	factors[1][1] = chud_constant(colors[1], 1.0f);
	factors[0][2] = chud_constant(colors[2], 1.0f);
	push_factors(factors);
}

/* XR_COMBINE_CHUD_METER's stage constants, by their alphas: stage 0 the level, stage 1 a half (128 of 255: the
multiplexer's top bit), stage 2 the two colours */
void xr_state_combine_chud_meter(long level, const float filled[4], const float empty[4])
{
	unsigned long factors[2][8];

	memset(factors, 0, sizeof(factors));
	factors[0][0] = (unsigned long)(level < 0 ? 0 : level > 255 ? 255 : level) << 24;
	factors[0][1] = 0x80000000UL;
	factors[0][2] = chud_constant(filled, filled[3]);
	factors[1][2] = chud_constant(empty, empty[3]);
	push_factors(factors);
}
/* XR_COMBINE_LIGHTMAP's second stage: 2 * R0 * colour; the alpha is R0's (times one) */
static const unsigned long lightmap_second[4] = { 0x0C040000UL, 0x1C300000UL, 0x000100C0UL, 0x000000C0UL };

void xr_state_combine(int combine, int textured)
{
	unsigned long *p;

	if (combine < 0 || combine >= XR_COMBINE_COUNT || combine == XR_COMBINE_TERRAIN_LAYERS ||
		combine == XR_COMBINE_TERRAIN_DETAIL)
		combine = XR_COMBINE_MODULATE;
	/* nothing to sample: the colour alone (an unbound stage reads as
	opaque black, which would blank the product) */
	if (!textured && combine != XR_COMBINE_COLOR_ALPHA)
		combine = XR_COMBINE_COLOR;
	/* (mpvis: h3_tintgain.py) the terrain's set-up again when its first stage's shift is another */
	if (state.combine == (unsigned long)combine && (combine != XR_COMBINE_TERRAIN || state.combine_shift == terrain_shift()) &&
		state.combine_bright == state.bright)
		return;
	state.combine = (unsigned long)combine;
	state.combine_bright = state.bright;
	if (combine == XR_COMBINE_CHANGE_COLOR_2 || combine == XR_COMBINE_CHANGE_COLOR_4)
	{
		const unsigned long (*stages)[4] = combine == XR_COMBINE_CHANGE_COLOR_2 ? change_color_2 : change_color_4;
		const int count = combine == XR_COMBINE_CHANGE_COLOR_2 ? 4 : 7;
		int stage;

		p = xr_push_begin(5 + 8 * count);   /* (mpvis: h3_particle_alpha.py) the fog words' third */
		/* the stages, each with its own two constants (0x1000, 0x10000) */
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, (unsigned long)count | 0x1000UL | 0x10000UL);
		for (stage = 0; stage < count; stage++)
		{
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4 * stage, stages[stage][0]);
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4 * stage, stages[stage][1]);
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4 * stage, stages[stage][2]);
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4 * stage, stages[stage][3]);
		}
		p = push_final(p, 0x00001C80UL);
		xr_push_end(p);
		return;
	}
	/* (build 93) the HUD's chud_simple, as Bungie's chud_simple.hlsl: primary * g + secondary * (1 - g) + highlight *
	b (the flash folded into primary and secondary by the caller), the alpha T0.a * V0.a * (1 - fade * b). Stage 0:
	R0 = T0.(0, 1, 0), R1 = T0.(0, 0, 1) (the dot products, 0x2000 and 0x1000, put green and blue in all three),
	R0.a = T0.a * V0.a; stage 1: R0 = R0 * primary + (1 - R0) * secondary, R1.a = the primary's alpha (the fade) *
	T0.b (an alpha input without 0x10 is the blue); stage 2: R0 = R1 * highlight + R0 * one, R0.a *= 1 - R1.a. The
	colours are the stages' own constants (0x1000, 0x10000), sent by xr_state_combine_chud_colors */
	if (combine == XR_COMBINE_CHUD_SIMPLE)
	{
		p = xr_push_begin(29);
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, 3UL | 0x1000UL | 0x10000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW, 0x08010802UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW, 0x18140000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW, 0x000030CDUL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW, 0x000000C0UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4, 0x0C012C02UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4, 0x11080000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4, 0x00000C00UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4, 0x000000D0UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 8, 0x0D010C20UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 8, 0x1C3D0000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 8, 0x00000C00UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 8, 0x000000C0UL);
		p = push_final(p, 0x00001C80UL);
		xr_push_end(p);
		return;
	}
	/* the HUD's chud_meter: a texel's blue is the level at which it lights (a bullet of the ammunition's picture: 1 to
	60). Stage 0: R0.a = the level - T0.b (0xE8: the blue, signed, negated); stage 1: R0.a += 128 / 255, so that its
	top bit says "at most the level" exactly (the inputs' own half bias and the outputs' leave equality to rounding);
	stage 2, by the multiplexer (0x100, 0x4000: CD where the bit is set): the filled colour or the empty one, alpha
	that colour's * T0.a. The constants: xr_state_combine_chud_meter.
	ponytail: the original also mixes the filled colour toward the widget's first by the texture's green; no retail
	widget shows it (the two colours are the same, or the green is under 6 of 255) */
	if (combine == XR_COMBINE_CHUD_METER)
	{
		p = xr_push_begin(29);
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, 3UL | 0x100UL | 0x1000UL | 0x10000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW, 0);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW, 0x1130E830UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW, 0);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW, 0x00000C00UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4, 0);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4, 0xDC301130UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4, 0);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4, 0x00000C00UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 8, 0x02200120UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 8, 0x12181118UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 8, 0x00004C00UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 8, 0x00004C00UL);
		p = push_final(p, 0x00001C80UL);
		xr_push_end(p);
		return;
	}
	if (combine == XR_COMBINE_METER || combine == XR_COMBINE_METER_INVERTED)
	{
		/* (mpvis: h3_particle_alpha.py) 23 words: the reservation was 16 */
		p = xr_push_begin(24);
		/* two stages, the multiplexer on R0's alpha's top bit (0x100) */
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, 2UL | 0x100UL);
		/* R0 = T0.(1, 0, 0), its blue (the red's copy) to R0's alpha (0x80000) */
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW, 0x08010000UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW, 0);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW, 0x000820C0UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW, 0);
		/* R0 = R0.a >= 0.5 ? V0 * 1 : 0 * 0; R0.a = T0.a (or 1 - T0.a) * 1 */
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4, 0x00000420UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4, combine == XR_COMBINE_METER_INVERTED ? 0x38300000UL : 0x18300000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4, 0x00004C00UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4, 0x000000C0UL);
		/* the first stage's constant (1, 0, 0): as the change colours' first stage has it */
		p = xr_push1(p, NV097_SET_COMBINER_FACTOR0, 0xFFFF0000UL);
		p = push_final(p, 0x00001C80UL);
		xr_push_end(p);
		if (state.factors_known && state.factors[0][0] != 0xFFFF0000UL)
			state.factors_known = 0;
		return;
	}
	/* (mpvis: h3_particle_alpha.py) a particle's base map (T0) and alpha map (T1, at the same coordinates). Stage 0:
	R0 = T0 * V0, R0.a = T1.a; stage 1: R0 *= R0.a for _ADD (else * one), R0.a *= V0.a. (The vertex colour of the
	blends that take no alpha has its alpha in it already: xr_particles.c.) */
	if (combine == XR_COMBINE_ALPHA_MAP || combine == XR_COMBINE_ALPHA_MAP_ADD)
	{
		const int adds = combine == XR_COMBINE_ALPHA_MAP_ADD;

		p = xr_push_begin(24);
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, 2);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW, 0x08040000UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW, 0x19300000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW, 0x000000C0UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW, 0x000000C0UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4, adds ? 0x0C1C0000UL : 0x0C200000UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4, 0x1C140000UL);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4, 0x000000C0UL);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4, 0x000000C0UL);
		p = push_final(p, 0x00001C80UL);
		xr_push_end(p);
		return;
	}
	p = xr_push_begin(32);
	p = xr_push1(p, NV097_SET_COMBINER_CONTROL, combine == XR_COMBINE_TERRAIN ? 3 : combine == XR_COMBINE_LIGHTMAP ? 2 : 1); /* the stages */
	p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW, combiners[combine].color_inputs);
	p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW, combiners[combine].alpha_inputs);
	/* (mpvis: h3_tintgain.py) the terrain's first stage: its shift by the colour map's gain */
	if (combine == XR_COMBINE_TERRAIN)
		state.combine_shift = terrain_shift();
	p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW, combine == XR_COMBINE_TERRAIN ?
		(combiners[combine].color_outputs & ~0x38000UL) | state.combine_shift : combine == XR_COMBINE_MODULATE_2X ?
		brightened(combiners[combine].color_outputs) : combiners[combine].color_outputs);
	p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW, combiners[combine].alpha_outputs);
	if (combine == XR_COMBINE_LIGHTMAP)
	{
		/* (a stage's registers are four bytes after the stage before's) */
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4, lightmap_second[0]);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4, lightmap_second[1]);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4, brightened(lightmap_second[2]));
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4, lightmap_second[3]);
	}
	if (combine == XR_COMBINE_TERRAIN)
	{
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4, terrain_second[0]);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4, terrain_second[1]);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4, terrain_second[2]);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4, terrain_second[3]);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 8, lightmap_second[0]);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 8, lightmap_second[1]);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 8, brightened(lightmap_second[2]));
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 8, lightmap_second[3]);
	}
	/* the final combiner, as the Halo CE device set it without fog: the
	colour is R0 (D, the low byte: 0xC), the alpha R0's (G: 0x1C), the
	specular clamp on (0x80) */
	p = push_final(p, 0x00001C80UL);
	xr_push_end(p);
}

/* (h3_terrain.py) A terrain's two passes (xr_mesh.c; xr_game.c, "a terrain's layers"). Each stage has its own two
constants (factors[0] and [1]).
Pass 0, textures: the layer map A (T0), the lightmap (T1), the colour map (T2), the weights (T3). R0 = T3.a * T0 +
(1 - T3.a) * C0: A where the weights' rest is, its mean colour (stage 0's C0) where the other layers are; then
4 * R0 * T2, R0 * T1 and 2 * R0 * V0 as XR_COMBINE_TERRAIN (which it is where the rest is one); alpha T0's times V0's.
Pass 1, textures: the weights (T0), three layers' maps (T1 to T3). R0 = T0 . (1, 0, 0) and R1 = T0 . (0, 1, 0): the
first two layers' shares; R0.a = T0's blue (the third's); T0 = T0 . (1, 1, 1) (stage 1's C0: the three together) and
R1 *= T2; R0 *= T1 and R1.a = (1 - T0's blue) * 0.5 (half of what the three leave; zero mapped "half bias negate" is
0.5); R0 = 4 * (R0 * C0 + R1 * C1) with stage 3's constants 0.125 / those maps' mean colours; T3 = 4 * T3 * C0 (stage
4's, the third's) and T3.a = 0.5; R0 += T3 * R0.a; R0 += R1.a (build 84: a stage of its own, so that the final
combiner can fade R0 to grey in the fog; it added R1.a before). That is half of (1 - the shares + each share * its
map / its mean), which XR_BLEND_DOUBLE_MULTIPLY doubles into the frame; the alpha is 0.5, which leaves the frame's as
it was. (The weights' alpha is the first pass's: it may count a layer whose map this pass draws too.) */
static const unsigned long terrain_layers_stages[4][4] =
{
	{ 0x1B083B01UL, 0x18140000UL, 0x00000C00UL, 0x000000C0UL },
	{ 0x0C0A0000UL, 0, 0x000200C0UL, 0 },
	{ 0x0C090000UL, 0x1C300000UL, 0x000000C0UL, 0x000000C0UL },
	{ 0x0C040000UL, 0x1C300000UL, 0x000100C0UL, 0x000000C0UL },
};
static const unsigned long terrain_detail_stages[7][4] =
{
	{ 0x08010802UL, 0x08300000UL, 0x000030CDUL, 0x000000C0UL },
	{ 0x08010D0AUL, 0, 0x0000208DUL, 0 },
	{ 0x0C090000UL, 0x28B00000UL, 0x000000C0UL, 0x000000D0UL },
	{ 0x0C010D02UL, 0, 0x00020C00UL, 0 },
	{ 0x0B010000UL, 0xB0300000UL, 0x000200B0UL, 0x000000B0UL },
	{ 0x0C200B1CUL, 0, 0x00000C00UL, 0 },
	{ 0x0C201D20UL, 0, 0x00000C00UL, 0 },   /* R0 = R0 * 1 + R1.a * 1 */
};

void xr_state_combine_terrain(int pass, unsigned long factors[2][8])
{
	const unsigned long (*stages)[4] = pass ? terrain_detail_stages : terrain_layers_stages;
	const unsigned long count = pass ? 7 : 4, id = pass ? XR_COMBINE_TERRAIN_DETAIL : XR_COMBINE_TERRAIN_LAYERS;
	unsigned long stage, *p;

	/* (mpvis: h3_tintgain.py) the first pass again when its second stage's shift is another */
	if (state.combine != id || (!pass && (state.combine_shift != terrain_shift() || state.combine_bright != state.bright)))
	{
		state.combine = id;
		state.combine_bright = state.bright;
		if (!pass)
			state.combine_shift = terrain_shift();
		p = xr_push_begin(8 + 8 * count);
		p = xr_push1(p, NV097_SET_COMBINER_CONTROL, count | 0x1000UL | 0x10000UL);
		for (stage = 0; stage < count; stage++)
		{
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4 * stage, stages[stage][0]);
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4 * stage, stages[stage][1]);
			p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4 * stage, !pass && stage == 1 ?
				(stages[stage][2] & ~0x38000UL) | state.combine_shift : !pass && stage == 3 ? brightened(stages[stage][2]) :
				stages[stage][2]);
			p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4 * stage, stages[stage][3]);
		}
		/* the final combiner: R0 (faded by the fog's mode), with R0's alpha (pass 0, as every other set-up) or T3's
		(pass 1) */
		p = push_final(p, pass ? 0x00001B80UL : 0x00001C80UL);
		xr_push_end(p);
	}
	push_factors(factors);
}

/* ---------- texture stages */

static unsigned long address_code(int address)
{
	switch (address)
	{
	case XR_ADDRESS_WRAP: return 1;
	case XR_ADDRESS_MIRROR: return 2;
	case XR_ADDRESS_BORDER: return 4;
	default: return 3; /* clamped to the edge texels */
	}
}

/* The stage's filter register: minification in bits 16-23 (1 nearest, 2
linear, 4 linear to the nearest level, 6 linear between levels),
magnification in bits 24-27 (1 nearest, 2 linear). Bits 13-15 are the
convolution kernel, 1 (quincunx) whatever the filters: the console refuses 0
with an invalid data error (the Halo CE device's lesson; the emulator reads
the field only for a convolution filter). A filter between levels is only
for a texture that has them: the console refuses that too. */
static unsigned long filter_word(const struct xr_texture *texture, int filter)
{
	/* (a linear texture: never a filter between or to mip levels, which the console does not define for it) */
	int levels = texture->levels > 1 && !texture->linear;

	if (filter == XR_FILTER_POINT)
		return 0x01012000UL;
	if (!levels)
		return 0x02022000UL;
	return filter == XR_FILTER_TRILINEAR ? 0x02062000UL : 0x02042000UL;
}

extern int xr_texture_cache_written;   /* xr_texture.c */
/* a caller set the texture stages' programs itself (xr_state_stage_modes, below): binding a texture leaves them */
static int stage_modes_forced;

/* the processor's caches written back to memory, where the GPU reads (the console runs in ring 0) */
void xr_write_back_caches(void)
{
	core.write_backs++;
	__asm__ __volatile__("wbinvd" ::: "memory");
}

void xr_state_texture(unsigned long stage, const struct xr_texture *texture, int filter, int address_u, int address_v)
{
	/* texels the processor wrote into the texture cache since the last write-back: in memory before a draw reads
	them */
	if (texture && xr_texture_cache_written)
	{
		xr_texture_cache_written = 0;
		xr_write_back_caches();
	}
	unsigned long base = stage * XR_TEXTURE_STAGE_STRIDE;
	unsigned long program, address, control0, filter_value;
	unsigned long *p;

	if (stage >= XR_TEXTURE_STAGES)
		return;
	p = xr_push_begin(24);
	if (!texture)
	{
		if (state.stage[stage].control0 != 0)
		{
			state.stage[stage].control0 = 0;
			p = xr_push1(p, NV097_SET_TEXTURE_CONTROL0 + base, 0);
		}
	}
	else
	{
		int format_changes = state.stage[stage].offset != texture->physical ||
			state.stage[stage].format != texture->format_word;

		/* (from a cube map to a flat texture or back: the stage off first, never one under the other's lookup) */
		if (!stage_modes_forced && state.stage_program != UNKNOWN &&
			((state.stage[stage].format ^ texture->format_word) & 4UL) &&
			(state.stage_program >> (5 * stage) & 31UL))
		{
			state.stage_program &= ~(31UL << (5 * stage));
			p = xr_push1(p, NV097_SET_SHADER_STAGE_PROGRAM, state.stage_program);
		}

		xr_texture_touch((struct xr_texture *)texture);
		/* a linear texture does not repeat (the NV2A cannot wrap one) */
		if (texture->linear)
			address_u = address_v = XR_ADDRESS_CLAMP;
		address = address_code(address_u) | (address_code(address_v) << 8) | (3UL << 16);
		/* on, every level allowed: the finest in bits 18-29 (0), no coarse
		limit in bits 6-17 */
		control0 = 0x40000000UL | (0xfffUL << 6);
		filter_value = filter_word(texture, filter);
		/* The filter and the format agree at every step, as the Halo CE
		device kept them: a filter of one level goes out before a texture of
		one level, a filter between levels after a texture that has them. */
		if (texture->levels <= 1 && state.stage[stage].filter != filter_value)
		{
			state.stage[stage].filter = filter_value;
			p = xr_push1(p, NV097_SET_TEXTURE_FILTER + base, filter_value);
		}
		if (format_changes)
		{
			state.stage[stage].offset = texture->physical;
			state.stage[stage].format = texture->format_word;
			p = xr_push2(p, NV097_SET_TEXTURE_OFFSET + base, texture->physical, texture->format_word);
		}
		if (texture->linear)
		{
			unsigned long control1 = texture->pitch << 16;
			unsigned long rectangle = ((unsigned long)texture->width << 16) | texture->height;

			if (state.stage[stage].control1 != control1)
			{
				state.stage[stage].control1 = control1;
				p = xr_push1(p, NV097_SET_TEXTURE_CONTROL1 + base, control1);
			}
			if (state.stage[stage].rectangle != rectangle)
			{
				state.stage[stage].rectangle = rectangle;
				p = xr_push1(p, NV097_SET_TEXTURE_IMAGE_RECT + base, rectangle);
			}
		}
		if (state.stage[stage].filter != filter_value)
		{
			state.stage[stage].filter = filter_value;
			p = xr_push1(p, NV097_SET_TEXTURE_FILTER + base, filter_value);
		}
		if (state.stage[stage].address != address)
		{
			state.stage[stage].address = address;
			p = xr_push1(p, NV097_SET_TEXTURE_ADDRESS + base, address);
		}
		if (state.stage[stage].control0 != control0)
		{
			state.stage[stage].control0 = control0;
			p = xr_push1(p, NV097_SET_TEXTURE_CONTROL0 + base, control0);
		}
	}
	state.texture[stage] = texture;
	/* what each stage does with its coordinates: five bits a stage, 1 a 2D
	texture (projective: divided by q, which is 1), 3 a cube map (bit 2 of its format), 0 nothing */
#define XR_STAGE_LOOKUP(n) ((state.texture[n] ? state.texture[n]->format_word & 4UL ? 3UL : 1UL : 0UL) << (5 * (n)))
	program = XR_STAGE_LOOKUP(0) | XR_STAGE_LOOKUP(1) | XR_STAGE_LOOKUP(2) | XR_STAGE_LOOKUP(3);
#undef XR_STAGE_LOOKUP
	if (stage_modes_forced)
		program = state.stage_program;
	if (state.stage_program != program)
	{
		state.stage_program = program;
		p = xr_push1(p, NV097_SET_SHADER_STAGE_PROGRAM, program);
	}
	xr_push_end(p);
}

/* the 256 colours (A8R8G8B8) of a P8 texture's stage: sent for every draw, as the memory there may be another map's */
void xr_state_texture_palette(unsigned long stage, unsigned long physical)
{
	/* (bit 0: the memory context, 0 the first, which all textures are read through (D3D's own calls the second unused);
	bits 2 and 3: the size, 0 for 256 colours; the address on 64 bytes) */
	unsigned long *p = xr_push_begin(2);

	p = xr_push1(p, NV097_SET_TEXTURE_PALETTE + stage * XR_TEXTURE_STAGE_STRIDE, physical & ~63UL);
	xr_push_end(p);
}

void xr_state_immediate_vertices(void)
{
	/* The vertex data methods feed a slot only while no array is enabled
	for it: a buffer draw's arrays would otherwise still supply it (the
	Halo CE device's D3DDevice_Begin). The mesh path turns its arrays on
	again (xr_state_vertex_arrays) and clears the flag. */
	if (!state.arrays_disabled)
	{
		unsigned long *p = xr_push_begin(XR_SLOT_COUNT + 1);
		int slot;

		p[0] = XR_METHOD(XR_SLOT_COUNT, NV097_SET_VERTEX_DATA_ARRAY_FORMAT);
		for (slot = 0; slot < XR_SLOT_COUNT; slot++)
			p[1 + slot] = state.array_format[slot] = XR_SLOT_DISABLED;
		xr_push_end(p + 1 + XR_SLOT_COUNT);
		state.arrays_disabled = 1;
	}
}

void xr_state_vertex_arrays(const unsigned long formats[XR_SLOT_COUNT], const unsigned long offsets[XR_SLOT_COUNT])
{
	unsigned long *p;
	int slot;

	/* all sixteen formats in one go when any changes (as the Halo CE device
	sent them), then the addresses that changed */
	if (memcmp(state.array_format, formats, sizeof(state.array_format)))
	{
		memcpy(state.array_format, formats, sizeof(state.array_format));
		p = xr_push_begin(XR_SLOT_COUNT + 1);
		p[0] = XR_METHOD(XR_SLOT_COUNT, NV097_SET_VERTEX_DATA_ARRAY_FORMAT);
		memcpy(p + 1, formats, XR_SLOT_COUNT * sizeof(unsigned long));
		xr_push_end(p + 1 + XR_SLOT_COUNT);
		state.arrays_disabled = 0;
	}
	p = xr_push_begin(2 * XR_SLOT_COUNT);
	for (slot = 0; slot < XR_SLOT_COUNT; slot++)
	{
		if (formats[slot] != XR_SLOT_DISABLED && state.array_offset[slot] != offsets[slot])
		{
			state.array_offset[slot] = offsets[slot];
			p = xr_push1(p, NV097_SET_VERTEX_DATA_ARRAY_OFFSET + (unsigned long)slot * 4, offsets[slot]);
		}
	}
	xr_push_end(p);
}

void xr_state_forget_fetched_vertices(void)
{
	xr_push_end(xr_push1(xr_push_begin(2), NV097_INVALIDATE_VERTEX_CACHE_FILE, 0));
}

/* ---------- memory the GPU reads in place */

unsigned long xr_physical_run(const void *memory, unsigned long bytes)
{
	/* one answer kept for the frame: a mesh's draws ask about the same
	buffer part after part (the page by page walk below is a kernel call a
	page) */
	static const void *last_memory;
	static unsigned long last_bytes, last_physical, last_frame;
	unsigned long physical, offset;

	if (!memory || !bytes)
		return 0;
	/* (a mesh's copy: xr_copies.c) */
	physical = xr_copies_physical(memory, bytes);
	if (physical)
		return physical;
	if (last_frame != core.frames)
	{
		last_frame = core.frames;
		last_memory = NULL;
	}
	/* The game's pool is one run of physical memory, mapped away from it
	(nx.h). Anything else is checked page by page, which turns away ordinary
	heap memory and the console layer's scratch window (16 MB of addresses
	on one page, where the game's unused render surfaces live). */
	if (xbox_pool_contains(memory))
	{
		if (!xbox_pool_contains((const unsigned char *)memory + bytes - 1))
			return 0;
		physical = xbox_pool_physical_address(memory);
		/* (the pool can be two runs, one after the other: a range across
		their join is not one run) */
		if (xbox_pool_physical_address((const unsigned char *)memory + bytes - 1) != physical + bytes - 1)
			return 0;
		/* (and on a kernel that manages 128 MB its first and last parts are single pages: there, every page) */
		if ((unsigned long)memory < xbox_pool_single_pages_end() ||
			(unsigned long)memory + bytes > xbox_pool_single_pages_back())
		{
			for (offset = 0x1000 - ((unsigned long)memory & 0xfff); offset < bytes; offset += 0x1000)
			{
				if (xbox_pool_physical_address((const unsigned char *)memory + offset) != physical + offset)
					return 0;
			}
		}
	}
	else
	{
		if (memory == last_memory && bytes <= last_bytes)
			return last_physical;
		physical = nx_physical_address(memory);
		for (offset = 0x1000 - ((unsigned long)memory & 0xfff); physical && offset < bytes; offset += 0x1000)
		{
			if (nx_physical_address((const unsigned char *)memory + offset) != physical + offset)
				physical = 0;
		}
		last_memory = memory;
		last_bytes = bytes;
		last_physical = physical;
	}
	/* the GPU's window on memory ends below the top of the first 64 MB
	(nx_gpu.c: the last pages there are the kernel's), or at the end of the
	game's pool where that is above 64 MB */
	if (!physical || physical + bytes > nx_gpu_memory_top())
	{
		if (memory == last_memory)
			last_physical = 0;
		return 0;
	}
	return physical;
}

/* ---------- the state every draw assumes, sent once

pbkit's start leaves most of it so (its values are the retail runtime's
initial render states); these are the ones the renderer's draws depend on,
so that nothing rests on what ran before it (the GPU's start-up test, a
later nxdk). */

static const unsigned long baseline[][2] =
{
	{ NV097_SET_TRANSFORM_EXECUTION_MODE, 6 },        /* vertex programs (2), the constants writable from the push buffer only (1 << 2) */
	{ NV097_SET_TRANSFORM_PROGRAM_CXT_WRITE_EN, 0 },  /* programs do not write constants */
	{ NV097_SET_LIGHTING_ENABLE, 0 },
	{ NV097_SET_SPECULAR_ENABLE, 1 },                 /* (as the Halo CE device's start) */
	{ NV097_SET_SKIN_MODE, 0 },
	{ NV097_SET_NORMALIZATION_ENABLE, 0 },
	{ NV097_SET_SHADE_MODEL, 0x1D01 },                /* smooth */
	{ NV097_SET_COLOR_MASK, 0x01010101 },
	{ NV097_SET_DITHER_ENABLE, 0 },
	{ NV097_SET_LOGIC_OP_ENABLE, 0 },
	/* (build 84) the fog, on for every draw: the final combiner decides whether a draw takes it (xr_state_fog). As the
	Halo CE device set it for a vertex program's own fog (d3d8_nv2a.c, apply_fog, D3DFOG_NONE): linear, 1 + 1 * fog
	- 1, so the factor is the program's o[FOGC].x (the transmittance) */
	{ NV097_SET_FOG_GEN_MODE, 0 },
	{ NV097_SET_FOG_MODE, 0x2601 },
	{ NV097_SET_FOG_PARAMS + 0, 0x3F800000 },
	{ NV097_SET_FOG_PARAMS + 4, 0x3F800000 },
	{ NV097_SET_FOG_PARAMS + 8, 0 },
	{ NV097_SET_FOG_ENABLE, 1 },
	/* the fog register's colour: grey, a terrain's second pass's "nothing" (it multiplies the frame twice) */
	{ NV097_SET_FOG_COLOR, 0xFF808080 },
	/* the final combiner's second constant: the same grey, for the CONSTANT_GREY mode */
	{ NV097_SET_SPECULAR_FOG_FACTOR + 4, 0xFF808080 },
	{ NV097_SET_TWO_SIDE_LIGHT_EN, 0 },               /* (the back faces' colours are the front ones') */
	{ NV097_SET_ALPHA_TEST_ENABLE, 0 },
	{ NV097_SET_ALPHA_FUNC, 0x0207 },                 /* always */
	{ NV097_SET_ALPHA_REF, 0 },
	{ NV097_SET_BLEND_ENABLE, 0 },
	{ NV097_SET_BLEND_FUNC_SFACTOR, 1 },
	{ NV097_SET_BLEND_FUNC_DFACTOR, 0 },
	{ NV097_SET_BLEND_EQUATION, 0x8006 },             /* add */
	{ NV097_SET_BLEND_COLOR, 0 },
	{ NV097_SET_DEPTH_FUNC, 0x0203 },                 /* less or equal */
	{ NV097_SET_DEPTH_MASK, 1 },
	{ NV097_SET_STENCIL_MASK, 0xff },
	{ NV097_SET_STENCIL_FUNC, 0x0207 },
	{ NV097_SET_STENCIL_FUNC_REF, 0 },
	{ NV097_SET_STENCIL_FUNC_MASK, 0xff },
	{ NV097_SET_STENCIL_OP_FAIL, 0x1E00 },            /* keep */
	{ NV097_SET_STENCIL_OP_ZFAIL, 0x1E00 },
	{ NV097_SET_STENCIL_OP_ZPASS, 0x1E00 },
	{ NV097_SET_FRONT_FACE, 0x0900 },                 /* clockwise, as Direct3D has it */
	{ NV097_SET_CULL_FACE_ENABLE, 0 },
	{ NV097_SET_CULL_FACE, 0x0405 },
	{ NV097_SET_FRONT_POLYGON_MODE, 0x1B02 },         /* filled */
	{ NV097_SET_BACK_POLYGON_MODE, 0x1B02 },
	{ NV097_SET_POLY_OFFSET_POINT_ENABLE, 0 },
	{ NV097_SET_POLY_OFFSET_LINE_ENABLE, 0 },
	{ NV097_SET_POLY_OFFSET_FILL_ENABLE, 0 },
	{ NV097_SET_POINT_PARAMS_ENABLE, 0 },
	{ NV097_SET_POINT_SMOOTH_ENABLE, 0 },
	{ NV097_SET_LINE_SMOOTH_ENABLE, 0 },
	{ NV097_SET_POLY_SMOOTH_ENABLE, 0 },
	{ NV097_SET_SHADER_CLIP_PLANE_MODE, 0 },
	{ NV097_SET_SHADER_OTHER_STAGE_INPUT, 0x00210000 }, /* (each stage's "other" stage: the retail default) */
	{ NV097_SET_SHADER_STAGE_PROGRAM, 0 },
	{ NV097_SET_TEXTURE_CONTROL0 + 0 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_CONTROL0 + 1 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_CONTROL0 + 2 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_CONTROL0 + 3 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_BORDER_COLOR + 0 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_BORDER_COLOR + 1 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_BORDER_COLOR + 2 * XR_TEXTURE_STAGE_STRIDE, 0 },
	{ NV097_SET_TEXTURE_BORDER_COLOR + 3 * XR_TEXTURE_STAGE_STRIDE, 0 },
};

static void push_baseline(void)
{
	unsigned long count = sizeof(baseline) / sizeof(baseline[0]), index;
	unsigned long *p = xr_push_begin(count * 2);

	for (index = 0; index < count; index++)
		p = xr_push1(p, baseline[index][0], baseline[index][1]);
	xr_push_end(p);
	forget_state();
	/* (what the baseline just sent) */
	state.blend = XR_BLEND_OPAQUE;
	state.cull = XR_CULL_NONE;
	state.alpha_test = 0x100UL;
	state.stage_program = 0;
	state.stage[0].control0 = state.stage[1].control0 = state.stage[2].control0 = state.stage[3].control0 = 0;
}

/* ---------- the render target

The back buffer and the depth buffer through the DMA window that spans
memory (nx_gpu.c): the Halo CE device's apply_render_target, register for
register. The window is bound once; pbkit's flip no longer rebinds its own. */

static void push_target(void)
{
	unsigned long *p = xr_push_begin(80);
	int repeat;

	if (!core.contexts_bound)
	{
		core.contexts_bound = 1;
	}
	for (repeat = 0; repeat < 2; repeat++)
	{
		p = xr_push1(p, NV097_NO_OPERATION, 0);
		p = xr_push1(p, NV097_SET_SURFACE_PITCH, (core.pitch & 0xffff) | (core.pitch << 16));
		p = xr_push1(p, NV097_NO_OPERATION, 0);
		p = xr_push1(p, NV097_WAIT_FOR_IDLE, 0);
		p = xr_push1(p, NV097_NO_OPERATION, 0);
		p = xr_push1(p, NV097_SET_SURFACE_COLOR_OFFSET, core.back_buffer);
		p = xr_push1(p, NV097_NO_OPERATION, 0);
		p = xr_push1(p, NV097_WAIT_FOR_IDLE, 0);
		p = xr_push1(p, NV097_NO_OPERATION, 0);
		p = xr_push1(p, NV097_SET_SURFACE_ZETA_OFFSET, core.depth_buffer);
		p = xr_push1(p, NV097_NO_OPERATION, 0);
		p = xr_push1(p, NV097_WAIT_FOR_IDLE, 0);
	}
	p = xr_push2(p, NV097_SET_SURFACE_CLIP_HORIZONTAL, core.width << 16, core.height << 16);
	/* stencil writes on, textures in perspective; bit 12 enables float Z (F24S8) */
	p = xr_push1(p, NV097_SET_CONTROL0, rx_gpu_float_z_enabled() ? 0x00101001UL : 0x00100001UL);
	/* (over the baseline's: greater or equal when the depth is kept reversed) */
	p = xr_push1(p, NV097_SET_DEPTH_FUNC, xr_depth_reversed() ? 0x0206 : 0x0203);
	p = xr_push1(p, NV097_SET_DEPTH_TEST_ENABLE, 0);
	p = xr_push1(p, NV097_SET_STENCIL_TEST_ENABLE, 0);
	state.stencil = UNKNOWN;     /* (off with it; its other words go out with the next mode) */
	p = xr_push1(p, NV097_SET_SURFACE_FORMAT, SURFACE_FORMAT_LINEAR_A8R8G8B8_Z24S8);
	xr_push_end(p);
	state.depth = XR_DEPTH_OFF;
}

/* ---------- the viewport, the scissor, clears */

const struct xr_viewport *xr_viewport(void)
{
	return &core.viewport;
}

float xr_depth_scale(void)
{
	return rx_gpu_float_z_enabled() ? FLOAT_DEPTH_SCALE : DEPTH_SCALE;
}

/* A float depth buffer holds the game's own depth, its largest near and 0 far: a float is finest about 0, which is where a
perspective's depth is coarsest. xr_clear's depth and the viewport's stay 0 near and 1 far either way. */
int xr_depth_reversed(void)
{
	return rx_gpu_float_z_enabled();
}

void xr_set_viewport(long left, long top, long right, long bottom, float min_depth, float max_depth)
{
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (right > (long)core.width)
		right = (long)core.width;
	if (bottom > (long)core.height)
		bottom = (long)core.height;
	if (right < left)
		right = left;
	if (bottom < top)
		bottom = top;
	core.viewport.left = left;
	core.viewport.top = top;
	core.viewport.right = right;
	core.viewport.bottom = bottom;
	core.viewport.min_depth = min_depth;
	core.viewport.max_depth = max_depth;
	/* (nothing to send: a program's position is scaled to the viewport by
	the constants its path loads, xr_2d.c; the depth clip below is the
	buffer's whole range whatever the viewport) */
}

/* the depth a pixel may have: the whole of the depth buffer's range (the
Halo CE device sent the same two values with every viewport) */
static void push_depth_clip(void)
{
	unsigned long *p = xr_push_begin(3);

	p[0] = XR_METHOD(2, NV097_SET_CLIP_MIN);
	p[1] = xr_float_bits(0.0f);
	p[2] = xr_float_bits(xr_depth_scale());
	xr_push_end(p + 3);
}

/* The NV2A has no scissor register: it draws inside the union of eight
"window clip" rectangles (pbkit sets all eight to the whole screen). All
eight are set to the scissor. NOT from the Halo CE device, which never
scissored: the encoding (first column and line in the low word, the last
ones in the high word) is pbkit's and the emulator's. */
static void push_window_clip(long left, long top, long right, long bottom)
{
	unsigned long horizontal = (unsigned long)left | ((unsigned long)(right - 1) << 16);
	unsigned long vertical = (unsigned long)top | ((unsigned long)(bottom - 1) << 16);
	unsigned long *p = xr_push_begin(20);
	int index;

	p = xr_push1(p, NV097_SET_WINDOW_CLIP_TYPE, 0); /* draw inside the rectangles */
	p[0] = XR_METHOD(8, NV097_SET_WINDOW_CLIP_HORIZONTAL);
	for (index = 0; index < 8; index++)
		p[1 + index] = horizontal;
	p += 9;
	p[0] = XR_METHOD(8, NV097_SET_WINDOW_CLIP_VERTICAL);
	for (index = 0; index < 8; index++)
		p[1 + index] = vertical;
	xr_push_end(p + 9);
}

void xr_set_scissor(long left, long top, long right, long bottom)
{
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (right > (long)core.width)
		right = (long)core.width;
	if (bottom > (long)core.height)
		bottom = (long)core.height;
	/* nothing inside: the draws are skipped (no rectangle is empty) */
	core.scissor_empty = left >= right || top >= bottom;
	if (core.scissor_empty || !core.started)
		return;
	if (core.scissor_known && left == core.scissor_left && top == core.scissor_top && right == core.scissor_right &&
		bottom == core.scissor_bottom)
		return;
	push_window_clip(left, top, right, bottom);
	core.scissor_known = 1;
	core.scissor_left = left;
	core.scissor_top = top;
	core.scissor_right = right;
	core.scissor_bottom = bottom;
}

void xr_reset_scissor(void)
{
	xr_set_scissor(0, 0, (long)core.width, (long)core.height);
}

int xr_scissor_empty(void)
{
	return core.scissor_empty;
}

/* the surface the draws go to, once those before are done: as the SDK's own D3DDevice_SetRenderTarget switches (the depth
buffer stays where it is: nothing is drawn to another surface with depth) */
static void push_surface(unsigned long physical, unsigned long pitch, unsigned long width, unsigned long height)
{
	unsigned long *p = xr_push_begin(12);

	p = xr_push1(p, NV097_NO_OPERATION, 0);
	p = xr_push1(p, NV097_WAIT_FOR_IDLE, 0);
	p = xr_push1(p, NV097_SET_SURFACE_PITCH, (pitch & 0xffff) | (core.pitch << 16));
	p = xr_push1(p, NV097_SET_SURFACE_COLOR_OFFSET, physical);
	p = xr_push2(p, NV097_SET_SURFACE_CLIP_HORIZONTAL, width << 16, height << 16);
	xr_push_end(p);
}

void xr_copy_picture(struct xr_texture *to, const struct xr_texture *from, const long part[4])
{
	const float width = (float)(from ? from->width : core.width), height = (float)(from ? from->height : core.height);
	static struct xr_texture picture;
	struct xr_2d_state state;

	if (!core.in_frame || core.scissor_empty || !to || !to->linear ||
		(to->format != XR_FORMAT_X8R8G8B8 && to->format != XR_FORMAT_A8R8G8B8))
		return;
	/* (the back buffer as a texture of the same kind) */
	picture = from ? *from : *to;
	if (!from)
	{
		picture.physical = core.back_buffer;
		picture.width = (unsigned short)core.width;
		picture.height = (unsigned short)core.height;
		picture.pitch = core.pitch;
	}
	push_surface(to->physical, to->pitch, to->width, to->height);
	push_window_clip(0, 0, to->width, to->height);
	xr_2d_state_default(&state);
	state.texture = &picture;
	state.blend = XR_BLEND_OPAQUE;
	xr_2d_rectangle(&state, 0.0f, 0.0f, (float)to->width, (float)to->height, (float)part[0] / width,
		(float)part[1] / height, (float)part[2] / width, (float)part[3] / height, 0xFFFFFFFFUL);
	push_surface(core.back_buffer, core.pitch, core.width, core.height);
	push_window_clip(core.scissor_left, core.scissor_top, core.scissor_right, core.scissor_bottom);
	/* (the GPU writes it: its memory is the GPU's until this frame is done, as if it had been drawn with) */
	xr_texture_touch(to);
}

const struct xr_texture *xr_back_buffer_texture(void)
{
	static struct xr_texture picture;

	picture.physical = core.back_buffer;
	picture.format_word = xr_texture_linear_word(XR_FORMAT_A8R8G8B8);
	picture.format = XR_FORMAT_A8R8G8B8;
	picture.width = (unsigned short)core.width;
	picture.height = (unsigned short)core.height;
	picture.pitch = core.pitch;
	picture.levels = picture.linear = picture.wrapped = picture.in_use = 1;
	push_surface(core.back_buffer, core.pitch, core.width, core.height);     /* (what was drawn is in memory first) */
	return &picture;
}

void xr_picture_begin(const struct xr_texture *to)
{
	push_surface(to->physical, to->pitch, to->width, to->height);
	push_window_clip(0, 0, to->width, to->height);
}

void xr_picture_end(struct xr_texture *to)
{
	push_surface(core.back_buffer, core.pitch, core.width, core.height);
	push_window_clip(core.scissor_left, core.scissor_top, core.scissor_right, core.scissor_bottom);
	/* (the GPU writes it: its memory is the GPU's until this frame is done) */
	xr_texture_touch(to);
}

const struct xr_texture *xr_depth_buffer_texture(int order)
{
	static struct xr_texture pictures[2];
	struct xr_texture *picture = &pictures[order != 0];

	*picture = *xr_back_buffer_texture();
	picture->physical = core.depth_buffer;
	picture->format_word = (picture->format_word & ~0xFF00UL) | (order ? 0x4100UL : 0x1200UL);
	return picture;
}

void xr_picture_pass(struct xr_texture *to, const struct xr_texture *from, const long part[4], const struct xr_2d_state *with,
	unsigned long color)
{
	struct xr_2d_state state = *with;
	float left = 0.0f, top = 0.0f, right = 1.0f, bottom = 1.0f;

	if (!core.in_frame || core.scissor_empty || !to || !to->linear)
		return;
	state.texture = from ? from : xr_back_buffer_texture();
	xr_picture_begin(to);
	if (!from)
	{
		left = (float)part[0] / (float)core.width;
		top = (float)part[1] / (float)core.height;
		right = (float)part[2] / (float)core.width;
		bottom = (float)part[3] / (float)core.height;
		if (left > 0.0f || top > 0.0f || right < 1.0f || bottom < 1.0f)
		{
			struct xr_2d_state black;

			xr_2d_state_default(&black);
			black.blend = XR_BLEND_OPAQUE;
			xr_2d_rectangle(&black, 0.0f, 0.0f, (float)to->width, (float)to->height, 0.0f, 0.0f, 1.0f, 1.0f, 0xFF000000UL);
		}
	}
	/* (a pixel's coordinate is its middle's: half a pixel of to on) */
	xr_2d_rectangle(&state, left * (float)to->width, top * (float)to->height, right * (float)to->width, bottom * (float)to->height,
		left + 0.5f / (float)to->width, top + 0.5f / (float)to->height, right + 0.5f / (float)to->width,
		bottom + 0.5f / (float)to->height, color);
	xr_picture_end(to);
}

void xr_grade_picture(const long part[4], float saturation, float contrast)
{
	const float width = (float)core.width, height = (float)core.height;
	const unsigned long keep = (unsigned long)((saturation < 0.0f ? 0.0f : saturation > 1.0f ? 1.0f : saturation) * 255.0f + 0.5f);
	/* The contrast is a power of the luminance, l ^ contrast / l times the colour. There is no power here: 1 + lift * (1 - l)
	has the same middle and the same ends (0.02 off at most from a power of 0.8 to 1.2). */
	const float lift = 2.0f * ((float)pow(2.0, 1.0 - contrast) - 1.0f);
	const float part_of = lift > 0.0f ? lift : 1.0f + lift;
	const unsigned long lifted = (unsigned long)((part_of < 0.0f ? 0.0f : part_of > 1.0f ? 1.0f : part_of) * 255.0f + 0.5f);
	struct xr_2d_state state;
	/* stage 0: R0 = the texel's luminance (a dot product, by the weights of build_saturation_matrix), its alpha;
	stage 1: R1 = R0 * (1 - saturation) + the texel * saturation; stage 2: T1 = R1 * the lift (or what is left of one);
	last: R1 + (1 - R0) * T1, or R1 * R0 + (1 - R0) * T1 */
	struct xr_glow_setup stages = { 3, { { 0x08010000UL, 0x18140000UL, 0x000020C0UL, 0x000000C0UL },
		{ 0x0C010802UL, 0, 0x00000D00UL, 0 }, { 0x0D010000UL, 0, 0x00000090UL, 0 } } };

	if (!core.in_frame || core.scissor_empty || (keep >= 255UL && lift < 0.01f && lift > -0.01f))
		return;
	stages.factors[0][0] = 0xFF36B612UL;
	stages.factors[0][1] = 0xFF000000UL | (255UL - keep) * 0x010101UL;
	stages.factors[1][1] = 0xFF000000UL | keep * 0x010101UL;
	stages.factors[0][2] = 0xFF000000UL | lifted * 0x010101UL;
	stages.final0 = lift > 0.0f ? 0x0C00090DUL : 0x0C0D0900UL;
	stages.final1 = 0x00001C80UL;
	/* The back buffer drawn onto itself, a texel to a pixel: each is read before it is written, and once. */
	xr_2d_state_default(&state);
	state.texture = xr_back_buffer_texture();
	state.blend = XR_BLEND_OPAQUE;
	state.filter = XR_FILTER_POINT;
	state.stages = &stages;
	/* (half a texel: the middle of each) */
	xr_2d_rectangle(&state, (float)part[0], (float)part[1], (float)part[2], (float)part[3], ((float)part[0] + 0.5f) / width,
		((float)part[1] + 0.5f) / height, ((float)part[2] + 0.5f) / width, ((float)part[3] + 0.5f) / height, 0xFFFFFFFFUL);
}

void xr_clear(unsigned long flags, unsigned long color, float depth, unsigned long stencil)
{
	const struct xr_viewport *viewport = &core.viewport;
	unsigned long fill_depth;
	unsigned long *p;

	flags &= XR_CLEAR_COLOR | XR_CLEAR_DEPTH | XR_CLEAR_STENCIL;
	if (!core.in_frame || !flags || viewport->left >= viewport->right || viewport->top >= viewport->bottom)
		return;
	if (depth < 0.0f)
		depth = 0.0f;
	if (depth > 1.0f)
		depth = 1.0f;
	/* (F24 is a float without its sign: 8 bits of exponent, 16 of mantissa, as D3DDevice_Clear packs it) */
	fill_depth = xr_depth_reversed()
		? ((xr_float_bits((1.0f - depth) * FLOAT_DEPTH_SCALE) << 1) & 0xFFFFFF00UL)
		: ((unsigned long)(depth * DEPTH_SCALE) << 8);
	/* the rectangle's ends are its last column and line; it is within the
	surface (the console clears past a surface's end, where the emulator
	clips) */
	p = xr_push_begin(11);
	p[0] = XR_METHOD(2, NV097_SET_CLEAR_RECT_HORIZONTAL);
	p[1] = (unsigned long)viewport->left | ((unsigned long)(viewport->right - 1) << 16);
	p[2] = (unsigned long)viewport->top | ((unsigned long)(viewport->bottom - 1) << 16);
	p[3] = XR_METHOD(3, NV097_SET_ZSTENCIL_CLEAR_VALUE);
	p[4] = fill_depth | (stencil & 0xff);
	p[5] = color;
	p[6] = flags;
	p += 7;
	/* A clear of the whole surface goes out as two: all but the last line,
	then that line. On the console they add up to the same clear. Under the
	test rig's emulator (xemu on Mesa's Direct3D 12 driver) a clear of depth
	that covers the whole surface does nothing at all, while one that stops
	a line short is done as it should be: found by reading the depth buffer
	back after each (the frame's first clear left it at zero, and every
	depth-tested draw then failed). */
	if ((flags & (XR_CLEAR_DEPTH | XR_CLEAR_STENCIL)) && viewport->left == 0 && viewport->top == 0 &&
		viewport->right == (long)core.width && viewport->bottom == (long)core.height && core.height > 1)
	{
		p[-5] = (unsigned long)viewport->top | ((unsigned long)(viewport->bottom - 2) << 16);
		p = xr_push1(p, NV097_SET_CLEAR_RECT_VERTICAL, (unsigned long)(viewport->bottom - 1) |
			((unsigned long)(viewport->bottom - 1) << 16));
		p = xr_push1(p, NV097_CLEAR_SURFACE, flags);
	}
	xr_push_end(p);
	{
		static int first_clear_logged;

		if (!first_clear_logged)
		{
			first_clear_logged = 1;
			nx_log_breadcrumb("xr_clear: first clear pushed");
		}
	}
}

/* ---------- start */

void xr_set_texture_cache_bytes(unsigned long bytes)
{
	core.texture_cache_bytes = bytes;
}

int xr_start(void)
{
	void *reports;

	if (core.started)
		return 1;
	if (core.failed)
		return 0;
	if (!nx_gpu_start(XR_PUSH_BUFFER_BYTES))
	{
		core.failed = 1;
		xr_log("the GPU did not start");
		return 0;
	}
	nx_log_breadcrumb("xr_start: nx_gpu_start returned ok");
	core.width = nx_gpu_back_buffer_width();
	core.height = nx_gpu_back_buffer_height();
	core.pitch = nx_gpu_back_buffer_pitch();
	core.depth_buffer = core.width && core.height ? nx_gpu_depth_buffer(core.pitch * core.height) : 0;
	if (!core.depth_buffer)
	{
		core.failed = 1;
		xr_log("no depth buffer of %lu KB, or no back buffer (%lux%lu)", core.pitch * core.height / 1024, core.width,
			core.height);
		return 0;
	}
	{
		char crumb[128];

		snprintf(crumb, sizeof(crumb), "xr_start: depth_phys=%08lx (%lux%lu pitch=%lu)",
			core.depth_buffer, core.width, core.height, core.pitch);
		nx_log_breadcrumb(crumb);
	}
	/* the frames on the display, whatever showed the text console since
	the GPU started */
	nx_gpu_show_frames();
	/* Under RXDK, D3D8 owns DMA context objects and hardware fences. */
	reports = (void *)1;
	core.rx_fence_active = 1;
	core.fence_time = 0;
	memset(core.rx_epoch_fences, 0, sizeof(core.rx_epoch_fences));
	core.contexts_bound = 0;
	push_baseline();
	push_depth_clip();
	load_programs();
	nx_log_breadcrumb("xr_start: baseline and vertex programs pushed");
	xbox_hd_run_release(1);
	if (!xr_texture_cache_start(core.texture_cache_bytes ? core.texture_cache_bytes : XR_DEFAULT_TEXTURE_CACHE_BYTES))
		xr_log("no memory for the texture cache: textured draws will be plain");
	nx_log_breadcrumb("xr_start: texture cache initialized");
	core.viewport.right = (long)core.width;
	core.viewport.bottom = (long)core.height;
	core.viewport.max_depth = 1.0f;
	{
		const char *setting = port_xbox_getenv("HALO3_XBOX_FRAME_WBINVD");

		core.frame_wbinvd = setting && setting[0] == '1';
	}
	/* force one initial write-back before the first frame draws */
	xr_texture_cache_written = 1;
	core.started = 1;
	core.stats_from = nx_microseconds();
	core.stats_from_vblank = nx_gpu_vblank_count();
	xr_log("started: %lux%lu (pitch %lu), back buffer %08lx, depth %08lx, %s", core.width, core.height, core.pitch,
		nx_gpu_back_buffer(), core.depth_buffer, reports ? "fences" : "no report page: no fences");
	nx_gpu_flush();
	nx_log_breadcrumb("xr_start: initial push flushed");
	return 1;
}

int xr_started(void)
{
	return core.started;
}

unsigned long xr_screen_width(void)
{
	return core.width;
}

unsigned long xr_screen_height(void)
{
	return core.height;
}

/* ---------- the frame */

int xr_in_frame(void)
{
	return core.in_frame;
}

unsigned long xr_frame_count(void)
{
	return core.frames;
}

/* Where a slow frame's time went, a line a second at most: the statistics' line below comes every 600 frames, which at
a frame every few seconds is half an hour. Counts are of the one frame; the paging is every thread's. */
static void slow_frame_line(unsigned long long now, unsigned long frame_microseconds)
{
	static unsigned long last_faults, last_paging, last_evictions, last_write_backs;
	static unsigned long long last_gpu, line_at;
	unsigned long faults, paging, evictions, texture_bytes, texture_count;
	const unsigned long long gpu = nx_gpu_waited_microseconds;

	xbox_pager_frame();
	xbox_pager_totals(&faults, &paging);
	xr_texture_cache_usage(&texture_bytes, &texture_count, &evictions);
	if (frame_microseconds > 100000 && now - line_at > 1000000)
	{
		char text[320];

		line_at = now;
		snprintf(text, sizeof(text), "halo3-xbox: slow frame %lu: %lu ms, %lu of them between its first and last draw; paging "
			"%lu ms in %lu faults; waiting for the GPU %lu ms; %lu textures evicted (%lu KB in %lu held); %lu cache "
			"write-backs\n", core.frames, frame_microseconds / 1000, (unsigned long)(now - core.frame_from) / 1000,
			(paging - last_paging) / 1000, faults - last_faults, (unsigned long)(gpu - last_gpu) / 1000,
			evictions - last_evictions, texture_bytes / 1024, texture_count, core.write_backs - last_write_backs);
		nx_log_quiet(text);
	}
	last_faults = faults;
	last_paging = paging;
	last_evictions = evictions;
	last_write_backs = core.write_backs;
	last_gpu = gpu;
}

/* ---------- the GPU's times (HALO3_XBOX_GPU_TIMES=1) */

#define TIME_FRAMES 4                    /* (its answers are asked for that many frames later) */
#define TIME_SLOT 64UL
static struct
{
	int on;
	unsigned char given[TIME_FRAMES][XR_TIME_COUNT];
	unsigned long long sums[XR_TIME_COUNT];
	unsigned long frames;
} times = { -1 };

void xr_time_mark(int mark)
{
	const unsigned long ring = core.frames % TIME_FRAMES;

	/* (a frame's first view alone) */
	if (times.on <= 0 || !core.in_frame || times.given[ring][mark])
		return;
	times.given[ring][mark] = 1;
	nx_gpu_stamp(TIME_SLOT + ring * XR_TIME_COUNT + (unsigned long)mark);
}

/* what the marks of the frame four before say, and this frame's first */
static void time_frame(void)
{
	unsigned char *const given = times.given[core.frames % TIME_FRAMES];
	unsigned long long at[XR_TIME_COUNT];
	int mark, all = 1;

	if (times.on < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_GPU_TIMES");

		times.on = text && text[0] == '1';
	}
	if (!times.on)
		return;
	for (mark = 0; mark < XR_TIME_COUNT; mark++)
		all = all && given[mark] &&
			nx_gpu_stamped(TIME_SLOT + core.frames % TIME_FRAMES * XR_TIME_COUNT + (unsigned long)mark, &at[mark]);
	if (all)
	{
		for (mark = 1; mark < XR_TIME_COUNT; mark++)
			times.sums[mark] += at[mark] - at[mark - 1];
		if (++times.frames == 150)
		{
			unsigned long us[XR_TIME_COUNT], whole = 0;

			for (mark = 1; mark < XR_TIME_COUNT; mark++)
				whole += us[mark] = (unsigned long)(times.sums[mark] / (150ULL * 1000ULL));
			xr_log("gpu times: a frame %lu us: the world %lu, occlusion %lu, shadows %lu, the see-through %lu, the glow %lu, "
				"the rest %lu", whole, us[XR_TIME_WORLD], us[XR_TIME_OCCLUSION], us[XR_TIME_SHADOWS], us[XR_TIME_REST],
				us[XR_TIME_GLOW], us[XR_TIME_END]);
			memset(times.sums, 0, sizeof(times.sums));
			times.frames = 0;
		}
	}
	memset(given, 0, XR_TIME_COUNT);
	xr_time_mark(XR_TIME_BEGIN);
}

void xr_frame_begin(void)
{
	if (core.in_frame || !xr_start())
		return;
	core.frame_from = nx_microseconds();
	if (core.frames == 0)
		nx_log_breadcrumb("xr_frame_begin: calling write_back_caches/push_target");
	/* write back CPU caches only when dirty (newly paged resources, glyph
	cache updates, or texture/vertex writes), or every frame if forced via
	HALO3_XBOX_FRAME_WBINVD=1 */
	if (core.frame_wbinvd || xr_texture_cache_written)
	{
		xr_texture_cache_written = 0;
		xr_write_back_caches();
	}
	/* The frame is drawn into the buffer of the frame two before (pbkit
	rotates three), which must have left the screen: the display flipped
	past it. Waiting here rather than at the last frame's end lets the
	game's work between the frames run while the GPU finishes and the
	display flips (the Halo CE device's resolve_pending_present). */
	if (core.present_pending)
	{
		unsigned long long from = nx_microseconds();
		int waited = 0;

		core.present_pending = 0;
		while (nx_gpu_back_buffer_in_use())
		{
			/* (the flip follows within a vertical blank; past 100 ms the
			counters are off, and the frame goes into a buffer the display
			still has) */
			if (nx_microseconds() - from > 100000ULL)
			{
				static int reports;

				if (reports++ < 10)
					xr_log("the next frame's buffer is still on the screen after 100 ms (%d frames not shown)",
						nx_gpu_frames_pending());
				break;
			}
			waited = 1;
			Sleep(1);
		}
		core.buffer_waits += (unsigned long)waited;
	}
	core.back_buffer = nx_gpu_back_buffer();
	push_target();
	core.in_frame = 1;
	xr_set_viewport(0, 0, (long)core.width, (long)core.height, 0.0f, 1.0f);
	/* (sent at every frame's start, whatever was sent before: nothing else need have left the window clip as it was) */
	core.scissor_known = 0;
	xr_reset_scissor();
	time_frame();
	if (core.frames == 0)
		nx_log_breadcrumb("xr_frame_begin: target and scissor pushed");
}

void xr_frame_end(void)
{
	enum { STATISTICS_FRAMES = 600 };

	if (!core.in_frame)
		return;
	xr_time_mark(XR_TIME_END);
	core.in_frame = 0;
	if (core.frames == 0)
		nx_log_breadcrumb("xr_frame_end: pushing fence and calling D3DDevice_Swap");
	if (core.rx_fence_active)
	{
		/* the frame's fence; and the GPU has drawn the frame before this
		one before the CPU goes on to the next */
		push_fence();
		if (core.previous_frame_fence)
			xr_fence_wait(core.previous_frame_fence);
		core.previous_frame_fence = core.fence_time;
	}
	/* the flip, at the next vertical blank; a full queue means the display
	has frames to show first */
	{
		/* (h3_opt3.py) a full flip queue's wait, for the frame counter */
		unsigned long long flip_from = 0;

		while (nx_gpu_finish() != 0)
		{
			if (!flip_from)
				flip_from = nx_microseconds();
			nx_gpu_wait_for_vblank();
		}
		if (flip_from)
			nx_gpu_waited_microseconds += nx_microseconds() - flip_from;
	}
	core.present_pending = 1;
	nx_gpu_flush();
	{
		/* a frame is "long" past a vertical blank and a half (25 ms at 60
		a second): it missed a blank */
		unsigned long long now = nx_microseconds();
		unsigned long frame_microseconds = core.last_frame_end ? (unsigned long)(now - core.last_frame_end) : 0;

		core.last_frame_end = now;
		if (frame_microseconds > 25000)
			core.long_frames++;
		if (frame_microseconds > core.worst_frame_microseconds)
			core.worst_frame_microseconds = frame_microseconds;
		slow_frame_line(now, frame_microseconds);
	}
	if (++core.frames == 1)
		nx_log_breadcrumb("xr_frame_end: first frame swapped");
	if (core.frames % STATISTICS_FRAMES == 0)
	{
		unsigned long long now = nx_microseconds();
		unsigned long frame_microseconds = (unsigned long)((now - core.stats_from) / STATISTICS_FRAMES);
		unsigned long vblank = nx_gpu_vblank_count();
		unsigned long kicks, dwords, ring_wait, texture_bytes, texture_count, evictions;
		char text[320];

		nx_gpu_stats(&kicks, &dwords, &ring_wait);
		xr_texture_cache_usage(&texture_bytes, &texture_count, &evictions);
		/* (the first line's window holds the start: the test textures
		being made, and under the emulator its shaders compiled at each
		first use, so its long frames are not the pacing's) */
		snprintf(text, sizeof(text), "halo3-xbox: renderer: frame %lu: %lu.%lu ms/frame over %lu vertical blanks, "
			"%lu long frames (worst %lu ms), %lu KB pushed and %lu kicks a frame, %lu frames waited for their buffer, "
			"%lu waits for the GPU; textures %lu KB in %lu, %lu evicted\n",
			core.frames, frame_microseconds / 1000, frame_microseconds / 100 % 10, vblank - core.stats_from_vblank,
			core.long_frames, core.worst_frame_microseconds / 1000,
			dwords * 4 / 1024 / STATISTICS_FRAMES, kicks / STATISTICS_FRAMES, core.buffer_waits, core.fence_waits,
			texture_bytes / 1024, texture_count, evictions);
		nx_log_quiet(text);
		core.buffer_waits = core.long_frames = core.worst_frame_microseconds = core.fence_waits = 0;
		core.stats_from = now;
		core.stats_from_vblank = vblank;
	}
}

/* h3_fx: the effects' part of the core */
/* ---------- what the effects add to the core (xr_water.c, xr_particles.c): a vertex program of their own, the
texture stages' programs, register combiners of their own */

void xr_state_overlay_program(const unsigned long *words, unsigned long count)
{
	unsigned long start, done = 0;
	unsigned long *p;
	int index;

	if (!words || count < 4 || count / 4 > 136)
		return;
	/* at the end of the program memory; a built-in program that reaches into it is loaded again when it is next
	wanted (xr_state_program) */
	start = 136 - count / 4;
	if (overlay.words != words || overlay.start != start)
	{
		for (index = 0; index < XR_PROGRAM_COUNT; index++)
		{
			if (programs[index].start + programs[index].count / 4 > start)
				overlay.clobbered[index] = 1;
		}
		p = xr_push_begin(count + count / 32 + 4);
		p = xr_push1(p, NV097_SET_TRANSFORM_PROGRAM_LOAD, start);
		while (done < count)
		{
			unsigned long batch = count - done > 32 ? 32 : count - done;

			p[0] = XR_METHOD(batch, NV097_SET_TRANSFORM_PROGRAM);
			memcpy(p + 1, words + done, batch * sizeof(unsigned long));
			p += batch + 1;
			done += batch;
		}
		xr_push_end(p);
		overlay.words = words;
		overlay.start = start;
		state.program = UNKNOWN;
	}
	if (state.program != XR_PROGRAM_OVERLAY)
	{
		state.program = XR_PROGRAM_OVERLAY;
		xr_push_end(xr_push1(xr_push_begin(2), NV097_SET_TRANSFORM_PROGRAM_START, start));
	}
}

/* a built-in program an effect's program was loaded over, back where it was */
static void overlay_restore(int program)
{
	unsigned long done = 0, count = programs[program].count;
	unsigned long *p = xr_push_begin(count + count / 32 + 4);

	p = xr_push1(p, NV097_SET_TRANSFORM_PROGRAM_LOAD, programs[program].start);
	while (done < count)
	{
		unsigned long batch = count - done > 32 ? 32 : count - done;

		p[0] = XR_METHOD(batch, NV097_SET_TRANSFORM_PROGRAM);
		memcpy(p + 1, programs[program].words + done, batch * sizeof(unsigned long));
		p += batch + 1;
		done += batch;
	}
	xr_push_end(p);
	overlay.clobbered[program] = 0;
	/* (and the effect's program is no longer whole) */
	overlay.words = NULL;
	if (state.program == XR_PROGRAM_OVERLAY)
		state.program = UNKNOWN;
}

void xr_state_stage_modes_hold(void)
{
	stage_modes_forced = 1;
}

void xr_state_stage_modes(unsigned long modes, unsigned long dot_mapping, unsigned long other_input)
{
	unsigned long *p = xr_push_begin(6);

	stage_modes_forced = 1;
	p = xr_push1(p, NV097_SET_DOT_RGBMAPPING, dot_mapping);
	p = xr_push1(p, NV097_SET_SHADER_OTHER_STAGE_INPUT, other_input);
	if (state.stage_program != modes)
	{
		state.stage_program = modes;
		p = xr_push1(p, NV097_SET_SHADER_STAGE_PROGRAM, modes);
	}
	xr_push_end(p);
}

void xr_state_stage_modes_release(void)
{
	/* stage 0 back to a plain lookup first, then stages 1 to 3 off and unbound: no stage is left, even for a
	moment, with a program its texture does not fit (a cube map under a 2D lookup) */
	const unsigned long program = state.texture[0] ? 1UL : 0UL;
	unsigned long *p = xr_push_begin(12);
	unsigned long stage;

	if (state.stage_program != program)
	{
		state.stage_program = program;
		p = xr_push1(p, NV097_SET_SHADER_STAGE_PROGRAM, program);
	}
	p = xr_push1(p, NV097_SET_DOT_RGBMAPPING, 0);
	p = xr_push1(p, NV097_SET_SHADER_OTHER_STAGE_INPUT, 0x00210000UL);   /* (the baseline's) */
	for (stage = 1; stage < XR_TEXTURE_STAGES; stage++)
	{
		if (state.stage[stage].control0 != 0)
		{
			state.stage[stage].control0 = 0;
			p = xr_push1(p, NV097_SET_TEXTURE_CONTROL0 + stage * XR_TEXTURE_STAGE_STRIDE, 0);
		}
		state.texture[stage] = NULL;
	}
	xr_push_end(p);
	stage_modes_forced = 0;
}

/* (0x11000: the stages have constant colours of their own: xr_state_combiners_glow) */
static unsigned long combiner_control;

void xr_state_combiners(unsigned long id, unsigned long count, const unsigned long (*stages)[4], unsigned long final0,
	unsigned long final1)
{
	unsigned long stage;
	unsigned long *p;

	if (!stages || count < 1 || count > 8)
		return;
	/* (no xr_combine has this number: the next xr_state_combine sends its own set-up again, the stage count and the
	final combiner with it) */
	if (state.combine == (0x1000UL | id))
		return;
	state.combine = 0x1000UL | id;
	p = xr_push_begin(2 + 8 * count + 3);
	p = xr_push1(p, NV097_SET_COMBINER_CONTROL, count | combiner_control);   /* the stages; the two constant colours the same in each */
	for (stage = 0; stage < count; stage++)
	{
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_ICW + 4 * stage, stages[stage][0]);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_ICW + 4 * stage, stages[stage][1]);
		p = xr_push1(p, NV097_SET_COMBINER_COLOR_OCW + 4 * stage, stages[stage][2]);
		p = xr_push1(p, NV097_SET_COMBINER_ALPHA_OCW + 4 * stage, stages[stage][3]);
	}
	/* (build 84) R0 as it is: the fog's mode fades it (the set-ups that end otherwise take none) */
	if (final0 == 0x0000000CUL)
		p = push_final(p, final1);
	else
	{
		state.final1 = final1;
		state.final_sent0 = final0;
		state.final_sent1 = final1;
		state.final_own = 1;
		p = xr_push2(p, NV097_SET_COMBINER_SPECULAR_FOG_CW0, final0, final1);
	}
	xr_push_end(p);
}

void xr_state_combiners_glow(struct xr_glow_setup *s)
{
	static struct xr_glow_setup last;

	if (state.combine != (0x1000UL | XR_GLOW_COMBINERS) || s->count != last.count || s->final0 != last.final0 ||
		s->final1 != last.final1 || memcmp(s->stages, last.stages, s->count * sizeof(s->stages[0])))
	{
		state.combine = UNKNOWN;
		combiner_control = 0x11000UL;
		xr_state_combiners(XR_GLOW_COMBINERS, s->count, (const unsigned long (*)[4])s->stages, s->final0, s->final1);
		combiner_control = 0;
		last = *s;
	}
	push_factors(s->factors);
}

void xr_state_combiner_factors(unsigned long factor0, unsigned long factor1)
{
	unsigned long *p = xr_push_begin(4);

	p = xr_push1(p, NV097_SET_COMBINER_FACTOR0, factor0);
	p = xr_push1(p, NV097_SET_COMBINER_FACTOR1, factor1);
	xr_push_end(p);
	/* (h3_terrain.py) stage 0's constants are no longer what the cache of the stages' constants holds */
	state.factors_known = 0;
}
/* h3_fx: end of the effects' part of the core */
