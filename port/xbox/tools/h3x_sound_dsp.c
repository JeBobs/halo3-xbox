/* h3x_sound_dsp.c: the build machine's half of h3x_sound.py (built by it as a shared library with the host's cc,
   together with the port's own XMA decoder, port/sdk/audio/xma_decoder.c):

   h3s_decode   a sound permutation's XMA2 chunks to float PCM, the way the XAudio engine (xaudio_engine.cpp) plays
                them: one decoder runs on from one chunk's frames into the next one's (the Xbox's decoder context
                does the same), the stream's sample t is decoder output t + XMA_DECODER_DELAY, and the last frame's
                overlap tail comes from a flush. (h3s_decode_stream: one stream of a multi-stream sound;
                h3s_decode_folded: a quad or 5.1 sound's streams folded to stereo.)
   h3s_resample float PCM from one rate to another (windowed sinc, 16 taps a side, cut off below the lower Nyquist).
   h3s_radio    a line as it sounds over the game's radio.
   h3s_adpcm    16-bit IMA ADPCM in the console's block layout (port/xbox/src/nx_sound.c decodes it): 64 frames a
                block; a block holds, for each channel in turn, 4 bytes of state (the sample before the block,
                little-endian int16, then the step index, then 0) and 32 bytes of 4-bit codes, low nibble first.
                The encoder decodes as it goes, so its state is the decoder's own. */
#define _USE_MATH_DEFINES /* (M_PI, with Microsoft's headers) */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xma_decoder.h"

#ifdef _WIN32 /* (the converter for Windows: mingw-w64 has no aligned_alloc) */
#include <malloc.h>
#define h3s_aligned_alloc(alignment, size) _aligned_malloc((size), (alignment))
#define h3s_aligned_free _aligned_free
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#define h3s_aligned_alloc aligned_alloc
#define h3s_aligned_free free
#endif

/* data: the chunks' bytes one after another; sizes: each chunk's; stream: which XMA stream of a multi-stream sound
   (quad: two stereo streams, front and rear; 5.1: three, front, centre and LFE, rear -- their packets interleaved by
   the packets' skip counts), channels: that stream's (1 or 2); out: channels x capacity floats, planar. Returns the
   decoded samples per channel (frames x 512 after the delay, plus the flushed tail), or -1. */
EXPORT long h3s_decode_stream(const unsigned char *data, const unsigned *sizes, unsigned chunk_count, unsigned rate,
	unsigned channels, unsigned stream, float *out, unsigned long capacity)
{
	static float samples[2 * XMA_SAMPLES_PER_FRAME];
	static unsigned char bits[XMA_FRAME_BUFFER_BYTES];
	xma_decoder *decoder = (xma_decoder *)h3s_aligned_alloc(16, (xma_decoder_size() + 15) & ~15u);
	unsigned long produced = 0; /* decoder output samples, before the delay is taken off */
	unsigned chunk, offset = 0;

	if (!decoder || !xma_decoder_init(decoder, rate, channels))
		return -1;
	for (chunk = 0; chunk < chunk_count; chunk++)
	{
		xma_cursor cursor;
		unsigned frame_bits;

		xma_cursor_init(&cursor, data + offset, sizes[chunk], stream);
		while ((frame_bits = xma_cursor_next_frame(&cursor, bits)) != 0)
		{
			unsigned i, c;

			xma_decoder_decode_frame(decoder, bits, frame_bits, samples);
			for (i = 0; i < XMA_SAMPLES_PER_FRAME; i++, produced++)
			{
				if (produced < XMA_DECODER_DELAY)
					continue;
				if (produced - XMA_DECODER_DELAY >= capacity)
					goto full;
				for (c = 0; c < channels; c++)
					out[c * capacity + produced - XMA_DECODER_DELAY] = samples[c * XMA_SAMPLES_PER_FRAME + i];
			}
		}
		offset += sizes[chunk];
	}
	xma_decoder_flush(decoder, samples);
	{
		unsigned i, c;

		for (i = 0; i < XMA_DECODER_DELAY; i++, produced++)
		{
			if (produced < XMA_DECODER_DELAY || produced - XMA_DECODER_DELAY >= capacity)
				continue;
			for (c = 0; c < channels; c++)
				out[c * capacity + produced - XMA_DECODER_DELAY] = samples[c * XMA_SAMPLES_PER_FRAME + i];
		}
	}
full:
	h3s_aligned_free(decoder);
	return produced > XMA_DECODER_DELAY ? (long)(produced - XMA_DECODER_DELAY) : 0;
}

