/*
XR_MESH.C

The game's meshes on the NV2A: indexed triangles whose vertices the GPU
reads where the game keeps them, one texture, the material's colour.

Vertices. The game's vertex buffers are in the layouts the Xbox 360's
shaders declared (in the processor's byte order once the game has loaded
them): a world vertex has its position and texture coordinates as floats; a
rigid or skinned one has them as unsigned 16-bit numbers packed into the
model's bounding box and its texture rectangle, and a skinned one adds four
node numbers and four weights as bytes. The NV2A fetches floats, bytes and
signed 16-bit numbers, so nothing is copied or converted: the vertex
programs (programs/xr_mesh.vp, xr_mesh_skinned.vp) repair the sign of the
16-bit numbers and unpack them with constants. The normals and tangents the
buffers also hold (three 10/11/11-bit vectors a vertex) are not read: there
is no lighting here yet, and the NV2A's packed vector has its fields the
other way round (11/11/10), so they will need converting when there is.

The GPU reads physical memory: a vertex buffer is drawn only if it is one
run of physical memory the GPU's window covers (xr_physical_run), which the
game's pool is. Its memory is the game's: a page the game's pager reuses
while a frame that drew from it is still in the push buffer shows as wrong
triangles for that frame. Nothing here holds the pager back yet.

Indices go into the push buffer, two to a word, as the retail runtime sent
them. A triangle strip's index of 0xFFFF ends one strip and starts the next
(the Xbox 360's primitive restart; no buffer has that many vertices).

Nodes. A rigid mesh's one node is three of the mesh constants. A skinned
mesh's nodes fill the constant table from its entry 0 up to the mesh
constants (XR_MESH_NODE_MAXIMUM of them), where the skinned program's address
register reaches; they are sent again only when they changed (the caller's
serial number), when something else wrote into those entries (the 2D
program's constants are among them), and at each frame's first use.

Depth. The game's projection gives clip depth 0 at the near plane and 1 at
the far one, or the reverse when its "floating point" depth mode is on; the
programs' depth constants turn either into the depth buffer's units with the
near plane at 0, so the one depth test (less or equal, the core's baseline)
serves both.

NOT RUN YET: nothing here has drawn a triangle. In particular the address
register's range on the console (the skinned program gives it -32 to 136),
the sign repair's exactness, and the triangles' facing for the cull modes
are from reading, not from a picture.
*/

#include <string.h>

#include "xr_internal.h"

/* 16-bit numbers as 0 to 1 */
#define UNSIGNED_SHORT_SCALE (1.0f / 65535.0f)
/* the retail runtime's offset from clip space to pixel centres (xr_2d.c) */
#define PIXEL_CENTER 0.53125f

static struct
{
	unsigned long frame;        /* of the last draw, + 1 (0: none yet) */
	/* the nodes the table holds */
	int nodes_loaded;
	const float *nodes;
	unsigned long node_count, nodes_serial, table_writes;
	/* since the statistics were last read */
	unsigned long draws, indices, refused;
	/* (h3_terrain.py) terrain parts drawn with their layers, the second passes, their indices */
	unsigned long terrain_draws, terrain_passes, terrain_indices;
	float screen_scale[4];      /* the last draw's, for xr_mesh_draw_again */
} meshes;

void xr_mesh_statistics(unsigned long *draws, unsigned long *indices, unsigned long *refused)
{
	*draws = meshes.draws;
	*indices = meshes.indices;
	*refused = meshes.refused;
	meshes.draws = meshes.indices = meshes.refused = 0;
}

static void set4(float *out, float x, float y, float z, float w)
{
	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

/* the indices of one primitive run, between its begin and end */
static void push_indices(int primitive, const unsigned short *indices, unsigned long count)
{
	unsigned long *p;

	xr_push_primitive_room(count / 2 + count / 4094 + 8);
	xr_push_end(xr_push1(xr_push_begin(2), NV097_SET_BEGIN_END, (unsigned long)primitive));
	while (count >= 2)
	{
		/* two indices a word; a method header counts up to 2047 words */
		unsigned long batch = count / 2 > 2047 ? 2047 : count / 2;

		p = xr_push_begin(batch + 1);
		p[0] = XR_METHOD_SAME(batch, NV097_ARRAY_ELEMENT16);
		memcpy(p + 1, indices, batch * 2 * sizeof(unsigned short));
		xr_push_end(p + 1 + batch);
		indices += batch * 2;
		count -= batch * 2;
	}
	p = xr_push_begin(4);
	if (count)
		p = xr_push1(p, NV097_ARRAY_ELEMENT32, indices[0]);
	p = xr_push1(p, NV097_SET_BEGIN_END, 0);
	xr_push_end(p);
}

/* (h3_vbcopy.py) Vertices the GPU cannot read where they lie (a buffer across a join of the pool's pieces, on a
console whose kernel manages 128 MB): copied for the frame into a block of the renderer's own, which the GPU reaches.
The block's halves are taken frame by frame; a half is written again only once the GPU has passed the fence after
the last draw that read it. HALO3_XBOX_VERTEX_COPY=0: never (such a mesh is left out, as before). */
#define VERTEX_COPY_MEMO 8
char *port_xbox_getenv(const char *name);
extern int xr_texture_cache_written;   /* xr_texture.c */
int xr_texture_cache_vertex_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes);
int xr_texture_cache_normal_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes);

static struct
{
	unsigned char *block;
	unsigned long physical, half_bytes, used, frame, fence[2];
	int mode, failed, pending, dirty;
	/* this frame's copies, so that a buffer drawn part after part is copied once */
	struct
	{
		const void *data;
		unsigned long bytes, physical;
	} memo[VERTEX_COPY_MEMO];
	int memo_count, memo_next;
	unsigned long copies, refused;
} vertex_copy;

/* 1 copies when needed (the default), 2 never (HALO3_XBOX_VERTEX_COPY=0), 3 also every skinned mesh's vertices
whether needed or not (HALO3_XBOX_VERTEX_COPY=2: a test of the copies on a console where nothing straddles a join) */
static int vertex_copy_mode(void)
{
	if (!vertex_copy.mode)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_VERTEX_COPY");

		vertex_copy.mode = text && text[0] == '0' ? 2 : text && text[0] == '2' ? 3 : 1;
		if (vertex_copy.mode == 2)
			xr_log("vertex copies: off (HALO3_XBOX_VERTEX_COPY=0): a mesh the GPU cannot read where it lies is left out");
		else if (vertex_copy.mode == 3)
			xr_log("vertex copies: every skinned mesh drawn from a copy (HALO3_XBOX_VERTEX_COPY=2, a test)");
	}
	return vertex_copy.mode;
}

static unsigned long copy_for_gpu(const void *data, unsigned long bytes)
{
	unsigned long frame, aligned, at;
	int index;

	if (!data || !bytes)
		return 0;
	if (vertex_copy_mode() == 2)
		return 0;
	if (!vertex_copy.block && !vertex_copy.failed)
	{
		/* (disc 61) the texture cache's last part, set aside at its start (xr_texture.c): memory the renderer has had
		since it started. Disc 60 asked the kernel for a block of its own at the first copy, and on consoles whose
		kernel had little left by then the game could no longer open the main menu's map (the "dirty disc" stop). */
		unsigned char *memory = NULL;
		unsigned long physical = 0, bytes = 0;

		if (xr_texture_cache_vertex_space(&memory, &physical, &bytes) && bytes >= 2UL * 64UL * 1024UL)
		{
			vertex_copy.block = memory;
			vertex_copy.physical = physical;
			vertex_copy.half_bytes = (bytes / 2) & ~4095UL;
			xr_log("vertex copies: 2 x %lu KB of the texture cache at physical %08lx, for vertices the GPU cannot read "
				"where they lie", vertex_copy.half_bytes / 1024, vertex_copy.physical);
		}
		else
		{
			vertex_copy.failed = 1;
			xr_log("vertex copies: the texture cache set no room aside: such meshes stay undrawn");
		}
	}
	if (!vertex_copy.block)
		return 0;
	frame = xr_frame_count();
	if (frame != vertex_copy.frame)
	{
		vertex_copy.frame = frame;
		vertex_copy.used = 0;
		vertex_copy.memo_count = vertex_copy.memo_next = 0;
		/* the half this frame takes: the GPU past the last draw that read it (at once, almost always) */
		xr_fence_wait(vertex_copy.fence[frame & 1]);
	}
	for (index = 0; index < vertex_copy.memo_count; index++)
	{
		if (vertex_copy.memo[index].data == data && vertex_copy.memo[index].bytes >= bytes)
		{
			vertex_copy.pending = 1;
			return vertex_copy.memo[index].physical;
		}
	}
	aligned = (bytes + 63UL) & ~63UL;
	if (aligned > vertex_copy.half_bytes - vertex_copy.used)
	{
		if (vertex_copy.refused++ < 8)
			xr_log("vertex copies: %lu bytes at %p do not fit this frame's half (%lu of %lu KB taken): left out", bytes,
				data, vertex_copy.used / 1024, vertex_copy.half_bytes / 1024);
		return 0;
	}
	at = (frame & 1) * vertex_copy.half_bytes + vertex_copy.used;
	memcpy(vertex_copy.block + at, data, bytes);
	/* Write-combined staging only needs sfence; cached memory needs wbinvd. */
	if (xr_texture_cache_is_wc())
		__asm__ __volatile__("sfence" ::: "memory");
	else
	{
		xr_texture_cache_written = 1;
		vertex_copy.dirty = 1;
	}
	vertex_copy.used += aligned;
	vertex_copy.memo[vertex_copy.memo_next].data = data;
	vertex_copy.memo[vertex_copy.memo_next].bytes = bytes;
	vertex_copy.memo[vertex_copy.memo_next].physical = vertex_copy.physical + at;
	vertex_copy.memo_next = (vertex_copy.memo_next + 1) % VERTEX_COPY_MEMO;
	if (vertex_copy.memo_count < VERTEX_COPY_MEMO)
		vertex_copy.memo_count++;
	vertex_copy.pending = 1;
	if (vertex_copy.copies++ < 16)
		xr_log("vertices at %p (%lu bytes): not one run of memory the GPU reads, drawn from a copy", data, bytes);
	return vertex_copy.physical + at;
}

/* after a draw: the fence the half of the copies it read waits for before it is written again */
static void copy_draw_done(void)
{
	if (vertex_copy.pending)
	{
		vertex_copy.fence[vertex_copy.frame & 1] = xr_fence_after_draws();
		vertex_copy.pending = 0;
	}
}

