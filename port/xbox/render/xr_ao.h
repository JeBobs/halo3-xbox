/*
XR_AO.H

Ambient occlusion from the depth buffer, after upstream's (its xr_ao.h): corners, creases and what stands on the ground get a soft
darkness, nothing drawn again for it. HALO3_XBOX_AO=1: its pictures and tables take 1 MB, and the depth buffer cannot be compressed
(rx_gpu.cpp). Included by xr_game.c.

A place whose two neighbours, the same way off on either side, are together nearer to the eye than it is lies in a hollow. What
the console has for that is a texture looked up by another's bytes, and dot products of texels. So each depth becomes an angle,
one turn an octave of distance: the sine of the angle between two places is how much nearer the one is, by their distance.

Our depth is a float (near / z, xr_depth_reversed), which holds the octave in its exponent and the place in the octave in its
sixteen bits of mantissa: the angle is a table by the mantissa's two bytes, whatever the distance, where upstream's fixed depth
wants two, one near and one far. In four steps:

1. Each angle, half the screen's size each way: its cosine and sine in red and green, shrunk to nothing between 30 and 85 units.
   In alpha, roughly, the distance itself: the exponent and a little of the mantissa.
2. The same turned a quarter: the sine and minus the cosine.
3. For each pair of neighbours the two sines' sum, where it is over a floor (the texels' coarseness); a neighbour much nearer or
   farther (another object, the sky) takes the pair away. Four distances, two pairs each, added up.
4. The sum smoothed: one less so much of it multiplies the picture.
*/

#include "../rxdk/rx_gpu.h"

extern int xr_texture_cache_written;     /* (xr_texture.c) */

#define AO_NEAREST 211UL                 /* the exponent at some 400 units; one more an octave nearer */
#define AO_STRENGTH 0xFFC4C0B8UL         /* the most it takes, of red, green and blue */

/* the angles (0), turned (1), the sum (2); the tables of the angle and of the angle turned */
static struct xr_texture *ao_pictures[3], *ao_tables[2];

/* a texel of the tables: the angle of a mantissa (of 65536) */
static unsigned long ao_texel(unsigned long mantissa, int turned)
{
	const double octave = log(1.0 + (double)mantissa / 65536.0) / 0.69314718056;
	const double cosine = cos(-6.283185307179586 * octave), sine = sin(-6.283185307179586 * octave);

	return (unsigned long)(255.0 * octave) << 24 | (unsigned long)(127.5 + 127.0 * (turned ? sine : cosine) + 0.5) << 16 |
		(unsigned long)(127.5 + 127.0 * (turned ? -cosine : sine) + 0.5) << 8 | 128UL;
}

static int ao_ready(void)
{
	const struct xr_texture *frame = xr_back_buffer_texture();
	const unsigned short width = (unsigned short)(frame->width / 2), height = (unsigned short)(frame->height / 2);
	const unsigned short sizes[3][2] = { { width, height }, { width, height }, { width, height } };
	unsigned long row[256], x, y;
	int turned;

	if (!rx_gpu_depth_readable())
		return 0;
	for (turned = 0; turned < 2; turned++)
	{
		if (ao_tables[turned])
			continue;
		ao_tables[turned] = xr_texture_create(256, 64, 1, XR_FORMAT_A8R8G8B8);
		if (!ao_tables[turned])
			return 0;
		for (y = 0; y < 64; y++)
		{
			for (x = 0; x < 256; x++)
				row[x] = ao_texel(x * 256 + y * 4 + 2, turned);
			xr_texture_write_row(ao_tables[turned], 0, y, row);
		}
		xr_texture_cache_written = 1;
	}
	return xr_pictures_ready(ao_pictures, sizes, 3);
}

/* The stencil shadows' edges (xr_shadows.h) are as hard as knives, where the Xbox 360's maps were smoothed. How much light they
leave goes into the frame's alpha, which is taken down to half the size (a quarter at 720p, for the room; the middle of sixteen
pixels either way), smoothed with a cross that is turned a little, and multiplies the picture (upstream's way, its soft_draw).
ponytail: a view of a split screen keeps the hard edges; the pictures would need the views' borders kept apart. */
int xr_soft_ready(void)
{
	const struct xr_texture *frame = xr_back_buffer_texture();
	const struct xr_viewport *viewport = xr_viewport();
	const int share = frame->height > 480 ? 4 : 2;
	const unsigned short width = (unsigned short)(frame->width / share), height = (unsigned short)(frame->height / share);
	const unsigned short sizes[2][2] = { { width, height }, { width, height } };

	static int logged = -1;
	const int whole = !viewport->left && !viewport->top && viewport->right == (long)frame->width &&
		viewport->bottom == (long)frame->height;
	const int ready = !xr_game_camera_drawing() && whole && xr_pictures_ready(ao_pictures, sizes, 2);

	if (!xr_game_camera_drawing() && ready != logged)
		xr_log("game: shadows: %s edges (the view %ld,%ld to %ld,%ld of %lux%lu)", ready ? "soft" : whole ? "no room for soft" :
			"hard", viewport->left, viewport->top, viewport->right, viewport->bottom, (unsigned long)frame->width,
			(unsigned long)frame->height);
	if (!xr_game_camera_drawing())
		logged = ready;
	return ready;
}

