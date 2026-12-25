/*
XR_WATER.C

A level's water on the NV2A (port/xbox/render/WATER.md has the design, its
sources and their licences).

Not Halo 3's water: that tessellates the surface on the GPU, moves it with
wave textures, and shades it from the frame and the depth buffer read back
as textures. This is the water of the Direct3D 8 years on the level's own
water triangles:

  full (HALO3_XBOX_WATER=2)   a normal map of moving waves over the surface,
      and through it, a pixel at a time, the reflection of a cube map of the
      sky (the NV2A's dot-product reflection: Direct3D 8's texm3x3vspec),
      mixed with the water's own colour by the angle of the reflection
      (Fresnel's term, kept in the cube map's alpha), blended over the bed
      by the water's depth at each vertex;
  cheap (HALO3_XBOX_WATER=1)  the water's colour mixed with the sky's by the
      viewing angle a vertex at a time, under one small ripple texture read
      twice at two scales and speeds; no texture shader, no cube map;
  off (0).

The textures are made here, not read from the map (the converter drops the
water's own: 16 layers of wave slopes, a 64x64x6 cube, three 512x1024
paintings). The waves are a sum of travelling sine waves whose lengths divide
the texture's side, each moving at the speed deep water gives a wave of its
length, added up again for every frame: 64x64 texels, about 22 KB with its
smaller levels. The sky is the two colours the renderer's own sky is drawn
with (xr_game.c) and a sun: 32x32x6, about 33 KB.

The level's water (render_water.cpp) is a list of triangles whose corners
name a vertex of the mesh (the position) and a "water vertex" (nine floats,
the second of them the water's depth there). The Xbox 360 fetched both by
number in its vertex shader; the NV2A fetches one vertex an index, so each
mesh's water vertices are gathered once into an array of positions and
colours (16 bytes each) in memory of this unit's own.
*/

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include "xr_internal.h"
#include "xr_game.h"

extern int xr_texture_cache_written;   /* xr_texture.c */

/* ---------- the vertex programs (programs/xr_water.vp, xr_water_cheap.vp) */

static const unsigned long program_full[] =
{
#include "programs/xr_water.inl"
};

static const unsigned long program_cheap[] =
{
#include "programs/xr_water_cheap.inl"
};

/* their constants: the first six are the mesh programs' (xr_internal.h) */
enum
{
	WATER_CONSTANT_FIRST = 76,
	WATER_CONSTANT_VIEW_PROJECTION = WATER_CONSTANT_FIRST,   /* four rows */
	WATER_CONSTANT_SCREEN_SCALE = 80,
	WATER_CONSTANT_SCREEN_OFFSET,
	WATER_CONSTANT_TEXCOORD,          /* 82 (full: the normal map's u; cheap: the first reading's scales and offsets) */
	WATER_CONSTANT_EYE,               /* 83 */
	WATER_CONSTANT_ROWS,              /* 84 to 86 (cheap: 84 the second reading, 85 Fresnel's numbers) */
	WATER_CONSTANT_UNIT_W = 87,
	WATER_CONSTANT_TEXCOORD_V,        /* 88 (full: the normal map's v) */
	WATER_CONSTANT_END
};

/* the retail runtime's offset from clip space to pixel centres (xr_mesh.c) */
#define PIXEL_CENTER 0.53125f

/* ---------- settings */

enum
{
	WATER_OFF,
	WATER_CHEAP,
	WATER_FULL
};

/* a console of 64 MB (port/xbox/src/nx_kernel.c, where the tree has it) */
extern int xbox_memory_small(void);

static double setting_number(const char *name, double fallback, double low, double high)
{
	const char *text = port_xbox_getenv(name);
	char *end;
	double value;

	if (!text || !*text)
		return fallback;
	value = strtod(text, &end);
	if (end == text)
		return fallback;
	return value < low ? low : value > high ? high : value;
}

static unsigned long setting_color(const char *name, unsigned long fallback)
{
	const char *text = port_xbox_getenv(name);
	char *end;
	unsigned long value;

	if (!text || !*text)
		return fallback;
	value = strtoul(text, &end, 16);
	return end != text ? (value & 0xFFFFFFUL) : fallback;
}

/* a mode chosen while the game runs (a settings page, a test): -1 none */
static long mode_chosen = -1;

void xr_game_water_set_mode(long mode)
{
	mode_chosen = mode < 0 ? -1 : mode > WATER_FULL ? WATER_FULL : mode;
}

long xr_game_water_mode(void)
{
	static long mode = -1;

	if (mode_chosen >= 0)
		return mode_chosen;
	if (mode < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_WATER");

		if (text && text[0] >= '0' && text[0] <= '2')
		{
			mode = text[0] - '0';
		}
		else
		{
			/* "auto": full where there is memory to spare, cheap on a console of 64 MB */
			int small = xbox_memory_small ? xbox_memory_small() : xbox_gpu_memory_top() <= 0x04000000UL;

			mode = small ? WATER_CHEAP : WATER_FULL;
		}
		xr_log("water: %s (HALO3_XBOX_WATER=%s)", mode == WATER_FULL ? "full: moving waves that mirror the sky" :
			mode == WATER_CHEAP ? "cheap: a tinted surface under one ripple texture" : "off", text && *text ? text : "auto");
	}
	return mode;
}

/* ---------- the waves

A height field that repeats every WAVE_SIDE texels: WAVE_COUNT sine waves,
each a whole number of cycles across the tile in x and in y, so the sum
repeats; each travels at the speed of a deep-water wave of its length (its
frequency goes with the square root of its cycles: short waves bob quickly
and travel slowly). What is stored is the surface's slope in x and in y, as
a normal map: red and green the normal's x and y (128 level; a slope of
WAVE_SLOPE_RANGE is 127 away from it), blue 255 (one). The normal is not of
length one: the NV2A's reflection divides by its length itself.

A wave's slope along x at a texel is weight * (kx / |k|) * sin(phase), with
the phase 2 pi (kx x + ky y) / WAVE_SIDE less its turn in time: looked up in
a table of 256 steps a cycle, the phase kept in 1/256ths of a step. */

#define WAVE_SIDE 64
#define WAVE_LEVELS 7             /* 64 down to 1 */
#define WAVE_COUNT 10
#define WAVE_TEXELS (WAVE_SIDE * WAVE_SIDE)
/* every level's texels, one level after another (64x64 + 32x32 + ... + 1) */
#define WAVE_ALL_TEXELS 5461
#define WAVE_SLOPE_RANGE 0.5f
/* the tile's side in world units when the material's scale is one, and how
long the longest wave (one cycle a tile) takes when its period is 0.8 s */
#define WAVE_TILE_WORLD 8.0f
#define WAVE_FLAT 0xFF8080FFUL
/* (added to a wave's slope along y in its table: more than any one wave's slope, in units of 127 a WAVE_SLOPE_RANGE) */
#define WAVE_BIAS 2048L

