/*
XR_BITMAP.C

The game's bitmaps as NV2A textures.

A texture reaches the renderer as the address of the game's texture header:
an Xbox 360 D3DBaseTexture, which a map's bitmap resources carry and the
game's texture references point at. Upstream's XGraphics layer describes
such a header in plain terms (port/sdk/d3d/d3d_port_texture.h: the Xbox 360
format, the size, where the base level and the mip levels are), and
upstream's converter knows where each level's blocks lie in that memory
(port/data/texture_convert.h: the Xbox 360 stores textures "tiled", in
32x32-block tiles of a scrambled order, big-endian, with the small mip
levels packed into one tile). The PC port converts a whole texture into a
scratch block with it; a 64 MB console has no such block to spare, so this
unit takes only the level layout from there and moves the texels itself,
straight into the texture cache, a block or a band of four rows at a time.

Two ways, by what the texture is:

- direct: a format the NV2A has too, at a size it can keep (DXT1/3/5 with
  sides that are powers of two; the plain 8-, 16- and 32-bit formats): each
  block or texel is byte-swapped and stored, swizzled where the NV2A wants
  that, with the mip levels the map gives;
- decoded: anything else that has an answer (a block compressed texture
  whose sides are not powers of two, which the NV2A cannot address; a
  texture larger than the size limit that has no smaller level to start
  from; the Xbox 360's one-channel block formats): decoded to colours,
  averaged down to the limit, and stored in a plain 16- or 32-bit format.

The size limit (256 texels a side unless set otherwise) is the texture
policy of port/xbox/analysis/TAGS_AND_TEXTURES.md at its simplest: a texture
starts at the first of its own levels that fits, and what is still larger is
averaged down. The offline converter will do all of this ahead of time, and
better (it can recompress); this is the path that works on the retail maps
as they are.

Colours are left in the Xbox 360's gamma encoding (its piecewise curve is
close to a television's), since the renderer does no lighting in linear
space; channels the Xbox 360 marks signed (normal maps) are not drawn at all.

Textures the game fills itself (the font cache's glyph texture: xr_game.c
names them) are in the processor's byte order, and where their rows are
plain the GPU reads them in place: nothing is copied, and a new glyph is on
the screen with the next draw.
*/

#include <string.h>

#include "xr_internal.h"
#include "xr_game.h"

#include "../../sdk/d3d/d3d_port_texture.h"

/* (fit64) port_d3d_texture_get_source, with a level address below 64 KB taken as none: the header of a texture whose
resource has no data (a 64 MB map's converter left it out) keeps its never-relocated offsets (0x1000), and reading
there faulted. Nothing lies below 64 KB on the console (the XBE starts at 0x10000). (AUDIT 72: the 128 MB build
too: its maps' converter also leaves resources without data, --drop) */
static int xr_texture_source_get(const void *header, struct s_port_d3d_texture_source *out)
{
	if (!port_d3d_texture_get_source(header, out))
		return 0;
	/* (level 0 at an offset: the whole header was never relocated, its levels 1.. too) */
	if (out->base && (unsigned long)out->base < 0x10000UL)
		out->base = out->mip = 0;
	else if (out->mip && (unsigned long)out->mip < 0x10000UL)
		out->mip = 0;
	return 1;
}


/* the Xbox 360's texture formats (the low six bits of its D3DFORMAT) */
enum
{
	XENOS_8 = 2,
	XENOS_1_5_5_5 = 3,
	XENOS_5_6_5 = 4,
	XENOS_8_8_8_8 = 6,
	XENOS_8_8 = 10,
	XENOS_4_4_4_4 = 15,
	/* four 16-bit floats a texel (the game's "abgrfp16": the interface's colour gradients, such as the panel behind
	the main menu's items). The Xbox 360 names two formats for them; both hold its extended-range half floats. */
	XENOS_16_16_16_16_EXPAND = 29,
	XENOS_16_16_16_16_FLOAT = 32,
	XENOS_DXT1 = 18,
	XENOS_DXT2_3 = 19,
	XENOS_DXT4_5 = 20,
	/* two channels, each a block as DXT5's alpha (x, then y). The game's
	normal maps are these with signed channels, which are not colours and are
	refused below; but it also stores a great many base maps this way, a
	brightness in x and an alpha in y (its "dxn mono alpha": the terrain's
	layers, detail maps, armour): their format word reads (x, x, x, y) */
	XENOS_DXN = 49,
	XENOS_DXT3A = 58,
	XENOS_DXT5A = 59
};

/* a channel's source: one of the four the format stores, or a constant */
enum
{
	CHANNEL_X, CHANNEL_Y, CHANNEL_Z, CHANNEL_W, CHANNEL_ZERO, CHANNEL_ONE
};

/* the header's first word: its type and flags. A texture Direct3D made at
run time (not one of a map's) has this bit (port/sdk/xbox-api d3d9.h,
D3DCOMMON_D3DCREATED): unless the game told us it fills it itself, it is a
render target, and there is nothing in it to draw. */
#define HEADER_CREATED_AT_RUN_TIME 0x00100000UL

/* the widest level the decoder takes (its band buffers are static) */
#define BAND_WIDTH 2048

#define ENTRY_COUNT 4096
#define HOST_TEXTURE_COUNT 16
#define STREAMED_RANGE_COUNT 64

struct source
{
	struct s_xenos_texture_desc desc;
	struct s_xenos_texture_layout layout;
	const unsigned char *base, *mip;
	unsigned long format;        /* XENOS_* */
	unsigned long endian;        /* 0 none, 1 bytes in 16 bits, 2 bytes in 32, 3 16 bits in 32 */
	int tiled;
	unsigned long block;         /* texels along a block's side: 1 or 4 */
	unsigned long bytes;         /* a block's */
	unsigned long bytes_log2;
	unsigned char channel[4];    /* where red, green, blue and alpha come from: CHANNEL_* */
};

struct entry
{
	const void *header;          /* the key; NULL: free */
	const void *base, *mip;      /* what the texture was converted from: a change converts it again */
	unsigned long d3d_format, width, height, levels;
	struct xr_texture *texture;  /* (the cache clears it when it evicts the texture) */
	unsigned char unsupported;   /* nothing to draw from this header as it is */
	unsigned char host;          /* the game fills it: host byte order */
	unsigned char changed;       /* the game wrote into it since it was converted */
	unsigned short side;         /* the largest side it was converted for */
};

static struct
{
	struct entry entries[ENTRY_COUNT];
	unsigned long count;
	unsigned long maximum_side;
	unsigned long request_side;  /* the cap of the texture being converted, when its user gave one */
	unsigned long deep_pixels;   /* decoded textures up to this many texels keep 32 bits */
	/* headers the game fills itself */
	const void *host[HOST_TEXTURE_COUNT];
	/* what the pager rewrote, until the renderer's thread looks */
	volatile long streamed_lock;
	struct
	{
		unsigned long from, to;
	} streamed[STREAMED_RANGE_COUNT];
	int streamed_count, streamed_overflow;
	unsigned long converted, converted_bytes, failed;
	/* the memory the resource pager has streamed into for this map, as one
	span: what is in it is in the Xbox 360's byte order */
	unsigned long streamed_low, streamed_high, streamed_map;
} bitmaps; /* (no initializer: it would put the whole table in the executable) */

#define DEFAULT_MAXIMUM_SIDE 256
#define DEFAULT_DEEP_PIXELS (128 * 128)

void xr_set_texture_limits(unsigned long maximum_side, unsigned long deep_pixels)
{
	/* (a side of 0 would never be reached: at least one texel) */
	bitmaps.maximum_side = maximum_side ? maximum_side : 1;
	bitmaps.deep_pixels = deep_pixels;
}

/* (maximum_side is 0 until the limits are set: the defaults) */
static unsigned long maximum_side(void)
{
	if (bitmaps.request_side)
		return bitmaps.request_side;
	return bitmaps.maximum_side ? bitmaps.maximum_side : DEFAULT_MAXIMUM_SIDE;
}

static unsigned long deep_pixels(void)
{
	return bitmaps.maximum_side ? bitmaps.deep_pixels : DEFAULT_DEEP_PIXELS;
}

/* ---------- the source: an Xbox 360 texture's blocks */

static unsigned long stored_channels(unsigned long format)
{
	switch (format)
	{
	case XENOS_8: case XENOS_DXT3A: case XENOS_DXT5A: return 1;
	case XENOS_8_8: case XENOS_DXN: return 2;
	case XENOS_5_6_5: return 3;
	default: return 4;
	}
}

