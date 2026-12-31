/*
XR_LIGHTS.H

The game's dynamic lights (a muzzle's flash, an explosion, plasma, headlights) over the level: the triangles of a part that
one reaches are drawn again, its texture times the light, laid over the frame by XR_BLEND_SCREEN, which is about what the
display shows of two lights' sum. The game's list and its numbers are xr_game.c's (xr_game_lights); people and things take
the lights into their own (render_mesh.cpp, port_xbox_object_add_lights). Included by xr_mesh.c. Nothing of this runs in a
frame without a light.

The Xbox 360 worked out for each pixel (simple_lights.fx) the falling off, 1 / (size + d d) scaled to end at the radius,
the cone, and the cosine. Here two readings of one round texture, by x and y and by z, give exp(-d d / (reach reach)), the
same in every direction, with the reach where the display shows the half of the light; a third, projected, the cone.
ponytail: the cosine is one for a triangle, by its plane's distance from the light, in LIGHT_SLANTS steps: a vertex of the
level has no normal, and flat floors and walls have one plane.
*/

#define LIGHT_SIDE 64
#define LIGHT_PARTS 256                  /* in sets of four */
#define LIGHT_CHUNK 96                   /* indices to a box (three's multiple) */
#define LIGHT_CHUNKS 1536
#define LIGHT_SLANTS 4
#define LIGHT_RUN 192                    /* indices put into the push buffer at a time */

struct xr_light xr_lights[XR_LIGHTS];
int xr_light_count;

static const unsigned long program_mesh_light[] =
{
#include "programs/xr_mesh_light.inl"
};

static struct
{
	struct xr_texture *round;
	int tried;
	/* The boxes round the level's parts and round every LIGHT_CHUNK of their indices, in their own space, so that a frame
	looks only at the triangles near a light (a steady light on Guardian took 17 ms a frame without). Made when a light first
	comes near a part; all forgotten when there is no room for more. */
	struct light_part
	{
		const unsigned short *indices;       /* NULL: free */
		const void *vertices;
		unsigned long check;
		float least[3], step[3];             /* the box: from there, 255 steps */
		unsigned short first, count;         /* its chunks; 0: no room, all of it is looked at */
	} table[LIGHT_PARTS];
	struct light_chunk
	{
		unsigned char low[3], high[3];
		/* the vertices its strip has had where it begins: 0, 1, 2, or 3 (an odd number) or 4 (an even one) */
		unsigned char had, unused;
	} chunks[LIGHT_CHUNKS];
	unsigned long used, forgotten, next_way;
	unsigned long parts, triangles, away;        /* since the statistics were last read */
} lights;

void xr_mesh_light_statistics(unsigned long *parts, unsigned long *triangles, unsigned long *away)
{
	*parts = lights.parts;
	*triangles = lights.triangles;
	*away = lights.away;
	lights.parts = lights.triangles = lights.away = 0;
}

static const struct xr_texture *light_round(void)
{
	if (!lights.tried)
	{
		lights.tried = 1;
		lights.round = xr_texture_create(LIGHT_SIDE, LIGHT_SIDE, 1, XR_FORMAT_A8);
		if (lights.round)
		{
			const float edge = (float)exp(-4.0);
			unsigned long x, y;

			for (y = 0; y < LIGHT_SIDE; y++)
			{
				unsigned char row[LIGHT_SIDE];

				for (x = 0; x < LIGHT_SIDE; x++)
				{
					/* (-2 to 2 across; nothing at the edge, which is what lies past it) */
					const float a = ((float)x + 0.5f) * (4.0f / LIGHT_SIDE) - 2.0f, b = ((float)y + 0.5f) * (4.0f / LIGHT_SIDE) - 2.0f;
					const float value = ((float)exp(-(a * a + b * b)) - edge) / (1.0f - edge);

					row[x] = value <= 0.0f || !x || !y || x == LIGHT_SIDE - 1 || y == LIGHT_SIDE - 1 ? 0 :
						(unsigned char)(value * 255.0f + 0.5f);
				}
				xr_texture_write_row(lights.round, 0, y, row);
			}
			xr_texture_cache_written = 1;
		}
		else
			xr_log("lights: no room in the texture cache for a light's shape: none on the level");
	}
	return lights.round;
}

