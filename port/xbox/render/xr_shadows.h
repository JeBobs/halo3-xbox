/*
XR_SHADOWS.H

Stencil shadows of people, weapons and vehicles on the level, after upstream's (its builds 98 to 110), an option: the STENCIL
SHADOWS row of Settings > Screen Settings, or HALO3_XBOX_SHADOWS=stencil. Off without it: they take 812 KB, two pictures of
the texture cache (600 KB, 450 at 720p) and a few milliseconds a frame. Included by xr_mesh.c.

While a view's opaque meshes are drawn, each notes in the stencil whether a pixel is the first person's own weapon's or arms' (0x80:
they have a view of their own) or the world's (0), and the objects near the eye that a light shines on from one side are written down with their nodes; the player's own body too, which
first person does not draw (xr_game_shadow_only). Then, before anything see-through: the triangles of each that face away from
its light are drawn out away from it into a closed volume, whose far and near sides behind the surfaces count up and down in the
low seven bits of the world's pixels (depth-fail: right from inside a volume too). One rectangle over the view darkens the
pixels with a count.

A shadow takes away what a surface has from the light, and one that the light only grazes has little of it: the rectangle left
hard shards on people. So the objects near the eye are drawn once more before it, where there is a count, each vertex darkened by
how far it faces the light, and the count there is taken off (upstream's way, its shadow_receive).

And the lights the engine gave shadows (render_lights_render_light: a cutscene's lamps): what the level has of them waits until
its objects are drawn; then, a light at a time, volumes away from where it stands, the objects without that light's share of
theirs, and the light over the level where nothing was counted.

What the level's own light leaves goes into the frame's alpha first and is smoothed (xr_ao.h, xr_soft_draw).
*/

#define SHADOW_PARTS 96
#define SHADOW_TABLES 128
#define SHADOW_DISTANCE 20.0f            /* world units (3 metres each) from the eye */
#define SHADOW_LENGTH 2.5f               /* how far below its object a shadow falls */
#define SHADOW_INSET 0.008f              /* and how far below its triangles its volume begins */
#define SHADOW_TRIANGLES 24000UL         /* a view's, the nearest objects' first */
#define SHADOW_PART_VERTICES 4096
#define SHADOW_PART_TRIANGLES 3000
#define SHADOW_DARKNESS 0xFF929292UL     /* what a shaded surface is multiplied by */
#define SHADOW_LEFT 0.328f               /* (its light, and that of one that faced the light: (0x92 / 255) ^ 2) */
#define SHADOW_RECEIVE_DISTANCE 8.0f     /* the objects nearer than this are darkened by the way they face */
#define SHADOW_POOL_SHORTS (160UL * 1024UL)       /* one person with a rifle: 110K */
#define SHADOW_RING_VERTICES 12288UL
#define SHADOW_POOL_PATIENCE 30UL        /* frames before a full pool of tables is begun again */
#define SHADOW_NODE_ROWS 1800UL
#define SHADOW_LEVEL_PARTS 48            /* the level's parts that wait for their lights */
#define SHADOW_LAMP_NEAR 0.3f            /* a part with something nearer than this to such a light holds it: it throws no shadow */
#define SHADOW_NODE_SETS 48              /* a view's different sets of nodes */

/* a part's vertices, one for each place (its texture's seams closed), its triangles, and beside each of their edges the
triangle on its other side (0xFFFF: none): kept, as they never change */
struct shadow_table
{
	const unsigned short *indices;       /* NULL: free */
	const void *vertices;
	unsigned long index_count, check, offset;
	unsigned short vertex_count, triangle_count, refused;
};

struct shadow_part
{
	int kind, primitive, cull, seen;     /* (seen: not the player's own body) */
	const unsigned char *vertices;
	unsigned long stride, vertex_count, position_offset, node_offset, weight_offset;
	const unsigned short *indices;
	unsigned long index_count, node_row, node_count;
	float scale[3], shift[3], light[3], share, away;
};

/* the memory of it, asked for with the first shadow */
struct shadow_room
{
	float nodes[SHADOW_NODE_ROWS][4];
	float place[SHADOW_PART_VERTICES][3];
	unsigned short of_vertex[8192];      /* while a table is made: the buffer's vertex to the table's; then the table's to
	                                        the volume's */
	unsigned short heads[4096];
	unsigned short next[SHADOW_PART_TRIANGLES * 3];      /* (and the volume's vertices, by the table's numbers) */
	unsigned short indices[SHADOW_PART_TRIANGLES * 6];
	unsigned char faces[SHADOW_PART_TRIANGLES];
	struct xr_mesh level[SHADOW_LEVEL_PARTS];
	float level_nodes[SHADOW_LEVEL_PARTS][12], level_projection[SHADOW_LEVEL_PARTS][16];
};

int xr_shadow_marking;

