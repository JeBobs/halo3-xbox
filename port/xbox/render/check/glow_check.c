/*
GLOW_CHECK.C

The glows' pixel stages (xr_glow.c) on the build machine: a small interpreter of the NV2A's register combiners runs
them over a range of texels, with its eight bits and a sign, and what comes out is compared with the engine's own
formula (the self-illumination, overlay and edge fade shaders of its hologram material) worked out in linear light and
taken to the display. Built and run by run.sh.
*/

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "xr_internal.h"

#include "combiners.h"

static double display(double linear) { return pow(clamp(linear, 0, 1), 1 / 2.2); }
static double light(double shown) { return pow(shown, 2.2); }

/* the engine's formula in linear light: maps as the display has them, colours in linear light */
static double engine(const struct xr_glow *g, const double m[4][4], const double colors[3][3], int c)
{
	double d, value;

	switch (g->kind)
	{
	case XR_GLOW_POWER:
		return pow(g->linear ? m[0][c] : light(m[0][c]), g->power[0]) * colors[0][c] * (g->map_count > 1 ? light(m[1][c]) : 1);
	case XR_GLOW_PLASMA:
		d = 1 - fabs((g->linear ? m[0][0] - m[1][0] : light(m[0][0]) - light(m[1][0])));
		value = colors[0][c] * (pow(d, g->power[0]) - pow(d, g->power[1])) + colors[1][c] * (pow(d, g->power[1]) -
			pow(d, g->power[2])) + colors[2][c] * pow(d, g->power[2]);
		return value * m[2][3] * (g->map_count > 3 ? light(m[3][c]) : 1);
	case XR_GLOW_CHANNELS:
		return (light(m[0][0]) * colors[0][c] + light(m[0][1]) * colors[1][c] + light(m[0][2]) * colors[2][c]) *
			(g->map_count > 1 ? light(m[1][c]) : 1);
	case XR_GLOW_TIMES_DIFFUSE:
		d = clamp(light(m[0][1]) * 10 - 9, 0, 1);
		value = light(m[1][c]) * (g->map_count > 2 ? light(m[2][c]) * 4.59479 : 1) * colors[1][c];
		return (d + (1 - d) * value) * colors[0][c] * light(m[0][c]);
	case XR_GLOW_DETAIL_BLEND:
		return light(m[0][c]) * 4.59479 * 4.59479 * ((1 - m[0][3]) * light(m[1][c]) + m[0][3] * light(m[2][c])) *
			light(m[3][c]) * colors[0][c];
	default:
		value = colors[0][c];
		for (d = 0; d < g->map_count; d++)
			value *= light(m[(int)d][c]) * (g->doubled >> (int)d & 1 ? 4.59479 : 1);
		return value;
	}
}

/* mean and worst difference on the display, over texels that go through every fifth of the range */
static void check(const char *name, struct xr_glow *g, const double colors[3][3], double facing, double mean_allowed,
	double worst_allowed)
{
	struct xr_glow_setup s;
	double sum = 0, worst = 0, at[3] = { 0, 0, 0 }, color[3];
	long count = 0;
	int k, c, i[3];

	for (k = 0; k < 3; k++)
	{
		for (c = 0; c < 3; c++)
			g->colors[k][c] = (float)pow(colors[k][c], 1 / 2.2);
		g->center[k] = 1.0f;
	}
	xr_glow_setup(g, 1.0f, 1, &s);
	/* what the vertex program makes of it (xr_mesh_glow.vp; mesh_check.c runs that) */
	for (c = 0; c < 3; c++)
		color[c] = s.edge[c] + s.difference[c] * pow(facing, s.power);
	for (i[0] = 0; i[0] <= 20; i[0]++)
		for (i[1] = 0; i[1] <= 20; i[1]++)
			for (i[2] = 1; i[2] <= 5; i[2]++)
			{
				const double a = i[0] / 20.0, b = i[1] / 20.0, e = i[2] / 5.0;
				const double plasma[4][4] = { { a, a, a, 1 }, { b, b, b, 1 }, { 1, 1, 1, e }, { e, e, e, 1 } };
				const double others[4][4] = { { a, a * e, a * b, b }, { b, e, b, 1 }, { e, b, e, 1 }, { 0.5, e, 0.5, 1 } };
				double out[3];

				run(&s, g->kind == XR_GLOW_PLASMA ? plasma : others, color, out);
				for (c = 0; c < 3; c++)
				{
					const double wanted = display(engine(g, g->kind == XR_GLOW_PLASMA ? plasma : others, colors, c) *
						pow(facing, 2.2 * g->edge_power));
					const double error = fabs(wanted - out[c]);

					sum += error;
					count++;
					if (error > worst)
					{
						worst = error;
						at[0] = a, at[1] = b, at[2] = e;
					}
				}
			}
	printf("%-34s %lu stages, off by %4.1f of 255 (mean), %5.1f at the most (%.2f %.2f %.2f)\n", name, s.count, sum / count * 255,
		worst * 255, at[0], at[1], at[2]);
	if (sum / count * 255 > mean_allowed || worst * 255 > worst_allowed)
	{
		printf("  FAILED: %.0f and %.0f allowed\n", mean_allowed, worst_allowed);
		failures++;
	}
}