/* (h3_fpshade) Normals for the shaded programs (xr_mesh_shaded.vp, xr_mesh_skinned_shaded.vp). The console's maps
carry no normals (the converter's geometry strip took them out: only the Xbox 360's shaders read them), so they are
worked out here from the mesh's own triangles, as a modelling tool does: each vertex the sum of the faces around it,
weighted by their areas. Halo's models split their vertices along hard edges, so those stay hard. A mesh's normals
are kept, four bytes a vertex (x, y, z as 0 to 255 for -1 to 1, then 255), in a pool the GPU reads, for as long as
its vertices are where they were and the same (a few of them are compared at every draw: the game's pager may put
other vertices there); a part the mesh had not drawn before adds its triangles and the normals are worked out again.
Which side is out: the one that gives the triangles a positive volume around the mesh's middle. */
/* (build 81) The Covenant drew about two frames a second on the emulator, this thread 60-70% in normals_build. The
128 MB test here (nx_physical_top) has said 64 MB since the pool moved into memory the kernel does not manage, so
128 MB consoles had the 64 MB cache: 256 KB and 32 meshes, asked of the kernel at the first shaded draw. A scene of
more meshes than that missed on every draw (the oldest mesh made way for the next, every frame), each miss leaked its
space, and the full pool was emptied and filled again and again (third-person parts unshaded in between). Now: the
space after the texture cache taken at the start (1 MB where the title has 128 MB: xr_texture.c), up to 256 meshes
found by a hash of their vertices, their space taken first-fit from the gaps; when no gap is big enough, the meshes
no draw used in the last two frames (and whose last draw the GPU has passed) give theirs back; only a frame whose own
meshes do not fit empties the whole pool, as before. A part added to the mesh worked out last adds its triangles to
the sums kept from then: the same additions in the same order as working out all its parts again. */
#define NORMAL_LARGE_ENTRIES 256
#define NORMAL_SMALL_ENTRIES 32
#define NORMAL_SMALL_POOL_BYTES (256UL * 1024UL)
#define NORMAL_HASH_SIZE 512
/* a pool that fills again this soon after its last refill is not refilled for third-person parts */
#define NORMAL_REFILL_FRAMES 30
#define NORMAL_PARTS 24
#define NORMAL_VERTEX_MAXIMUM 32768UL
/* the sums kept for the mesh's next part: up to this many vertices (12 bytes each, under the heap's 128 KB) */
#define NORMAL_KEEP_VERTICES 10900UL
/* a part's index count; its top bit: a strip */
#define NORMAL_STRIP 0x80000000UL
/* seconds between the normals' lines in the log */
#define NORMAL_LOG_SECONDS 10ULL
#ifndef PAGE_READWRITE
#define PAGE_READWRITE 0x04
#endif
#ifndef PAGE_WRITECOMBINE
#define PAGE_WRITECOMBINE 0x400
#endif
#include <math.h>
#include <stdlib.h>

static struct normal_entry
{
	const void *vertices; /* NULL: a free entry */
	unsigned long vertex_count, stride, position_offset, check, offset, bytes, used_frame, fence, serial;
	float scale[3];
	short part_count, next; /* next: the entry after this one in its hash chain, -1 none */
	struct
	{
		const unsigned short *indices;
		unsigned long count; /* | NORMAL_STRIP */
	} parts[NORMAL_PARTS];
} normal_entries[NORMAL_LARGE_ENTRIES];

static short normal_hash[NORMAL_HASH_SIZE];
/* the pool's free space: gaps in the order of their offsets */
static struct
{
	unsigned long offset, bytes;
} normal_gaps[NORMAL_LARGE_ENTRIES + 1];
static int normal_gap_count;

static struct
{
	unsigned char *pool;
	unsigned long physical, bytes, refill_frame, serial;
	int tried, entry_limit, live;
	/* since the statistics were last read: shaded draws, builds and their vertices, shaded draws made unshaded */
	unsigned long draws, builds, vertices, refused;
	unsigned long logged, resets;
	/* the sums of the mesh worked out last, for its next part */
	float *kept;
	unsigned long kept_vertices, kept_serial;
	int kept_parts;
	float kept_volume;
	/* the log's window (NORMAL_LOG_SECONDS) and the frame being counted */
	unsigned long long window_from;
	unsigned long frame, frame_meshes, frame_bytes;
	unsigned long w_frames, w_asked, w_found, w_builds, w_added, w_vertices, w_refused, w_sweeps, w_evicted, w_resets;
	unsigned long w_meshes_sum, w_meshes_most, w_bytes_sum, w_bytes_most, w_live_most;
} normals;

void xr_mesh_shade_statistics(unsigned long *draws, unsigned long *builds, unsigned long *vertices, unsigned long *refused)
{
	*draws = normals.draws;
	*builds = normals.builds;
	*vertices = normals.vertices;
	*refused = normals.refused;
	normals.draws = normals.builds = normals.vertices = normals.refused = 0;
}

/* a few of the mesh's positions, folded into a word */
static unsigned long normal_check(const struct xr_mesh *mesh)
{
	const unsigned char *base = (const unsigned char *)mesh->vertices + mesh->position_offset;
	const unsigned long n = mesh->vertex_count, stride = mesh->vertex_stride;
	const unsigned long picks[4] = { 0, n / 3, (2 * n) / 3, n - 1 };
	unsigned long check = n * 2654435761UL;
	int i;

	for (i = 0; i < 4; i++)
	{
		const unsigned short *p = (const unsigned short *)(base + picks[i] * stride);

		check = ((check << 5) | (check >> 27)) ^ ((unsigned long)p[0] | ((unsigned long)p[1] << 16));
		check = ((check << 5) | (check >> 27)) ^ ((unsigned long)p[2] | ((unsigned long)p[3] << 16));
	}
	return check;
}

/* a packed vertex's position in the model's units (the bounding box's corner left out: only differences count) */
static void normal_position(const struct normal_entry *entry, unsigned long vertex, float out[3])
{
	const unsigned short *p = (const unsigned short *)((const unsigned char *)entry->vertices + vertex * entry->stride +
		entry->position_offset);

	out[0] = (float)p[0] * entry->scale[0];
	out[1] = (float)p[1] * entry->scale[1];
	out[2] = (float)p[2] * entry->scale[2];
}

/* (middle: the box's middle, 32767.5 times the scale; the positions run 0 to 65535 times it) */
static void normal_triangle(const struct normal_entry *entry, const float *middle, float *sum, float *volume,
	unsigned long a, unsigned long b, unsigned long c)
{
	float p0[3], p1[3], p2[3], e1[3], e2[3], face[3];
	int axis;

	if (a >= entry->vertex_count || b >= entry->vertex_count || c >= entry->vertex_count || a == b || b == c || a == c)
		return;
	normal_position(entry, a, p0);
	normal_position(entry, b, p1);
	normal_position(entry, c, p2);
	for (axis = 0; axis < 3; axis++)
	{
		e1[axis] = p1[axis] - p0[axis];
		e2[axis] = p2[axis] - p0[axis];
		p0[axis] -= middle[axis];
	}
	face[0] = e1[1] * e2[2] - e1[2] * e2[1];
	face[1] = e1[2] * e2[0] - e1[0] * e2[2];
	face[2] = e1[0] * e2[1] - e1[1] * e2[0];
	/* (six times the volume of the tetrahedron from the middle: p0 . (e1 x e2)) */
	*volume += p0[0] * face[0] + p0[1] * face[1] + p0[2] * face[2];
	for (axis = 0; axis < 3; axis++)
	{
		sum[a * 3 + axis] += face[axis];
		sum[b * 3 + axis] += face[axis];
		sum[c * 3 + axis] += face[axis];
	}
}

static int normals_build(struct normal_entry *entry)
{
	const unsigned long n = entry->vertex_count;
	unsigned char *out = normals.pool + entry->offset;
	float *sum;
	float volume, side, middle[3];
	unsigned long vertex;
	int part, first, axis;

	/* the sums of the mesh's earlier parts, kept from its last working out; else all its parts from nothing */
	if (normals.kept && normals.kept_serial == entry->serial && normals.kept_parts == entry->part_count - 1 &&
		normals.kept_vertices == n)
	{
		sum = normals.kept;
		volume = normals.kept_volume;
		first = entry->part_count - 1;
		normals.w_added++;
	}
	else
	{
		if (normals.kept)
		{
			free(normals.kept);
			normals.kept = NULL;
			normals.kept_serial = 0;
		}
		sum = (float *)malloc(n * 3 * sizeof(float));
		if (!sum)
			return 0;
		memset(sum, 0, n * 3 * sizeof(float));
		volume = 0.0f;
		first = 0;
	}
	for (axis = 0; axis < 3; axis++)
		middle[axis] = 32767.5f * entry->scale[axis];
	for (part = first; part < entry->part_count; part++)
	{
		const unsigned short *indices = entry->parts[part].indices;
		const unsigned long count = entry->parts[part].count & ~NORMAL_STRIP;

		if (entry->parts[part].count & NORMAL_STRIP)
		{
			const unsigned short *run = indices, *end = indices + count;

			while (run < end)
			{
				const unsigned short *stop = run;
				long j;

				while (stop < end && *stop != 0xFFFF)
					stop++;
				/* (a strip's every other triangle runs the other way round) */
				for (j = 0; j + 2 < stop - run; j++)
				{
					if (j & 1)
						normal_triangle(entry, middle, sum, &volume, run[j + 1], run[j], run[j + 2]);
					else
						normal_triangle(entry, middle, sum, &volume, run[j], run[j + 1], run[j + 2]);
				}
				run = stop + 1;
			}
		}
		else
		{
			unsigned long i;

			for (i = 0; i + 2 < count; i += 3)
				normal_triangle(entry, middle, sum, &volume, indices[i], indices[i + 1], indices[i + 2]);
		}
	}
	side = volume < 0.0f ? -1.0f : 1.0f;
	for (vertex = 0; vertex < n; vertex++)
	{
		const float *s = sum + vertex * 3;
		const float length = s[0] * s[0] + s[1] * s[1] + s[2] * s[2];
		unsigned char *bytes = out + vertex * 4;

		if (length > 1.0e-20f)
		{
			const float scale = side * 127.5f / xr_sqrtf(length);

			for (axis = 0; axis < 3; axis++)
			{
				const float value = s[axis] * scale + 128.0f;

				bytes[axis] = (unsigned char)(value < 0.0f ? 0.0f : value > 255.0f ? 255.0f : value);
			}
		}
		else
		{
			/* (a vertex no triangle drawn so far uses: up) */
			bytes[0] = 128;
			bytes[1] = 128;
			bytes[2] = 255;
		}
		bytes[3] = 255;
	}
	if (n <= NORMAL_KEEP_VERTICES)
	{
		normals.kept = sum;
		normals.kept_serial = entry->serial;
		normals.kept_parts = entry->part_count;
		normals.kept_vertices = n;
		normals.kept_volume = volume;
	}
	else
	{
		free(sum);
		normals.kept = NULL;
		normals.kept_serial = 0;
	}
	normals.builds++;
	normals.vertices += n;
	normals.w_builds++;
	normals.w_vertices += n;
	if (normals.logged < 24)
	{
		normals.logged++;
		xr_log("normals: %lu vertices at %p (%d parts), outward %s, %d meshes in the pool of %lu KB", n,
			entry->vertices, entry->part_count, side > 0.0f ? "as wound" : "against the winding", normals.live,
			normals.bytes / 1024);
	}
	if (xr_texture_cache_is_wc())
		__asm__ __volatile__("sfence" ::: "memory");
	else
	{
		/* (the pool is cached memory: written back before the draw reads it, below) */
		xr_texture_cache_written = 1;
		vertex_copy.dirty = 1;
	}
	return 1;
}