void xr_soft_draw(void)
{
	/* four readings' middle: of their alpha, of their colour */
	static struct xr_glow_setup alpha = { 3, {
		{ 0x18201920UL, 0, 0x00030C00UL, 0 }, { 0x1A201B20UL, 0, 0x00030D00UL, 0 }, { 0x0C200D20UL, 0x30300000UL, 0x00030C00UL, 0x000000C0UL } },
		{ { 0 } }, 0x0000000CUL, 0x00001C80UL };
	static struct xr_glow_setup color = { 3, {
		{ 0x08200920UL, 0, 0x00030C00UL, 0 }, { 0x0A200B20UL, 0, 0x00030D00UL, 0 }, { 0x0C200D20UL, 0x30300000UL, 0x00030C00UL, 0x000000C0UL } },
		{ { 0 } }, 0x0000000CUL, 0x00001C80UL };
	static const float block[4][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { -1.0f, 1.0f }, { 1.0f, 1.0f } };
	static const float turned[4][2] = { { 1.5f, 0.5f }, { -0.5f, 1.5f }, { -1.5f, -0.5f }, { 0.5f, -1.5f } };
	static const float smooth[4][2] = { { -0.75f, -0.75f }, { 0.75f, -0.75f }, { -0.75f, 0.75f }, { 0.75f, 0.75f } };
	const struct xr_texture *frame = xr_back_buffer_texture();
	const float width = (float)frame->width, height = (float)frame->height;
	const long part[4] = { 0, 0, (long)frame->width, (long)frame->height };
	struct xr_2d_state state;

	xr_2d_state_default(&state);
	state.blend = XR_BLEND_OPAQUE;
	state.stages = &alpha;
	state.places = block;
	xr_picture_pass(ao_pictures[0], NULL, part, &state, 0xFFFFFFFFUL);
	state.stages = &color;
	state.places = turned;
	xr_picture_pass(ao_pictures[1], ao_pictures[0], NULL, &state, 0xFFFFFFFFUL);
	state.places = smooth;
	state.blend = XR_BLEND_MULTIPLY;
	state.texture = ao_pictures[1];
	xr_2d_rectangle(&state, 0.0f, 0.0f, width, height, 0.5f / width, 0.5f / height, 1.0f + 0.5f / width, 1.0f + 0.5f / height,
		0xFFFFFFFFUL);
}

/* a rectangle whose pixels are so many of the pictures' texels, each at its place in them */
static void ao_rectangle(const struct xr_2d_state *state, float left, float top, float right, float bottom, float texels)
{
	const float across = texels / (float)ao_pictures[0]->width, down = texels / (float)ao_pictures[0]->height;

	xr_2d_rectangle(state, left, top, right, bottom, (left + 0.5f) * across, (top + 0.5f) * down, (right + 0.5f) * across,
		(bottom + 0.5f) * down, 0xFFFFFFFFUL);
}