/* The waves: cycles across the tile along the texture's x, which the draw lays along the wind, and along its y; and
each wave's share of the slope. Four to ten cycles a tile (a tile is four world units in Valhalla: waves of one to
three metres), spread a good sixty degrees to either side of the wind so that the tile's repeat does not show as
rows of chevrons (tried on a PC model of this unit first). */
static const struct
{
	short cycles_x, cycles_y;
	float weight;
} wave_set[WAVE_COUNT] =
{
	{ 4, 0, 0.60f }, { 3, 3, 0.70f }, { 1, 5, 0.55f }, { 5, -2, 0.80f }, { 2, -5, 0.60f },
	{ 6, 3, 0.85f }, { 7, -1, 0.80f }, { 4, 6, 0.60f }, { 8, -5, 0.50f }, { 9, 3, 0.45f },
};

static struct
{
	int made;
	long step_x[WAVE_COUNT], step_y[WAVE_COUNT];   /* the phase's change a texel, in 1/256ths of a table step */
	float turns[WAVE_COUNT];                       /* cycles a second at speed one */
	/* a wave's slope over a cycle: along x in the upper sixteen bits, along y, plus WAVE_BIAS, in the lower (one
	addition a texel sums both: ten biased lower halves never carry into the upper) */
	long slopes[WAVE_COUNT][256];
	/* where each texel of a swizzled level comes from in a level's rows: every level's table, one after another */
	unsigned short order[WAVE_ALL_TEXELS];
	unsigned long rows[WAVE_ALL_TEXELS];           /* every level in rows, as last made */
} waves;

static unsigned long level_start(unsigned long level)
{
	unsigned long start = 0, side = WAVE_SIDE;

	while (level--)
	{
		start += side * side;
		side >>= 1;
	}
	return start;
}

/* a texel's place in a swizzled square level: x's bits in the even places, y's in the odd */
static unsigned long swizzle_index(unsigned long x, unsigned long y)
{
	unsigned long index = 0, bit;

	for (bit = 0; bit < 12; bit++)
		index |= ((x >> bit) & 1UL) << (2 * bit) | ((y >> bit) & 1UL) << (2 * bit + 1);
	return index;
}

static void waves_make(void)
{
	float along = 0.0f, across = 0.0f, scale;
	unsigned long level, side, x, y;
	int index, step;

	/* the sum's slope along each axis (root mean square: half of each wave's square): the steeper of the two put
	at 0.13, a breeze's, in units of 127 a WAVE_SLOPE_RANGE */
	for (index = 0; index < WAVE_COUNT; index++)
	{
		const float kx = (float)wave_set[index].cycles_x, ky = (float)wave_set[index].cycles_y;
		const float share = wave_set[index].weight * wave_set[index].weight * 0.5f / (kx * kx + ky * ky);

		along += share * kx * kx;
		across += share * ky * ky;
	}
	scale = 0.13f / WAVE_SLOPE_RANGE * 127.0f / xr_sqrtf((along > across ? along : across));
	for (index = 0; index < WAVE_COUNT; index++)
	{
		const long kx = wave_set[index].cycles_x, ky = wave_set[index].cycles_y;
		const float length = xr_sqrtf((kx * kx + ky * ky));

		waves.step_x[index] = kx * (256L * 256L / WAVE_SIDE);
		waves.step_y[index] = ky * (256L * 256L / WAVE_SIDE);
		waves.turns[index] = xr_sqrtf(length);
		for (step = 0; step < 256; step++)
		{
			const float wave = (float)sin((double)step * (6.2831853 / 256.0)) * wave_set[index].weight * scale / length;

			waves.slopes[index][step] = (long)floor((double)(wave * (float)kx) + 0.5) * 65536L +
				(long)floor((double)(wave * (float)ky) + 0.5) + WAVE_BIAS;
		}
	}
	for (level = 0, side = WAVE_SIDE; level < WAVE_LEVELS; level++, side >>= 1)
	{
		unsigned short *order = waves.order + level_start(level);

		for (y = 0; y < side; y++)
		{
			for (x = 0; x < side; x++)
				order[swizzle_index(x, y)] = (unsigned short)(y * side + x);
		}
	}
	for (x = 0; x < WAVE_ALL_TEXELS; x++)
		waves.rows[x] = WAVE_FLAT;
	waves.made = 1;
}

/* every level's rows for a moment in time (seconds times the waves' speed) */
static void waves_rows(float time)
{
	unsigned long phase[WAVE_COUNT];
	unsigned long level, side, x, y;
	int index;

	for (index = 0; index < WAVE_COUNT; index++)
	{
		const float turn = time * waves.turns[index];

		phase[index] = (unsigned long)((turn - (float)floor((double)turn)) * 65536.0f);
	}
	for (y = 0; y < WAVE_SIDE; y++)
	{
		long sums[WAVE_SIDE];
		unsigned long *row = waves.rows + y * WAVE_SIDE;

		memset(sums, 0, sizeof(sums));
		for (index = 0; index < WAVE_COUNT; index++)
		{
			const long *slopes = waves.slopes[index];
			const unsigned long step = (unsigned long)waves.step_x[index];
			unsigned long at = (unsigned long)((long)y * waves.step_y[index]) - phase[index];

			for (x = 0; x < WAVE_SIDE; x++)
			{
				sums[x] += slopes[(at >> 8) & 255UL];
				at += step;
			}
		}
		for (x = 0; x < WAVE_SIDE; x++)
		{
			/* (the normal leans against the slope) */
			long red = 128 - (sums[x] >> 16), green = 128 - ((sums[x] & 0xFFFFL) - WAVE_COUNT * WAVE_BIAS);

			red = red < 1 ? 1 : red > 255 ? 255 : red;
			green = green < 1 ? 1 : green > 255 ? 255 : green;
			row[x] = 0xFF0000FFUL | ((unsigned long)red << 16) | ((unsigned long)green << 8);
		}
	}
	/* each smaller level the average of four texels of the one above: the short waves fade out with distance */
	for (level = 1, side = WAVE_SIDE / 2; level < WAVE_LEVELS; level++, side >>= 1)
	{
		const unsigned long *above = waves.rows + level_start(level - 1);
		unsigned long *row = waves.rows + level_start(level);

		for (y = 0; y < side; y++)
		{
			const unsigned long *upper = above + 2 * y * (2 * side), *lower = upper + 2 * side;

			for (x = 0; x < side; x++)
			{
				const unsigned long a = upper[2 * x], b = upper[2 * x + 1], c = lower[2 * x], d = lower[2 * x + 1];
				const unsigned long red = (((a >> 16) & 255UL) + ((b >> 16) & 255UL) + ((c >> 16) & 255UL) + ((d >> 16) & 255UL) + 2UL) >> 2;
				const unsigned long green = (((a >> 8) & 255UL) + ((b >> 8) & 255UL) + ((c >> 8) & 255UL) + ((d >> 8) & 255UL) + 2UL) >> 2;

				*row++ = 0xFF0000FFUL | (red << 16) | (green << 8);
			}
		}
	}
}

