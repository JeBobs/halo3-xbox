/*
MESH_CHECK.C

A check of the mesh path on the build machine, without a GPU: the real
xr_mesh.c and xr_test.c are compiled for the host (with "long" made 32 bits,
as on the console), everything under them is stubbed here, and the vertex
program each cube is drawn with is run by a small interpreter of the NV2A's
instruction words over the vertices and constants the real code set. What the
program outputs for every vertex is compared with the same vertex worked out
directly from the mesh's description.

It proves the arithmetic (the constants' layout, the sign repair, the node
addressing, the screen and depth mapping, the indices that reach the push
buffer), not the hardware (how the NV2A fetches, rounds and clips).

Built and run by run.sh, inside the build image. Not part of the console build
(this folder is not compiled into it).
*/

#include <string.h>
#include <stdio.h>

#include "xr_internal.h"

double fabs(double value);
double floor(double value);
double sqrt(double value);
double atan2(double y, double x);
double pow(double base, double exponent);

/* ---------- the push buffer, captured */

static unsigned long words[1 << 16];
unsigned long *nx_gpu_put = words;

unsigned long *nx_gpu_reserve(unsigned long dwords)
{
	(void)dwords;
	return nx_gpu_put;
}

void nx_gpu_end(unsigned long *end)
{
	nx_gpu_put = end;
}

/* ---------- memory the "GPU" reads: one arena, its offsets the physical addresses */

#define PHYSICAL_BASE 0x01000000UL
static unsigned char arena[1 << 20];
static unsigned long arena_used;

void *nx_physical_alloc(unsigned long size, unsigned long physical_address, unsigned long alignment, unsigned long protect)
{
	void *memory = arena + arena_used;

	(void)physical_address;
	(void)alignment;
	(void)protect;
	arena_used += size;
	return memory;
}

unsigned long xr_physical_run(const void *memory, unsigned long bytes)
{
	(void)bytes;
	return PHYSICAL_BASE + (unsigned long)((const unsigned char *)memory - arena);
}

/* ---------- the core's state, recorded */

static float table[XR_CONSTANT_TABLE][4];
static int program;
static unsigned long formats[XR_SLOT_COUNT], offsets[XR_SLOT_COUNT];
static struct xr_viewport viewport = { 0, 0, 640, 480, 0.0f, 1.0f };
static unsigned long frame;
static int cull, depth;

int xr_in_frame(void) { return 1; }
int xr_soft_ready(void) { return 0; }   /* (the edges' smoothing is the picture's own: seen in the emulator) */
void xr_soft_draw(void) { }
int xr_scissor_empty(void) { return 0; }
const struct xr_viewport *xr_viewport(void) { return &viewport; }
/* 1: a float depth buffer, its largest value at the near plane and 0 at the far one */
static int depth_reversed;
float xr_depth_scale(void) { return depth_reversed ? 1.0e30f : 16777215.0f; }
int xr_depth_reversed(void) { return depth_reversed; }
unsigned long xr_frame_count(void) { return frame; }
unsigned long xr_screen_width(void) { return 640; }
unsigned long xr_screen_height(void) { return 480; }
void xr_frame_begin(void) {}
void xr_frame_end(void) {}
void xr_clear(unsigned long flags, unsigned long color, float z, unsigned long stencil) { (void)flags; (void)color; (void)z; (void)stencil; }
void xr_set_scissor(long left, long top, long right, long bottom) { (void)left; (void)top; (void)right; (void)bottom; }
void xr_reset_scissor(void) {}

void xr_set_viewport(long left, long top, long right, long bottom, float min_depth, float max_depth)
{
	viewport.left = left;
	viewport.top = top;
	viewport.right = right;
	viewport.bottom = bottom;
	viewport.min_depth = min_depth;
	viewport.max_depth = max_depth;
}

void xr_state_program(int value) { program = value; }
void xr_state_blend(int blend) { (void)blend; }
void xr_state_depth(int mode) { depth = mode; }
void xr_state_cull(int value) { cull = value; }
static unsigned long *stencil_put[16];   /* where the commands stood when a mode was set */
static int shadows_choice;
void xr_state_stencil(int mode) { stencil_put[mode] = nx_gpu_put; }
int port_xbox_shadows_choice(void) { return shadows_choice; }
int port_xbox_shadows_disc(void) { return 0; }
void xr_state_alpha_test(long reference) { (void)reference; }
void xr_state_combine(int combine, int textured) { (void)combine; (void)textured; }
void xr_state_forget_fetched_vertices(void) {}
unsigned long xr_state_node_table_writes(void) { return 0; }

void xr_state_texture(unsigned long stage, const struct xr_texture *texture, int filter, int address_u, int address_v)
{
	(void)stage; (void)texture; (void)filter; (void)address_u; (void)address_v;
}

void xr_state_texture_palette(unsigned long stage, unsigned long physical) { (void)stage; (void)physical; }

void xr_state_constants(unsigned long first, const float *values, unsigned long count)
{
	memcpy(table[XR_CONSTANT_BASE + first], values, count * 4 * sizeof(float));
}

void xr_state_table_constants(unsigned long first, const float *values, unsigned long count)
{
	memcpy(table[first], values, count * 4 * sizeof(float));
}

void xr_state_vertex_arrays(const unsigned long new_formats[XR_SLOT_COUNT], const unsigned long new_offsets[XR_SLOT_COUNT])
{
	memcpy(formats, new_formats, sizeof(formats));
	memcpy(offsets, new_offsets, sizeof(offsets));
}

/* ---------- the rest of the renderer the test screen calls: nothing */

static struct xr_texture dummy_texture;

struct xr_texture *xr_texture_create(unsigned long width, unsigned long height, unsigned long levels, int format)
{
	(void)width; (void)height; (void)levels; (void)format;
	return &dummy_texture;
}

void xr_texture_write(struct xr_texture *texture, unsigned long level, const void *texels, unsigned long pitch)
{
	(void)texture; (void)level; (void)texels; (void)pitch;
}

void xr_texture_write_row(struct xr_texture *texture, unsigned long level, unsigned long y, const void *texels)
{
	(void)texture; (void)level; (void)y; (void)texels;
}

void xr_2d_state_default(struct xr_2d_state *state) { memset(state, 0, sizeof(*state)); }
void xr_2d_draw(const struct xr_2d_state *state, int primitive, const struct xr_screen_vertex *vertices, unsigned long count)
{
	(void)state; (void)primitive; (void)vertices; (void)count;
}
void xr_2d_rectangle(const struct xr_2d_state *state, float left, float top, float right, float bottom, float u0, float v0,
	float u1, float v1, unsigned long color)
{
	(void)state; (void)left; (void)top; (void)right; (void)bottom; (void)u0; (void)v0; (void)u1; (void)v1; (void)color;
}
int xr_font_print(float x, float y, float scale, unsigned long color, const char *text)
{
	(void)x; (void)y; (void)scale; (void)color; (void)text;
	return 0;
}

/* ---------- the NV2A's vertex program, interpreted (the instruction's
fields as nxdk's vp20compiler lays them out, which is the emulator's layout) */

static const unsigned long words_mesh[] =
{
#include "programs/xr_mesh.inl"
};

static const unsigned long words_skinned[] =
{
#include "programs/xr_mesh_skinned.inl"
};

static const unsigned long words_mesh_shaded[] =
{
#include "programs/xr_mesh_shaded.inl"
};
static const unsigned long words_skinned_shaded[] =
{
#include "programs/xr_mesh_skinned_shaded.inl"
};

static unsigned long field(const unsigned long *w, int token, int start, int length)
{
	return (w[token] >> start) & ((1UL << length) - 1);
}

static void fetch(int slot, unsigned long vertex, float v[4])
{
	unsigned long type = formats[slot] & 15, count = (formats[slot] >> 4) & 15, stride = formats[slot] >> 8, index;
	const unsigned char *data = arena + (offsets[slot] - PHYSICAL_BASE) + vertex * stride;

	v[0] = v[1] = v[2] = 0.0f;
	v[3] = 1.0f;
	for (index = 0; index < count; index++)
	{
		if (type == 2)
			memcpy(&v[index], data + index * 4, 4);
		else if (type == 5)
		{
			short value;

			memcpy(&value, data + index * 2, 2);
			v[index] = (float)value;
		}
		else if (type == 4)
			v[index] = (float)data[index] / 255.0f;
		else if (type == 0)   /* (Direct3D's order: blue, green, red, alpha) */
			v[index] = (float)data[index == 3 ? 3 : 2 - index] / 255.0f;
		else
			printf("  ERROR: array type %lu in slot %d\n", type, slot);
	}
}