static unsigned normal_hash_of(const void *vertices)
{
	const unsigned long v = (unsigned long)vertices;

	return (unsigned)(((v >> 4) ^ (v >> 13) ^ (v >> 22)) & (NORMAL_HASH_SIZE - 1));
}

/* no meshes: the whole pool one gap */
static void normals_empty(void)
{
	int i;

	memset(normal_entries, 0, sizeof(normal_entries));
	for (i = 0; i < NORMAL_HASH_SIZE; i++)
		normal_hash[i] = -1;
	normal_gaps[0].offset = 0;
	normal_gaps[0].bytes = normals.bytes;
	normal_gap_count = 1;
	normals.live = 0;
	normals.kept_serial = 0;
}

/* space for a mesh's normals from the first gap it fits */
static int normal_take(unsigned long need, unsigned long *offset)
{
	int i;

	for (i = 0; i < normal_gap_count; i++)
	{
		if (normal_gaps[i].bytes >= need)
		{
			*offset = normal_gaps[i].offset;
			normal_gaps[i].offset += need;
			normal_gaps[i].bytes -= need;
			if (!normal_gaps[i].bytes)
			{
				memmove(&normal_gaps[i], &normal_gaps[i + 1], (size_t)(normal_gap_count - i - 1) * sizeof(normal_gaps[0]));
				normal_gap_count--;
			}
			return 1;
		}
	}
	return 0;
}

static int normal_free_entry(void)
{
	int i;

	if (normals.live >= normals.entry_limit)
		return -1;
	for (i = 0; i < normals.entry_limit; i++)
	{
		if (!normal_entries[i].vertices)
			return i;
	}
	return -1;
}

static void normal_unlink(int index)
{
	struct normal_entry *e = &normal_entries[index];
	short *link = &normal_hash[normal_hash_of(e->vertices)];

	while (*link >= 0 && *link != index)
		link = &normal_entries[*link].next;
	if (*link == index)
		*link = e->next;
	e->vertices = NULL;
	e->next = -1;
	normals.live--;
}

/* the meshes no draw used in the last two frames, whose last draw the GPU has passed, give their space back; the gaps
are then worked out again from the meshes left */
static void normals_sweep(unsigned long frame)
{
	short order[NORMAL_LARGE_ENTRIES];
	unsigned long cursor = 0;
	int count = 0, i, j;

	normals.w_sweeps++;
	for (i = 0; i < normals.entry_limit; i++)
	{
		const struct normal_entry *e = &normal_entries[i];

		if (!e->vertices)
			continue;
		if (e->used_frame + 2 <= frame && xr_fence_passed(e->fence))
		{
			normal_unlink(i);
			normals.w_evicted++;
			continue;
		}
		for (j = count; j > 0 && normal_entries[order[j - 1]].offset > e->offset; j--)
			order[j] = order[j - 1];
		order[j] = (short)i;
		count++;
	}
	normal_gap_count = 0;
	for (i = 0; i < count; i++)
	{
		const struct normal_entry *e = &normal_entries[order[i]];

		if (e->offset > cursor)
		{
			normal_gaps[normal_gap_count].offset = cursor;
			normal_gaps[normal_gap_count].bytes = e->offset - cursor;
			normal_gap_count++;
		}
		cursor = e->offset + e->bytes;
	}
	if (normals.bytes > cursor)
	{
		normal_gaps[normal_gap_count].offset = cursor;
		normal_gaps[normal_gap_count].bytes = normals.bytes - cursor;
		normal_gap_count++;
	}
}

/* a new frame of shaded draws: the last one counted, and every NORMAL_LOG_SECONDS two lines in the log */
static void normals_new_frame(unsigned long frame)
{
	unsigned long long now;

	if (normals.frame)
	{
		normals.w_frames++;
		normals.w_meshes_sum += normals.frame_meshes;
		normals.w_bytes_sum += normals.frame_bytes;
		if (normals.frame_meshes > normals.w_meshes_most)
			normals.w_meshes_most = normals.frame_meshes;
		if (normals.frame_bytes > normals.w_bytes_most)
			normals.w_bytes_most = normals.frame_bytes;
	}
	if ((unsigned long)normals.live > normals.w_live_most)
		normals.w_live_most = (unsigned long)normals.live;
	normals.frame = frame;
	normals.frame_meshes = normals.frame_bytes = 0;
	now = nx_microseconds();
	if (!normals.window_from)
	{
		normals.window_from = now;
		return;
	}
	if (now - normals.window_from < NORMAL_LOG_SECONDS * 1000000ULL)
		return;
	if (normals.w_frames)
	{
		unsigned long free_bytes = 0, texture_bytes, texture_count, evictions;
		int i;

		for (i = 0; i < normal_gap_count; i++)
			free_bytes += normal_gaps[i].bytes;
		xr_texture_cache_usage(&texture_bytes, &texture_count, &evictions);
		xr_log("normals: %lu frames: a frame's meshes %lu (at most %lu), their normals %lu KB (at most %lu KB); the pool "
			"%lu KB, %lu KB taken by %d meshes (at most %lu)", normals.w_frames, normals.w_meshes_sum / normals.w_frames,
			normals.w_meshes_most, normals.w_bytes_sum / normals.w_frames / 1024, normals.w_bytes_most / 1024,
			normals.bytes / 1024, (normals.bytes - free_bytes) / 1024, normals.live, normals.w_live_most);
		xr_log("normals: %lu parts asked, %lu found, %lu built (%lu adding a part, %lu vertices), %lu refused; %lu sweeps "
			"freed %lu meshes, %lu emptied the pool; textures %lu KB", normals.w_asked, normals.w_found, normals.w_builds,
			normals.w_added, normals.w_vertices, normals.w_refused, normals.w_sweeps, normals.w_evicted,
			normals.w_resets, texture_bytes / 1024);
	}
	normals.window_from = now;
	normals.w_frames = normals.w_asked = normals.w_found = normals.w_builds = normals.w_added = normals.w_vertices = 0;
	normals.w_refused = normals.w_sweeps = normals.w_evicted = normals.w_resets = 0;
	normals.w_meshes_sum = normals.w_meshes_most = normals.w_bytes_sum = normals.w_bytes_most = normals.w_live_most = 0;
}