/* ---------- the textures */

#define SKY_SIDE 32
#define SKY_LEVELS 6
#define RIPPLE_LEVELS 7

static struct
{
	int tried[3], ready[3];            /* by mode */
	struct xr_texture *normal;         /* full: the waves' normal map, rewritten every frame */
	unsigned long *normal_level[WAVE_LEVELS];
	struct xr_texture *sky;            /* full: the sky's cube map, the mirror's share in its alpha */
	float sky_fresnel;                 /* the share straight down the cube was made for */
	struct xr_texture *ripple;         /* cheap: the waves' brightness */
	unsigned long sky_color;           /* cheap: the sky's colour at the horizon */
	int stream;                        /* texels go to memory past the processor's caches */
	unsigned long bytes;               /* of the texture cache, in all */
} textures;

/* the sky the water mirrors: the renderer's own two colours (xr_game.c), and the sun */
static struct
{
	int read;
	float zenith[3], horizon[3], sun[3], sun_color[3];
	int sun_fixed;       /* the settings say where the sun stands: the level's own is not taken */
	int changed;         /* the cube map is of another sun */
	unsigned long read_changes;   /* the map the colours were read for (xr_game_sky_changes) */
} sky;

static void sky_read(void)
{
	unsigned long zenith_word, horizon_word;
	const unsigned long sun_word = setting_color("HALO3_XBOX_WATER_SUN_COLOR", 0xFFF4D8UL);
	/* where the sun stands: degrees round from the world's x axis, and above the horizon. Without the settings
	it is the level's own sun, when the game's atmosphere gives one (xr_game_water's sun). */
	const char *fixed = port_xbox_getenv("HALO3_XBOX_WATER_SUN_HEADING");
	const double heading = setting_number("HALO3_XBOX_WATER_SUN_HEADING", 135.0, -360.0, 360.0) * 0.01745329;
	const double height = setting_number("HALO3_XBOX_WATER_SUN_HEIGHT", 38.0, 0.0, 90.0) * 0.01745329;
	int channel;

	/* (build 87) the gradient's own colours: the settings, else the level's dome (xr_game.c) */
	xr_game_sky_colors(&zenith_word, &horizon_word);
	sky.read_changes = xr_game_sky_changes();
	for (channel = 0; channel < 3; channel++)
	{
		sky.zenith[channel] = (float)((zenith_word >> (16 - 8 * channel)) & 255UL) / 255.0f;
		sky.horizon[channel] = (float)((horizon_word >> (16 - 8 * channel)) & 255UL) / 255.0f;
		sky.sun_color[channel] = (float)((sun_word >> (16 - 8 * channel)) & 255UL) / 255.0f;
	}
	sky.sun[0] = (float)(cos(heading) * cos(height));
	sky.sun[1] = (float)(sin(heading) * cos(height));
	sky.sun[2] = (float)sin(height);
	sky.sun_fixed = fixed && *fixed;
	sky.read = 1;
}

/* whether the hook should ask the game's atmosphere for the level's sun (HALO3_XBOX_WATER_LEVEL_SUN=0: no, the
settings' or the built-in sun; a sun heading in the settings also means no) */
static int level_sun = -1;

void xr_game_water_set_level_sun(long wanted)
{
	level_sun = wanted != 0;
}

long xr_game_water_wants_sun(void)
{
	if (!sky.read)
		sky_read();
	if (level_sun < 0)
		level_sun = setting_number("HALO3_XBOX_WATER_LEVEL_SUN", 1.0, 0.0, 1.0) != 0.0;
	return level_sun && !sky.sun_fixed;
}

/* the level's own sun: the direction to it (any length; one that points down is turned up) */
static void sky_sun(const float direction[3])
{
	float sun[3], length;

	if (!sky.read)
		sky_read();
	if (sky.sun_fixed)
		return;
	length = xr_sqrtf((direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]));
	if (length < 0.001f)
		return;
	sun[0] = direction[0] / length;
	sun[1] = direction[1] / length;
	sun[2] = direction[2] / length;
	if (sun[2] < 0.0f)
	{
		sun[0] = -sun[0];
		sun[1] = -sun[1];
		sun[2] = -sun[2];
	}
	/* (a sun at the horizon would glare across all the water: no lower than a few degrees) */
	if (sun[2] < 0.08f)
		sun[2] = 0.08f;
	if ((sun[0] - sky.sun[0]) * (sun[0] - sky.sun[0]) + (sun[1] - sky.sun[1]) * (sun[1] - sky.sun[1]) +
		(sun[2] - sky.sun[2]) * (sun[2] - sky.sun[2]) > 0.0004f)
	{
		memcpy(sky.sun, sun, sizeof(sky.sun));
		sky.changed = 1;
		xr_log("water: the level's sun stands at (%ld, %ld, %ld) thousandths", (long)(sun[0] * 1000.0f), (long)(sun[1] * 1000.0f),
			(long)(sun[2] * 1000.0f));
	}
}

/* the sky a direction sees: red, green, blue 0 to 1 */
static void sky_at(const float direction[3], float color[3], float *sun_share)
{
	const float *zenith = sky.zenith, *horizon = sky.horizon, *sun = sky.sun, *sun_color = sky.sun_color;
	const float up = direction[2];
	float share, toward, glow, disc;
	int channel;

	if (!sky.read)
		sky_read();
	/* the gradient the renderer's sky is drawn with: the horizon's colour up to the zenith's; below the horizon
	(a wave tilted away from the eye mirrors the far water, not the sky, and far water is the colour of the
	horizon) the horizon's colour */
	if (up >= 0.0f)
	{
		share = xr_sqrtf(up);
		for (channel = 0; channel < 3; channel++)
			color[channel] = horizon[channel] + (zenith[channel] - horizon[channel]) * share;
	}
	else
	{
		/* (darker here, the horizon's line shows on every such wave as a bright ring: tried on a PC model) */
		for (channel = 0; channel < 3; channel++)
			color[channel] = horizon[channel];
	}
	toward = direction[0] * sun[0] + direction[1] * sun[1] + direction[2] * sun[2];
	toward = toward < 0.0f ? 0.0f : toward;
	/* a wide glow round the sun and the sun itself */
	glow = (float)pow((double)toward, 24.0) * 0.30f;
	disc = (float)pow((double)toward, 420.0);
	for (channel = 0; channel < 3; channel++)
	{
		const float value = color[channel] + sun_color[channel] * (glow + disc * 1.5f);

		color[channel] = value > 1.0f ? 1.0f : value;
	}
	*sun_share = disc > 1.0f ? 1.0f : disc;
}

