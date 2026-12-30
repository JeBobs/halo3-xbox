/*
XR_FOG.C

The level's atmosphere on the NV2A (build 84): the Xbox 360's fog, from the
map's own 'skya' tag, which the port had left out (every map stood in clear
air under one blue sky).

The game weighs the atmosphere's settings by the clusters around the camera
(render_objects_update_element_weights, populate_atmosphere_parameters) as
it did on the Xbox 360; c_player_view::render (render_objects.cpp) hands the
weighted values to xr_game_atmosphere once a view. The model is the one the
Xbox 360's shaders used, as the game's own processor copy of it works it out
(render_lightmap_shadows_compute_scattering):

  the distance through the air  s = clamp(distance + bias, 0, thickness)
  the optical depth             tau = s * (beta_p * rho_p + beta_m * rho_m),
                                each rho the air's mean density between the
                                eye and the point above the sea level, for its
                                own height scale
  the transmittance             T = exp(-tau)
  the scattered light           L = sun / (beta_m + beta_p) * (prefix_m *
                                (1 + cos^2) + prefix_p * (1 - g^2) *
                                (1 + g - 2 g cos)^-1.5) * (1 - T)
  cos                           -(the way the sun's light goes . the view's): 1 toward the sun

and the eye sees the surface times T plus L. The port draws in the display's
gamma (the lightmaps are baked to texel = (k / 4 * light)^(1 / 2.2):
h3x_lightmap.py), so the scattered light goes to the display as
(E * L / (1 - T))^(1 / 2.2), E the view's exposure (port_xbox_view_exposure,
k / 4 times the light gain ^ 2.2), and the surface fades toward it by T: that is the fog unit's linear
blend in the final combiner (xr_core.c, xr_state_fog).

On the GPU (programs/xr_mesh.vp, xr_mesh_terrain.vp) each vertex works out T
and the colour: the density at the middle of the way (exact for a density
that changes linearly; within a few percent over these heights), one
extinction (the colours' luminance) rather than three, and the display's
colour as a parabola over the angle's cosine. The skinned and the
shaded programs have no room for that: their draws take one fog for the
whole mesh, at its node (xr_fog_at, the model above as it is). The sky's
stand-in (xr_game.c) takes the light at the end of the way in each direction.

Settings (halo3-xbox.txt): HALO3_XBOX_FOG=0 turns it off;
HALO3_XBOX_FOG_DENSITY scales the air's extinction (1); HALO3_XBOX_FOG_LIGHT
the scattered light's brightness (1).
*/

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "xr_internal.h"
#include "xr_game.h"

#define LOG2E 1.44269504f
#define GAMMA (1.0 / 2.2)

static struct
{
	int active;
	int sky_log;
	unsigned long sky_calls;
	float color[3][3];               /* the scattered light for the display, a parabola over the cosine: one, x, x squared */
	/* the model, for the processor's own fog */
	float eye[3];
	float sun[3];                    /* the sun light's direction (unit) */
	float bias, thickness;
	float beta_p, beta_m;            /* the extinctions (the colours' luminance), times the density setting */
	float sky_p[3], sky_m[3];        /* the same, a colour: the sky's */
	float exposure;                  /* the view's, with or without fog */
	float height_p, height_m, sea;
	float eye_height;                /* the eye over the sea level, at least 0 */
	double eye_p, eye_m;             /* (build 94) exp(-eye_height / each height): the same for every way of a view */
	float g;
	float rayleigh[3], mie[3];       /* E * sun * prefix / (beta_m + beta_p), the Mie one times 1 - g^2 */
	unsigned long views, logged_view;
	int logged;
	float logged_eye[3];
} fog;

static double setting(const char *name, double fallback, double low, double high)
{
	const char *text = port_xbox_getenv(name);
	double value = text && *text ? strtod(text, NULL) : fallback;

	return value < low ? low : value > high ? high : value;
}

static int fog_enabled(void)
{
	static int answer = -1;

	if (answer < 0)
		answer = setting("HALO3_XBOX_FOG", 1.0, 0.0, 1.0) >= 0.5;
	return answer;
}

static float density_setting(void)
{
	static float value = -1.0f;

	if (value < 0.0f)
		value = (float)setting("HALO3_XBOX_FOG_DENSITY", 1.0, 0.0, 16.0);
	return value;
}

static float light_setting(void)
{
	static float value = -1.0f;

	if (value < 0.0f)
		value = (float)setting("HALO3_XBOX_FOG_LIGHT", 1.0, 0.0, 16.0);
	return value;
}

