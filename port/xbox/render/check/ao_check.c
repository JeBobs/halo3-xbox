/*
AO_CHECK.C

The ambient occlusion (xr_ao.h) on the build machine: its own passes, drawn in software with the interpreter of combiners.h, over the
depth of a made scene: a floor, a wall across it, a box on the floor, sky over the wall. Open floor, wall and sky must stay as they
are, the corner and the foot of the box go darker, and nothing around the box's edge high over the floor. With a file's name: what
the picture is multiplied by, as a PGM. Built and run by run.sh.
*/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xr_internal.h"
#include "xr_game.h"
#include "combiners.h"

#define WIDTH 640
#define HEIGHT 480

int xr_texture_cache_written;
static struct xr_texture frame, depth[2], made[8], *target;
static struct xr_viewport view;

int rx_gpu_depth_readable(void) { return 1; }
int xr_in_frame(void) { return 1; }
int xr_scissor_empty(void) { return 0; }
void xr_log(const char *format, ...) { (void)format; }
int xr_game_camera_drawing(void) { return 0; }
void xr_picture_pass(struct xr_texture *to, const struct xr_texture *from, const long part[4], const struct xr_2d_state *with,
	unsigned long color) { }   /* (the soft shadows', which are not looked at here) */
const struct xr_viewport *xr_viewport(void) { return &view; }
const struct xr_texture *xr_back_buffer_texture(void) { return &frame; }
const struct xr_texture *xr_depth_buffer_texture(int order) { return &depth[order]; }
void xr_2d_state_default(struct xr_2d_state *state) { memset(state, 0, sizeof(*state)); }
void xr_picture_begin(const struct xr_texture *to) { target = (struct xr_texture *)to; }
void xr_picture_end(struct xr_texture *to) { (void)to; target = &frame; }

static void picture(struct xr_texture *t, unsigned long width, unsigned long height)
{
	t->width = (unsigned short)width;
	t->height = (unsigned short)height;
	t->memory = calloc(width * height, 4);
}

struct xr_texture *xr_texture_create(unsigned long width, unsigned long height, unsigned long levels, int format)
{
	static int count;

	(void)levels, (void)format;
	picture(&made[count], width, height);
	return &made[count++];
}

int xr_pictures_ready(struct xr_texture **pictures, const unsigned short (*sizes)[2], int count)
{
	int i;

	for (i = 0; i < count; i++)
		if (!pictures[i])
			pictures[i] = xr_texture_create(sizes[i][0], sizes[i][1], 1, 0);
	return 1;
}

void xr_texture_write_row(struct xr_texture *t, unsigned long level, unsigned long y, const void *texels)
{
	(void)level;
	memcpy(t->memory + y * t->width * 4, texels, t->width * 4UL);
}

/* a texel's word as red, green, blue, alpha; the depth buffer's second order has the word's bytes from the top in that order */
static void texel(const struct xr_texture *t, long x, long y, double out[4])
{
	const long column = x < 0 ? 0 : x >= t->width ? t->width - 1 : x, row = y < 0 ? 0 : y >= t->height ? t->height - 1 : y;
	const unsigned long word = ((const unsigned long *)t->memory)[row * t->width + column];
	const int high = t == &depth[1] ? 24 : 16;
	int c;

	for (c = 0; c < 3; c++)
		out[c] = (double)(word >> (high - 8 * c) & 255) / 255;
	out[3] = (double)(t == &depth[1] ? word & 255 : word >> 24) / 255;
}

static void sample(const struct xr_texture *t, double x, double y, int linear, double out[4])
{
	double near[4][4], fx, fy;
	int c, k;

	if (!linear)
	{
		texel(t, (long)floor(x), (long)floor(y), out);
		return;
	}
	x -= 0.5, y -= 0.5;
	fx = x - floor(x), fy = y - floor(y);
	for (k = 0; k < 4; k++)
		texel(t, (long)floor(x) + (k & 1), (long)floor(y) + (k >> 1), near[k]);
	for (c = 0; c < 4; c++)
		out[c] = (near[0][c] * (1 - fx) + near[1][c] * fx) * (1 - fy) + (near[2][c] * (1 - fx) + near[3][c] * fx) * fy;
}