/* The direction of a cube map's texel: Direct3D's faces (+x, -x, +y, -y, +z, -z), s to the right and t down, each
-1 to 1 across the face. */
static void cube_direction(unsigned long face, float s, float t, float direction[3])
{
	float x, y, z, length;

	switch (face)
	{
	case 0: x = 1.0f; y = -t; z = -s; break;
	case 1: x = -1.0f; y = -t; z = s; break;
	case 2: x = s; y = 1.0f; z = t; break;
	case 3: x = s; y = -1.0f; z = -t; break;
	case 4: x = s; y = -t; z = 1.0f; break;
	default: x = -s; y = -t; z = -1.0f; break;
	}
	length = 1.0f / xr_sqrtf((x * x + y * y + z * z));
	direction[0] = x * length;
	direction[1] = y * length;
	direction[2] = z * length;
}

/* The sky as the water mirrors it. Alpha is the mirror's share of the pixel for a reflection in that direction:
Fresnel's term for flat water, straight_down + (1 - straight_down) * (1 - cos)^3, where the cosine of the angle the
water is seen at is the reflected ray's height; all of it for the sun, so that it glints at any angle. */
static void sky_fill(struct xr_texture *texture, float straight_down)
{
	static unsigned long texels[SKY_SIDE * SKY_SIDE];
	unsigned long face, level, side, x, y;

	for (face = 0; face < 6; face++)
	{
		for (y = 0; y < SKY_SIDE; y++)
		{
			for (x = 0; x < SKY_SIDE; x++)
			{
				float direction[3], color[3], sun_share, up, away, share;

				cube_direction(face, ((float)x + 0.5f) * (2.0f / SKY_SIDE) - 1.0f, ((float)y + 0.5f) * (2.0f / SKY_SIDE) - 1.0f,
					direction);
				sky_at(direction, color, &sun_share);
				/* (below the horizon: all mirror, as at it) */
				up = direction[2] < 0.0f ? 0.0f : direction[2];
				away = 1.0f - up;
				share = straight_down + (1.0f - straight_down) * away * away * away;
				share = share > sun_share ? share : sun_share;
				share = share > 1.0f ? 1.0f : share;
				texels[y * SKY_SIDE + x] = ((unsigned long)(share * 255.0f + 0.5f) << 24) |
					((unsigned long)(color[0] * 255.0f + 0.5f) << 16) | ((unsigned long)(color[1] * 255.0f + 0.5f) << 8) |
					(unsigned long)(color[2] * 255.0f + 0.5f);
			}
		}
		for (level = 0, side = SKY_SIDE; level < SKY_LEVELS; level++, side >>= 1)
		{
			unsigned long *destination = (unsigned long *)xr_texture_cube_level(texture, face, level);

			if (!destination)
				break;
			for (y = 0; y < side; y++)
			{
				for (x = 0; x < side; x++)
					destination[swizzle_index(x, y)] = texels[y * side + x];
			}
			/* the next level, in place: the average of each four */
			for (y = 0; y < side / 2; y++)
			{
				for (x = 0; x < side / 2; x++)
				{
					const unsigned long a = texels[2 * y * side + 2 * x], b = texels[2 * y * side + 2 * x + 1];
					const unsigned long c = texels[(2 * y + 1) * side + 2 * x], d = texels[(2 * y + 1) * side + 2 * x + 1];
					unsigned long value = 0;
					int shift;

					for (shift = 0; shift < 32; shift += 8)
						value |= ((((a >> shift) & 255UL) + ((b >> shift) & 255UL) + ((c >> shift) & 255UL) +
							((d >> shift) & 255UL) + 2UL) >> 2) << shift;
					texels[y * (side / 2) + x] = value;
				}
			}
		}
	}
	xr_texture_cache_written = 1;
	textures.sky_fresnel = straight_down;
	sky.changed = 0;
}

static int textures_make(int mode, float straight_down)
{
	unsigned long level, side;

	/* (each mode's textures at its first use: both only if the mode is changed while the game runs) */
	if (textures.tried[mode])
		return textures.ready[mode];
	textures.tried[mode] = 1;
	if (!waves.made)
		waves_make();
	if (mode == WATER_FULL)
	{
		unsigned long *address;

		textures.normal = xr_texture_create(WAVE_SIDE, WAVE_SIDE, WAVE_LEVELS, XR_FORMAT_X8R8G8B8);
		textures.sky = xr_texture_create_cube(SKY_SIDE, SKY_LEVELS, XR_FORMAT_A8R8G8B8);
		if (!textures.normal || !textures.sky)
		{
			xr_log("water: the texture cache has no room for the waves and the sky (about 55 KB): no water is drawn");
			return 0;
		}
		/* flat until the first frame's waves; each level's place is kept for the rewrites */
		address = (unsigned long *)xr_texture_level(textures.normal, 0, NULL);
		for (level = 0, side = WAVE_SIDE; level < WAVE_LEVELS; level++, side >>= 1)
		{
			textures.normal_level[level] = address;
			xr_texture_write(textures.normal, level, waves.rows + level_start(level), side * 4);
			address += side * side;
		}
		sky_fill(textures.sky, straight_down);
		textures.bytes = textures.normal->bytes + textures.sky->bytes;
		/* Rewritten texels go to memory past the processor's caches (non-temporal stores), so the GPU, which reads
		memory, sees them without the caches being written back every frame. 0: ordinary stores and a write-back. */
		textures.stream = setting_number("HALO3_XBOX_WATER_STREAM", 1.0, 0.0, 1.0) != 0.0;
		/* (such a store faults off a 16-byte boundary: the texture cache's levels lie on them, but if one ever
		does not, ordinary stores it is) */
		for (level = 0; level < WAVE_LEVELS; level++)
		{
			if ((unsigned long)textures.normal_level[level] & 15UL)
				textures.stream = 0;
		}
	}
	else
	{
		static unsigned char grey[WAVE_TEXELS];
		unsigned long x;

		/* the waves at one moment, as light and dark: lit from one side, 128 where the water is level, a fifth
		lighter or darker at their steepest (two readings are added: more, and the surface looks woven) */
		textures.ripple = xr_texture_create(WAVE_SIDE, WAVE_SIDE, RIPPLE_LEVELS, XR_FORMAT_L8);
		if (!textures.ripple)
		{
			xr_log("water: the texture cache has no room for the ripples (6 KB): no water is drawn");
			return 0;
		}
		waves_rows(0.0f);
		for (level = 0, side = WAVE_SIDE; level < RIPPLE_LEVELS; level++, side >>= 1)
		{
			const unsigned long *rows = waves.rows + level_start(level);

			for (x = 0; x < side * side; x++)
			{
				long value = 128 + (((long)((rows[x] >> 16) & 255UL) - 128) * 3 + ((long)((rows[x] >> 8) & 255UL) - 128) * 2) / 5;

				grey[x] = (unsigned char)(value < 0 ? 0 : value > 255 ? 255 : value);
			}
			xr_texture_write(textures.ripple, level, grey, side);
		}
		/* the sky's colour a third of the way up from the horizon: what the full water's waves mirror on the whole */
		{
			unsigned long horizon, zenith;
			int shift;

			xr_game_sky_colors(&zenith, &horizon);

			textures.sky_color = 0;
			for (shift = 0; shift < 24; shift += 8)
				textures.sky_color |= ((((horizon >> shift) & 255UL) * 5UL + ((zenith >> shift) & 255UL) * 3UL) / 8UL) << shift;
		}
		textures.bytes = textures.ripple->bytes;
	}
	textures.ready[mode] = 1;
	xr_log("water: the %s water's textures take %lu KB of the texture cache", mode == WATER_FULL ? "full" : "cheap",
		(textures.bytes + 1023) / 1024);
	return 1;
}