static int run_errors;

static void run_program(const unsigned long *w, unsigned long vertex, float out[16][4])
{
	float R[16][4];
	int A0 = 0;

	memset(R, 0, sizeof(R));
	memset(out, 0, 16 * 4 * sizeof(float));
	for (;; w += 4)
	{
		unsigned long mac = field(w, 1, 21, 4), ilu = field(w, 1, 25, 3);
		float in[3][4], mac_out[4] = { 0, 0, 0, 0 }, ilu_out[4] = { 0, 0, 0, 0 };
		int operand, component;

		for (operand = 0; operand < 3; operand++)
		{
			unsigned long negate, mux, reg, swizzle[4];
			float value[4] = { 0, 0, 0, 0 };

			if (operand == 0)
			{
				negate = field(w, 1, 8, 1);
				swizzle[0] = field(w, 1, 6, 2); swizzle[1] = field(w, 1, 4, 2); swizzle[2] = field(w, 1, 2, 2); swizzle[3] = field(w, 1, 0, 2);
				reg = field(w, 2, 28, 4);
				mux = field(w, 2, 26, 2);
			}
			else if (operand == 1)
			{
				negate = field(w, 2, 25, 1);
				swizzle[0] = field(w, 2, 23, 2); swizzle[1] = field(w, 2, 21, 2); swizzle[2] = field(w, 2, 19, 2); swizzle[3] = field(w, 2, 17, 2);
				reg = field(w, 2, 13, 4);
				mux = field(w, 2, 11, 2);
			}
			else
			{
				negate = field(w, 2, 10, 1);
				swizzle[0] = field(w, 2, 8, 2); swizzle[1] = field(w, 2, 6, 2); swizzle[2] = field(w, 2, 4, 2); swizzle[3] = field(w, 2, 2, 2);
				reg = (field(w, 2, 0, 2) << 2) | field(w, 3, 30, 2);
				mux = field(w, 3, 28, 2);
			}
			if (mux == 1)
				memcpy(value, R[reg], sizeof(value));
			else if (mux == 2)
				fetch((int)field(w, 1, 9, 4), vertex, value);
			else if (mux == 3)
			{
				long index = (long)field(w, 1, 13, 8) + (field(w, 3, 1, 1) ? A0 : 0);

				if (index < 0 || index >= XR_CONSTANT_TABLE)
				{
					if (run_errors++ < 5)
						printf("  ERROR: constant %ld outside the table (A0 %d)\n", index, A0);
					index = 0;
				}
				memcpy(value, table[index], sizeof(value));
			}
			for (component = 0; component < 4; component++)
				in[operand][component] = negate ? -value[swizzle[component]] : value[swizzle[component]];
		}
		switch (mac)
		{
		case 0: break;
		case 1: memcpy(mac_out, in[0], sizeof(mac_out)); break;                                           /* MOV */
		case 2: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] * in[1][component]; break;
		case 3: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] + in[2][component]; break;
		case 4: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] * in[1][component] + in[2][component]; break;
		case 5: mac_out[0] = mac_out[1] = mac_out[2] = mac_out[3] = in[0][0] * in[1][0] + in[0][1] * in[1][1] + in[0][2] * in[1][2]; break;
		case 6: mac_out[0] = mac_out[1] = mac_out[2] = mac_out[3] = in[0][0] * in[1][0] + in[0][1] * in[1][1] + in[0][2] * in[1][2] + in[1][3]; break;
		case 9: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] < in[1][component] ? in[0][component] : in[1][component]; break;
		case 10: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] > in[1][component] ? in[0][component] : in[1][component]; break;
		case 7: mac_out[0] = mac_out[1] = mac_out[2] = mac_out[3] = in[0][0] * in[1][0] + in[0][1] * in[1][1] + in[0][2] * in[1][2] + in[0][3] * in[1][3]; break;
		case 11: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] < in[1][component] ? 1.0f : 0.0f; break;
		case 12: for (component = 0; component < 4; component++) mac_out[component] = in[0][component] >= in[1][component] ? 1.0f : 0.0f; break;
		case 13: A0 = (int)floor((double)in[0][0]); break;                                                 /* ARL */
		default:
			if (run_errors++ < 5)
				printf("  ERROR: MAC operation %lu not interpreted\n", mac);
		}
		switch (ilu)
		{
		case 0: break;
		case 1: memcpy(ilu_out, in[2], sizeof(ilu_out)); break;
		case 2: ilu_out[0] = ilu_out[1] = ilu_out[2] = ilu_out[3] = 1.0f / in[2][0]; break;
		case 3:                                                                                            /* RCC */
		{
			float value = in[2][0] == 0.0f ? 1.884467e19f : 1.0f / in[2][0];

			if (value > 0.0f)
				value = value < 5.42101e-20f ? 5.42101e-20f : value > 1.884467e19f ? 1.884467e19f : value;
			else
				value = value > -5.42101e-20f ? -5.42101e-20f : value < -1.884467e19f ? -1.884467e19f : value;
			ilu_out[0] = ilu_out[1] = ilu_out[2] = ilu_out[3] = value;
			break;
		}
		case 4: ilu_out[0] = ilu_out[1] = ilu_out[2] = ilu_out[3] = (float)(1.0 / sqrt(fabs((double)in[2][0]))); break; /* RSQ */
		case 5:                                                                                              /* EXP (y and z) */
			ilu_out[1] = (float)((double)in[2][0] - floor((double)in[2][0]));
			ilu_out[2] = (float)pow(2.0, (double)in[2][0]);
			break;
		case 7:                                                                                            /* LIT */
			ilu_out[0] = ilu_out[3] = 1.0f;
			ilu_out[1] = in[2][0] > 0.0f ? in[2][0] : 0.0f;
			ilu_out[2] = in[2][0] > 0.0f ? (float)pow(in[2][1] > 0.0f ? (double)in[2][1] : 0.0, (double)in[2][3]) : 0.0f;
			break;
		default:
			if (run_errors++ < 5)
				printf("  ERROR: ILU operation %lu not interpreted\n", ilu);
		}
		{
			unsigned long mac_mask = field(w, 3, 24, 4), ilu_mask = field(w, 3, 16, 4), out_mask = field(w, 3, 12, 4);
			unsigned long out_register = field(w, 3, 20, 4), address = field(w, 3, 3, 8);
			const float *value = field(w, 3, 2, 1) ? ilu_out : mac_out;

			for (component = 0; component < 4; component++)
			{
				unsigned long bit = 8UL >> component;

				if (mac_mask & bit)
					R[out_register][component] = mac_out[component];
				/* (paired with a MAC operation, the other unit's register is R1) */
				if (ilu_mask & bit)
					R[mac ? 1 : out_register][component] = ilu_out[component];
				if (out_mask & bit)
				{
					if (field(w, 3, 11, 1))
						out[address & 15][component] = value[component];
					else if (run_errors++ < 5)
						printf("  ERROR: a program writes a constant\n");
				}
			}
		}
		if (w[3] & 1)
			break;
	}
}

/* ---------- the same vertex, worked out directly */

struct expectation
{
	double x, y, depth, w, u, v;
};