/* the physical address of the mesh's normals, worked out if need be; 0: none (the draw is then made unshaded) */
static unsigned long normals_for(const struct xr_mesh *mesh)
{
	struct normal_entry *entry = NULL;
	const unsigned long frame = xr_frame_count() + 1;
	unsigned long check;
	float scale[3];
	unsigned bucket;
	int index, part;

	if (!mesh->indices || mesh->index_count < 3 || mesh->vertex_count < 3 || mesh->vertex_count > NORMAL_VERTEX_MAXIMUM ||
		mesh->vertex_stride < mesh->position_offset + 8)
		return 0;
	if (!normals.pool)
	{
		/* (main session, 2026-12-03) the space the texture cache took for the pool at the start (128 MB); else a
		block of the kernel's, as on 64 MB */
		unsigned char *space = NULL;
		unsigned long space_physical = 0, space_bytes = 0;

		if (normals.tried)
			return 0;
		normals.tried = 1;
		if (xr_texture_cache_normal_space(&space, &space_physical, &space_bytes) &&
			space_bytes >= NORMAL_SMALL_POOL_BYTES)
		{
			normals.pool = space;
			normals.physical = space_physical;
			normals.bytes = space_bytes;
		}
		else
		{
			unsigned long prot = xr_texture_cache_is_wc() ? (PAGE_READWRITE | PAGE_WRITECOMBINE) : PAGE_READWRITE;

			normals.pool = nx_physical_alloc(NORMAL_SMALL_POOL_BYTES, 0xffffffffUL, 4096, prot);
			if (!normals.pool && (prot & PAGE_WRITECOMBINE))
				normals.pool = nx_physical_alloc(NORMAL_SMALL_POOL_BYTES, 0xffffffffUL, 4096, PAGE_READWRITE);
			normals.physical = normals.pool ? xr_physical_run(normals.pool, NORMAL_SMALL_POOL_BYTES) : 0;
			normals.bytes = NORMAL_SMALL_POOL_BYTES;
		}
		normals.entry_limit = normals.bytes > NORMAL_SMALL_POOL_BYTES ? NORMAL_LARGE_ENTRIES : NORMAL_SMALL_ENTRIES;
		if (!normals.physical)
		{
			xr_log("normals: no memory the GPU reads for %lu KB of normals: objects are drawn unshaded",
				normals.bytes / 1024);
			if (normals.pool && normals.pool != space)
				nx_physical_free(normals.pool);
			normals.pool = NULL;
			return 0;
		}
		normals_empty();
		xr_log("normals: %lu KB at physical %08lx for the shaded objects' normals, up to %d meshes", normals.bytes / 1024,
			normals.physical, normals.entry_limit);
	}
	if (frame != normals.frame)
		normals_new_frame(frame);
	normals.w_asked++;
	check = normal_check(mesh);
	scale[0] = mesh->position_scale[0] * UNSIGNED_SHORT_SCALE;
	scale[1] = mesh->position_scale[1] * UNSIGNED_SHORT_SCALE;
	scale[2] = mesh->position_scale[2] * UNSIGNED_SHORT_SCALE;
	bucket = normal_hash_of(mesh->vertices);
	for (index = normal_hash[bucket]; index >= 0; index = normal_entries[index].next)
	{
		struct normal_entry *e = &normal_entries[index];

		if (e->vertices == mesh->vertices && e->vertex_count == mesh->vertex_count && e->stride == mesh->vertex_stride)
		{
			entry = e;
			break;
		}
	}
	/* other vertices where these were: worked out again from this part on */
	if (entry && (entry->check != check || entry->position_offset != mesh->position_offset ||
		entry->scale[0] != scale[0] || entry->scale[1] != scale[1] || entry->scale[2] != scale[2]))
	{
		entry->check = check;
		entry->position_offset = mesh->position_offset;
		entry->scale[0] = scale[0];
		entry->scale[1] = scale[1];
		entry->scale[2] = scale[2];
		entry->part_count = 0;
		entry->serial = ++normals.serial;
	}
	if (!entry)
	{
		const unsigned long need = (mesh->vertex_count * 4UL + 63UL) & ~63UL;
		unsigned long offset = 0;
		int slot = normal_free_entry();

		if (slot < 0 || !normal_take(need, &offset))
		{
			normals_sweep(frame);
			if (slot < 0)
				slot = normal_free_entry();
			if (slot < 0 || !normal_take(need, &offset))
			{
				/* this frame's own meshes do not fit: as before, a third-person part goes unshaded if the pool
				was emptied a moment ago, else all of it is taken again once the GPU has drawn from what it holds */
				if (mesh->shade != 2 && normals.refill_frame && frame - normals.refill_frame < NORMAL_REFILL_FRAMES)
				{
					normals.w_refused++;
					return 0;
				}
				normals.refill_frame = frame;
				xr_fence_wait(xr_fence_after_draws());
				normals_empty();
				normals.w_resets++;
				if (normals.resets++ < 8)
					xr_log("normals: this frame's meshes fill the pool: all of it taken again");
				slot = 0;
				if (!normal_take(need, &offset))
					return 0;
			}
		}
		entry = &normal_entries[slot];
		memset(entry, 0, sizeof(*entry));
		entry->vertices = mesh->vertices;
		entry->vertex_count = mesh->vertex_count;
		entry->stride = mesh->vertex_stride;
		entry->position_offset = mesh->position_offset;
		entry->check = check;
		entry->scale[0] = scale[0];
		entry->scale[1] = scale[1];
		entry->scale[2] = scale[2];
		entry->offset = offset;
		entry->bytes = need;
		entry->serial = ++normals.serial;
		entry->next = normal_hash[bucket];
		normal_hash[bucket] = (short)slot;
		normals.live++;
	}
	if (entry->used_frame != frame)
	{
		normals.frame_meshes++;
		normals.frame_bytes += entry->bytes;
	}
	entry->used_frame = frame;
	entry->fence = xr_fence_after_draws();
	for (part = 0; part < entry->part_count; part++)
	{
		if (entry->parts[part].indices == mesh->indices &&
			(entry->parts[part].count & ~NORMAL_STRIP) == mesh->index_count)
		{
			normals.w_found++;
			return normals.physical + entry->offset;
		}
	}
	/* (a mesh of more parts than are kept: the normals of the first ones serve) */
	if (entry->part_count >= NORMAL_PARTS)
		return normals.physical + entry->offset;
	entry->parts[entry->part_count].indices = mesh->indices;
	entry->parts[entry->part_count].count = mesh->index_count |
		(mesh->primitive == XR_TRIANGLE_STRIP ? NORMAL_STRIP : 0UL);
	entry->part_count++;
	if (!normals_build(entry))
	{
		entry->part_count--;
		return 0;
	}
	return normals.physical + entry->offset;
}

/* the mesh's triangles: its strips, or its list */
static void push_triangles(const struct xr_mesh *mesh)
{
	if (mesh->primitive == XR_TRIANGLE_STRIP)
	{
		const unsigned short *run = mesh->indices, *end = mesh->indices + mesh->index_count;

		while (run < end)
		{
			const unsigned short *stop = run;

			while (stop < end && *stop != 0xFFFF)
				stop++;
			if (stop - run >= 3)
				push_indices(XR_TRIANGLE_STRIP, run, (unsigned long)(stop - run));
			run = stop + 1;
		}
	}
	else if (mesh->index_count >= 3)
	{
		push_indices(XR_TRIANGLES, mesh->indices, mesh->index_count - mesh->index_count % 3);
	}
}

/* (h3_terrain.py) a colour as the combiners' constants take it: 0xAARRGGBB, each channel 0 to 1 */
static unsigned long combiner_color(const float *rgb)
{
	unsigned long word = 0xFF000000UL;
	int channel;

	for (channel = 0; channel < 3; channel++)
	{
		const float value = rgb[channel] < 0.0f ? 0.0f : rgb[channel] > 1.0f ? 1.0f : rgb[channel];

		word |= (unsigned long)(value * 255.0f + 0.5f) << (16 - 8 * channel);
	}
	return word;
}

/* (build 85) A material's detail map and sheen (struct xr_mesh). Stage 0: R0 = T0 * (T2, the detail map, or C1, one
half) + C0 * (one, or T0's alpha with sheen_mask), C0 the sheen; then R0 = 2 * R0 * V0, and with the lightmap
R0 = 2 * R0 * T1: four times the colour (and the light) times (the texture times the detail map + the sheen), which
is twice the texture times the colour where the detail map is its middle grey and the sheen nothing, as
XR_COMBINE_MODULATE_2X and _LIGHTMAP. The colour before the light keeps the product under one (the light is at most
one, the colour mostly under a half). Alpha: T0's times V0's, as those. Each stage: colour ICW, alpha ICW, colour OCW,
alpha OCW (sum to R0 0xC00, AB to R0 0xC0, 0x10000 times two). */
static const unsigned long sheen_stages[4][3][4] =
{
	/* the colour alone or a colour a vertex, without a detail map; with one */
	{ { 0x08020120UL, 0x18140000UL, 0x00000C00UL, 0x000000C0UL },
	  { 0x0C040000UL, 0x1C300000UL, 0x000200C0UL, 0x000000C0UL } },
	{ { 0x080A0120UL, 0x18140000UL, 0x00000C00UL, 0x000000C0UL },
	  { 0x0C040000UL, 0x1C300000UL, 0x000200C0UL, 0x000000C0UL } },
	/* the lightmap, without a detail map; with one */
	{ { 0x08020120UL, 0x18140000UL, 0x00000C00UL, 0x000000C0UL },
	  { 0x0C040000UL, 0x1C300000UL, 0x000100C0UL, 0x000000C0UL },
	  { 0x0C090000UL, 0x1C300000UL, 0x000100C0UL, 0x000000C0UL } },
	{ { 0x080A0120UL, 0x18140000UL, 0x00000C00UL, 0x000000C0UL },
	  { 0x0C040000UL, 0x1C300000UL, 0x000100C0UL, 0x000000C0UL },
	  { 0x0C090000UL, 0x1C300000UL, 0x000100C0UL, 0x000000C0UL } },
};

/* (build 87) two_detail's second detail map: after the first stage, R0 = 2 * R0 * T3 (its alpha R0's) */
static const unsigned long detail2_stage[4] = { 0x0C0B0000UL, 0x1C200000UL, 0x000100C0UL, 0x000000C0UL };

static void sheen_combine(const struct xr_mesh *mesh, int lit, int detail, int detail2)
{
	unsigned long stages[4][4];
	const int which = (lit ? 2 : 0) + (detail ? 1 : 0);
	const unsigned long count = lit ? 3 : 2;
	unsigned long stage, out = 0;

	for (stage = 0; stage < count; stage++)
	{
		stages[out][0] = sheen_stages[which][stage][0];
		stages[out][1] = sheen_stages[which][stage][1];
		stages[out][2] = sheen_stages[which][stage][2];
		stages[out][3] = sheen_stages[which][stage][3];
		out++;
		if (stage == 0 && detail && detail2)
		{
			stages[out][0] = detail2_stage[0];
			stages[out][1] = detail2_stage[1];
			stages[out][2] = detail2_stage[2];
			stages[out][3] = detail2_stage[3];
			out++;
		}
	}
	/* (the sheen times T0's alpha: D = T0.a, 0x18) */
	if (mesh->sheen_mask)
		stages[0][0] = (stages[0][0] & ~0xFFUL) | 0x18UL;
	/* (ids of their own: xr_water.c has 1 and 2; build 87's two detail maps 0x858 on) */
	xr_state_combiners((detail && detail2 ? 0x858UL + (lit ? 2UL : 0UL) : 0x850UL + (unsigned long)which * 2) +
		(mesh->sheen_mask ? 1 : 0), out, (const unsigned long (*)[4])stages, 0x0000000CUL, 0x00001C80UL);
	xr_state_combiner_factors(combiner_color(mesh->sheen), 0x80808080UL);
}

void xr_mesh_terrain_statistics(unsigned long *draws, unsigned long *passes, unsigned long *indices)
{
	*draws = meshes.terrain_draws;
	*passes = meshes.terrain_passes;
	*indices = meshes.terrain_indices;
	meshes.terrain_draws = meshes.terrain_passes = meshes.terrain_indices = 0;
}

/* (build 84) What the fog fades a draw toward, by the way it is blended into the frame: the fog's colour where it
covers what is behind; nothing (black) where it adds to it, so that it fades away; white where it multiplies the
frame, grey where it multiplies it twice; none where fading cannot be had (the maximum, the blends that take the
frame's own alpha). */
static int fog_target(int blend)
{
	switch (blend)
	{
	case XR_BLEND_OPAQUE:
	case XR_BLEND_ALPHA:
	case XR_BLEND_MOTION_BLUR_STATIC:
	case XR_BLEND_MOTION_BLUR_INHIBIT:
		return XR_FOG_VERTEX;
	case XR_BLEND_ADDITIVE:
	case XR_BLEND_PREMULTIPLIED_ALPHA:
	case XR_BLEND_ADD_SOURCE_TIMES_DESTINATION_ALPHA:
	case XR_BLEND_ADD_SOURCE_TIMES_SOURCE_ALPHA:
	case XR_BLEND_SUBTRACT:
		return XR_FOG_VERTEX_BLACK;
	case XR_BLEND_MULTIPLY:
		return XR_FOG_VERTEX_WHITE;
	case XR_BLEND_DOUBLE_MULTIPLY:
		return XR_FOG_VERTEX_GREY;
	default:
		return XR_FOG_NONE;
	}
}