static float luminance(const float *color)
{
	return 0.2126f * color[0] + 0.7152f * color[1] + 0.0722f * color[2];
}

/* the two phases at a cosine: Rayleigh's (1 + cos^2) and Mie's (1 + g - 2 g cos)^-1.5 (the game's own: g + 1, not
1 + g^2) */
static void phases(float cosine, float *rayleigh, float *mie)
{
	float base = 1.0f + fog.g - 2.0f * fog.g * cosine;

	if (base < 1e-4f)
		base = 1e-4f;
	*rayleigh = 1.0f + cosine * cosine;
	*mie = (float)pow((double)base, -1.5);
}

/* exposed light as the display shows it, 0 to 1. The Xbox 360's last pass takes x = 0.66943294 of it (its exposure's factor:
render_player_view_compute_exposure), up to 1, to 1.5 x - 0.5 x^3: as it is where it is dark, white from one and a half times
white on. Skies and the haze before them are bright enough for it to show. */
static float shown(float linear)
{
	const float x = linear * 0.66943294f;

	return x <= 0.0f ? 0.0f : x >= 1.0f ? 1.0f : (float)pow((double)(x * (1.5f - 0.5f * x * x)), GAMMA);
}

/* the scattered light at an angle to the sun's (its cosine), for the display: 0 to 1 a channel */
static void light_at(float cosine, float *color)
{
	float rayleigh, mie;
	int channel;

	phases(cosine, &rayleigh, &mie);
	for (channel = 0; channel < 3; channel++)
	{
		color[channel] = shown(fog.rayleigh[channel] * rayleigh + fog.mie[channel] * mie);
	}
}

/* the same in a direction (unit) */
static void light_toward(const float *direction, float *color)
{
	light_at(-(fog.sun[0] * direction[0] + fog.sun[1] * direction[1] + fog.sun[2] * direction[2]), color);
}

/* how much air is on the way from the eye, of length distance (and direction unit): Mie's, Rayleigh's */
static void air_on_way(const float *direction, float distance, float *mie, float *rayleigh)
{
	float s = distance + fog.bias, eye_height, end_height, difference, integral_p, integral_m;

	s = s < 0.0f ? 0.0f : s > fog.thickness ? fog.thickness : s;
	eye_height = fog.eye_height;
	end_height = fog.eye[2] + direction[2] * distance - fog.sea;
	end_height = end_height < 0.0f ? 0.0f : end_height;
	difference = end_height - eye_height;
	if (difference * difference > 0.001f)
	{
		integral_p = (float)((fog.eye_p - exp(-end_height / fog.height_p)) * fog.height_p / difference * s);
		integral_m = (float)((fog.eye_m - exp(-end_height / fog.height_m)) * fog.height_m / difference * s);
	}
	else
	{
		integral_p = (float)exp(-end_height / fog.height_p) * s;
		integral_m = (float)exp(-end_height / fog.height_m) * s;
	}
	*mie = integral_p;
	*rayleigh = integral_m;
}

/* the transmittance along it to its end */
static float transmittance(const float *direction, float distance)
{
	float mie, rayleigh;

	air_on_way(direction, distance, &mie, &rayleigh);
	return (float)exp(-(double)(fog.beta_p * mie + fog.beta_m * rayleigh));
}

static unsigned long channel_byte(float value)
{
	value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
	return (unsigned long)(value * 255.0f + 0.5f);
}

/* every float a number (by its bits: the compiler may assume floats are never NaN) */
static int all_finite(const float *values, int count)
{
	int index;

	for (index = 0; index < count; index++)
	{
		unsigned long bits;

		memcpy(&bits, &values[index], sizeof(bits));
		if ((bits & 0x7F800000UL) == 0x7F800000UL)
			return 0;
	}
	return 1;
}

static int refused_view(const char *what, const float *values, int count)
{
	static unsigned long refused;
	unsigned long bits[3] = { 0, 0, 0 };

	refused++;
	memcpy(bits, values, sizeof(unsigned long) * (size_t)(count < 3 ? count : 3));
	if (refused <= 3 || (refused & 1023) == 0)
		xr_log("fog: view %lu without fog: %s not a number (%lu views so; of %d values the first %08lx %08lx %08lx)",
			fog.views, what, refused, count, bits[0], bits[1], bits[2]);
	return 0;
}