static struct
{
	int tried;
	struct shadow_room *room;
	unsigned short *pool;
	unsigned long pool_used;
	float *ring[2];
	unsigned long fence[2];              /* after the last draw that read a ring */
	struct shadow_table tables[SHADOW_TABLES];
	struct shadow_part parts[SHADOW_PARTS];
	unsigned long part_count, node_rows, level_count;
	const float *nodes_from;
	unsigned long nodes_serial, nodes_row, nodes_count;
	unsigned short set_row[SHADOW_NODE_SETS], set_count[SHADOW_NODE_SETS];
	int set_total;
	int view_known, reversed_depth;
	float projection[16], eye[3];
	unsigned long frame, ring_used, pool_again;
	unsigned long drawn, triangles, builds, dropped;   /* since the statistics were last read */
} shadows;

/* the menu's choice (src/xbox_shadows.c); -1: none, the disc's setting counts */
int port_xbox_shadows_choice(void);
int port_xbox_shadows_disc(void);

/* it has just been made, or a map was loaded: memory that could not be had before is asked for again */
void xr_shadows_chosen(void)
{
	if (!shadows.room)
		shadows.tried = 0;
}

int xr_shadows_on(void)
{
	const int chosen = port_xbox_shadows_choice();

	return chosen >= 0 ? chosen : port_xbox_shadows_disc();
}

void xr_shadow_statistics(unsigned long *drawn, unsigned long *triangles, unsigned long *builds, unsigned long *dropped)
{
	*drawn = shadows.drawn;
	*triangles = shadows.triangles;
	*builds = shadows.builds;
	*dropped = shadows.dropped;
	shadows.drawn = shadows.triangles = shadows.builds = shadows.dropped = 0;
}

static int shadow_memory(void)
{
	if (!shadows.tried)
	{
		const unsigned long room = (sizeof(struct shadow_room) + 4095UL) & ~4095UL, ring = SHADOW_RING_VERTICES * 12UL;
		/* (three blocks: a console's free memory is not always one run. The rings are the GPU's, written once each from their
		beginning to their end) */
		unsigned char *work = nx_physical_alloc(room, 0xffffffffUL, 4096, PAGE_READWRITE);
		unsigned char *rings = work ? nx_physical_alloc(2UL * ring, 0xffffffffUL, 4096, PAGE_READWRITE | PAGE_WRITECOMBINE) : NULL;
		unsigned char *pool = rings ? nx_physical_alloc(SHADOW_POOL_SHORTS * 2UL, 0xffffffffUL, 4096, PAGE_READWRITE) : NULL;

		shadows.tried = 1;
		if (pool)
		{
			shadows.room = (struct shadow_room *)work;
			shadows.pool = (unsigned short *)pool;
			shadows.ring[0] = (float *)rings;
			shadows.ring[1] = (float *)(rings + ring);
		}
		else
		{
			if (rings)
				nx_physical_free(rings);
			if (work)
				nx_physical_free(work);
		}
		xr_log(pool ? "shadows: stencil shadows, %lu KB for them" : "shadows: no %lu KB of memory for them: none are drawn",
			(room + SHADOW_POOL_SHORTS * 2UL + 2UL * ring) / 1024UL);
	}
	return shadows.room != NULL;
}

/* a view begins: with its objects' shadows, or without (the menu's shell) */
void xr_game_shadows_view(int on)
{
	shadows.part_count = shadows.node_rows = shadows.level_count = 0;
	shadows.view_known = shadows.set_total = 0;
	shadows.nodes_from = NULL;
	if (xr_shadow_marking)
		xr_state_stencil(XR_STENCIL_OFF);
	xr_shadow_marking = on && xr_shadows_on() && shadow_memory();
}

/* a part's nodes, which are the game's only until its next: from shadows.nodes_row on; 0: no room for them */
static int shadow_nodes(const struct xr_mesh *mesh, unsigned long rows)
{
	if (shadows.nodes_from != mesh->nodes || shadows.nodes_serial != mesh->nodes_serial || shadows.nodes_count != rows)
	{
		int set;

		/* (a body's parts come with the same nodes again and again: each set is kept once. The newest first; another
		object's differs in its first number) */
		for (set = shadows.set_total - 1; set >= 0; set--)
			if (shadows.set_count[set] >= rows &&
				!memcmp(shadows.room->nodes[shadows.set_row[set]], mesh->nodes, rows * 4 * sizeof(float)))
				break;
		if (set >= 0)
			shadows.nodes_row = shadows.set_row[set];
		else
		{
			if (shadows.node_rows + rows > SHADOW_NODE_ROWS)
			{
				shadows.dropped++;
				return 0;
			}
			shadows.nodes_row = shadows.node_rows;
			memcpy(shadows.room->nodes[shadows.node_rows], mesh->nodes, rows * 4 * sizeof(float));
			shadows.node_rows += rows;
			if (shadows.set_total < SHADOW_NODE_SETS)
			{
				shadows.set_row[shadows.set_total] = (unsigned short)shadows.nodes_row;
				shadows.set_count[shadows.set_total++] = (unsigned short)rows;
			}
		}
		shadows.nodes_from = mesh->nodes;
		shadows.nodes_serial = mesh->nodes_serial;
		shadows.nodes_count = rows;
	}
	return 1;
}