static void expect(const struct xr_mesh *mesh, unsigned long index, struct expectation *out)
{
	const unsigned char *vertex = (const unsigned char *)mesh->vertices + index * mesh->vertex_stride;
	double p[3], t[2], world[3], clip[4];
	double half_width = (viewport.right - viewport.left) * 0.5, half_height = (viewport.bottom - viewport.top) * 0.5;
	int i, row;

	if (mesh->kind == XR_MESH_WORLD)
	{
		float f[3], g[2];

		memcpy(f, vertex + mesh->position_offset, sizeof(f));
		memcpy(g, vertex + mesh->texcoord_offset, sizeof(g));
		for (i = 0; i < 3; i++)
			p[i] = f[i];
		for (i = 0; i < 2; i++)
			t[i] = g[i];
	}
	else
	{
		unsigned short s[4], g[2];

		memcpy(s, vertex + mesh->position_offset, sizeof(s));
		memcpy(g, vertex + mesh->texcoord_offset, sizeof(g));
		for (i = 0; i < 3; i++)
			p[i] = s[i] / 65535.0 * mesh->position_scale[i] + mesh->position_shift[i];
		for (i = 0; i < 2; i++)
			t[i] = g[i] / 65535.0 * mesh->texcoord_scale[i] + mesh->texcoord_shift[i];
	}
	for (i = 0; i < 2; i++)
		t[i] = t[i] * mesh->texture_scale[i] + mesh->texture_shift[i];
	if (mesh->kind == XR_MESH_SKINNED)
	{
		const unsigned char *nodes = vertex + mesh->node_offset, *weights = vertex + mesh->weight_offset;

		world[0] = world[1] = world[2] = 0.0;
		for (i = 0; i < 4; i++)
		{
			const float *node = mesh->nodes + nodes[i] * 12;

			for (row = 0; row < 3; row++)
				world[row] += weights[i] / 255.0 * (node[row * 4] * p[0] + node[row * 4 + 1] * p[1] + node[row * 4 + 2] * p[2] + node[row * 4 + 3]);
		}
	}
	else if (mesh->kind == XR_MESH_RIGID && mesh->nodes)
	{
		for (row = 0; row < 3; row++)
			world[row] = mesh->nodes[row * 4] * p[0] + mesh->nodes[row * 4 + 1] * p[1] + mesh->nodes[row * 4 + 2] * p[2] + mesh->nodes[row * 4 + 3];
	}
	else
	{
		for (row = 0; row < 3; row++)
			world[row] = p[row];
	}
	for (row = 0; row < 4; row++)
	{
		const float *r = mesh->view_projection + row * 4;

		clip[row] = r[0] * world[0] + r[1] * world[1] + r[2] * world[2] + r[3];
	}
	out->w = clip[3];
	out->x = clip[0] / clip[3] * half_width + viewport.left + half_width + 0.53125;
	out->y = -clip[1] / clip[3] * half_height + viewport.top + half_height + 0.53125;
	/* the near plane (clip depth 1) at 0, the far one at the buffer's largest value; a reversed buffer keeps the
	clip depth */
	out->depth = (depth_reversed ? clip[2] / clip[3] : 1.0 - clip[2] / clip[3]) * xr_depth_scale();
	out->u = t[0];
	out->v = t[1];
}

/* (the rest of the core that a cube does not reach) */
int xr_texture_cache_written;
void nx_physical_free(void *address) { (void)address; }
unsigned long long nx_microseconds(void) { return 0; }
unsigned long xr_fence_after_draws(void) { return 0; }
int xr_fence_passed(unsigned long fence) { (void)fence; return 1; }
void xr_fence_wait(unsigned long fence) { (void)fence; }
void xr_log(const char *format, ...) { (void)format; }
void xr_state_fog(int mode, unsigned long constant) { (void)mode; (void)constant; }
void xr_state_terrain_gain(int gain) { (void)gain; }
void xr_state_bright(int bright) { (void)bright; }
void xr_state_overlay_program(const unsigned long *code, unsigned long count) { (void)code; (void)count; }
void xr_state_combine_change_colors(int count, const float colors[4][3]) { (void)count; (void)colors; }
void xr_state_combine_specular(int combine, int detail, int masked, const unsigned long reflection[3], int count,
	const float colors[4][3]) { (void)combine; (void)detail; (void)masked; (void)reflection; (void)count; (void)colors; }
void xr_state_combine_terrain(int pass, unsigned long factors[2][8]) { (void)pass; (void)factors; }
static struct xr_glow_setup glow_setup;
void xr_state_combiners_glow(struct xr_glow_setup *setup) { glow_setup = *setup; }
void xr_state_combiner_factors(unsigned long factor0, unsigned long factor1) { (void)factor0; (void)factor1; }
void xr_state_combiners(unsigned long id, unsigned long count, const unsigned long (*stages)[4], unsigned long final0,
	unsigned long final1) { (void)id; (void)count; (void)stages; (void)final0; (void)final1; }
int xr_texture_cache_is_wc(void) { return 0; }
void xr_texture_cache_usage(unsigned long *bytes, unsigned long *count, unsigned long *evictions) { *bytes = *count = *evictions = 0; }
int xr_texture_cache_vertex_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes)
	{ (void)memory; (void)physical; (void)bytes; return 0; }

/* ---------- the fog (xr_fog.c, the real one), worked out by the program at a vertex and by the processor's model */

char *port_xbox_getenv(const char *name) { (void)name; return NULL; }
void xr_game_atmosphere(const float *values, int valid, const float *eye, const float *forward, float exposure);

static int fog_failures;

static double worst(double a, double b)
{
	return a > b ? a : b;
}

/* a world triangle whose corners lie all round an eye, in the atmospheres the maps have */
static void check_fog(void)
{
	static const float air[][6] = {   /* beta_m, beta_p, g, height_p, height_m, bias */
		{ 0.000697f, 0.003634f, 0.4f, 10.0f, 30.0f, -20.0f }, { 0.001068f, 0.0f, 0.4f, 1.0f, 250.0f, -15.0f },
		{ 0.000498f, 0.001817f, 0.2f, 6.0f, 150.0f, 0.0f } };
	static const float eye[3] = { 12.0f, -30.0f, 6.0f }, forward[3] = { 0.6f, 0.64f, 0.48f };
	/* (right and up of that view; the projection's scales 1.4 and 1.9) */
	static const float right[3] = { 0.729537f, -0.683941f, 0.0f }, up[3] = { -0.328292f, -0.350178f, 0.877268f };
	static float projection[16];
	static const unsigned short indices[3] = { 0, 1, 2 };
	float *vertices = nx_physical_alloc(3 * 20, 0, 0, 0);
	int which, turn, i, k;

	for (i = 0; i < 3; i++)
	{
		projection[i] = 1.4f * right[i];
		projection[4 + i] = 1.9f * up[i];
		projection[12 + i] = forward[i];
	}
	for (i = 0; i < 4; i++)
		projection[4 * i + 3] = -(projection[4 * i] * eye[0] + projection[4 * i + 1] * eye[1] + projection[4 * i + 2] * eye[2]);
	projection[11] = 0.01f;
	for (which = 0; which < 3; which++)
	{
		const float *a = air[which];
		float values[24] = { 3.0f, 3.5f, 5.0f, 0.33f, 0.907f, 0.258f, 0, 65536.0f, 0, 0, 0, 0, 0, 0 };
		double worst_through = 0, worst_color = 0;
		struct xr_mesh mesh;

		values[6] = a[5];
		for (i = 0; i < 3; i++)
		{
			values[8 + i] = a[0];
			values[11 + i] = a[1];
		}
		/* (each kind of light in its share of the air: some 0.05 to 0.4 of white before the display's gamma) */
		for (i = 0; i < 3; i++)
		{
			values[14 + i] = 0.06f * a[0];
			values[17 + i] = 0.08f * a[1];
		}
		values[20] = a[2];
		values[22] = a[3];
		values[23] = a[4];
		xr_game_atmosphere(values, 1, eye, forward, 0.4f);
		memset(&mesh, 0, sizeof(mesh));
		mesh.kind = XR_MESH_WORLD;
		mesh.primitive = XR_TRIANGLES;
		mesh.vertices = vertices;
		mesh.vertex_count = 3;
		mesh.vertex_stride = 20;
		mesh.texcoord_offset = 12;
		mesh.indices = indices;
		mesh.index_count = 3;
		mesh.view_projection = projection;
		mesh.texture_scale[0] = mesh.texture_scale[1] = 1.0f;
		mesh.alpha_test = -1;
		mesh.fog = 1;
		for (turn = 0; turn < 64; turn++)
		{
			for (i = 0; i < 3; i++)
			{
				vertices[5 * i] = eye[0] + (float)((turn * 7 + i * 13) % 41 - 20) * 9.0f;
				vertices[5 * i + 1] = eye[1] + (float)((turn * 11 + i * 5) % 37 - 18) * 9.0f;
				vertices[5 * i + 2] = (float)((turn * 3 + i) % 9) * 2.0f;
				vertices[5 * i + 3] = vertices[5 * i + 4] = 0.0f;
			}
			if (!xr_mesh_draw(&mesh))
				fog_failures++;
			for (i = 0; i < 3; i++)
			{
				const unsigned long wanted = xr_fog_at(vertices + 5 * i);
				float out[16][4];

				run_program(words_mesh, (unsigned long)i, out);
				worst_through = worst(worst_through, fabs((out[5][0] > 1.0f ? 1.0f : out[5][0]) * 255.0 - (double)(wanted >> 24)));
				for (k = 0; k < 3; k++)
					worst_color = worst(worst_color, fabs(out[4][k] * 255.0 - (double)((wanted >> (16 - 8 * k)) & 255)));
			}
		}
		printf("fog %d: worst difference from the model %.1f (transmittance), %.1f (colour), in steps of 255\n", which,
			worst_through, worst_color);
		if (worst_through > 14.0 || worst_color > 10.0)
			fog_failures++;
		/* another copy of it, at another node (xr_mesh_draw_again) */
		if (which == 2)
		{
			static const float node[12] = { 0, -2, 0, 40, 2, 0, 0, -9, 0, 0, 2, 1 };
			struct expectation e;
			float out[16][4];

			mesh.nodes = node;
			mesh.node_count = 1;
			mesh.kind = XR_MESH_RIGID;   /* (expect() takes a node for a rigid mesh only) */
			mesh.position_scale[0] = mesh.position_scale[1] = mesh.position_scale[2] = 3.0f;
			mesh.vertex_stride = 20;
			if (!xr_mesh_draw_again(&mesh, 0, 3))
				fog_failures++;
			for (k = 0; k < 3; k++)
				table[XR_CONSTANT_BASE + XR_MESH_CONSTANT_POSITION_UNSIGN][k] = 65536.0f;
			formats[XR_SLOT_POSITION] = XR_SLOT_SHORTS(4, 20);
			run_program(words_mesh, 1, out);
			expect(&mesh, 1, &e);
			printf("another copy: %.3f %.3f (wanted %.3f %.3f)\n", out[0][0], out[0][1], e.x, e.y);
			if (fabs(out[0][0] - e.x) > 0.05 || fabs(out[0][1] - e.y) > 0.05)
				fog_failures++;
		}
	}
}