/* fills in what the header's format says; 0 for a kind this unit does not read */
static int describe_source(struct source *source, int host_order)
{
	unsigned long d3d_format = source->desc.d3d_format, last, channel;

	source->format = xenos_d3dformat_texture_format(d3d_format);
	/* The "as 16_16_16_16" formats hold their base format's data (the Xbox
	360's GPU only filters them at a higher precision): most of the retail
	maps' colour textures are DXT5 or 8888 in this form. */
	switch (source->format)
	{
	case 50: source->format = XENOS_8_8_8_8; break;
	case 51: source->format = XENOS_DXT1; break;
	case 52: source->format = XENOS_DXT2_3; break;
	case 53: source->format = XENOS_DXT4_5; break;
	default: break;
	}
	source->endian = host_order ? 0 : xenos_d3dformat_endian(d3d_format);
	source->tiled = xenos_d3dformat_tiled(d3d_format) != 0;
	switch (source->format)
	{
	case XENOS_8: source->block = 1; source->bytes = 1; break;
	case XENOS_1_5_5_5: case XENOS_5_6_5: case XENOS_8_8: case XENOS_4_4_4_4: source->block = 1; source->bytes = 2; break;
	case XENOS_8_8_8_8: source->block = 1; source->bytes = 4; break;
	case XENOS_16_16_16_16_EXPAND: case XENOS_16_16_16_16_FLOAT: source->block = 1; source->bytes = 8; break;
	case XENOS_DXT1: case XENOS_DXT3A: case XENOS_DXT5A: source->block = 4; source->bytes = 8; break;
	case XENOS_DXT2_3: case XENOS_DXT4_5: case XENOS_DXN: source->block = 4; source->bytes = 16; break;
	default: return 0;
	}
	source->bytes_log2 = source->bytes == 16 ? 4 : source->bytes == 8 ? 3 : source->bytes == 4 ? 2 : source->bytes == 2 ? 1 : 0;
	if (source->desc.dimension != k_xenos_dimension_2d || !xenos_texture_get_layout(&source->desc, &source->layout))
		return 0;
	/* What a shader reads in each of its four components: the format word
	names a stored channel or a constant for each, and a format with fewer
	channels than four repeats its last (upstream's xenos_texture_get_pc_info).
	A signed channel is a normal map's: not a colour. */
	last = stored_channels(source->format) - 1;
	for (channel = 0; channel < 4; channel++)
	{
		unsigned long from = xenos_d3dformat_swizzle(d3d_format, channel);

		if (from > CHANNEL_ONE)
			from = channel;
		if (from <= CHANNEL_W && from > last)
			from = last;
		source->channel[channel] = (unsigned char)from;
		/* (a float's sign is its own: only the integer formats' signed channels are normal maps) */
		if (from <= CHANNEL_W && source->format != XENOS_16_16_16_16_EXPAND && source->format != XENOS_16_16_16_16_FLOAT &&
			(xenos_d3dformat_sign(d3d_format, from) == 1 || xenos_d3dformat_sign(d3d_format, from) == 2))
			return 0;
	}
	return 1;
}

static unsigned long level_side(unsigned long side, unsigned long level)
{
	side >>= level;
	return side ? side : 1;
}

/* a block of a level, byte-swapped to the processor's order */
static void read_block(const struct source *source, unsigned long level, unsigned long block_x, unsigned long block_y,
	unsigned char *block)
{
	const struct s_xenos_level_layout *layout = &source->layout.levels[level];
	const unsigned char *data = layout->from_mip_address ? source->mip : source->base;
	unsigned long x = block_x + layout->packed_x_blocks, y = block_y + layout->packed_y_blocks, offset, index;

	if (source->tiled)
		offset = xenos_tiled_offset_2d(x, y, layout->row_pitch_bytes / source->bytes, source->bytes_log2);
	else
		offset = y * layout->row_pitch_bytes + (x << source->bytes_log2);
	data += layout->offset + offset;
	switch (source->endian)
	{
	case 1:
		for (index = 0; index + 1 < source->bytes; index += 2)
		{
			block[index] = data[index + 1];
			block[index + 1] = data[index];
		}
		if (source->bytes == 1)
			block[0] = data[0];
		break;
	case 2:
		for (index = 0; index + 3 < source->bytes; index += 4)
		{
			block[index] = data[index + 3];
			block[index + 1] = data[index + 2];
			block[index + 2] = data[index + 1];
			block[index + 3] = data[index];
		}
		for (; index < source->bytes; index++)
			block[index] = data[index];
		break;
	case 3:
		for (index = 0; index + 3 < source->bytes; index += 4)
		{
			block[index] = data[index + 2];
			block[index + 1] = data[index + 3];
			block[index + 2] = data[index];
			block[index + 3] = data[index + 1];
		}
		for (; index < source->bytes; index++)
			block[index] = data[index];
		break;
	default:
		memcpy(block, data, source->bytes);
		break;
	}
}

/* ---------- decoding a block to colours */

static unsigned long expand5(unsigned long value)
{
	return (value << 3) | (value >> 2);
}

static unsigned long expand6(unsigned long value)
{
	return (value << 2) | (value >> 4);
}

/* the sixteen colours of a DXT colour block (red, green, blue, alpha a
texel); punch_through: the three-colour kind of block exists (DXT1) */
static void decode_color_block(const unsigned char *block, int punch_through, unsigned char texels[16][4])
{
	unsigned long color0 = block[0] | ((unsigned long)block[1] << 8), color1 = block[2] | ((unsigned long)block[3] << 8);
	unsigned long codes = block[4] | ((unsigned long)block[5] << 8) | ((unsigned long)block[6] << 16) |
		((unsigned long)block[7] << 24);
	unsigned char palette[4][4];
	int index, channel;

	palette[0][0] = (unsigned char)expand5(color0 >> 11);
	palette[0][1] = (unsigned char)expand6((color0 >> 5) & 63);
	palette[0][2] = (unsigned char)expand5(color0 & 31);
	palette[1][0] = (unsigned char)expand5(color1 >> 11);
	palette[1][1] = (unsigned char)expand6((color1 >> 5) & 63);
	palette[1][2] = (unsigned char)expand5(color1 & 31);
	palette[0][3] = palette[1][3] = palette[2][3] = palette[3][3] = 0xff;
	if (color0 > color1 || !punch_through)
	{
		for (channel = 0; channel < 3; channel++)
		{
			palette[2][channel] = (unsigned char)((2 * palette[0][channel] + palette[1][channel]) / 3);
			palette[3][channel] = (unsigned char)((palette[0][channel] + 2 * palette[1][channel]) / 3);
		}
	}
	else
	{
		for (channel = 0; channel < 3; channel++)
		{
			palette[2][channel] = (unsigned char)((palette[0][channel] + palette[1][channel]) / 2);
			palette[3][channel] = 0;
		}
		palette[3][3] = 0;
	}
	for (index = 0; index < 16; index++)
		memcpy(texels[index], palette[(codes >> (2 * index)) & 3], 4);
}

/* the sixteen values of an interpolated-alpha block (DXT5's alpha, DXT5A)
into one channel of the texels */
static void decode_alpha_block(const unsigned char *block, unsigned char texels[16][4], int channel)
{
	unsigned long alpha0 = block[0], alpha1 = block[1], levels[8], step, half;

	levels[0] = alpha0;
	levels[1] = alpha1;
	if (alpha0 > alpha1)
	{
		for (step = 1; step < 7; step++)
			levels[step + 1] = ((7 - step) * alpha0 + step * alpha1 + 3) / 7;
	}
	else
	{
		for (step = 1; step < 5; step++)
			levels[step + 1] = ((5 - step) * alpha0 + step * alpha1 + 2) / 5;
		levels[6] = 0;
		levels[7] = 255;
	}
	/* eight three-bit codes in each 24-bit half */
	for (half = 0; half < 2; half++)
	{
		const unsigned char *bytes = block + 2 + 3 * half;
		unsigned long codes = bytes[0] | ((unsigned long)bytes[1] << 8) | ((unsigned long)bytes[2] << 16), index;

		for (index = 0; index < 8; index++)
			texels[half * 8 + index][channel] = (unsigned char)levels[(codes >> (3 * index)) & 7];
	}
}

/* the sixteen four-bit values of an explicit-alpha block (DXT3's alpha,
DXT3A): four 16-bit rows, a texel's value at bits 4x */
static void decode_explicit_block(const unsigned char *block, unsigned char texels[16][4], int channel)
{
	int index;

	for (index = 0; index < 16; index++)
	{
		unsigned long value = (block[index / 2] >> (4 * (index & 1))) & 15;

		texels[index][channel] = (unsigned char)(value | (value << 4));
	}
}

/* A block's texels as the four channels the format stores (x, y, z, w in
the texels' four bytes): one texel for the plain formats, sixteen for the
block formats. The DXT formats store red, green, blue, alpha as x, y, z, w. */
/* an Xbox 360 half float (a sign, five bits of exponent, ten of fraction; every exponent a number) as a colour
byte: 0 and below to 0, 1 and above to 255 */
static unsigned char half_to_byte(unsigned long half)
{
	const unsigned long exponent = (half >> 10) & 31, fraction = half & 1023;
	float value;

	if (half & 0x8000UL)
		return 0;
	if (exponent >= 15)
		return 255;
	/* below one: (1024 + fraction) / 1024 / 2^(15 - exponent), or fraction / 1024 / 2^14 for the smallest */
	value = (float)(exponent ? 1024 + fraction : fraction) * (1.0f / 1024.0f);
	value /= (float)(1UL << (exponent ? 15 - exponent : 14));
	return (unsigned char)(value * 255.0f + 0.5f);
}

