/*
XR_TEXTURE.C

Textures as the NV2A reads them, and the cache they live in.

The NV2A has three layouts. A texture whose sides are powers of two is
"swizzled": its texels in Morton order (x's and y's bits interleaved, the
longer side's spare bits on top), each mip level straight after the one
before. A block compressed texture (DXT1, 3, 5; powers of two as well) keeps
its blocks in rows, level after level. Any other size is a "linear" texture:
rows of a pitch, one level, addressed in texels and never repeating.

The cache is one contiguous block (the GPU reads physical memory), handed
out first fit in address order. When it is full, the least recently drawn
texture that has an owner to tell (xr_texture_create_evictable: the game's
bitmaps, xr_bitmap.c) goes, unless the frame being built has used it; its
memory is reused only after the GPU has passed the fence that followed its
last draw (the Halo CE device's per-resource fences: the console's GPU runs
a frame behind the CPU). Halo CE's console build worked this way with 12 MB;
here the block starts at 2 MB (xr_set_texture_cache_bytes) because the
console has that much to give until the game's own memory is cut down.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <string.h>

#include "xr_internal.h"
#include "../rxdk/rx_gpu.h"

/* (a converted map's textures are wrapped where they lie, a slot each: a level has well over a thousand) */
#define TEXTURE_MAXIMUM 2048
/* a texture's place in the cache, and a linear texture's rows (the retail
runtime's alignments) */
#define TEXTURE_ALIGNMENT 128
#define PITCH_ALIGNMENT 64

/* the texture format register (xr_core.c sends it with the address): the
DMA window in bits 0-1 (1: the first, which pbkit makes span memory), bit 3
the border from the border colour register (without it the console samples
some texels off: the Halo CE device's lesson), the dimensions in bits 4-7,
the format in bits 8-15, the level count in bits 16-19, and the sides'
logarithms in bits 20-23 and 24-27 */
#define FORMAT_WORD_BASE (1UL | 8UL | (2UL << 4))

static const struct
{
	unsigned char swizzled, linear; /* the NV2A's format codes */
	unsigned char bytes;            /* a texel, or a block */
	unsigned char blocks;
} formats[XR_FORMAT_COUNT] =
{
	{ 0x06, 0x12, 4, 0 },  /* A8R8G8B8 */
	{ 0x07, 0x1E, 4, 0 },  /* X8R8G8B8 */
	{ 0x05, 0x11, 2, 0 },  /* R5G6B5 */
	{ 0x02, 0x10, 2, 0 },  /* A1R5G5B5 */
	{ 0x04, 0x1D, 2, 0 },  /* A4R4G4B4 */
	{ 0x00, 0x13, 1, 0 },  /* L8 */
	{ 0x19, 0x1F, 1, 0 },  /* A8 */
	{ 0x01, 0x1B, 1, 0 },  /* AL8 */
	{ 0x1A, 0x20, 2, 0 },  /* A8L8 */
	{ 0x0C, 0x00, 8, 1 },  /* DXT1 */
	{ 0x0E, 0x00, 16, 1 }, /* DXT3 */
	{ 0x0F, 0x00, 16, 1 }, /* DXT5 */
	{ 0x0B, 0x00, 1, 0 },  /* P8 (swizzled 8-bit palettized) */
};

static struct
{
	unsigned char *base;
	unsigned long physical, bytes;
	struct xr_texture *lowest;      /* the textures in address order */
	struct xr_texture pool[TEXTURE_MAXIMUM];
	unsigned long used, count, evictions;
	int write_combined;
} cache;

int xr_texture_cache_is_wc(void)
{
	return cache.write_combined;
}

/* set when the processor may have written texels into the cache: the next bind writes its caches back first
(xr_core.c xr_state_texture) */
int xr_texture_cache_written;

int xr_format_is_blocks(int format)
{
	return format >= 0 && format < XR_FORMAT_COUNT && formats[format].blocks;
}

unsigned long xr_format_bytes(int format)
{
	return format >= 0 && format < XR_FORMAT_COUNT ? formats[format].bytes : 0;
}