void xr_game_atmosphere(const float *values, int valid, const float *eye, const float *forward, float exposure)
{
	static const float side = 0.87f;
	float sun_length, light, scale, low[3], middle[3], high[3];
	int channel;

	fog.views++;
	fog.active = 0;
	fog.exposure = exposure > 0.0f && all_finite(&exposure, 1) ? exposure : 1.0f;
	if (!fog_enabled() || !valid || !values || !eye || !forward)
		return;
	if (!all_finite(values, 24))
	{
		refused_view("the atmosphere", values, 24);
		return;
	}
	if (!all_finite(eye, 3) || !all_finite(forward, 3) || !all_finite(&exposure, 1))
	{
		refused_view("the camera", eye, 3);
		return;
	}
	/* the values (render_objects.cpp): sun colour (3), the sun light's direction (3), distance bias, thickness,
	beta_m (3), beta_p (3), the Rayleigh prefix (3), the Mie prefix (3), g, sea level, beta_p's height scale,
	beta_m's height scale */
	sun_length = xr_sqrtf((values[3] * values[3] + values[4] * values[4] + values[5] * values[5]));
	/* fog.sun is the way the light goes in every cosine here; the tag's vector points at the sun. (From build 84 it
	was used as it is, and the haze was brightest away from the sun; upstream's build 96 found it on Sandtrap: the
	game's scattering function takes the camera first and the surface second, render_lightmap_shadows.cpp) */
	if (sun_length > 1e-6f)
	{
		fog.sun[0] = -values[3] / sun_length;
		fog.sun[1] = -values[4] / sun_length;
		fog.sun[2] = -values[5] / sun_length;
	}
	else
	{
		fog.sun[0] = 0.0f;
		fog.sun[1] = 0.0f;
		fog.sun[2] = -1.0f;
	}
	fog.bias = values[6];
	fog.thickness = values[7] > 0.1f ? values[7] : 0.1f;
	fog.g = values[20] < 0.0f ? 0.0f : values[20] > 0.95f ? 0.95f : values[20];
	fog.sea = values[21];
	fog.height_p = values[22] > 0.01f ? values[22] : 0.01f;
	fog.height_m = values[23] > 0.01f ? values[23] : 0.01f;
	fog.beta_m = luminance(values + 8) * density_setting();
	fog.beta_p = luminance(values + 11) * density_setting();
	if (fog.beta_m < 0.0f)
		fog.beta_m = 0.0f;
	if (fog.beta_p < 0.0f)
		fog.beta_p = 0.0f;
	if (fog.beta_m + fog.beta_p <= 1e-7f)
		return;
	memcpy(fog.eye, eye, sizeof(fog.eye));
	fog.eye_height = fog.eye[2] - fog.sea;
	fog.eye_height = fog.eye_height < 0.0f ? 0.0f : fog.eye_height;
	fog.eye_p = exp(-fog.eye_height / fog.height_p);
	fog.eye_m = exp(-fog.eye_height / fog.height_m);
	light = (exposure > 0.0f ? exposure : 1.0f) * light_setting();
	for (channel = 0; channel < 3; channel++)
	{
		const float sum = values[8 + channel] + values[11 + channel];

		fog.sky_m[channel] = values[8 + channel] * density_setting();
		fog.sky_p[channel] = values[11 + channel] * density_setting();
		/* ((build 87) times the level's own fog light, a channel: xr_game.c) */
		scale = sum > 1e-7f ? light * values[channel] / sum : 0.0f;
		fog.rayleigh[channel] = scale * values[14 + channel];
		fog.mie[channel] = scale * values[17 + channel] * (1.0f - fog.g * fog.g);
		if (fog.rayleigh[channel] < 0.0f)
			fog.rayleigh[channel] = 0.0f;
		if (fog.mie[channel] < 0.0f)
			fog.mie[channel] = 0.0f;
	}

	/* the programs' colour: a parabola through the light at three angles (host-checked against the light itself:
	within 10 steps of 255 for a g up to 0.4, where the square roots over a weighted sum it replaced were 25 off) */
	light_at(-side, low);
	light_at(0.0f, middle);
	light_at(side, high);
	for (channel = 0; channel < 3; channel++)
	{
		fog.color[0][channel] = middle[channel];
		fog.color[1][channel] = (high[channel] - low[channel]) / (2.0f * side);
		fog.color[2][channel] = (high[channel] + low[channel] - 2.0f * middle[channel]) / (2.0f * side * side);
	}
	if (!all_finite(&fog.color[0][0], 9) || !all_finite(fog.rayleigh, 3) || !all_finite(fog.mie, 3))
	{
		refused_view("the fog's colour", &fog.color[0][0], 9);
		return;
	}
	fog.active = 1;

	/* (logged at the first view, then once a minute or so, and (build 87) when the eye has gone 30 units) */
	if (!fog.logged || fog.views - fog.logged_view >= 1800 ||
		(eye[0] - fog.logged_eye[0]) * (eye[0] - fog.logged_eye[0]) + (eye[1] - fog.logged_eye[1]) * (eye[1] - fog.logged_eye[1]) +
		(eye[2] - fog.logged_eye[2]) * (eye[2] - fog.logged_eye[2]) > 900.0f)
	{
		float color[3], horizon[3];
		const float level[3] = { forward[0], forward[1], 0.0f };
		const float flat = xr_sqrtf((level[0] * level[0] + level[1] * level[1]));
		float direction[3];

		fog.logged = 1;
		fog.logged_view = fog.views;
		fog.sky_calls = 0;
		fog.sky_log = 1;
		memcpy(fog.logged_eye, eye, sizeof(fog.logged_eye));
		light_toward(forward, color);
		direction[0] = flat > 1e-4f ? level[0] / flat : 1.0f;
		direction[1] = flat > 1e-4f ? level[1] / flat : 0.0f;
		direction[2] = 0.0f;
		light_toward(direction, horizon);
		/* two lines: xr_log keeps 256 characters */
		xr_log("fog: the atmosphere at (%d %d %d): sun (%d %d %d) toward (%d %d %d), bias %d, thickness %d, sea %d, "
			"heights %d / %d tenths, extinctions %d / %d millionths (Mie / Rayleigh), g %d hundredths",
			(int)eye[0], (int)eye[1], (int)eye[2],
			(int)(values[0] * 1000.0f), (int)(values[1] * 1000.0f), (int)(values[2] * 1000.0f),
			(int)(fog.sun[0] * 1000.0f), (int)(fog.sun[1] * 1000.0f), (int)(fog.sun[2] * 1000.0f),
			(int)fog.bias, (int)fog.thickness, (int)fog.sea, (int)(fog.height_p * 10.0f), (int)(fog.height_m * 10.0f),
			(int)(fog.beta_p * 1e6f), (int)(fog.beta_m * 1e6f), (int)(fog.g * 100.0f));
		xr_log("fog: exposure %d hundredths; the fog's colour ahead (%lu %lu %lu), at the horizon ahead (%lu %lu %lu); "
			"50 units ahead lets %d thousandths through, 200 units %d",
			(int)(light * 100.0f),
			channel_byte(color[0]), channel_byte(color[1]), channel_byte(color[2]),
			channel_byte(horizon[0]), channel_byte(horizon[1]), channel_byte(horizon[2]),
			(int)(transmittance(forward, 50.0f) * 1000.0f), (int)(transmittance(forward, 200.0f) * 1000.0f));
	}
}