/* ---------- a draw: the real one, then the check */

static int failures;

int check_mesh_draw(const struct xr_mesh *mesh)
{
	static const char *const kinds[] = { "world", "rigid", "skinned" };
	unsigned long *from = nx_gpu_put, *p;
	unsigned long indices[256], index_count = 0, run_start = 0, triangles = 0, front = 0, back = 0;
	double error_xy = 0, error_depth = 0, error_w = 0, error_uv = 0, front_w = 0, back_w = 0;
	const unsigned long *program_words;
	int primitive = 0, result, i;

	memset(formats, 0, sizeof(formats));
	result = xr_mesh_draw(mesh);
	program_words = program == XR_PROGRAM_MESH_SKINNED ? words_skinned : words_mesh;
	printf("%s cube: drawn %d, program %d, viewport %ld,%ld-%ld,%ld, cull %d, depth %d\n", kinds[mesh->kind], result, program,
		viewport.left, viewport.top, viewport.right, viewport.bottom, cull, depth);
	for (p = from; p < nx_gpu_put;)
	{
		unsigned long header = *p++, count = (header >> 18) & 0x7ff, method = header & 0x1ffc, word;

		for (word = 0; word < count; word++, p++)
		{
			if (method == NV097_SET_BEGIN_END && *p)
			{
				primitive = (int)*p;
				run_start = index_count;
			}
			else if (method == NV097_ARRAY_ELEMENT16)
			{
				indices[index_count++] = *p & 0xffff;
				indices[index_count++] = *p >> 16;
			}
			else if (method == NV097_ARRAY_ELEMENT32)
				indices[index_count++] = *p;
			else if (method == NV097_SET_BEGIN_END)
			{
				/* the run's triangles */
				unsigned long first, step = primitive == XR_TRIANGLES ? 3 : 1;

				for (first = run_start; first + 3 <= index_count; first += step)
				{
					unsigned long corner[3];
					float out[3][16][4];
					double area;

					corner[0] = indices[first];
					corner[1] = indices[first + 1];
					corner[2] = indices[first + 2];
					/* (a strip's odd triangles turn the other way) */
					if (primitive == XR_TRIANGLE_STRIP && ((first - run_start) & 1))
					{
						unsigned long swap = corner[0];

						corner[0] = corner[1];
						corner[1] = swap;
					}
					for (i = 0; i < 3; i++)
					{
						struct expectation e;

						if (corner[i] >= mesh->vertex_count)
						{
							printf("  ERROR: index %lu of %lu vertices\n", corner[i], mesh->vertex_count);
							corner[i] = 0;
						}
						run_program(program_words, corner[i], out[i]);
						expect(mesh, corner[i], &e);
						error_xy = worst(error_xy, worst(fabs(out[i][0][0] - e.x), fabs(out[i][0][1] - e.y)));
						error_depth = worst(error_depth, fabs(out[i][0][2] - e.depth) * (16777215.0 / xr_depth_scale()));
						error_w = worst(error_w, fabs(out[i][0][3] - e.w));
						error_uv = worst(error_uv, worst(fabs(out[i][9][0] - e.u), fabs(out[i][9][1] - e.v)));
					}
					/* which way the triangle turns on the screen (y runs down):
					positive is clockwise to the eye */
					area = (double)(out[1][0][0] - out[0][0][0]) * (out[2][0][1] - out[0][0][1]) -
						(double)(out[2][0][0] - out[0][0][0]) * (out[1][0][1] - out[0][0][1]);
					if (area < 0)
					{
						front++;
						front_w += (out[0][0][3] + out[1][0][3] + out[2][0][3]) / 3.0;
					}
					else
					{
						back++;
						back_w += (out[0][0][3] + out[1][0][3] + out[2][0][3]) / 3.0;
					}
					triangles++;
				}
			}
		}
	}
	printf("  %lu indices, %lu triangles; worst difference: %.4f pixels, %.1f of 16777215 depth units, %.6f w, %.6f texture coordinate\n",
		index_count, triangles, error_xy, error_depth, error_w, error_uv);
	printf("  %lu counterclockwise on the screen (mean distance %.3f), %lu clockwise (%.3f): the cull drops the %s\n", front,
		front ? front_w / front : 0.0, back, back ? back_w / back : 0.0, cull == XR_CULL_CLOCKWISE ? "clockwise ones" :
		cull == XR_CULL_COUNTERCLOCKWISE ? "counterclockwise ones" : "none");
	/* (a cube has 12 triangles; the ones that turn counterclockwise on the
	screen must be the near ones, the faces the game's cull mode keeps) */
	if (!result || error_xy > 0.01 || error_depth > 64.0 || error_w > 0.001 || error_uv > 0.001 || triangles != 12 ||
		(front && back && front_w / front >= back_w / back))
	{
		printf("  FAILED\n");
		failures++;
	}
	else
		printf("  ok\n");
	return result;
}

void xr_draw_test_screen(void);

/* ---------- a shaded object's specular: the reflected direction (o[TEX3]), the highlight and the slant's weight (o[COL1])
of both shaded programs, against the same worked out here, for a camera whose place xr_view_eye has to find */

static int specular_failures;