static unsigned long log2_of(unsigned long value)
{
	unsigned long result = 0;

	while (value > 1)
	{
		value >>= 1;
		result++;
	}
	return result;
}

static int power_of_two(unsigned long value)
{
	return value && !(value & (value - 1));
}

static unsigned long level_side(unsigned long side, unsigned long level)
{
	side >>= level;
	return side ? side : 1;
}

static unsigned long level_bytes(const struct xr_texture *texture, unsigned long level)
{
	unsigned long width = level_side(texture->width, level), height = level_side(texture->height, level);

	if (texture->linear)
		return texture->pitch * height;
	if (formats[texture->format].blocks)
		return ((width + 3) / 4) * ((height + 3) / 4) * formats[texture->format].bytes;
	return width * height * formats[texture->format].bytes;
}

unsigned char *xr_texture_level(const struct xr_texture *texture, unsigned long level, unsigned long *bytes)
{
	if (!cache.write_combined)
		xr_texture_cache_written = 1;
	unsigned char *address = texture->memory;
	unsigned long index;

	if (level >= texture->levels)
		return NULL;
	for (index = 0; index < level; index++)
		address += level_bytes(texture, index);
	if (bytes)
		*bytes = level_bytes(texture, level);
	return address;
}

void xr_swizzle_masks(unsigned long width, unsigned long height, unsigned long *mask_x, unsigned long *mask_y)
{
	unsigned long x = 0, y = 0, bit = 1, index_bit = 1;
	int done;

	/* x takes the lowest bit, then y, in turn while each side still has
	bits; the longer side takes the rest */
	do
	{
		done = 1;
		if (bit < width)
		{
			x |= index_bit;
			index_bit <<= 1;
			done = 0;
		}
		if (bit < height)
		{
			y |= index_bit;
			index_bit <<= 1;
			done = 0;
		}
		bit <<= 1;
	} while (!done);
	*mask_x = x;
	*mask_y = y;
}

/* ---------- the cache */

/* (h3_vbcopy.py) the cache's last 512 KB kept for xr_mesh.c's vertex copies when the cache has 1.5 MB or more:
memory the renderer has had from its start. Disc 60's copies asked the kernel for a block of their own at the
first copy, and on consoles whose kernel had little left by then the main menu's map could no longer be opened
(the "dirty disc" stop). */
#define VERTEX_SPACE_BYTES (512UL * 1024UL)
static struct
{
	unsigned char *memory;
	unsigned long physical, bytes;
} vertex_space;

int xr_texture_cache_vertex_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes)
{
	*memory = vertex_space.memory;
	*physical = vertex_space.physical;
	*bytes = vertex_space.bytes;
	return vertex_space.bytes != 0;
}

/* (main session, 2026-12-03) on a console whose title has 128 MB, 512 KB more after the cache for xr_mesh.c's
normals pool, taken with the cache at the renderer's start. The pool was asked of the kernel at the first shaded draw
(256 KB on disc 66, 512 KB since every object is shaded), and a kernel with little left by then is how disc 60's vertex
copies stopped the main menu's map from opening. */
/* (build 81) 1 MB: The Covenant's scenes need more than 512 KB of normals (xr_mesh.c). And the test of a 128 MB
title is also the pool's: since the pool moved into memory the kernel does not manage, nx_physical_top says 64 MB on
those consoles and they had none of this space (the normals were the kernel's 256 KB, asked at the first shaded draw). */
#define NORMAL_SPACE_BYTES (1024UL * 1024UL)
unsigned long nx_physical_top(void);
static int large_memory_title(void)
{
	return nx_physical_top() > 0x4000000UL || xbox_pool_leaves_low_memory();
}
static struct
{
	unsigned char *memory;
	unsigned long physical, bytes;
} normal_space;

int xr_texture_cache_normal_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes)
{
	*memory = normal_space.memory;
	*physical = normal_space.physical;
	*bytes = normal_space.bytes;
	return normal_space.bytes != 0;
}