unsigned long xr_fog_view(void)
{
	return fog.views;
}

int xr_fog_active(void)
{
	return fog.active;
}

/* the programs' constants (xr_mesh.vp: c[59] to c[64], then c[89]) for a view and projection and the frame buffer's
scales (x, y): the way from the eye in the view's own axes comes from the clip-space position the program has anyway
(the projection's middle is the view's). The same answer while they stay the same. */
const float *xr_fog_constants(const float *view_projection, const float *screen_scale)
{
	static float constants[XR_MESH_FOG_CONSTANTS + 1][4], last[18];
	static unsigned long last_views;
	int axis, channel;

	if (last_views == fog.views && !memcmp(last, view_projection, 16 * sizeof(float)) &&
		!memcmp(last + 16, screen_scale, 2 * sizeof(float)))
		return &constants[0][0];
	last_views = fog.views;
	memcpy(last, view_projection, 16 * sizeof(float));
	memcpy(last + 16, screen_scale, 2 * sizeof(float));
	for (axis = 0; axis < 3; axis++)
	{
		const float *row = view_projection + 4 * (axis < 2 ? axis : 3);
		const float square = row[0] * row[0] + row[1] * row[1] + row[2] * row[2];
		const float over = square > 1e-12f ? 1.0f / xr_sqrtf(square) : 0.0f;

		constants[0][axis] = axis < 2 ? (screen_scale[axis] != 0.0f ? over / screen_scale[axis] : 0.0f) : over;
		constants[1][axis] = 0.5f * over * row[2];
		constants[XR_MESH_FOG_CONSTANTS][axis] =
			-over * (fog.sun[0] * row[0] + fog.sun[1] * row[1] + fog.sun[2] * row[2]);
	}
	constants[0][3] = fog.bias;
	constants[1][3] = 0.5f * (fog.eye[2] - fog.sea + fog.eye_height);
	constants[2][0] = -fog.beta_p * LOG2E;
	constants[2][1] = -fog.beta_m * LOG2E;
	constants[2][2] = -LOG2E / fog.height_p;
	constants[2][3] = -LOG2E / fog.height_m;
	for (channel = 0; channel < 3; channel++)
	{
		constants[3][channel] = fog.color[0][channel];
		constants[4][channel] = fog.color[1][channel];
		constants[5][channel] = fog.color[2][channel];
	}
	return &constants[0][0];
}