/* an object's part that was just drawn (or the player's own body's, which is not): written down, its nodes with it
(they are the game's only until its next) */
void xr_shadows_note(const struct xr_mesh *mesh, int seen)
{
	const float *eye = shadows.eye;
	struct shadow_part *part;
	float x, y, z, away;
	unsigned long rows = mesh->kind == XR_MESH_SKINNED ? mesh->node_count * 3UL : 3UL;

	/* (of a part drawn in two windows of its nodes, the first one's triangles alone) */
	if (!xr_shadow_marking || !mesh->nodes || !mesh->node_count || mesh->node_first || mesh->index_count < 3 ||
		mesh->vertex_count > 65535UL)
		return;
	if (!shadows.view_known)
	{
		shadows.view_known = 1;
		memcpy(shadows.projection, mesh->view_projection, sizeof(shadows.projection));
		shadows.reversed_depth = mesh->reversed_depth;
		xr_view_eye(shadows.projection, shadows.eye);
	}
	x = mesh->nodes[3] - eye[0];
	y = mesh->nodes[7] - eye[1];
	z = mesh->nodes[11] - eye[2];
	away = x * x + y * y + z * z;
	if (!(away < SHADOW_DISTANCE * SHADOW_DISTANCE) || !shadow_nodes(mesh, rows))
		return;
	if (shadows.part_count < SHADOW_PARTS)
		part = &shadows.parts[shadows.part_count++];
	else
	{
		/* full: in place of the farthest, if that is farther */
		unsigned long index, farthest = 0;

		shadows.dropped++;
		for (index = 1; index < SHADOW_PARTS; index++)
			farthest = shadows.parts[index].away > shadows.parts[farthest].away ? index : farthest;
		part = &shadows.parts[farthest];
		if (part->away <= away)
			return;
	}
	part->kind = mesh->kind;
	part->primitive = mesh->primitive;
	part->cull = mesh->cull;
	part->seen = seen;
	part->vertices = mesh->vertices;
	part->stride = mesh->vertex_stride;
	part->vertex_count = mesh->vertex_count;
	part->position_offset = mesh->position_offset;
	part->node_offset = mesh->node_offset;
	part->weight_offset = mesh->weight_offset;
	part->indices = mesh->indices;
	part->index_count = mesh->index_count;
	part->node_row = shadows.nodes_row;
	part->node_count = rows / 3;
	memcpy(part->scale, mesh->position_scale, sizeof(part->scale));
	memcpy(part->shift, mesh->position_shift, sizeof(part->shift));
	memcpy(part->light, mesh->caster_light, sizeof(part->light));
	part->share = mesh->caster_share;
	part->away = away;
}

/* whether one of the view's lights throws shadows */
int xr_shadow_lamps(void)
{
	int index;

	for (index = 0; index < xr_light_count; index++)
		if (xr_lights[index].casts)
			return 1;
	return 0;
}

/* a part of the level that was just drawn: written down for its lights, which come after the shadows; 0: they need not wait */
static int shadow_keep(const struct xr_mesh *mesh)
{
	const unsigned long at = shadows.level_count;
	struct xr_mesh *kept;

	if (!xr_shadow_marking || at >= SHADOW_LEVEL_PARTS || !xr_shadow_lamps() || !light_passes(mesh, 0, xr_light_count, 1))
		return 0;
	kept = &shadows.room->level[at];
	*kept = *mesh;
	memcpy(shadows.room->level_projection[at], mesh->view_projection, sizeof(shadows.room->level_projection[at]));
	kept->view_projection = shadows.room->level_projection[at];
	if (mesh->nodes && mesh->node_count)
	{
		memcpy(shadows.room->level_nodes[at], mesh->nodes, sizeof(shadows.room->level_nodes[at]));
		kept->nodes = shadows.room->level_nodes[at];
	}
	shadows.level_count++;
	return 1;
}

static int shadow_same_place(const struct shadow_part *part, unsigned long a, unsigned long b)
{
	const unsigned char *p = part->vertices + a * part->stride, *q = part->vertices + b * part->stride;

	return memcmp(p + part->position_offset, q + part->position_offset, 6) == 0 && (part->kind != XR_MESH_SKINNED ||
		(memcmp(p + part->node_offset, q + part->node_offset, 4) == 0 &&
		memcmp(p + part->weight_offset, q + part->weight_offset, 4) == 0));
}