/* Every level's reflections (xr_cubes.c; tools/h3x_cubes.py keeps a level's within this), taken with the cache for the
same reason: 384 KB of the 1.5 MB a 64 MB console's kernel has left in a level. */
#define CUBE_SPACE_BYTES (384UL * 1024UL)
static struct
{
	unsigned char *memory;
	unsigned long physical, bytes;
} cube_space;

int xr_texture_cache_cube_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes)
{
	*memory = cube_space.memory;
	*physical = cube_space.physical;
	*bytes = cube_space.bytes;
	return cube_space.bytes != 0;
}

unsigned long xr_texture_cube_word(unsigned long side, unsigned long levels)
{
	return FORMAT_WORD_BASE | 4UL | ((unsigned long)formats[XR_FORMAT_DXT1].swizzled << 8) | (levels << 16) |
		(log2_of(side) << 20) | (log2_of(side) << 24);
}

int xr_texture_cache_start(unsigned long bytes)
{
	unsigned long extra, normals;

	if (cache.base)
		return 1;
	bytes = (bytes + 0xfffUL) & ~0xfffUL;
	/* ordinary cached memory, not write-combined like the push buffer:
	swizzling scatters its writes, which write combining makes slow, and on
	this bus a device's reads see what the processor's cache still holds
	(the same holds for the game's own memory under xr_texture_wrap). If a
	console ever shows stale texels, this flag is the first thing to try. */
	normals = large_memory_title() ? NORMAL_SPACE_BYTES : 0;
	extra = normals + CUBE_SPACE_BYTES;
	{
		const char *wc_setting = port_xbox_getenv("HALO3_XBOX_WC_CACHE");
		int want_wc = !wc_setting || wc_setting[0] != '0';
		unsigned long protect = want_wc ? (PAGE_READWRITE | PAGE_WRITECOMBINE) : PAGE_READWRITE;

		cache.base = nx_physical_alloc(bytes + extra, 0xffffffffUL, 4096, protect);
		if (!cache.base && extra)
		{
			extra = 0;
			cache.base = nx_physical_alloc(bytes, 0xffffffffUL, 4096, protect);
		}
		if (!cache.base && want_wc)
		{
			want_wc = 0;
			cache.base = nx_physical_alloc(bytes, 0xffffffffUL, 4096, PAGE_READWRITE);
		}
		cache.write_combined = cache.base ? want_wc : 0;
	}
	if (!cache.base)
		return 0;
	cache.physical = nx_physical_address(cache.base);
	cache.bytes = bytes;
	xr_log("texture cache: %lu KB at physical %08lx (%s)", bytes / 1024, cache.physical,
		cache.write_combined ? "write-combined" : "cached");
	if (extra)
	{
		cube_space.memory = cache.base + bytes + normals;
		cube_space.physical = cache.physical + bytes + normals;
		cube_space.bytes = CUBE_SPACE_BYTES;
		xr_log("texture cache: %lu KB more after it for the level's cube maps (xr_cubes.c)", CUBE_SPACE_BYTES / 1024);
	}
	if (extra && normals)
	{
		normal_space.memory = cache.base + bytes;
		normal_space.physical = cache.physical + bytes;
		normal_space.bytes = normals;
		xr_log("texture cache: %lu KB more after it for the objects' normals (xr_mesh.c)", normals / 1024);
	}
	/* (h3_vbcopy.py) its last 512 KB for the vertex copies */
	if (bytes >= 1536UL * 1024UL)
	{
		cache.bytes = bytes - VERTEX_SPACE_BYTES;
		vertex_space.memory = cache.base + cache.bytes;
		vertex_space.physical = cache.physical + cache.bytes;
		vertex_space.bytes = VERTEX_SPACE_BYTES;
		xr_log("texture cache: its last %lu KB kept for vertex copies (xr_mesh.c)", VERTEX_SPACE_BYTES / 1024);
	}
	return 1;
}

void xr_texture_cache_usage(unsigned long *bytes, unsigned long *count, unsigned long *evictions)
{
	*bytes = cache.used;
	*count = cache.count;
	*evictions = cache.evictions;
}

