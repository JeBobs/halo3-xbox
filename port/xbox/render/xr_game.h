/*
XR_GAME.H

What the game's hooked units call (port/xbox/render/hooks): the renderer as
the game's seams see it. Plain C types and the game's own numbers (its
primitive types, blend modes, sampler modes), so a hooked unit needs no
header of ours: each declares the few functions it calls, as below, and
passes what it has in hand. xr_game.c turns that into the renderer's draws.

The hooked units are compiled as the game is (the Xbox 360 SDK's headers);
xr_game.c as the console layer is. Nothing here names a type of either.
*/

#ifndef __HALO3_XBOX_XR_GAME_H
#define __HALO3_XBOX_XR_GAME_H

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- the frame (c_rasterizer::begin_frame and end_frame) */

/* begins the frame and clears it (black; the depth buffer to far) */
void xr_game_frame_begin(void);
/* the frame to the display */
void xr_game_frame_end(void);

/* ---------- the game's second camera (render_player_view.cpp's hook)

Between begin and end what is drawn is that view's, width by height of the game's pixels. From then on texture_header, the
game's own texture of it, is that picture; its alpha is 0 where nothing was drawn. begin: 0, there is no room for it. */
int xr_game_camera_begin(const void *texture_header, long width, long height, long screen_width, long screen_height);
void xr_game_camera_end(void);
int xr_game_camera_drawing(void);
/* the game's texture of it, once there is a picture; else NULL */
const void *xr_game_camera_header(void);

/* ---------- textures

A texture is named by the address of the game's texture header (the Xbox
360 D3DBaseTexture a c_rasterizer_texture_ref holds; NULL, 0 or -1 for
none). Headers the map's tags carry are converted from the Xbox 360's
layout at their first draw. A texture the game makes and fills itself (the
font cache's glyph texture) is told here first: its texels are in the
processor's byte order, and where its rows are plain the GPU reads them in
place. */

/* the game made this texture and writes its texels itself */
void xr_game_host_texture(const void *texture_header);
/* it wrote into it since the last draw */
void xr_game_host_texture_changed(const void *texture_header);
/* the game freed it */
void xr_game_host_texture_gone(const void *texture_header);

/* ---------- screen geometry

vertices: the game's rasterizer_vertex_screen (x, y, u, v as floats, then a
0xAARRGGBB colour: 20 bytes), positions in clip space as the game's screen
code leaves them. primitive: the Xbox 360's D3DPRIMITIVETYPE (4 a triangle
list, 5 a fan, 6 a strip, 13 a quad list). blend_mode: the game's
c_rasterizer::e_alpha_blend_mode. filter_mode: its e_sampler_filter_mode (0
trilinear, 1 point, 2 bilinear, 3 to 6 anisotropic). address_mode: its
e_sampler_address_mode (0 wrap, 1 clamp, 2 mirror, 3 border), or -1 for the
default (clamp). shader: the explicit shader's index in the rasterizer
globals the game would have drawn with (2 the default screen shader, 63
emblems, 88 custom bitmaps), or -1 for the default. */

enum
{
	XR_GAME_TRIANGLE_LIST = 4,
	XR_GAME_TRIANGLE_FAN = 5,
	XR_GAME_TRIANGLE_STRIP = 6,
	XR_GAME_QUAD_LIST = 13
};

/* The window the game's clip space spans for the screen draws that follow:
a rectangle of the game's screen in the game's pixels (the player view's
window_pixel_bounds moved by its window_offset, or the whole screen), and
that screen's size (c_rasterizer::render_globals), from which it is scaled
to the frame buffer. The game normalised its vertices against this
rectangle; on the Xbox 360 the Direct3D viewport was set to it. A player
view's window_pixel_bounds start at its own surface's corner (0, 0): the
Xbox 360 drew each view of a split screen into a surface of its own and
copied it to its place on the screen afterwards, at window_offset
(c_player_view::setup_camera, screen_postprocess_blit_player_view). Here
every view is drawn straight into the one back buffer, so the caller adds
the offset. Draws are also cut to the window (the scissor). Lasts until set
again; a frame starts with the whole screen. */
void xr_game_set_window(long x0, long y0, long x1, long y1, long screen_width, long screen_height);

void xr_game_draw_screen(long primitive, const void *vertices, long vertex_count, const void *texture_header,
	long blend_mode, long filter_mode, long address_mode, long shader);