/* (build 84) The fog over a draw (xr_fog.c): per_vertex, the one mesh program's, with the fog's constants; else one
fog for the draw, at the middle of its box (rigid) or its first node (skinned), as the final combiner's constant. The
mode set; returns it. */
static int mesh_fog(const struct xr_mesh *mesh, int per_vertex, const float *screen_scale)
{
	static float last_point[3];
	static unsigned long last_fog, last_views;
	static int last_known;
	int mode = mesh->fog && xr_fog_active() ? fog_target(mesh->blend) : XR_FOG_NONE;
	float point[3], middle[3];
	unsigned long constant = 0;

	if (mode == XR_FOG_NONE)
	{
		xr_state_fog(XR_FOG_NONE, 0);
		return XR_FOG_NONE;
	}
	if (per_vertex)
	{
		const float *constants = xr_fog_constants(mesh->view_projection, screen_scale);

		xr_state_constants(XR_MESH_CONSTANT_FOG, constants, XR_MESH_FOG_CONSTANTS);
		xr_state_constants(XR_MESH_CONSTANT_SUN, constants + 4 * XR_MESH_FOG_CONSTANTS, 1);
		xr_state_fog(mode, 0);
		return mode;
	}
	mode += XR_FOG_CONSTANT - XR_FOG_VERTEX;
	if (mesh->kind == XR_MESH_SKINNED || !mesh->nodes || !mesh->node_count)
	{
		if (!mesh->nodes || !mesh->node_count)
		{
			xr_state_fog(XR_FOG_NONE, 0);
			return XR_FOG_NONE;
		}
		point[0] = mesh->nodes[3];
		point[1] = mesh->nodes[7];
		point[2] = mesh->nodes[11];
	}
	else
	{
		int row;

		middle[0] = mesh->position_shift[0] + 0.5f * mesh->position_scale[0];
		middle[1] = mesh->position_shift[1] + 0.5f * mesh->position_scale[1];
		middle[2] = mesh->position_shift[2] + 0.5f * mesh->position_scale[2];
		for (row = 0; row < 3; row++)
			point[row] = mesh->nodes[4 * row] * middle[0] + mesh->nodes[4 * row + 1] * middle[1] +
				mesh->nodes[4 * row + 2] * middle[2] + mesh->nodes[4 * row + 3];
	}
	/* (the parts of one object share it: worked out once) */
	if (last_known && last_views == xr_fog_view() && !memcmp(point, last_point, sizeof(point)))
		constant = last_fog;
	else
	{
		constant = xr_fog_at(point);
		memcpy(last_point, point, sizeof(point));
		last_fog = constant;
		last_views = xr_fog_view();
		last_known = 1;
	}
	xr_state_fog(mode, constant);
	return mode;
}

/* (h3_terrain.py) A terrain's second pass, over the first one's pixels (xr_mesh_terrain.vp puts them at the same
depth; the depth is tested, not written): the frame times the weights' rest plus each layer's share times its map
over the map's mean colour (xr_state_combine_terrain), so that every layer has its own grain where it lies. The
vertex arrays are the first pass's (the lightmap's coordinates go unread). */
static void terrain_second_pass(const struct xr_mesh *mesh, int fogged)
{
	float first[2][4], second[2][4];
	unsigned long factors[2][8];
	int slot;

	set4(first[0], mesh->terrain_weights_scale[0], mesh->terrain_weights_scale[1], 0.0f, 1.0f);
	for (slot = 0; slot < 3; slot++)
	{
		float *scale = slot == 0 ? first[1] : second[slot - 1];

		if (slot < mesh->terrain_layer_count)
			set4(scale, mesh->terrain_layer_scale[slot][0], mesh->terrain_layer_scale[slot][1], 0.0f, 1.0f);
		else
			set4(scale, 1.0f, 1.0f, 0.0f, 1.0f);
	}
	xr_state_constants(XR_MESH_CONSTANT_TEXCOORD_SCALE, &first[0][0], 2);
	xr_state_constants(XR_MESH_CONSTANT_TEXCOORD1_SCALE, &second[0][0], 2);
	xr_state_program(XR_PROGRAM_MESH_TERRAIN);
	xr_state_depth(XR_DEPTH_READ);
	xr_state_alpha_test(-1);
	xr_state_blend(XR_BLEND_DOUBLE_MULTIPLY);
	xr_state_texture(0, mesh->terrain_weights, XR_FILTER_TRILINEAR, mesh->terrain_weights_address[0],
		mesh->terrain_weights_address[1]);
	for (slot = 0; slot < 3; slot++)
	{
		/* (an unused stage reads as black, and its share is 0) */
		if (slot < mesh->terrain_layer_count)
			xr_state_texture(1 + slot, mesh->terrain_layer_texture[slot], mesh->terrain_layer_filter[slot],
				mesh->terrain_layer_address[slot][0], mesh->terrain_layer_address[slot][1]);
		else
			xr_state_texture(1 + slot, NULL, 0, 0, 0);
	}
	memset(factors, 0, sizeof(factors));
	/* stage 0's (1, 0, 0) and (0, 1, 0), stage 1's (1, 1, 1), stage 3's and 4's the layers' factors */
	factors[0][0] = 0xFFFF0000UL;
	factors[1][0] = 0xFF00FF00UL;
	factors[0][1] = 0xFFFFFFFFUL;
	if (mesh->terrain_layer_count > 0)
		factors[0][3] = combiner_color(mesh->terrain_layer_factor[0]);
	if (mesh->terrain_layer_count > 1)
		factors[1][3] = combiner_color(mesh->terrain_layer_factor[1]);
	if (mesh->terrain_layer_count > 2)
		factors[0][4] = combiner_color(mesh->terrain_layer_factor[2]);
	xr_state_combine_terrain(1, factors);
	/* (build 84) faded to grey in the fog (it multiplies the frame twice: grey leaves it as it is), with the
	transmittance xr_mesh_terrain.vp works out from the fog's constants the first pass sent */
	xr_state_fog(fogged ? XR_FOG_VERTEX_GREY : XR_FOG_NONE, 0);
	push_triangles(mesh);
	meshes.terrain_passes++;
	meshes.terrain_indices += mesh->index_count;
}

/* (h3_fpshade) the shaded programs (programs/xr_mesh_shaded.vp, xr_mesh_skinned_shaded.vp): loaded at the end of the
program memory when wanted, as the effects' are (xr_state_overlay_program) */
static const unsigned long program_mesh_shaded[] =
{
#include "programs/xr_mesh_shaded.inl"
};

static const unsigned long program_mesh_skinned_shaded[] =
{
#include "programs/xr_mesh_skinned_shaded.inl"
};

/* The vertex as it is stored to clip space in one matrix (xr_mesh.vp, c[76] to c[79]): the position's scale and
offset (packed), the mesh's node, the view and projection, and the frame buffer's scales. */
static void clip_matrix(const struct xr_mesh *mesh, int packed, const float *screen_scale, float (*out)[4])
{
	const float *node = mesh->nodes && mesh->node_count ? mesh->nodes : NULL;
	int row, column;

	for (row = 0; row < 4; row++)
	{
		const float *view = mesh->view_projection + 4 * row;
		const float scale = row < 3 ? screen_scale[row] : 1.0f;

		for (column = 0; column < 4; column++)
			out[row][column] = scale * (node ? view[0] * node[column] + view[1] * node[4 + column] +
				view[2] * node[8 + column] + (column == 3 ? view[3] : 0.0f) : view[column]);
		if (packed)
		{
			for (column = 0; column < 3; column++)
			{
				out[row][3] += out[row][column] * mesh->position_shift[column];
				out[row][column] *= mesh->position_scale[column] * UNSIGNED_SHORT_SCALE;
			}
		}
	}
}

/* where the view's rays meet, from the matrix to clip coordinates: the point its x, y and w rows all give nothing for */
int xr_view_eye(const float *m, float eye[3])
{
	const float *x = m, *y = m + 4, *w = m + 12;
	const float yw[3] = { y[1] * w[2] - y[2] * w[1], y[2] * w[0] - y[0] * w[2], y[0] * w[1] - y[1] * w[0] };
	const float determinant = x[0] * yw[0] + x[1] * yw[1] + x[2] * yw[2];
	int k;

	eye[0] = eye[1] = eye[2] = 0.0f;
	if (!(determinant > 1.0e-12f) && !(determinant < -1.0e-12f))
		return 0;
	for (k = 0; k < 3; k++)
	{
		const int a = (k + 1) % 3, b = (k + 2) % 3;

		eye[k] = -(x[3] * yw[k] + y[3] * (w[a] * x[b] - w[b] * x[a]) + w[3] * (x[a] * y[b] - x[b] * y[a])) / determinant;
	}
	return 1;
}