static struct xr_texture *free_slot(void)
{
	static unsigned long next;
	unsigned long tries;

	for (tries = 0; tries < TEXTURE_MAXIMUM; tries++)
	{
		struct xr_texture *texture = &cache.pool[(next + tries) % TEXTURE_MAXIMUM];

		if (!texture->in_use)
		{
			next = (next + tries + 1) % TEXTURE_MAXIMUM;
			memset(texture, 0, sizeof(*texture));
			return texture;
		}
	}
	return NULL;
}

/* the first gap of this many bytes, and the texture below it (NULL: none) */
static unsigned char *find_room(unsigned long bytes, struct xr_texture **below)
{
	unsigned char *cursor = cache.base;
	struct xr_texture *previous = NULL, *texture;

	for (texture = cache.lowest; texture; previous = texture, texture = texture->higher)
	{
		if ((unsigned long)(texture->memory - cursor) >= bytes)
			break;
		cursor = texture->memory + texture->bytes;
	}
	if (!texture && (unsigned long)(cache.base + cache.bytes - cursor) < bytes)
		return NULL;
	*below = previous;
	return cursor;
}

static void unlink_texture(struct xr_texture *texture)
{
	if (texture->lower)
		texture->lower->higher = texture->higher;
	else if (cache.lowest == texture)
		cache.lowest = texture->higher;
	if (texture->higher)
		texture->higher->lower = texture->lower;
	texture->lower = texture->higher = NULL;
	if (texture->bytes)
	{
		cache.used -= texture->bytes;
		cache.count--;
	}
}

/* frames are numbered from 1 here, so that 0 is "never drawn" */
static unsigned long frame_now(void)
{
	return xr_frame_count() + 1;
}

/* the least recently drawn texture that may go; 0 when none may */
static int evict_one(void)
{
	struct xr_texture *texture, *oldest = NULL;

	for (texture = cache.lowest; texture; texture = texture->higher)
	{
		/* not one made or drawn for the frame being built: its draws are
		in the push buffer, or about to be */
		if (!texture->owner || texture->used_frame == frame_now())
			continue;
		if (!oldest || texture->used_frame < oldest->used_frame)
			oldest = texture;
	}
	if (!oldest)
		return 0;
	/* the GPU may still be drawing with it */
	xr_fence_wait(oldest->fence);
	*oldest->owner = NULL;
	unlink_texture(oldest);
	oldest->in_use = 0;
	cache.evictions++;
	return 1;
}

static struct xr_texture *create(unsigned long width, unsigned long height, unsigned long levels, int format,
	struct xr_texture **owner)
{
	struct xr_texture *texture, *below = NULL;
	unsigned long bytes = 0, level, most_levels;
	unsigned char *memory;

