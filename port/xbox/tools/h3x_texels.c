/* h3x_texels.c: textures made smaller as Sunder's cooker makes them ("Bicubic Sharper", Engine/Resource/TextureEncode.cpp):
every level straight from the retail texture's largest one, by a Catmull-Rom filter in linear light, then an unsharp mask
(against a 3x3 box), alpha resampled but not sharpened; DXT blocks by stb_dxt's better mode. h3x_sharper.py calls it.

    cc -O2 -shared -fPIC -I stb -o h3x_texels.so h3x_texels.c
Built without SIMD and without fused arithmetic, so that every computer writes the same bytes. */
#define STBIR_NO_SIMD
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "stb_image_resize2.h"
#define STB_DXT_IMPLEMENTATION
#include "stb_dxt.h"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif
#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

typedef unsigned char u8;

static void color_block(const u8 *b, int four, u8 out[16][4], int *holes)
{
	const int c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
	const unsigned codes = b[4] | b[5] << 8 | b[6] << 16 | (unsigned)b[7] << 24;
	int palette[4][4], i, c;

	for (i = 0; i < 2; i++)
	{
		const int v = i ? c1 : c0, r = v >> 11, g = v >> 5 & 63, bl = v & 31;

		palette[i][0] = r << 3 | r >> 2;
		palette[i][1] = g << 2 | g >> 4;
		palette[i][2] = bl << 3 | bl >> 2;
	}
	four = four || c0 > c1;
	for (c = 0; c < 3; c++)
	{
		palette[2][c] = four ? (2 * palette[0][c] + palette[1][c] + 1) / 3 : (palette[0][c] + palette[1][c]) / 2;
		palette[3][c] = four ? (palette[0][c] + 2 * palette[1][c] + 1) / 3 : 0;
	}
	for (i = 0; i < 16; i++)
	{
		const int code = codes >> (2 * i) & 3;

		for (c = 0; c < 3; c++)
			out[i][c] = (u8)palette[code][c];
		out[i][3] = 255;
		if (!four && code == 3)
			*holes = 1;
	}
}

static void alpha_block(const u8 *b, u8 out[16][4])
{
	unsigned long long codes = 0;
	int palette[8], i;

	palette[0] = b[0];
	palette[1] = b[1];
	for (i = 2; i < 8; i++)
		palette[i] = b[0] > b[1] ? ((8 - i) * b[0] + (i - 1) * b[1] + 3) / 7 : i < 6 ? ((6 - i) * b[0] + (i - 1) * b[1] + 2) / 5 :
			i == 6 ? 0 : 255;
	for (i = 0; i < 6; i++)
		codes |= (unsigned long long)b[2 + i] << (8 * i);
	for (i = 0; i < 16; i++)
		out[i][3] = (u8)palette[codes >> (3 * i) & 7];
}

/* DXT1 (18), DXT3 (19) or DXT5 (20) blocks in row order -> texels red, green, blue, alpha. 0: a DXT1 texture with
transparent texels, which is left as it is (stb_dxt writes none) */
EXPORT int h3t_decode(const u8 *blocks, int code, int width, int height, u8 *rgba)
{
	int x, y, i, holes = 0;

	for (y = 0; y < height; y += 4)
		for (x = 0; x < width; x += 4)
		{
			u8 texels[16][4];

			color_block(blocks + (code == 18 ? 0 : 8), code != 18, texels, &holes);
			if (code == 20)
				alpha_block(blocks, texels);
			else if (code == 19)
				for (i = 0; i < 16; i++)
					texels[i][3] = (u8)((blocks[i / 2] >> (4 * (i & 1)) & 15) * 17);
			blocks += code == 18 ? 8 : 16;
			for (i = 0; i < 16; i++)
				if (x + (i & 3) < width && y + i / 4 < height)
					memcpy(rgba + 4 * ((size_t)(y + i / 4) * width + x + (i & 3)), texels[i], 4);
		}
	return !holes;
}

/* which sides repeat (1: left and right, 2: top and bottom): a bitmap does not say how a material addresses it, but one
made to repeat differs across its edge as little as it does between two neighbouring lines */
EXPORT int h3t_repeats(const u8 *rgba, int width, int height)
{
	int axis, result = 0;

	for (axis = 0; axis < 2; axis++)
	{
		const int length = axis ? height : width, lines = axis ? width : height;
		const size_t step = axis ? (size_t)width * 4 : 4, across = axis ? 4 : (size_t)width * 4;
		long long edge = 0, inside = 0;
		int line, c;

		if (length < 8)
			continue;
		for (line = 0; line < lines; line++)
			for (c = 0; c < 4; c++)
			{
				const u8 *p = rgba + line * across + c;

				edge += 2 * abs(p[0] - p[(length - 1) * step]);
				inside += abs(p[0] - p[step]) + abs(p[(length - 1) * step] - p[(length - 2) * step]);
			}
		if (edge <= 2 * inside + 4LL * lines)
			result |= 1 << axis;
	}
	return result;
}

/* the Xbox 360's gamma is near 2 (half of 255 is a quarter of the light); the retail textures' own smaller levels were
averaged in that light where the format says gamma, and as stored where it does not */
static float to_light(u8 value, int gamma)
{
	const float v = value / 255.0f;

	return gamma ? v * v : v;
}

static u8 to_byte(float v, int gamma)
{
	v = !(v > 0.0f) ? 0.0f : v > 1.0f ? 1.0f : v;
	return (u8)((gamma ? sqrtf(v) : v) * 255.0f + 0.5f);
}

