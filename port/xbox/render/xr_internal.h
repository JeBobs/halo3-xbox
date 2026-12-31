/*
XR_INTERNAL.H

What the renderer's units share: the NV2A's methods, the push buffer's
helpers over the console layer (nx.h), and the core's state setters
(xr_core.c), which send a register only when its value changes.
*/

#ifndef __HALO3_XBOX_XR_INTERNAL_H
#define __HALO3_XBOX_XR_INTERNAL_H

#include "nx.h"
#include "xr.h"
#include "xr_glow.h"

/* (h3_opt3.py) The console layer is built freestanding (-ffreestanding), which keeps the compiler from making its
own copies and fills: every memcpy and memset here was a library call, the 16-byte constants and the meshes'
small structures among them. Through the builtins one of a known small size is a few moves; any other is the call
it was. */
#include <string.h>

/* (build 94) a float's square root by the processor's own instruction. The C library's (a call, the number to the x87
and back) gives the same float for every float: the x87's answer rounded to 53 or 64 bits and then to 24 is the one
rounded to 24 at once (tests: every float). */
static inline float xr_sqrtf(float value)
{
	__asm__("sqrtss %1, %0" : "=x"(value) : "x"(value));
	return value;
}
#define memcpy(destination, source, size) __builtin_memcpy((destination), (source), (size))
#define memset(destination, value, size) __builtin_memset((destination), (value), (size))

/* ---------- the NV2A's methods (nxdk's nv_regs.h names them so; the values
are those the Halo CE console device sent, port/xbox/src/d3d8_nv2a.c) */

#define NV097_NO_OPERATION 0x0100
#define NV097_WAIT_FOR_IDLE 0x0110
#define NV097_SET_CONTEXT_DMA_A 0x0184
#define NV097_SET_CONTEXT_DMA_B 0x0188
#define NV097_SET_CONTEXT_DMA_COLOR 0x0194
#define NV097_SET_CONTEXT_DMA_VERTEX_A 0x019C
#define NV097_SET_CONTEXT_DMA_VERTEX_B 0x01A0
#define NV097_SET_CONTEXT_DMA_ZETA 0x0198
#define NV097_SET_CONTEXT_DMA_SEMAPHORE 0x01A4
#define NV097_SET_CONTEXT_DMA_REPORT 0x01A8
#define NV097_SET_SURFACE_CLIP_HORIZONTAL 0x0200
#define NV097_SET_SURFACE_FORMAT 0x0208
#define NV097_SET_SURFACE_PITCH 0x020C
#define NV097_SET_SURFACE_COLOR_OFFSET 0x0210
#define NV097_SET_SURFACE_ZETA_OFFSET 0x0214
#define NV097_SET_COMBINER_ALPHA_ICW 0x0260
#define NV097_SET_COMBINER_SPECULAR_FOG_CW0 0x0288
#define NV097_SET_CONTROL0 0x0290
#define NV097_SET_FOG_MODE 0x029C
#define NV097_SET_FOG_GEN_MODE 0x02A0
#define NV097_SET_FOG_ENABLE 0x02A4
#define NV097_SET_FOG_COLOR 0x02A8
#define NV097_SET_FOG_PARAMS 0x09C0
#define NV097_SET_TWO_SIDE_LIGHT_EN 0x17C4
#define NV097_SET_SPECULAR_FOG_FACTOR 0x1E20
#define NV097_SET_WINDOW_CLIP_TYPE 0x02B4
#define NV097_SET_WINDOW_CLIP_HORIZONTAL 0x02C0
#define NV097_SET_WINDOW_CLIP_VERTICAL 0x02E0
#define NV097_SET_ALPHA_TEST_ENABLE 0x0300
#define NV097_SET_BLEND_ENABLE 0x0304
#define NV097_SET_CULL_FACE_ENABLE 0x0308
#define NV097_SET_DEPTH_TEST_ENABLE 0x030C
#define NV097_SET_DITHER_ENABLE 0x0310
#define NV097_SET_LIGHTING_ENABLE 0x0314
#define NV097_SET_POINT_PARAMS_ENABLE 0x0318
#define NV097_SET_POINT_SMOOTH_ENABLE 0x031C
#define NV097_SET_LINE_SMOOTH_ENABLE 0x0320
#define NV097_SET_POLY_SMOOTH_ENABLE 0x0324
#define NV097_SET_SKIN_MODE 0x0328
#define NV097_SET_STENCIL_TEST_ENABLE 0x032C
#define NV097_SET_POLY_OFFSET_POINT_ENABLE 0x0330
#define NV097_SET_POLY_OFFSET_LINE_ENABLE 0x0334
#define NV097_SET_POLY_OFFSET_FILL_ENABLE 0x0338
#define NV097_SET_ALPHA_FUNC 0x033C
#define NV097_SET_ALPHA_REF 0x0340
#define NV097_SET_BLEND_FUNC_SFACTOR 0x0344
#define NV097_SET_BLEND_FUNC_DFACTOR 0x0348
#define NV097_SET_BLEND_COLOR 0x034C
#define NV097_SET_BLEND_EQUATION 0x0350
#define NV097_SET_DEPTH_FUNC 0x0354
#define NV097_SET_COLOR_MASK 0x0358
#define NV097_SET_DEPTH_MASK 0x035C
#define NV097_SET_STENCIL_MASK 0x0360
#define NV097_SET_STENCIL_FUNC 0x0364
#define NV097_SET_STENCIL_FUNC_REF 0x0368
#define NV097_SET_STENCIL_FUNC_MASK 0x036C
#define NV097_SET_STENCIL_OP_FAIL 0x0370
#define NV097_SET_STENCIL_OP_ZFAIL 0x0374
#define NV097_SET_STENCIL_OP_ZPASS 0x0378
#define NV097_SET_SHADE_MODEL 0x037C
#define NV097_SET_FRONT_POLYGON_MODE 0x038C
#define NV097_SET_BACK_POLYGON_MODE 0x0390
#define NV097_SET_CLIP_MIN 0x0394
#define NV097_SET_CULL_FACE 0x039C
#define NV097_SET_FRONT_FACE 0x03A0
#define NV097_SET_NORMALIZATION_ENABLE 0x03A4
#define NV097_SET_SPECULAR_ENABLE 0x03B8
#define NV097_SET_COMBINER_FACTOR0 0x0A60
#define NV097_SET_COMBINER_FACTOR1 0x0A80
#define NV097_SET_COMBINER_ALPHA_OCW 0x0AA0
#define NV097_SET_COMBINER_COLOR_ICW 0x0AC0
#define NV097_SET_TRANSFORM_PROGRAM 0x0B00
#define NV097_SET_TRANSFORM_CONSTANT 0x0B80
#define NV097_SET_VERTEX4F 0x1518
#define NV097_INVALIDATE_VERTEX_CACHE_FILE 0x1710
#define NV097_SET_VERTEX_DATA_ARRAY_OFFSET 0x1720
#define NV097_SET_VERTEX_DATA_ARRAY_FORMAT 0x1760
#define NV097_SET_LOGIC_OP_ENABLE 0x17BC
#define NV097_SET_SHADER_CLIP_PLANE_MODE 0x17F8
#define NV097_SET_BEGIN_END 0x17FC
#define NV097_ARRAY_ELEMENT16 0x1800
#define NV097_ARRAY_ELEMENT32 0x1808
#define NV097_DRAW_ARRAYS 0x1810
#define NV097_SET_VERTEX_DATA2F_M 0x1880
#define NV097_SET_VERTEX_DATA4UB 0x1940
#define NV097_SET_VERTEX_DATA4F_M 0x1A00
#define NV097_SET_TEXTURE_OFFSET 0x1B00
#define NV097_SET_TEXTURE_FORMAT 0x1B04
#define NV097_SET_TEXTURE_ADDRESS 0x1B08
#define NV097_SET_TEXTURE_CONTROL0 0x1B0C
#define NV097_SET_TEXTURE_CONTROL1 0x1B10
#define NV097_SET_TEXTURE_FILTER 0x1B14
#define NV097_SET_TEXTURE_IMAGE_RECT 0x1B1C
#define NV097_SET_TEXTURE_PALETTE 0x1B20
#define NV097_SET_TEXTURE_BORDER_COLOR 0x1B24
#define NV097_SET_SEMAPHORE_OFFSET 0x1D6C
#define NV097_BACK_END_WRITE_SEMAPHORE_RELEASE 0x1D70
#define NV097_SET_ZSTENCIL_CLEAR_VALUE 0x1D8C
#define NV097_SET_COLOR_CLEAR_VALUE 0x1D90
#define NV097_CLEAR_SURFACE 0x1D94
#define NV097_SET_CLEAR_RECT_HORIZONTAL 0x1D98
#define NV097_SET_CLEAR_RECT_VERTICAL 0x1D9C
#define NV097_SET_COMBINER_COLOR_OCW 0x1E40
#define NV097_SET_COMBINER_CONTROL 0x1E60
#define NV097_SET_SHADER_STAGE_PROGRAM 0x1E70
#define NV097_SET_SHADER_OTHER_STAGE_INPUT 0x1E78
#define NV097_SET_TRANSFORM_EXECUTION_MODE 0x1E94
#define NV097_SET_TRANSFORM_PROGRAM_CXT_WRITE_EN 0x1E98
#define NV097_SET_TRANSFORM_PROGRAM_LOAD 0x1E9C
#define NV097_SET_TRANSFORM_PROGRAM_START 0x1EA0
#define NV097_SET_TRANSFORM_CONSTANT_LOAD 0x1EA4

