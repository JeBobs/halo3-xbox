/* Raw deflate (RFC 1951) from memory to memory. Codes up to ten bits are looked up, longer ones counted out. The input may
be read 4 bytes past its end, the output is never written past its own. Returns the bytes put out, or 0xFFFFFFFF. */
#pragma once

struct inflate_table { unsigned short fast[1024], count[16], symbol[288]; };

static bool inflate_build(inflate_table *t, const unsigned char *length, int symbols)
{
	unsigned short offset[16], next[16]; int left = 1, code = 0;
	memset(t->fast, 0, sizeof(t->fast)); memset(t->count, 0, sizeof(t->count));
	for (int i = 0; i < symbols; i++) t->count[length[i]]++;
	t->count[0] = 0; offset[1] = 0;
	for (int i = 1; i < 16; i++) { left = left * 2 - t->count[i]; if (left < 0) return false; }
	for (int i = 1; i < 15; i++) offset[i + 1] = (unsigned short)(offset[i] + t->count[i]);
	for (int i = 1; i < 16; i++) code = (code + t->count[i - 1]) << 1, next[i] = (unsigned short)code;
	for (int i = 0; i < symbols; i++)
	{
		const int n = length[i]; if (!n) continue;
		t->symbol[offset[n]++] = (unsigned short)i;
		unsigned c = next[n]++, r = 0;
		if (n > 10) continue;
		for (int b = 0; b < n; b++) r = r << 1 | (c >> b & 1);
		for (; r < 1024; r += 1U << n) t->fast[r] = (unsigned short)(i << 4 | n);
	}
	return true;
}
static unsigned long inflate_raw(const unsigned char *in, unsigned long in_size, unsigned char *out, unsigned long out_size)
{
	static const unsigned short length_base[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
	static const unsigned char length_more[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
	static const unsigned short far_base[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
	static const unsigned char far_more[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
	static const unsigned char order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
	static const unsigned long BAD = 0xFFFFFFFFUL;
	inflate_table codes, fars; unsigned char lengths[320];
	const unsigned char *const end = in + in_size; unsigned char *p = out, *const out_end = out + out_size;
	unsigned long bits = 0; int have = 0;
	/* (24 to 31 bits after it: a code and its extra bits; past the end what is read is not used, or is found out below) */
	#define MORE() do { if (in <= end) { unsigned long w; memcpy(&w, in, 4); bits |= w << have; } in += (31 - have) >> 3; have |= 24; } while (0)
	#define DROP(n) (bits >>= (n), have -= (n))
	#define DECODE(t, s) do { s = (t).fast[bits & 1023]; if (s) { DROP(s & 15); s >>= 4; } else { \
		int code = 0, first = 0, index = 0, n = 1; for (; n < 16; n++) { code |= bits >> (n - 1) & 1; const int c = (t).count[n]; \
		if (code - c < first) { s = (t).symbol[index + code - first]; break; } index += c; first = (first + c) << 1; code <<= 1; } \
		if (n == 16) return BAD; DROP(n); } } while (0)
	for (int last = 0; !last;)
	{
		MORE(); last = bits & 1; const int kind = bits >> 1 & 3; DROP(3);
		if (kind == 3) return BAD;
		if (!kind)
		{
			DROP(have & 7); in -= have >> 3; bits = 0; have = 0;
			if (in + 4 > end) return BAD;
			const unsigned long n = in[0] | in[1] << 8; if ((n ^ (in[2] | in[3] << 8)) != 0xFFFF) return BAD;
			in += 4; if (n > (unsigned long)(end - in) || n > (unsigned long)(out_end - p)) return BAD;
			memcpy(p, in, n); p += n; in += n; continue;
		}
		if (kind == 1)
		{
			memset(lengths, 8, 144); memset(lengths + 144, 9, 112); memset(lengths + 256, 7, 24); memset(lengths + 280, 8, 8);
			inflate_build(&codes, lengths, 288); memset(lengths, 5, 30); inflate_build(&fars, lengths, 30);
		}
		else
		{
			const int n = (bits & 31) + 257, d = (bits >> 5 & 31) + 1, k = (bits >> 10 & 15) + 4; DROP(14);
			if (n > 286 || d > 30) return BAD;
			memset(lengths, 0, 19);
			for (int i = 0; i < k; i++) { MORE(); lengths[order[i]] = bits & 7; DROP(3); }
			if (!inflate_build(&codes, lengths, 19)) return BAD;
			for (int i = 0; i < n + d;)
			{
				int s, repeat, value = 0; MORE(); DECODE(codes, s);
				if (s < 16) { lengths[i++] = (unsigned char)s; continue; }
				if (s == 16) { if (!i) return BAD; value = lengths[i - 1]; repeat = 3 + (bits & 3); DROP(2); }
				else if (s == 17) { repeat = 3 + (bits & 7); DROP(3); }
				else { repeat = 11 + (bits & 127); DROP(7); }
				if (i + repeat > n + d || in > end + 8) return BAD;
				while (repeat--) lengths[i++] = (unsigned char)value;
			}
			if (!inflate_build(&fars, lengths + n, d) || !inflate_build(&codes, lengths, n)) return BAD;
		}
		for (;;)
		{
			int s; MORE(); if (in > end + 8) return BAD;
			DECODE(codes, s);
			if (s < 256) { if (p == out_end) return BAD; *p++ = (unsigned char)s; continue; }
			if (s == 256) break;
			if ((s -= 257) > 28) return BAD;
			unsigned long n = length_base[s] + (bits & ((1UL << length_more[s]) - 1)); DROP(length_more[s]);
			MORE(); DECODE(fars, s); if (s > 29) return BAD;
			MORE(); const unsigned long far_ = far_base[s] + (bits & ((1UL << far_more[s]) - 1)); DROP(far_more[s]);
			if (far_ > (unsigned long)(p - out) || n > (unsigned long)(out_end - p)) return BAD;
			const unsigned char *q = p - far_;
			if (far_ >= 4) for (; n >= 4; n -= 4, p += 4, q += 4) memcpy(p, q, 4);
			while (n--) *p++ = *q++;
		}
	}
	return in - (have >> 3) > end ? BAD : (unsigned long)(p - out);
	#undef MORE
	#undef DROP
	#undef DECODE
}
