/*
XR_METER.C

The fill of the HUD's meters (the shield bar, a weapon's heat and battery, the score bars), worked out on the
processor. The Xbox 360 did it a pixel at a time, in chud_meter_shield, chud_meter_gradient and
chud_meter_single_color (three of the HUD's pixel shaders; the rules below are read from the retail maps' microcode,
the four samples they average left out): how far a pixel is along the texture says whether it is filled. Along the
texture their result is a few flat pieces and one short ramp, so a widget is cut into those pieces (chud_draw.cpp,
port_xbox_chud_draw) and each is drawn with the three colours of XR_COMBINE_CHUD_SIMPLE.

chud_meter (ammunition, the low warnings) is not here: its fill is a level a texel, in the texture's blue
(XR_COMBINE_CHUD_METER).

No GPU in here: check/meter_check.c compares it with the original's rules on the build machine.
*/

#include <string.h>

#include "xr_game.h"

/* ponytail: a ramp is this many flat steps (the shield's lost part fades over a quarter of its length: a few pixels a
step on a 640 wide screen); more steps if one is ever seen */
#define RAMP_STEPS 3

static float clamped(float value)
{
	return !(value > 0.0f) ? 0.0f : value > 1.0f ? 1.0f : value;
}

static float mixed(float from, float to, float amount)
{
	return from + (to - from) * amount;
}

/* the next piece, up to `end` along the texture: nothing when it would be empty. Colours: at green 1, at green 0, and
what blue adds */
static int add(struct xr_game_meter_piece *pieces, int count, float end, const float *green, const float *other,
	const float *mix, float amount, float blue, float alpha0, float alpha1)
{
	struct xr_game_meter_piece *piece = &pieces[count];
	const float start = count ? piece[-1].end : 0.0f;
	int channel;

	if (count && !(end > start))
		return count;
	piece->end = end;
	for (channel = 0; channel < 3; channel++)
	{
		piece->colors[0][channel] = mix ? mixed(green[channel], mix[channel], amount) : green[channel];
		piece->colors[1][channel] = mix ? mixed(other[channel], mix[channel], amount) : other[channel];
		piece->colors[2][channel] = blue;
	}
	piece->alpha[0] = alpha0;
	piece->alpha[1] = alpha1;
	piece->fade = 0.0f;
	return count + 1;
}

/* colors: the widget's A to E (red, green, blue, alpha each); s: its scalars A to E; x0, x1: the widget's part of the
texture, across. The pieces go from the left; the last one's end is past the texture. Returns how many, 0 for a shader
that is not one of these */
int xr_game_meter_pieces(long shader, const float colors[5][4], const float s[5], float x0, float x1,
	struct xr_game_meter_piece pieces[XR_GAME_METER_PIECES])
{
	const float past = 1.0e6f;
	int count = 0, step;

