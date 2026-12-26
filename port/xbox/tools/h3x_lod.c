/* h3x_lod.c: fewer triangles for a mesh seen from far (h3x_lod.py, which builds this as a library).

A vertex is only ever moved onto a neighbour, with everything at its place, so nothing opens. What a move costs is a
distance: how far the surface, and every line where the material, the texture or the shading breaks, then lies from
where the place was, on top of what the places that went there before have cost. So the limit is how far a level may be
from the mesh, in the mesh's own units.

A level is a list of indices, nearly all over the mesh's own vertices. A face whose corner moves takes the vertex at the
new place that suits it: how far its texture slips there and how much its shading turns count too (looks()). Where the
face does not reach the new place itself (over a hard edge, or a seam of the texture) and nothing there suits it, the
level gets a vertex of its own: the new place, with the face's normal and its texture carried on. A move that would turn
over a triangle wider than the limit, or change its bones, is not made. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT
#endif

typedef struct { double x, y, z; } vec;
typedef struct { unsigned from, to; double cost; } move;
typedef struct { unsigned from, to; int pass; } verdict;

static vec sub(vec a, vec b) { vec r = { a.x - b.x, a.y - b.y, a.z - b.z }; return r; }
static vec cross(vec a, vec b) { vec r = { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; return r; }
static vec middle(vec a, vec b) { vec r = { (a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2 }; return r; }
static double dot(vec a, vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

/* squared distances: from a point to a line's piece, and to a triangle */
static double to_line(vec p, vec a, vec b)
{
	const vec e = sub(b, a), d = sub(p, a);
	const double length = dot(e, e);
	double t = length > 0 ? dot(d, e) / length : 0;
	vec off;

	t = t < 0 ? 0 : t > 1 ? 1 : t;
	off.x = d.x - t * e.x, off.y = d.y - t * e.y, off.z = d.z - t * e.z;
	return dot(off, off);
}

static double to_triangle(vec p, vec a, vec b, vec c)
{
	const vec e = sub(b, a), f = sub(c, a), d = sub(p, a), n = cross(e, f);
	const double area = dot(n, n);

	if (area > 0)
	{
		const double s = dot(cross(d, f), n), t = dot(cross(e, d), n), up = dot(d, n);

		if (s >= 0 && t >= 0 && s + t <= area)
			return up * up / area;
	}
	return fmin(to_line(p, a, b), fmin(to_line(p, b, c), to_line(p, a, c)));
}

/* the square of a triangle's height over its longest side */
static double width_squared(vec a, vec b, vec c)
{
	const vec e = sub(b, a), f = sub(c, a), g = sub(c, b), n = cross(e, f);
	const double longest = fmax(dot(g, g), fmax(dot(e, e), dot(f, f)));

	return longest > 0 ? dot(n, n) / longest : 0;
}

/* What the triangle (moved, a, b: its corners after the move; uv: its texture coordinates before it) loses to the eye when
its moved corner takes a vertex of texture coordinates uv_to and normal n_to instead of its own (n_from): how far the
texture slips there, plus the turn of the normal times the triangle's width; never more than that width. */
static double looks(vec from, vec to, vec a, vec b, const float *uv_from, const float *uv_a, const float *uv_b,
	const float *uv_to, vec n_from, vec n_to)
{
	const vec e1 = sub(a, from), e2 = sub(b, from);
	const double width = sqrt(width_squared(to, a, b));
	const double u1 = uv_a[0] - uv_from[0], v1 = uv_a[1] - uv_from[1], u2 = uv_b[0] - uv_from[0], v2 = uv_b[1] - uv_from[1];
	const double u = uv_to[0] - uv_from[0], v = uv_to[1] - uv_from[1], area = u1 * v2 - u2 * v1;
	double lost = width * (1 - dot(n_from, n_to));

	if (fabs(area) > 1e-12)
	{
		/* where on the old triangle's plane the new coordinates lie */
		const double s = (u * v2 - u2 * v) / area, t = (u1 * v - u * v1) / area;
		const vec slip = { from.x + s * e1.x + t * e2.x - to.x, from.y + s * e1.y + t * e2.y - to.y, from.z + s * e1.z + t * e2.z - to.z };

		lost += sqrt(dot(slip, slip));
	}
	else if (u != 0 || v != 0)
		lost = width;
	return lost < width ? lost : width;
}