/* each texture stage's registers are this far apart */
#define XR_TEXTURE_STAGE_STRIDE 64
#define XR_TEXTURE_STAGES 4

/* the vertex attribute slots a program's v[] registers read */
#define XR_SLOT_POSITION 0
#define XR_SLOT_WEIGHT 1
#define XR_SLOT_NORMAL 2
#define XR_SLOT_DIFFUSE 3
#define XR_SLOT_SPECULAR 4
#define XR_SLOT_TEXCOORD0 9
#define XR_SLOT_TEXCOORD1 10
#define XR_SLOT_TEXCOORD2 11   /* (h3_fpshade) the shaded programs' normal (v[TEX2]) */
#define XR_SLOT_COUNT 16
/* An attribute slot's format, for an array of vertices in memory: the kind
of number in the low four bits, how many of them in the next four, and the
bytes from one vertex to the next above that. The kinds are the retail
runtime's (its D3DVSDT_ codes): floats; 16-bit numbers as they are (signed);
bytes as 0 to 1, in memory order. */
#define XR_SLOT_FLOATS(count, stride) (0x02UL | ((unsigned long)(count) << 4) | ((unsigned long)(stride) << 8))
#define XR_SLOT_SHORTS(count, stride) (0x05UL | ((unsigned long)(count) << 4) | ((unsigned long)(stride) << 8))
#define XR_SLOT_BYTES(count, stride) (0x04UL | ((unsigned long)(count) << 4) | ((unsigned long)(stride) << 8))
/* a colour: four bytes, blue, green, red, alpha in memory order (D3DCOLOR), as 0 to 1 */
#define XR_SLOT_COLOR(stride) (0x00UL | (4UL << 4) | ((unsigned long)(stride) << 8))
/* floats, none of them: nothing is fetched */
#define XR_SLOT_DISABLED 0x02

/* a program's c[n] is the constant table's entry n + 96: the table has 192
entries, and Direct3D numbered them -96 to 95 */
#define XR_CONSTANT_BASE 96
#define XR_CONSTANT_TABLE 192

/* the header word: the count of words that follow, then the method; bit 30
sends every word to the same method */
#define XR_METHOD(count, method) (((unsigned long)(count) << 18) | (unsigned long)(method))
#define XR_METHOD_SAME(count, method) (XR_METHOD(count, method) | 0x40000000UL)

/* ---------- the push buffer (nx_gpu.c's ring): begin reserves room for a
block, end submits it; both are inline checks against the ring's fast path */

static inline unsigned long *xr_push_begin(unsigned long dwords)
{
	return nx_gpu_reserve(dwords);
}

static inline void xr_push_end(unsigned long *end)
{
	nx_gpu_end(end);
}

/* Before a primitive's begin: room for all of it. A chunk of the push buffer that ends within it ends with D3D8's fence,
whose padding (0x1D90) the GPU refuses between a begin and its end: an "invalid operation" interrupt, some 50 a frame on
Snowbound. (A draw past a quarter of the small console's push buffer keeps to the old way.) */
static inline void xr_push_primitive_room(unsigned long dwords)
{
	if (dwords <= 16384)
		(void)xr_push_begin(dwords);
}

static inline unsigned long *xr_push1(unsigned long *p, unsigned long method, unsigned long value)
{
	p[0] = XR_METHOD(1, method);
	p[1] = value;
	return p + 2;
}

