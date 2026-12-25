/*
METER_CHECK.C

xr_meter.c's pieces against the rules of the Xbox 360's own pixel shaders (chud_meter_shield, chud_meter_gradient,
chud_meter_single_color, from the retail microcode), a pixel at a time along the texture: outside the ramps the two
must be the same; within them they may be a step apart. Built and run by run.sh; not part of the console build.
*/

#include <stdio.h>

#include "xr_game.h"

double fabs(double value);

static float at0(float v) { return v > 0.0f ? v : 0.0f; }
static float at01(float v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
static float lerp(float a, float b, float t) { return a + (b - a) * t; }

/* the original's colour and opacity (over the texture's alpha) at u, for the texture's green and blue; *ramp: on a ramp */
static void original(long shader, const float c[5][4], const float s[5], float u, float g, float b, float out[4], int *ramp)
{
	int i;

	*ramp = 0;
	if (shader == 3)
	{
		const float p = 255.0f * u, t = s[1] > s[0] ? at01((p - s[0]) / ((s[1] - s[0]) * 0.25f)) : p > s[0];

		if (p <= s[1])
		{
			for (i = 0; i < 3; i++)
				out[i] = lerp(lerp(c[0][i], c[1][i], g), c[2][i], t);
			out[3] = lerp(1.0f, s[2], t);
			*ramp = t > 0.0f && t < 1.0f;
		}
		else
		{
			for (i = 0; i < 3; i++)
				out[i] = lerp(c[3][i], c[4][i], s[4]);
			out[3] = lerp(s[3], 1.0f, s[4]);
		}
	}
	else if (shader == 4)
	{
		const float p = u * s[4], late = at0(s[1] / 4.0f - (s[4] - s[0]));
		float t = at01((p - (s[0] - s[1] + late)) / s[1]);

		t *= t, t *= t;
		if (p <= s[0])
		{
			for (i = 0; i < 3; i++)
				out[i] = lerp(c[0][i], c[1][i], g) + t * c[2][i];
			out[3] = lerp(1.0f, s[2], t);
			*ramp = t > 0.0f;
		}
		else
		{
			for (i = 0; i < 3; i++)
				out[i] = c[3][i];
			out[3] = s[3];
		}
	}
	else
	{
		const float along = s[1] * (u - 0.125f) / 0.5f, reach = s[4] * s[1];   /* (the widget: 0.125 to 0.625) */
		float glow = reach > 0.0f ? at0((along - (s[0] - reach)) / reach) * b : 0.0f;

		glow *= glow, glow *= glow, glow *= glow, glow *= glow;
		for (i = 0; i < 3; i++)
			out[i] = c[0][i] * lerp(c[0][i], 1.0f, at01(2.0f * g)) + at0(2.0f * g - 1.0f) * c[0][i];
		out[3] = along > s[0] ? lerp(1.0f, s[3], b) : 1.0f;
		if (along <= s[0])
		{
			for (i = 0; i < 3; i++)
				out[i] += glow;
			*ramp = glow > 0.0f;
		}
	}
}

int main(void)
{
	static const float c[5][4] = { { 0.4f, 0.7f, 1.0f, 0 }, { 0.0f, 0.1f, 0.2f, 0 }, { 0.8f, 0.5f, 0.1f, 0 },
		{ 0.3f, 0.2f, 0.6f, 0 }, { 1, 1, 1, 0 } };
	static const struct { long shader; float s[5]; } cases[] =
	{
		{ 3, { 255, 255, 0.7f, 0.2f, 0 } }, { 3, { 100, 255, 0.7f, 0.2f, 0 } }, { 3, { 0, 60, 0.7f, 0.2f, 0 } },
		{ 3, { 0, 255, 0.7f, 1.0f, 0 } }, { 3, { 200, 90, 0.7f, 0.2f, 0 } }, { 3, { 0, 0, 0.7f, 0.0f, 0 } },
		{ 4, { 128, 20, 5, 0.1f, 255 } }, { 4, { 0, 20, 5, 0.1f, 255 } }, { 4, { 100, 20, 5, 0.1f, 100 } },
		{ 4, { 97, 20, 5, 0.1f, 100 } }, { 4, { 5, 20, 5, 0.1f, 100 } },
		{ 9, { 10, 25, 0, 0.4f, 0.6f } }, { 9, { 25, 25, 0, 0.4f, 0.6f } }, { 9, { 0, 25, 0, 0.4f, 0.6f } },
		{ 9, { 0, 0, 0, 0.4f, 0.6f } }, { 9, { 0.3f, 1, 0, 0.2f, 0.4f } },
	};
	const float edge = 1.0e-4f;
	int number, failures = 0;

	for (number = 0; number < (int)(sizeof(cases) / sizeof(cases[0])); number++)
	{
		const long shader = cases[number].shader;
		struct xr_game_meter_piece pieces[XR_GAME_METER_PIECES + 1];
		const int count = xr_game_meter_pieces(shader, c, cases[number].s, 0.125f, 0.625f, pieces);
		double worst_flat = 0.0, worst_ramp = 0.0;
		int step, tone;

		if (count < 1 || count > XR_GAME_METER_PIECES || pieces[count - 1].end < 2.0f)
		{
			printf("case %d: %d pieces\n", number, count);
			failures++;
			continue;
		}
		for (step = 1; step < 1000; step++)
		{
			for (tone = 0; tone < 3; tone++)
			{
				/* (the single colour's straight line is right at a half) */
				const float u = step * 0.001f + 0.00037f, g = shader == 9 ? 0.5f : tone * 0.5f, b = tone * 0.5f;
				const struct xr_game_meter_piece *piece = pieces;
				float want[4], start = -1.0e6f, opacity;
				int ramp, i, near_cut = 0;

				if (shader == 9 && (u < 0.125f || u > 0.625f))
					continue;
				while (u > piece->end)
					start = piece->end, piece++;
				for (i = 0; i < count; i++)
					near_cut |= fabs(u - pieces[i].end) < edge;
				if (near_cut)
					continue;
				original(shader, c, cases[number].s, u, g, b, want, &ramp);
				opacity = lerp(piece->alpha[0], piece->alpha[1], (u - start) / (piece->end - start)) * (1.0f - piece->fade * b);
				for (i = 0; i < 4; i++)
				{
					const float got = i == 3 ? opacity : piece->colors[0][i] * g + piece->colors[1][i] * (1.0f - g) +
						piece->colors[2][i] * b;
					const double off = fabs(at01(got) - at01(want[i]));

					if (ramp && off > worst_ramp)
						worst_ramp = off;
					if (!ramp && off > worst_flat)
						worst_flat = off;
				}
			}
		}
		/* (a blue of a half glows less than the straight line says: half of a white glow at most) */
		if (worst_flat > 0.002 || worst_ramp > (shader == 9 ? 0.55 : 0.36))
			failures++;
		printf("meter %ld, case %2d: %d pieces, off by %.3f, on the ramp by %.3f\n", shader, number, count, worst_flat, worst_ramp);
	}
	printf(failures ? "meter_check: %d FAILED\n" : "meter_check: ok\n", failures);
	return failures != 0;
}