	if (shader == XR_GAME_METER_SHIELD)
	{
		/* the shield A of 255, and what it was before the hit, B: between them the colour goes to C over the first
		quarter; past B, D (or E, by scalar E: no widget uses it) */
		const float now = s[0] / 255.0f, before = s[1] / 255.0f, ramp = (before - now) * 0.25f;
		float empty[3];

		count = add(pieces, count, now < before ? now : before, colors[1], colors[0], 0, 0.0f, 0.0f, 1.0f, 1.0f);
		for (step = 0; step < RAMP_STEPS && ramp > 0.0f; step++)
		{
			const float t0 = (float)step / RAMP_STEPS, t1 = (float)(step + 1) / RAMP_STEPS;

			count = add(pieces, count, now + ramp * t1, colors[1], colors[0], colors[2], (t0 + t1) * 0.5f, 0.0f,
				mixed(1.0f, s[2], t0), mixed(1.0f, s[2], t1));
		}
		count = add(pieces, count, before, colors[2], colors[2], 0, 0.0f, 0.0f, s[2], s[2]);
		for (step = 0; step < 3; step++)
			empty[step] = mixed(colors[3][step], colors[4][step], s[4]);
		count = add(pieces, count, past, empty, empty, 0, 0.0f, 0.0f, mixed(s[3], 1.0f, s[4]), mixed(s[3], 1.0f, s[4]));
	}
	else if (shader == XR_GAME_METER_GRADIENT && s[4] > 0.0f)
	{
		/* the amount A of E; over the B before it, t^4 of colour C is added and the opacity goes toward C times */
		const float amount = s[0] / s[4], width = s[1] / s[4];
		const float late = width * 0.25f - (1.0f - amount), high = amount + (late > 0.0f ? late : 0.0f);
		float before = 0.0f;

		/* (t^4 is under a sixteenth before the middle of its way) */
		count = add(pieces, count, high - width * 0.5f < amount ? high - width * 0.5f : amount, colors[1], colors[0], 0,
			0.0f, 0.0f, 1.0f, 1.0f);
		for (step = 0; step < RAMP_STEPS && width > 0.0f && amount > 0.0f; step++)
		{
			const float t = 0.5f + 0.5f * (float)(step + 1) / RAMP_STEPS, middle = t - 0.25f / RAMP_STEPS;
			const float end = high - width * (1.0f - t), glow = middle * middle * middle * middle;
			float both[2][3];
			int channel;

			for (channel = 0; channel < 3; channel++)
			{
				both[0][channel] = colors[1][channel] + glow * colors[2][channel];
				both[1][channel] = colors[0][channel] + glow * colors[2][channel];
			}
			count = add(pieces, count, end < amount ? end : amount, both[0], both[1], 0, 0.0f, 0.0f,
				mixed(1.0f, s[2], before), mixed(1.0f, s[2], t * t * t * t));
			before = t * t * t * t;
		}
		count = add(pieces, count, past, colors[3], colors[3], 0, 0.0f, 0.0f, s[3], s[3]);
	}
	else if (shader == XR_GAME_METER_SINGLE_COLOR)
	{
		/* the amount A of B across the widget; the empty part's opacity is scalar D where the texture is blue, and the
		filled part's end glows white there, the sixteenth power of its way over E of the whole meter.
		ponytail: the colour is A * A at green 0, A at a half and 2 * A at 1; the straight line here has the middle
		and the mean slope (exact with one more stage of the combiners) */
		const float amount = s[1] > 0.0f ? s[0] / s[1] : s[0] >= 0.0f ? past : 0.0f, width = x1 - x0;
		float green[3], other[3];
		int first;

		for (step = 0; step < 3; step++)
		{
			other[step] = colors[0][step] * colors[0][step] * 0.5f;
			green[step] = 2.0f * colors[0][step] - other[step];
		}
		if (s[1] > 0.0f && s[4] > 0.0f && amount > 0.0f)
		{
			count = add(pieces, count, x0 + width * (amount - s[4] * 0.2f), green, other, 0, 0.0f, 0.0f, 1.0f, 1.0f);
			for (step = 0; step < RAMP_STEPS; step++)
			{
				float glow = 1.0f - 0.2f * ((float)(RAMP_STEPS - step) - 0.5f) / RAMP_STEPS;

				glow *= glow, glow *= glow, glow *= glow, glow *= glow;
				count = add(pieces, count, x0 + width * (amount - s[4] * 0.2f * (float)(RAMP_STEPS - 1 - step) / RAMP_STEPS),
					green, other, 0, 0.0f, glow, 1.0f, 1.0f);
			}
		}
		else
		{
			count = add(pieces, count, amount < past ? x0 + width * amount : past, green, other, 0, 0.0f, 0.0f, 1.0f,
				1.0f);
		}
		first = count;
		count = add(pieces, count, past, green, other, 0, 0.0f, 0.0f, 1.0f, 1.0f);
		if (count > first)
			pieces[first].fade = clamped(1.0f - s[3]);
	}
	return count;
}