static inline unsigned long *xr_push2(unsigned long *p, unsigned long method, unsigned long a, unsigned long b)
{
	p[0] = XR_METHOD(2, method);
	p[1] = a;
	p[2] = b;
	return p + 3;
}

/* (the builtin: the build's -ffreestanding would make memcpy a call) */
static inline unsigned long xr_float_bits(float value)
{
	unsigned long bits;

	__builtin_memcpy(&bits, &value, sizeof(bits));
	return bits;
}

static inline unsigned long *xr_push4f(unsigned long *p, unsigned long method, float a, float b, float c, float d)
{
	p[0] = XR_METHOD(4, method);
	p[1] = xr_float_bits(a);
	p[2] = xr_float_bits(b);
	p[3] = xr_float_bits(c);
	p[4] = xr_float_bits(d);
	return p + 5;
}

/* a 0xAARRGGBB colour as the hardware's vertex colour word (red in the low
byte) */
static inline unsigned long xr_swap_red_blue(unsigned long color)
{
	return (color & 0xff00ff00UL) | ((color & 0x00ff0000UL) >> 16) | ((color & 0x000000ffUL) << 16);
}

/* a line to the console layer's log (not the screen: the frames are on it) */
void xr_log(const char *format, ...);

/* ---------- the core's state (xr_core.c) */

/* the vertex programs, loaded once into the NV2A's program memory */
enum xr_program
{
	XR_PROGRAM_MESH,           /* world and rigid meshes: with or without a lightmap, a colour a vertex; with the fog */
	/* (after the mesh program: the largest effect's, 91 instructions at the end, reaches into this one and not that) */
	XR_PROGRAM_2D,
	XR_PROGRAM_MESH_SKINNED,
	XR_PROGRAM_MESH_TERRAIN,   /* (h3_terrain.py) a terrain's second pass: four textures at the vertex's own coordinate */
	XR_PROGRAM_COUNT
};

/* the 2D program's constants (programs/xr_2d.vp) */
enum
{
	XR_2D_CONSTANT_POSITION_SCALE,
	XR_2D_CONSTANT_POSITION_OFFSET,
	XR_2D_CONSTANT_TINT,
	XR_2D_CONSTANT_TEXCOORD0_SCALE,
	XR_2D_CONSTANT_TEXCOORD1_SCALE,
	XR_2D_CONSTANT_COUNT,
	XR_2D_CONSTANT_TAPS = XR_2D_CONSTANT_COUNT,                /* four: programs/xr_2d_taps.vp */
	XR_2D_CONSTANT_TAPS_COUNT = XR_2D_CONSTANT_TAPS + 4
};

/* The mesh programs' constants (programs/xr_mesh.vp, xr_mesh_skinned.vp), at
the top of the table: the entries below them, from the table's entry 0, are
the skinned program's nodes, three rows a node. */
enum
{
	XR_MESH_CONSTANT_FIRST = 76,
	XR_MESH_CONSTANT_VIEW_PROJECTION = XR_MESH_CONSTANT_FIRST, /* four rows */
	XR_MESH_CONSTANT_SCREEN_SCALE = 80,
	XR_MESH_CONSTANT_SCREEN_OFFSET,
	XR_MESH_CONSTANT_POSITION_UNSIGN,
	XR_MESH_CONSTANT_POSITION_SCALE,
	XR_MESH_CONSTANT_POSITION_OFFSET,
	XR_MESH_CONSTANT_TEXCOORD_UNSIGN,
	XR_MESH_CONSTANT_TEXCOORD_SCALE,
	XR_MESH_CONSTANT_TEXCOORD_OFFSET,
	XR_MESH_CONSTANT_COLOR,
	XR_MESH_CONSTANT_NODE,                                     /* three rows: 89 to 91 (the shaded program) */
	XR_MESH_CONSTANT_SUN = XR_MESH_CONSTANT_NODE,              /* xr_mesh.vp's: the fog's */
	XR_MESH_CONSTANT_COLOR_HALF = 90,                          /* xr_mesh.vp's: two, and its c[92] */
	XR_MESH_CONSTANT_SKINNING = 92,
	XR_MESH_CONSTANT_LIGHT = 93,                               /* xr_mesh.vp's lightmap coordinates */
	/* xr_mesh.vp's and xr_mesh_skinned.vp's second texture: its coordinates' scale and offset */
	XR_MESH_CONSTANT_TEXCOORD1_SCALE = 94,
	XR_MESH_CONSTANT_TEXCOORD1_OFFSET = 95,
	XR_MESH_CONSTANT_END
};
/* the nodes' entries end where the mesh constants begin */
#define XR_MESH_NODE_TABLE_END (XR_CONSTANT_BASE + XR_MESH_CONSTANT_FIRST)
#define XR_MESH_NODE_MAXIMUM (XR_MESH_NODE_TABLE_END / 3)
/* (h3_fpshade) the shaded programs' constants (xr_mesh_shaded.vp, xr_mesh_skinned_shaded.vp; xr_game.c, "shading")
just below the mesh constants, in the nodes' entries: a skinned mesh is shaded only when its nodes end below them */
#define XR_MESH_CONSTANT_SHADE 65
#define XR_MESH_SHADE_CONSTANTS 11
#define XR_MESH_SHADE_NODE_MAXIMUM ((XR_CONSTANT_BASE + XR_MESH_CONSTANT_SHADE) / 3)
/* (build 84) the fog's constants (programs/xr_mesh.vp, xr_mesh_terrain.vp; xr_game.c, "the atmosphere"), just below
the shaded programs': a skinned mesh's nodes past 51 go over them, and the next draw that needs them sends them again
(xr_state_table_constants forgets them) */
#define XR_MESH_CONSTANT_FOG 59
#define XR_MESH_FOG_CONSTANTS 6
/* (build 85) xr_mesh.vp's third texture coordinate: the vertex's own times c[65] plus c[66] (a material's detail map;
one and zero otherwise, the coordinate as it is for a terrain's colour map). The shaded programs' entries, which the
mesh program does not read otherwise: each draw sends what it needs (xr_state_constants keeps them a register each). */
#define XR_MESH_CONSTANT_DETAIL_SCALE 65
#define XR_MESH_CONSTANT_DETAIL_OFFSET 66
/* (build 87) the fourth texture's coordinate (xr_mesh.vp): a second detail map's transform; ones and zeros for the
coordinate as it is (a terrain's layer weights) */
#define XR_MESH_CONSTANT_DETAIL2_SCALE 67
#define XR_MESH_CONSTANT_DETAIL2_OFFSET 68
/* (xr_mesh_glow.vp) 2, -1, 1 and the smallest cosine; the glow's colours; three textures' scales and offsets; the eye */
#define XR_MESH_CONSTANT_GLOW 66
#define XR_MESH_GLOW_CONSTANTS 10