static int by_cost(const void *a, const void *b)
{
	const move *x = a, *y = b;

	if (x->cost != y->cost)
		return x->cost < y->cost ? -1 : 1;
	return x->from != y->from ? (x->from < y->from ? -1 : 1) : x->to < y->to ? -1 : x->to > y->to;
}

/* where the word on a move that was turned down is, or would go (the table is never more than half full) */
static verdict *find(verdict *table, unsigned size, unsigned from, unsigned to)
{
	unsigned at = (from * 0x9E3779B1u ^ to * 0x85EBCA6Bu) & (size - 1);

	while (table[at].pass && (table[at].from != from || table[at].to != to))
		at = (at + 1) & (size - 1);
	return &table[at];
}

static int turn_down(verdict *table, unsigned size, unsigned from, unsigned to, int pass)
{
	verdict *word = find(table, size, from, to);
	const int is_new = !word->pass;

	word->from = from, word->to = to, word->pass = pass;
	return is_new;
}

static int compare_place(const float *p, unsigned a, unsigned b)
{
	return memcmp(p + 3 * a, p + 3 * b, 3 * sizeof(float));
}

static const float *sort_places;
static int by_place(const void *a, const void *b)
{
	const unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
	const int order = compare_place(sort_places, x, y);

	return order ? order : x < y ? -1 : x > y;
}

#define CACHE 16
#define WINDOW 128      /* how many triangles ahead the next one is looked for */
#define LINES 32
#define SWEEP 4         /* a broken line may sweep this many squares of the limit */
#define LOOKS 0.5       /* a texture may slip, inside the surface, twice as far as its edge */
#define WEIGHT 0.35     /* of the bones' weights that may lie on others (h3x_reduce.py's) */
#define TURNED 0.25     /* of the limit: a sliver thinner than this may turn over */

/* a part's triangles in an order that finds the last vertices still in the graphics chip's cache */
static void order_triangles(unsigned *triangles, int count)
{
	unsigned cache[CACHE];
	int at = 0, i, j, k;

	for (i = 0; i < CACHE; i++)
		cache[i] = 0xFFFFFFFF;
	/* (the triangles are still in the mesh's own order: what is near is near) */
	for (i = 0; i < count; i++)
	{
		int best = -1, best_hits = -1;

		for (j = i; j < count && j < i + WINDOW && best_hits < 3; j++)
		{
			int hits = 0;

			for (k = 0; k < CACHE; k++)
				hits += cache[k] == triangles[3 * j] || cache[k] == triangles[3 * j + 1] || cache[k] == triangles[3 * j + 2];
			if (hits > best_hits)
				best_hits = hits, best = j;
		}
		{
			const unsigned t[3] = { triangles[3 * best], triangles[3 * best + 1], triangles[3 * best + 2] };

			memmove(triangles + 3 * i + 3, triangles + 3 * i, 3 * sizeof(unsigned) * (best - i));
			memcpy(triangles + 3 * i, t, sizeof(t));
			for (k = 0; k < 3; k++)
			{
				for (j = 0; j < CACHE && cache[j] != t[k]; j++)
					;
				if (j == CACHE)
					cache[at++ % CACHE] = t[k];
			}
		}
	}
}

/* how much of a vertex' weight lies on bones the other has not, or has less on (4 nodes, then their 4 weights) */
static double other_bones(const unsigned char *a, const unsigned char *b)
{
	int i, j, apart = 0, whole = 0;

	for (i = 0; i < 4; i++)
	{
		int there = 0, here = 0;

		for (j = 0; j < 4; j++)
			there += b[j] == a[i] ? b[4 + j] : 0, here += a[j] == a[i] ? a[4 + j] : 0;
		whole += a[4 + i];
		/* (a node named twice counts once) */
		for (j = 0; j < i && a[j] != a[i]; j++)
			;
		if (j == i && here > there)
			apart += here - there;
	}
	return whole ? (double)apart / whole : 0;
}