/* the table of a part, from its indices; 0: too large for one, or no triangles */
static int shadow_build(struct shadow_table *table, const struct shadow_part *part)
{
	struct shadow_room *room = shadows.room;
	unsigned short *list = shadows.pool + shadows.pool_used, *triangles, *beside;
	unsigned long low = 0xFFFFUL, high = 0, i, n = 0, count = 0, bound;
	int odd = 0, flip = 0;

	for (i = 0; i < part->index_count; i++)
	{
		const unsigned long index = part->indices[i];

		if (index == 0xFFFFUL || index >= part->vertex_count)
			continue;
		low = index < low ? index : low;
		high = index > high ? index : high;
	}
	if (low > high || high - low >= 8192)
		return 0;
	/* (at most a vertex for each used, a triangle for each index) */
	bound = high - low + 1 > SHADOW_PART_VERTICES ? SHADOW_PART_VERTICES : high - low + 1;
	if (shadows.pool_used + bound > SHADOW_POOL_SHORTS)
		return -1;
	/* the vertices, those in one place once */
	memset(room->of_vertex, 0xFF, (high - low + 1) * sizeof(room->of_vertex[0]));
	memset(room->heads, 0xFF, sizeof(room->heads));
	for (i = 0; i < part->index_count; i++)
	{
		const unsigned long index = part->indices[i];
		const unsigned short *p;
		unsigned long hash, at;

		if (index == 0xFFFFUL || index >= part->vertex_count || room->of_vertex[index - low] != 0xFFFF)
			continue;
		p = (const unsigned short *)(part->vertices + index * part->stride + part->position_offset);
		hash = ((unsigned long)p[0] * 31UL + (unsigned long)p[1] * 1009UL + (unsigned long)p[2] * 7919UL) & 0xFFFFFFUL;
		hash = (hash ^ (hash >> 11)) & 4095UL;
		for (at = room->heads[hash]; at != 0xFFFF; at = room->next[at])
			if (shadow_same_place(part, index, list[at]))
				break;
		if (at == 0xFFFF)
		{
			if (n >= bound)
				return 0;
			at = n++;
			list[at] = (unsigned short)index;
			room->next[at] = room->heads[hash];
			room->heads[hash] = (unsigned short)at;
		}
		room->of_vertex[index - low] = (unsigned short)at;
	}
	/* the triangles */
	triangles = list + n;
	for (i = 0; i + 2 < part->index_count; i += part->primitive == XR_TRIANGLE_STRIP ? 1 : 3)
	{
		const unsigned long ia = part->indices[i], ib = part->indices[i + 1], ic = part->indices[i + 2];
		unsigned short a, b, c;

		/* (every second triangle of a strip is wound the other way) */
		if (part->primitive == XR_TRIANGLE_STRIP)
		{
			if (ia == 0xFFFFUL)
			{
				odd = 0;
				continue;
			}
			flip = odd;
			odd ^= 1;
		}
		if (ia == 0xFFFFUL || ib == 0xFFFFUL || ic == 0xFFFFUL || ia >= part->vertex_count || ib >= part->vertex_count ||
			ic >= part->vertex_count)
			continue;
		a = room->of_vertex[ia - low];
		b = room->of_vertex[ib - low];
		c = room->of_vertex[ic - low];
		if (a == b || b == c || a == c)
			continue;
		if (count >= SHADOW_PART_TRIANGLES)
			return 0;
		if (shadows.pool_used + n + count * 3 + 3 > SHADOW_POOL_SHORTS)
			return -1;
		triangles[count * 3 + 0] = flip ? b : a;
		triangles[count * 3 + 1] = flip ? a : b;
		triangles[count * 3 + 2] = c;
		count++;
	}
	if (!count)
		return 0;
	/* the edges: the triangle that goes along one, and the one that comes back */
	if (shadows.pool_used + n + count * 6 > SHADOW_POOL_SHORTS)
		return -1;
	beside = triangles + count * 3;
	memset(beside, 0xFF, count * 3 * sizeof(beside[0]));
	memset(room->heads, 0xFF, sizeof(room->heads));
	for (i = 0; i < count * 3; i++)
	{
		const unsigned short from = triangles[i], to = triangles[i % 3 == 2 ? i - 2 : i + 1];
		const unsigned long small = from < to ? from : to, large = from < to ? to : from;
		const unsigned long hash = (small * 37UL + large * 1201UL) & 4095UL;
		unsigned long at;

		for (at = room->heads[hash]; at != 0xFFFF; at = room->next[at])
			if (triangles[at] == to && triangles[at % 3 == 2 ? at - 2 : at + 1] == from && beside[at] == 0xFFFF)
				break;
		if (at != 0xFFFF)
		{
			beside[at] = (unsigned short)(i / 3);
			beside[i] = (unsigned short)(at / 3);
			continue;
		}
		room->next[i] = room->heads[hash];
		room->heads[hash] = (unsigned short)i;
	}
	table->offset = shadows.pool_used;
	table->vertex_count = (unsigned short)n;
	table->triangle_count = (unsigned short)count;
	shadows.pool_used += n + count * 6;
	shadows.builds++;
	return 1;
}