static void decode_stored(const struct source *source, const unsigned char *block, unsigned char texels[16][4])
{
	unsigned long value;

	switch (source->format)
	{
	case XENOS_8:
		texels[0][0] = block[0];
		break;
	case XENOS_8_8:
		texels[0][0] = block[0];
		texels[0][1] = block[1];
		break;
	case XENOS_8_8_8_8:
		memcpy(texels[0], block, 4);
		break;
	case XENOS_16_16_16_16_EXPAND:
	case XENOS_16_16_16_16_FLOAT:
		for (value = 0; value < 4; value++)
			texels[0][value] = half_to_byte(block[value * 2] | ((unsigned long)block[value * 2 + 1] << 8));
		break;
	case XENOS_4_4_4_4:
		value = block[0] | ((unsigned long)block[1] << 8);
		texels[0][0] = (unsigned char)((value & 15) * 17);
		texels[0][1] = (unsigned char)(((value >> 4) & 15) * 17);
		texels[0][2] = (unsigned char)(((value >> 8) & 15) * 17);
		texels[0][3] = (unsigned char)((value >> 12) * 17);
		break;
	case XENOS_1_5_5_5:
		value = block[0] | ((unsigned long)block[1] << 8);
		texels[0][0] = (unsigned char)expand5(value & 31);
		texels[0][1] = (unsigned char)expand5((value >> 5) & 31);
		texels[0][2] = (unsigned char)expand5((value >> 10) & 31);
		texels[0][3] = (unsigned char)(value >> 15 ? 0xff : 0);
		break;
	case XENOS_5_6_5:
		value = block[0] | ((unsigned long)block[1] << 8);
		texels[0][0] = (unsigned char)expand5(value & 31);
		texels[0][1] = (unsigned char)expand6((value >> 5) & 63);
		texels[0][2] = (unsigned char)expand5(value >> 11);
		break;
	case XENOS_DXT1:
		decode_color_block(block, 1, texels);
		break;
	case XENOS_DXT2_3:
		decode_color_block(block + 8, 0, texels);
		decode_explicit_block(block, texels, 3);
		break;
	case XENOS_DXT4_5:
		decode_color_block(block + 8, 0, texels);
		decode_alpha_block(block, texels, 3);
		break;
	case XENOS_DXT5A:
		decode_alpha_block(block, texels, 0);
		break;
	case XENOS_DXN:
		decode_alpha_block(block, texels, 0);
		decode_alpha_block(block + 8, texels, 1);
		break;
	case XENOS_DXT3A:
		decode_explicit_block(block, texels, 0);
		break;
	default:
		break;
	}
}

/* ---------- which NV2A format */

/* the NV2A format whose texels are the source's, bit for bit once
byte-swapped; -1 when there is none */
static int direct_format(const struct source *source)
{
	const unsigned char *channel = source->channel;
	int zyx = channel[0] == CHANNEL_Z && channel[1] == CHANNEL_Y && channel[2] == CHANNEL_X;
	int xxx = channel[0] == CHANNEL_X && channel[1] == CHANNEL_X && channel[2] == CHANNEL_X;
	int xyzw = channel[0] == CHANNEL_X && channel[1] == CHANNEL_Y && channel[2] == CHANNEL_Z && channel[3] == CHANNEL_W;

	switch (source->format)
	{
	case XENOS_DXT1: return xyzw ? XR_FORMAT_DXT1 : -1;
	case XENOS_DXT2_3: return xyzw ? XR_FORMAT_DXT3 : -1;
	case XENOS_DXT4_5: return xyzw ? XR_FORMAT_DXT5 : -1;
	case XENOS_8_8_8_8:
		/* the low byte is x: blue in the NV2A's word, so red must be z */
		if (zyx && channel[3] == CHANNEL_W)
			return XR_FORMAT_A8R8G8B8;
		return zyx && channel[3] == CHANNEL_ONE ? XR_FORMAT_X8R8G8B8 : -1;
	case XENOS_4_4_4_4: return zyx && channel[3] == CHANNEL_W ? XR_FORMAT_A4R4G4B4 : -1;
	case XENOS_1_5_5_5: return zyx && channel[3] == CHANNEL_W ? XR_FORMAT_A1R5G5B5 : -1;
	case XENOS_5_6_5: return zyx && channel[3] == CHANNEL_ONE ? XR_FORMAT_R5G6B5 : -1;
	case XENOS_8:
		if (xxx && channel[3] == CHANNEL_ONE)
			return XR_FORMAT_L8;
		if (xxx && channel[3] == CHANNEL_X)
			return XR_FORMAT_AL8;
		/* (alpha alone: the Xbox 360 gives such a texture black or white
		colour as its header says, the NV2A white; the 2D path takes only
		alpha from these) */
		return channel[0] >= CHANNEL_ZERO && channel[1] >= CHANNEL_ZERO && channel[2] >= CHANNEL_ZERO &&
			channel[3] == CHANNEL_X ? XR_FORMAT_A8 : -1;
	case XENOS_8_8: return xxx && channel[3] == CHANNEL_Y ? XR_FORMAT_A8L8 : -1;
	default: return -1;
	}
}

/* the plain format a decoded texture of this many texels is stored in */
static int decoded_format(const struct source *source, unsigned long texels)
{
	const unsigned char *channel = source->channel;
	int deep = texels <= deep_pixels();

	if (channel[0] == channel[1] && channel[1] == channel[2] && channel[0] <= CHANNEL_W)
	{
		if (channel[3] == CHANNEL_ONE)
			return XR_FORMAT_L8;
		return channel[3] == channel[0] ? XR_FORMAT_AL8 : XR_FORMAT_A8L8;
	}
	if (channel[0] >= CHANNEL_ZERO && channel[1] >= CHANNEL_ZERO && channel[2] >= CHANNEL_ZERO && channel[3] <= CHANNEL_W)
		return XR_FORMAT_A8;
	if (channel[3] == CHANNEL_ONE)
		return deep ? XR_FORMAT_X8R8G8B8 : XR_FORMAT_R5G6B5;
	if (deep)
		return XR_FORMAT_A8R8G8B8;
	/* (DXT1's alpha is one bit) */
	return source->format == XENOS_DXT1 ? XR_FORMAT_A1R5G5B5 : XR_FORMAT_A4R4G4B4;
}

/* ---------- direct: blocks and texels as they are */

static struct xr_texture *convert_direct(const struct source *source, int format, unsigned long first_level,
	unsigned long level_count, struct xr_texture **owner)
{
	unsigned long width = level_side(source->desc.width, first_level), height = level_side(source->desc.height, first_level);
	struct xr_texture *texture = xr_texture_create_evictable(width, height, level_count, format, owner);
	unsigned long level;

	if (!texture)
		return NULL;
	for (level = 0; level < texture->levels; level++)
	{
		unsigned long level_width = level_side(width, level), level_height = level_side(height, level);
		unsigned long blocks_x = (level_width + source->block - 1) / source->block;
		unsigned long blocks_y = (level_height + source->block - 1) / source->block;
		unsigned char *destination = xr_texture_level(texture, level, NULL);
		unsigned long x, y;

		if (source->block == 4 || texture->linear)
		{
			/* rows of blocks, or of texels */
			unsigned long row_bytes = texture->linear ? texture->pitch : blocks_x * source->bytes;

			for (y = 0; y < blocks_y; y++)
			{
				for (x = 0; x < blocks_x; x++)
					read_block(source, first_level + level, x, y, destination + y * row_bytes + x * source->bytes);
			}
		}
		else
		{
			unsigned long mask_x, mask_y, offset_x, offset_y = 0;

			xr_swizzle_masks(level_width, level_height, &mask_x, &mask_y);
			for (y = 0; y < blocks_y; y++)
			{
				offset_x = 0;
				for (x = 0; x < blocks_x; x++)
				{
					read_block(source, first_level + level, x, y, destination + (offset_x | offset_y) * source->bytes);
					offset_x = (offset_x - mask_x) & mask_x;
				}
				offset_y = (offset_y - mask_y) & mask_y;
			}
		}
	}
	return texture;
}

/* ---------- decoded: colours, averaged down, in a plain format */