/* (not one of the game's explicit shaders: the vertices' colour alone, its alpha times the texture's alpha) */
#define XR_GAME_SHADER_TEXTURE_ALPHA 1000
/* (build 93) (the HUD's chud_simple: primary * green + secondary * (1 - green) + highlight * blue, the colours
xr_game_set_chud_colors's; the alpha the texture's times the vertices' times (1 - fade * blue)) */
#define XR_GAME_SHADER_CHUD_SIMPLE 1001
void xr_game_set_chud_colors(const float colors[3][3], float fade);
/* (the HUD's chud_meter: a texel is filled when its blue, 0 to 255, is at most the level; red, green, blue, alpha of
each, the alpha times the texture's; the vertices' colour unused) */
#define XR_GAME_SHADER_CHUD_METER 1002
void xr_game_set_chud_meter(long level, const float filled[4], const float empty[4]);
/* (the game's own 63, a player's emblem: the draw's texture is its background) the next one's foreground texture, its
colours (background, foreground, second foreground) and its emblem_info's flags (xr_emblem_setup) */
#define XR_GAME_SHADER_EMBLEM 63
void xr_game_set_emblem(const void *foreground_header, const float colors[3][3], long flags);

/* (xr_meter.c) the HUD's meters that fill along the texture, by their number in the HUD's list of shaders: the pieces
a widget is drawn in, from the left. Each ends at `end` across the texture; colours and fade as
xr_game_set_chud_colors takes them, alpha the opacity at its two ends (it can be over 1) */
#define XR_GAME_METER_SHIELD 3
#define XR_GAME_METER_GRADIENT 4
#define XR_GAME_METER_SINGLE_COLOR 9
#define XR_GAME_METER_PIECES 6
struct xr_game_meter_piece
{
	float end;
	float colors[3][3];
	float alpha[2];
	float fade;
};
int xr_game_meter_pieces(long shader, const float colors[5][4], const float s[5], float x0, float x1,
	struct xr_game_meter_piece pieces[XR_GAME_METER_PIECES]);

/* ---------- meshes (render_mesh_part)

One part of a mesh, as render_mesh_part has it in hand: where its vertices
and indices are, what the game set for the Xbox 360's vertex shaders (which
this renderer's own programs take over: the view and projection, the
compression, the nodes), and the few things of the material this renderer
draws with. The game's own numbers throughout; xr_game.c turns them into
the renderer's.

The hooked unit declares this structure itself (it has no include path to
this header): the two declarations must match, field for field. */