static void check_specular(void)
{
	/* a camera at (3, -2, 5) that looks along (0.6, 0.8, 0), z up: x to the right, y up, w forward (z is not used) */
	static const float view[16] = { 0.8f, -0.6f, 0, -3.6f, 0, 0, 1.5f, -7.5f, 0, 0, 0, 1, 0.6f, 0.8f, 0, -0.2f };
	static const float node[3][4] = { { 0, -1, 0, 7 }, { 1, 0, 0, 1 }, { 0, 0, 1, 4 } };   /* a quarter turn, and moved */
	static const float eye[3] = { 3, -2, 5 }, light[3] = { -0.6f, 0, 0.8f }, color[3] = { 0.9f, 0.5f, 0.25f };
	static const float skinning[4] = { 765.0f, -31.5f, 1.0f, 0.0f };
	static const float normals[8][3] = { { 0, 0, 1 }, { 0.6f, 0, 0.8f }, { -0.48f, 0.6f, 0.64f }, { 0, -0.8f, 0.6f },
		{ 0, 0.8f, 0.6f }, { -0.6f, 0, -0.8f }, { 0.48f, -0.6f, -0.64f }, { -0.36f, 0.48f, -0.8f } };
	/* a position, a normal's two numbers (tools/h3x_normals.py) as 0 to 1, a skinned vertex's weights and nodes: the first node alone */
	float *vertex = (float *)(arena + sizeof(arena) - 64), found[3], out[16][4];
	const unsigned long at = PHYSICAL_BASE + sizeof(arena) - 64;
	int which, k, turn, lit_ones = 0;

	if (!xr_view_eye(view, found) || fabs(found[0] - eye[0]) + fabs(found[1] - eye[1]) + fabs(found[2] - eye[2]) > 1e-4)
	{
		printf("specular: the eye at %.3f %.3f %.3f\n", found[0], found[1], found[2]);
		specular_failures++;
	}
	for (which = 0; which < 2; which++)
	{
		float (*const constant)[4] = table + XR_CONSTANT_BASE;
		float (*const eye_light)[4] = constant + (which ? XR_MESH_CONSTANT_NODE : XR_MESH_CONSTANT_SKINNING);

		for (turn = 0; turn < 8; turn++)
		{
			double normal[3], way[3], length = 0, facing = 0, toward = 0, lit = 0, error = 0, wanted;

			memset(table, 0, sizeof(table));
			memset(formats, 0, sizeof(formats));
			memset(vertex, 0, 64);
			formats[XR_SLOT_POSITION] = 2 | 3 << 4;
			formats[XR_SLOT_TEXCOORD2] = formats[XR_SLOT_WEIGHT] = formats[XR_SLOT_NORMAL] = 2 | 4 << 4;
			offsets[XR_SLOT_POSITION] = at;
			offsets[XR_SLOT_TEXCOORD2] = at + 4;   /* (its last two) */
			offsets[XR_SLOT_WEIGHT] = at + 24;
			offsets[XR_SLOT_NORMAL] = at + 40;
			vertex[6] = 1.0f;
			memcpy(constant[XR_MESH_CONSTANT_VIEW_PROJECTION], view, sizeof(view));
			memcpy(which ? table[0] : constant[XR_MESH_CONSTANT_NODE], node, sizeof(node));
			if (which)
				memcpy(constant[XR_MESH_CONSTANT_SKINNING], skinning, sizeof(skinning));
			constant[XR_MESH_CONSTANT_POSITION_OFFSET][3] = 1.0f;
			constant[XR_MESH_CONSTANT_SHADE][0] = 3.0f;
			constant[XR_MESH_CONSTANT_SHADE + 1][0] = 2.0f;
			constant[XR_MESH_CONSTANT_SHADE + 1][1] = -1.0f;
			constant[XR_MESH_CONSTANT_SHADE + 1][2] = 1.0f;
			constant[XR_MESH_CONSTANT_SHADE + 1][3] = 0.15f;
			eye_light[0][3] = 6.0f;
			eye_light[1][3] = 0.2f;
			for (k = 0; k < 3; k++)
			{
				vertex[k] = (float)(turn * (k + 1)) * 0.25f - 1.0f;
				constant[XR_MESH_CONSTANT_POSITION_SCALE][k] = 1.0f;
				constant[XR_MESH_CONSTANT_SHADE][1 + k] = color[k];
				eye_light[0][k] = eye[k];
				eye_light[1][k] = light[k];
			}
			for (k = 0; k < 2; k++)
			{
				const float *n = normals[turn], sum = (float)fabs(n[0]) + (float)fabs(n[1]) + (float)fabs(n[2]);

				vertex[3 + k] = 0.5f + 0.5f * (n[2] >= 0 ? n[k] / sum : (n[k] >= 0 ? 1.0f : -1.0f) * (1.0f - (float)fabs(n[1 - k]) / sum));
			}
			run_program(which ? words_skinned_shaded : words_mesh_shaded, 0, out);
			for (k = 0; k < 3; k++)
			{
				normal[k] = node[k][0] * normals[turn][0] + node[k][1] * normals[turn][1] + node[k][2] * normals[turn][2];
				way[k] = eye[k] - (node[k][0] * vertex[0] + node[k][1] * vertex[1] + node[k][2] * vertex[2] + node[k][3]);
				length += way[k] * way[k];
				lit += normal[k] * light[k];
			}
			for (k = 0; k < 3; k++)
				facing += normal[k] * way[k] / sqrt(length);
			for (k = 0; k < 3; k++)
			{
				way[k] = 2.0 * facing * normal[k] - way[k] / sqrt(length);
				toward += way[k] * light[k];
				error = worst(error, fabs(out[12][k] - way[k]));
			}
			error = worst(error, fabs(out[4][3] - pow(facing < 1.0 ? 1.0 - facing : 0.0, 0.2)));
			wanted = lit > 0 && toward > 0 ? pow(toward, 6.0) : 0.0;
			lit_ones += wanted > 0.05;
			for (k = 0; k < 3; k++)
				error = worst(error, fabs(out[4][k] - wanted * color[k]));
			if (error > 0.002)
			{
				printf("specular: %s, normal %d: off by %.4f\n", which ? "skinned" : "rigid", turn, error);
				specular_failures++;
			}
		}
	}
	printf("specular: 16 vertices, %d of them with a highlight\n", lit_ones);
	if (!lit_ones || lit_ones == 16)
		specular_failures++;
}

/* ---------- a colour a vertex: four bytes of its own, or 16 bits in either half of four that two instances share
(h3x_lightmap.py whole_colour: what the half must come out as) */

static int color_failures;