/* a level's mean light, red, green, blue, and the same of what is seen (each texel by its alpha) */
EXPORT void h3t_light(const u8 *rgba, int width, int height, int gamma, float light[6])
{
	const size_t count = (size_t)width * height;
	double sum[6] = { 0 }, alpha = 0;
	size_t n;
	int c;

	for (n = 0; n < count; n++, rgba += 4)
	{
		for (c = 0; c < 3; c++)
		{
			const double v = to_light(rgba[c], gamma);

			sum[c] += v;
			sum[3 + c] += v * rgba[3];
		}
		alpha += rgba[3];
	}
	for (c = 0; c < 6; c++)
		light[c] = (float)(sum[c] / (c < 3 ? (double)count : alpha > 0 ? alpha : 1));
}

static int resample(const float *from, int width, int height, float *to, int to_width, int to_height, int weighted, int repeats)
{
	const stbir_filter filter = weighted ? STBIR_FILTER_TRIANGLE : STBIR_FILTER_CATMULLROM;
	STBIR_RESIZE resize;

	stbir_resize_init(&resize, from, width, height, 0, to, to_width, to_height, 0, weighted ? STBIR_RGBA : STBIR_RGBA_NO_AW,
		STBIR_TYPE_FLOAT);
	stbir_set_edgemodes(&resize, repeats & 1 ? STBIR_EDGE_WRAP : STBIR_EDGE_CLAMP, repeats & 2 ? STBIR_EDGE_WRAP : STBIR_EDGE_CLAMP);
	stbir_set_filters(&resize, filter, filter);
	return stbir_resize_extended(&resize);
}

/* one level: rgba at to_width x to_height in out. gamma: the colours are gamma-encoded; weighted: each texel's colour
counts by its alpha (by a filter that is nowhere negative: Catmull-Rom's sums of alphas near nothing gave stray colours
round a leaf's edge; the alpha itself is Catmull-Rom's); gain: the level's light times this; repeats: h3t_repeats. 1, or 0 (no memory) */
EXPORT int h3t_shrink(const u8 *rgba, int width, int height, int to_width, int to_height, float sharpness, int gamma,
	int weighted, float gain, int repeats, u8 *out)
{
	const size_t count = (size_t)to_width * to_height, full = (size_t)width * height;
	float *light = (float *)malloc((full + 2 * count) * 4 * sizeof(float)), *level = light + full * 4, *seen = level + count * 4;
	size_t n;
	int x, y, c, i, j;

	if (!light)
		return 0;
	for (n = 0; n < full * 4; n++)
		light[n] = to_light(rgba[n], gamma && (n & 3) != 3);
	if (!resample(light, width, height, level, to_width, to_height, 0, repeats) ||
		(weighted && !resample(light, width, height, seen, to_width, to_height, 1, repeats)))
	{
		free(light);
		return 0;
	}
	if (weighted)
		for (n = 0; n < count; n++)
			memcpy(level + 4 * n, seen + 4 * n, 3 * sizeof(float));
	for (y = 0; y < to_height; y++)
		for (x = 0; x < to_width; x++)
		{
			const float *at = level + 4 * ((size_t)y * to_width + x);
			u8 *to = out + 4 * ((size_t)y * to_width + x);

			for (c = 0; c < 3; c++)
			{
				float blur = 0.0f;

				for (j = -1; j <= 1; j++)
					for (i = -1; i <= 1; i++)
					{
						int px = x + i, py = y + j;

						px = repeats & 1 ? (px + to_width) % to_width : px < 0 ? 0 : px >= to_width ? to_width - 1 : px;
						py = repeats & 2 ? (py + to_height) % to_height : py < 0 ? 0 : py >= to_height ? to_height - 1 : py;
						blur += level[4 * ((size_t)py * to_width + px) + c];
					}
				to[c] = to_byte(gain * (at[c] + sharpness * (at[c] - blur / 9.0f)), gamma);
			}
			to[3] = to_byte(at[3], 0);
		}
	free(light);
	return 1;
}

/* texels -> DXT1 (18), DXT3 (19) or DXT5 (20) blocks in row order; a side under four texels repeats its last */
EXPORT void h3t_encode(const u8 *rgba, int code, int width, int height, u8 *blocks)
{
	int x, y, i;

	for (y = 0; y < height; y += 4)
		for (x = 0; x < width; x += 4)
		{
			u8 texels[64];

			for (i = 0; i < 16; i++)
			{
				const int px = x + (i & 3) < width ? x + (i & 3) : width - 1, py = y + i / 4 < height ? y + i / 4 : height - 1;

				memcpy(texels + 4 * i, rgba + 4 * ((size_t)py * width + px), 4);
			}
			if (code == 19)
			{
				for (i = 0; i < 8; i++)
					blocks[i] = (u8)((texels[8 * i + 3] + 8) / 17 | (texels[8 * i + 7] + 8) / 17 << 4);
				blocks += 8;
			}
			stb_compress_dxt_block(blocks, texels, code == 20, STB_DXT_HIGHQUAL);
			blocks += code == 20 ? 16 : 8;
		}
}

/* a JPEG or PNG file (h3x_pictures.py: the menus' map pictures) -> its size, and red, green, blue, alpha a texel in out
where room bytes hold them; 0: not a picture */
EXPORT int h3t_picture(const u8 *file, int bytes, u8 *out, int room, int *width, int *height)
{
	int channels;
	u8 *texels = stbi_load_from_memory(file, bytes, width, height, &channels, 4);

	if (!texels)
		return 0;
	if ((size_t)*width * *height * 4 <= (size_t)room)
		memcpy(out, texels, (size_t)*width * *height * 4);
	stbi_image_free(texels);
	return 1;
}