struct xr_game_mesh
{
	/* the first vertex stream: the memory of its D3DVertexBuffer */
	const void *vertices;
	long vertex_stride;
	long vertex_count;
	long vertex_type;              /* the mesh's e_vertex_type: 0 world, 1 rigid, 2 skinned */
	/* the part's indices in its D3DIndexBuffer's memory (16 bits each) */
	const unsigned short *indices;
	long index_count;
	long primitive_type;           /* c_rasterizer_index_buffer::e_primitive_type: 3 a triangle list, 5 a triangle strip */
	/* the Xbox 360 vertex shader constants the game set */
	const float *view_projection;  /* constants 0 to 3: world to clip space, the near plane at depth 1; NULL: the one last given to xr_game_set_view_projection */
	const float *compression;      /* constants 12 to 14 (render_mesh_submit_compression); NULL for world vertices */
	const float *nodes;            /* constants from 16: three rows of four floats a node; NULL for world vertices */
	long node_count;
	long node_first;               /* what a vertex calls the first of them (a part's run: h3x_geometry.py, node-runs) */
	unsigned long nodes_serial;    /* changes with every submission of nodes */
	/* the material (s_render_method_postprocess_definition) */
	const void *texture_header;    /* its diffuse map's texture header; NULL for none */
	float texture_transform[4];    /* that map's scale (u, v) and offset (u, v) */
	long address_mode;             /* s_render_method_texture's: u in the low four bits, v in the next four */
	long filter_mode;              /* its e_sampler_filter_mode */
	long blend_mode;               /* alpha_blend_mode */
	long alpha_test;               /* nonzero: the alpha test flag is set */
	/* the pass's state on the game's device */
	long cull_mode;                /* D3DCULL: 0 none, 2 clockwise, 6 counterclockwise */
	long depth_test, depth_write;
	/* for the count of surfaces drawn without a texture */
	long material;                 /* the material's tag ('rm  ') */
	long texture_state;            /* 0 a header was found; else how far the hook's search for the diffuse map got */
	/* the material's diffuse colour (red, green, blue as the display shows them), which multiplies its diffuse
	map and is all there is of a material without one; color_set 0: it has none */
	float color[3];
	long color_set;
	/* baked light: 0 none; 1 a lightmap: its texture header, the vertices' coordinates in it (another vertex buffer
	of light_stride bytes a vertex: two unsigned 16-bit numbers, 0 to 65535 across the texture) and the factor the
	product is multiplied by */
	long light_kind;
	const void *light_texture_header;
	const void *light_vertices;
	long light_stride;
	float light_scale;     /* what the light is multiplied by for the view's one exposure (render_mesh.cpp, port_xbox_area_light) */
	/* (light_kind 2: a colour a vertex in light_vertices, four bytes (blue, green, red, alpha) in every light_stride
	bytes: the last of the map's words, at byte 4 of 8, or its only one, at byte 0 of 4; 3: one colour for the whole part, light_color; both times light_scale) */
	float light_color[3];
	/* with light_kind 1: a terrain's colour map (NULL: none): the diffuse map is then a detail map, and the
	surface is four times their product */
	const void *tint_texture_header;
	/* (mpvis: h3_tintgain.py) how many times brighter that colour map is stored (1, 2 or 4; 0: 1) */
	float tint_gain;
	/* The Xbox 360 shader's change colours (a common shader's albedo "two change colour" or "four change colour"):
	its change colour map (NULL: none), whose red, green, blue and alpha weigh the object's colours in, how many (2
	or 4) and the colours (red, green, blue, 0 to 1): the surface is its map times the product of (1 - w + w * colour)
	for each */
	const void *change_texture_header;
	long change_count;
	float change_colors[4][3];
	float change_transform[4];     /* the change colour map's scale (u, v) and offset (u, v) */
	/* a surface that only glows (a common shader with a constant albedo and self-illumination, such as the weapons'
	screens): texture_header is its self-illumination map, color its colour times its intensity; 1 the map's colour,
	2 the map's colour times its alpha, 3 a meter (texture_header its map, color its "on" colour) */
	long illum_kind;
	float illum_off_color[3];      /* a meter's "off" colour */
	float illum_meter_value;       /* and its value, 0 to 1 */
	/* (h3_terrain.py) with tint_texture_header, the terrain material's layers (xr_game.c, "a terrain's layers";
	NULL blend_texture_header: none): its blend map with its scale and offset and address mode; which layers
	(material_0 to material_3, the blend map's red to alpha) are on (a bit each); the layer the diffuse map is a map
	of (-1: none); and each layer's base map and detail map ([n][0], [n][1]; NULL: none, or the base map's entry
	holds the colour map now), with their scales (u, v) and offsets (u, v), address and filter modes */
	const void *blend_texture_header;
	float blend_transform[4];
	long blend_address_mode;
	long terrain_layer_mask;
	long terrain_grain_layer;
	const void *layer_texture_header[4][2];
	float layer_transform[4][2][4];
	long layer_address_mode[4][2];
	long layer_filter_mode[4][2];
	/* (mpvis: h3_objlight.py) a part of an object (object_light_set nonzero): the level's light where the object
	stands, as a lightmap texel there would hold it times the lightmap's factor (red, green, blue; the sun's about 1) */
	long object_light_set;
	float object_light[3];
	/* (h3_fpshade) with object_light_set: the light's spherical harmonics (the game's order 3, s_geometry_sample's
	first nine coefficients of red, green and blue), from which the renderer shades the object's surfaces by the way
	they face (xr_game.c, "shading"); what the game's minimum (light_scale) multiplied the light by (1: nothing); and
	whether the part is drawn in the first-person pass (the player's weapon and arms) */
	long object_shade;
	/* (xr_shadows.h) the way to the light it throws its shadow from, one long (zeros: the level's light throws none of it), and
	how much of its light that is; the rest is the view's lights' */
	float shadow_light[3], shadow_share;
	float object_sh[3][9];
	float object_light_boost;
	long first_person;
	/* (build 85) a common shader's detail map (its default albedo is the base map times the detail map, four and a
	half times over in linear light: twice over in the display's terms): its texture header (NULL: none), its
	transform and its addressing; and its specular, added under the same light as the albedo (red, green, blue in
	the display's terms, 0: none): the Forerunner metals' sheen, which the Xbox 360 drew from the lightmap's light
	and the level's cube maps; sheen_mask 1: times the base map's alpha (the template's "specular mask from diffuse") */
	const void *detail_texture_header;
	float detail_transform[4];
	long detail_address_mode;
	float sheen[3];
	long sheen_mask;
	/* (build 87) two_detail's second detail map (albedo option 7: the base map times both detail maps, each twice
	over in the display's terms): its texture header (NULL: none), transform and addressing; only with the first */
	const void *detail2_texture_header;
	float detail2_transform[4];
	long detail2_address_mode;
	/* a common shader's specular on an object, in the display's terms for a white light of one (0: none; times the base
	map's alpha with sheen_mask): what mirrors the level's cube map (seen face on, along the surface, and one for both; the
	second by one minus the cosine to the power slant), the highlight and its power (of the cosine to the reflected eye); and which cube map: the BSP and the image in its cube map tag (NONE: none) */
	float mirror[3][3], slant, highlight[3], highlight_power;
	long cube_bsp, cube_image;
	/* a surface that is nothing but its glow (xr_glow.h; NULL: not one): glow_count of them, drawn one over the other in
	place of all of the above; glow_late: one whose maps are not in memory yet, to be left out until they are */
	const struct xr_glow *glow;
	long glow_count, glow_late;
	/* active camouflage: how far it is in (0: none), over the body, which is drawn first as any other while it is under 1 */
	float camo;
};
/* an object of this view that will be drawn with it: its bounding sphere in the world; before the first of them is drawn */
void xr_game_camo_object(const float sphere[4], int first_person);