/* sixteen bytes to memory, past the caches (movntps: the Pentium III has it). The destination must lie on a 16-byte
boundary (the callers see to it); the source may lie anywhere. */
static inline void stream_16(void *destination, const void *source)
{
	__asm__ __volatile__("movups (%1), %%xmm0\n\tmovntps %%xmm0, (%0)" : : "r"(destination), "r"(source) : "xmm0", "memory");
}

/* this frame's waves into the normal map. The GPU may be drawing the frame before with it: a frame that reads some
texels of one moment and some of the next shows nothing (the waves move a fraction of a texel a frame), so nothing
waits for it. */
static void normal_update(float time)
{
	unsigned long level, side;

	waves_rows(time);
	for (level = 0, side = WAVE_SIDE; level < WAVE_LEVELS; level++, side >>= 1)
	{
		const unsigned long *rows = waves.rows + level_start(level);
		const unsigned short *order = waves.order + level_start(level);
		unsigned long *destination = textures.normal_level[level];
		const unsigned long count = side * side;
		unsigned long index;

		if (textures.stream && count >= 4)
		{
			for (index = 0; index < count; index += 4)
			{
				unsigned long four[4];

				four[0] = rows[order[index]];
				four[1] = rows[order[index + 1]];
				four[2] = rows[order[index + 2]];
				four[3] = rows[order[index + 3]];
				stream_16(destination + index, four);
			}
		}
		else if (!textures.stream)
		{
			for (index = 0; index < count; index++)
				destination[index] = rows[order[index]];
		}
		/* (streamed: the last level, one texel, stays level, as it was made) */
	}
	if (textures.stream)
		__asm__ __volatile__("sfence" ::: "memory");
	else
		xr_texture_cache_written = 1;
}

/* ---------- the meshes' water vertices

One array a mesh: a position (three floats) and a colour (blue, green, red, alpha bytes: white, and how much of the
water's own colour covers the bed there) for each of the mesh's water vertices, and the triangles' indices into it.
In contiguous memory of this unit's own, which the GPU reads; made at a mesh's first draw and again when the game's
data under it changes. */

#define ARENA_BYTES (64UL * 1024UL)
#define ARENA_COUNT 4
#define WATER_MESHES 64

struct water_vertex
{
	float x, y, z;
	unsigned long color;
};

struct water_mesh
{
	const void *triangles, *water_vertices;
	unsigned long triangle_count, water_vertex_count;
	unsigned long check;                  /* of the game's data it was made from */
	float murkiness, bank_depth;          /* of the material it was made for */
	struct water_vertex *vertices;
	unsigned long vertices_physical;
	unsigned short *indices;              /* three a triangle */
	unsigned long used_frame;
};

static struct
{
	unsigned char *arena[ARENA_COUNT];
	unsigned long arena_physical[ARENA_COUNT], arena_used[ARENA_COUNT];
	struct water_mesh meshes[WATER_MESHES];
	unsigned long mesh_count;
	int refused_logged;
	/* this frame, and since the last line in the log */
	unsigned long frame;
	unsigned long parts, triangles, frames, wave_microseconds, built;
	float time;
	float wave_seconds;       /* the game's clock when the waves were last made */
	int wave_made;
} water;

static void *arena_take(unsigned long bytes, unsigned long *physical)
{
	unsigned long index;

	bytes = (bytes + 15UL) & ~15UL;
	if (bytes > ARENA_BYTES)
		return NULL;
	for (index = 0; index < ARENA_COUNT; index++)
	{
		if (!water.arena[index])
		{
			/* MAP CHANGE ROOM: after a refusal, 256 tries go by before the kernel is asked again */
			static unsigned long refused_wait;

			if (refused_wait)
			{
				refused_wait--;
				return NULL;
			}
			water.arena[index] = nx_physical_alloc(ARENA_BYTES, 0xffffffffUL, 4096, PAGE_READWRITE);
			if (!water.arena[index])
			{
				refused_wait = 256;
				return NULL;
			}
			water.arena_physical[index] = xr_physical_run(water.arena[index], ARENA_BYTES);
			water.arena_used[index] = 0;
			if (!water.arena_physical[index])
			{
				/* (memory the GPU's window does not reach: nothing can be drawn from it) */
				nx_physical_free(water.arena[index]);
				water.arena[index] = NULL;
				return NULL;
			}
		}
		if (water.arena_used[index] + bytes <= ARENA_BYTES)
		{
			void *memory = water.arena[index] + water.arena_used[index];

			if (physical)
				*physical = water.arena_physical[index] + water.arena_used[index];
			water.arena_used[index] += bytes;
			return memory;
		}
	}
	return NULL;
}

/* every mesh forgotten: when the arrays of a level no longer drawn fill the room (the GPU has long passed them) */
static void arena_reset(void)
{
	unsigned long index;

	for (index = 0; index < ARENA_COUNT; index++)
		water.arena_used[index] = 0;
	water.mesh_count = 0;
}

static unsigned long data_check(const struct xr_game_water *source)
{
	const unsigned long *first = (const unsigned long *)source->triangles;
	const unsigned long *last = first + (unsigned long)source->triangle_count * 3UL - 3UL;
	const unsigned long *depth = (const unsigned long *)source->water_vertices;
	const unsigned long *end = depth + (unsigned long)source->water_vertex_count * 9UL - 9UL;

	return first[0] ^ (first[1] << 3) ^ (first[2] << 7) ^ (last[0] << 11) ^ (last[1] << 13) ^ (last[2] << 17) ^
		depth[1] ^ (depth[3] << 5) ^ (end[1] << 9) ^ (end[4] << 15) ^ (unsigned long)source->vertex_count;
}