static void store_texel(unsigned char *out, int format, const unsigned long *sum, unsigned long count)
{
	unsigned long red = sum[0] / count, green = sum[1] / count, blue = sum[2] / count, alpha = sum[3] / count;

	switch (format)
	{
	case XR_FORMAT_A8R8G8B8:
		*(unsigned long *)out = (alpha << 24) | (red << 16) | (green << 8) | blue;
		break;
	case XR_FORMAT_X8R8G8B8:
		*(unsigned long *)out = 0xff000000UL | (red << 16) | (green << 8) | blue;
		break;
	case XR_FORMAT_R5G6B5:
		*(unsigned short *)out = (unsigned short)(((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3));
		break;
	case XR_FORMAT_A1R5G5B5:
		*(unsigned short *)out = (unsigned short)((alpha >= 128 ? 0x8000 : 0) | ((red >> 3) << 10) | ((green >> 3) << 5) |
			(blue >> 3));
		break;
	case XR_FORMAT_A4R4G4B4:
		*(unsigned short *)out = (unsigned short)(((alpha >> 4) << 12) | ((red >> 4) << 8) | ((green >> 4) << 4) | (blue >> 4));
		break;
	case XR_FORMAT_A8:
		*out = (unsigned char)alpha;
		break;
	case XR_FORMAT_A8L8:
		*(unsigned short *)out = (unsigned short)((alpha << 8) | red);
		break;
	default: /* L8, AL8 */
		*out = (unsigned char)red;
		break;
	}
}

static struct xr_texture *convert_decoded(const struct source *source, unsigned long level, unsigned long shift,
	struct xr_texture **owner, int *supported)
{
	/* four rows of the source level's colours, the sums of the output row
	being gathered, and that row in the texture's format */
	static unsigned char band[4][BAND_WIDTH][4];
	static unsigned long sums[BAND_WIDTH][4];
	static unsigned long counts[BAND_WIDTH];
	static unsigned char row[BAND_WIDTH * 4];
	unsigned long source_width = level_side(source->desc.width, level), source_height = level_side(source->desc.height, level);
	unsigned long width = level_side(source_width, shift), height = level_side(source_height, shift);
	unsigned long bytes, band_y, x, y, channel;
	struct xr_texture *texture;
	int format;

	if (source_width > BAND_WIDTH)
	{
		*supported = 0;
		return NULL;
	}
	format = decoded_format(source, width * height);
	texture = xr_texture_create_evictable(width, height, 1, format, owner);
	if (!texture)
		return NULL;
	bytes = xr_format_bytes(format);
	memset(sums, 0, sizeof(sums[0]) * width);
	memset(counts, 0, sizeof(counts[0]) * width);
	for (band_y = 0; band_y < source_height; band_y += 4)
	{
		unsigned char texels[16][4];
		unsigned char block[16];

		/* the band's colours: the stored channels, then each of red,
		green, blue and alpha from the channel or constant the format names */
		memset(texels, 0, sizeof(texels));
		if (source->block == 4)
		{
			for (x = 0; x < source_width; x += 4)
			{
				read_block(source, level, x / 4, band_y / 4, block);
				decode_stored(source, block, texels);
				/* (four texels a row of the block; the level's width is
				within the band, which is a whole number of blocks wide) */
				for (y = 0; y < 4; y++)
					memcpy(band[y][x], texels[y * 4], 16);
			}
		}
		else
		{
			for (y = 0; y < 4 && band_y + y < source_height; y++)
			{
				for (x = 0; x < source_width; x++)
				{
					read_block(source, level, x, band_y + y, block);
					decode_stored(source, block, texels);
					memcpy(band[y][x], texels[0], 4);
				}
			}
		}
		for (y = 0; y < 4 && band_y + y < source_height; y++)
		{
			unsigned long source_y = band_y + y, out_y = source_y >> shift;

			if (out_y >= height)
				out_y = height - 1;
			for (x = 0; x < source_width; x++)
			{
				const unsigned char *stored = band[y][x];
				unsigned long out_x = x >> shift;

				if (out_x >= width)
					out_x = width - 1;
				for (channel = 0; channel < 4; channel++)
				{
					unsigned long from = source->channel[channel];

					sums[out_x][channel] += from <= CHANNEL_W ? stored[from] : from == CHANNEL_ONE ? 255UL : 0UL;
				}
				counts[out_x]++;
			}
			/* the output row's last source row (the next one belongs to
			another row, or there is none): its texels out */
			{
				unsigned long next_out_y = (source_y + 1) >> shift;

				if (next_out_y >= height)
					next_out_y = height - 1;
				if (source_y + 1 == source_height || next_out_y != out_y)
				{
					for (x = 0; x < width; x++)
						store_texel(row + x * bytes, format, sums[x], counts[x] ? counts[x] : 1);
					xr_texture_write_row(texture, 0, out_y, row);
					memset(sums, 0, sizeof(sums[0]) * width);
					memset(counts, 0, sizeof(counts[0]) * width);
				}
			}
		}
	}
	return texture;
}

/* ---------- a header to a texture */

/* *supported is cleared when the header is of a kind there is no texture
for; a NULL with it still set is the cache without room, worth another try */
static struct xr_texture *convert(const struct s_port_d3d_texture_source *described, int host_order,
	struct xr_texture **owner, int *supported)
{
	struct source source;
	unsigned long level = 0, levels, shift = 0, width, height, largest;
	int format;

	memset(&source, 0, sizeof(source));
	source.desc = described->desc;
	source.base = described->base;
	source.mip = described->mip;
	if (!describe_source(&source, host_order))
	{
		*supported = 0;
		return NULL;
	}
	/* the levels there is memory for: without the base level (its page is
	not loaded: the game samples from level 1) the texture starts at level 1 */
	levels = source.mip ? source.desc.levels : 1;
	if (!source.base)
	{
		if (!source.mip || levels < 2)
		{
			*supported = 0;
			return NULL;
		}
		level = 1;
	}
	/* the first level that fits the size limit; what is still larger is
	averaged down */
	while (level + 1 < levels && (level_side(source.desc.width, level) > maximum_side() ||
		level_side(source.desc.height, level) > maximum_side()))
		level++;
	width = level_side(source.desc.width, level);
	height = level_side(source.desc.height, level);
	largest = width > height ? width : height;
	while ((largest >> shift) > maximum_side())
		shift++;
	format = direct_format(&source);
	if (format >= 0 && !shift)
	{
		int powers_of_two = !(width & (width - 1)) && !(height & (height - 1));

		/* a linear texture (sides not powers of two) has one level and
		cannot be block compressed */
		if (powers_of_two)
			return convert_direct(&source, format, level, levels - level, owner);
		if (!xr_format_is_blocks(format))
			return convert_direct(&source, format, level, 1, owner);
	}
	return convert_decoded(&source, level, shift, owner, supported);
}

/* a texture the game fills, read where it is: its rows must be plain (not
tiled) and its format one the NV2A reads as it is */
static struct xr_texture *wrap_in_place(const struct s_port_d3d_texture_source *described)
{
	struct source source;
	int format;

	memset(&source, 0, sizeof(source));
	source.desc = described->desc;
	source.base = described->base;
	if (!source.base || !describe_source(&source, 1) || source.tiled || source.block != 1)
		return NULL;
	format = direct_format(&source);
	if (format < 0)
		return NULL;
	return xr_texture_wrap(source.base, source.desc.width, source.desc.height, source.layout.levels[0].row_pitch_bytes,
		format);
}

/* A texture the console's map converter wrote (port/xbox/tools/h3x_resources.py, its "console-native" textures):
the map's bytes are already an NV2A texture, as this unit would have built it in the texture cache. The converter
marks it in the format word: not tiled, no byte order to undo, and the number format bit (bit 17) set. No
texture of a retail map has the three together: an untiled 8-bit one has no byte order either (the particle
gradients, 256x1), but the number format bit is only ever set on the 16-bit float formats, which this layout does
not use. The format and the channels are named as for any other texture, so direct_format() says which NV2A
format the bytes are. Sides that are powers of two: every level, swizzled or in blocks, one after another, from
the base address. Any other size: one level of plain rows. Drawn where it lies. */
static int console_layout(const struct source *source)
{
	return !source->tiled && source->endian == 0 && ((source->desc.d3d_format >> 17) & 1);
}

/* (h3_texcopy.py) HALO3_XBOX_TEXTURE_COPY: 0 a console texture the GPU cannot read where it lies is left out (as
before), 1 it is drawn from a copy in the texture cache (the default), 2 every console texture is (a test of the
copies) */
char *port_xbox_getenv(const char *name);
#define COPY_SIDE 512                 /* a copy's largest side: its larger levels are left out */
#define COPY_ROWS_LIMIT (256 * 1024)  /* plain rows larger than this are not copied */

static int copy_mode(void)
{
	static int mode = -1;

	if (mode < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_TEXTURE_COPY");

		mode = text && text[0] >= '0' && text[0] <= '2' ? text[0] - '0' : 1;
		if (mode != 1)
			xr_log("bitmaps: HALO3_XBOX_TEXTURE_COPY=%d (%s)", mode, mode ? "every map texture drawn from a copy" :
				"a texture the GPU cannot read where it lies is left out");
	}
	return mode;
}

static struct xr_texture *note_copy(struct xr_texture *texture, const void *data, unsigned long width,
	unsigned long height)
{
	static unsigned long copies;

	if (texture && copies++ < 16)
		xr_log("bitmap at %p (%lux%lu): not one run of memory the GPU reads, drawn from a copy in the texture cache "
			"(%lux%lu, %lu KB)", data, width, height, (unsigned long)texture->width, (unsigned long)texture->height,
			texture->bytes / 1024);
	return texture;
}

static struct xr_texture *wrap_console(const struct s_port_d3d_texture_source *described, int *is_console,
	struct xr_texture **owner)
{
	struct source source;
	const unsigned char *data = described->base ? described->base : described->mip;
	unsigned long width, height;
	int format;

	*is_console = 0;
	memset(&source, 0, sizeof(source));
	source.desc = described->desc;
	source.base = described->base;
	source.mip = described->mip;
	if (!data || !describe_source(&source, 0) || !console_layout(&source))
		return NULL;
	*is_console = 1;
	format = direct_format(&source);
	if (format < 0)
		return NULL;
	width = source.desc.width;
	height = source.desc.height;
	if (width && height && !(width & (width - 1)) && !(height & (height - 1)))
	{
		struct xr_texture *texture = copy_mode() == 2 ? NULL :
			xr_texture_wrap_levels(data, width, height, source.desc.levels, format);

		if (!texture && copy_mode())
			texture = note_copy(xr_texture_copy_levels(data, width, height, source.desc.levels, format, COPY_SIDE,
				owner), data, width, height);
		return texture;
	}
	if (source.block != 1)
		return NULL;
	{
		const unsigned long pitch = (width * source.bytes + 63) & ~63UL;
		struct xr_texture *texture = copy_mode() == 2 ? NULL : xr_texture_wrap(data, width, height, pitch, format);

		if (!texture && copy_mode() && pitch * height <= COPY_ROWS_LIMIT)
			texture = note_copy(xr_texture_copy_rows(data, width, height, pitch, format, owner), data, width, height);
		return texture;
	}
}

/* ---------- the table: header to texture */

static struct entry *find_entry(const void *header)
{
	unsigned long index = (((unsigned long)header >> 2) * 2654435761UL) >> 20, probe;

	for (probe = 0; probe < ENTRY_COUNT; probe++)
	{
		struct entry *entry = &bitmaps.entries[(index + probe) & (ENTRY_COUNT - 1)];

		if (entry->header == header || !entry->header)
			return entry;
	}
	return NULL;
}

static void forget_entry_texture(struct entry *entry)
{
	if (entry->texture)
	{
		xr_texture_destroy(entry->texture);
		entry->texture = NULL;
	}
	entry->unsupported = 0;
}

/* every header forgotten: the table is full of headers of maps and pages
long gone (entries are never removed one by one: the probing needs them) */
static void forget_all(void)
{
	unsigned long index;

	for (index = 0; index < ENTRY_COUNT; index++)
		forget_entry_texture(&bitmaps.entries[index]);
	memset(bitmaps.entries, 0, sizeof(bitmaps.entries));
	bitmaps.count = 0;
}

static int is_host_texture(const void *header)
{
	int index;

	for (index = 0; index < HOST_TEXTURE_COUNT; index++)
	{
		if (bitmaps.host[index] == header)
			return 1;
	}
	return 0;
}

struct xr_texture *xr_bitmap_texture(const void *header)
{
	return xr_bitmap_texture_capped(header, 0);
}

/* The same, for a user that wants the texture no larger than a side of its
own (a 3D surface's, far below the menu art's). A texture already made for a
smaller side is made again when a user asks for a larger one. */
struct xr_texture *xr_bitmap_texture_capped(const void *header, unsigned long side)
{
	struct s_port_d3d_texture_source described;
	struct entry *entry;
	int host;

	if (!header || header == (const void *)-1 || !xr_texture_source_get(header, &described))
		return NULL;
	/* A texture Direct3D made at run time (not one of a map's) holds what
	the game wrote into it through a lock, in the processor's byte order:
	the font cache's glyph texture, the debug font. It is drawn only where
	it is (wrap_in_place: plain rows, a format the NV2A reads as it is); a
	run-time texture that does not qualify is a render target of the Xbox
	360's renderer, which nothing here draws into, and is left out. */
	host = is_host_texture(header) || (*(const unsigned long *)header & HEADER_CREATED_AT_RUN_TIME) != 0;
	/* And any texture whose memory the resource pager never streamed into:
	the game filled it itself, in the processor's byte order, whatever byte
	order its Xbox 360 header names (the PC port's renderer keeps the same
	record: port_vk_memory_streamed). The font cache's glyph texture is one:
	taken for a map's, its bytes were swapped and its text came out magenta,
	the coverage in the green. */
	if (!host)
	{
		const unsigned long at = (unsigned long)(described.base ? described.base : described.mip);

		host = at && (at < bitmaps.streamed_low || at >= bitmaps.streamed_high);
	}
	entry = find_entry(header);
	if (!entry || (!entry->header && bitmaps.count >= ENTRY_COUNT * 3 / 4))
	{
		forget_all();
		entry = find_entry(header);
	}
	if (!entry->header)
	{
		entry->header = header;
		bitmaps.count++;
	}
	/* the same header, other memory or another texture: the resource was
	paged out and in, or the address reused */
	if (entry->base != described.base || entry->mip != described.mip || entry->d3d_format != described.desc.d3d_format ||
		entry->width != described.desc.width || entry->height != described.desc.height ||
		entry->levels != described.desc.levels || entry->host != (unsigned char)host)
	{
		forget_entry_texture(entry);
		entry->base = described.base;
		entry->mip = described.mip;
		entry->d3d_format = described.desc.d3d_format;
		entry->width = described.desc.width;
		entry->height = described.desc.height;
		entry->levels = described.desc.levels;
		entry->host = (unsigned char)host;
		entry->changed = 0;
	}
	if (entry->texture && entry->changed)
	{
		/* (a texture read in place shows the change by itself) */
		entry->changed = 0;
		if (!entry->texture->wrapped)
			forget_entry_texture(entry);
	}
	{
		const unsigned long want = side ? side : (bitmaps.maximum_side ? bitmaps.maximum_side : DEFAULT_MAXIMUM_SIDE);

		if (entry->texture && !entry->texture->wrapped && entry->side && entry->side < want)
			forget_entry_texture(entry);
		bitmaps.request_side = want;
		if (!entry->texture)
			entry->side = (unsigned short)want;
	}
	if (!entry->texture && !entry->unsupported)
	{
		if (!described.base && !described.mip)
			return NULL; /* no data yet: asked again at the next draw */
		int supported = 1;

		int is_console;

		/* already in the console's own layout (a map's texture, a menu's
		map picture): where it lies, or not at all (its bytes are not an
		Xbox 360 texture to convert) */
		entry->texture = wrap_console(&described, &is_console, &entry->texture);
		if (is_console && !entry->texture)
		{
			/* (no slot, or memory the GPU does not reach: worth
			another try at the next draw) */
			return NULL;
		}
		if (host && !entry->texture)
		{
			/* a render target of the Xbox 360's renderer, which nothing here
			draws into: those live on the console layer's scratch window */
			if ((described.base && xbox_scratch_contains(described.base)) ||
				(described.mip && xbox_scratch_contains(described.mip)))
				supported = 0;
			else
				entry->texture = wrap_in_place(&described);
		}
		/* (a texture the game fills that cannot be read in place is
		converted, and again when the game unlocks it:
		xr_game_host_texture_changed) */
		if (!entry->texture && supported)
		{
			static unsigned long made;

			entry->texture = convert(&described, host, &entry->texture, &supported);
			/* (work the map converter should have done) */
			if (entry->texture && made++ < 24)
				xr_log("bitmap %p: converted while running (Xbox 360 format %08lx, %lux%lu, %s)", header,
					(unsigned long)described.desc.d3d_format, (unsigned long)described.desc.width,
					(unsigned long)described.desc.height, host ? "the game's own" : "a map's");
		}
		if (entry->texture)
		{
			bitmaps.converted++;
			bitmaps.converted_bytes += entry->texture->bytes;
		}
		else if (!supported)
		{
			/* (the cache without room is worth another try at the next
			draw; a header there is no texture for is not) */
			entry->unsupported = 1;
			if (bitmaps.failed++ < 24)
				xr_log("bitmap %p: no texture (Xbox 360 format %08lx, %lux%lu, %lu levels, dimension %lu)", header,
					(unsigned long)described.desc.d3d_format, (unsigned long)described.desc.width,
					(unsigned long)described.desc.height, (unsigned long)described.desc.levels,
					(unsigned long)described.desc.dimension);
		}
	}
	/* an alpha-only bitmap whose colour the header makes the constant 0 (swizzle 4 for red, green and blue: the
	menus' black_25 .. black_90 dimming panels): black on the Xbox 360, white as the NV2A's A8 */
	if (entry->texture)
		entry->texture->black = xenos_d3dformat_swizzle(described.desc.d3d_format, 0) == CHANNEL_ZERO &&
			xenos_d3dformat_swizzle(described.desc.d3d_format, 1) == CHANNEL_ZERO &&
			xenos_d3dformat_swizzle(described.desc.d3d_format, 2) == CHANNEL_ZERO;
	return entry->texture;
}

int xr_bitmap_texture_missing(const void *header, unsigned long *format)
{
	struct s_port_d3d_texture_source described;
	struct entry *entry;

	*format = 0;
	if (!header || header == (const void *)-1 || !xr_texture_source_get(header, &described))
		return 1;
	*format = (unsigned long)described.desc.d3d_format;
	if (!described.base && !described.mip)
		return 2;
	entry = find_entry(header);
	if (entry && entry->header == header)
	{
		if (entry->texture)
			return 0;
		if (entry->unsupported)
			return 3;
	}
	return 4;
}

/* ---------- (h3_terrain.py) a terrain's weights, and a texture's mean colour

Halo 3's terrain shader mixes up to four materials by its blend map's red, green, blue and alpha, each divided by their
sum (as the processor's reading of a surface does: sample_diffuse_textures). Valhalla's ground has sums from a third to
1.7, and the register combiners cannot divide, so the renderer makes the weights' texture itself (xr_game.c, "a
terrain's layers"): for each texel the shares of three layers (the slots) in red, green and blue, and the rest in
alpha, of 255. The blend maps are small (Valhalla's ground 20x36 texels, its cliffs 256x256) and stay in the Xbox 360's
layout: the level no larger than 64 a side is decoded, its shares worked out, and laid over a texture whose sides are
powers of two, at most 64 (filtered between texels, or averaged down), with all its levels. Kept by the header, the
layers and the slots; made again when the cache evicted it or the pager rewrote the map's page. */
#define WEIGHTS_SOURCE_SIDE 64
#define WEIGHTS_SIDE 64
#define WEIGHTS_COUNT 16

static struct
{
	const void *header, *base, *mip;
	unsigned long key;
	struct xr_texture *texture;      /* (the cache clears it when it evicts the texture) */
	float shares[3];
	int unsupported;
	unsigned long no_room;           /* the frame (+ 1) the cache had no room for it: not tried again in that frame */
} weights[WEIGHTS_COUNT];
static unsigned long weights_next;

static unsigned long weights_sample(unsigned char (*source)[4], unsigned long width, unsigned long height, long x,
	long y, int wrap, unsigned long channel)
{
	if (wrap)
	{
		x = ((x % (long)width) + (long)width) % (long)width;
		y = ((y % (long)height) + (long)height) % (long)height;
	}
	else
	{
		x = x < 0 ? 0 : x >= (long)width ? (long)width - 1 : x;
		y = y < 0 ? 0 : y >= (long)height ? (long)height - 1 : y;
	}
	return source[(unsigned long)y * width + (unsigned long)x][channel];
}

struct xr_texture *xr_bitmap_terrain_weights(const void *header, unsigned long layers, const int slots[3],
	unsigned long keep, int wrap, float shares[3])
{
	/* (the source's shares, then the levels in turn with the texture's level 0: 32 KB for both) */
	static unsigned char source_shares[WEIGHTS_SOURCE_SIDE * WEIGHTS_SOURCE_SIDE][4];
	static unsigned char level_texels[WEIGHTS_SIDE * WEIGHTS_SIDE][4];
	unsigned char (*const buffers[2])[4] = { level_texels, source_shares };
	static unsigned long row[WEIGHTS_SIDE];
	struct s_port_d3d_texture_source described;
	struct source source;
	unsigned long key = (layers & 15UL) | (wrap ? 16UL : 0UL) | ((keep & 7UL) << 14), index, level, levels, width, height, x, y;
	unsigned long out_width = 1, out_height = 1, out_levels = 1, out_level, level_width, level_height, side;
	unsigned long sums[3] = { 0, 0, 0 };
	struct xr_texture *texture;
	int slot, current = 0;

	for (slot = 0; slot < 3; slot++)
		key |= (unsigned long)(slots[slot] >= 0 && slots[slot] < 4 ? slots[slot] + 1 : 0) << (5 + 3 * slot);
	if (!header || header == (const void *)-1 || !xr_texture_source_get(header, &described) ||
		(!described.base && !described.mip))
		return NULL;
	for (index = 0; index < WEIGHTS_COUNT; index++)
	{
		if (weights[index].header == header && weights[index].key == key && weights[index].base == described.base &&
			weights[index].mip == described.mip)
			break;
	}
	if (index < WEIGHTS_COUNT && (weights[index].unsupported || weights[index].no_room == xr_frame_count() + 1))
		return NULL;
	if (index < WEIGHTS_COUNT && weights[index].texture)
	{
		memcpy(shares, weights[index].shares, sizeof(weights[index].shares));
		return weights[index].texture;
	}
	if (index == WEIGHTS_COUNT)
	{
		index = weights_next++ % WEIGHTS_COUNT;
		if (weights[index].texture)
			xr_texture_destroy(weights[index].texture);
		memset(&weights[index], 0, sizeof(weights[index]));
		weights[index].header = header;
		weights[index].key = key;
		weights[index].base = described.base;
		weights[index].mip = described.mip;
	}
	/* the map's level no larger than WEIGHTS_SOURCE_SIDE a side */
	memset(&source, 0, sizeof(source));
	source.desc = described.desc;
	source.base = described.base;
	source.mip = described.mip;
	levels = source.mip ? source.desc.levels : 1;
	level = source.base ? 0 : 1;
	if (!describe_source(&source, 0) || console_layout(&source) || level >= levels ||
		source.format == XENOS_16_16_16_16_EXPAND || source.format == XENOS_16_16_16_16_FLOAT)
	{
		weights[index].unsupported = 1;
		return NULL;
	}
	while (level + 1 < levels && (level_side(source.desc.width, level) > WEIGHTS_SOURCE_SIDE ||
		level_side(source.desc.height, level) > WEIGHTS_SOURCE_SIDE))
		level++;
	width = level_side(source.desc.width, level);
	height = level_side(source.desc.height, level);
	if (width > WEIGHTS_SOURCE_SIDE || height > WEIGHTS_SOURCE_SIDE)
	{
		weights[index].unsupported = 1;
		return NULL;
	}
	/* the texture: sides that are powers of two, at most WEIGHTS_SIDE, all its levels (made first: without room
	nothing is decoded) */
	while (out_width < width)
		out_width <<= 1;
	while (out_height < height)
		out_height <<= 1;
	if (out_width > WEIGHTS_SIDE)
		out_width = WEIGHTS_SIDE;
	if (out_height > WEIGHTS_SIDE)
		out_height = WEIGHTS_SIDE;
	side = out_width > out_height ? out_width : out_height;
	while (side > 1)
	{
		side >>= 1;
		out_levels++;
	}
	texture = xr_texture_create_evictable(out_width, out_height, out_levels, XR_FORMAT_A8R8G8B8, &weights[index].texture);
	if (!texture)
	{
		weights[index].no_room = xr_frame_count() + 1;
		return NULL;
	}
	weights[index].texture = texture;
	/* each texel's shares: of the sum of the layers that are on, the slots' layers' (no weight at all: all the rest) */
	for (y = 0; y < height; y += source.block)
	{
		for (x = 0; x < width; x += source.block)
		{
			unsigned char block[16], texels[16][4];
			unsigned long texel;

			memset(texels, 0, sizeof(texels));
			read_block(&source, level, x / source.block, y / source.block, block);
			decode_stored(&source, block, texels);
			for (texel = 0; texel < source.block * source.block; texel++)
			{
				const unsigned long tx = x + texel % source.block, ty = y + texel / source.block;
				unsigned long value[4], total = 0, used = 0, channel;
				unsigned char *out;

				if (tx >= width || ty >= height)
					continue;
				for (channel = 0; channel < 4; channel++)
				{
					const unsigned long from = source.channel[channel];

					value[channel] = from <= CHANNEL_W ? texels[texel][from] : from == CHANNEL_ONE ? 255UL : 0UL;
					if (layers & (1UL << channel))
						total += value[channel];
				}
				out = source_shares[ty * width + tx];
				for (slot = 0; slot < 3; slot++)
				{
					unsigned long share = 0;

					if (total && slots[slot] >= 0 && slots[slot] < 4 && (layers & (1UL << slots[slot])))
						share = (value[slots[slot]] * 255UL + total / 2) / total;
					if (used + share > 255)
						share = 255 - used;
					out[slot] = (unsigned char)share;
					used += share;
				}
				out[3] = (unsigned char)(255 - used);
			}
		}
	}
	/* laid over the texture's sides: each texel the source at its centre, between texels */
	for (y = 0; y < out_height; y++)
	{
		for (x = 0; x < out_width; x++)
		{
			/* (in 256ths of a source texel; a source twice the size gives the mean of two) */
			const long sx = (long)(((2 * x + 1) * width * 128) / out_width) - 128;
			const long sy = (long)(((2 * y + 1) * height * 128) / out_height) - 128;
			const long x0 = sx >> 8, y0 = sy >> 8;
			const unsigned long fx = (unsigned long)sx & 255UL, fy = (unsigned long)sy & 255UL;
			unsigned char *out = level_texels[y * out_width + x];
			unsigned long channel, total = 0;

			for (channel = 0; channel < 3; channel++)
			{
				const unsigned long top = weights_sample(source_shares, width, height, x0, y0, wrap, channel) * (256 - fx) +
					weights_sample(source_shares, width, height, x0 + 1, y0, wrap, channel) * fx;
				const unsigned long bottom = weights_sample(source_shares, width, height, x0, y0 + 1, wrap, channel) *
					(256 - fx) + weights_sample(source_shares, width, height, x0 + 1, y0 + 1, wrap, channel) * fx;
				unsigned long value = (top * (256 - fy) + bottom * fy + 32768) >> 16;

				if (total + value > 255)
					value = 255 - total;
				out[channel] = (unsigned char)value;
				total += value;
				sums[channel] += value;
			}
			/* (alpha: the first pass's weight, which counts the slots that keep its grain) */
			out[3] = (unsigned char)(255 - total + ((keep & 1UL) ? out[0] : 0) + ((keep & 2UL) ? out[1] : 0) +
				((keep & 4UL) ? out[2] : 0));
		}
	}
	for (slot = 0; slot < 3; slot++)
		weights[index].shares[slot] = (float)sums[slot] / (255.0f * (float)(out_width * out_height));
	/* the levels, each the one above averaged two by two */
	level_width = out_width;
	level_height = out_height;
	for (out_level = 0;; out_level++)
	{
		const unsigned char (*texels)[4] = (const unsigned char (*)[4])buffers[current];
		unsigned long next_width, next_height;
		unsigned char (*next)[4];

		for (y = 0; y < level_height; y++)
		{
			for (x = 0; x < level_width; x++)
			{
				const unsigned char *t = texels[y * level_width + x];

				row[x] = ((unsigned long)t[3] << 24) | ((unsigned long)t[0] << 16) | ((unsigned long)t[1] << 8) | t[2];
			}
			xr_texture_write_row(texture, out_level, y, row);
		}
		if (out_level + 1 >= out_levels)
			break;
		next_width = level_width > 1 ? level_width / 2 : 1;
		next_height = level_height > 1 ? level_height / 2 : 1;
		next = buffers[1 - current];
		for (y = 0; y < next_height; y++)
		{
			for (x = 0; x < next_width; x++)
			{
				const unsigned long x0 = level_width > 1 ? 2 * x : x, x1 = level_width > 1 ? 2 * x + 1 : x;
				const unsigned long y0 = level_height > 1 ? 2 * y : y, y1 = level_height > 1 ? 2 * y + 1 : y;
				unsigned long channel;

				for (channel = 0; channel < 4; channel++)
					next[y * next_width + x][channel] = (unsigned char)((texels[y0 * level_width + x0][channel] +
						texels[y0 * level_width + x1][channel] + texels[y1 * level_width + x0][channel] +
						texels[y1 * level_width + x1][channel] + 2) / 4);
			}
		}
		level_width = next_width;
		level_height = next_height;
		current = 1 - current;
	}
	memcpy(shares, weights[index].shares, sizeof(weights[index].shares));
	return texture;
}

/* (h3_terrain.py) x's bits where the mask has its own (the swizzle's) */
static unsigned long deposit_bits(unsigned long value, unsigned long mask)
{
	unsigned long result = 0;

	while (mask)
	{
		const unsigned long lowest = mask & (~mask + 1);

		if (value & 1)
			result |= lowest;
		value >>= 1;
		mask &= mask - 1;
	}
	return result;
}

/* (h3_terrain.py) A texture's mean colour: the mean of its last level that has four texels or more on both sides (a
converted map's textures have all their levels, box filtered), or of its one level when that is small. */
int xr_texture_mean_color(const struct xr_texture *texture, float mean[3])
{
	unsigned long level = 0, index, width, height, offset = 0, x, y, count = 0, bytes, mask_x, mask_y;
	unsigned long sums[3] = { 0, 0, 0 };
	const unsigned char *memory;
	int blocks, channel;

	if (!texture || !texture->memory || texture->linear || texture->format >= XR_FORMAT_COUNT)
		return 0;
	blocks = xr_format_is_blocks(texture->format);
	bytes = xr_format_bytes(texture->format);
	while (level + 1 < texture->levels && level_side(texture->width, level + 1) >= 4 &&
		level_side(texture->height, level + 1) >= 4)
		level++;
	for (index = 0; index < level; index++)
	{
		const unsigned long w = level_side(texture->width, index), h = level_side(texture->height, index);

		offset += blocks ? ((w + 3) / 4) * ((h + 3) / 4) * bytes : w * h * bytes;
	}
	width = level_side(texture->width, level);
	height = level_side(texture->height, level);
	if (width * height > 4096)
		return 0;
	memory = texture->memory + offset;
	xr_swizzle_masks(width, height, &mask_x, &mask_y);
	for (y = 0; y < height; y++)
	{
		for (x = 0; x < width; x++)
		{
			unsigned char rgb[3];

			if (blocks)
			{
				unsigned char texels[16][4];
				const unsigned char *block = memory + ((y / 4) * ((width + 3) / 4) + x / 4) * bytes;

				decode_color_block(block + (texture->format == XR_FORMAT_DXT1 ? 0 : 8), texture->format == XR_FORMAT_DXT1,
					texels);
				memcpy(rgb, texels[(y % 4) * 4 + x % 4], 3);
			}
			else
			{
				const unsigned char *at = memory + (deposit_bits(x, mask_x) | deposit_bits(y, mask_y)) * bytes;
				const unsigned long word = bytes >= 2 ? at[0] | ((unsigned long)at[1] << 8) : at[0];

				switch (texture->format)
				{
				case XR_FORMAT_A8R8G8B8:
				case XR_FORMAT_X8R8G8B8:
					rgb[0] = at[2];
					rgb[1] = at[1];
					rgb[2] = at[0];
					break;
				case XR_FORMAT_R5G6B5:
					rgb[0] = (unsigned char)expand5(word >> 11);
					rgb[1] = (unsigned char)expand6((word >> 5) & 63);
					rgb[2] = (unsigned char)expand5(word & 31);
					break;
				case XR_FORMAT_A1R5G5B5:
					rgb[0] = (unsigned char)expand5((word >> 10) & 31);
					rgb[1] = (unsigned char)expand5((word >> 5) & 31);
					rgb[2] = (unsigned char)expand5(word & 31);
					break;
				case XR_FORMAT_A4R4G4B4:
					rgb[0] = (unsigned char)(((word >> 8) & 15) * 17);
					rgb[1] = (unsigned char)(((word >> 4) & 15) * 17);
					rgb[2] = (unsigned char)((word & 15) * 17);
					break;
				case XR_FORMAT_A8:
					rgb[0] = rgb[1] = rgb[2] = 255;
					break;
				default: /* L8, AL8, A8L8: the brightness in the low byte */
					rgb[0] = rgb[1] = rgb[2] = at[0];
					break;
				}
			}
			for (channel = 0; channel < 3; channel++)
				sums[channel] += rgb[channel];
			count++;
		}
	}
	if (!count)
		return 0;
	for (channel = 0; channel < 3; channel++)
		mean[channel] = (float)sums[channel] / (255.0f * (float)count);
	return 1;
}

/* ---------- (mpvis: h3_objlight.py) a texel of a map's texture in the console's layout, for the processor

The game reads some textures on the processor: the light an object takes from the level (geometry_sampling.cpp: the
lightmap under it, the colour of the ground for its bounce light) goes through bitmap_2d_xenon_get_real_pixel, whose
reader knows only the Xbox 360's layout (tiled, byte-swapped) and read the converter's textures (wrap_console's kind)
as noise. This reads them as the NV2A does: the texel at (u, v) (0 to 1 across the level, nearest; clamp 0: the
coordinates wrap) of the level asked for (the last when there are fewer), red, green, blue and alpha 0 to 1 as a
shader reads them. 0: not such a texture (the caller reads it its own way). */
int xr_bitmap_console_texel(const void *header, float u, float v, unsigned long level, int clamp, float rgba[4])
{
	struct s_port_d3d_texture_source described;
	struct source source;
	const unsigned char *data, *at;
	unsigned long width, height, levels, index, offset = 0, bytes, mask_x, mask_y, word;
	long x, y;
	unsigned char texel[4];
	int format, blocks, channel;

	if (!header || header == (const void *)-1 || !xr_texture_source_get(header, &described))
		return 0;
	memset(&source, 0, sizeof(source));
	source.desc = described.desc;
	source.base = described.base;
	source.mip = described.mip;
	data = described.base ? described.base : described.mip;
	if (!data || !describe_source(&source, 0) || !console_layout(&source))
		return 0;
	format = direct_format(&source);
	width = source.desc.width;
	height = source.desc.height;
	if (format < 0 || format >= XR_FORMAT_COUNT || !width || !height)
		return 0;
	blocks = xr_format_is_blocks(format);
	bytes = xr_format_bytes(format);
	if (!(width & (width - 1)) && !(height & (height - 1)))
	{
		/* every level, one after another from the base address */
		levels = source.desc.levels ? source.desc.levels : 1;
		if (level >= levels)
			level = levels - 1;
		for (index = 0; index < level; index++)
		{
			const unsigned long w = level_side(width, index), h = level_side(height, index);

			offset += blocks ? ((w + 3) / 4) * ((h + 3) / 4) * bytes : w * h * bytes;
		}
		width = level_side(width, level);
		height = level_side(height, level);
	}
	else if (blocks)
		return 0;
	x = (long)(u * (float)width);
	y = (long)(v * (float)height);
	if (u < 0.0f && (float)x != u * (float)width)
		x--;
	if (v < 0.0f && (float)y != v * (float)height)
		y--;
	if (clamp)
	{
		x = x < 0 ? 0 : x >= (long)width ? (long)width - 1 : x;
		y = y < 0 ? 0 : y >= (long)height ? (long)height - 1 : y;
	}
	else
	{
		x = ((x % (long)width) + (long)width) % (long)width;
		y = ((y % (long)height) + (long)height) % (long)height;
	}
	if (blocks)
	{
		unsigned char texels[16][4];
		const unsigned char *block = data + offset + (((unsigned long)y / 4) * ((width + 3) / 4) + (unsigned long)x / 4) * bytes;

		memset(texels, 0, sizeof(texels));
		if (format == XR_FORMAT_DXT1)
			decode_color_block(block, 1, texels);
		else
		{
			decode_color_block(block + 8, 0, texels);
			if (format == XR_FORMAT_DXT3)
				decode_explicit_block(block, texels, 3);
			else
				decode_alpha_block(block, texels, 3);
		}
		memcpy(texel, texels[((unsigned long)y % 4) * 4 + (unsigned long)x % 4], 4);
	}
	else
	{
		if (!(source.desc.width & (source.desc.width - 1)) && !(source.desc.height & (source.desc.height - 1)))
		{
			xr_swizzle_masks(width, height, &mask_x, &mask_y);
			at = data + offset + (deposit_bits((unsigned long)x, mask_x) | deposit_bits((unsigned long)y, mask_y)) * bytes;
		}
		else
			at = data + (unsigned long)y * ((width * bytes + 63) & ~63UL) + (unsigned long)x * bytes;
		word = bytes >= 2 ? at[0] | ((unsigned long)at[1] << 8) : at[0];
		texel[3] = 255;
		switch (format)
		{
		case XR_FORMAT_A8R8G8B8:
		case XR_FORMAT_X8R8G8B8:
			texel[0] = at[2];
			texel[1] = at[1];
			texel[2] = at[0];
			texel[3] = format == XR_FORMAT_A8R8G8B8 ? at[3] : 255;
			break;
		case XR_FORMAT_R5G6B5:
			texel[0] = (unsigned char)expand5(word >> 11);
			texel[1] = (unsigned char)expand6((word >> 5) & 63);
			texel[2] = (unsigned char)expand5(word & 31);
			break;
		case XR_FORMAT_A1R5G5B5:
			texel[0] = (unsigned char)expand5((word >> 10) & 31);
			texel[1] = (unsigned char)expand5((word >> 5) & 31);
			texel[2] = (unsigned char)expand5(word & 31);
			texel[3] = (word >> 15) ? 255 : 0;
			break;
		case XR_FORMAT_A4R4G4B4:
			texel[0] = (unsigned char)(((word >> 8) & 15) * 17);
			texel[1] = (unsigned char)(((word >> 4) & 15) * 17);
			texel[2] = (unsigned char)((word & 15) * 17);
			texel[3] = (unsigned char)(((word >> 12) & 15) * 17);
			break;
		case XR_FORMAT_A8:
			/* (the colour is the header's constants: 0 or 1) */
			for (channel = 0; channel < 3; channel++)
				texel[channel] = source.channel[channel] == CHANNEL_ZERO ? 0 : 255;
			texel[3] = at[0];
			break;
		case XR_FORMAT_AL8:
			texel[0] = texel[1] = texel[2] = texel[3] = at[0];
			break;
		case XR_FORMAT_A8L8:
			texel[0] = texel[1] = texel[2] = at[0];
			texel[3] = at[1];
			break;
		default: /* L8 */
			texel[0] = texel[1] = texel[2] = at[0];
			break;
		}
	}
	for (channel = 0; channel < 4; channel++)
		rgba[channel] = (float)texel[channel] * (1.0f / 255.0f);
	return 1;
}

/* ---------- what the game tells us */

void xr_game_host_texture(const void *texture_header)
{
	int index, free_index = -1;

	if (!texture_header || texture_header == (const void *)-1)
		return;
	for (index = 0; index < HOST_TEXTURE_COUNT; index++)
	{
		if (bitmaps.host[index] == texture_header)
			return;
		if (!bitmaps.host[index] && free_index < 0)
			free_index = index;
	}
	if (free_index >= 0)
		bitmaps.host[free_index] = texture_header;
	else
		xr_log("more than %d textures filled by the game: %p is not drawn", HOST_TEXTURE_COUNT, texture_header);
}

extern int xr_texture_cache_written; /* xr_texture.c */

void xr_game_host_texture_changed(const void *texture_header)
{
	struct entry *entry = texture_header ? find_entry(texture_header) : NULL;

	if (entry && entry->header == texture_header)
		entry->changed = 1;
	xr_texture_cache_written = 1;
}

void xr_game_host_texture_gone(const void *texture_header)
{
	struct entry *entry = texture_header ? find_entry(texture_header) : NULL;
	int index;

	for (index = 0; index < HOST_TEXTURE_COUNT; index++)
	{
		if (bitmaps.host[index] == texture_header)
			bitmaps.host[index] = NULL;
	}
	if (entry && entry->header == texture_header)
	{
		forget_entry_texture(entry);
		entry->base = entry->mip = NULL;
	}
}

/* The pager's thread: only a note of the range. The renderer's thread
drops what was converted from it at its next frame (xr_bitmap_frame_begin):
the texture cache and the push buffer are that thread's alone. */
unsigned long xbox_map_generation(void); /* nx_pager.c */

void xr_game_memory_streamed(const void *base, unsigned long size)
{
	while (__sync_lock_test_and_set(&bitmaps.streamed_lock, 1))
		__asm__ __volatile__("pause");
	/* (another map's pages lay elsewhere: after a game its span took in the main menu's own memory) */
	if (bitmaps.streamed_map != xbox_map_generation())
	{
		bitmaps.streamed_map = xbox_map_generation();
		bitmaps.streamed_low = bitmaps.streamed_high = 0;
	}
	if (!bitmaps.streamed_high || (unsigned long)base < bitmaps.streamed_low)
		bitmaps.streamed_low = (unsigned long)base;
	if ((unsigned long)base + size > bitmaps.streamed_high)
		bitmaps.streamed_high = (unsigned long)base + size;
	if (bitmaps.streamed_count < STREAMED_RANGE_COUNT)
	{
		bitmaps.streamed[bitmaps.streamed_count].from = (unsigned long)base;
		bitmaps.streamed[bitmaps.streamed_count].to = (unsigned long)base + size;
		bitmaps.streamed_count++;
	}
	else
	{
		bitmaps.streamed_overflow = 1;
	}
	__sync_lock_release(&bitmaps.streamed_lock);
}

void xr_bitmap_frame_begin(void)
{
	static struct
	{
		unsigned long from, to;
	} ranges[STREAMED_RANGE_COUNT];
	int count, overflow, range;
	unsigned long index;

	if (!bitmaps.streamed_count && !bitmaps.streamed_overflow)
		return;
	/* newly paged/byte-swapped resources arrived: flush CPU caches before next draw */
	xr_texture_cache_written = 1;
	while (__sync_lock_test_and_set(&bitmaps.streamed_lock, 1))
		__asm__ __volatile__("pause");
	count = bitmaps.streamed_count;
	overflow = bitmaps.streamed_overflow;
	memcpy(ranges, bitmaps.streamed, sizeof(ranges[0]) * (size_t)count);
	bitmaps.streamed_count = bitmaps.streamed_overflow = 0;
	__sync_lock_release(&bitmaps.streamed_lock);
	for (index = 0; index < ENTRY_COUNT; index++)
	{
		struct entry *entry = &bitmaps.entries[index];
		int stale = overflow;

		if (!entry->header || entry->host || (!entry->texture && !entry->unsupported))
			continue;
		/* (a texture's levels start at its base and mip addresses: a page
		that holds either was rewritten) */
		for (range = 0; range < count && !stale; range++)
		{
			unsigned long base = (unsigned long)entry->base, mip = (unsigned long)entry->mip;

			stale = (base >= ranges[range].from && base < ranges[range].to) ||
				(mip >= ranges[range].from && mip < ranges[range].to);
		}
		if (stale)
			forget_entry_texture(entry);
	}
	/* (h3_terrain.py) a terrain's weights made from a page that was rewritten */
	for (index = 0; index < WEIGHTS_COUNT; index++)
	{
		int stale = overflow;

		if (!weights[index].header)
			continue;
		for (range = 0; range < count && !stale; range++)
		{
			unsigned long base = (unsigned long)weights[index].base, mip = (unsigned long)weights[index].mip;

			stale = (base >= ranges[range].from && base < ranges[range].to) ||
				(mip >= ranges[range].from && mip < ranges[range].to);
		}
		if (stale)
		{
			if (weights[index].texture)
				xr_texture_destroy(weights[index].texture);
			memset(&weights[index], 0, sizeof(weights[index]));
		}
	}
}