	if (!cache.base || format < 0 || format >= XR_FORMAT_COUNT || !width || !height || width > 4096 || height > 4096)
		return NULL;
	texture = free_slot();
	if (!texture)
	{
		/* (every slot taken: one eviction frees one) */
		if (!evict_one() || !(texture = free_slot()))
			return NULL;
	}
	texture->width = (unsigned short)width;
	texture->height = (unsigned short)height;
	texture->format = (unsigned char)format;
	texture->linear = !(power_of_two(width) && power_of_two(height));
	if (texture->linear)
	{
		/* (no block format has a linear layout on the NV2A) */
		if (formats[format].blocks)
			return NULL;
		levels = 1;
		texture->pitch = (width * formats[format].bytes + PITCH_ALIGNMENT - 1) & ~(unsigned long)(PITCH_ALIGNMENT - 1);
	}
	most_levels = log2_of(width > height ? width : height) + 1;
	if (levels < 1)
		levels = 1;
	if (levels > most_levels)
		levels = most_levels;
	texture->levels = (unsigned char)levels;
	for (level = 0; level < levels; level++)
		bytes += level_bytes(texture, level);
	bytes = (bytes + TEXTURE_ALIGNMENT - 1) & ~(unsigned long)(TEXTURE_ALIGNMENT - 1);
	while (!(memory = find_room(bytes, &below)))
	{
		if (!evict_one())
		{
			static int reports;

			if (reports++ < 8)
				xr_log("texture cache: no room for %lux%lu (%lu KB): %lu KB of %lu in use, %lu textures", width, height,
					bytes / 1024, cache.used / 1024, cache.bytes / 1024, cache.count);
			return NULL;
		}
	}
	texture->memory = memory;
	texture->bytes = bytes;
	texture->physical = cache.physical + (unsigned long)(memory - cache.base);
	if (texture->linear)
		texture->format_word = FORMAT_WORD_BASE | ((unsigned long)formats[format].linear << 8) | (1UL << 16);
	else
		texture->format_word = FORMAT_WORD_BASE | ((unsigned long)formats[format].swizzled << 8) | (levels << 16) |
			(log2_of(width) << 20) | (log2_of(height) << 24);
	texture->owner = owner;
	/* (made for the frame being built: not evicted before its first draw) */
	texture->used_frame = frame_now();
	texture->lower = below;
	texture->higher = below ? below->higher : cache.lowest;
	if (below)
		below->higher = texture;
	else
		cache.lowest = texture;
	if (texture->higher)
		texture->higher->lower = texture;
	texture->in_use = 1;
	cache.used += bytes;
	cache.count++;
	return texture;
}

struct xr_texture *xr_texture_create(unsigned long width, unsigned long height, unsigned long levels, int format)
{
	return create(width, height, levels, format, NULL);
}

struct xr_texture *xr_texture_create_evictable(unsigned long width, unsigned long height, unsigned long levels,
	int format, struct xr_texture **owner)
{
	return create(width, height, levels, format, owner);
}

struct xr_texture *xr_texture_wrap(const void *texels, unsigned long width, unsigned long height, unsigned long pitch,
	int format)
{
	struct xr_texture *texture;
	unsigned long physical;

	if (!texels || format < 0 || format >= XR_FORMAT_COUNT || formats[format].blocks || !width || !height ||
		width > 4096 || height > 4096 || pitch < width * formats[format].bytes || pitch > 0xffff)
		return NULL;
	/* The GPU reads physical memory: the rows must be one run of it, where
	the GPU reaches (xr_core.c). That turns away ordinary heap memory and the
	console layer's scratch window, where the game's unused render surfaces
	live. */
	physical = xr_physical_run(texels, pitch * height);
	if (!physical)
		return NULL;
	texture = free_slot();
	if (!texture)
		return NULL;
	texture->width = (unsigned short)width;
	texture->height = (unsigned short)height;
	texture->format = (unsigned char)format;
	texture->levels = 1;
	texture->linear = 1;
	texture->wrapped = 1;
	texture->pitch = pitch;
	texture->memory = (unsigned char *)texels;
	texture->physical = physical;
	texture->format_word = FORMAT_WORD_BASE | ((unsigned long)formats[format].linear << 8) | (1UL << 16);
	texture->in_use = 1;
	return texture;
}

/* A whole texture in the NV2A's own layout, where it lies: sides that are powers of two, swizzled or in blocks,
its levels one straight after another (the layout create() gives its own). The console's map converter writes
the maps' textures this way (port/xbox/tools/h3x_resources.py), so that a texture is drawn from the page the
resource pager read it into: nothing is converted and the texture cache holds no second copy. */
struct xr_texture *xr_texture_wrap_levels(const void *texels, unsigned long width, unsigned long height, unsigned long levels,
	int format)
{
	struct xr_texture *texture, layout;
	unsigned long physical, bytes = 0, level, most_levels;

	if (!texels || format < 0 || format >= XR_FORMAT_COUNT || !power_of_two(width) || !power_of_two(height) ||
		width > 4096 || height > 4096)
		return NULL;
	most_levels = log2_of(width > height ? width : height) + 1;
	if (levels < 1)
		levels = 1;
	if (levels > most_levels)
		levels = most_levels;
	memset(&layout, 0, sizeof(layout));
	layout.width = (unsigned short)width;
	layout.height = (unsigned short)height;
	layout.format = (unsigned char)format;
	for (level = 0; level < levels; level++)
		bytes += level_bytes(&layout, level);
	physical = xr_physical_run(texels, bytes);
	if (!physical)
		return NULL;
	texture = free_slot();
	if (!texture)
		return NULL;
	texture->width = (unsigned short)width;
	texture->height = (unsigned short)height;
	texture->format = (unsigned char)format;
	texture->levels = (unsigned char)levels;
	texture->wrapped = 1;
	texture->memory = (unsigned char *)texels;
	texture->physical = physical;
	texture->format_word = FORMAT_WORD_BASE | ((unsigned long)formats[format].swizzled << 8) | (levels << 16) |
		(log2_of(width) << 20) | (log2_of(height) << 24);
	texture->in_use = 1;
	return texture;
}