unsigned long xr_fog_at(const float *point)
{
	float direction[3], distance, color[3], through;

	if (!fog.active || !point || !all_finite(point, 3))
		return 0xFF000000UL;
	direction[0] = point[0] - fog.eye[0];
	direction[1] = point[1] - fog.eye[1];
	direction[2] = point[2] - fog.eye[2];
	distance = xr_sqrtf((direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]));
	if (distance < 1e-4f)
		return 0xFF000000UL;
	direction[0] /= distance;
	direction[1] /= distance;
	direction[2] /= distance;
	through = transmittance(direction, distance);
	light_toward(direction, color);
	return (channel_byte(through) << 24) | (channel_byte(color[0]) << 16) | (channel_byte(color[1]) << 8) |
		channel_byte(color[2]);
}

/* A surface of the level's own sky, as far away as skies are: its light (linear, a colour) behind the air, for the display.
As the game has it, the air takes red, green and blue each by its own measure, which makes a far sky blue or red. (What is
near goes by their mean, transmittance: the programs have room for one.) */
unsigned long xr_fog_sky_surface(const float *direction, const float *light)
{
	const float length = xr_sqrtf((direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]));
	float unit[3], air_p = 0.0f, air_m = 0.0f, phase_m = 0.0f, phase_p = 0.0f;
	unsigned long color = 0xFFUL;
	int channel;

	if (fog.active && length > 1e-6f)
	{
		for (channel = 0; channel < 3; channel++)
			unit[channel] = direction[channel] / length;
		air_on_way(unit, 8000.0f, &air_p, &air_m);
		phases(-(fog.sun[0] * unit[0] + fog.sun[1] * unit[1] + fog.sun[2] * unit[2]), &phase_m, &phase_p);
	}
	for (channel = 0; channel < 3; channel++)
	{
		const float through = fog.active ? (float)exp(-(double)(fog.sky_p[channel] * air_p + fog.sky_m[channel] * air_m)) : 1.0f;
		const float linear = fog.exposure * light[channel] * through +
			(1.0f - through) * (fog.rayleigh[channel] * phase_m + fog.mie[channel] * phase_p);

		color = color << 8 | channel_byte(shown(linear));
	}
	return color;
}

unsigned long xr_fog_sky(const float *direction, unsigned long background)
{
	float unit[3], length, color[3], through, mixed[3];
	int channel;

	if (!fog.active || !direction)
		return background;
	length = xr_sqrtf((direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]));
	if (length < 1e-6f)
		return background;
	unit[0] = direction[0] / length;
	unit[1] = direction[1] / length;
	unit[2] = direction[2] / length;
	/* the whole way: as far as the air goes (the bias given back) */
	through = transmittance(unit, fog.thickness - fog.bias);
	light_toward(unit, color);
	for (channel = 0; channel < 3; channel++)
	{
		const float behind = (float)((background >> (16 - 8 * channel)) & 0xFFUL) / 255.0f;

		mixed[channel] = through * behind + (1.0f - through) * color[channel];
	}
	/* (build 87) with the atmosphere's log: the sky's grid at the top left, top middle, middle and bottom middle */
	if (fog.sky_log)
	{
		const unsigned long call = fog.sky_calls++;

		if (call == 0 || call == 4 || call == 31 || call == 58)
			xr_log("fog: the sky's point %lu: toward (%d %d %d) thousandths, %d degrees up; %d thousandths through; behind "
				"%06lx, drawn %02lx%02lx%02lx", call, (int)(unit[0] * 1000.0f), (int)(unit[1] * 1000.0f),
				(int)(unit[2] * 1000.0f), (int)(asin((double)unit[2]) * 57.29578), (int)(through * 1000.0f),
				background & 0xFFFFFFUL, channel_byte(mixed[0]), channel_byte(mixed[1]), channel_byte(mixed[2]));
		if (call >= 58)
			fog.sky_log = 0;
	}
	return (background & 0xFF000000UL) | (channel_byte(mixed[0]) << 16) | (channel_byte(mixed[1]) << 8) |
		channel_byte(mixed[2]);
}