/* whether every part with vertex w at the one place has vertex c at the other: it brings no part a bone it has not */
static int same_parts(const unsigned *triangles, const unsigned char *materials, const unsigned *users, int count, unsigned w,
	const unsigned *there, int there_count, unsigned c)
{
	int i, j;

	for (i = 0; i < count; i++)
	{
		const unsigned *t = triangles + 3 * users[i];

		if (t[0] != w && t[1] != w && t[2] != w)
			continue;
		for (j = 0; j < there_count; j++)
		{
			const unsigned *o = triangles + 3 * there[j];

			if (materials[there[j]] == materials[users[i]] && (o[0] == c || o[1] == c || o[2] == c))
				break;
		}
		if (j == there_count)
			return 0;
	}
	return 1;
}

/* the triangles, part after part */
static void write_level(const unsigned *triangles, const unsigned char *materials, int triangle_count, unsigned *to, unsigned *counts)
{
	int part, i;

	for (part = 0; part < 256; part++)
	{
		counts[part] = 0;
		for (i = 0; i < triangle_count; i++)
			if (materials[i] == part)
				memcpy(to + 3 * counts[part]++, triangles + 3 * i, 3 * sizeof(unsigned));
		order_triangles(to, counts[part]);
		to += 3 * counts[part];
	}
}

static double part_of(unsigned word, int shift, int bits)
{
	const int value = word >> shift & ((1 << bits) - 1), half = 1 << (bits - 1);

	return (double)(value >= half ? value - 2 * half : value) / (half - 1);
}

#define BE16(p) ((unsigned)(p)[0] << 8 | (p)[1])
#define BE32(p) (BE16(p) << 16 | BE16((p) + 2))