static const struct shadow_table *shadow_table_of(const struct shadow_part *part)
{
	const unsigned long key = (unsigned long)part->indices;
	const unsigned long first = ((key >> 2) ^ (key >> 9) ^ (key >> 17)) & (SHADOW_TABLES - 1);
	struct shadow_table *table = NULL;
	const unsigned long check = ((unsigned long)part->indices[0] | ((unsigned long)part->indices[part->index_count / 2] << 16)) ^
		((unsigned long)part->indices[part->index_count - 1] << 7);
	int built, probe;

	/* one of four places */
	for (probe = 0; probe < 4; probe++)
	{
		struct shadow_table *at = &shadows.tables[(first + probe) & (SHADOW_TABLES - 1)];

		if (at->indices == part->indices && at->vertices == part->vertices && at->index_count == part->index_count &&
			at->check == check)
			return at->refused ? NULL : at;
		if (!at->indices && !table)
			table = at;
	}
	if (!table)
		table = &shadows.tables[(first + (shadows.frame & 3)) & (SHADOW_TABLES - 1)];
	built = shadow_build(table, part);
	if (built < 0)
	{
		/* the pool is full: begin it again, but not over and over where it cannot hold them all */
		if (shadows.frame - shadows.pool_again < SHADOW_POOL_PATIENCE)
		{
			shadows.dropped++;
			return NULL;
		}
		shadows.pool_again = shadows.frame;
		memset(shadows.tables, 0, sizeof(shadows.tables));
		shadows.pool_used = 0;
		built = shadow_build(table, part);
	}
	table->indices = part->indices;
	table->vertices = part->vertices;
	table->index_count = part->index_count;
	table->check = check;
	table->refused = built != 1;
	return built == 1 ? table : NULL;
}

/* the table's vertices where they stand in the world */
static void shadow_places(const struct shadow_part *part, const unsigned short *list, unsigned long count)
{
	const float (*rows)[4] = (const float (*)[4])shadows.room->nodes[part->node_row];
	const float scale_x = part->scale[0] * UNSIGNED_SHORT_SCALE, scale_y = part->scale[1] * UNSIGNED_SHORT_SCALE;
	const float scale_z = part->scale[2] * UNSIGNED_SHORT_SCALE;
	unsigned long index;

	for (index = 0; index < count; index++)
	{
		const unsigned char *vertex = part->vertices + list[index] * part->stride;
		const unsigned short *packed = (const unsigned short *)(vertex + part->position_offset);
		const float x = (float)packed[0] * scale_x + part->shift[0], y = (float)packed[1] * scale_y + part->shift[1];
		const float z = (float)packed[2] * scale_z + part->shift[2];
		float *out = shadows.room->place[index];

		if (part->kind != XR_MESH_SKINNED)
		{
			out[0] = rows[0][0] * x + rows[0][1] * y + rows[0][2] * z + rows[0][3];
			out[1] = rows[1][0] * x + rows[1][1] * y + rows[1][2] * z + rows[1][3];
			out[2] = rows[2][0] * x + rows[2][1] * y + rows[2][2] * z + rows[2][3];
		}
		else
		{
			const unsigned char *node = vertex + part->node_offset, *weight = vertex + part->weight_offset;
			float sum = 0.0f;
			int which;

			out[0] = out[1] = out[2] = 0.0f;
			for (which = 0; which < 4; which++)
			{
				const float (*m)[4];
				float share;

				if (!weight[which] || node[which] >= part->node_count)
					continue;
				share = (float)weight[which];
				m = rows + node[which] * 3;
				sum += share;
				out[0] += share * (m[0][0] * x + m[0][1] * y + m[0][2] * z + m[0][3]);
				out[1] += share * (m[1][0] * x + m[1][1] * y + m[1][2] * z + m[1][3]);
				out[2] += share * (m[2][0] * x + m[2][1] * y + m[2][2] * z + m[2][3]);
			}
			if (sum > 0.0f)
			{
				sum = 1.0f / sum;
				out[0] *= sum;
				out[1] *= sum;
				out[2] *= sum;
			}
		}
	}
}

/* the light whose shadows are drawn; NULL: the level's own */
static const struct xr_light *shadow_lamp;
/* the light the shadows leave goes into the frame's alpha, to be smoothed (xr_soft_draw) */
static int shadow_soft;

/* how much of a light comes to a place, to compare it with others (as light_passes shows it, its square as about the light) */
static float shadow_lamp_at(const struct xr_light *light, const float place[3])
{
	const float *p = light->position, sum = light->color[0] + light->color[1] + light->color[2];
	const float x = place[0] - p[0], y = place[1] - p[1], z = place[2] - p[2], square = x * x + y * y + z * z;
	float power = square / (light->reach * light->reach);

	if (light->cone)
	{
		const float along = x * light->ahead[0] + y * light->ahead[1] + z * light->ahead[2];

		if (!(along > 0.0f))
			return 0.0f;
		power += 16.0f * light->narrow * light->narrow * (square - along * along) / (along * along);
	}
	return power < 4.0f ? sum * sum * (float)exp(-2.0 * power) : 0.0f;
}