/* (build 84) how the final combiner ends a draw: as it is, or faded by the fog (its alpha the transmittance) toward
the fog's colour, or toward what leaves the frame as it was for the draw's blend: black for the blends that add, white
for the one that multiplies, grey for the one that multiplies twice. The fog of the VERTEX modes comes from the
program (o[FOGC], o[COL1]: xr_mesh.vp), that of the CONSTANT modes from xr_state_fog's colour (a draw's one value:
the skinned and the shaded programs have no fog of their own). */
enum xr_fog
{
	XR_FOG_NONE,
	XR_FOG_VERTEX,
	XR_FOG_VERTEX_BLACK,
	XR_FOG_VERTEX_WHITE,
	XR_FOG_VERTEX_GREY,
	XR_FOG_CONSTANT,
	XR_FOG_CONSTANT_BLACK,
	XR_FOG_CONSTANT_WHITE,
	XR_FOG_CONSTANT_GREY,
	XR_FOG_COUNT
};
/* the mode, and (the CONSTANT modes) the fog as 0xAARRGGBB: alpha the transmittance, the colour the fog's */
void xr_state_fog(int mode, unsigned long constant);

enum xr_depth_mode
{
	XR_DEPTH_OFF,          /* no test, no write */
	XR_DEPTH_READ_WRITE,
	XR_DEPTH_READ
};

enum xr_cull
{
	XR_CULL_NONE,
	XR_CULL_CLOCKWISE,         /* triangles drawn clockwise on the screen are dropped */
	XR_CULL_COUNTERCLOCKWISE
};

/* the frame buffer and the viewport, for the units that build constants */
struct xr_viewport
{
	long left, top, right, bottom;
	float min_depth, max_depth;
};
const struct xr_viewport *xr_viewport(void);
/* the depth buffer's largest value, as a float */
float xr_depth_scale(void);
/* the depth buffer holds its largest value at the near plane and 0 at the far one */
int xr_depth_reversed(void);
/* the scissor has nothing inside: draws are skipped */
int xr_scissor_empty(void);
/* another linear 32-bit texture, or the frame as drawn so far (from: NULL), part[] of it (left, top, right, bottom, in pixels),
into the whole of a linear 32-bit texture of the cache */
void xr_copy_picture(struct xr_texture *to, const struct xr_texture *from, const long part[4]);
/* the whole of from over the whole of to, with the state's blend, stages and taps, times color; from NULL: the back buffer, of
which only the part (left, top, right, bottom), at its place, and black round it */
void xr_picture_pass(struct xr_texture *to, const struct xr_texture *from, const long part[4], const struct xr_2d_state *with,
	unsigned long color);
/* the evictable pictures of a pass that wants them all, made where they are not there; 0: no room */
int xr_pictures_ready(struct xr_texture **pictures, const unsigned short (*sizes)[2], int count);
/* or by hand: the 2D draws between the two go to the picture, in its own pixels */
void xr_picture_begin(const struct xr_texture *to);
void xr_picture_end(struct xr_texture *to);
/* the depth buffer as a texture, its word's bytes from the top as alpha, red, green, blue (order 0) or red, green, blue, alpha (1) */
const struct xr_texture *xr_depth_buffer_texture(int order);
/* the back buffer as a texture, while nothing of it is drawn and read at once but the same pixel */
const struct xr_texture *xr_back_buffer_texture(void);
/* the part made greyer where it is (saturation 1 as it is, 0 grey), and its luminance to the power contrast */
void xr_grade_picture(const long part[4], float saturation, float contrast);

/* The physical address of [memory, memory + bytes) when it is one run of
physical memory the GPU can read (below the 64 MB the retail kernel gives
it), else 0: the game's pool is such a run by construction; anything else is
checked page by page. */
unsigned long xr_physical_run(const void *memory, unsigned long bytes);
void xr_write_back_caches(void);
unsigned long xr_copies_physical(const void *memory, unsigned long bytes);   /* xr_copies.c */

void xr_state_program(int program);
/* count four-float constants from the program's c[first] */
void xr_state_constants(unsigned long first, const float *values, unsigned long count);
/* count four-float constants from the table's entry first (0 to 191, not a
program's c[] number): for the entries below c[0], which only a program's
relative addressing reaches (the skinned meshes' nodes). Always sent. */
void xr_state_table_constants(unsigned long first, const float *values, unsigned long count);
/* how many times xr_state_constants has written below the mesh constants,
into the nodes' entries: a unit that keeps nodes there sends them again when
this has moved */
unsigned long xr_state_node_table_writes(void);
void xr_state_blend(int blend);
void xr_state_depth(int mode);
/* the stencil, for the optional shadows (xr_shadows.h): the opaque draws' marks, 0x80 a pixel of the first person's own parts and 0
one of the world; a volume's far sides counted up and near sides down in the low seven bits where they lie behind a pixel of the
world (no colour written); and drawing only where the count is not nothing, or that and the count is nothing then */
enum xr_stencil
{
	XR_STENCIL_OFF,
	XR_STENCIL_MARK_WORLD,
	XR_STENCIL_MARK_OWN,
	XR_STENCIL_COUNT_UP,
	XR_STENCIL_COUNT_DOWN,
	XR_STENCIL_WHERE_COUNTED,
	XR_STENCIL_WHERE_COUNTED_ONCE,
	XR_STENCIL_WHERE_NOT_COUNTED,
	XR_STENCIL_WHERE_COUNTED_ONCE_ALPHA,   /* (these two write the frame's alpha alone; the last one everywhere) */
	XR_STENCIL_ALPHA
};
void xr_state_stencil(int mode);
void xr_state_cull(int cull);
/* pixels whose alpha is below reference (0 to 255) are not drawn; -1: off */
void xr_state_alpha_test(long reference);
void xr_state_combine(int combine, int textured);
/* the stage constants XR_COMBINE_CHANGE_COLOR_2 and _4 multiply by: two or four colours */
void xr_state_combine_change_colors(int count, const float colors[4][3]);
/* combine (XR_COMBINE_MODULATE_2X, or a change colours' with its colours) with a shaded object's specular: the cube map
in the fourth stage times reflection (0xAARRGGBB: face on, along the surface, one for both) and the vertices' second colour, both doubled (masked: times the
first texture's alpha); detail: the second stage's texture multiplies the first twice over (not with change colours) */
void xr_state_combine_specular(int combine, int detail, int masked, const unsigned long reflection[3], int count,
	const float colors[4][3]);