/* a mono or stereo sound: its only stream */
EXPORT long h3s_decode(const unsigned char *data, const unsigned *sizes, unsigned chunk_count, unsigned rate, unsigned channels,
	float *out, unsigned long capacity)
{
	return h3s_decode_stream(data, sizes, chunk_count, rate, channels, 0, out, capacity);
}

/* a quad (streams 2: front, rear) or 5.1 sound (streams 3: front, centre and LFE, rear) folded to stereo, as the
   console's stereo output folds its six channels (xaudio_engine.cpp: the centre and the rear at -3 dB into each side,
   the LFE left out); scaled down only where the sum would clip. out: 2 x capacity floats, planar. Returns the samples
   per channel (the longest stream's), or -1 when the front stream does not decode. */
EXPORT long h3s_decode_folded(const unsigned char *data, const unsigned *sizes, unsigned chunk_count, unsigned rate,
	unsigned streams, float *out, unsigned long capacity)
{
	float *part = (float *)malloc(2 * capacity * sizeof(float)), peak = 0.0f;
	long got = -1, n;
	unsigned s;
	unsigned long i;

	if (!part)
		return -1;
	memset(out, 0, 2 * capacity * sizeof(float));
	for (s = 0; s < streams; s++)
	{
		const int centre = streams == 3 && s == 1;
		const float gain = s == 0 ? 1.0f : 0.70710678f;

		memset(part, 0, 2 * capacity * sizeof(float));
		n = h3s_decode_stream(data, sizes, chunk_count, rate, 2, s, part, capacity);
		if (n <= 0)
		{
			if (s == 0)
				break;
			continue;
		}
		if (n > got)
			got = n;
		for (i = 0; i < (unsigned long)n; i++)
		{
			out[i] += gain * part[i];
			out[capacity + i] += gain * part[centre ? i : capacity + i];
		}
	}
	free(part);
	for (i = 0; got > 0 && i < (unsigned long)got; i++)
	{
		float a = fabsf(out[i]), b = fabsf(out[capacity + i]);
		peak = a > peak ? a : peak;
		peak = b > peak ? b : peak;
	}
	if (peak > 1.0f)
		for (i = 0; i < (unsigned long)got; i++)
		{
			out[i] *= 0.999f / peak;
			out[capacity + i] *= 0.999f / peak;
		}
	return got;
}

/* frames XMA frames hold in one chunk's data (stream 0): its sample count is this x 512 */
EXPORT long h3s_frame_count(const unsigned char *data, unsigned bytes)
{
	xma_cursor cursor;
	long frames = 0;

	xma_cursor_init(&cursor, data, bytes, 0);
	while (xma_cursor_skip_frame(&cursor) != 0)
		frames++;
	return frames;
}

static double sinc(double x)
{
	return fabs(x) < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x);
}

/* in: count samples (one channel) at rate_in; out: as many as fit at rate_out (returns that count). The filter's
   taps for 1024 fractional positions are worked out once a call. */
#define TAPS 16
#define PHASES 1024
/* what a sound has over a frequency: the loudest 50 ms of that against the loudest 50 ms of the whole, as a ratio of
their energies (an eighth order Butterworth high pass; windows every 25 ms) */
EXPORT double h3s_treble(const float *in, long count, double rate, double from)
{
	static const double q[4] = { 0.50979558, 0.60134489, 0.89997622, 2.5629154 };
	double b[4], a1[4], a2[4], z1[4] = { 0 }, z2[4] = { 0 };
	double w = 2.0 * M_PI * from / rate, all = 0.0, high = 0.0, all_before = 0.0, high_before = 0.0, all_most = 0.0, high_most = 0.0;
	long n, hop = (long)(rate * 0.025);
	int k;

	if (from >= rate / 2.0 || hop < 1)
		return 0.0;
	for (k = 0; k < 4; k++)
	{
		double alpha = sin(w) / (2.0 * q[k]), a0 = 1.0 + alpha;

		b[k] = (1.0 + cos(w)) / 2.0 / a0;
		a1[k] = -2.0 * cos(w) / a0;
		a2[k] = (1.0 - alpha) / a0;
	}
	for (n = 0; n < count; n++)
	{
		double x = in[n];

		all += x * x;
		for (k = 0; k < 4; k++)
		{
			double y = b[k] * x + z1[k];

			z1[k] = -2.0 * b[k] * x - a1[k] * y + z2[k];
			z2[k] = b[k] * x - a2[k] * y;
			x = y;
		}
		high += x * x;
		if ((n + 1) % hop == 0 || n + 1 == count)
		{
			all_most = all + all_before > all_most ? all + all_before : all_most;
			high_most = high + high_before > high_most ? high + high_before : high_most;
			all_before = all;
			high_before = high;
			all = high = 0.0;
		}
	}
	return all_most > 0.0 ? high_most / all_most : 0.0;
}