/* a closed volume into the stencil: its far sides behind what is seen counted up, its near ones down */
static void shadow_push_volume(const float *ring, unsigned long vertices, const unsigned short *out, unsigned long count)
{
	struct xr_mesh mesh;

	__asm__ __volatile__("sfence" ::: "memory");
	memset(&mesh, 0, sizeof(mesh));
	mesh.kind = XR_MESH_WORLD;
	mesh.vertices = ring;
	mesh.vertex_stride = 12;
	mesh.vertex_count = vertices;
	mesh.indices = out;
	mesh.index_count = count;
	mesh.primitive = XR_TRIANGLES;
	mesh.view_projection = shadows.projection;
	mesh.reversed_depth = shadows.reversed_depth;
	mesh.texture_scale[0] = mesh.texture_scale[1] = 1.0f;
	mesh.color[0] = mesh.color[1] = mesh.color[2] = mesh.color[3] = 1.0f;
	mesh.combine = XR_COMBINE_MODULATE;
	mesh.blend = XR_BLEND_OPAQUE;
	mesh.alpha_test = -1;
	mesh.depth = XR_DEPTH_READ;
	mesh.cull = XR_CULL_CLOCKWISE;
	xr_state_stencil(XR_STENCIL_COUNT_UP);
	xr_mesh_draw(&mesh);
	mesh.cull = XR_CULL_COUNTERCLOCKWISE;
	xr_state_stencil(XR_STENCIL_COUNT_DOWN);
	xr_mesh_draw(&mesh);
}

/* one part's volume, into the stencil; 0: no room left this frame */
static int shadow_draw_part(const struct shadow_part *part)
{
	const struct shadow_table *table = shadow_table_of(part);
	const unsigned short *list, *triangles, *beside;
	const float (*place)[3] = (const float (*)[3])shadows.room->place;
	unsigned short *out = shadows.room->indices, *slot = shadows.room->of_vertex, *used = shadows.room->next;
	unsigned long count = 0, index, n, m = 0;
	const float light_x = part->light[0], light_y = part->light[1], light_z = part->light[2];
	const float *const lamp = shadow_lamp ? shadow_lamp->position : NULL;
	const float length = lamp ? 2.0f * shadow_lamp->reach : SHADOW_LENGTH;
	float *ring;

	if (!table)
		return 1;
	n = table->vertex_count;
	list = shadows.pool + table->offset;
	triangles = list + n;
	beside = triangles + table->triangle_count * 3UL;
	shadow_places(part, list, n);
	for (index = 0; lamp && index < n; index++)
	{
		const float x = place[index][0] - lamp[0], y = place[index][1] - lamp[1], z = place[index][2] - lamp[2];

		if (x * x + y * y + z * z < SHADOW_LAMP_NEAR * SHADOW_LAMP_NEAR)
			return 1;
	}
	memset(slot, 0xFF, n * sizeof(slot[0]));
	/* the triangles that face away from the light (by some degrees: those along it would lie in the volume's own
	beginning): turned over, and drawn out as they are */
	for (index = 0; index < table->triangle_count; index++)
	{
		const unsigned short a = triangles[index * 3], b = triangles[index * 3 + 1], c = triangles[index * 3 + 2];
		const float *p = place[a], *q = place[b], *r = place[c];
		const float ux = q[0] - p[0], uy = q[1] - p[1], uz = q[2] - p[2], vx = r[0] - p[0], vy = r[1] - p[1], vz = r[2] - p[2];
		const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
		const float to_x = lamp ? lamp[0] - p[0] : light_x, to_y = lamp ? lamp[1] - p[1] : light_y, to_z = lamp ? lamp[2] - p[2] : light_z;
		const float along = nx * to_x + ny * to_y + nz * to_z, square = lamp ? to_x * to_x + to_y * to_y + to_z * to_z : 1.0f;
		const int faces = along < 0.0f && along * along > 0.01f * (nx * nx + ny * ny + nz * nz) * square;

		shadows.room->faces[index] = (unsigned char)faces;
		if (!faces)
			continue;
		/* (the volume has the vertices of these alone, about half the part's) */
		if (slot[a] == 0xFFFF)
			slot[a] = (unsigned short)m, used[m++] = a;
		if (slot[b] == 0xFFFF)
			slot[b] = (unsigned short)m, used[m++] = b;
		if (slot[c] == 0xFFFF)
			slot[c] = (unsigned short)m, used[m++] = c;
	}
	if (!m)
		return 1;
	if (shadows.ring_used + 2 * m > SHADOW_RING_VERTICES)
		return 0;
	/* and a wall along each of their edges with none of them on the other side */
	for (index = 0; index < table->triangle_count; index++)
	{
		unsigned short corner[3];
		int side;

		if (!shadows.room->faces[index])
			continue;
		if (count + 24 > SHADOW_PART_TRIANGLES * 6)
			return 1;
		corner[0] = slot[triangles[index * 3]];
		corner[1] = slot[triangles[index * 3 + 1]];
		corner[2] = slot[triangles[index * 3 + 2]];
		out[count + 0] = corner[0];
		out[count + 1] = corner[2];
		out[count + 2] = corner[1];
		out[count + 3] = (unsigned short)(corner[0] + m);
		out[count + 4] = (unsigned short)(corner[1] + m);
		out[count + 5] = (unsigned short)(corner[2] + m);
		count += 6;
		for (side = 0; side < 3; side++)
		{
			const unsigned short other = beside[index * 3 + side], to = corner[side], from = corner[side == 2 ? 0 : side + 1];

			if (other != 0xFFFF && shadows.room->faces[other])
				continue;
			out[count + 0] = to;
			out[count + 1] = from;
			out[count + 2] = (unsigned short)(from + m);
			out[count + 3] = to;
			out[count + 4] = (unsigned short)(from + m);
			out[count + 5] = (unsigned short)(to + m);
			count += 6;
		}
	}
	ring = shadows.ring[shadows.frame & 1] + shadows.ring_used * 3;
	/* (in the order of the memory: it is write-combined) */
	for (index = 0; index < 2 * m; index++, ring += 3)
	{
		const float *at = place[used[index < m ? index : index - m]], along = index < m ? SHADOW_INSET : length;

		if (lamp)
		{
			const float x = at[0] - lamp[0], y = at[1] - lamp[1], z = at[2] - lamp[2], share = along / xr_sqrtf(x * x + y * y + z * z);

			ring[0] = at[0] + x * share;
			ring[1] = at[1] + y * share;
			ring[2] = at[2] + z * share;
			continue;
		}
		ring[0] = at[0] - light_x * along;
		ring[1] = at[1] - light_y * along;
		ring[2] = at[2] - light_z * along;
	}
	ring -= 6 * m;
	shadows.ring_used += 2 * m;
	shadow_push_volume(ring, 2 * m, out, count);
	shadows.drawn++;
	shadows.triangles += table->triangle_count;
	return 1;
}

