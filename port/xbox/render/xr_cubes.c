/*
XR_CUBES.C

The level's cube maps: what a shaded object's surface mirrors (xr_game.c, "the specular").

A Halo 3 level has some tens of them, baked where its designers put a sample, and its BSPs' clusters name the one for
each place (the game follows the object from cluster to cluster: c_dynamic_cubemap_sample). The converter keeps none in
the map (a cube takes the Xbox 360's tiles there); they come in a file beside it, maps\<map>.h3c (port/xbox/tools/
h3x_cubes.py: 32 or 16 texels a side, DXT1, the same picture once), which is read whole into the room
kept for it after the texture cache (xr_texture.c) when a level's first object asks. No file: no reflections. A place
without a cube map has the game's default one, as on the Xbox 360.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "xr_internal.h"

#define CUBES_MAGIC 0x31433348UL   /* 'H3C1' */
#define CUBES_MAXIMUM 512
#define CUBES_DEFAULT 0xFFFFFFFFUL   /* the place of the cube for those without */

/* the file: this, `entries` pairs of (BSP << 16 | the cluster's cubemap_bitmap_index) and which cube, the cubes */
struct cubes_header
{
	unsigned long magic, entries, cubes, side, levels, face_bytes;
};

unsigned long xbox_map_generation(void);   /* nx_pager.c */
const char *xbox_map_path(void);
extern int xr_texture_cache_written;       /* xr_texture.c */

static struct
{
	struct cubes_header header;
	unsigned long generation;               /* the map it is of, plus one */
	unsigned long physical;
	unsigned long entries[CUBES_MAXIMUM][2];
	struct xr_texture texture;              /* the one last found */
} cubes;

static int cubes_read(HANDLE file, void *into, unsigned long bytes)
{
	DWORD read = 0;

	return ReadFile(file, into, bytes, &read, NULL) && read == bytes;
}

static void cubes_load(void)
{
	unsigned char *memory;
	unsigned long physical, room;
	char path[80];
	HANDLE file;

	memset(&cubes.header, 0, sizeof(cubes.header));
	if (!xr_texture_cache_cube_space(&memory, &physical, &room))
		return;
	snprintf(path, sizeof(path), "%s.h3c", xbox_map_path());
	file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
	{
		xr_log("cube maps: no %s: nothing reflects", path);
		return;
	}
	if (cubes_read(file, &cubes.header, sizeof(cubes.header)) && cubes.header.magic == CUBES_MAGIC &&
		cubes.header.entries <= CUBES_MAXIMUM && cubes.header.side >= 8 && cubes.header.side <= 128 &&
		cubes.header.levels >= 1 && cubes.header.levels <= 4 && cubes.header.face_bytes <= 0x4000 &&
		cubes.header.cubes <= room / 6 / (cubes.header.face_bytes ? cubes.header.face_bytes : 1) &&
		cubes_read(file, cubes.entries, cubes.header.entries * sizeof(cubes.entries[0])) &&
		cubes_read(file, memory, cubes.header.cubes * 6 * cubes.header.face_bytes))
	{
		cubes.physical = physical;
		cubes.texture.width = cubes.texture.height = (unsigned short)cubes.header.side;
		cubes.texture.levels = (unsigned char)cubes.header.levels;
		cubes.texture.format = XR_FORMAT_DXT1;
		cubes.texture.format_word = xr_texture_cube_word(cubes.header.side, cubes.header.levels);
		xr_texture_cache_written = 1;
		xr_log("cube maps: %s: %lu cubes of %lu texels a side for %lu places, %lu of %lu KB", path, cubes.header.cubes,
			cubes.header.side, cubes.header.entries, cubes.header.cubes * 6 * cubes.header.face_bytes / 1024, room / 1024);
	}
	else
	{
		xr_log("cube maps: %s cannot be used: nothing reflects", path);
		memset(&cubes.header, 0, sizeof(cubes.header));
	}
	CloseHandle(file);
}

const struct xr_texture *xr_cube_find(long bsp, long index)
{
	const unsigned long key = bsp < 0 || index < 0 ? CUBES_DEFAULT : (unsigned long)bsp << 16 | ((unsigned long)index & 0xFFFFUL);
	unsigned long entry;

	if (cubes.generation != xbox_map_generation() + 1)
	{
		cubes.generation = xbox_map_generation() + 1;
		cubes_load();
	}
	for (entry = 0; entry < cubes.header.entries; entry++)
	{
		if (cubes.entries[entry][0] == key && cubes.entries[entry][1] < cubes.header.cubes)
		{
			cubes.texture.physical = cubes.physical + cubes.entries[entry][1] * 6 * cubes.header.face_bytes;
			return &cubes.texture;
		}
	}
	return key == CUBES_DEFAULT ? NULL : xr_cube_find(-1, -1);
}