/* A mesh's levels. vertices: given retail ones of stride bytes (big-endian: position 4 x 16 bits, texture coordinates
2 x 16, a DHenN3 normal at 12; the bones and their weights, 8 bytes at 24, if stride is 32), and room for extra more;
bounds: the position's least and greatest x, y and z; triangles and materials (the number of its part) are used up.
Level l is at most limits[l] (rising) from the mesh. levels (3 * triangle_count indices a level) gets its triangles part
after part, counts (256 a level) how many each part has. Returns the count of vertices with the levels' own (written
behind the given ones), or -1 without memory. */
EXPORT int h3x_lod_levels(unsigned char *vertices, int stride, int given, int extra, const double *bounds, unsigned *triangles,
	unsigned char *materials, int triangle_count, const double *limits, int level_count, unsigned *levels, unsigned *counts)
{
	const int capacity = given + extra, all = triangle_count;
	int vertex_count = given, level = 0;
	double limit = limits[0];
	float *positions = malloc(sizeof(float) * 3 * (capacity + 1)), *normals = malloc(sizeof(float) * 3 * (capacity + 1));
	float *uvs = malloc(sizeof(float) * 2 * (capacity + 1));
	unsigned *sources = malloc(sizeof(unsigned) * (capacity + 1));
	unsigned *sorted = malloc(sizeof(unsigned) * (capacity + 1)), *place = malloc(sizeof(unsigned) * (capacity + 1));
	unsigned *first = malloc(sizeof(unsigned) * (capacity + 2)), *users = malloc(sizeof(unsigned) * (3 * triangle_count + 1));
	unsigned *becomes = malloc(sizeof(unsigned) * (capacity + 1));
	unsigned char *busy = malloc(capacity + 1), *breaks = malloc(3 * triangle_count + 1);
	double *gone = calloc(capacity + 1, sizeof(double));     /* how far what went to a place is from where it was */
	move *moves = malloc(sizeof(move) * (6 * triangle_count + 1));
	/* the moves turned down, with the pass; and the last pass each place's triangles changed in: nothing is asked twice */
	unsigned table_size = 1024, table_used = 0;
	verdict *turned_down;
	int *changed = calloc(capacity + 1, sizeof(int));
	int i, k, pass, result = -1;

	/* (a pass asks for 6 a triangle at most) */
	while (table_size < 32u * triangle_count)
		table_size *= 2;
	turned_down = calloc(table_size, sizeof(verdict));

	if (!positions || !normals || !uvs || !sources || !sorted || !place || !first || !users || !becomes || !busy || !breaks || !gone || !moves || !changed || !turned_down)
		goto done;
#define AT(v) ((vec){ positions[3 * (v)], positions[3 * (v) + 1], positions[3 * (v) + 2] })
#define NORMAL(v) ((vec){ normals[3 * (v)], normals[3 * (v) + 1], normals[3 * (v) + 2] })
	for (i = 0; i < given; i++)
	{
		const unsigned char *v = vertices + stride * i;
		const unsigned normal = BE32(v + 12);

		for (k = 0; k < 3; k++)
			positions[3 * i + k] = (float)(bounds[2 * k] + (bounds[2 * k + 1] - bounds[2 * k]) * (BE16(v + 2 * k) / 65535.0));
		uvs[2 * i] = BE16(v + 8) / 65535.0f, uvs[2 * i + 1] = BE16(v + 10) / 65535.0f;
		normals[3 * i] = (float)part_of(normal, 0, 10), normals[3 * i + 1] = (float)part_of(normal, 10, 11);
		normals[3 * i + 2] = (float)part_of(normal, 21, 11);
		sources[i] = sorted[i] = i;
	}
	/* place: the first vertex at the same point */
	sort_places = positions;
	qsort(sorted, given, sizeof(unsigned), by_place);
	for (i = 0; i < given; i++)
		place[sorted[i]] = i && !compare_place(positions, sorted[i], sorted[i - 1]) ? place[sorted[i - 1]] : sorted[i];
	for (pass = 1; ; pass++)
	{
		int move_count = 0, made = 0, left = 0;

		if (table_used > table_size / 4)
			memset(turned_down, 0, table_size * sizeof(verdict)), table_used = 0;
		/* the triangles at each place */
		memset(first, 0, sizeof(unsigned) * (vertex_count + 2));
		for (i = 0; i < 3 * triangle_count; i++)
			first[place[triangles[i]] + 2]++;
		for (i = 0; i < vertex_count; i++)
			first[i + 2] += first[i + 1];
		for (i = 0; i < 3 * triangle_count; i++)
			users[first[place[triangles[i]] + 1]++] = i / 3;
		/* the edges: whether something breaks there (a border, or the two sides' vertices or materials differ) */
		for (i = 0; i < 3 * triangle_count; i++)
		{
			const unsigned *t = triangles + i / 3 * 3, v = t[i % 3], w = t[(i + 1) % 3];
			int with = 0, same = 0;
			unsigned u;

			for (u = first[place[v]]; u < first[place[v] + 1]; u++)
			{
				const unsigned *o = triangles + 3 * users[u];
				int j;

				for (j = 0; j < 3; j++)
					if (place[o[j]] == place[w] && place[o[(j + 1) % 3]] == place[v])
						with++, same += o[j] == w && o[(j + 1) % 3] == v && materials[users[u]] == materials[i / 3];
			}
			breaks[i] = with != 1 || !same;
			/* both ways along it (met twice, unless it is a border) */
			if (with == 0 || place[v] < place[w])
			{
				moves[move_count].from = place[v], moves[move_count++].to = place[w];
				moves[move_count].from = place[w], moves[move_count++].to = place[v];
			}
		}
		/* what each would cost */
		for (i = k = 0; i < move_count; i++)
		{
			const unsigned from = moves[i].from, to = moves[i].to;
			const vec p = AT(from), q = AT(to), step = sub(q, p);
			double surface = dot(step, step), line = 0;
			vec ends[LINES], there[LINES];
			int end_count = 0, there_count = 0, j;
			unsigned u;
			verdict *word = find(turned_down, table_size, from, to);

			if (word->pass > changed[from] && word->pass > changed[to])
				continue;

			/* the surface that will be there: what both have, less what has both; and the broken lines of either */
			for (u = first[from]; u < first[from + 1]; u++)
			{
				const unsigned *t = triangles + 3 * users[u];
				const int mine = place[t[0]] == from ? 0 : place[t[1]] == from ? 1 : 2;
				const unsigned a = t[(mine + 1) % 3], b = t[(mine + 2) % 3];

				if (place[a] != to && place[b] != to)
					surface = fmin(surface, to_triangle(p, q, AT(a), AT(b)));
				if (breaks[3 * users[u] + mine] && place[a] != to && end_count < LINES)
					ends[end_count++] = AT(a);
				if (breaks[3 * users[u] + (mine + 2) % 3] && place[b] != to && end_count < LINES)
					ends[end_count++] = AT(b);
			}
			for (u = first[to]; u < first[to + 1]; u++)
			{
				const unsigned *t = triangles + 3 * users[u];
				const int mine = place[t[0]] == to ? 0 : place[t[1]] == to ? 1 : 2;
				const unsigned a = t[(mine + 1) % 3], b = t[(mine + 2) % 3];

				if (place[a] != from && place[b] != from)
					surface = fmin(surface, to_triangle(p, q, AT(a), AT(b)));
				if (breaks[3 * users[u] + mine] && place[a] != from && there_count < LINES)
					there[there_count++] = AT(a);
				if (breaks[3 * users[u] + (mine + 2) % 3] && place[b] != from && there_count < LINES)
					there[there_count++] = AT(b);
			}
			/* a line from the place to an end will come from the new place: how far its middle, and the place, are from the
			lines there will be, and the new ones from those that were */
			for (j = -1; j < end_count; j++)
			{
				const vec old = j < 0 ? p : middle(p, ends[j]), new = j < 0 ? q : middle(q, ends[j]);
				double to_new = end_count ? 1e30 : 0, to_old = to_new;
				int n;

				for (n = 0; n < end_count; n++)
					to_new = fmin(to_new, to_line(old, q, ends[n])), to_old = fmin(to_old, to_line(new, p, ends[n]));
				for (n = 0; n < there_count; n++)
					to_new = fmin(to_new, to_line(old, q, there[n])), to_old = fmin(to_old, to_line(new, q, there[n]));
				line = fmax(line, fmax(to_new, to_old));
				/* what the line sweeps on its way: a seam that moves shows more than a notch as deep */
				if (j >= 0)
				{
					const vec swept = cross(step, sub(ends[j], p));

					line = fmax(line, dot(swept, swept) / (4 * SWEEP * SWEEP * limit * limit));
				}
			}
			moves[k] = moves[i];
			moves[k].cost = gone[from] + sqrt(fmax(surface, line));
			if (moves[k].cost <= limit)
				k++;
			else
				table_used += turn_down(turned_down, table_size, from, to, pass);
		}
		move_count = k;
		qsort(moves, move_count, sizeof(move), by_cost);
		memset(busy, 0, capacity);
		for (i = 0; i < vertex_count; i++)
			becomes[i] = i;
		/* the cheapest third of a pass, each among neighbours that have not changed in it */
		for (i = 0; i < move_count && (made == 0 || i < move_count / 3 + 1); i++)
		{
			const unsigned from = moves[i].from, to = moves[i].to;
			unsigned u, w, wedges[64], choices[64], targets[64];
			int count = 0, choice_count = 0, fresh = 0, waits = busy[from] || busy[to], good = !waits, j, c;

			/* the vertices at the new place that are still used, and those at the old one */
			for (u = first[to]; good && u < first[to + 1]; u++)
			{
				const unsigned *t = triangles + 3 * users[u];

				w = place[t[0]] == to ? t[0] : place[t[1]] == to ? t[1] : t[2];
				for (c = 0; c < choice_count && choices[c] != w; c++)
					;
				if (c == choice_count && choice_count < 64)
					choices[choice_count++] = w;
			}
			for (u = first[from]; good && u < first[from + 1]; u++)
			{
				const unsigned *t = triangles + 3 * users[u];
				const int mine = place[t[0]] == from ? 0 : place[t[1]] == from ? 1 : 2;
				const unsigned a = t[(mine + 1) % 3], b = t[(mine + 2) % 3];

				for (j = 0; j < count && wedges[j] != t[mine]; j++)
					;
				waits |= busy[place[a]] || busy[place[b]];
				if (j == 64 || waits)
					good = 0;
				else if (j == count)
					wedges[count++] = t[mine];
				if (good && place[a] != to && place[b] != to)
				{
					const vec before = cross(sub(AT(a), AT(from)), sub(AT(b), AT(from))), after = cross(sub(AT(a), AT(to)), sub(AT(b), AT(to)));

					/* (a sliver may: nobody sees which way it faces) */
					if (dot(before, after) <= 0.5 * sqrt(dot(before, before) * dot(after, after)) &&
						width_squared(AT(to), AT(a), AT(b)) > TURNED * TURNED * limit * limit)
						good = 0;
				}
			}
			for (j = 0; good && j < count; j++)
			{
				double best = -1, widest = -1;
				unsigned main_triangle = 0;
				int carried = 0, reaches = 0;

				w = wedges[j];
				for (c = 0; c < choice_count; c++)
				{
					double lost = 0;
					int touches = 0;

					if (stride >= 32 && (other_bones(vertices + stride * sources[choices[c]] + 24, vertices + stride * sources[w] + 24) > WEIGHT ||
						!same_parts(triangles, materials, users + first[from], first[from + 1] - first[from], w,
							users + first[to], first[to + 1] - first[to], choices[c])))
						continue;
					carried = 1;
					for (u = first[from]; u < first[from + 1]; u++)
					{
						const unsigned *t = triangles + 3 * users[u];
						const int mine = t[0] == w ? 0 : t[1] == w ? 1 : t[2] == w ? 2 : -1;
						const unsigned a = t[(mine + 1) % 3], b = t[(mine + 2) % 3];
						double now;

						if (mine < 0)
							continue;
						touches |= a == choices[c] || b == choices[c];
						if (place[a] == to || place[b] == to)
							continue;
						now = looks(AT(from), AT(to), AT(a), AT(b), uvs + 2 * w, uvs + 2 * a, uvs + 2 * b, uvs + 2 * choices[c],
							NORMAL(w), NORMAL(choices[c]));
						lost = now > lost ? now : lost;
					}
					/* (the face's own vertex there goes before any other's) */
					if (touches > reaches || (touches == reaches && (best < 0 || lost < best)))
						best = lost, targets[j] = choices[c], reaches = touches;
				}
				if (carried && !reaches && best * LOOKS > limit && vertex_count + fresh < capacity)
				{
					/* the widest triangle's texture, carried on to the new place */
					for (u = first[from]; u < first[from + 1]; u++)
					{
						const unsigned *t = triangles + 3 * users[u];
						const vec n = cross(sub(AT(t[1]), AT(t[0])), sub(AT(t[2]), AT(t[0])));

						if ((t[0] == w || t[1] == w || t[2] == w) && dot(n, n) > widest)
							widest = dot(n, n), main_triangle = users[u];
					}
					if (widest > 0)
					{
						const unsigned *t = triangles + 3 * main_triangle;
						const vec o = AT(t[0]), e1 = sub(AT(t[1]), o), e2 = sub(AT(t[2]), o), d = sub(AT(to), o);
						const double a11 = dot(e1, e1), a12 = dot(e1, e2), a22 = dot(e2, e2), b1 = dot(d, e1), b2 = dot(d, e2);
						const double under = a11 * a22 - a12 * a12;
						const unsigned v = vertex_count + fresh;

						if (under > 1e-9 * a11 * a22)
						{
							const double s = (b1 * a22 - b2 * a12) / under, q = (a11 * b2 - a12 * b1) / under;

							for (c = 0; c < 2; c++)
								uvs[2 * v + c] = (float)(uvs[2 * t[0] + c] + s * (uvs[2 * t[1] + c] - uvs[2 * t[0] + c]) +
									q * (uvs[2 * t[2] + c] - uvs[2 * t[0] + c]));
							for (c = 0; c < 3; c++)
								positions[3 * v + c] = positions[3 * to + c], normals[3 * v + c] = normals[3 * w + c];
							place[v] = to;
							gone[v] = 0;
							sources[v] = sources[w];
							/* (the coordinates have to stay within the numbers a vertex can hold) */
							if (uvs[2 * v] >= 0 && uvs[2 * v] <= 1 && uvs[2 * v + 1] >= 0 && uvs[2 * v + 1] <= 1)
								best = 0, targets[j] = v, fresh++;
						}
					}
				}
				if (best < 0 || best * LOOKS > limit)
					good = 0;
			}
			if (!good)
			{
				if (!waits)
					table_used += turn_down(turned_down, table_size, from, to, pass);
				continue;
			}
			for (; fresh; fresh--, vertex_count++)
				becomes[vertex_count] = vertex_count;
			for (j = 0; j < count; j++)
				becomes[wedges[j]] = targets[j];
			for (u = first[from]; u < first[from + 1]; u++)
				for (j = 0; j < 3; j++)
					busy[place[triangles[3 * users[u] + j]]] = 1, changed[place[triangles[3 * users[u] + j]]] = pass;
			gone[to] = fmax(gone[to], moves[i].cost);
			made++;
		}
		if (!made)
		{
			/* the level is done: the next one goes on from it */
			write_level(triangles, materials, triangle_count, levels + 3 * (size_t)all * level, counts + 256 * level);
			if (++level == level_count)
				break;
			limit = limits[level];
			memset(turned_down, 0, table_size * sizeof(verdict)), table_used = 0;
			continue;
		}
		for (i = 0; i < triangle_count; i++)
		{
			const unsigned a = becomes[triangles[3 * i]], b = becomes[triangles[3 * i + 1]], c = becomes[triangles[3 * i + 2]];

			if (place[a] == place[b] || place[b] == place[c] || place[a] == place[c])
				continue;
			triangles[3 * left] = a, triangles[3 * left + 1] = b, triangles[3 * left + 2] = c;
			materials[left++] = materials[i];
		}
		triangle_count = left;
	}
	/* the levels' own vertices that one of them uses, moved together */
	memset(becomes, 0, sizeof(unsigned) * (capacity + 1));
	for (level = 0; level < level_count; level++)
		for (i = 0, k = 0; i < 256; k += 3 * counts[256 * level + i++])
			for (pass = 0; pass < 3 * (int)counts[256 * level + i]; pass++)
				becomes[levels[3 * (size_t)all * level + k + pass]] = 1;
	for (i = result = given; i < vertex_count; i++)
	{
		unsigned char *v = vertices + stride * result;
		unsigned u;

		if (!becomes[i])
			continue;
		memcpy(v, vertices + stride * sources[i], stride);
		memcpy(v, vertices + stride * place[i], 6);
		for (k = 0; k < 2; k++)
			u = (unsigned)(uvs[2 * i + k] * 65535 + 0.5), v[8 + 2 * k] = (unsigned char)(u >> 8), v[9 + 2 * k] = (unsigned char)u;
		becomes[i] = result++;
	}
	for (level = 0; level < level_count; level++)
		for (i = 0; i < 3 * all; i++)
			if (levels[3 * (size_t)all * level + i] >= (unsigned)given && levels[3 * (size_t)all * level + i] < (unsigned)vertex_count)
				levels[3 * (size_t)all * level + i] = becomes[levels[3 * (size_t)all * level + i]];
done:
	free(positions), free(normals), free(uvs), free(sources);
	free(sorted), free(place), free(first), free(users), free(becomes), free(busy), free(breaks), free(gone), free(moves), free(changed), free(turned_down);
	return result;
}