/* (h3_texcopy.py) A whole texture in the layout xr_texture_wrap_levels takes, copied into the cache: for a map's
texture whose memory is not one run of physical memory the GPU reaches (on a console whose kernel manages 128 MB the
game's pool is several pieces, and a texture read across a join was left out: the trees on real hardware). The
levels larger than side are skipped; they come first, one after another, as create() lays its own out. */
struct xr_texture *xr_texture_copy_levels(const void *texels, unsigned long width, unsigned long height,
	unsigned long levels, int format, unsigned long side, struct xr_texture **owner)
{
	struct xr_texture *texture, layout;
	const unsigned char *from = (const unsigned char *)texels;
	unsigned long first = 0, level, most_levels, bytes = 0;

	if (!texels || format < 0 || format >= XR_FORMAT_COUNT || !power_of_two(width) || !power_of_two(height) ||
		width > 4096 || height > 4096)
		return NULL;
	most_levels = log2_of(width > height ? width : height) + 1;
	if (levels < 1)
		levels = 1;
	if (levels > most_levels)
		levels = most_levels;
	memset(&layout, 0, sizeof(layout));
	layout.width = (unsigned short)width;
	layout.height = (unsigned short)height;
	layout.format = (unsigned char)format;
	while (side && first + 1 < levels && (level_side(width, first) > side || level_side(height, first) > side))
	{
		from += level_bytes(&layout, first);
		first++;
	}
	texture = create(level_side(width, first), level_side(height, first), levels - first, format, owner);
	if (!texture)
		return NULL;
	/* (create() keeps the sides of a power of two: its levels are the source's from the first on) */
	for (level = 0; level < texture->levels; level++)
		bytes += level_bytes(texture, level);
	memcpy(texture->memory, from, bytes);
	xr_texture_cache_written = 1;
	return texture;
}

/* (h3_texcopy.py) one level of plain rows (what xr_texture_wrap takes), copied into the cache likewise */
struct xr_texture *xr_texture_copy_rows(const void *texels, unsigned long width, unsigned long height,
	unsigned long pitch, int format, struct xr_texture **owner)
{
	struct xr_texture *texture;
	const unsigned char *from = (const unsigned char *)texels;
	unsigned long row, row_bytes;

	if (!texels || format < 0 || format >= XR_FORMAT_COUNT || formats[format].blocks || !width || !height ||
		width > 4096 || height > 4096 || pitch < width * formats[format].bytes)
		return NULL;
	/* (a texture whose sides are powers of two would be swizzled in the cache: not these rows) */
	if (power_of_two(width) && power_of_two(height))
		return NULL;
	texture = create(width, height, 1, format, owner);
	if (!texture)
		return NULL;
	row_bytes = width * formats[format].bytes;
	for (row = 0; row < height; row++)
		memcpy(texture->memory + row * texture->pitch, from + row * pitch, row_bytes);
	xr_texture_cache_written = 1;
	return texture;
}