void xr_game_draw_mesh(const struct xr_game_mesh *mesh);
/* (xr_copies.c) where to draw a vertex or index buffer of the game's from: where it is, or its copy when it is on the
hard disk; 0 when there is no room for one */
const void *xr_copy(const void *data, unsigned long bytes);
/* (build 87) the map now loaded (its header's name: deadlock, guardian, ...), for the sky dome's colours */
void xr_game_set_map(const char *name);
/* a view's exposure, in stops: over the one its light was baked at (render_objects.cpp, port_xbox_adapt_exposure; a shot of
a cutscene may have its own), and view: the exposure itself and the glows' (NULL: not known, all go by the first).
Before the view's meshes */
void xr_game_shot_exposure(float stops, const float view[2]);
/* The optional stencil shadows (xr_shadows.h): before the view's meshes (on: with them, if they are wanted); after its opaque
ones; and the player's own body, which is written down and not drawn between (1) and (0): (1) returns 0 when there is no need */
void xr_game_shadows_view(int on);
void xr_game_shadows(void);
int xr_game_shadow_only(int on);
/* The view's dynamic lights over the level (xr_lights.h), one after the other after xr_game_shot_exposure: where, its colour
at its middle (radiance in the view's exposure, as the engine's shaders have it), how far off half of that is seen, and
(slope: a cone's, across it to where half is seen; 0: it shines all round) which way; casts: the engine gives it a shadow
(xr_shadows.h). NULL: none, a new view. Returns 0 when
there is no room for another. */
int xr_game_light(const float position[3], const float color[3], float half, const float ahead[3], float slope, int casts);
/* and what it makes of a thing nothing lights, as the display shows it */
float xr_game_view_light(void);
/* how bright a view's last finished picture is, as the Xbox 360's exposure measured it (stops, of linear light): its window
(left, top, right, bottom, as parts of the screen), and the camera settings' exposure sensitivity; 0 without a picture */
int xr_game_meter(const float window[4], float sensitivity, float *stops);
/* the light gain (HALO3_XBOX_LIGHT_GAIN) in linear light: what it adds to the exposure the lightmap was baked at */
float xr_game_gain_exposure(void);
void xr_game_sky_colors(unsigned long *zenith, unsigned long *horizon);
unsigned long xr_game_sky_changes(void);