static void light_vertex(const struct xr_mesh *mesh, unsigned long vertex, float out[3])
{
	const unsigned char *at = (const unsigned char *)mesh->vertices + mesh->position_offset + vertex * mesh->vertex_stride;
	int axis;

	if (mesh->kind == XR_MESH_WORLD)
		memcpy(out, at, 3 * sizeof(float));
	else for (axis = 0; axis < 3; axis++)
		out[axis] = (float)((const unsigned short *)at)[axis] * mesh->position_scale[axis] * UNSIGNED_SHORT_SCALE +
			mesh->position_shift[axis];
}

/* how far a place is before a light, along its cone */
static float light_ahead(const struct xr_light *light, const float place[3])
{
	return (place[0] - light->position[0]) * light->ahead[0] + (place[1] - light->position[1]) * light->ahead[1] +
		(place[2] - light->position[2]) * light->ahead[2];
}

/* a part's boxes */
static const struct light_part *light_part_of(const struct xr_mesh *mesh)
{
	const unsigned short *indices = mesh->indices;
	const unsigned long count = mesh->index_count, key = (unsigned long)indices, needed = (count + LIGHT_CHUNK - 1) / LIGHT_CHUNK;
	const unsigned long check = count ^ (unsigned long)indices[0] << 8 ^ (unsigned long)indices[count / 2] << 16;
	struct light_part *const ways = &lights.table[((key * 0x9E3779B1UL >> 16) & (LIGHT_PARTS / 4 - 1)) * 4], *part;
	float most[3], point[3];
	unsigned long i, last = 0xFFFFUL, had = 0;
	int axis;

	for (part = ways; part < ways + 4; part++)
		if (part->indices == indices && part->vertices == mesh->vertices && part->check == check)
			return part;
	if (lights.used + needed > LIGHT_CHUNKS && lights.forgotten != xr_frame_count())
	{
		/* (at most once a frame: what has no room then goes without) */
		memset(lights.table, 0, sizeof(lights.table));
		lights.used = 0;
		lights.forgotten = xr_frame_count();
	}
	for (part = ways; part < ways + 4 && part->indices; part++)
		;
	if (part == ways + 4)
		part = ways + (lights.next_way++ & 3);
	for (axis = 0; axis < 3; axis++)
	{
		part->least[axis] = 1.0e30f;
		most[axis] = -1.0e30f;
	}
	for (i = 0; i < count; i++)
	{
		if (indices[i] == last || indices[i] >= mesh->vertex_count)
			continue;
		last = indices[i];
		light_vertex(mesh, last, point);
		for (axis = 0; axis < 3; axis++)
		{
			part->least[axis] = point[axis] < part->least[axis] ? point[axis] : part->least[axis];
			most[axis] = point[axis] > most[axis] ? point[axis] : most[axis];
		}
	}
	part->indices = NULL;
	if (last == 0xFFFFUL)
		return NULL;
	for (axis = 0; axis < 3; axis++)
		part->step[axis] = (most[axis] - part->least[axis]) * (1.0f / 255.0f) + 1.0e-6f;
	part->indices = indices;
	part->vertices = mesh->vertices;
	part->check = check;
	part->first = (unsigned short)lights.used;
	part->count = (unsigned short)(lights.used + needed > LIGHT_CHUNKS ? 0 : needed);
	lights.used += part->count;
	for (i = 0; i < part->count; i++)
	{
		struct light_chunk *chunk = &lights.chunks[part->first + i];
		const unsigned long begin = i * LIGHT_CHUNK, stop = begin + LIGHT_CHUNK < count ? begin + LIGHT_CHUNK : count;
		/* (with the two vertices before it, which its first triangles have) */
		unsigned long at = had >= 2 ? begin - 2 : had ? begin - 1 : begin;

		memset(chunk->low, 255, sizeof(chunk->low));
		memset(chunk->high, 0, sizeof(chunk->high));
		chunk->had = (unsigned char)(had < 3 ? had : had & 1 ? 3 : 4);
		for (; at < stop; at++)
		{
			const int none = indices[at] == 0xFFFF || indices[at] >= mesh->vertex_count;

			if (at >= begin)
				had = none ? 0 : had + 1;
			if (none)
				continue;
			light_vertex(mesh, indices[at], point);
			for (axis = 0; axis < 3; axis++)
			{
				const int place = (int)((point[axis] - part->least[axis]) / part->step[axis]);
				const unsigned char low = (unsigned char)(place < 0 ? 0 : place > 254 ? 254 : place);

				chunk->low[axis] = low < chunk->low[axis] ? low : chunk->low[axis];
				chunk->high[axis] = low + 1 > chunk->high[axis] ? (unsigned char)(low + 1) : chunk->high[axis];
			}
		}
		if (mesh->primitive != XR_TRIANGLE_STRIP)
			had = 0;
	}
	return part;
}