EXPORT long h3s_resample(const float *in, long count, double rate_in, double rate_out, float *out, long capacity)
{
	static float table[PHASES + 1][2 * TAPS];
	double ratio = rate_out / rate_in, cutoff = ratio < 1.0 ? ratio * 0.95 : 0.95;
	long n, produced = (long)floor((double)count * ratio);
	int p, k;

	for (p = 0; p <= PHASES; p++)
	{
		double fraction = (double)p / PHASES, weight = 0.0;

		for (k = 0; k < 2 * TAPS; k++)
		{
			double x = fraction + (double)(TAPS - 1 - k); /* tap k is input centre - TAPS + 1 + k */
			double w = sinc(x * cutoff) * cutoff * (0.5 + 0.5 * cos(M_PI * x / (double)TAPS)); /* Hann window */

			table[p][k] = (float)w;
			weight += w;
		}
		for (k = 0; k < 2 * TAPS; k++)
			table[p][k] = (float)(table[p][k] / weight); /* the taps' sum: exactly 1 at DC */
	}
	if (produced > capacity)
		produced = capacity;
	for (n = 0; n < produced; n++)
	{
		double at = (double)n / ratio;
		long centre = (long)floor(at), first = centre - TAPS + 1;
		const float *w = table[(int)((at - (double)centre) * PHASES + 0.5)];
		double sum = 0.0;

		for (k = 0; k < 2 * TAPS; k++)
		{
			long i = first + k;

			if (i >= 0 && i < count)
				sum += (double)w[k] * in[i];
		}
		out[n] = (float)sum;
	}
	return produced;
}

/* A line as it sounds over the radio, in place, at 48 kHz: the game's radio effect (sound_xaudio_xenon.cpp,
c_xaudio_reverb_voice_effect with the settings its environment voice is made with), sample by sample: brought to an even
level (a 5 ms average) for a curve that bends its peaks, the line's own level given back, 1.6 times; then its equalizer
(radio_qn, sdk/audio/waves_bypass.c: low cut 1037 Hz, a bell of 3 dB at 2327 Hz, high cut 5301 Hz). */
EXPORT void h3s_radio(float *samples, long count)
{
	static const double band[3][3] = { { 4, 1037.0, 0.0 }, { 0, 2327.0, 2.7 }, { 3, 5301.0, 0.0 } };
	const double x = -0.33, y = 0.54, z = 0.54, knee = 0.88, most = 1.26, level = 0.57;
	const double below = x * x * x * x - (x * x * x * 3 + x * z * 8) - x * z * z * 8 - x * x * x * z * 3 +
		((z * 2 + 11) * z + 2) * x * x + z * z * 6;
	const double c4 = (y * 3 + (y * z * 3 + (x * 4 - z * 3 - 3) - x * y * 4)) / below * -0.5;
	const double c3 = (x * x * 3 + (y * z * 2 + (y * z * z * 2 - z * z * 2) - z * 2 - x * x * y * 3) + y * 2 - 2) / below;
	const double c2 = (x * 9 + (y * z * 8 + (x * z * 9 + ((y * 8 - 8) * z * z - x * y * z * 9) - z * 8) - x * y * 9) - 8 +
		y * 8) / below * x * -0.5;
	const double c1 = ((z * 2 + 2) * x * x * y * z + ((y * 2 + x * x * y) * x * x + (x * x * z * 9 - x * z * z * 8) -
		x * x * x * y * 3) - x * x * x * y * z * 3 - x * z * 8 + z * z * 6) / below;
	double before[256] = { 0 }, after[256] = { 0 }, sum_before = 0.0, sum_after = 0.0;
	long n;
	int k;

	for (n = 0; n < count; n++)
	{
		const int at = (int)(n & 255);
		double sample = samples[n], size, bent, average, now;

		sum_before += fabs(sample) - before[at];
		before[at] = fabs(sample);
		average = sum_before / 256.0;
		size = fabs(level / (average + 0.0001) * sample);
		bent = ((c4 * size + c3) * size + c2) * size * size + c1 * size;
		bent = bent > most ? most : bent;
		sample *= size > 0.0 ? (knee + 1.0) * bent / size : 0.0;
		sum_after += fabs(sample) - after[at];
		after[at] = fabs(sample);
		now = sum_after / 256.0;
		samples[n] = (float)(now > 1e-9 ? sample * average / now * 1.6 : 0.0);
	}
	for (k = 0; k < 3; k++)
	{
		const double w = 2.0 * M_PI * band[k][1] / 48000.0, s = sin(w), c = cos(w);
		double b0, b1, b2, a0, a1 = -2.0 * c, a2, x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0;

		if (band[k][0] == 0.0)
		{
			const double a = pow(10.0, 3.0 / 40.0), alpha = s / (2.0 * band[k][2]);

			b0 = 1.0 + alpha * a, b1 = a1, b2 = 1.0 - alpha * a, a0 = 1.0 + alpha / a, a2 = 1.0 - alpha / a;
		}
		else
		{
			const double alpha = s * sqrt(0.5);

			b0 = b2 = band[k][0] == 3.0 ? (1.0 - c) * 0.5 : (1.0 + c) * 0.5;
			b1 = band[k][0] == 3.0 ? 2.0 * b0 : -2.0 * b0;
			a0 = 1.0 + alpha, a2 = 1.0 - alpha;
		}
		for (n = 0; n < count; n++)
		{
			const double in = samples[n], out = (b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2) / a0;

			x2 = x1, x1 = in, y2 = y1, y1 = out;
			samples[n] = (float)out;
		}
	}
}