/* the shadows on an object itself, before the rectangle's: xr_mesh_shaded.vp gives the square root of the light, here one less what
it has from where the shadows' light comes */
static void shadow_receive(const struct shadow_part *part)
{
	struct xr_mesh mesh;
	float light[3], left = 1.0f - (1.0f - SHADOW_LEFT) * part->share;
	int channel, axis;

	memcpy(light, part->light, sizeof(light));
	if (shadow_lamp)
	{
		/* (from the object's middle; the lights' part of its light, shared out by how much of each comes there) */
		const float (*rows)[4] = (const float (*)[4])shadows.room->nodes[part->node_row];
		const float place[3] = { rows[0][3], rows[1][3], rows[2][3] };
		float all = 0.0f, own = shadow_lamp_at(shadow_lamp, place), length = 0.0f;

		for (axis = 0; axis < xr_light_count; axis++)
			all += shadow_lamp_at(&xr_lights[axis], place);
		if (!(own > 0.0f))
			return;
		left = 1.0f - (1.0f - part->share) * own / all;
		for (axis = 0; axis < 3; axis++)
		{
			light[axis] = shadow_lamp->position[axis] - place[axis];
			length += light[axis] * light[axis];
		}
		length = 1.0f / xr_sqrtf(length + 1.0e-6f);
		for (axis = 0; axis < 3; axis++)
			light[axis] *= length;
	}
	/* (as xr_mesh_draw has it: no more nodes, and vertices with a normal) */
	if (!part->seen || !(part->away < SHADOW_RECEIVE_DISTANCE * SHADOW_RECEIVE_DISTANCE) ||
		(part->kind == XR_MESH_SKINNED && part->node_count > XR_MESH_SHADE_NODE_MAXIMUM) ||
		!((const unsigned short *)(part->vertices + part->position_offset))[3])
		return;
	memset(&mesh, 0, sizeof(mesh));
	mesh.kind = part->kind;
	mesh.vertices = part->vertices;
	mesh.vertex_stride = part->stride;
	mesh.vertex_count = part->vertex_count;
	mesh.position_offset = part->position_offset;
	mesh.node_offset = part->node_offset;
	mesh.weight_offset = part->weight_offset;
	mesh.indices = part->indices;
	mesh.index_count = part->index_count;
	mesh.primitive = part->primitive;
	mesh.nodes = shadows.room->nodes[part->node_row];
	mesh.node_count = part->node_count;
	mesh.nodes_serial = 0x80000000UL | part->node_row;
	memcpy(mesh.position_scale, part->scale, sizeof(part->scale));
	memcpy(mesh.position_shift, part->shift, sizeof(part->shift));
	mesh.view_projection = shadows.projection;
	mesh.reversed_depth = shadows.reversed_depth;
	mesh.texture_scale[0] = mesh.texture_scale[1] = 1.0f;
	mesh.color[0] = mesh.color[1] = mesh.color[2] = mesh.color[3] = 1.0f;
	mesh.combine = shadow_soft ? XR_COMBINE_COLOR_ALPHA : XR_COMBINE_MODULATE;
	mesh.blend = XR_BLEND_MULTIPLY;
	mesh.alpha_test = -1;
	mesh.depth = XR_DEPTH_READ;
	mesh.cull = part->cull;
	mesh.shade = 1;
	mesh.shade_constants[0][0] = mesh.shade_constants[1][2] = 1.0f;
	mesh.shade_constants[1][0] = 2.0f;
	mesh.shade_constants[1][1] = -1.0f;
	mesh.shade_constants[1][3] = left;
	for (channel = 0; channel < 3; channel++)
	{
		for (axis = 0; axis < 3; axis++)
			mesh.shade_constants[2 + channel][axis] = (left - 1.0f) * light[axis];
		mesh.shade_constants[8 + channel][3] = 1.0f;
	}
	xr_mesh_draw(&mesh);
}