void xr_texture_destroy(struct xr_texture *texture)
{
	if (!texture || !texture->in_use)
		return;
	/* its memory is free for the next texture: not while the GPU draws
	with it. (AUDIT 72: a texture wrapped where its texels lie owns no cache
	memory: no wait, which drained the GPU mid-frame) */
	if (!texture->wrapped)
	{
		xr_fence_wait(texture->fence);
		unlink_texture(texture);
	}
	texture->in_use = 0;
}

void xr_texture_touch(struct xr_texture *texture)
{
	texture->used_frame = frame_now();
	texture->fence = xr_fence_after_draws();
}

unsigned long xr_texture_width(const struct xr_texture *texture)
{
	return texture ? texture->width : 0;
}

unsigned long xr_texture_height(const struct xr_texture *texture)
{
	return texture ? texture->height : 0;
}

/* ---------- writing texels */

void xr_texture_write_row(struct xr_texture *texture, unsigned long level, unsigned long y, const void *texels)
{
	xr_texture_cache_written = 1;
	unsigned long width, bytes, mask_x, mask_y, offset_x = 0, offset_y = 0, bit, x;
	unsigned char *destination;

	if (!texture || !texels || texture->wrapped || level >= texture->levels || formats[texture->format].blocks)
		return;
	destination = xr_texture_level(texture, level, NULL);
	width = level_side(texture->width, level);
	bytes = formats[texture->format].bytes;
	if (y >= level_side(texture->height, level))
		return;
	if (texture->linear)
	{
		memcpy(destination + y * texture->pitch, texels, width * bytes);
		return;
	}
	xr_swizzle_masks(width, level_side(texture->height, level), &mask_x, &mask_y);
	/* y's bits into the index bits the mask gives them, lowest first */
	for (bit = 1; mask_y >= bit && bit; bit <<= 1)
	{
		if (mask_y & bit)
		{
			if (y & 1)
				offset_y |= bit;
			y >>= 1;
		}
	}
	switch (bytes)
	{
	case 1:
		for (x = 0; x < width; x++)
		{
			destination[offset_x | offset_y] = ((const unsigned char *)texels)[x];
			offset_x = (offset_x - mask_x) & mask_x;
		}
		break;
	case 2:
		for (x = 0; x < width; x++)
		{
			((unsigned short *)destination)[offset_x | offset_y] = ((const unsigned short *)texels)[x];
			offset_x = (offset_x - mask_x) & mask_x;
		}
		break;
	default:
		for (x = 0; x < width; x++)
		{
			((unsigned long *)destination)[offset_x | offset_y] = ((const unsigned long *)texels)[x];
			offset_x = (offset_x - mask_x) & mask_x;
		}
		break;
	}
}

void xr_texture_write(struct xr_texture *texture, unsigned long level, const void *texels, unsigned long pitch)
{
	if (!cache.write_combined)
		xr_texture_cache_written = 1;
	const unsigned char *source = texels;
	unsigned long width, height, bytes, row, mask_x, mask_y, offset_x, offset_y, x;
	unsigned char *destination;

	if (!texture || !texels || texture->wrapped || level >= texture->levels)
		return;
	/* (a texture drawn before and written again: the GPU first) */
	if (texture->fence && !xr_fence_passed(texture->fence))
		xr_fence_wait(texture->fence);
	destination = xr_texture_level(texture, level, NULL);
	width = level_side(texture->width, level);
	height = level_side(texture->height, level);
	bytes = formats[texture->format].bytes;
	if (texture->linear)
	{
		for (row = 0; row < height; row++)
			memcpy(destination + row * texture->pitch, source + row * pitch, width * bytes);
		if (cache.write_combined)
			__asm__ __volatile__("sfence" ::: "memory");
		return;
	}
	if (formats[texture->format].blocks)
	{
		unsigned long row_bytes = ((width + 3) / 4) * bytes;

		for (row = 0; row < (height + 3) / 4; row++)
			memcpy(destination + row * row_bytes, source + row * pitch, row_bytes);
		if (cache.write_combined)
			__asm__ __volatile__("sfence" ::: "memory");
		return;
	}
	rx_gpu_swizzle_rect(source, pitch, destination, width, height, bytes);
	if (cache.write_combined)
		__asm__ __volatile__("sfence" ::: "memory");
	return;
	xr_swizzle_masks(width, height, &mask_x, &mask_y);
	offset_y = 0;
	for (row = 0; row < height; row++)
	{
		offset_x = 0;
		switch (bytes)
		{
		case 1:
			for (x = 0; x < width; x++)
			{
				destination[offset_x | offset_y] = source[x];
				offset_x = (offset_x - mask_x) & mask_x;
			}
			break;
		case 2:
			for (x = 0; x < width; x++)
			{
				((unsigned short *)destination)[offset_x | offset_y] = ((const unsigned short *)source)[x];
				offset_x = (offset_x - mask_x) & mask_x;
			}
			break;
		default:
			for (x = 0; x < width; x++)
			{
				((unsigned long *)destination)[offset_x | offset_y] = ((const unsigned long *)source)[x];
				offset_x = (offset_x - mask_x) & mask_x;
			}
			break;
		}
		offset_y = (offset_y - mask_y) & mask_y;
		source += pitch;
	}
}