static const int step_table[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
	32767 };
static const int index_table[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

/* the decoder's one step (nx_sound.c has the same) */
static int adpcm_step(int *predictor, int *index, int code)
{
	int step = step_table[*index], diff = step >> 3;

	if (code & 4)
		diff += step;
	if (code & 2)
		diff += step >> 1;
	if (code & 1)
		diff += step >> 2;
	*predictor += (code & 8) ? -diff : diff;
	if (*predictor > 32767)
		*predictor = 32767;
	if (*predictor < -32768)
		*predictor = -32768;
	*index += index_table[code];
	if (*index < 0)
		*index = 0;
	if (*index > 88)
		*index = 88;
	return *predictor;
}

/* in: planar floats (channels x stride), frames of them; out: (frames + 63) / 64 blocks of 36 bytes a channel.
   Returns the bytes written. Each code is the one of the 16 whose decoded sample is nearest the input. */
EXPORT long h3s_adpcm(const float *in, long stride, unsigned channels, long frames, unsigned char *out)
{
	int predictor[2] = { 0, 0 }, index[2] = { 0, 0 };
	long block, written = 0, blocks = (frames + 63) / 64;
	unsigned c;

	for (block = 0; block < blocks; block++)
	{
		for (c = 0; c < channels; c++)
		{
			unsigned char *header = out + written;
			int i;

			header[0] = (unsigned char)(predictor[c] & 0xFF);
			header[1] = (unsigned char)((predictor[c] >> 8) & 0xFF);
			header[2] = (unsigned char)index[c];
			header[3] = 0;
			memset(header + 4, 0, 32);
			for (i = 0; i < 64; i++)
			{
				long at = block * 64 + i;
				float value = at < frames ? in[c * stride + at] : 0.0f;
				int target = (int)lrintf(value * 32767.0f), best = 0, best_error = 0x7FFFFFFF, code;

				if (target > 32767)
					target = 32767;
				if (target < -32768)
					target = -32768;
				for (code = 0; code < 16; code++)
				{
					int p = predictor[c], x = index[c], error;

					adpcm_step(&p, &x, code);
					error = abs(p - target);
					if (error < best_error)
					{
						best_error = error;
						best = code;
					}
				}
				adpcm_step(&predictor[c], &index[c], best);
				header[4 + i / 2] |= (unsigned char)(i & 1 ? best << 4 : best);
			}
			written += 36;
		}
	}
	return written;
}

/* the console's decoder, for the tool's own check: blocks back to planar floats */
EXPORT long h3s_adpcm_decode(const unsigned char *in, unsigned channels, long frames, float *out, long stride)
{
	long block, blocks = (frames + 63) / 64, read = 0;
	unsigned c;

	for (block = 0; block < blocks; block++)
	{
		for (c = 0; c < channels; c++)
		{
			const unsigned char *header = in + read;
			int predictor = (int16_t)(header[0] | header[1] << 8), index = header[2], i;

			for (i = 0; i < 64; i++)
			{
				long at = block * 64 + i;
				int code = (header[4 + i / 2] >> (i & 1 ? 4 : 0)) & 15;
				int value = adpcm_step(&predictor, &index, code);

				if (at < frames)
					out[c * stride + at] = (float)value / 32767.0f;
			}
			read += 36;
		}
	}
	return read;
}