void xr_ao_draw(void)
{
	/* the depth twice (T0: the lookup's; T2: its exponent in alpha), the table's texel (T1): the rough distance, sixteen steps an
	octave; how much of the angle is left at it; the angle times that */
	static struct xr_glow_setup angle = { 5, {
		{ 0, 0x1A30F130UL, 0, 0x00020C00UL }, { 0, 0x1C301911UL, 0, 0x00020C00UL }, { 0, 0x1C30F130UL, 0, 0x00020D00UL },
		{ 0, 0x1D110000UL, 0, 0x000200D0UL }, { 0x491D2020UL, 0, 0x00030C00UL, 0 } },
		{ { AO_NEAREST << 24, 4UL << 24, 36UL << 24, 169UL << 24 } }, 0x0000000CUL, 0x00001C80UL };
	/* a pair (T0 the place, turned; T1, T2 its neighbours): the two sines, and four times how much the rough distances are apart;
	the sines' sum times the pair's gain (C0, times four), and the other's; again four times, both; four times the squares' sum;
	the sum times one less that, less a little (C1); times its share (C0's alpha) */
	static struct xr_glow_setup pair = { 6, {
		{ 0x4849484AUL, 0x1830F930UL, 0x000030CDUL, 0x00020C00UL }, { 0xCC01CD01UL, 0x1830FA30UL, 0x00020C00UL, 0x00020D00UL },
		{ 0xDC200000UL, 0xDD300000UL, 0x00020090UL, 0x000200D0UL }, { 0xC9C9DDDDUL, 0, 0x00020400UL, 0 },
		{ 0x0C24E220UL, 0, 0x00000C00UL, 0 }, { 0x0C110000UL, 0x30300000UL, 0x000000C0UL, 0x000000C0UL } },
		{ { 0 } }, 0x0000000CUL, 0x00001C80UL };
	/* four readings' middle, and one less C0 times that */
	static struct xr_glow_setup over = { 4, {
		{ 0x08200920UL, 0, 0x00030C00UL, 0 }, { 0x0A200B20UL, 0, 0x00030D00UL, 0 }, { 0x0C200D20UL, 0, 0x00030C00UL, 0 },
		{ 0xE10C2020UL, 0x30300000UL, 0x00000C00UL, 0x000000C0UL } }, { { 0, 0, 0, AO_STRENGTH } }, 0x0000000CUL, 0x00001C80UL };
	/* in the pictures' texels, at 240 rows; the gain is a quarter of what the sines' sum is multiplied by */
	static const struct { signed char x, y; float gain, floor; } pairs[8] =
	{
		{ 3, 0, 0.85f, 0.05f }, { 0, 3, 0.85f, 0.05f }, { 4, 4, 0.43f, 0.04f }, { 4, -4, 0.43f, 0.04f },
		{ 11, 5, 0.22f, 0.03f }, { -5, 11, 0.22f, 0.03f }, { 8, 18, 0.15f, 0.03f }, { 18, -8, 0.15f, 0.03f },
	};
	/* (the depth's upper left texel of the four that a pixel of half the size has) */
	static const float corner[4][2] = { { -0.5f, -0.5f }, { 0.0f, 0.0f }, { -0.5f, -0.5f }, { 0.0f, 0.0f } }, smooth[4][2] = { { -0.75f, -0.75f }, { 0.75f, -0.75f }, { -0.75f, 0.75f }, { 0.75f, 0.75f } };
	const struct xr_viewport *viewport = xr_viewport();
	const long part[4] = { viewport->left / 2, viewport->top / 2, viewport->right / 2, viewport->bottom / 2 };
	float places[4][2];
	struct xr_2d_state state;
	int which, stage;

	if (!xr_in_frame() || xr_scissor_empty() || part[2] - part[0] < 64 || part[3] - part[1] < 64 || xr_game_camera_drawing() ||
		!ao_ready())
		return;
	xr_2d_state_default(&state);
	state.space = XR_SPACE_PIXELS;
	state.blend = XR_BLEND_OPAQUE;
	state.filter = XR_FILTER_POINT;
	state.places = corner;
	/* ---------- the angles */
	state.texture = xr_depth_buffer_texture(1);
	state.third = xr_depth_buffer_texture(0);
	state.stages = &angle;
	state.modes = 0x01UL | 0x10UL << 5 | 0x01UL << 10;
	for (which = 0; which < 2; which++)
	{
		state.second = ao_tables[which];
		xr_picture_begin(ao_pictures[which]);
		ao_rectangle(&state, (float)part[0], (float)part[1], (float)part[2], (float)part[3], 1.0f);
		xr_picture_end(ao_pictures[which]);
	}
	/* ---------- the pairs, added up */
	xr_picture_begin(ao_pictures[2]);
	state.modes = 0;
	state.places = NULL;
	state.stages = NULL;
	state.texture = state.second = NULL;
	xr_2d_rectangle(&state, (float)part[0], (float)part[1], (float)part[2], (float)part[3], 0.0f, 0.0f, 1.0f, 1.0f, 0xFF000000UL);
	state.blend = XR_BLEND_ADDITIVE;
	state.stages = &pair;
	state.places = (const float (*)[2])places;
	state.texture = ao_pictures[1];
	state.second = state.third = ao_pictures[0];
	memset(places, 0, sizeof(places));
	for (which = 0; which < 8; which++)
	{
		const long x = pairs[which].x * (long)ao_pictures[0]->height / 240, y = pairs[which].y * (long)ao_pictures[0]->height / 240;
		const long in_x = x < 0 ? -x : x, in_y = y < 0 ? -y : y;
		/* (where both neighbours are in the picture) */
		const float left = (float)(part[0] + in_x), top = (float)(part[1] + in_y), right = (float)(part[2] - in_x),
			bottom = (float)(part[3] - in_y);

		places[1][0] = (float)x;
		places[1][1] = (float)y;
		places[2][0] = (float)-x;
		places[2][1] = (float)-y;
		for (stage = 0; stage < 6; stage++)
		{
			pair.factors[0][stage] = 0x20000000UL | (unsigned long)(pairs[which].gain * 255.0f + 0.5f) * 0x010101UL;
			pair.factors[1][stage] = (unsigned long)(pairs[which].floor * 255.0f + 0.5f) * 0x010101UL;
		}
		ao_rectangle(&state, left, top, right, bottom, 1.0f);
	}
	xr_picture_end(ao_pictures[2]);
	/* ---------- over the frame */
	state.blend = XR_BLEND_MULTIPLY;
	state.filter = XR_FILTER_LINEAR;
	state.stages = &over;
	state.places = smooth;
	state.texture = ao_pictures[2];
	state.second = state.third = NULL;
	ao_rectangle(&state, (float)viewport->left, (float)viewport->top, (float)viewport->right, (float)viewport->bottom, 0.5f);
}