/* ---------- (build 86) the level's decorators (render_structure.cpp's render_decorators; xr_game.c)

One group of a decorator set's copies (ferns, vines, grass) as the game has it in hand once it has decided to draw it.
The Xbox 360 drew a group as one strip of all its copies, its vertex shader fetching each copy's record by number;
the renderer draws each copy as a rigid mesh of the set's model. The hooked unit declares this structure itself: the
two declarations must match, field for field. */

struct xr_game_decorators
{
	/* the set's model: its first vertex buffer (16 bytes a vertex: the position as four 16-bit numbers, the texture
	coordinates as two, as a rigid mesh's), whose variants follow one another, a strip of index_count vertices each */
	const void *vertices;
	long vertex_stride;
	long vertex_count;
	long index_count;
	/* render_mesh_submit_compression's three constants of the model (the bounding box's size, its low corner, the
	texture rectangle's size and low corner); the Xbox 360's decorator programs had them doubled */
	float compression[12];
	const void *texture_header;    /* the set's texture (its bitmap 0) */
	long two_sided;                /* the set's flag 0: no culling; else clockwise */
	long render_type;              /* the set's render type (0 default .. 5 shaded) */
	/* the group's copies: 16 bytes each (the position as four 16-bit numbers, the last one's high byte the model's
	variant; the rotation and scale as a quaternion of four signed bytes, x y z w; the light as blue, green, red and
	an exponent) */
	const unsigned char *instances;
	long instance_count;
	float origin[3], step[3];      /* a copy's position: origin + its numbers times step */
	float eye[3];                  /* the camera */
	float fade_scale, fade_offset; /* a copy's fade: its distance times the scale plus the offset (1 near; gone at 0.3) */
	float light_scale0, light_scale;    /* the level's lightmap's coefficients_map_scale[0]; as a mesh's light_scale */
	float shade[2];                /* the set's pixel_constants_13 (the shaded type's light: x + y * the sun's share) */
};

void xr_game_draw_decorators(const struct xr_game_decorators *group);

/* ---------- water (render_water.cpp's hook; xr_water.c, WATER.md)

One water part of a level's mesh, as the game's water renderer has it in hand. The Xbox 360 drew it as triangles
whose corners its vertex shader fetched by number from two streams; the renderer gathers them once a mesh.
The hooked unit declares this structure itself: the two declarations must match, field for field. */

struct xr_game_water
{
	/* the mesh's first vertex stream (world vertices: the position, three floats, first) */
	const void *vertices;
	long vertex_stride;
	long vertex_count;
	/* its water streams: a triangle each (twelve bytes: for each corner a vertex of the first stream and a water
	vertex, two 16-bit numbers), and a water vertex each (nine floats, the second the water's depth there) */
	const void *triangles;
	long triangle_count;
	const void *water_vertices;
	long water_vertex_count;
	/* this part's run of those triangles */
	long first_triangle;
	long part_triangles;
	const float *view_projection;  /* NULL: the one last given to xr_game_set_view_projection */
	float eye[3];                  /* the camera's position */
	float seconds;                 /* the game's clock */
	/* the material ('rmw ') */
	long material;                 /* its tag */
	float color[3];                /* the water's own colour, in linear light */
	float fresnel;                 /* the mirror's share seen straight down (fresnel_coefficient) */
	float murkiness;               /* how fast the bed fades with depth (water_murkiness) */
	float bank_depth;              /* the depth at which the banks' fade ends (bankalpha_infuence_depth) */
	float tile[2];                 /* its wave texture's scale (wave_slope_array) */
	float scroll[2];               /* and drift, repeats a second */
	float period;                  /* the seconds its wave animation took to repeat (time_warp) */
	/* the level's sun, from the game's atmosphere: the direction to it (sun_set 0: none given) */
	float sun[3];
	long sun_set;
};

/* 0 off, 1 cheap, 2 full: HALO3_XBOX_WATER, or by the console's memory */
long xr_game_water_mode(void);
/* that mode from now on, whatever the setting says (for a settings page); -1: the setting's again */
void xr_game_water_set_mode(long mode);
/* nonzero: the hook asks the game's atmosphere for the level's sun and gives it with each part
(HALO3_XBOX_WATER_LEVEL_SUN, 1 unless set; not when the settings place the sun themselves) */
long xr_game_water_wants_sun(void);
void xr_game_water_set_level_sun(long wanted);
void xr_game_draw_water(const struct xr_game_water *water);