static void check_vertex_colors(void)
{
	static const float projection[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
	static const unsigned short indices[3] = { 0, 1, 2 };
	static float vertices[15];
	unsigned long colors[3];
	struct xr_mesh mesh;
	double worst_color = 0.0;
	int turn, half, i, k;

	memset(&mesh, 0, sizeof(mesh));
	mesh.kind = XR_MESH_WORLD;
	mesh.primitive = XR_TRIANGLES;
	mesh.vertices = vertices;
	mesh.vertex_count = 3;
	mesh.vertex_stride = 20;
	mesh.texcoord_offset = 12;
	mesh.indices = indices;
	mesh.index_count = 3;
	mesh.view_projection = projection;
	mesh.texture_scale[0] = mesh.texture_scale[1] = 1.0f;
	mesh.alpha_test = -1;
	mesh.color[0] = mesh.color[1] = mesh.color[2] = mesh.color[3] = 1.0f;
	mesh.vertex_color_stride = 4;
	for (turn = 0; turn < 60; turn++)
	{
		for (i = 0; i < 3; i++)
			colors[i] = (unsigned long)(turn * 3 + i) * 0x9E3779B1UL ^ (unsigned long)(turn * 3 + i) << 13;
		if (turn == 0)
			colors[1] = 0xFFFFFFFFUL;
		for (half = -1; half < 3; half++)
		{
			mesh.vertex_colors = half < 0 ? NULL : colors;
			mesh.vertex_color_half = half < 0 ? 0 : half;
			arena_used = 0;
			if (!xr_mesh_draw(&mesh))
				color_failures++;
			for (i = 0; i < 3; i++)
			{
				const unsigned long bits = half == 1 ? colors[i] >> 16 : colors[i] & 0xFFFF;
				const unsigned long wanted = half < 0 ? 0xFFFFFFFFUL : half == 0 ? colors[i] : 0xFF000000UL |
					(bits >> 8) << 16 | ((bits >> 5 & 0x38) | (bits & 7)) * 255 / 63 << 8 | (bits & 0xFF);
				float out[16][4];

				run_program(words_mesh, (unsigned long)i, out);
				for (k = 0; k < 4; k++)
					worst_color = worst(worst_color, fabs(out[3][k] * 255.0 -
						(double)(wanted >> (k == 3 ? 24 : 16 - 8 * k) & 255)));
			}
		}
	}
	printf("colours a vertex: at most %.2f of 255 off\n", worst_color);
	if (worst_color > 2.5)
		color_failures++;
}

/* ---------- a glow (xr_mesh_glow.vp, xr_mesh_skinned_glow.vp) through xr_mesh_draw: its place, its four maps'
coordinates, and its colour, faded by the cosine to the eye; of a rigid mesh, a skinned one and one of the level's */

static int glow_failures;

static const unsigned long words_glow[] =
{
#include "programs/xr_mesh_glow.inl"
};
static const unsigned long words_skinned_glow[] =
{
#include "programs/xr_mesh_skinned_glow.inl"
};

static const unsigned long words_camo[] =
{
#include "programs/xr_mesh_camo.inl"
};
static const unsigned long words_skinned_camo[] =
{
#include "programs/xr_mesh_skinned_camo.inl"
};

static void check_glow(void)
{
	static const float view[16] = { 0.8f, -0.6f, 0, -3.6f, 0, 0, 1.5f, -7.5f, 0, 0, 0, 0.01f, 0.6f, 0.8f, 0, 30.0f };
	static const float node[12] = { 0, -1, 0, 7, 1, 0, 0, 1, 0, 0, 1, 4 }, eye[3] = { -15.6f, -26.8f, 5 };
	static const float normals[4][3] = { { 0, 0, 1 }, { 0.6f, 0, 0.8f }, { -0.48f, 0.6f, 0.64f }, { 0.48f, -0.6f, -0.64f } };
	static const unsigned short indices[3] = { 0, 1, 2 };
	static unsigned char vertices[3 * 24];
	static float world_vertices[15];
	static struct xr_texture map;
	struct xr_glow glow;
	struct xr_mesh mesh;
	int kind, turn, i, k;
	double worst_place = 0, worst_uv = 0, worst_color = 0, worst_camo = 0, away[3][4], faces[3][3];

	map.width = map.height = 64;
	for (kind = 0; kind < 3; kind++)
		for (turn = 0; turn < 4; turn++)
		{
			float *place = world_vertices;

			memset(&mesh, 0, sizeof(mesh));
			memset(&glow, 0, sizeof(glow));
			glow.map_count = 4;
			for (k = 0; k < 4; k++)
			{
				glow.transform[k][0] = 1.0f + (float)k;
				glow.transform[k][1] = 2.0f - 0.5f * (float)k;
				glow.transform[k][2] = 0.25f * (float)k;
				glow.transform[k][3] = -0.5f;
				mesh.glow_maps[k] = &map;
			}
			for (k = 0; k < 3; k++)
			{
				glow.colors[0][k] = 0.3f * (float)(k + 1);
				glow.edge[k] = 0.1f * (float)k;
				glow.center[k] = 1.0f;
			}
			glow.edge_power = 1.5f / 2.2f;
			for (i = 0; i < 3; i++)
			{
				unsigned short *s = (unsigned short *)(vertices + i * 24);
				const float *n = normals[turn], sum = (float)fabs(n[0]) + (float)fabs(n[1]) + (float)fabs(n[2]);
				unsigned char *two = (unsigned char *)(s + 3);

				s[0] = (unsigned short)(i * 20000 + 3000);
				s[1] = (unsigned short)(i * 9000 + 40000);
				s[2] = (unsigned short)(60000 - i * 20000);
				for (k = 0; k < 2; k++)
					two[k] = (unsigned char)((0.5f + 0.5f * (n[2] >= 0 ? n[k] / sum : (n[k] >= 0 ? 1.0f : -1.0f) *
						(1.0f - (float)fabs(n[1 - k]) / sum))) * 255.0f + 0.5f);
				s[4] = (unsigned short)(i * 30000);
				s[5] = 50000;
				memset(vertices + i * 24 + 12, 0, 12);
				vertices[i * 24 + 16] = 255;
				place[5 * i] = (float)i * 2.0f;
				place[5 * i + 1] = 3.0f - (float)i;
				place[5 * i + 2] = 1.0f;
				place[5 * i + 3] = 0.3f * (float)i;
				place[5 * i + 4] = 0.7f;
			}
			mesh.kind = kind == 0 ? XR_MESH_RIGID : kind == 1 ? XR_MESH_SKINNED : XR_MESH_WORLD;
			mesh.primitive = XR_TRIANGLES;
			mesh.vertices = kind == 2 ? (const void *)world_vertices : vertices;
			mesh.vertex_count = 3;
			mesh.vertex_stride = kind == 2 ? 20 : 24;
			mesh.texcoord_offset = kind == 2 ? 12 : 8;
			mesh.node_offset = 12;
			mesh.weight_offset = 16;
			mesh.indices = indices;
			mesh.index_count = 3;
			mesh.view_projection = view;
			if (kind != 2)
			{
				mesh.nodes = node;
				mesh.node_count = 1;
			}
			for (k = 0; k < 3; k++)
				mesh.position_scale[k] = 4.0f, mesh.position_shift[k] = -2.0f;
			mesh.texcoord_scale[0] = mesh.texcoord_scale[1] = 2.0f;
			mesh.texture_scale[0] = glow.transform[0][0];
			mesh.texture_scale[1] = glow.transform[0][1];
			mesh.texture_shift[0] = glow.transform[0][2];
			mesh.texture_shift[1] = glow.transform[0][3];
			mesh.texture = &map;
			mesh.alpha_test = -1;
			mesh.blend = XR_BLEND_SCREEN;
			mesh.glow = &glow;
			mesh.glow_scale = 1.0f;
			arena_used = 0;
			memset(formats, 0, sizeof(formats));
			if (!xr_mesh_draw(&mesh))
				glow_failures++;
			for (i = 0; i < 3; i++)
			{
				struct expectation e;
				float out[16][4];
				double w[3], n[3], length = 0, facing = 0, fade;

				run_program(kind == 1 ? words_skinned_glow : words_glow, (unsigned long)i, out);
				expect(&mesh, (unsigned long)i, &e);
				worst_place = worst(worst_place, worst(fabs(out[0][0] - e.x), fabs(out[0][1] - e.y)));
				for (k = 0; k < 4; k++)
				{
					const double u = (e.u - glow.transform[0][2]) / glow.transform[0][0] * glow.transform[k][0] + glow.transform[k][2];
					const double v = (e.v - glow.transform[0][3]) / glow.transform[0][1] * glow.transform[k][1] + glow.transform[k][3];

					worst_uv = worst(worst_uv, worst(fabs(out[9 + k][0] - u), fabs(out[9 + k][1] - v)));
					worst_uv = worst(worst_uv, fabs(out[9 + k][3] - 1.0));
				}
				for (k = 0; k < 3; k++)
				{
					const unsigned short *s = (const unsigned short *)(vertices + i * 24);

					w[k] = node[4 * k] * (s[0] / 65535.0 * 4 - 2) + node[4 * k + 1] * (s[1] / 65535.0 * 4 - 2) +
						node[4 * k + 2] * (s[2] / 65535.0 * 4 - 2) + node[4 * k + 3];
					n[k] = node[4 * k] * normals[turn][0] + node[4 * k + 1] * normals[turn][1] + node[4 * k + 2] * normals[turn][2];
					w[k] = eye[k] - w[k];
					length += w[k] * w[k];
				}
				for (k = 0; k < 3; k++)
					facing += w[k] * n[k] / sqrt(length);
				for (k = 0; k < 3; k++)
				{
					away[i][k] = w[k];
					faces[i][k] = n[k];
				}
				away[i][3] = sqrt(length);
				fade = pow(kind == 2 ? 2.0 / 3.0 : worst(fabs(facing), 0.05), glow.edge_power);
				for (k = 0; k < 3; k++)
					worst_color = worst(worst_color, fabs(out[3][k] - glow.colors[0][k] * (glow.edge[k] + (1.0 - glow.edge[k]) * fade)));
			}
			/* and the same mesh cloaked (xr_mesh_camo.vp): the copy's texel behind the pixel, shifted as active_camo.fx
			does, by an eye whose left is (-0.8, 0.6, 0) and whose up is (0, 0, 1) */
			if (kind != 2)
			{
				const struct xr_camo camo = { &map, { 40.0f, 30.0f }, { 0.5f, 1.25f }, 0.75f };
				const struct xr_viewport *window = xr_viewport();
				const double size[2] = { window->right - window->left, window->bottom - window->top };

				mesh.glow = NULL;
				mesh.camo = &camo;
				mesh.blend = XR_BLEND_ALPHA;
				if (!xr_mesh_draw(&mesh))
					glow_failures++;
				for (i = 0; i < 3; i++)
				{
					const double left = -0.8 * faces[i][0] + 0.6 * faces[i][1], up = faces[i][2];
					const double near_by = worst(0.5, away[i][3]);
					struct expectation e;
					float out[16][4], body[16][4];
					double u, v;

					/* (the body under a fading camouflage: to the last bit where the camouflage is, or it speckles) */
					run_program(kind == 1 ? words_skinned_shaded : words_mesh_shaded, (unsigned long)i, body);
					run_program(kind == 1 ? words_skinned_camo : words_camo, (unsigned long)i, out);
					if (memcmp(body[0], out[0], sizeof(out[0])))
						glow_failures++;
					expect(&mesh, (unsigned long)i, &e);
					u = (e.x - 40.0 + left * 0.25 / 16.0 / near_by * size[0]) * 0.5;
					v = (e.y - 30.0 + up * 0.25 / 9.0 / near_by * size[1]) * 1.25;
					worst_place = worst(worst_place, worst(fabs(out[0][0] - e.x), fabs(out[0][1] - e.y)));
					worst_camo = worst(worst_camo, worst(fabs(out[9][0] / out[9][3] - u), fabs(out[9][1] / out[9][3] - v)));
					worst_camo = worst(worst_camo, worst(fabs(out[3][3] - 0.75), fabs(out[3][0] - 1.0)));
				}
			}
		}
	printf("glow: 36 vertices, off by %.4f pixels, %.6f texture coordinate, %.4f of the colour\n", worst_place, worst_uv, worst_color);
	printf("camouflage: 24 vertices, off by %.4f of a texel of the picture behind\n", worst_camo);
	if (worst_place > 0.01 || worst_uv > 0.001 || worst_color > 0.01 || worst_camo > 0.02)
		glow_failures++;
}

/* ---------- a dynamic light over a part of the level (xr_lights.h): which triangles it takes, that a strip's are turned as
the hardware turns them, and where xr_mesh_light.vp has them: the mesh's own place, and across the light */

static int light_failures;

static const unsigned long words_light[] =
{
#include "../programs/xr_mesh_light.inl"
};

static void check_lights(void)
{
	static const float projection[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.5f, 0.25f, 0.1f, 0, 0, 2 };
	/* a floor of two triangles seen from above, one far from the light, and a ceiling's, which faces away from it */
	static const unsigned short list[12] = { 0, 1, 2, 2, 1, 3, 4, 5, 6, 0, 2, 1 }, strip[4] = { 0, 1, 2, 3 };
	static const float places[7][3] = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0 }, { 50, 0, 0 }, { 51, 0, 0 }, { 50, 1, 0 } };
	static float vertices[7][5];
	unsigned long parts, triangles, away, vertex, word, strip_lit = 0;
	struct xr_mesh mesh;
	double furthest = 0.0;
	int turn, i, k;

	for (i = 0; i < 7; i++)
		memcpy(vertices[i], places[i], sizeof(places[i]));
	memset(&mesh, 0, sizeof(mesh));
	mesh.kind = XR_MESH_WORLD;
	mesh.vertices = vertices;
	mesh.vertex_count = 7;
	mesh.vertex_stride = 20;
	mesh.texcoord_offset = 12;
	mesh.view_projection = projection;
	mesh.texture_scale[0] = mesh.texture_scale[1] = 1.0f;
	mesh.alpha_test = -1;
	mesh.color[0] = mesh.color[1] = mesh.color[2] = mesh.color[3] = 1.0f;
	mesh.texture = &dummy_texture;
	mesh.cull = XR_CULL_CLOCKWISE;
	mesh.light_takes = 1;
	mesh.light_tint[0] = mesh.light_tint[1] = mesh.light_tint[2] = 1.0f;
	memset(xr_lights, 0, sizeof(xr_lights));
	xr_light_count = 1;
	xr_lights[0].position[0] = 0.5f;
	xr_lights[0].position[2] = 1.0f;
	xr_lights[0].reach = 2.0f;
	/* a cone straight down, a half as wide as long */
	xr_lights[0].cone = 1;
	xr_lights[0].ahead[2] = -1.0f;
	xr_lights[0].side[0][0] = xr_lights[0].side[1][1] = 1.0f;
	xr_lights[0].narrow = 0.5f;
	for (turn = 0; turn < 2; turn++)
	{
		unsigned long *put = nx_gpu_put;
		float out[16][4], own[16][4];

		mesh.primitive = turn ? XR_TRIANGLE_STRIP : XR_TRIANGLES;
		mesh.indices = turn ? strip : list;
		mesh.index_count = turn ? 4 : 12;
		arena_used = 0;
		xr_mesh_light_statistics(&parts, &triangles, &away);
		if (!xr_mesh_draw(&mesh))
			light_failures++;
		xr_mesh_light_statistics(&parts, &triangles, &away);
		if (parts != 1 || triangles != 2 || away != (turn ? 0UL : 1UL))
			light_failures++;
		/* the last six indices sent: both turned as the first (0, 1, 2) is */
		for (word = 0; put + word + 3 < nx_gpu_put; word++)
			if (put[word] == (0UL | 1UL << 16) && put[word + 1] == (2UL | 2UL << 16) && put[word + 2] == (1UL | 3UL << 16))
				break;
		if (put + word + 3 >= nx_gpu_put)
			light_failures++;
		for (vertex = 0; vertex < 4; vertex++)
		{
			const float *p = places[vertex];
			const double wanted[7] = { 0.5 + (p[0] - 0.5) / 8, 0.5 + p[1] / 8, 0.5 - 1.0 / 8, 0.5, (p[0] - 0.5) * 0.5 + 0.5, p[1] * 0.5 + 0.5, 1.0 };
			float g[7];

			run_program(words_light, vertex, out);
			run_program(words_mesh, vertex, own);
			for (k = 0; k < 4; k++)
				if (out[0][k] != own[0][k])
					light_failures++;
			g[0] = out[10][0]; g[1] = out[10][1]; g[2] = out[11][0]; g[3] = out[11][1];
			g[4] = out[12][0]; g[5] = out[12][1]; g[6] = out[12][3];
			for (k = 0; k < 7; k++)
				furthest = worst(furthest, fabs(g[k] - wanted[k]));
		}
	}
	/* a long strip, turned, moved and three times its size: the boxes leave out only what the light
	does not reach (as many triangles, and as many turned away, as when each is a mesh of its own) */
	{
		static float places[1000][5];
		static unsigned short run[1400], single[1400][3];
		static const float node[12] = { 0, -3, 0, 7, 3, 0, 0, -4, 0, 0, 3, 2 };
		unsigned long lit, turned, count = 0, singles = 0;

		for (i = 0; i < 1000; i++)
		{
			places[i][0] = (float)(i / 2) * 0.1f;
			places[i][1] = (float)(i % 2) * 0.3f;
			places[i][2] = (float)(i * 7 % 5) * 0.01f;
		}
		for (i = 0; i < 1000; i++)
		{
			run[count++] = (unsigned short)i;
			if (i % 370 >= 2)
			{
				const int second = i % 370 & 1;

				single[singles][0] = (unsigned short)(i - 2 + second);
				single[singles][1] = (unsigned short)(i - 1 - second);
				single[singles++][2] = (unsigned short)i;
			}
			if (i % 370 == 369)
				run[count++] = 0xFFFF;
		}
		mesh.kind = XR_MESH_RIGID;
		mesh.vertex_count = 1000;
		mesh.nodes = node;
		mesh.node_count = 1;
		for (i = 0; i < 1000; i++)
		{
			unsigned short *to = (unsigned short *)places[i];

			for (k = 0; k < 3; k++)
				to[k] = (unsigned short)(places[i][k] / 50.0f * 65535.0f + 0.5f);
		}
		for (k = 0; k < 3; k++)
			mesh.position_scale[k] = 50.0f;
		xr_lights[0].cone = 0;
		xr_lights[0].reach = 1.5f;
		for (turn = 0; turn < 40; turn++)
		{
			/* (a place of the strip's, out of its plane by one) */
			xr_lights[0].position[0] = 7.0f - 3.0f * 0.15f;
			xr_lights[0].position[1] = -4.0f + 3.0f * 1.25f * (float)turn;
			xr_lights[0].position[2] = 3.0f;
			mesh.primitive = XR_TRIANGLE_STRIP;
			mesh.indices = run;
			mesh.index_count = count;
			lit = turned = 0;
			for (i = -1; i < (int)singles; i++)
			{
				arena_used = 0;
				nx_gpu_put = words;
				frame++;                 /* (a table that is full is begun again once a frame) */
				if (!xr_mesh_draw(&mesh))
					light_failures++;
				xr_mesh_light_statistics(&parts, &triangles, &away);
				lit += i < 0 ? triangles : 0 - triangles;
				turned += i < 0 ? away : 0 - away;
				strip_lit += i < 0 ? triangles : 0;
				mesh.primitive = XR_TRIANGLES;
				mesh.indices = single[i + 1 < (int)singles ? i + 1 : 0];
				mesh.index_count = 3;
			}
			if (lit || turned)
				light_failures++;
		}
	}
	xr_light_count = 0;
	printf("lights: at most %.6f off, %lu triangles of a strip lit\n", furthest, strip_lit);
	if (furthest > 1.0e-5 || !strip_lit)
		light_failures++;
}