/* (build 93) XR_COMBINE_CHUD_SIMPLE's colours: primary, secondary, highlight (red, green, blue, 0 to 1), and its fade */
void xr_state_combine_chud_colors(const float colors[3][3], float fade);
/* XR_COMBINE_CHUD_METER's level (0 to 255), and its two colours: red, green, blue, alpha, 0 to 1 */
void xr_state_combine_chud_meter(long level, const float filled[4], const float empty[4]);
/* binds the texture to the stage (NULL: none) with its filter and addressing */
void xr_state_texture(unsigned long stage, const struct xr_texture *texture, int filter, int address_u, int address_v);
/* binds a 256-entry (entries_256!=0) or 128/64/32-entry palette for XR_FORMAT_P8 textures */
void xr_state_texture_palette(unsigned long stage, unsigned long physical);
/* returns nonzero if the texture/staging cache uses write-combined memory */
int xr_texture_cache_is_wc(void);
/* the vertex attribute arrays off, for vertices sent in the push buffer */
void xr_state_immediate_vertices(void);
/* The vertex attribute arrays a mesh draw reads: each slot's format
(XR_SLOT_FLOATS and the like; XR_SLOT_DISABLED for none) and the physical
address of its first element. */
void xr_state_vertex_arrays(const unsigned long formats[XR_SLOT_COUNT], const unsigned long offsets[XR_SLOT_COUNT]);
/* the GPU forgets the vertices it has fetched: the memory behind an array's
addresses may hold other vertices than when it last read them */
void xr_state_forget_fetched_vertices(void);

/* ---------- fences (xr_core.c): the GPU runs behind the CPU; it writes a
counting time to memory as it passes each fence in the push buffer */

/* the fence that will follow the draws pushed so far (0 without fences) */
unsigned long xr_fence_after_draws(void);
int xr_fence_passed(unsigned long fence);
/* pushes the fence if it has not been, and waits for the GPU to pass it */
void xr_fence_wait(unsigned long fence);

/* ---------- textures (xr_texture.c) */

struct xr_texture
{
	unsigned long physical;       /* of level 0: the stage's offset register */
	unsigned long format_word;    /* the stage's format register */
	unsigned short width, height;
	unsigned char format;         /* xr_texture_format */
	unsigned char levels;
	unsigned char linear;         /* addressed in texels, one level, with a pitch */
	unsigned char wrapped;        /* over the caller's memory (xr_texture_wrap) */
	unsigned char black;          /* its colour is the constant 0 on the Xbox 360 (an alpha-only bitmap) */
	unsigned long pitch;          /* linear textures: bytes a row */
	unsigned long bytes;          /* in the cache (0 for a wrapped texture) */
	unsigned char *memory;        /* level 0, as the CPU addresses it */
	unsigned long fence;          /* after its last draw: its memory is the GPU's until then */
	unsigned long used_frame;     /* the frame of its last draw */
	/* the cache's (xr_texture.c): its neighbours in address order, and the
	owner's pointer an eviction clears (NULL: never evicted) */
	struct xr_texture *lower, *higher;
	struct xr_texture **owner;
	int in_use;
};

int xr_texture_cache_start(unsigned long bytes);
/* a draw is about to read the texture: its use counts for this frame, and
its memory stays until the fence after the draw */
void xr_texture_touch(struct xr_texture *texture);
/* the room for a level's cube maps (xr_cubes.c), and the format word of one of them: DXT1, its faces of `levels` levels
each one after another */
int xr_texture_cache_cube_space(unsigned char **memory, unsigned long *physical, unsigned long *bytes);
unsigned long xr_texture_cube_word(unsigned long side, unsigned long levels);
unsigned long xr_texture_linear_word(int format);
/* the level's cube map of a cluster (structure_bsp_tag.h, cubemap_bitmap_index) of a BSP; NULL: none (xr_cubes.c). The
same texture each time, at another address: bind it before asking for another */
const struct xr_texture *xr_cube_find(long bsp, long index);
/* A texture the cache may evict when it needs the room and no frame in
flight uses it: *owner (the caller's own pointer to it) is cleared then, and
the caller makes it again at its next use. xr_texture_create's textures are
never evicted. */
struct xr_texture *xr_texture_create_evictable(unsigned long width, unsigned long height, unsigned long levels,
	int format, struct xr_texture **owner);
/* (h3_texcopy.py) what xr_texture_wrap_levels and xr_texture_wrap would draw where it lies, copied into the cache
instead (evictable: *owner): for memory that is not one run of physical memory the GPU reaches. The levels come
from the first one no larger than side texels a side (0: all of them). */
struct xr_texture *xr_texture_copy_levels(const void *texels, unsigned long width, unsigned long height,
	unsigned long levels, int format, unsigned long side, struct xr_texture **owner);
struct xr_texture *xr_texture_copy_rows(const void *texels, unsigned long width, unsigned long height,
	unsigned long pitch, int format, struct xr_texture **owner);
/* where a level's texels are, as the CPU addresses them, and the level's
size in bytes: for the units that write texels in place (xr_bitmap.c) */
unsigned char *xr_texture_level(const struct xr_texture *texture, unsigned long level, unsigned long *bytes);
/* A swizzled level's addressing: the texel (x, y) is at the index whose bits
under mask_x are x's and under mask_y are y's. Walking a row, the next x's
index bits are (bits - mask_x) & mask_x; the same down a column with mask_y. */
void xr_swizzle_masks(unsigned long width, unsigned long height, unsigned long *mask_x, unsigned long *mask_y);
/* whether the format is one of 4x4 blocks, and its bytes a texel or block */
int xr_format_is_blocks(int format);
unsigned long xr_format_bytes(int format);
/* one row of a level's texels (not for the block formats) */
void xr_texture_write_row(struct xr_texture *texture, unsigned long level, unsigned long y, const void *texels);

/* ---------- the game's bitmaps (xr_bitmap.c) */