/* ---------- particles (particle_block.cpp's hook; xr_particles.c, PARTICLES.md)

The game's emitters decide what is born; the renderer keeps, moves and draws it. A particle is handed over at the
seam where the Xbox 360 wrote it to its GPU; with the first particle of an emitter comes the emitter's look. The
hooked unit declares these structures itself: the declarations must match, field for field. */

#define XR_GAME_PARTICLE_SAMPLES 9
#define XR_GAME_PARTICLE_FRAMES 16
#define XR_GAME_PARTICLE_FRAME_ONE 16384.0f

/* what an emitter's particles look like */
struct xr_game_particle_look
{
	const void *texture_header;    /* the particle material's first texture; NULL: none */
	long particle_tag;             /* the particle definition ('prt3') and its bitmap, for the log */
	long bitmap_tag;
	long blend_mode;               /* the material's alpha_blend_mode */
	long billboard;                /* the definition's billboard style (xr_particles.c sprite_axes) */
	float sprite[4];               /* the sprite in units of the particle's size: a corner (x, y), then its size */
	/* its frames in the texture: a corner (u, v), then the size, in parts of XR_GAME_PARTICLE_FRAME_ONE (shorts: there are
	many looks, and each kilobyte of the program is one less for textures) */
	short frames[XR_GAME_PARTICLE_FRAMES][4];
	long frame_count;
	float gravity, drag, spin_drag;   /* world units a second squared; shares of the speed and the spin lost a second */
	/* over a particle's life, at XR_GAME_PARTICLE_SAMPLES ages from 0 to 1: the size's scale, the alpha, the colour
	(red, green and blue, each its own row, in the display's terms), the frame (its fraction, across the frames) and the
	sprite's width against its height */
	float scale[XR_GAME_PARTICLE_SAMPLES];
	float alpha[XR_GAME_PARTICLE_SAMPLES];
	float color[3][XR_GAME_PARTICLE_SAMPLES];
	float frame[XR_GAME_PARTICLE_SAMPLES];
	float aspect[XR_GAME_PARTICLE_SAMPLES];
	/* (mpvis: h3_particle_alpha.py) a material whose albedo has an alpha map of its own: its base map and alpha map
	(NULL: none), and whether the alpha map covers the whole sprite (a billboard's) rather than each frame */
	const void *base_header;
	const void *alpha_header;
	long alpha_billboard;
	/* a palettized material: its base map's bytes are places in this palette (h3x_particles.py: 256 colours a row, the
	rows one after another; NULL: none), whose row is this share of the way down over the particle's life */
	const void *palette_header;
	float palette[XR_GAME_PARTICLE_SAMPLES];
	long bitmap_vertical;          /* the picture's top is the sprite's front: a quarter turn more */
	float axes[2][3];              /* the styles that lie some way of their own: upwards (4, 6), or across and along (5, 7, 8) */
};

struct xr_game_particle
{
	unsigned long key;             /* its emitter: particles of one key share a look */
	float position[3], velocity[3];
	float age, inverse_lifespan;   /* 0 to 1; one over its seconds */
	float rotation, spin;          /* radians; radians a second */
	float size;                    /* world units */
	float frame;                   /* its own frame for life, as the look's frame values; negative: the look's */
	float frame_rate;              /* times through its frames a second, on top of that */
	long flips;                    /* its picture mirrored: 1 across, 2 upside down */
	float color[4];                /* red, green, blue, alpha: multiplies the look's */
	long transient;                /* nonzero: the game moves it itself and hands it over again every frame */
};

/* how many particles the renderer keeps (HALO3_XBOX_PARTICLES; 0: none) */
long xr_game_particle_limit(void);
/* nonzero: one of the last frame's views could see a sprite of that half size there. xr_game_particle_spawn asks
itself; the hook asks first, with a size no sprite exceeds, before it works anything out for a particle. */
int xr_game_particle_in_view(const float *position, float size);
/* a point and a direction of the camera's own space (forward, left, up) into the world, with the last frame's first
view's camera: for a first person effect's particles. 0: no view has been drawn yet. */
int xr_game_particle_from_camera(float *position, float *velocity);
/* nonzero: the renderer has no look for this key, and xr_game_particle_spawn must be given one */
int xr_game_particle_wants_look(unsigned long key);
void xr_game_particle_spawn(const struct xr_game_particle *particle, const struct xr_game_particle_look *look);
/* moves the particles (once a frame) and draws them for a view: the camera's position, forward, left and up, and the
game's clock in seconds. After the view's transparents; the window as the meshes' (xr_game_set_window). */
void xr_game_particles_draw(const float *eye, const float *forward, const float *left, const float *up, float seconds);

