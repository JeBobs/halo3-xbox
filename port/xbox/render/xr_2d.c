/*
XR_2D.C

Screen geometry: the menus' bitmaps, text, the HUD. The game hands these
over as "screen vertices" (a position, a texture coordinate, a colour: its
rasterizer_vertex_screen) with one texture and a blend mode; on the Xbox 360
an explicit shader pair drew them, here one small vertex program
(programs/xr_2d.vp) and a one-stage register combiner do.

The vertices go to the GPU inside the push buffer, attribute by attribute
(the texture coordinate, the colour, then the position, which completes the
vertex), as the Halo CE console device's immediate mode sent that game's
text and menus: the vertex data methods with the arrays off. Ten words a
vertex. The NV2A can also take whole vertices as one block
(NV097_INLINE_ARRAY, half the words); the Halo CE device never used it, so
it stays a later optimisation to try on a console.

Positions. The game's screen code has already turned pixels into clip space
for the Xbox 360's Direct3D: x' = (x - 0.5) * 2 / width - 1, the half pixel
because Direct3D 9 puts pixel centres on whole coordinates. The NV2A puts
them on halves, and the retail Direct3D 8 runtime made up for it by adding
0.5 (and 1/32 against the rasterizer's rounding) to the viewport's offset:
with the same 0.53125 here, a quad the game meant to cover pixels 0 to 639
covers exactly those. For positions in pixels the two cancel, leaving 1/32.
*/

#include <string.h>

#include "xr_internal.h"

/* the vertices of one reservation in the push buffer */
#define VERTEX_BATCH 96
#define VERTEX_DWORDS 10

void xr_2d_state_default(struct xr_2d_state *state)
{
	memset(state, 0, sizeof(*state));
	state->blend = XR_BLEND_ALPHA;
	state->combine = XR_COMBINE_MODULATE;
	state->filter = XR_FILTER_LINEAR;
	state->address_u = state->address_v = XR_ADDRESS_CLAMP;
	state->space = XR_SPACE_CLIP;
	state->tint[0] = state->tint[1] = state->tint[2] = state->tint[3] = 1.0f;
}

void xr_2d_draw(const struct xr_2d_state *state, int primitive, const struct xr_screen_vertex *vertices,
	unsigned long vertex_count)
{
	const struct xr_viewport *viewport = xr_viewport();
	const struct xr_texture *texture = state->texture;
	float constants[XR_2D_CONSTANT_COUNT][4];
	float *scale = constants[XR_2D_CONSTANT_POSITION_SCALE], *offset = constants[XR_2D_CONSTANT_POSITION_OFFSET];
	float *texcoord0 = constants[XR_2D_CONSTANT_TEXCOORD0_SCALE], *texcoord1 = constants[XR_2D_CONSTANT_TEXCOORD1_SCALE];
	const unsigned long *words = (const unsigned long *)vertices;
	unsigned long *p;

	if (!xr_in_frame() || !vertices || !vertex_count || xr_scissor_empty() || viewport->right <= viewport->left ||
		viewport->bottom <= viewport->top)
		return;
	/* the position to the screen: scale and offset, with w passed through
	(the program multiplies and adds all four components) */
	if (state->space == XR_SPACE_PIXELS)
	{
		scale[0] = scale[1] = 1.0f;
		offset[0] = offset[1] = 0.03125f;
	}
	else
	{
		float half_width = (float)(viewport->right - viewport->left) * 0.5f;
		float half_height = (float)(viewport->bottom - viewport->top) * 0.5f;

		scale[0] = half_width;
		scale[1] = -half_height;
		offset[0] = (float)viewport->left + half_width + 0.53125f;
		offset[1] = (float)viewport->top + half_height + 0.53125f;
	}
	scale[2] = 0.0f;
	scale[3] = 1.0f;
	offset[2] = offset[3] = 0.0f;
	memcpy(constants[XR_2D_CONSTANT_TINT], state->tint, 4 * sizeof(float));
	/* a linear texture is addressed in texels */
	texcoord0[0] = texture && texture->linear ? (float)texture->width : 1.0f;
	texcoord0[1] = texture && texture->linear ? (float)texture->height : 1.0f;
	texcoord0[2] = texcoord0[3] = 1.0f;
	texcoord1[0] = texcoord1[1] = texcoord1[2] = texcoord1[3] = 1.0f;

	xr_state_program(XR_PROGRAM_2D);
	xr_state_constants(0, constants[0], XR_2D_CONSTANT_COUNT);
	xr_state_depth(XR_DEPTH_OFF);
	xr_state_cull(XR_CULL_NONE);
	xr_state_alpha_test(-1);
	xr_state_blend(state->blend);
	xr_state_texture(0, texture, state->filter, state->address_u, state->address_v);
	xr_state_texture(1, NULL, 0, 0, 0);
	xr_state_combine(state->combine, texture != NULL);
	/* (build 84) no fog on the screen */
	xr_state_fog(XR_FOG_NONE, 0);
	xr_state_immediate_vertices();

	xr_push_primitive_room(vertex_count * VERTEX_DWORDS + 8);
	p = xr_push_begin(2);
	xr_push_end(xr_push1(p, NV097_SET_BEGIN_END, (unsigned long)primitive));
	while (vertex_count)
	{
		unsigned long batch = vertex_count > VERTEX_BATCH ? VERTEX_BATCH : vertex_count, index;

		p = xr_push_begin(batch * VERTEX_DWORDS);
		for (index = 0; index < batch; index++, words += 5, p += VERTEX_DWORDS)
		{
			/* (x, y, u, v, colour: the vertex's five words) */
			p[0] = XR_METHOD(2, NV097_SET_VERTEX_DATA2F_M + XR_SLOT_TEXCOORD0 * 8);
			p[1] = words[2];
			p[2] = words[3];
			p[3] = XR_METHOD(1, NV097_SET_VERTEX_DATA4UB + XR_SLOT_DIFFUSE * 4);
			p[4] = xr_swap_red_blue(words[4]);
			p[5] = XR_METHOD(4, NV097_SET_VERTEX4F);
			p[6] = words[0];
			p[7] = words[1];
			p[8] = 0;            /* z 0.0 */
			p[9] = 0x3f800000UL; /* w 1.0 */
		}
		xr_push_end(p);
		vertex_count -= batch;
	}
	p = xr_push_begin(2);
	xr_push_end(xr_push1(p, NV097_SET_BEGIN_END, 0));
}

void xr_2d_rectangle(const struct xr_2d_state *state, float left, float top, float right, float bottom, float u0,
	float v0, float u1, float v1, unsigned long color)
{
	struct xr_2d_state pixels = *state;
	struct xr_screen_vertex vertices[4];

	pixels.space = XR_SPACE_PIXELS;
	vertices[0].x = left;
	vertices[0].y = top;
	vertices[0].u = u0;
	vertices[0].v = v0;
	vertices[1].x = right;
	vertices[1].y = top;
	vertices[1].u = u1;
	vertices[1].v = v0;
	vertices[2].x = right;
	vertices[2].y = bottom;
	vertices[2].u = u1;
	vertices[2].v = v1;
	vertices[3].x = left;
	vertices[3].y = bottom;
	vertices[3].u = u0;
	vertices[3].v = v1;
	vertices[0].color = vertices[1].color = vertices[2].color = vertices[3].color = color;
	xr_2d_draw(&pixels, XR_QUADS, vertices, 4);
}