int xr_mesh_draw(const struct xr_mesh *mesh)
{
	const struct xr_viewport *viewport = xr_viewport();
	/* the constants every mesh draw sets: the view and projection down to
	the colour (CONSTANT: one of them, by its number in the programs) */
	float constants[XR_MESH_CONSTANT_NODE - XR_MESH_CONSTANT_FIRST][4];
#define CONSTANT(number) constants[(number) - XR_MESH_CONSTANT_FIRST]
	unsigned long formats[XR_SLOT_COUNT], offsets[XR_SLOT_COUNT];
	unsigned long physical, stride, light_physical = 0, color_physical = 0, normal_physical = 0;
	float half_width, half_height, depth_low, depth_range;
	float texture_width = 1.0f, texture_height = 1.0f;
	int slot, packed, lit, colored, combine, terrain, shade, fog, sheen, detail, detail2, specular, shade_detail;

	if (!xr_in_frame() || xr_scissor_empty() || !mesh || !mesh->vertices || !mesh->vertex_count || !mesh->indices ||
		!mesh->index_count || !mesh->view_projection || mesh->kind < 0 || mesh->kind >= XR_MESH_KIND_COUNT ||
		(mesh->primitive != XR_TRIANGLES && mesh->primitive != XR_TRIANGLE_STRIP))
		return 0;
	if (viewport->right <= viewport->left || viewport->bottom <= viewport->top)
		return 0;
	stride = mesh->vertex_stride;
	/* (the stride has eight bits of an array's format) */
	if (!stride || stride > 255)
		return 0;
	physical = xr_physical_run(mesh->vertices, mesh->vertex_count * stride);
	/* (h3_vbcopy.py) not one run the GPU reads: a copy that is (and, as a test, every skinned mesh's) */
	if (!physical || (mesh->kind == XR_MESH_SKINNED && vertex_copy_mode() == 3))
		physical = copy_for_gpu(mesh->vertices, mesh->vertex_count * stride);
	if (!physical || (mesh->kind == XR_MESH_SKINNED && (!mesh->nodes || !mesh->node_count ||
		mesh->node_count > XR_MESH_NODE_MAXIMUM)))
	{
		meshes.refused++;
		return 0;
	}
	packed = mesh->kind != XR_MESH_WORLD;
	/* a second texture with its own coordinates: only where the GPU can read them too */
	lit = mesh->light_texture && mesh->texture && mesh->light_coordinates && mesh->kind != XR_MESH_SKINNED &&
		mesh->light_coordinate_stride >= 4 && mesh->light_coordinate_stride <= 255;
	if (lit)
	{
		light_physical = xr_physical_run(mesh->light_coordinates, mesh->vertex_count * mesh->light_coordinate_stride);
		if (!light_physical)
			light_physical = copy_for_gpu(mesh->light_coordinates, mesh->vertex_count * mesh->light_coordinate_stride);
		lit = light_physical != 0;
	}
	/* (h3_terrain.py) a terrain's layers: their weights in the fourth stage, and a second pass (below) */
	terrain = lit && mesh->tint_texture && mesh->terrain_weights && mesh->kind == XR_MESH_WORLD;
	combine = mesh->combine;
	if (combine == XR_COMBINE_LIGHTMAP && !lit)
		combine = XR_COMBINE_MODULATE_2X;
	/* a colour a vertex, likewise */
	colored = !lit && mesh->vertex_colors && mesh->kind != XR_MESH_SKINNED && mesh->vertex_color_stride >= 4 &&
		mesh->vertex_color_stride <= 255;
	/* (h3_fpshade) shaded by the way its surfaces face: prefer native offline
	D3DVSDT_NORMPACKED3 (rigid stride 16, skinned stride 24) with zero CPU cost,
	falling back to runtime normals_for() on legacy stride-12/20 maps */
	int native_normals = 0;

	shade = mesh->shade && packed && !lit && !colored && (mesh->kind == XR_MESH_RIGID ||
		(mesh->kind == XR_MESH_SKINNED && mesh->node_count <= XR_MESH_SHADE_NODE_MAXIMUM));
	if (shade)
	{
		if ((mesh->kind == XR_MESH_RIGID && mesh->vertex_stride == 16) ||
			(mesh->kind == XR_MESH_SKINNED && mesh->vertex_stride == 24))
		{
			native_normals = 1;
			normal_physical = physical + 12UL;
		}
		else
		{
			normal_physical = normals_for(mesh);
		}
	}
	if (mesh->shade && !normal_physical)
	{
		normals.refused++;
		shade = 0;
	}
	/* the change colours: their map at the vertex's own coordinates through its own transform (constants 94, 95) */
	if (!lit && !colored && mesh->change_texture && mesh->texture && combine == XR_COMBINE_MODULATE_2X &&
		mesh->kind != XR_MESH_WORLD)
	{
		/* (a linear texture is addressed in texels) */
		const float width = mesh->change_texture->linear ? (float)mesh->change_texture->width : 1.0f;
		const float height = mesh->change_texture->linear ? (float)mesh->change_texture->height : 1.0f;
		float second[2][4];

		combine = mesh->change_count > 2 ? XR_COMBINE_CHANGE_COLOR_4 : XR_COMBINE_CHANGE_COLOR_2;
		set4(second[0], mesh->texcoord_scale[0] * UNSIGNED_SHORT_SCALE * mesh->change_scale[0] * width,
			mesh->texcoord_scale[1] * UNSIGNED_SHORT_SCALE * mesh->change_scale[1] * height, 0.0f, 0.0f);
		set4(second[1], (mesh->texcoord_shift[0] * mesh->change_scale[0] + mesh->change_shift[0]) * width,
			(mesh->texcoord_shift[1] * mesh->change_scale[1] + mesh->change_shift[1]) * height, 0.0f, 1.0f);
		xr_state_constants(XR_MESH_CONSTANT_TEXCOORD1_SCALE, &second[0][0], 2);
	}
	/* (build 85) a material's detail map and sheen (sheen_combine): the mesh program's own draws whose combine is still
	twice the texture times the colour, with the lightmap or without, not over a terrain's colour map */
	sheen = mesh->texture && mesh->kind != XR_MESH_SKINNED && !shade && !(lit && mesh->tint_texture) &&
		(combine == XR_COMBINE_LIGHTMAP || combine == XR_COMBINE_MODULATE_2X) &&
		(mesh->detail_texture || mesh->sheen[0] > 0.0f || mesh->sheen[1] > 0.0f || mesh->sheen[2] > 0.0f);
	detail = sheen && mesh->detail_texture != NULL;
	/* (build 87) two_detail's second detail map, in the fourth stage */
	detail2 = detail && mesh->detail2_texture != NULL;
	/* a shaded object's detail map, where the change colours' map would be (its transform as that one's), and its
	specular (xr_state_combine_specular) */
	shade_detail = shade && mesh->texture && combine == XR_COMBINE_MODULATE_2X && mesh->detail_texture &&
		!mesh->detail2_texture;   /* (two of them: neither, the fourth stage is the cube map's) */
	if (shade_detail)
	{
		float second[2][4];

		set4(second[0], mesh->texcoord_scale[0] * UNSIGNED_SHORT_SCALE * mesh->detail_scale[0],
			mesh->texcoord_scale[1] * UNSIGNED_SHORT_SCALE * mesh->detail_scale[1], 0.0f, 0.0f);
		set4(second[1], mesh->texcoord_shift[0] * mesh->detail_scale[0] + mesh->detail_shift[0],
			mesh->texcoord_shift[1] * mesh->detail_scale[1] + mesh->detail_shift[1], 0.0f, 1.0f);
		xr_state_constants(XR_MESH_CONSTANT_TEXCOORD1_SCALE, &second[0][0], 2);
	}
	specular = shade_detail || (shade && mesh->specular && mesh->texture && (combine == XR_COMBINE_MODULATE_2X ||
		combine == XR_COMBINE_CHANGE_COLOR_2 || combine == XR_COMBINE_CHANGE_COLOR_4));
	/* its coordinates (xr_mesh.vp, c[65] and c[66]): the vertex's own to the mesh's texture coordinate (a packed one
	unpacked as the first texture's is), then the detail map's transform; else the coordinate as it is */
	if (mesh->kind != XR_MESH_SKINNED && !shade)
	{
		/* (build 87) and the fourth texture's (c[67], c[68]): a second detail map's, else the coordinate as it is */
		float third[4][4];

		if (detail && packed)
		{
			set4(third[0], mesh->texcoord_scale[0] * UNSIGNED_SHORT_SCALE * mesh->detail_scale[0],
				mesh->texcoord_scale[1] * UNSIGNED_SHORT_SCALE * mesh->detail_scale[1], 1.0f, 1.0f);
			set4(third[1], mesh->texcoord_shift[0] * mesh->detail_scale[0] + mesh->detail_shift[0],
				mesh->texcoord_shift[1] * mesh->detail_scale[1] + mesh->detail_shift[1], 0.0f, 0.0f);
		}
		else if (detail)
		{
			set4(third[0], mesh->detail_scale[0], mesh->detail_scale[1], 1.0f, 1.0f);
			set4(third[1], mesh->detail_shift[0], mesh->detail_shift[1], 0.0f, 0.0f);
		}
		else
		{
			set4(third[0], 1.0f, 1.0f, 1.0f, 1.0f);
			set4(third[1], 0.0f, 0.0f, 0.0f, 0.0f);
		}
		if (detail2 && packed)
		{
			set4(third[2], mesh->texcoord_scale[0] * UNSIGNED_SHORT_SCALE * mesh->detail2_scale[0],
				mesh->texcoord_scale[1] * UNSIGNED_SHORT_SCALE * mesh->detail2_scale[1], 1.0f, 1.0f);
			set4(third[3], mesh->texcoord_shift[0] * mesh->detail2_scale[0] + mesh->detail2_shift[0],
				mesh->texcoord_shift[1] * mesh->detail2_scale[1] + mesh->detail2_shift[1], 0.0f, 0.0f);
		}
		else if (detail2)
		{
			set4(third[2], mesh->detail2_scale[0], mesh->detail2_scale[1], 1.0f, 1.0f);
			set4(third[3], mesh->detail2_shift[0], mesh->detail2_shift[1], 0.0f, 0.0f);
		}
		else
		{
			set4(third[2], 1.0f, 1.0f, 1.0f, 1.0f);
			set4(third[3], 0.0f, 0.0f, 0.0f, 0.0f);
		}
		xr_state_constants(XR_MESH_CONSTANT_DETAIL_SCALE, &third[0][0], 4);
	}
	if (colored)
	{
		color_physical = xr_physical_run((const unsigned char *)mesh->vertex_colors - 0,
			(mesh->vertex_count - 1) * mesh->vertex_color_stride + 4);
		if (!color_physical)
			color_physical = copy_for_gpu(mesh->vertex_colors, (mesh->vertex_count - 1) * mesh->vertex_color_stride + 4);
		colored = color_physical != 0;
	}
	/* (mpvis: h3_particle_alpha.py) an alpha map in the second stage at the first texture's coordinates (the colour
	program writes them for it too): with a colour a vertex and no lightmap, both textures addressed alike */
	if (combine >= XR_COMBINE_ALPHA_MAP && combine <= XR_COMBINE_ALPHA_MAP_PRODUCT_ADD &&
		(lit || !colored || !mesh->texture || !mesh->alpha_texture || mesh->kind == XR_MESH_SKINNED ||
		mesh->alpha_texture->linear != mesh->texture->linear || (mesh->texture->linear &&
		(mesh->alpha_texture->width != mesh->texture->width || mesh->alpha_texture->height != mesh->texture->height))))
		combine = XR_COMBINE_MODULATE;

	/* ---------- the constants */
	half_width = (float)(viewport->right - viewport->left) * 0.5f;
	half_height = (float)(viewport->bottom - viewport->top) * 0.5f;
	depth_low = viewport->min_depth * xr_depth_scale();
	depth_range = (viewport->max_depth - viewport->min_depth) * xr_depth_scale();
	/* (the scale's w is the programs' zero, the offset's w adds nothing to
	the position's) */
	if (xr_depth_reversed())
	{
		/* the same range seen from the other end */
		depth_low = xr_depth_scale() - depth_low;
		depth_range = -depth_range;
	}
	if (mesh->reversed_depth)
	{
		set4(CONSTANT(XR_MESH_CONSTANT_SCREEN_SCALE), half_width, -half_height, -depth_range, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_SCREEN_OFFSET), (float)viewport->left + half_width + PIXEL_CENTER,
			(float)viewport->top + half_height + PIXEL_CENTER, depth_low + depth_range, 0.0f);
	}
	else
	{
		set4(CONSTANT(XR_MESH_CONSTANT_SCREEN_SCALE), half_width, -half_height, depth_range, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_SCREEN_OFFSET), (float)viewport->left + half_width + PIXEL_CENTER,
			(float)viewport->top + half_height + PIXEL_CENTER, depth_low, 0.0f);
	}
	memcpy(meshes.screen_scale, CONSTANT(XR_MESH_CONSTANT_SCREEN_SCALE), sizeof(meshes.screen_scale));
	/* (the skinned and the shaded programs take the node, the view and the scales one after the other) */
	if (mesh->kind == XR_MESH_SKINNED || shade)
		memcpy(CONSTANT(XR_MESH_CONSTANT_VIEW_PROJECTION), mesh->view_projection, 16 * sizeof(float));
	else
		clip_matrix(mesh, packed, CONSTANT(XR_MESH_CONSTANT_SCREEN_SCALE), &CONSTANT(XR_MESH_CONSTANT_VIEW_PROJECTION));
	/* a linear texture is addressed in texels (and cannot repeat: xr_core.c) */
	if (mesh->texture && mesh->texture->linear)
	{
		texture_width = (float)mesh->texture->width;
		texture_height = (float)mesh->texture->height;
	}
	if (packed)
	{
		set4(CONSTANT(XR_MESH_CONSTANT_POSITION_UNSIGN), 65536.0f, 65536.0f, 65536.0f, 65536.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_POSITION_SCALE), mesh->position_scale[0] * UNSIGNED_SHORT_SCALE,
			mesh->position_scale[1] * UNSIGNED_SHORT_SCALE, mesh->position_scale[2] * UNSIGNED_SHORT_SCALE, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_POSITION_OFFSET), mesh->position_shift[0], mesh->position_shift[1],
			mesh->position_shift[2], 1.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_TEXCOORD_UNSIGN), 65536.0f, 65536.0f, 0.0f, 0.0f);
		/* (the packed number to the model's texture coordinate, then the
		material's transform of that, then texels for a linear texture) */
		set4(CONSTANT(XR_MESH_CONSTANT_TEXCOORD_SCALE),
			mesh->texcoord_scale[0] * UNSIGNED_SHORT_SCALE * mesh->texture_scale[0] * texture_width,
			mesh->texcoord_scale[1] * UNSIGNED_SHORT_SCALE * mesh->texture_scale[1] * texture_height, 0.0f, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_TEXCOORD_OFFSET),
			(mesh->texcoord_shift[0] * mesh->texture_scale[0] + mesh->texture_shift[0]) * texture_width,
			(mesh->texcoord_shift[1] * mesh->texture_scale[1] + mesh->texture_shift[1]) * texture_height, 0.0f, 1.0f);
	}
	else
	{
		set4(CONSTANT(XR_MESH_CONSTANT_POSITION_UNSIGN), 0.0f, 0.0f, 0.0f, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_POSITION_SCALE), 1.0f, 1.0f, 1.0f, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_POSITION_OFFSET), 0.0f, 0.0f, 0.0f, 1.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_TEXCOORD_UNSIGN), 0.0f, 0.0f, 0.0f, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_TEXCOORD_SCALE), mesh->texture_scale[0] * texture_width,
			mesh->texture_scale[1] * texture_height, 0.0f, 0.0f);
		set4(CONSTANT(XR_MESH_CONSTANT_TEXCOORD_OFFSET), mesh->texture_shift[0] * texture_width,
			mesh->texture_shift[1] * texture_height, 0.0f, 1.0f);
	}
	memcpy(CONSTANT(XR_MESH_CONSTANT_COLOR), mesh->color, 4 * sizeof(float));
	xr_state_constants(XR_MESH_CONSTANT_FIRST, &constants[0][0], XR_MESH_CONSTANT_NODE - XR_MESH_CONSTANT_FIRST);

	/* ---------- the nodes */
	if (mesh->kind == XR_MESH_SKINNED)
	{
		/* (z: the one the weights' sum is taken with) */
		const float skinning[4] = { 765.0f, -31.5f - 3.0f * (float)mesh->node_first, 1.0f, 0.0f };

		xr_state_constants(XR_MESH_CONSTANT_SKINNING, skinning, 1);
		if (!meshes.nodes_loaded || meshes.frame != xr_frame_count() + 1 || meshes.nodes != mesh->nodes ||
			meshes.node_count != mesh->node_count || meshes.nodes_serial != mesh->nodes_serial ||
			meshes.table_writes != xr_state_node_table_writes())
		{
			xr_state_table_constants(0, mesh->nodes, mesh->node_count * 3);
			meshes.nodes_loaded = 1;
			meshes.nodes = mesh->nodes;
			meshes.node_count = mesh->node_count;
			meshes.nodes_serial = mesh->nodes_serial;
			meshes.table_writes = xr_state_node_table_writes();
		}
	}
	else if (shade && mesh->nodes && mesh->node_count)
	{
		xr_state_constants(XR_MESH_CONSTANT_NODE, mesh->nodes, 3);
	}
	else if (shade)
	{
		static const float identity[3][4] = { { 1.0f, 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } };

		xr_state_constants(XR_MESH_CONSTANT_NODE, &identity[0][0], 3);
	}

	/* (build 84) the one mesh program's switches (programs/xr_mesh.vp): a colour a vertex or none (c[90] to c[92]), a
	lightmap's coordinates or none (c[93]), and with a lightmap no second texture at the first's coordinates (c[94],
	c[95]) */
	if (mesh->kind != XR_MESH_SKINNED && !shade)
	{
		static const float light[4] = { 65536.0f, UNSIGNED_SHORT_SCALE, 0.0f, 1.0f };
		/* c[90] to c[92]: no colour a vertex; one of four bytes; one in the upper, in the lower half of them. A byte's
		eighths (the whole ones a hair over, so that none falls below), and back. */
#define EIGHTHS (255.0f / 8.0f * (1.0f + 1.0f / 8192.0f))
		static const float color_switch[4][3][4] = {
			{ { 0.0f }, { 0.0f }, { 0.0f, 1.0f, 1.0f, 0.0f } },
			{ { 0.0f }, { 0.0f }, { 1.0f, 0.0f, 0.0f, 0.0f } },
			{ { EIGHTHS }, { 8.0f / 255.0f, 64.0f / 63.0f, 1.0f / 8.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } },
			{ { 0.0f, EIGHTHS }, { 8.0f / 255.0f, 64.0f / 63.0f, 1.0f / 8.0f, 0.0f }, { 0.0f, 0.0f, 1.0f, 0.0f } },
		};
		static const float zeros[2][4];

		xr_state_constants(XR_MESH_CONSTANT_COLOR_HALF, &color_switch[colored ? 1 + mesh->vertex_color_half : 0][0][0], 3);
		xr_state_constants(XR_MESH_CONSTANT_LIGHT, lit ? light : zeros[0], 1);
		if (lit)
			xr_state_constants(XR_MESH_CONSTANT_TEXCOORD1_SCALE, &zeros[0][0], 2);
	}

	/* (h3_fpshade) the light's spherical harmonics, in the entries just under the mesh programs' constants: above
	the nodes of any mesh that is shaded, so the nodes loaded need not be sent again for them */
	if (shade)
	{
		const unsigned long before = xr_state_node_table_writes();
		float local_shade[XR_MESH_SHADE_CONSTANTS][4];

		memcpy(local_shade, mesh->shade_constants, sizeof(local_shade));
		if (native_normals)
		{
			/* D3DVSDT_NORMPACKED3 decodes directly to [-1, 1]; bypass 2*v - 1 remap. */
			local_shade[1][0] = 1.0f;
			local_shade[1][1] = 0.0f;
		}
		/* (the specular: the highlight's colour, and the eye and the light in entries the program has no other use for) */
		if (specular)
		{
			float eye_light[2][4];

			xr_view_eye(mesh->view_projection, eye_light[0]);
			eye_light[0][3] = mesh->highlight_power;
			memcpy(&local_shade[0][1], mesh->highlight, 3 * sizeof(float));
			set4(eye_light[1], mesh->light_direction[0], mesh->light_direction[1], mesh->light_direction[2], mesh->slant);
			xr_state_constants(mesh->kind == XR_MESH_SKINNED ? XR_MESH_CONSTANT_NODE : XR_MESH_CONSTANT_SKINNING,
				&eye_light[0][0], 2);
		}
		xr_state_constants(XR_MESH_CONSTANT_SHADE, &local_shade[0][0], XR_MESH_SHADE_CONSTANTS);
		if (meshes.nodes_loaded && meshes.table_writes == before && meshes.node_count <= XR_MESH_SHADE_NODE_MAXIMUM)
			meshes.table_writes = xr_state_node_table_writes();
	}

	/* ---------- the state */
	if (shade)
	{
		normals.draws++;
		if (mesh->kind == XR_MESH_SKINNED)
			xr_state_overlay_program(program_mesh_skinned_shaded,
				sizeof(program_mesh_skinned_shaded) / sizeof(program_mesh_skinned_shaded[0]));
		else
			xr_state_overlay_program(program_mesh_shaded, sizeof(program_mesh_shaded) / sizeof(program_mesh_shaded[0]));
	}
	else
		xr_state_program(mesh->kind == XR_MESH_SKINNED ? XR_PROGRAM_MESH_SKINNED : XR_PROGRAM_MESH);
	xr_state_depth(mesh->depth);
	xr_state_cull(mesh->cull);
	xr_state_alpha_test(mesh->alpha_test);
	xr_state_blend(mesh->blend);
	xr_state_texture(0, mesh->texture, mesh->filter, mesh->address_u, mesh->address_v);
	if (lit)
		xr_state_texture(1, mesh->light_texture, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
	else if (combine == XR_COMBINE_CHANGE_COLOR_2 || combine == XR_COMBINE_CHANGE_COLOR_4)
	{
		xr_state_texture(1, mesh->change_texture, XR_FILTER_LINEAR, mesh->address_u, mesh->address_v);
		if (!specular)
			xr_state_combine_change_colors(mesh->change_count, mesh->change_colors);
	}
	else if (shade_detail)
	{
		xr_state_texture(1, mesh->detail_texture, mesh->filter, mesh->detail_address[0], mesh->detail_address[1]);
	}
	/* (mpvis: h3_particle_alpha.py) the alpha map */
	else if (combine >= XR_COMBINE_ALPHA_MAP && combine <= XR_COMBINE_ALPHA_MAP_PRODUCT_ADD)
	{
		/* (mpvis: h3_particle_frames.py) its coordinates (xr_mesh.vp, constants 94 and 95): the first
		texture's, times the alpha map's scale (an animated sheet's frame to the whole alpha map) */
		const float *offset = CONSTANT(XR_MESH_CONSTANT_TEXCOORD_OFFSET);
		const float *scale = CONSTANT(XR_MESH_CONSTANT_TEXCOORD_SCALE);
		const float scale_u = mesh->alpha_scale[0] > 0.0f ? mesh->alpha_scale[0] : 1.0f;
		const float scale_v = mesh->alpha_scale[1] > 0.0f ? mesh->alpha_scale[1] : 1.0f;
		float second[2][4];

		/* (build 84: the one mesh program takes c[94] times the vertex's own coordinate, as the change colours have
		it; the colour program took it times the first texture's scaled one, so that scale is in here) */
		set4(second[0], scale[0] * scale_u, scale[1] * scale_v, 0.0f, 0.0f);
		set4(second[1], offset[0] * scale_u, offset[1] * scale_v, 0.0f, 1.0f);
		xr_state_constants(XR_MESH_CONSTANT_TEXCOORD1_SCALE, &second[0][0], 2);
		xr_state_texture(1, mesh->alpha_texture, mesh->filter, mesh->address_u, mesh->address_v);
	}
	else
		xr_state_texture(1, NULL, 0, 0, 0);
	if (lit && mesh->tint_texture)
		xr_state_texture(2, mesh->tint_texture, XR_FILTER_LINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
	else if (detail)
		xr_state_texture(2, mesh->detail_texture, mesh->filter, mesh->detail_address[0], mesh->detail_address[1]);
	else
		xr_state_texture(2, NULL, 0, 0, 0);
	/* (mpvis: h3_tintgain.py) the colour map's gain, for the combiners below */
	xr_state_terrain_gain(lit && mesh->tint_texture ? mesh->tint_gain : 1);
	/* (h3_terrain.py) the weights in the fourth stage, (build 87) or a second detail map, or nothing */
	if (specular)
		xr_state_texture(3, mesh->cube, XR_FILTER_TRILINEAR, XR_ADDRESS_CLAMP, XR_ADDRESS_CLAMP);
	else if (detail2 && !terrain)
		xr_state_texture(3, mesh->detail2_texture, mesh->filter, mesh->detail2_address[0], mesh->detail2_address[1]);
	else
		xr_state_texture(3, terrain ? mesh->terrain_weights : NULL, XR_FILTER_TRILINEAR,
			terrain ? mesh->terrain_weights_address[0] : 0, terrain ? mesh->terrain_weights_address[1] : 0);
	if (terrain)
	{
		unsigned long factors[2][8];

		memset(factors, 0, sizeof(factors));
		factors[0][0] = combiner_color(mesh->terrain_grain_mean);
		xr_state_combine_terrain(0, factors);
	}
	else if (sheen)
		sheen_combine(mesh, lit, detail, detail2);
	else if (specular)
	{
		const unsigned long reflection[3] = { combiner_color(mesh->reflection[0]), combiner_color(mesh->reflection[1]),
			combiner_color(mesh->reflection[2]) };

		xr_state_combine_specular(combine, shade_detail, mesh->specular_mask, reflection, mesh->change_count,
			mesh->change_colors);
	}
	else
		xr_state_combine(lit && mesh->tint_texture ? XR_COMBINE_TERRAIN : lit ? XR_COMBINE_LIGHTMAP : combine,
			mesh->texture != NULL);
	/* (build 84) the fog: the one mesh program's own a vertex, or one for the whole draw (the skinned and the shaded
	programs have no room for it) */
	fog = mesh_fog(mesh, mesh->kind != XR_MESH_SKINNED && !shade, CONSTANT(XR_MESH_CONSTANT_SCREEN_SCALE));

	/* (h3_vbcopy.py) this draw's copies written back from the processor's cache before the GPU reads them (a
	textured draw's bind above has already done it) */
	if (vertex_copy.dirty)
	{
		if (xr_texture_cache_written)
		{
			__asm__ __volatile__("wbinvd" ::: "memory");
			xr_texture_cache_written = 0;
		}
		vertex_copy.dirty = 0;
	}

	/* ---------- the vertices, where they are */
	if (meshes.frame != xr_frame_count() + 1)
	{
		/* once a frame: the game's pager may have put other vertices where
		the GPU last fetched some */
		meshes.frame = xr_frame_count() + 1;
		xr_state_forget_fetched_vertices();
	}
	for (slot = 0; slot < XR_SLOT_COUNT; slot++)
	{
		formats[slot] = XR_SLOT_DISABLED;
		offsets[slot] = 0;
	}
	if (packed)
	{
		formats[XR_SLOT_POSITION] = XR_SLOT_SHORTS(4, stride);
		formats[XR_SLOT_TEXCOORD0] = XR_SLOT_SHORTS(2, stride);
	}
	else
	{
		formats[XR_SLOT_POSITION] = XR_SLOT_FLOATS(3, stride);
		formats[XR_SLOT_TEXCOORD0] = XR_SLOT_FLOATS(2, stride);
	}
	offsets[XR_SLOT_POSITION] = physical + mesh->position_offset;
	offsets[XR_SLOT_TEXCOORD0] = physical + mesh->texcoord_offset;
	if (lit)
	{
		formats[XR_SLOT_TEXCOORD1] = XR_SLOT_SHORTS(2, mesh->light_coordinate_stride);
		offsets[XR_SLOT_TEXCOORD1] = light_physical;
	}
	if (colored)
	{
		formats[XR_SLOT_DIFFUSE] = XR_SLOT_COLOR(mesh->vertex_color_stride);
		offsets[XR_SLOT_DIFFUSE] = color_physical;
	}
	if (mesh->kind == XR_MESH_SKINNED)
	{
		/* (the skinned program reads the node numbers where the fixed
		pipeline had normals, the weights where it had weights) */
		formats[XR_SLOT_NORMAL] = XR_SLOT_BYTES(4, stride);
		offsets[XR_SLOT_NORMAL] = physical + mesh->node_offset;
		formats[XR_SLOT_WEIGHT] = XR_SLOT_BYTES(4, stride);
		offsets[XR_SLOT_WEIGHT] = physical + mesh->weight_offset;
	}
	if (shade)
	{
		if (native_normals)
			formats[XR_SLOT_TEXCOORD2] = XR_SLOT_NORMPACKED3(stride);
		else
			formats[XR_SLOT_TEXCOORD2] = XR_SLOT_BYTES(4, 4);
		offsets[XR_SLOT_TEXCOORD2] = normal_physical;
	}
	xr_state_vertex_arrays(formats, offsets);

	/* ---------- the triangles */
	push_triangles(mesh);
	/* (h3_terrain.py) and a terrain's second pass over them */
	if (terrain && mesh->terrain_layer_count > 0 && mesh->alpha_test < 0 && mesh->blend == XR_BLEND_OPAQUE &&
		mesh->depth != XR_DEPTH_OFF)
		terrain_second_pass(mesh, fog != XR_FOG_NONE);
	if (terrain)
	{
		meshes.terrain_draws++;
		/* (the fourth stage is no other draw's) */
		xr_state_texture(3, NULL, 0, 0, 0);
	}
	meshes.draws++;
	meshes.indices += mesh->index_count;
	/* (h3_vbcopy.py) */
	copy_draw_done();
	return 1;
}

/* (build 86) Another copy of what the last xr_mesh_draw drew (a level decorator's next copy, xr_game.c), nothing else
drawn in between: the same vertices, program, textures and state, with this copy's node, colour and alpha reference,
and a run of the vertex arrays (count vertices from first, as the mesh's primitive) in place of indices: the arrays'
own numbers, so that a copy costs a few words of the push buffer, not its indices. A rigid or world mesh only. */
int xr_mesh_draw_again(const struct xr_mesh *mesh, unsigned long first, unsigned long count)
{
	unsigned long *p;

	if (!xr_in_frame() || xr_scissor_empty() || !mesh || mesh->kind == XR_MESH_SKINNED || count < 3 ||
		first + count > mesh->vertex_count || first + count > 0x01000000UL)
		return 0;
	xr_state_constants(XR_MESH_CONSTANT_COLOR, mesh->color, 1);
	if (mesh->nodes && mesh->node_count)
	{
		float matrix[4][4];

		clip_matrix(mesh, mesh->kind != XR_MESH_WORLD, meshes.screen_scale, matrix);
		xr_state_constants(XR_MESH_CONSTANT_VIEW_PROJECTION, &matrix[0][0], 4);
	}
	xr_state_alpha_test(mesh->alpha_test);
	xr_push_primitive_room(count / 256 + 8);
	xr_push_end(xr_push1(xr_push_begin(2), NV097_SET_BEGIN_END,
		(unsigned long)(mesh->primitive == XR_TRIANGLE_STRIP ? XR_TRIANGLE_STRIP : XR_TRIANGLES)));
	if (mesh->primitive != XR_TRIANGLE_STRIP)
		count -= count % 3;
	meshes.indices += count;
	while (count)
	{
		/* up to 256 vertices a word (the count less one in the top byte), up to 2047 words a method header */
		const unsigned long words = (count + 255) / 256 > 2047 ? 2047 : (count + 255) / 256;
		unsigned long word;

		p = xr_push_begin(words + 1);
		p[0] = XR_METHOD_SAME(words, NV097_DRAW_ARRAYS);
		for (word = 0; word < words; word++)
		{
			const unsigned long run = count > 256 ? 256 : count;

			p[1 + word] = ((run - 1) << 24) | first;
			first += run;
			count -= run;
		}
		xr_push_end(p + 1 + words);
	}
	xr_push_end(xr_push1(xr_push_begin(2), NV097_SET_BEGIN_END, 0));
	meshes.draws++;
	copy_draw_done();
	return 1;
}