/* ---------- a cube's shadow (xr_shadows.h): its volume is closed and turned one way (seen from any place it covers the whole
sphere or none of it), is where the light says, and stays closed for a mesh with a side missing; the same of a lamp's, ten away */

static int shadow_failures;

void xr_game_shadows_view(int on);         /* (xr_game.h) */
void xr_game_shadows(void);

static void check_shadows(void)
{
	static const float projection[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.5f, 0.25f, 0.1f, 0, 0, 2 };
	static const float node[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1 };
	static const unsigned char corners[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
	/* the light from (0.6, 0, 0.8): the middle of the shadow on z = 0 is at x = -0.75; the last is above the cube */
	static const struct { float at[3]; int inside; } points[] = { { { -0.75f, 0.05f, 0.0f }, 1 }, { { 0.03f, 0.02f, 0.0f }, 0 },
		{ { -0.75f, 0.4f, 0.0f }, 0 }, { { -1.3f, 0.03f, 0.0f }, 0 }, { { 0.04f, 0.03f, 1.5f }, 0 } };
	static unsigned short vertices[24][4], list[36];
	struct xr_mesh mesh;
	double furthest = 0.0;
	int face, i, k, turn;

	for (face = 0; face < 6; face++)
	{
		for (i = 0; i < 4; i++)
			for (k = 0; k < 3; k++)
				vertices[face * 4 + i][k] = corners[face][i] >> k & 1 ? 65535 : 0;
		for (i = 0; i < 6; i++)
			list[face * 6 + i] = (unsigned short)(face * 4 + "\0\1\2\0\2\3"[i]);
	}
	memset(&mesh, 0, sizeof(mesh));
	mesh.kind = XR_MESH_RIGID;
	mesh.vertices = vertices;
	mesh.vertex_count = 24;
	mesh.vertex_stride = 8;
	mesh.nodes = node;
	mesh.node_count = 1;
	mesh.primitive = XR_TRIANGLES;
	mesh.indices = list;
	mesh.view_projection = projection;
	for (k = 0; k < 3; k++)
	{
		mesh.position_scale[k] = 0.5f;
		mesh.position_shift[k] = -0.25f;
	}
	mesh.caster_light[0] = 0.6f;
	mesh.caster_light[2] = 0.8f;
	shadows_choice = 1;
	arena_used = 0;
	for (turn = 0; turn < 4; turn++)
	{
		static unsigned short sent[1024];
		const int open = turn & 1;
		unsigned long count = 0, *p, point;

		mesh.index_count = open ? 30 : 36;
		if (turn == 2)
		{
			mesh.caster_light[0] = mesh.caster_light[2] = 0.0f;
			memset(&xr_lights[0], 0, sizeof(xr_lights[0]));
			xr_lights[0].position[0] = 6.0f;
			xr_lights[0].position[2] = 9.0f;
			xr_lights[0].reach = 10.0f;
			xr_lights[0].color[0] = 0.5f;
			xr_lights[0].casts = xr_light_count = 1;
		}
		frame++;
		xr_game_shadows_view(1);
		xr_shadows_note(&mesh, 1);
		stencil_put[XR_STENCIL_COUNT_UP] = stencil_put[XR_STENCIL_COUNT_DOWN] = nx_gpu_put;
		xr_game_shadows();
		for (p = stencil_put[XR_STENCIL_COUNT_UP]; p < stencil_put[XR_STENCIL_COUNT_DOWN];)
		{
			unsigned long header = *p++, words = header >> 18 & 0x7ff;

			for (; words; words--, p++)
				if ((header & 0x1ffc) == NV097_ARRAY_ELEMENT16 && count + 2 <= 1024)
					sent[count++] = (unsigned short)*p, sent[count++] = (unsigned short)(*p >> 16);
				else if ((header & 0x1ffc) == NV097_ARRAY_ELEMENT32 && count < 1024)
					sent[count++] = (unsigned short)*p;
		}
		if (!count || count % 3)
			shadow_failures++;
		for (point = 0; point < sizeof(points) / sizeof(points[0]); point++)
		{
			double around = 0.0;
			unsigned long at;

			for (at = 0; at + 3 <= count; at += 3)
			{
				double v[3][3], length[3], dot[3];

				for (i = 0; i < 3; i++)
				{
					float place[4];

					fetch(XR_SLOT_POSITION, sent[at + i], place);
					for (k = 0; k < 3; k++)
						v[i][k] = place[k] - points[point].at[k];
					length[i] = sqrt(v[i][0] * v[i][0] + v[i][1] * v[i][1] + v[i][2] * v[i][2]);
				}
				for (i = 0; i < 3; i++)
					dot[i] = v[i][0] * v[(i + 1) % 3][0] + v[i][1] * v[(i + 1) % 3][1] + v[i][2] * v[(i + 1) % 3][2];
				/* (the angle a triangle takes of the sphere around the point) */
				around += 2.0 * atan2(v[0][0] * (v[1][1] * v[2][2] - v[1][2] * v[2][1]) + v[0][1] * (v[1][2] * v[2][0] -
					v[1][0] * v[2][2]) + v[0][2] * (v[1][0] * v[2][1] - v[1][1] * v[2][0]), length[0] * length[1] * length[2] +
					dot[0] * length[2] + dot[1] * length[0] + dot[2] * length[1]) / 12.566370614359172;
			}
			if (open && points[point].inside)
				furthest = worst(furthest, fabs(around - floor(around + 0.5)));
			else
				furthest = worst(furthest, fabs(around - points[point].inside));
		}
	}
	shadows_choice = 0;
	printf("shadows: a cube's, at most %.6f of a sphere off\n", furthest);
	if (furthest > 0.0001)
		shadow_failures++;
}

int main(void)
{
	static const unsigned long frames[] = { 0, 37, 200, 333, 479 };
	unsigned long index;

	for (depth_reversed = 0; depth_reversed < 2; depth_reversed++)
	{
		for (index = 0; index < sizeof(frames) / sizeof(frames[0]); index++)
		{
			frame = frames[index];
			printf("---- frame %lu, %s depth\n", frame, depth_reversed ? "reversed float" : "integer");
			xr_draw_test_screen();
		}
	}
	depth_reversed = 0;
	check_fog();
	check_specular();
	check_vertex_colors();
	check_glow();
	check_lights();
	check_shadows();
	printf("%d cubes, %d fogs, %d speculars, %d colours, %d glows, %d lights and %d shadows failed, %d interpreter errors\n", failures, fog_failures,
		specular_failures, color_failures, glow_failures, light_failures, shadow_failures, run_errors);
	return failures || fog_failures || specular_failures || color_failures || glow_failures || light_failures || shadow_failures || run_errors ? 1 : 0;
}