/* (the pixels' coordinates are given half a pixel on: their middles') */
void xr_2d_rectangle(const struct xr_2d_state *state, float left, float top, float right, float bottom, float u0, float v0, float u1,
	float v1, unsigned long color)
{
	static const double white[3] = { 1, 1, 1 };
	unsigned long *words = (unsigned long *)target->memory;
	long x, y;
	int c, k;

	for (y = (long)top; y < (long)bottom; y++)
		for (x = (long)left; x < (long)right; x++)
		{
			const struct xr_texture *textures[4] = { state->texture, state->second, state->third, state->fourth };
			unsigned long *word = &words[y * target->width + x], result = 0;
			double maps[4][4], out[3];

			if (!state->stages)
			{
				*word = color;
				continue;
			}
			memset(maps, 0, sizeof(maps));
			for (k = 0; k < 4; k++)
			{
				const struct xr_texture *t = textures[k] ? textures[k] : state->texture;

				if (state->modes && k == 1)       /* the lookup by the first texel's green and blue */
				{
					const double u = maps[0][1] * t->width, v = maps[0][2] * t->height;

					sample(t, u, v, 0, maps[1]);
					continue;
				}
				sample(t, (u0 + (u1 - u0) * (x - left) / (right - left)) * t->width + state->places[k][0],
					(v0 + (v1 - v0) * (y - top) / (bottom - top)) * t->height + state->places[k][1],
					state->filter != XR_FILTER_POINT, maps[k]);
			}
			run(state->stages, (const double (*)[4])maps, white, out);
			for (c = 0; c < 3; c++)
			{
				const double was = (double)(*word >> (16 - 8 * c) & 255) / 255;
				const double shown = state->blend == XR_BLEND_ADDITIVE ? was + out[c] : state->blend == XR_BLEND_MULTIPLY ?
					was * out[c] : out[c];

				result |= (unsigned long)(clamp(shown, 0, 1) * 255 + 0.5) << (16 - 8 * c);
			}
			/* (these set-ups end with the alpha of R0) */
			*word = result | (unsigned long)(clamp(registers[12][3], 0, 1) * 255 + 0.5) << 24;
		}
}

#include "../xr_ao.h"

/* the distance along a pixel's ray; the eye 1.2 over the floor, looking level */
static double distance(double x, double y)
{
	const double across = (x - WIDTH / 2) / (WIDTH / 2) * 0.8, up = (HEIGHT / 2 - y) / (HEIGHT / 2) * 0.6;
	double z = up < 0 ? 1.2 / -up : 1e9;                                   /* the floor */

	if (z > 9 && up * 9 < 2)                                               /* the wall, 2 over the eye */
		z = 9;
	if (across * 4 > -0.5 && across * 4 < 0.5 && up * 4 < 0.4 && z > 4)    /* the box, 1.6 high */
		z = 4;
	return z;
}

/* the mean of what a square of the picture was multiplied by */
static double mean(long x, long y, long half)
{
	const unsigned long *words = (const unsigned long *)frame.memory;
	double sum = 0;
	long i, j;

	for (j = y - half; j <= y + half; j++)
		for (i = x - half; i <= x + half; i++)
			sum += (double)(words[j * WIDTH + i] >> 8 & 255) / 255;
	return sum / ((2 * half + 1) * (2 * half + 1));
}

static void expect(const char *what, double value, double low, double high)
{
	const int right = value >= low && value <= high;

	printf("  occlusion: %-34s %.3f (%.2f to %.2f)%s\n", what, value, low, high, right ? "" : " WRONG");
	failures += !right;
}

int main(int count, char **arguments)
{
	unsigned long x, y, *words;

	picture(&frame, WIDTH, HEIGHT);
	picture(&depth[0], WIDTH, HEIGHT);
	depth[1] = depth[0];
	target = &frame;
	view.right = WIDTH;
	view.bottom = HEIGHT;
	memset(frame.memory, 255, WIDTH * HEIGHT * 4);
	words = (unsigned long *)depth[0].memory;
	for (y = 0; y < HEIGHT; y++)
		for (x = 0; x < WIDTH; x++)
		{
			const double z = distance(x + 0.5, y + 0.5);
			float kept = z > 1e8 ? 0.0f : (float)(0.0078125 / z * 1.0e30);
			unsigned long bits;

			memcpy(&bits, &kept, 4);
			words[y * WIDTH + x] = bits << 1 & 0xFFFFFF00UL;
		}
	xr_ao_draw();
	if (count > 1)
	{
		FILE *file = fopen(arguments[1], "wb");

		fprintf(file, "P5 %d %d 255\n", WIDTH, HEIGHT);
		for (x = 0; x < WIDTH * HEIGHT; x++)
			fputc((int)(((unsigned long *)frame.memory)[x] >> 8 & 255), file);
		fclose(file);
	}
	expect("the open floor", mean(80, 400, 12), 0.97, 1);
	expect("the wall", mean(100, 200, 12), 0.97, 1);
	expect("the sky", mean(320, 30, 12), 0.999, 1);
	expect("the box's face", mean(320, 250, 12), 0.97, 1);
	expect("the corner of wall and floor", mean(100, 293, 2), 0.5, 0.93);
	expect("the floor at the box's foot", mean(320, 364, 2), 0.5, 0.93);
	expect("the wall behind the box's edge", mean(210, 200, 4), 0.95, 1);
	printf("%d of the ambient occlusion's places wrong\n", failures);
	return failures != 0;
}
