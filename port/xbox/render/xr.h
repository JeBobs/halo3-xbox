/*
XR.H

The original Xbox's renderer (port/xbox/render): our own, in the Direct3D 8
style, on the NV2A through the console layer's push buffer (port/xbox/src,
nx.h). Plain C types only, so the game's units (compiled against the Xbox
360 SDK's headers) and the console layer (compiled against nxdk's) can both
include it.

A frame is xr_frame_begin, draws, xr_frame_end. One thread draws: the one
that begins the frame (the push buffer is not locked).

Colours are 0xAARRGGBB words, as the game's vertices carry them.
*/

#ifndef __HALO3_XBOX_XR_H
#define __HALO3_XBOX_XR_H

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- start, and the frame (xr_core.c) */

/* starts the GPU if nothing has (nx_gpu_start), takes its frame buffers, a
depth buffer and the texture cache, and loads the vertex programs; nonzero
when the renderer can draw. xr_frame_begin calls it at the first frame. */
int xr_start(void);
int xr_started(void);
/* the texture cache's size, before xr_start (2 MB otherwise) */
void xr_set_texture_cache_bytes(unsigned long bytes);
/* the frame buffer's columns and lines */
unsigned long xr_screen_width(void);
unsigned long xr_screen_height(void);

/* the next frame: waits until its buffer has left the screen, binds it with
the depth buffer, and resets the viewport and the scissor to the whole of it.
Nothing is cleared. */
void xr_frame_begin(void);
/* the frame to the display at the next vertical blank; waits for the GPU to
have drawn the frame before this one (the CPU stays at most a frame ahead) */
void xr_frame_end(void);

/* HALO3_XBOX_GPU_TIMES=1: how long the GPU takes over a frame and over its effects, into the log every five seconds. A mark at a
place of the frame: what was drawn since the mark before belongs to it */
enum xr_time
{
	XR_TIME_BEGIN,
	XR_TIME_WORLD,
	XR_TIME_OCCLUSION,
	XR_TIME_SHADOWS,
	XR_TIME_REST,        /* the see-through things */
	XR_TIME_GLOW,
	XR_TIME_END,         /* the first person's weapon and the HUD */
	XR_TIME_COUNT
};
void xr_time_mark(int mark);
int xr_in_frame(void);
/* frames ended so far */
unsigned long xr_frame_count(void);

enum
{
	XR_CLEAR_DEPTH = 0x01,
	XR_CLEAR_STENCIL = 0x02,
	XR_CLEAR_COLOR = 0xF0,
	XR_CLEAR_ALPHA = 0x80
};
/* clears the viewport's rectangle: flags of the above, depth 0 to 1 */
void xr_clear(unsigned long flags, unsigned long color, float depth, unsigned long stencil);
/* a rectangle of the frame buffer in pixels (right and bottom are the first
column and line outside), depth 0 to 1 across it; clipped to the buffer */
void xr_set_viewport(long left, long top, long right, long bottom, float min_depth, float max_depth);
/* pixels outside the rectangle are not drawn (clears are not limited by it) */
void xr_set_scissor(long left, long top, long right, long bottom);
void xr_reset_scissor(void);

/* ---------- textures (xr_texture.c) */

struct xr_texture;

enum xr_texture_format
{
	XR_FORMAT_A8R8G8B8,   /* 32 bits, a little-endian 0xAARRGGBB word */
	XR_FORMAT_X8R8G8B8,   /* the same without alpha (1) */
	XR_FORMAT_R5G6B5,     /* 16 bits */
	XR_FORMAT_A1R5G5B5,
	XR_FORMAT_A4R4G4B4,
	XR_FORMAT_L8,         /* 8 bits: (l, l, l, 1) */
	XR_FORMAT_A8,         /* 8 bits: (1, 1, 1, a) */
	XR_FORMAT_AL8,        /* 8 bits: (v, v, v, v) */
	XR_FORMAT_A8L8,       /* 16 bits: l in the low byte, a in the high */
	XR_FORMAT_DXT1,       /* 4x4 blocks of 8 bytes */
	XR_FORMAT_DXT3,       /* 4x4 blocks of 16 bytes */
	XR_FORMAT_DXT5,
	XR_FORMAT_P8,         /* 8-bit palettized index (NV2A swizzled 0x0B) */
	XR_FORMAT_COUNT
};