/* a player's emblem against the engine's player_emblem shader: its colour times its alpha, and its alpha */
static void check_emblem(long flags)
{
	static const float colors[3][3] = { { 0.2f, 0.35f, 0.8f }, { 1.0f, 0.9f, 0.3f }, { 0.7f, 0.1f, 0.1f } };
	const double white[3] = { 1, 1, 1 };
	struct xr_glow_setup s;
	double worst = 0;
	int b, g, r, c;

	xr_emblem_setup(colors, flags, &s);
	for (b = 0; b <= 15; b++)
		for (g = 0; g <= 15; g++)
			for (r = 0; r <= 15; r += 3)
			{
				const double back = flags & 4 ? 1 - b / 15.0 : b / 15.0, first = flags & 2 ? 1 - g / 15.0 : g / 15.0;
				const double second = flags & 1 ? 0 : flags & 2 ? 1 - r / 15.0 : r / 15.0;
				const double fore = clamp(first + second, 0, 1), alpha = clamp(back + fore, 0, 1);
				double maps[4][4] = { { 0.3, 0.6, b / 15.0, 0.5 }, { r / 15.0, g / 15.0, 0.4, 0.5 } }, out[3];

				run(&s, maps, white, out);
				for (c = 0; c < 3; c++)
					worst = fmax(worst, fabs(registers[12][c] - opacity * clamp(colors[0][c] * back * (1 - fore) +
						colors[1][c] * first * (1 - second) + colors[2][c] * second, 0, 1)));
				worst = fmax(worst, fabs(registers[12][3] - opacity * alpha));
			}
	printf("  an emblem, flags %ld, opacity %.1f: %.1f of 255 off at most\n", flags, opacity, worst * 255);
	if (worst * 255 > 3)
		failures++;
}

int main(void)
{
	static const double white[3][3] = { { 1, 1, 1 }, { 1, 1, 1 }, { 1, 1, 1 } };
	static const double blue[3][3] = { { 0.13, 0.45, 0.82 } }, bright[3][3] = { { 6, 6, 6 } }, sixty[3][3] = { { 60, 60, 60 } };
	static const double shield[3][3] = { { 0.012, 0.005, 0.03 }, { 0.08, 0.33, 0.16 }, { 0.53, 1, 1 } };
	static const double holo[3][3] = { { 0.1, 0.3, 0.9 }, { 0.5, 0.2, 0.1 }, { 0.2, 0.8, 0.3 } };
	static const double ring[3][3] = { { 0.4, 0.8, 1.5 }, { 0.5, 0.6, 0.9 } };
	static const float contrasts[] = { 0.5f, 0.8f, 1.0f, 1.2f, 1.6f, 2.0f, 2.5f, 3.3f, 4.0f };
	struct xr_glow g;
	unsigned k;

	for (k = 0; k < 16; k++)
	{
		opacity = k < 8 ? 1 : 0.4;
		check_emblem(k & 7);
	}
	opacity = 1;
	memset(&g, 0, sizeof(g));
	g.map_count = 1;
	check("simple", &g, blue, 1, 1, 3);
	g.edge_power = 0.7f;
	check("simple, at a slant", &g, blue, 0.4, 1, 3);
	g.edge_power = 0;
	g.map_count = 2;
	g.doubled = 2;
	check("a detail map", &g, bright, 1, 2, 30);
	g.map_count = 3;
	g.doubled = 2;
	check("a detail map and an overlay", &g, blue, 1, 2, 8);
	for (k = 0; k < sizeof(contrasts) / sizeof(contrasts[0]); k++)
	{
		char name[64];

		memset(&g, 0, sizeof(g));
		g.kind = XR_GLOW_POWER;
		g.map_count = 1;
		g.power[0] = contrasts[k];
		sprintf(name, "layers, contrast %.1f", contrasts[k]);
		check(name, &g, white, 1, 12, 30);
	}
	/* the Matchmaking lobby's Earth: a map of linear light, contrast 3.3, six times over */
	g.power[0] = 3.3f;
	g.linear = 1;
	check("the lobby's Earth", &g, bright, 1, 8, 25);
	g.linear = 0;
	g.map_count = 2;
	check("layers under an overlay", &g, bright, 1, 6, 25);
	g.map_count = 1;
	check("layers, sixty times over", &g, sixty, 1, 6, 25);
	g.kind = XR_GLOW_PRODUCT;
	check("simple, sixty times over", &g, sixty, 1, 6, 25);
	memset(&g, 0, sizeof(g));
	g.kind = XR_GLOW_PLASMA;
	g.map_count = 3;
	g.power[0] = 4;
	g.power[1] = 16;
	g.power[2] = 32;
	check("plasma (a Jackal's shield)", &g, shield, 1, 14, 60);
	g.linear = 3;
	check("plasma, linear noise", &g, shield, 1, 14, 60);
	g.linear = 0;
	g.map_count = 4;
	check("plasma under an overlay", &g, shield, 1, 14, 60);
	memset(&g, 0, sizeof(g));
	g.kind = XR_GLOW_CHANNELS;
	g.map_count = 1;
	/* (the texels here light all three at once, the worst for a sum) */
	check("three channels", &g, holo, 1, 22, 45);
	g.map_count = 2;
	check("three channels under an overlay", &g, holo, 1, 22, 45);
	memset(&g, 0, sizeof(g));
	g.kind = XR_GLOW_TIMES_DIFFUSE;
	g.map_count = 3;
	g.doubled = 4;
	/* (the turn to white, a tenth of the range, is a little early) */
	check("times diffuse (the ring's lines)", &g, ring, 1, 6, 130);
	g.map_count = 2;
	g.doubled = 0;
	check("times diffuse, no detail", &g, ring, 1, 6, 130);
	memset(&g, 0, sizeof(g));
	g.kind = XR_GLOW_DETAIL_BLEND;
	g.map_count = 4;
	check("two details and an overlay", &g, blue, 1, 8, 45);
	printf(failures ? "glows: FAILED\n" : "glows: ok\n");
	return failures != 0;
}