/* The effects that are strips (xr_trails.h): trails ('cntl'), beams ('beam') and light volumes ('ltvl'). The hook of
contrails.cpp hands them over with their tags' functions worked out; its copy of these structures must match. Colours are
in the display's terms, as the particles'. */
#define XR_GAME_STRIP_PLACES 9
enum { XR_GAME_STRIP_TRAIL, XR_GAME_STRIP_BEAM, XR_GAME_STRIP_VOLUME };
enum { XR_GAME_STRIP_RIBBON, XR_GAME_STRIP_CROSS, XR_GAME_STRIP_TUBE };     /* the tags' profile types */
struct xr_game_strip_look
{
	const void *texture_header, *alpha_header, *palette_header;   /* the material's base map, and what it has besides */
	long tag, kind, blend_mode;
	long shape, sides;                    /* ...RIBBON, CROSS or TUBE, the last of so many sides */
	float tiling[2], scroll[2];           /* along and across */
	float origin_scale, origin_cutoff;    /* its fade in, by the way from its start (scale 0: none) */
	float edge_scale, edge_cutoff;        /* its fade where it lies along the view, by the angle (radians; scale 0: none) */
	float acceleration[3];
	/* a trail's, over a point's life */
	float size[XR_GAME_PARTICLE_SAMPLES], alpha[XR_GAME_PARTICLE_SAMPLES], color[3][XR_GAME_PARTICLE_SAMPLES];
	float row[XR_GAME_PARTICLE_SAMPLES];
};

struct xr_game_trail_point
{
	unsigned long trail, look;            /* keys: the points of one trail follow one another, newest last */
	float position[3], velocity[3];
	float inverse_lifespan, length;       /* one over its seconds; how far along the trail it was laid */
	float offset[2];                      /* the trail's, on the texture */
	float color[4];
	float alpha, intensity;               /* the trail's own, now */
	long temporary;                       /* the head between two points: the next one takes its place */
};

struct xr_game_strip
{
	unsigned long look;
	long camera;                          /* origin and way are the camera's: forward, left, up */
	float origin[3], way[3];              /* way: of length one */
	float offset, length;
	float profiles, profile_length, brightness_ratio;     /* a light volume's */
	long count;                           /* places along it, evenly spaced */
	float width[XR_GAME_STRIP_PLACES], color[XR_GAME_STRIP_PLACES][4], row[XR_GAME_STRIP_PLACES];
};

int xr_game_strip_wants_look(unsigned long key);
void xr_game_trail_point(const struct xr_game_trail_point *point, const struct xr_game_strip_look *look);
/* nonzero between a view's xr_game_particles_draw and its xr_game_strips_draw: the beams and light volumes are given then */
int xr_game_strips_open(void);
void xr_game_strip(const struct xr_game_strip *strip, const struct xr_game_strip_look *look);
void xr_game_strips_draw(void);

/* The view's screen effect, over what has been drawn of the view so far and before its interface: the game's
render_objects_screen_effect_settings (eight channels: light intensity, primary and secondary hue, saturation,
desaturation, brightness, more and less contrast; then the colour filter and the colour floor, three floats
each). The Xbox 360 applied them in its last full-screen pass as one colour matrix
(rasterizer_set_hue_saturation_constants): this renderer multiplies the frame by the filter (with the light
intensity's and the brightness's scales) and takes the floor off it, as two blended rectangles over the window last given to
xr_game_set_window. Less saturation is one more pass, over the picture as a
texture, and so is the contrast; hue is not applied. */
void xr_game_screen_filter(const float *channels, const float *filter, const float *floor);
/* ambient occlusion over the view's opaque picture (xr_ao.h) */
void xr_ao_draw(void);
/* The camera's bloom (c_camera_fx_values), before the screen effect: the light from which on a place glows (its bloom point), the
share of its light that glows in any case (inherent), how much, and the colours of the three sizes. */
void xr_game_glow(float point, float inherent, float intensity, const float large[3], const float medium[3], const float small[3]);