/* A texture in the texture cache, its texels undefined until written. A
texture whose sides are powers of two can have a mip chain (levels counts
level 0) and repeats; any other size is a linear texture: one level, no
repeating (the NV2A addresses it in texels; the renderer scales the texture
coordinates), and not block compressed. NULL when the cache has no room even
after evicting what this frame has not used. */
struct xr_texture *xr_texture_create(unsigned long width, unsigned long height, unsigned long levels, int format);
/* one level's texels from rows of pitch bytes, top row first (blocks, for
the block formats: rows of 4-line blocks) */
void xr_texture_write(struct xr_texture *texture, unsigned long level, const void *texels, unsigned long pitch);
void xr_texture_destroy(struct xr_texture *texture);
/* A texture over memory the caller keeps: rows of pitch bytes at this
address, read in place by the GPU at each draw (so the caller's changes show
without a copy). One level, linear. The address is one the console layer can
give a physical address for: contiguous memory or the game's pool. NULL if it
cannot. Destroyed with xr_texture_destroy (the memory stays the caller's). */
/* a whole swizzled or block compressed texture (sides powers of two) with its levels, where it lies */
struct xr_texture *xr_texture_wrap_levels(const void *texels, unsigned long width, unsigned long height, unsigned long levels,
	int format);
struct xr_texture *xr_texture_wrap(const void *texels, unsigned long width, unsigned long height, unsigned long pitch,
	int format);
unsigned long xr_texture_width(const struct xr_texture *texture);
unsigned long xr_texture_height(const struct xr_texture *texture);

/* ---------- screen geometry (xr_2d.c): the menus, the HUD, text */

/* the game's rasterizer_vertex_screen, field for field (20 bytes) */
struct xr_screen_vertex
{
	float x, y;
	float u, v;
	unsigned long color;
};

/* the game's c_rasterizer::e_alpha_blend_mode, value for value */
enum xr_blend
{
	XR_BLEND_OPAQUE,
	XR_BLEND_ADDITIVE,             /* source + destination */
	XR_BLEND_MULTIPLY,             /* source * destination */
	XR_BLEND_ALPHA,                /* source * alpha + destination * (1 - alpha) */
	XR_BLEND_DOUBLE_MULTIPLY,      /* 2 * source * destination */
	XR_BLEND_PREMULTIPLIED_ALPHA,  /* source + destination * (1 - alpha) */
	XR_BLEND_MAXIMUM,              /* max(source, destination) */
	XR_BLEND_MULTIPLY_ADD,         /* (the game gives it the premultiplied factors) */
	XR_BLEND_ADD_SOURCE_TIMES_DESTINATION_ALPHA,
	XR_BLEND_ADD_SOURCE_TIMES_SOURCE_ALPHA,
	XR_BLEND_INVERSE_ALPHA,        /* source * (1 - alpha) + destination * alpha */
	XR_BLEND_MOTION_BLUR_STATIC,   /* (drawn opaque) */
	XR_BLEND_MOTION_BLUR_INHIBIT,
	/* (not the game's: the renderer's own) */
	XR_BLEND_SUBTRACT,             /* destination - source */
	XR_BLEND_MULTIPLY_FADED,       /* source * destination + destination * (1 - alpha): the source times its alpha already */
	XR_BLEND_SCREEN,               /* source * (1 - destination) + destination: about what the display shows of two lights' sum */
	XR_BLEND_COUNT
};

/* the NV2A's primitive codes */
enum xr_primitive
{
	XR_POINTS = 1,
	XR_LINES = 2,
	XR_LINE_STRIP = 4,
	XR_TRIANGLES = 5,
	XR_TRIANGLE_STRIP = 6,
	XR_TRIANGLE_FAN = 7,
	XR_QUADS = 8
};

/* how a pixel's colour comes from the vertex colour and the texture */
enum xr_combine
{
	XR_COMBINE_MODULATE,       /* texture * colour (colour alone without a texture) */
	XR_COMBINE_COLOR,          /* colour, the texture unused */
	XR_COMBINE_ALPHA_TEXTURE,  /* colour, its alpha times the texture's alpha */
	XR_COMBINE_MODULATE_2X,    /* 2 * texture * colour */
	XR_COMBINE_LIGHTMAP,       /* 2 * texture * second texture * colour (alpha: the first texture's times the colour's) */
	XR_COMBINE_TERRAIN,        /* 2 * (4 * texture * third texture) * second texture * colour: a detail map, a colour map, a lightmap */
	/* 2 * texture * colour * the change colours (xr_state_combine_change_colors): the second texture's red and
	green (_2), and its blue and alpha too (_4), each weighing one colour in as (1 - weight + weight * colour) */
	XR_COMBINE_CHANGE_COLOR_2,
	XR_COMBINE_CHANGE_COLOR_4,
	XR_COMBINE_BLACK,          /* black; alpha: the texture's times the colour's (a texture whose colour is 0) */
	/* a meter: the colour where the texture's red is a half or more, else black; alpha the texture's (_INVERTED: one
	minus it) */
	XR_COMBINE_METER,
	XR_COMBINE_METER_INVERTED,
	/* (h3_terrain.py) a terrain's two passes (xr_state_combine_terrain, not xr_state_combine) */
	XR_COMBINE_TERRAIN_LAYERS,
	XR_COMBINE_TERRAIN_DETAIL,
	/* (mpvis: h3_particle_alpha.py) a particle's base map (texture) and alpha map (struct xr_mesh alpha_texture, at
	the texture's coordinates): texture * colour; alpha the alpha map's * the colour's. _ADD: the colour times the
	alpha map's alpha as well, for the blends that take no alpha */
	XR_COMBINE_ALPHA_MAP,
	XR_COMBINE_ALPHA_MAP_ADD,
	/* (build 93) the HUD's chud_simple (Bungie's chud_simple.hlsl): primary * green + secondary * (1 - green) +
	highlight * blue, the three colours the stages' own constants (xr_state_combine_chud_colors); alpha the texture's
	times the colour's, times (1 - fade * blue) */
	XR_COMBINE_CHUD_SIMPLE,
	/* the HUD's chud_meter: one colour and opacity where the texture's blue is at most a level, another where it is
	more (xr_state_combine_chud_meter); alpha the opacity times the texture's */
	XR_COMBINE_CHUD_METER,
	XR_COMBINE_COLOR_ALPHA,    /* (xr_shadows.h) colour, and its blue as the alpha */
	XR_COMBINE_COUNT
};