/* The NV2A texture for one of the game's texture headers (an Xbox 360
D3DBaseTexture, as the game's texture references point at), read where it
lies; NULL when it has no data yet or is of a kind the renderer does not
draw (a map's texture the converter missed: an error in the log). */
struct xr_texture *xr_bitmap_texture(const void *header);
/* the words the converter put behind a one-level DXT5 picture (a byte a texel), or NULL */
const unsigned long *xr_bitmap_after(const void *header);
/* why a header has no texture: 0 it has one, 1 the header describes none, 2 its data is not in memory, 3 a format or
kind this renderer does not read, 4 anything else (the cache without room); *format is its Xbox 360 format */
int xr_bitmap_texture_missing(const void *header, unsigned long *format);
/* (h3_terrain.py) A terrain's blend map as the renderer draws its layers: a texture (A8R8G8B8, all its levels,
sides that are powers of two, at most 64) whose red, green and blue are the shares of the layers slots[0] to [2]
(0 to 3: the map's red to alpha; -1 none) in the sum of the layers that are on (bit n of layers: the map's channel n),
and whose alpha is one less the shares of the slots that keep has no bit for (bit n: slot n); wrap: the map repeats
(else its edges are clamped). shares: what each slot takes of the whole map, 0 to 1. NULL: no texture now (no room,
the map's page not in, or a map it does not read). */
struct xr_texture *xr_bitmap_terrain_weights(const void *header, unsigned long layers, const int slots[3],
	unsigned long keep, int wrap, float shares[3]);
/* (h3_terrain.py) a texture's mean colour, red, green, blue, 0 to 1, from its last level of four texels a side or
more; 0 for a layout it does not read */
int xr_texture_mean_color(const struct xr_texture *texture, float mean[3]);
/* once a frame, before the draws: applies what the game's pager reported */
void xr_bitmap_frame_begin(void);
void xr_texture_cache_usage(unsigned long *bytes, unsigned long *count, unsigned long *evictions);
unsigned long xr_texture_cache_bytes(void);
/* how much of it holds textures that stay for good or were drawn with in this frame or the last */
unsigned long xr_texture_cache_busy(void);
/* xr_game.c: the second camera's picture, if this is the game's texture of it; else NULL */
struct xr_texture *xr_game_camera_picture(const void *texture_header);

/* ---------- meshes (xr_mesh.c) */

enum xr_mesh_kind
{
	XR_MESH_WORLD,     /* positions and texture coordinates as floats, in world space */
	XR_MESH_RIGID,     /* both as unsigned 16-bit numbers; one node */
	XR_MESH_SKINNED,   /* as rigid, with four node numbers and four weights a vertex */
	XR_MESH_KIND_COUNT
};

/* active camouflage: a copy of the picture (its left top corner on the screen, and its texels a pixel, across and down),
and how far the camouflage is in, 0 to 1 */
struct xr_camo
{
	const struct xr_texture *picture;
	float corner[2], scale[2], amount;
};