/* a light in a part's own space (a level's part is turned, moved and sized alike in every direction, no more) */
static void light_to_part(const struct xr_mesh *mesh, const struct xr_light *light, struct xr_light *out)
{
	const float *m = mesh->nodes && mesh->node_count ? mesh->nodes : NULL;
	int axis;

	*out = *light;
	if (m)
	{
		const float square = m[0] * m[0] + m[4] * m[4] + m[8] * m[8], inverse = square > 0.0f ? 1.0f / square : 0.0f;
		const float less = xr_sqrtf(inverse);
		const float *p = light->position, *a = light->ahead;

		for (axis = 0; axis < 3; axis++)
		{
			out->position[axis] = ((p[0] - m[3]) * m[axis] + (p[1] - m[7]) * m[4 + axis] + (p[2] - m[11]) * m[8 + axis]) * inverse;
			out->ahead[axis] = (a[0] * m[axis] + a[1] * m[4 + axis] + a[2] * m[8 + axis]) * less;
		}
		out->reach *= less;
	}
}

/* where the light's numbers for the program come from: three rows, world to (x, y, z) across the round texture, and the cone's */
static void light_constants(const struct xr_mesh *mesh, const struct xr_light *light)
{
	static const float ones[3] = { 1.0f, 1.0f, 1.0f };
	struct xr_mesh rows = *mesh;
	const float across = 0.25f / light->reach;
	float view[4][4], out[2][4][4], constants[7][4];
	int axis, column;

	memset(view, 0, sizeof(view));
	for (axis = 0; axis < 3; axis++)
	{
		view[axis][axis] = across;
		view[axis][3] = 0.5f - light->position[axis] * across;
	}
	rows.view_projection = &view[0][0];
	clip_matrix(&rows, mesh->kind != XR_MESH_WORLD, ones, out[0]);
	/* (across the axis at a distance along it, over that distance's width: 0.5 at the axis) */
	for (axis = 0; axis < 2; axis++)
		for (column = 0; column < 3; column++)
			view[axis][column] = light->side[axis][column] * light->narrow + 0.5f * light->ahead[column];
	for (column = 0; column < 3; column++)
		view[2][column] = light->ahead[column];
	for (axis = 0; axis < 3; axis++)
		view[axis][3] = -(view[axis][0] * light->position[0] + view[axis][1] * light->position[1] + view[axis][2] * light->position[2]);
	clip_matrix(&rows, mesh->kind != XR_MESH_WORLD, ones, out[1]);
	memcpy(constants[0], out[0], 3 * sizeof(constants[0]));
	memcpy(constants[3], out[1], 3 * sizeof(constants[0]));
	set4(constants[6], 0.5f, 0.0f, 0.0f, 1.0f);
	xr_state_constants(XR_MESH_CONSTANT_DETAIL_SCALE, &constants[0][0], 7);
}

static void light_push(const struct xr_mesh *mesh, const struct xr_light *light, int slant, const unsigned short *indices,
	unsigned long count)
{
	/* the cosine's step as the display shows it, the 1 / 2.2 of 0.15, 0.4, 0.65 and 0.9 */
	static const float shown[LIGHT_SLANTS] = { 0.42f, 0.66f, 0.82f, 0.95f };
	float color[4];

	set4(color, light->color[0] * mesh->light_tint[0] * shown[slant], light->color[1] * mesh->light_tint[1] * shown[slant],
		light->color[2] * mesh->light_tint[2] * shown[slant], 0.0f);
	xr_state_constants(XR_MESH_CONSTANT_DETAIL_SCALE + 7, color, 1);
	push_indices(XR_TRIANGLES, indices, count);
	lights.triangles += count / 3;
}

