/*
COMBINERS.H

A small interpreter of the NV2A's register combiners, with their eight bits and a sign, for the checks of pixel stages on the build
machine (glow_check.c, ao_check.c).
*/

static int failures;
static double registers[16][4];   /* by their numbers: red, green, blue, alpha */
static double secondary[2][4];

static double clamp(double value, double low, double high)
{
	return value < low ? low : value > high ? high : value;
}

/* one input of a stage: a register's channel through its mapping. alpha: of an alpha input (blue, not the channel's) */
static double input(unsigned long code, int channel, int alpha)
{
	const double *r = (code & 15) == 1 || (code & 15) == 2 ? secondary[(code & 15) - 1] : registers[code & 15];
	const double x = (code & 0x10) ? r[3] : r[alpha ? 2 : channel];

	switch (code >> 5 & 7)
	{
	case 0: return clamp(x, 0, 1);
	case 1: return 1 - clamp(x, 0, 1);
	case 2: return 2 * clamp(x, 0, 1) - 1;
	case 6: return x;
	case 7: return -x;
	default: printf("  a mapping this check does not know: %lx\n", code); failures++; return 0;
	}
}

static double output(double value, unsigned long word)
{
	value *= (word & 0x30000UL) == 0x10000UL ? 2 : (word & 0x30000UL) == 0x20000UL ? 4 : (word & 0x30000UL) == 0x30000UL ? 0.5 : 1;
	return clamp(floor(value * 255 + 0.5) / 255, -1, 1);
}

static double opacity = 1;     /* V0.a */

static void run(const struct xr_glow_setup *s, const double maps[4][4], const double color[3], double out[3])
{
	unsigned long stage;
	int c, k;

	memset(registers, 0, sizeof(registers));
	for (k = 0; k < 4; k++)
		memcpy(registers[8 + k], maps[k], sizeof(registers[0]));
	registers[12][3] = maps[0][3];
	for (c = 0; c < 3; c++)
		registers[4][c] = clamp(floor(color[c] * 255 + 0.5) / 255, 0, 1);
	registers[4][3] = opacity;
	if (s->count > 8)
	{
		printf("  %lu stages\n", s->count);
		failures++;
	}
	for (stage = 0; stage < s->count; stage++)
	{
		const unsigned long *w = s->stages[stage];
		double next[16][4], ab[3], cd[3];

		memcpy(next, registers, sizeof(next));
		for (k = 0; k < 2; k++)
		{
			for (c = 0; c < 3; c++)
				secondary[k][c] = (double)(s->factors[k][stage] >> (16 - 8 * c) & 255) / 255;
			secondary[k][3] = (double)(s->factors[k][stage] >> 24) / 255;
		}
		for (c = 0; c < 3; c++)
		{
			ab[c] = input(w[0] >> 24 & 255, c, 0) * input(w[0] >> 16 & 255, c, 0);
			cd[c] = input(w[0] >> 8 & 255, c, 0) * input(w[0] & 255, c, 0);
		}
		if (w[2] & 0x2000)
			ab[0] = ab[1] = ab[2] = ab[0] + ab[1] + ab[2];
		if (w[2] & 0x1000)
			cd[0] = cd[1] = cd[2] = cd[0] + cd[1] + cd[2];
		for (c = 0; c < 3; c++)
		{
			if (w[2] & 15)
				next[w[2] & 15][c] = output(cd[c], w[2]);
			if (w[2] >> 4 & 15)
				next[w[2] >> 4 & 15][c] = output(ab[c], w[2]);
			if (w[2] >> 8 & 15)
				next[w[2] >> 8 & 15][c] = output(ab[c] + cd[c], w[2]);
		}
		ab[0] = input(w[1] >> 24 & 255, 0, 1) * input(w[1] >> 16 & 255, 0, 1);
		cd[0] = input(w[1] >> 8 & 255, 0, 1) * input(w[1] & 255, 0, 1);
		if (w[3] & 15)
			next[w[3] & 15][3] = output(cd[0], w[3]);
		if (w[3] >> 4 & 15)
			next[w[3] >> 4 & 15][3] = output(ab[0], w[3]);
		if (w[3] >> 8 & 15)
			next[w[3] >> 8 & 15][3] = output(ab[0] + cd[0], w[3]);
		memcpy(registers, next, sizeof(registers));
	}
	/* the final combiner: A * B + (1 - A) * C + D, 0x0F the product of E and F */
	for (c = 0; c < 3; c++)
	{
		double v[4];

		registers[15][c] = input(s->final1 >> 24 & 255, c, 0) * input(s->final1 >> 16 & 255, c, 0);
		for (k = 0; k < 4; k++)
			v[k] = input(s->final0 >> (24 - 8 * k) & 255, c, 0);
		out[c] = clamp(v[0] * v[1] + (1 - v[0]) * v[2] + v[3], 0, 1);
	}
}