enum xr_filter
{
	XR_FILTER_POINT,
	XR_FILTER_LINEAR,          /* between texels, and to the nearest mip level */
	XR_FILTER_TRILINEAR        /* and between mip levels */
};

enum xr_address
{
	XR_ADDRESS_WRAP,
	XR_ADDRESS_CLAMP,
	XR_ADDRESS_MIRROR,
	XR_ADDRESS_BORDER          /* black and transparent outside 0 to 1 */
};

enum xr_space
{
	/* x and y from -1 to 1 across the viewport, y up, with the half pixel
	the game's screen code has already taken off for Direct3D 9: what
	rasterizer_draw_dynamic_screen_quad and the text renderer hand over */
	XR_SPACE_CLIP,
	/* x and y in pixels of the frame buffer, y down, 0 the left and top
	edges of the first pixels */
	XR_SPACE_PIXELS
};

struct xr_2d_state
{
	const struct xr_texture *texture;   /* NULL: none */
	int blend;                          /* xr_blend */
	int combine;                        /* xr_combine */
	int filter;                         /* xr_filter */
	int address_u, address_v;           /* xr_address */
	int space;                          /* xr_space */
	float tint[4];                      /* red, green, blue, alpha: multiplies the vertex colours */
	const struct xr_texture *second;    /* a second texture at the same coordinates, for the stages; NULL: none */
	struct xr_glow_setup *stages;       /* pixel stages of its own, in place of combine; NULL: none */
	int cover;                          /* only the alpha is written, and only where something with depth was drawn */
	/* or the texture (linear) read at four places a pixel, each this many of its texels off, one a stage; third and fourth, and
	second, are then the textures of the other stages (as large as the first; NULL: the first). NULL: no */
	const float (*places)[2];
	const struct xr_texture *third, *fourth;
	unsigned long modes;                /* with places: the stages' programs, for a texture looked up by another; 0: plain ones */
};

/* no texture, alpha blended, texture * colour, linear, clamped, clip space,
no tint */
void xr_2d_state_default(struct xr_2d_state *state);
/* draws the vertices as the primitive, without depth; inside a frame */
void xr_2d_draw(const struct xr_2d_state *state, int primitive, const struct xr_screen_vertex *vertices,
	unsigned long vertex_count);
/* a rectangle in pixels with one colour, its texture coordinates from (u0,
v0) at the left top to (u1, v1) at the right bottom; state->space is taken
as pixels */
void xr_2d_rectangle(const struct xr_2d_state *state, float left, float top, float right, float bottom, float u0,
	float v0, float u1, float v1, unsigned long color);

/* ---------- the stand-in font (xr_font.c)

A 5x7 dot matrix font built into the renderer (ASCII 32 to 126), for the
test screen and for diagnostics before the game's own fonts load. It is NOT
the game's text: that comes through the game's font cache (hooks/). */

/* text from the left top corner (x, y) in pixels, each dot scale pixels
(character cells are 6 by 8 dots); newlines start a line. Returns the line
count. */
int xr_font_print(float x, float y, float scale, unsigned long color, const char *text);

/* ---------- the test screen (xr_test.c) */

/* One whole frame without the game: textured, tinted, alpha blended and
additive quads through the 2D path, both kinds of texture, the scissor, and
text in the stand-in font, with something moving so a stopped frame shows.
Starts the renderer at the first call. Call it once a frame. */
void xr_draw_test_screen(void);

#ifdef __cplusplus
}
#endif

#endif