/* One draw of a mesh's triangles, with one texture. The vertices are read by
the GPU where they are: they must be in memory it can address (xr_mesh_draw
leaves the draw out otherwise). */
struct xr_mesh
{
	int kind;
	const void *vertices;               /* the first vertex of the buffer the indices count from */
	unsigned long vertex_stride;        /* bytes from one vertex to the next */
	unsigned long vertex_count;
	/* where a vertex has its position, its texture coordinates, and (skinned)
	its node numbers and weights: byte offsets */
	unsigned long position_offset, texcoord_offset, node_offset, weight_offset;
	const unsigned short *indices;
	unsigned long index_count;
	int primitive;                      /* XR_TRIANGLES, or XR_TRIANGLE_STRIP: an index of 0xFFFF starts a new strip */
	/* world to clip space: clip x is the first four floats times (x, y, z,
	1), and so on down to w. Clip depth runs 0 at the near plane to 1 at the
	far one, or 1 to 0 when reversed_depth is set. */
	const float *view_projection;
	int reversed_depth;
	/* a rigid or skinned vertex's numbers, as 0 to 1, to model space and to
	texture coordinates: number * scale + offset (ignored for world meshes) */
	float position_scale[3], position_shift[3];
	float texcoord_scale[2], texcoord_shift[2];
	/* then the material's own transform of the texture coordinates */
	float texture_scale[2], texture_shift[2];
	/* model to world space: three rows of four floats a node (world x is the
	first row times (x, y, z, 1)). A rigid mesh has one; NULL is no transform.
	nodes_serial changes whenever the nodes' numbers may have. */
	const float *nodes;
	unsigned long node_count;
	unsigned long node_first;           /* the vertices' number for the first of them */
	unsigned long nodes_serial;
	const struct xr_texture *texture;   /* NULL: the colour alone */
	int filter, address_u, address_v;
	float color[4];                     /* red, green, blue, alpha: multiplies the texture */
	int combine;                        /* XR_COMBINE_MODULATE, or _MODULATE_2X for colours that brighten */
	/* a second texture over the first (a lightmap; XR_COMBINE_LIGHTMAP), with its own coordinates from another
	vertex buffer: two unsigned 16-bit numbers a vertex, 0 to 65535 across the texture. NULL: none. Not for
	skinned meshes. A draw whose second buffer the GPU cannot read is made without it (twice the texture times
	the colour). */
	const struct xr_texture *light_texture;
	const void *light_coordinates;
	unsigned long light_coordinate_stride;
	/* with a lightmap: a third texture (a terrain's colour map), at the vertex's own texture coordinate without
	the material's transform, which the first texture (then a repeating detail map) multiplies four times over
	(XR_COMBINE_TERRAIN). NULL: none. */
	const struct xr_texture *tint_texture;
	/* (mpvis: h3_tintgain.py) how many times brighter the converter stored that colour map (1, 2 or 4; 0 counts as
	1): the first product is then 4 / that times T0 * T2 (xr_state_terrain_gain) */
	int tint_gain;
	int bright;                         /* the colour is half of what it says (xr_state_bright): a level's surface, lit past one */
	/* (h3_terrain.py) with that colour map, the material's layers (xr_game.c, "a terrain's layers"). terrain_weights
	(NULL: none, the one map of XR_COMBINE_TERRAIN): the renderer's texture of the blend map's weights
	(xr_bitmap_terrain_weights), in the fourth stage at the vertex's own coordinate (terrain_weights_scale must be
	1, 1 for it): up to three layers' shares in red, green and blue, and in alpha the first texture's weight (the
	rest of one, and the shares of the layers that keep its grain too). The first pass draws the first texture by
	that weight and its mean colour (terrain_grain_mean, 0 to 1) for the others; a second pass, when
	terrain_layer_count is 1 to 3, multiplies the frame by (1 - the three shares) plus each share times
	terrain_layer_texture[n] (at the vertex's coordinate times its scale) times 8 * terrain_layer_factor[n] (0.125 /
	that map's mean colour), halved into the combiners and doubled by the blend. */
	const struct xr_texture *terrain_weights;
	int terrain_weights_address[2];
	float terrain_weights_scale[2];
	float terrain_grain_mean[3];
	int terrain_layer_count;
	const struct xr_texture *terrain_layer_texture[3];
	float terrain_layer_scale[3][2];
	int terrain_layer_filter[3], terrain_layer_address[3][2];
	float terrain_layer_factor[3][3];
	/* or a colour a vertex that multiplies the constant one (an instance's baked light): four bytes (blue, green,
	red, alpha) at vertex_colors, every vertex_color_stride bytes, in another vertex buffer. NULL: none. Not with
	a second texture, not for skinned meshes. vertex_color_half: 1 or 2, a colour of 16 bits in the upper or the lower
	half of the four bytes (h3x_lightmap.py half_colour); 0 all four. */
	const void *vertex_colors;
	unsigned long vertex_color_stride;
	int vertex_color_half;
	/* or the material's change colours: their weights in a second texture (the change colour map) at the first
	texture's coordinates, and the colours, red, green, blue, 0 to 1 (XR_COMBINE_CHANGE_COLOR_2 and _4). NULL:
	none. Not with a lightmap or a colour a vertex. */
	const struct xr_texture *change_texture;
	int change_count;                   /* 2 or 4 */
	float change_colors[4][3];
	float change_scale[2], change_shift[2];   /* its own transform of the texture coordinates */
	/* (mpvis: h3_particle_alpha.py) or an alpha map at the first texture's coordinates (XR_COMBINE_ALPHA_MAP and
	_ADD): only with a colour a vertex, no lightmap, and both textures addressed alike (else the first alone) */
	const struct xr_texture *alpha_texture;
	/* or at its own: two signed 16-bit numbers a vertex, whole textures (NULL: the first texture's) */
	const short *alpha_coordinates;
	/* the first texture is a P8 one: the physical address of its 256 colours */
	unsigned long palette;
	int blend;
	long alpha_test;                    /* the reference, 0 to 255; -1 off */
	int depth;                          /* xr_depth_mode */
	int cull;                           /* xr_cull */
	/* (xr_shadows.h) a first-person part; and one that throws a shadow, with the way to its light and that light's share */
	int own, caster;
	float caster_light[3], caster_share;
	/* a part of the level: the view's dynamic lights are laid over it (xr_lights.h), its own colour times this; not with
	light_takes 0 */
	int light_takes;
	float light_tint[3];
	int lamp;                           /* not 0: drawn already; this light (from 1) over it alone (xr_shadows.h) */
	/* (h3_fpshade) a rigid or skinned mesh shaded by the way its surfaces face (xr_game.c, "shading"): the shaded
	programs' constants. The normals are the vertices' own (tools/h3x_normals.py). Not with a lightmap or a colour a
	vertex; a draw that cannot have them is drawn unshaded. */
	int shade;
	float shade_constants[XR_MESH_SHADE_CONSTANTS][4];
	/* a shaded mesh's specular (xr_game.c, "the specular"), added to its surface at twice these: the level's cube map
	where the surface mirrors it (NULL: none) times reflection (seen face on, along the surface, and one for both: the
	second by one minus the cosine to the power slant), and the light from light_direction (a unit vector) at the
	highlight's power times highlight; both times the texture's alpha with specular_mask */
	int specular, specular_mask;
	const struct xr_texture *cube;
	float reflection[3][3], slant, highlight[3], highlight_power;
	float light_direction[3];
	/* (build 84) the view's atmosphere's fog over the draw (xr_fog.c): 0 none (a first-person mesh, the interface) */
	int fog;
	/* (build 85) a material's detail map: in the third stage at the vertex's own coordinate through its own
	transform (xr_mesh.vp, c[65] and c[66]), multiplying the first texture twice over (NULL: none); and its sheen,
	0 to 1 a channel, added to that product before the colour and the light (times the first texture's alpha with
	sheen_mask): the mesh program's draws with a lightmap, a colour a vertex or the colour alone (xr_mesh.c,
	sheen_combine). Not with a terrain's colour map, the change colours or an alpha map. */
	const struct xr_texture *detail_texture;
	float detail_scale[2], detail_shift[2];
	int detail_address[2];
	float sheen[3];
	int sheen_mask;
	/* (build 87) a second detail map (two_detail), with the first only: in the fourth stage at the vertex's own
	coordinate through its own transform (xr_mesh.vp, c[67] and c[68]), multiplying twice over again */
	const struct xr_texture *detail2_texture;
	float detail2_scale[2], detail2_shift[2];
	int detail2_address[2];
	/* nothing but a glow (xr_glow.h, xr_glow.c): its maps' textures, all there, each at the vertex's own coordinate through
	its own transform, times glow_scale; no other texture, light or colour of the above. NULL: not one */
	const struct xr_glow *glow;
	const struct xr_texture *glow_maps[XR_GLOW_MAPS];
	int glow_address[XR_GLOW_MAPS][2], glow_filter[XR_GLOW_MAPS];
	float glow_scale;
	/* (rigid and skinned) nothing but the picture behind it, shifted by the way its surface faces; no texture, light or
	colour of the above. NULL: not one */
	const struct xr_camo *camo;
};

/* (xr_glow.c) a glow's pixel stages, as xr_state_combiners has them, and each one's two constant colours; and what the
vertex's colour is made of: the glow at the surface's edge, what it gains where the surface faces the eye (times the
cosine, at least least, to the power). faces: the vertices have normals */
struct xr_glow_setup
{
	unsigned long count, stages[8][4], factors[2][8], final0, final1;
	float edge[3], difference[3], power, least;
};
void xr_glow_setup(const struct xr_glow *glow, float scale, int faces, struct xr_glow_setup *setup);
#define XR_GLOW_COMBINERS 0x6100UL
void xr_state_combiners_glow(struct xr_glow_setup *setup);
void xr_emblem_setup(const float colors[3][3], long flags, struct xr_glow_setup *setup);

/* (build 84) the view's atmosphere (xr_fog.c): whether the view has fog; the programs' constants (XR_MESH_FOG_CONSTANTS
of four floats, at c[XR_MESH_CONSTANT_FOG]); the fog at a point of the world as 0xAARRGGBB (alpha the transmittance,
the colour the fog's, for the display); a sky direction's colour behind the air (background 0xAARRGGBB) as it shows
through the whole thickness of it */
int xr_fog_active(void);
const float *xr_fog_constants(const float *view_projection, const float *screen_scale);
unsigned long xr_fog_at(const float *point);
unsigned long xr_fog_sky(const float *direction, unsigned long background);
unsigned long xr_fog_sky_surface(const float *direction, const float *light);
/* the views the atmosphere was given so far (a new view: a new number) */
unsigned long xr_fog_view(void);