/* the lights from first to the one before end that reach the part xr_mesh_draw has just drawn; (ask) only whether one may */
static int light_passes(const struct xr_mesh *mesh, int first, int end, int ask)
{
	/* R0 = T0 * V0, its alpha T1's * T2's; (a cone) that times T3's; R0 = 2 * R0 * its alpha, the alpha T0's (a cut-out
	surface keeps its holes) */
	static const unsigned long stages[3][4] =
	{
		{ 0x08040000UL, 0x191A0000UL, 0x000000C0UL, 0x000000C0UL },
		{ 0x0C1C0000UL, 0x18300000UL, 0x000100C0UL, 0x000000C0UL },
	}, cone[3][4] =
	{
		{ 0x08040000UL, 0x191A0000UL, 0x000000C0UL, 0x000000C0UL },
		{ 0x0C200000UL, 0x1C1B0000UL, 0x000000C0UL, 0x000000C0UL },
		{ 0x0C1C0000UL, 0x18300000UL, 0x000100C0UL, 0x000000C0UL },
	};
	const struct xr_texture *texture = mesh->tint_texture && mesh->light_texture ? mesh->tint_texture : mesh->texture;
	const struct xr_texture *round = NULL;
	const struct light_part *part = NULL;
	const int strip = mesh->primitive == XR_TRIANGLE_STRIP;
	unsigned short runs[LIGHT_SLANTS][LIGHT_RUN];
	unsigned long filled[LIGHT_SLANTS];
	int index, slant;

	if (!texture || texture->linear || mesh->index_count < 3)
		return 0;
	for (index = first; index < end; index++)
	{
		const struct xr_light *light = &xr_lights[index];
		struct xr_light own;
		const float *p = own.position;
		float corners[3][3] = { { 0.0f } }, least[3], most[3], low[3], high[3], edge;
		unsigned long have = 0, at;
		int begun = 0, axis;

		light_to_part(mesh, light, &own);
		/* the box it shines in: a ball's, or what of that its cone fills */
		edge = 2.0f * own.reach;
		for (axis = 0; axis < 3; axis++)
		{
			const float a = own.ahead[axis], across = light->cone && a * a < 1.0f ? edge * 0.5f / light->narrow * xr_sqrtf(1.0f - a * a) : 0.0f;
			const float back = light->cone ? a * edge - across : -edge, on = light->cone ? a * edge + across : edge;

			least[axis] = p[axis] + (back > 0.0f ? 0.0f : back < -edge ? -edge : back);
			most[axis] = p[axis] + (on < 0.0f ? 0.0f : on > edge ? edge : on);
		}
		/* (a rigid mesh's box is known: its numbers' own) */
		if (mesh->kind != XR_MESH_WORLD && !part)
		{
			for (axis = 0; axis < 3; axis++)
				if (most[axis] < mesh->position_shift[axis] || least[axis] > mesh->position_shift[axis] + mesh->position_scale[axis])
					break;
			if (axis < 3)
				continue;
		}
		if (!part)
			part = light_part_of(mesh);
		if (!part)
			return 0;
		/* the light's box in the part's steps */
		for (axis = 0; axis < 3; axis++)
		{
			low[axis] = (least[axis] - part->least[axis]) / part->step[axis];
			high[axis] = (most[axis] - part->least[axis]) / part->step[axis];
			if (low[axis] > 255.0f || high[axis] < 0.0f)
				break;
		}
		if (axis < 3)
			continue;
		if (ask)
			return 1;
		memset(filled, 0, sizeof(filled));
		for (at = 0; at < mesh->index_count; at++)
		{
			const unsigned short *here = mesh->indices + at;
			const float *a, *b, *c;
			float ab[3], ac[3], normal[3], square, height;
			int outside = 0;

			if (part->count && at % LIGHT_CHUNK == 0)
			{
				/* on to the next box that the light's meets */
				const struct light_chunk *box = &lights.chunks[part->first + at / LIGHT_CHUNK];
				const unsigned long from = at;

				while (at < mesh->index_count && (box->low[0] > high[0] || box->high[0] < low[0] || box->low[1] > high[1] ||
					box->high[1] < low[1] || box->low[2] > high[2] || box->high[2] < low[2]))
				{
					at += LIGHT_CHUNK;
					box++;
				}
				if (at >= mesh->index_count)
					break;
				here = mesh->indices + at;
				if (at != from)
				{
					have = box->had;
					if (have >= 2)
						light_vertex(mesh, here[-2], corners[(have - 2) % 3]);
					if (have >= 1)
						light_vertex(mesh, here[-1], corners[(have - 1) % 3]);
				}
			}
			if (*here == 0xFFFF || *here >= mesh->vertex_count)
			{
				have = 0;
				continue;
			}
			light_vertex(mesh, *here, corners[have % 3]);
			have++;
			if (have < 3 || (!strip && have % 3))
				continue;
			a = corners[0];
			b = corners[1];
			c = corners[2];
			for (axis = 0; axis < 3; axis++)
			{
				outside |= (a[axis] < least[axis] && b[axis] < least[axis] && c[axis] < least[axis]) ||
					(a[axis] > most[axis] && b[axis] > most[axis] && c[axis] > most[axis]);
				ab[axis] = b[axis] - a[axis];
				ac[axis] = c[axis] - a[axis];
			}
			if (outside || (light->cone && !(light_ahead(&own, a) > 0.0f) && !(light_ahead(&own, b) > 0.0f) &&
				!(light_ahead(&own, c) > 0.0f)))
				continue;
			normal[0] = ab[1] * ac[2] - ab[2] * ac[1];
			normal[1] = ab[2] * ac[0] - ab[0] * ac[2];
			normal[2] = ab[0] * ac[1] - ab[1] * ac[0];
			square = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
			if (!(square > 1.0e-12f))
				continue;
			/* how far the light is before the triangle's plane. (corners[] turns round as a strip runs on, which keeps the
			three's order; every second triangle of a strip is wound the other way) */
			height = ((p[0] - a[0]) * normal[0] + (p[1] - a[1]) * normal[1] + (p[2] - a[2]) * normal[2]) / xr_sqrtf(square);
			if (strip && !(have & 1))
				height = -height;
			if (mesh->cull == XR_CULL_NONE ? height < 0.0f : mesh->cull == XR_CULL_COUNTERCLOCKWISE)
				height = -height;
			if (height >= edge)
				continue;
			if (!(height > 0.0f))
			{
				lights.away++;
				continue;
			}
			/* the cosine at half the reach from the light's foot */
			height /= xr_sqrtf(height * height + 0.25f * own.reach * own.reach);
			slant = (int)(height * LIGHT_SLANTS);
			slant = slant < LIGHT_SLANTS ? slant : LIGHT_SLANTS - 1;
			if (!begun)
			{
				if (!round)
				{
					round = light_round();
					if (!round)
						return 0;
					xr_state_overlay_program(program_mesh_light, sizeof(program_mesh_light) / sizeof(program_mesh_light[0]));
					xr_state_depth(XR_DEPTH_READ);
					xr_state_alpha_test(mesh->alpha_test);
					xr_state_blend(XR_BLEND_SCREEN);
					xr_state_fog(XR_FOG_NONE, 0);
					if (texture != mesh->texture)
					{
						/* (a terrain's colour map lies once over the vertex's own coordinate) */
						static const float whole[2][4] = { { 1.0f, 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f, 1.0f } };

						xr_state_constants(XR_MESH_CONSTANT_TEXCOORD_SCALE, &whole[0][0], 2);
						xr_state_texture(0, texture, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
					}
					else
						xr_state_texture(0, texture, mesh->filter, mesh->address_u, mesh->address_v);
					xr_state_texture(1, round, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
					xr_state_texture(2, round, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
				}
				begun = 1;
				lights.parts++;
				xr_state_texture(3, light->cone ? round : NULL, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
				xr_state_combiners(light->cone ? 0xA12UL : 0xA10UL, light->cone ? 3 : 2, light->cone ? cone : stages, 0x0000000CUL,
					0x00001C80UL);
				light_constants(mesh, light);
			}
			/* (the strip's second triangles turned round, as the hardware does for a strip) */
			axis = strip && !(have & 1);
			runs[slant][filled[slant]++] = here[-2 + axis];
			runs[slant][filled[slant]++] = here[-1 - axis];
			runs[slant][filled[slant]++] = here[0];
			if (filled[slant] == LIGHT_RUN)
			{
				light_push(mesh, light, slant, runs[slant], LIGHT_RUN);
				filled[slant] = 0;
			}
		}
		for (slant = 0; slant < LIGHT_SLANTS; slant++)
			if (filled[slant])
				light_push(mesh, light, slant, runs[slant], filled[slant]);
	}
	if (round)
	{
		xr_state_texture(1, NULL, 0, 0, 0);
		xr_state_texture(2, NULL, 0, 0, 0);
		xr_state_texture(3, NULL, 0, 0, 0);
	}
	return 0;
}