/* A level's sky as a gradient (HALO3_XBOX_SKY=gradient, the console's default; "model" draws the map's sky object,
which the converted maps no longer carry): from the horizon's colour up to the zenith's, behind everything else of
the view; forward_up is the camera's forward vector's vertical part (-1 looking straight down to 1 straight up),
which moves the horizon on the screen. Colours: HALO3_XBOX_SKY_ZENITH and HALO3_XBOX_SKY_HORIZON, RRGGBB. */
int xr_game_sky_is_gradient(void);
void xr_game_sky_gradient(float forward_up);
/* The sky the view sees, before xr_game_sky_gradient, as the converter left it in the sky model's tag (tools/h3x_sky.py): its
own light (nine harmonics a colour, sixteen floats apart), four words and its picture's texture, or 0 (none, or not loaded
yet). The first is for its dome. Its top two bits: 0, a map from before (the gradient of two colours); 1, a dome of one colour, the lower
24 bits, lit by that light behind the air; 2, no such dome (black, or painted into the picture). The next six: how many
degrees under the horizon the picture begins (it goes 64 up from there). The next two are for the glow round its sun, which
itself is in the picture: the way there (12 bits round and 12 up), and 8 bits of how much light it is; the light's colour, under
the exposure the picture was painted at (sixteenths of a stop; 0: half a stop). The last is its sea's: 1 over its colour
straight down, under the same exposure; 0: it has none. */
void xr_game_sky_model(const float *light, const unsigned long words[4], const void *picture);
/* After xr_game_sky_gradient, in a view that sees a sky: that sky's sea hides what of the level lies under it */
void xr_game_sky_sea(void);
/* The glow round the sun over the view's finished picture, where the sun can be seen: strengths, the camera effects' bloom at
the engine's three sizes, the largest first */
void xr_game_sun_glow(const float strengths[3]);

/* (build 84) The view's atmosphere (xr_fog.c), before its sky and meshes: the game's weighted atmosphere
(populate_atmosphere_parameters) as 24 floats: the sun's colour (3), the sun light's direction (3), the distance's
bias, the fog's greatest thickness, the Rayleigh extinction (beta_m, 3), the Mie extinction (beta_p, 3), the
Rayleigh and the Mie phase prefixes (3 each), the Mie phase's g, the sea level, the height scales of beta_p's and
beta_m's density; valid as the game's; the eye and its forward vector (unit); the view's exposure
(port_xbox_view_exposure). Without it (valid 0) the view has no fog and the sky its gradient. */
void xr_game_atmosphere(const float *values, int valid, const float *eye, const float *forward, float exposure);
/* (build 84) the view's camera for the sky (after xr_game_atmosphere, before xr_game_sky_gradient): forward and up
(unit), the vertical field of view (radians) and the window's width over its height */
void xr_game_sky_camera(const float *forward, const float *up, float vertical_field_of_view, float aspect);

/* The view and projection for the meshes that follow (render_setup_window):
sixteen floats, world to clip space, clip x the first four times (x, y, z,
1) and so on down to w; the near plane at clip depth 1. The Xbox 360 device
took them as vertex shader constants 0 to 3; the console's shadow device
does not keep those (its setter of several constants at once does nothing
without a renderer behind it), so the game's function hands them over here. */
void xr_game_set_view_projection(const float *matrix);

/* How bright each family of materials is drawn: the texture's colour times
this (1 by default, up to 2). The Xbox 360's frame went through an exposure
and a tone curve that this renderer does not have; these are the plain
constants in their place, one a family, to be set from a screenshot. */
enum
{
	XR_GAME_MATERIALS_OPAQUE,      /* no blending (with or without the alpha test) */
	XR_GAME_MATERIALS_BLENDED,     /* alpha blended over the frame */
	XR_GAME_MATERIALS_ADDED,       /* added to the frame */
	XR_GAME_MATERIALS_COUNT
};
void xr_game_set_material_scale(long family, float scale);

/* ---------- memory the game's pager rewrote

A page of a map's resources was read in or moved: [base, base + size) no
longer holds what was converted from it. Any thread. (The game reports this
to the PC renderer as port_vk_memory_streamed; the console's stub for that
name, port/xbox/src/xbox_zero.c, should call this instead of doing nothing.) */
void xr_game_memory_streamed(const void *base, unsigned long size);

#ifdef __cplusplus
}
#endif

#endif