/* returns 0 when the draw was left out (its vertices are not where the GPU
can read them, it has more nodes than the table holds, nothing to draw) */
int xr_mesh_draw(const struct xr_mesh *mesh);
/* (build 86) another copy of the mesh the last xr_mesh_draw drew, nothing drawn in between: its node, colour and alpha
reference, and count vertices of the arrays from first (xr_mesh.c) */
int xr_mesh_draw_again(const struct xr_mesh *mesh, unsigned long first, unsigned long count);
/* the draws made, their indices, and the draws left out for their vertices'
memory or their nodes, since this was last called */
void xr_mesh_statistics(unsigned long *draws, unsigned long *indices, unsigned long *refused);
/* (h3_terrain.py) the terrain parts drawn with their layers' weights, the second passes over them and their indices,
since this was last called */
void xr_mesh_terrain_statistics(unsigned long *draws, unsigned long *passes, unsigned long *indices);
/* a view's dynamic lights (xr_game.h, xr_game_light) */
#define XR_LIGHTS 4
struct xr_light
{
	float position[3], reach;           /* the display shows 1 / e of it at the reach, nothing at twice that */
	float color[3];                     /* twice this is what the display shows of it on white */
	int cone;                           /* else it shines all round */
	float ahead[3], side[2][3], narrow; /* the cone's axis, two across it, and 1 / (4 times the reach's slope across it) */
	int casts;                          /* the engine draws it with a shadow (xr_shadows.h) */
};
extern struct xr_light xr_lights[XR_LIGHTS];
extern int xr_light_count;
/* (xr_shadows.h) whether the view's opaque meshes mark the stencil now; a part that throws a shadow; whether shadows are wanted;
a map was loaded; and since the last call: the parts drawn, their triangles, the tables made, the parts left out */
extern int xr_shadow_marking;
void xr_shadows_note(const struct xr_mesh *mesh, int seen);
int xr_shadow_lamps(void);
/* (xr_ao.h) the shadows' edges softened: whether there is room for it; and what the frame's alpha leaves of the light, smoothed,
over the view */
int xr_soft_ready(void);
void xr_soft_draw(void);
int xr_shadows_on(void);
void xr_shadows_chosen(void);
void xr_shadow_statistics(unsigned long *drawn, unsigned long *triangles, unsigned long *builds, unsigned long *dropped);
/* the parts a light was laid over, the triangles, and those that faced away, since this was last called */
void xr_mesh_light_statistics(unsigned long *parts, unsigned long *triangles, unsigned long *away);
/* the eye of a view and projection; 0: it has none (then eye is 0, 0, 0) */
int xr_view_eye(const float *view_projection, float eye[3]);
/* (h3_fpshade) the draws made shaded and the shaded draws made unshaded instead, since this was last called */
void xr_mesh_shade_statistics(unsigned long *draws, unsigned long *refused);

/* ---------- the test screen's part of each unit */

/* the stand-in font's texture (xr_font.c), made at the first use; NULL
without room for it */
const struct xr_texture *xr_font_texture(void);

/* ---------- what the effects add (xr_water.c, xr_particles.c; port/xbox/render/WATER.md) */

#define NV097_SET_DOT_RGBMAPPING 0x1E74

/* A vertex program of an effect's own in place of the built-in ones: its words (four an instruction, a compiled
table of programs/) are loaded at the end of the NV2A's program memory when they are not there already, and the
program started. The built-in programs come back by themselves (xr_state_program), loaded again if this one lay over
their instructions. */
void xr_state_overlay_program(const unsigned long *words, unsigned long count);
/* The texture stages' programs, for a draw that wants more than a plain 2D lookup in every bound stage (which is what
xr_state_texture sets): five bits a stage (1 a 2D lookup, 3 a cube map, 0x11 a dot product, 0x0C the dot product
that ends a reflection: the NV2A's texture shaders), how each dot product's stage reads its source texel (four bits
for each of stages 1 to 3: 1 is -1 to 1 about 128), and which earlier stage stages 2 and 3 read (bits 16 and 20).
In this order: _hold; xr_state_texture for each stage; xr_state_stage_modes; the draw; _release, which leaves stage 0
a 2D lookup and stages 1 to 3 unbound. */
void xr_state_stage_modes_hold(void);
void xr_state_stage_modes(unsigned long modes, unsigned long dot_mapping, unsigned long other_input);
void xr_state_stage_modes_release(void);
/* Register combiners of the caller's own: count stages of four words each (colour inputs, alpha inputs, colour
outputs, alpha outputs: xr_core.c has how they are made), then the final combiner's two words. id names the set-up,
so that it is sent only when another was in force; the two constant colours (0xAARRGGBB, sources 1 and 2, the same in
every stage) are sent every time. */
void xr_state_bright(int bright);
void xr_state_combiners(unsigned long id, unsigned long count, const unsigned long (*stages)[4], unsigned long final0,
	unsigned long final1);
void xr_state_combiner_factors(unsigned long factor0, unsigned long factor1);
/* (h3_terrain.py) a terrain's combiners (xr_core.c has what they do): pass 0 the first pass with the weights, 1 the
second; factors: each of the eight stages' two constant colours (0xAARRGGBB), sent when they changed */
void xr_state_combine_terrain(int pass, unsigned long factors[2][8]);
/* (mpvis: h3_tintgain.py) the terrain colour map's gain (1, 2 or 4) for the next XR_COMBINE_TERRAIN or first pass */
void xr_state_terrain_gain(int gain);
/* a cube map in the texture cache: six square faces with their levels (xr_texture.c); bound like any texture, read
by a stage whose program is a cube map's */
struct xr_texture *xr_texture_create_cube(unsigned long side, unsigned long levels, int format);
unsigned char *xr_texture_cube_level(const struct xr_texture *texture, unsigned long face, unsigned long level);
/* the view and projection the game last set (xr_game.c; NULL: none yet), and a draw counted for the frame */
const float *xr_game_view_projection(void);
void xr_game_count_draw(void);
/* the sky's middle step (xr_game.c, SKY.md): whether HALO3_XBOX_SKY=layers; the opacity the hook gave for the part
it is drawing when that is a layer of the sky (negative: it is not) */
int xr_game_sky_layers(void);
void xr_game_mesh_sky_layer(float opacity);
float xr_game_sky_layer_now(void);

#endif