static int mesh_fill(struct water_mesh *mesh, const struct xr_game_water *source)
{
	const unsigned short *triangles = (const unsigned short *)source->triangles;
	const float *depths = (const float *)source->water_vertices;
	const unsigned char *positions = (const unsigned char *)source->vertices;
	const unsigned long corners = mesh->triangle_count * 3UL;
	unsigned long index;

	for (index = 0; index < mesh->water_vertex_count; index++)
	{
		/* (a water vertex no triangle names: nowhere, and never drawn) */
		mesh->vertices[index].x = mesh->vertices[index].y = mesh->vertices[index].z = 0.0f;
		mesh->vertices[index].color = 0x00FFFFFFUL;
	}
	for (index = 0; index < corners; index++)
	{
		const unsigned long vertex = triangles[2 * index], water_vertex = triangles[2 * index + 1];
		const float *position;
		float depth, cover, bank;
		struct water_vertex *out;

		if (vertex >= (unsigned long)source->vertex_count || water_vertex >= mesh->water_vertex_count)
			return 0;
		position = (const float *)(positions + vertex * (unsigned long)source->vertex_stride);
		out = &mesh->vertices[water_vertex];
		out->x = position[0];
		out->y = position[1];
		out->z = position[2];
		/* How much of the water's colour covers the bed: none at the bank, rising over the first bank_depth of
		depth (the material's "bank alpha"), and with the depth as light dies in murky water (Halo 3 worked both
		out a pixel at a time from the depth buffer; here the map's own depth at the vertex stands in). */
		depth = depths[water_vertex * 9UL + 1UL];
		depth = depth > 0.0f ? depth : 0.0f;
		bank = mesh->bank_depth > 0.0f ? depth / mesh->bank_depth : 1.0f;
		bank = bank > 1.0f ? 1.0f : bank;
		cover = bank * (1.0f - (float)exp(-(double)(mesh->murkiness * depth)));
		cover = cover < 0.0f ? 0.0f : cover > 1.0f ? 1.0f : cover;
		out->color = ((unsigned long)(cover * 255.0f + 0.5f) << 24) | 0x00FFFFFFUL;
		mesh->indices[index] = (unsigned short)water_vertex;
	}
	mesh->check = data_check(source);
	/* in memory before the GPU reads them (the next texture bind writes the caches back), and whatever it fetched
	from these addresses before is forgotten */
	xr_texture_cache_written = 1;
	xr_state_forget_fetched_vertices();
	water.built++;
	return 1;
}

static struct water_mesh *mesh_for(const struct xr_game_water *source)
{
	struct water_mesh *mesh = NULL;
	unsigned long index, check;
	int attempt;

	for (index = 0; index < water.mesh_count; index++)
	{
		if (water.meshes[index].triangles == source->triangles && water.meshes[index].water_vertices == source->water_vertices &&
			water.meshes[index].triangle_count == (unsigned long)source->triangle_count &&
			water.meshes[index].water_vertex_count == (unsigned long)source->water_vertex_count &&
			/* (a mesh of two waters, The Covenant's pond and pool, has an array for each) */
			water.meshes[index].murkiness == source->murkiness && water.meshes[index].bank_depth == source->bank_depth)
		{
			mesh = &water.meshes[index];
			break;
		}
	}
	check = data_check(source);
	if (mesh)
	{
		return mesh->check == check || mesh_fill(mesh, source) ? mesh : NULL;
	}
	for (attempt = 0; attempt < 2; attempt++)
	{
		if (water.mesh_count < WATER_MESHES)
		{
			unsigned long physical = 0;
			struct water_vertex *vertices = arena_take((unsigned long)source->water_vertex_count * sizeof(struct water_vertex),
				&physical);
			unsigned short *indices = vertices ? arena_take((unsigned long)source->triangle_count * 3UL * sizeof(unsigned short),
				NULL) : NULL;

			if (vertices && indices)
			{
				mesh = &water.meshes[water.mesh_count];
				memset(mesh, 0, sizeof(*mesh));
				mesh->triangles = source->triangles;
				mesh->water_vertices = source->water_vertices;
				mesh->triangle_count = (unsigned long)source->triangle_count;
				mesh->water_vertex_count = (unsigned long)source->water_vertex_count;
				mesh->murkiness = source->murkiness;
				mesh->bank_depth = source->bank_depth;
				mesh->vertices = vertices;
				mesh->vertices_physical = physical;
				mesh->indices = indices;
				if (!mesh_fill(mesh, source))
					return NULL;
				water.mesh_count++;
				return mesh;
			}
		}
		/* no room: if nothing here was drawn in this frame or the last, it is all another level's */
		for (index = 0; index < water.mesh_count; index++)
		{
			if (water.meshes[index].used_frame + 2 > xr_frame_count())
				break;
		}
		if (index < water.mesh_count || !water.mesh_count)
			break;
		arena_reset();
	}
	if (!water.refused_logged)
	{
		water.refused_logged = 1;
		xr_log("water: no room for a mesh's %ld water vertices and %ld triangles: it is not drawn (others like it are not reported)",
			source->water_vertex_count, source->triangle_count);
	}
	return NULL;
}

/* ---------- the draw */

/* the register combiners (xr_core.c has how an input byte is made): sources 1 and 2 are the two constant colours, 4
the vertex colour, 8 and 9 the first two textures, 0xB the fourth, 0xC R0; 0x10 its alpha (in an alpha word: without
it, its blue), 0x20 one minus it. Output words: 0xC00 puts A*B + C*D into R0, 0xC0 A*B. */
static const unsigned long combiners_full[1][4] =
{
	/* colour: the water's (constant 0) * (1 - mirror) + the sky * mirror, the mirror's share the cube map's alpha;
	alpha: the vertex's cover * (1 - mirror) + mirror */
	{ 0x013B0B1BUL, 0x143B301BUL, 0x00000C00UL, 0x00000C00UL },
};
static const unsigned long combiners_cheap[2][4] =
{
	/* colour: the water's (constant 0) * (1 - mirror) + the sky's (constant 1) * mirror, the mirror's share the
	vertex colour's alpha; alpha: the cover (the vertex colour's blue) * (1 - mirror) + mirror */
	{ 0x01340214UL, 0x04343014UL, 0x00000C00UL, 0x00000C00UL },
	/* that times the sum of the two ripple readings (each about a half); the alpha as it is */
	{ 0x0C080C09UL, 0x1C300000UL, 0x00000C00UL, 0x000000C0UL },
};
enum
{
	COMBINERS_WATER_FULL = 1,
	COMBINERS_WATER_CHEAP = 2
};