/* h3_fx: cube maps */
/* ---------- cube maps (the water's sky: xr_water.c)

Six square faces, each a swizzled texture with its levels, one after another (+x, -x, +y, -y, +z, -z; a face's
bytes rounded up to 128, the retail runtime's alignment); bit 2 of the format register says so. Never evicted.
Not block compressed, sides powers of two. */

static unsigned long cube_face_bytes(const struct xr_texture *texture)
{
	unsigned long bytes = 0, level;

	for (level = 0; level < texture->levels; level++)
		bytes += level_bytes(texture, level);
	return (bytes + TEXTURE_ALIGNMENT - 1) & ~(unsigned long)(TEXTURE_ALIGNMENT - 1);
}

struct xr_texture *xr_texture_create_cube(unsigned long side, unsigned long levels, int format)
{
	struct xr_texture *texture, *below = NULL;
	unsigned long bytes, most_levels;
	unsigned char *memory;

	if (!cache.base || format < 0 || format >= XR_FORMAT_COUNT || formats[format].blocks || !power_of_two(side) ||
		side > 512)
		return NULL;
	texture = free_slot();
	if (!texture)
	{
		if (!evict_one() || !(texture = free_slot()))
			return NULL;
	}
	texture->width = texture->height = (unsigned short)side;
	texture->format = (unsigned char)format;
	most_levels = log2_of(side) + 1;
	if (levels < 1)
		levels = 1;
	if (levels > most_levels)
		levels = most_levels;
	texture->levels = (unsigned char)levels;
	bytes = 6 * cube_face_bytes(texture);
	while (!(memory = find_room(bytes, &below)))
	{
		if (!evict_one())
			return NULL;
	}
	texture->memory = memory;
	texture->bytes = bytes;
	texture->physical = cache.physical + (unsigned long)(memory - cache.base);
	texture->format_word = FORMAT_WORD_BASE | 4UL | ((unsigned long)formats[format].swizzled << 8) | (levels << 16) |
		(log2_of(side) << 20) | (log2_of(side) << 24);
	texture->used_frame = frame_now();
	texture->lower = below;
	texture->higher = below ? below->higher : cache.lowest;
	if (below)
		below->higher = texture;
	else
		cache.lowest = texture;
	if (texture->higher)
		texture->higher->lower = texture;
	texture->in_use = 1;
	cache.used += bytes;
	cache.count++;
	return texture;
}

/* where a face's level is, as the CPU addresses it (its texels swizzled); NULL past the texture's faces or levels */
unsigned char *xr_texture_cube_level(const struct xr_texture *texture, unsigned long face, unsigned long level)
{
	unsigned char *address;
	unsigned long index;

	if (!texture || !(texture->format_word & 4UL) || face >= 6 || level >= texture->levels)
		return NULL;
	xr_texture_cache_written = 1;
	address = texture->memory + face * cube_face_bytes(texture);
	for (index = 0; index < level; index++)
		address += level_bytes(texture, index);
	return address;
}
/* h3_fx: end of cube maps */