/* one light's shadows of the objects noted, into the stencil and on the objects themselves; 0: it throws none */
static unsigned long shadow_pass(const struct xr_light *lamp)
{
	const unsigned long total = shadows.part_count;
	unsigned long triangles = 0, done = 0, left = total;

	shadow_lamp = lamp;
	while (left)
	{
		unsigned long index, nearest = 0;
		struct shadow_part part;

		for (index = 1; index < left; index++)
			nearest = shadows.parts[index].away < shadows.parts[nearest].away ? index : nearest;
		/* (the drawn ones are kept behind the others, the nearest last, for shadow_receive) */
		part = shadows.parts[nearest];
		shadows.parts[nearest] = shadows.parts[--left];
		shadows.parts[left] = part;
		if (lamp)
		{
			const float (*rows)[4] = (const float (*)[4])shadows.room->nodes[part.node_row];
			const float place[3] = { rows[0][3], rows[1][3], rows[2][3] };

			if (!(shadow_lamp_at(lamp, place) > 0.0f))
				continue;
		}
		else if (part.light[0] == 0.0f && part.light[1] == 0.0f && part.light[2] == 0.0f)
			continue;
		triangles += part.index_count / 3;
		if (triangles > SHADOW_TRIANGLES || !shadow_draw_part(&part))
		{
			shadows.dropped += ++left;
			break;
		}
		done++;
	}
	if (done)
	{
		unsigned long index = total;

		xr_state_stencil(shadow_soft ? XR_STENCIL_WHERE_COUNTED_ONCE_ALPHA : XR_STENCIL_WHERE_COUNTED_ONCE);
		while (index-- > left)
			shadow_receive(&shadows.parts[index]);
	}
	return done;
}

/* over the view, by that stencil */
static void shadow_rectangle(int stencil, int blend, unsigned long color)
{
	const struct xr_viewport *viewport = xr_viewport();
	struct xr_2d_state state;

	xr_2d_state_default(&state);
	state.blend = blend;
	xr_state_stencil(stencil);
	xr_2d_rectangle(&state, (float)viewport->left, (float)viewport->top, (float)viewport->right,
		(float)viewport->bottom, 0.0f, 0.0f, 0.0f, 0.0f, color);
}

/* HALO3_XBOX_SHADOWS with an h (stencil,hard): the edges are the stencil's own */
static int shadow_hard(void)
{
	static int hard = -1;

	if (hard < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_SHADOWS");

		hard = text && strchr(text, 'h') != NULL;
	}
	return hard;
}

/* the shadows of what the view's opaque meshes noted, over the world */
void xr_game_shadows(void)
{
	unsigned long at;
	int index, drawn = 0;

	if (!xr_shadow_marking)
		return;
	xr_shadow_marking = 0;
	if (shadows.frame != xr_frame_count() + 1)
	{
		shadows.frame = xr_frame_count() + 1;
		shadows.ring_used = 0;
		xr_fence_wait(shadows.fence[shadows.frame & 1]);
	}
	/* ponytail: the lamps' shadows below keep hard edges: there the stencil holds back light being added, which a smoothed picture
	cannot; a lamp's light would have to be drawn into a picture of its own first */
	shadow_soft = shadows.part_count && !shadow_hard() && xr_soft_ready();
	if (shadow_soft)
		shadow_rectangle(XR_STENCIL_ALPHA, XR_BLEND_OPAQUE, 0xFFFFFFFFUL);
	if (shadow_pass(NULL))
	{
		if (shadow_soft)
			shadow_rectangle(XR_STENCIL_WHERE_COUNTED_ONCE_ALPHA, XR_BLEND_MULTIPLY, SHADOW_DARKNESS << 24);
		else
			shadow_rectangle(XR_STENCIL_WHERE_COUNTED_ONCE, XR_BLEND_MULTIPLY, SHADOW_DARKNESS);
		drawn = 1;
	}
	xr_state_stencil(XR_STENCIL_OFF);
	if (shadow_soft && drawn)
		xr_soft_draw();
	shadow_soft = 0;
	for (index = 0; index < xr_light_count && (shadows.level_count || xr_shadow_lamps()); index++)
	{
		const int counted = xr_lights[index].casts && shadow_pass(&xr_lights[index]);

		xr_state_stencil(counted ? XR_STENCIL_WHERE_NOT_COUNTED : XR_STENCIL_OFF);
		for (at = 0; at < shadows.level_count; at++)
		{
			shadows.room->level[at].lamp = 1 + index;
			xr_mesh_draw(&shadows.room->level[at]);
		}
		if (counted)
			shadow_rectangle(XR_STENCIL_WHERE_COUNTED_ONCE, XR_BLEND_MULTIPLY, 0xFFFFFFFFUL);
		drawn |= counted;
	}
	if (drawn)
		shadows.fence[shadows.frame & 1] = xr_fence_after_draws();
	shadows.part_count = shadows.level_count = 0;
	xr_state_stencil(XR_STENCIL_OFF);
}