static void set4(float *out, float x, float y, float z, float w)
{
	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

static void push_triangles(const unsigned short *indices, unsigned long count)
{
	unsigned long *p;

	xr_push_primitive_room(count / 2 + count / 4094 + 8);
	xr_push_end(xr_push1(xr_push_begin(2), NV097_SET_BEGIN_END, XR_TRIANGLES));
	while (count >= 2)
	{
		/* two indices a word; a method header counts up to 2047 words */
		unsigned long batch = count / 2 > 2047 ? 2047 : count / 2;

		p = xr_push_begin(batch + 1);
		p[0] = XR_METHOD_SAME(batch, NV097_ARRAY_ELEMENT16);
		memcpy(p + 1, indices, batch * 2 * sizeof(unsigned short));
		xr_push_end(p + 1 + batch);
		indices += batch * 2;
		count -= batch * 2;
	}
	p = xr_push_begin(4);
	if (count)
		p = xr_push1(p, NV097_ARRAY_ELEMENT32, indices[0]);
	p = xr_push1(p, NV097_SET_BEGIN_END, 0);
	xr_push_end(p);
}

/* a water's colour, in linear light, as the display's word */
static unsigned long color_word(const float color[3], float gain)
{
	unsigned long word = 0xFF000000UL;
	int channel;

	for (channel = 0; channel < 3; channel++)
	{
		float value = color[channel] > 0.0f ? (float)pow((double)color[channel], 1.0 / 2.2) * gain : 0.0f;

		value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
		word |= (unsigned long)(value * 255.0f + 0.5f) << (16 - 8 * channel);
	}
	return word;
}

void xr_game_draw_water(const struct xr_game_water *source)
{
	const struct xr_viewport *viewport = xr_viewport();
	static float gain = -1.0f, strength, speed, tile_world;
	float constants[WATER_CONSTANT_END - WATER_CONSTANT_FIRST][4];
#define CONSTANT(number) constants[(number) - WATER_CONSTANT_FIRST]
	unsigned long formats[XR_SLOT_COUNT], offsets[XR_SLOT_COUNT];
	float half_width, half_height, depth_low, depth_range, tile_u, tile_v, fresnel, turn;
	const float *view_projection;
	struct water_mesh *mesh;
	const long mode = xr_game_water_mode();
	int slot;

	if (mode == WATER_OFF || !xr_in_frame() || xr_scissor_empty() || !source || !source->vertices || !source->triangles ||
		!source->water_vertices || source->vertex_count <= 0 || source->vertex_stride < 12 || source->triangle_count <= 0 ||
		source->water_vertex_count <= 0 || source->water_vertex_count > 65535 || source->part_triangles <= 0 ||
		source->first_triangle < 0 || source->first_triangle + source->part_triangles > source->triangle_count)
		return;
	if (viewport->right <= viewport->left || viewport->bottom <= viewport->top)
		return;
	view_projection = source->view_projection ? source->view_projection : xr_game_view_projection();
	if (!view_projection)
		return;
	if (gain < 0.0f)
	{
		/* how bright the water's own colour is drawn (1: as the tags have it, which is under the Xbox 360's exposure, as
		the level's textures are: xr_game.c's light gain), how steep the waves are, how fast they move, and how
		many world units a repeat of the waves' texture spans when the material's scale is one */
		gain = (float)setting_number("HALO3_XBOX_WATER_GAIN", 1.0, 0.0, 16.0);
		strength = (float)setting_number("HALO3_XBOX_WATER_WAVES", 1.0, 0.0, 4.0);
		speed = (float)setting_number("HALO3_XBOX_WATER_SPEED", 1.0, 0.0, 8.0);
		tile_world = (float)setting_number("HALO3_XBOX_WATER_TILE", WAVE_TILE_WORLD, 0.5, 256.0);
	}
	fresnel = source->fresnel < 0.0f ? 0.0f : source->fresnel > 1.0f ? 1.0f : source->fresnel;
	if (source->sun_set)
		sky_sun(source->sun);
	if (!textures_make((int)mode, fresnel))
		return;
	mesh = mesh_for(source);
	if (!mesh || !mesh->vertices_physical)
		return;

	/* ---------- once a frame: the waves, and the log's line */
	if (water.frame != xr_frame_count() + 1)
	{
		water.frame = xr_frame_count() + 1;
		water.frames++;
		/* (the waves keep the time the first view of a frame gives: every view of a split screen sees the same) */
		water.time = source->seconds;
		if (mode == WATER_FULL)
		{
			const unsigned long long before = nx_microseconds();
			/* the turns a second of a wave of one cycle a tile: the material's period (0.8 s in Valhalla) is the
			time its wave textures took to repeat, which such a wave (twelve metres long in Valhalla, which takes
			2.8 s in deep water) takes three and a half times */
			const float turns = speed / ((source->period > 0.05f ? source->period : 0.8f) * 3.5f);
			const float since = source->seconds - water.wave_seconds;

			/* (build 87) another level's sky: its colours again */
			if (sky.read && sky.read_changes != xr_game_sky_changes())
			{
				sky_read();
				sky.changed = 1;
			}
			if (textures.sky_fresnel != fresnel || sky.changed)
				sky_fill(textures.sky, fresnel);
			/* the waves are made again thirty times a second at most (every other frame of sixty): they move a
			small part of a texel in that time */
			if (since < 0.0f || since >= 0.031f || !water.wave_made)
			{
				water.wave_seconds = source->seconds;
				water.wave_made = 1;
				normal_update(source->seconds * turns);
			}
			water.wave_microseconds += (unsigned long)(nx_microseconds() - before);
		}
		if (water.frames >= (unsigned long)setting_number("HALO3_XBOX_FX_LOG_FRAMES", 600.0, 30.0, 1000000.0))
		{
			xr_log("water: %lu parts and %lu triangles a frame over %lu frames; the waves took %lu microseconds a frame; %lu vertex arrays made",
				water.parts / water.frames, water.triangles / water.frames, water.frames, water.wave_microseconds / water.frames,
				water.built);
			water.parts = water.triangles = water.frames = water.wave_microseconds = water.built = 0;
		}
	}
	mesh->used_frame = xr_frame_count();

	/* ---------- the constants */
	memcpy(CONSTANT(WATER_CONSTANT_VIEW_PROJECTION), view_projection, 16 * sizeof(float));
	half_width = (float)(viewport->right - viewport->left) * 0.5f;
	half_height = (float)(viewport->bottom - viewport->top) * 0.5f;
	depth_low = viewport->min_depth * xr_depth_scale();
	depth_range = (viewport->max_depth - viewport->min_depth) * xr_depth_scale();
	if (xr_depth_reversed())
	{
		depth_low = xr_depth_scale() - depth_low;
		depth_range = -depth_range;
	}
	/* (the game's projection has the near plane at depth 1: xr_game.c) */
	set4(CONSTANT(WATER_CONSTANT_SCREEN_SCALE), half_width, -half_height, -depth_range, 0.0f);
	set4(CONSTANT(WATER_CONSTANT_SCREEN_OFFSET), (float)viewport->left + half_width + PIXEL_CENTER,
		(float)viewport->top + half_height + PIXEL_CENTER, depth_low + depth_range, 0.0f);
	/* the waves' texture repeats every tile_world / the material's scale world units, and drifts as the
	material's wave textures did */
	tile_u = (source->tile[0] > 0.01f ? source->tile[0] : 1.0f) / tile_world;
	tile_v = (source->tile[1] > 0.01f ? source->tile[1] : 1.0f) / tile_world;
	set4(CONSTANT(WATER_CONSTANT_EYE), source->eye[0], source->eye[1], source->eye[2], 0.0f);
	set4(CONSTANT(WATER_CONSTANT_TEXCOORD_V), 0.0f, 0.0f, 0.0f, 0.0f);
	if (mode == WATER_FULL)
	{
		/* The normal map's x lies along the wind (the way the material's wave textures drifted), and the map
		drifts downwind at their speed; its x and y are slopes of up to WAVE_SLOPE_RANGE, turned back to the
		world's x and y by the matrix's rows. */
		const float lean = WAVE_SLOPE_RANGE * strength;
		float drift = xr_sqrtf((source->scroll[0] * source->scroll[0] + source->scroll[1] * source->scroll[1]));
		float wind_x = 1.0f, wind_y = 0.0f;

		if (drift > 0.0001f)
		{
			wind_x = source->scroll[0] / drift;
			wind_y = source->scroll[1] / drift;
		}
		turn = water.time * drift;
		set4(CONSTANT(WATER_CONSTANT_TEXCOORD), tile_u * wind_x, tile_u * wind_y, 0.0f, (float)floor((double)turn) - turn);
		set4(CONSTANT(WATER_CONSTANT_TEXCOORD_V), -tile_v * wind_y, tile_v * wind_x, 0.0f, 0.0f);
		set4(CONSTANT(WATER_CONSTANT_ROWS), lean * wind_x, -lean * wind_y, 0.0f, 0.0f);
		set4(CONSTANT(WATER_CONSTANT_ROWS + 1), lean * wind_y, lean * wind_x, 0.0f, 0.0f);
		set4(CONSTANT(WATER_CONSTANT_ROWS + 2), 0.0f, 0.0f, 1.0f, 0.0f);
		set4(CONSTANT(WATER_CONSTANT_UNIT_W), 0.0f, 0.0f, 0.0f, 1.0f);
	}
	else
	{
		/* the first reading: the world's x and y, scaled, drifting as the material's wave textures did */
		turn = water.time * source->scroll[0];
		CONSTANT(WATER_CONSTANT_TEXCOORD)[0] = tile_u;
		CONSTANT(WATER_CONSTANT_TEXCOORD)[1] = tile_v;
		CONSTANT(WATER_CONSTANT_TEXCOORD)[2] = turn - (float)floor((double)turn);
		turn = water.time * source->scroll[1];
		CONSTANT(WATER_CONSTANT_TEXCOORD)[3] = turn - (float)floor((double)turn);
		/* the second reading: finer, a quarter turn from the first (the program gives it the position's y and x),
		and drifting the other way across */
		turn = water.time * source->scroll[1] * 1.7f;
		CONSTANT(WATER_CONSTANT_ROWS)[0] = tile_v * 2.3f;
		CONSTANT(WATER_CONSTANT_ROWS)[1] = -tile_u * 2.3f;
		CONSTANT(WATER_CONSTANT_ROWS)[2] = turn - (float)floor((double)turn);
		turn = water.time * source->scroll[0] * -1.3f;
		CONSTANT(WATER_CONSTANT_ROWS)[3] = turn - (float)floor((double)turn);
		set4(CONSTANT(WATER_CONSTANT_ROWS + 1), -1.0f, 1.0f, 1.0f - fresnel, fresnel);
		set4(CONSTANT(WATER_CONSTANT_ROWS + 2), 0.0f, 0.0f, 0.0f, 0.0f);
		set4(CONSTANT(WATER_CONSTANT_UNIT_W), 0.0f, 0.0f, 0.0f, 1.0f);
	}

	/* ---------- the state */
	if (mode == WATER_FULL)
		xr_state_overlay_program(program_full, sizeof(program_full) / sizeof(program_full[0]));
	else
		xr_state_overlay_program(program_cheap, sizeof(program_cheap) / sizeof(program_cheap[0]));
	xr_state_constants(WATER_CONSTANT_FIRST, &constants[0][0], WATER_CONSTANT_END - WATER_CONSTANT_FIRST);
	/* over the bed, under what is drawn after: read the depth, write none; both faces (seen from below too) */
	xr_state_depth(XR_DEPTH_READ);
	xr_state_cull(XR_CULL_NONE);
	xr_state_alpha_test(-1);
	xr_state_blend(XR_BLEND_ALPHA);
	/* (build 84) no fog over the water yet: its program has none */
	xr_state_fog(XR_FOG_NONE, 0);
	if (mode == WATER_FULL)
	{
		/* stage 0 reads the normal map; stages 1 and 2 are the first two rows' dot products with it (they read no
		texture, but a stage with none bound is off: the map again); stage 3 the third row's, the reflection of the
		eye's vector about that normal, and the cube map read along it. The normal's bytes are -1 to 1 about 128. */
		xr_state_stage_modes_hold();
		xr_state_texture(0, textures.normal, XR_FILTER_TRILINEAR, XR_ADDRESS_WRAP, XR_ADDRESS_WRAP);
		xr_state_texture(1, textures.normal, XR_FILTER_TRILINEAR, XR_ADDRESS_WRAP, XR_ADDRESS_WRAP);
		xr_state_texture(2, textures.normal, XR_FILTER_TRILINEAR, XR_ADDRESS_WRAP, XR_ADDRESS_WRAP);
		xr_state_texture(3, textures.sky, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
		xr_state_stage_modes(0x01UL | (0x11UL << 5) | (0x11UL << 10) | (0x0CUL << 15), 0x111UL, 0UL);
		xr_state_combiners(COMBINERS_WATER_FULL, 1, combiners_full, 0x0000000CUL, 0x00001C80UL);
		xr_state_combiner_factors(color_word(source->color, gain), 0);
	}
	else
	{
		xr_state_texture(0, textures.ripple, XR_FILTER_TRILINEAR, XR_ADDRESS_WRAP, XR_ADDRESS_WRAP);
		xr_state_texture(1, textures.ripple, XR_FILTER_TRILINEAR, XR_ADDRESS_WRAP, XR_ADDRESS_WRAP);
		xr_state_texture(2, NULL, 0, 0, 0);
		xr_state_combiners(COMBINERS_WATER_CHEAP, 2, combiners_cheap, 0x0000000CUL, 0x00001C80UL);
		xr_state_combiner_factors(color_word(source->color, gain), 0xFF000000UL | textures.sky_color);
	}

	/* ---------- the vertices and the triangles */
	for (slot = 0; slot < XR_SLOT_COUNT; slot++)
	{
		formats[slot] = XR_SLOT_DISABLED;
		offsets[slot] = 0;
	}
	formats[XR_SLOT_POSITION] = XR_SLOT_FLOATS(3, sizeof(struct water_vertex));
	offsets[XR_SLOT_POSITION] = mesh->vertices_physical;
	formats[XR_SLOT_DIFFUSE] = XR_SLOT_COLOR(sizeof(struct water_vertex));
	offsets[XR_SLOT_DIFFUSE] = mesh->vertices_physical + 12;
	xr_state_vertex_arrays(formats, offsets);
	push_triangles(mesh->indices + (unsigned long)source->first_triangle * 3UL, (unsigned long)source->part_triangles * 3UL);
	if (mode == WATER_FULL)
		xr_state_stage_modes_release();
	water.parts++;
	water.triangles += (unsigned long)source->part_triangles;
	xr_game_count_draw();
}
