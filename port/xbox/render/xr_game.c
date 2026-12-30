/*
XR_GAME.C

The renderer as the game's hooked units call it (xr_game.h): the game's own
numbers (its primitive types, blend, filter and address modes, its explicit
shader indices, its texture headers) turned into the renderer's draws.

What each of the game's screen draws needs is known from the game's code
(README.md, "What the game submits"): one texture, a blend mode, a filter
and an address mode, and vertices that carry the colour. What the Xbox 360
shader pair did with them is not in the decompiled game (the shaders are
microcode in the map's tags), so the combiner each explicit shader gets here
is the plain reading of its use: texture times vertex colour. Where that is
known to fall short (emblems, which blend two textures by constants), the
case is named below.
*/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xr_internal.h"
#include "xr_game.h"

/* the game's explicit shaders (indices into the rasterizer globals' list)
that the screen draws name */
enum
{
	SHADER_DEFAULT_SCREEN = 2,
	SHADER_CUSTOM_BITMAP = 88
};

/* why a mesh part was not drawn: each is logged once */
enum
{
	MESH_SKIPPED_VERTEX_TYPE,      /* a vertex layout this renderer has no program for */
	MESH_SKIPPED_PRIMITIVE,
	MESH_SKIPPED_CONSTANTS,        /* the game's transforms were not given */
	MESH_SKIPPED_TEXTURE,          /* a blended material whose texture is not there */
	MESH_SKIPPED_MEMORY,           /* refused by xr_mesh_draw: its vertices' memory, or its nodes */
	MESH_SKIPPED_COUNT
};

static struct
{
	unsigned long draws, skipped;      /* since the last statistics line */
	unsigned long mesh_skipped[MESH_SKIPPED_COUNT];
	unsigned long mesh_untextured;
	unsigned long mesh_lit;                /* mesh parts drawn under the lightmap */
	/* (build 85) mesh parts drawn with their material's detail map, with its sheen */
	unsigned long detail_draws, detail2_draws, sheen_draws, glow_draws;
	unsigned long camo_draws, camo_copies;   /* cloaked meshes, and the copies of the picture for them */
	/* (mpvis: h3_objlight.py) object parts drawn under their own light, without one, and their lights (thousandths;
	the darkest plus one, 0: none yet) */
	unsigned long object_lit, object_unlit, object_light_sum[3], object_light_low, object_light_high;
	/* (h3_fpshade) object parts shaded by the way their surfaces face, and the first-person ones of them; one first-
	person part's light, its boost by the game's minimum and the shading's darkest and brightest over the six axes
	(thousandths), for the statistics line */
	unsigned long object_shaded, object_shaded_fp, fp_seen;
	unsigned long object_specular, object_mirrors;   /* those with a specular, and with a cube map in it */
	unsigned long fp_light[3], fp_boost, fp_low, fp_high;
	unsigned long lit_frame, lit_last;     /* of them, in this frame and in the one before */
	unsigned long mesh_reported;       /* a bit a reason */
	unsigned long emblems;             /* of the screen draws */
	float material_scale[XR_GAME_MATERIALS_COUNT];
	int material_scale_set;
	unsigned long frame_draws;         /* in this frame */
	int shown;                         /* the display shows the game's frames */
	/* the view and projection the game last set up (xr_game_set_view_projection) */
	float view_projection[16];
	int view_projection_set;
	/* (build 86) the level's decorators drawn: groups and copies, since the last statistics line */
	unsigned long decorator_groups, decorator_copies, decorator_culled;
} game;

void xr_game_set_view_projection(const float *matrix)
{
	if (!matrix)
		return;
	memcpy(game.view_projection, matrix, sizeof(game.view_projection));
	game.view_projection_set = 1;
}

static void log_untextured(void);
/* (mpvis: h3_objlight.py) objects under the level's light where they stand (HALO3_XBOX_OBJECT_LIGHT: 1 unless set; 0:
every object under one light, 0.8, as before) */
static int object_light_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_OBJECT_LIGHT");

		enabled = text && text[0] == '0' ? 0 : 1;
	}
	return enabled;
}
#define OBJECT_LIGHT_FLOOR 0.12f
/* (h3_fpshade) which objects are shaded by the way their surfaces face (HALO3_XBOX_OBJECT_SHADING): 0 none, 1 the
first-person weapon and arms, 2 every object (the default since the night render agent, 2026-12-03: Spartans and
vehicles) */
static int object_shading(void)
{
	static int mode = -1;

	if (mode < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_OBJECT_SHADING");

		mode = text && text[0] >= '0' && text[0] <= '2' ? text[0] - '0' : 2;
		xr_log("game: object shading %d (HALO3_XBOX_OBJECT_SHADING: 0 none, 1 first person, 2 every object)", mode);
	}
	return mode;
}

/* (h3_fpshade) Shading. The light the game works out for an object (s_geometry_sample) is a spherical harmonic
function of the direction a surface faces: nine coefficients a colour, whose first, the constant term, is what
object_light holds (as a lightmap texel would). The game's own evaluation for a surface's normal is
sh_reconstruct_order_3 (spherical_harmonics.cpp, which geometry_sampling.cpp lights surfaces with):

	E(n) = 0.282095 s0 + 0.325735 (-x s3 - y s1 + z s2) + 0.273137 (xy s4 - yz s5 - xz s7)
	       + 0.078848 (3zz - 1) s6 + 0.136568 (xx - yy) s8

The shaded programs (xr_mesh_shaded.vp, xr_mesh_skinned_shaded.vp) take E(n) / (0.282095 s0), the surface's light
over the constant term's, as three dot products a colour, and multiply the part's colour by its square root (about
the display's gamma, as object_light's ^ (1 / 2.2)). Constants (xr_internal.h, XR_MESH_CONSTANT_SHADE on):
	0: the largest the ratio may be, 0, 0, 0
	1: 2, -1, 1, the smallest the ratio may be (the normal's bytes as 0 to 1 to -1 to 1; a one; the floor)
	2 to 4: red, green, blue: (-a s3, -a s1, a s2) with a = 0.325735 / E0, for the normal
	5 to 7: (b s4, -b s5, -b s7), b = 0.273137 / E0, for (xy, yz, xz)
	8 to 10: (c s8, -c s8, 3 d s6, 1 - d s6), c = 0.136568 / E0, d = 0.078848 / E0, for (xx, yy, zz, 1)
Returns 0 when the constant term is too small to divide by (no shading then). */
#define SHADE_FLOOR 0.15f
#define SHADE_CEILING 3.0f
static void shade_set4(float *out, float x, float y, float z, float w)
{
	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

static int shade_constants(const float sh[3][9], float constants[XR_MESH_SHADE_CONSTANTS][4])
{
	int channel;

	shade_set4(constants[0], SHADE_CEILING, 0.0f, 0.0f, 0.0f);
	shade_set4(constants[1], 2.0f, -1.0f, 1.0f, SHADE_FLOOR);
	for (channel = 0; channel < 3; channel++)
	{
		const float *s = sh[channel];
		const float e0 = 0.282095f * s[0];
		float a, b, c, d;

		if (!(e0 > 1.0e-6f) || !(e0 < 1.0e9f))
			return 0;
		a = 0.325735271f / e0;
		b = 0.273136914f / e0;
		c = 0.136568457f / e0;
		d = 0.0788479745f / e0;
		shade_set4(constants[2 + channel], -a * s[3], -a * s[1], a * s[2], 0.0f);
		shade_set4(constants[5 + channel], b * s[4], -b * s[5], -b * s[7], 0.0f);
		shade_set4(constants[8 + channel], c * s[8], -c * s[8], 3.0f * d * s[6], 1.0f - d * s[6]);
	}
	return 1;
}

/* the ratio above for a unit normal, on the processor (the statistics line's darkest and brightest of the axes) */
static float shade_ratio(const float constants[XR_MESH_SHADE_CONSTANTS][4], int channel, float x, float y, float z)
{
	const float *l = constants[2 + channel], *q = constants[5 + channel], *s = constants[8 + channel];
	float f = l[0] * x + l[1] * y + l[2] * z + q[0] * x * y + q[1] * y * z + q[2] * x * z +
		s[0] * x * x + s[1] * y * y + s[2] * z * z + s[3];

	return f < SHADE_FLOOR ? SHADE_FLOOR : f > SHADE_CEILING ? SHADE_CEILING : f;
}

/* The specular of a shaded object. The Xbox 360's shaders add two things to a surface that ours did without: the
light's own highlight, and the level's cube map where the surface mirrors it, times the material's colours for them
(render_mesh.cpp's hook works those out: mirror, highlight). Both are light, so they come times the object's light, as
its colour does; `half` is that product for a white surface, halved because the combiners double it
(xr_state_combine_specular). The highlight is of the direction most of the object's light comes from, as strong as the
light on a surface that faces it, and less the less the light has a direction. REFLECTION_GAIN: 4 ^ 0.8, what
h3x_cubes.py divided the cube maps by. */
#define REFLECTION_GAIN 3.03143f

static void object_specular(const struct xr_game_mesh *source, struct xr_mesh *mesh, const float half[3])
{
	const float *sh = source->object_sh[1];   /* (green, the most of the luminance) */
	float direction[3] = { -sh[3], -sh[1], sh[2] }, length, faced;
	int channel, view;

	if (!mesh->texture)
		return;
	length = xr_sqrtf(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
	/* (the base map's alpha: one where its texture lost it, the mask's mean then in the colours: render_mesh.cpp) */
	mesh->specular_mask = source->sheen_mask != 0;
	faced = 0.0f;
	if (length > 1.0e-6f)
	{
		/* (1.732 s0: the most the three can be together, a light from one point) */
		const float share = length / (1.732f * sh[0]);

		for (channel = 0; channel < 3; channel++)
			mesh->light_direction[channel] = direction[channel] / length;
		faced = (share < 1.0f ? share : 1.0f) * xr_sqrtf(shade_ratio((const float (*)[4])mesh->shade_constants, 1,
			mesh->light_direction[0], mesh->light_direction[1], mesh->light_direction[2]));
	}
	mesh->cube = xr_cube_find(source->cube_bsp, source->cube_image);
	mesh->highlight_power = source->highlight_power;
	mesh->slant = source->slant;
	for (channel = 0; channel < 3; channel++)
	{
		mesh->highlight[channel] = source->highlight[channel] * half[channel] * faced;
		for (view = 0; mesh->cube && view < 3; view++)
			mesh->reflection[view][channel] = source->mirror[view][channel] * half[channel] * REFLECTION_GAIN;
		if (mesh->highlight[channel] > 0.0f || mesh->reflection[2][channel] > 0.0f)
			mesh->specular = 1;
	}
	game.object_specular += mesh->specular;
	game.object_mirrors += mesh->specular && mesh->cube;
}
/* (h3_terrain.py) */
static int terrain_mode(void);
static int terrain_layers_now(void);

void xr_game_frame_begin(void)
{
	xr_frame_begin();
	if (!xr_in_frame())
		return;
	/* what the pager moved since the last frame, before any texture is asked for */
	xr_bitmap_frame_begin();
	game.lit_last = game.lit_frame;
	game.lit_frame = 0;
	/* The game clears its own targets through the device it thinks it has;
	ours is one buffer, cleared once: black, the depth to far, stencil 0. */
	xr_clear(XR_CLEAR_COLOR | XR_CLEAR_DEPTH | XR_CLEAR_STENCIL, 0xFF000000UL, 1.0f, 0);
}

/* the pace's lines for the screen (port/xbox/src/nx_pace.c), or NULL */
const char *xbox_pace_overlay(void);
/* LIVE UI: the SlopBox Live screen and its notes (xr_liveui.c) */
void xr_liveui_draw(void);
int xr_liveui_print(float x, float y, unsigned long color, const char *lines);

void xr_game_frame_end(void)
{
	if (!xr_in_frame())
		return;
	/* (h3_terrain.py) HALO3_XBOX_TERRAIN_LAYERS=2: how this frame's terrain was drawn */
	if (terrain_mode() == 2)
	{
		xr_font_print(42.0f, 434.0f, 2.0f, 0xFF000000UL, terrain_layers_now() ? "terrain: layers" : "terrain: one map");
		xr_font_print(40.0f, 432.0f, 2.0f, 0xFFFFFF40UL, terrain_layers_now() ? "terrain: layers" : "terrain: one map");
	}
	/* the frame counter (D-pad up and Y) or the pace (HALO3_XBOX_PACE_SHOW=1) over the picture, in the game's font: under
	the HUD's grenades, above its motion tracker. The stand-in font until the game's is loaded */
	{
		const char *pace = xbox_pace_overlay();

		if (pace && !xr_liveui_print(40.0f, 112.0f, 0xFFFFFF40UL, pace))
		{
			xr_font_print(42.0f, 34.0f, 2.0f, 0xFF000000UL, pace);
			xr_font_print(40.0f, 32.0f, 2.0f, 0xFFFFFF40UL, pace);
		}
	}
	/* LIVE UI: over everything */
	xr_liveui_draw();
	/* The display stays on the start-up's text console (the load's log)
	until the game draws something: its first frames, while it loads, are
	empty. From the first frame with a draw in it the display shows the
	game's frames; a crash report puts the console back by itself. */
	if (!game.shown && game.frame_draws)
	{
		game.shown = 1;
		xr_log("game: the first frame with draws (%lu): the display shows the game's frames from here", game.frame_draws);
		nx_gpu_show_frames();
	}
	game.frame_draws = 0;
	xr_frame_end();
	if (xr_frame_count() % 600 == 0)
	{
		unsigned long mesh_draws, mesh_indices, mesh_refused;

		xr_mesh_statistics(&mesh_draws, &mesh_indices, &mesh_refused);
		xr_log("game: %lu screen draws (%lu emblems) and %lu without their texture in the last 600 frames", game.draws,
			game.emblems, game.skipped);
		game.emblems = 0;
		/* (two lines: the log's line is 256 characters) */
		xr_log("game: %lu mesh parts drawn (%lu indices), %lu of them grey for want of their texture", mesh_draws,
			mesh_indices, game.mesh_untextured);
		xr_log("game: %lu mesh parts under the lightmap; %lu with their detail map (%lu with two), %lu with their sheen; "
			"%lu glows, %lu cloaked over %lu copies of the picture", game.mesh_lit, game.detail_draws, game.detail2_draws,
			game.sheen_draws, game.glow_draws, game.camo_draws, game.camo_copies);
		game.mesh_lit = game.detail_draws = game.detail2_draws = game.sheen_draws = game.glow_draws = 0;
		game.camo_draws = game.camo_copies = 0;
		if (game.decorator_groups)
			xr_log("game: decorators: %lu groups, %lu copies drawn, %lu out of view", game.decorator_groups,
				game.decorator_copies, game.decorator_culled);
		game.decorator_groups = game.decorator_copies = game.decorator_culled = 0;
		if (game.object_lit || game.object_unlit)
			xr_log("game: object light: %lu object parts under their own light (mean %lu %lu %lu, darkest %lu, brightest %lu "
				"thousandths), %lu under the constant%s", game.object_lit,
				game.object_lit ? game.object_light_sum[0] / game.object_lit : 0UL,
				game.object_lit ? game.object_light_sum[1] / game.object_lit : 0UL,
				game.object_lit ? game.object_light_sum[2] / game.object_lit : 0UL,
				game.object_light_low ? game.object_light_low - 1 : 0UL, game.object_light_high, game.object_unlit,
				object_light_enabled() ? "" : " (HALO3_XBOX_OBJECT_LIGHT=0)");
		/* (h3_fpshade) */
		{
			unsigned long shaded_draws, refused;

			xr_mesh_shade_statistics(&shaded_draws, &refused);
			xr_log("game: shading: %lu object parts asked (%lu first person), %lu drawn shaded, %lu "
				"refused; %lu with a specular, %lu of them mirror a cube map", game.object_shaded,
				game.object_shaded_fp, shaded_draws, refused, game.object_specular,
				game.object_mirrors);
			if (game.fp_seen)
				xr_log("game: shading: a first-person part's light %lu %lu %lu thousandths (the game's minimum x%lu.%03lu), "
					"its surfaces from %lu to %lu thousandths of it", game.fp_light[0], game.fp_light[1], game.fp_light[2],
					game.fp_boost / 1000, game.fp_boost % 1000, game.fp_low, game.fp_high);
			game.object_shaded = game.object_shaded_fp = game.fp_seen = 0;
			game.object_specular = game.object_mirrors = 0;
		}
		game.object_lit = game.object_unlit = 0;
		game.object_light_sum[0] = game.object_light_sum[1] = game.object_light_sum[2] = 0;
		game.object_light_low = game.object_light_high = 0;
		/* (h3_terrain.py) */
		{
			unsigned long terrain_draws, terrain_passes, terrain_indices;

			xr_mesh_terrain_statistics(&terrain_draws, &terrain_passes, &terrain_indices);
			xr_log("game: %lu terrain parts with their layers' weights, %lu second passes over them (%lu indices again)",
				terrain_draws, terrain_passes, terrain_indices);
		}
		if (xr_shadows_on())
		{
			unsigned long drawn, triangles, builds, dropped;

			xr_shadow_statistics(&drawn, &triangles, &builds, &dropped);
			xr_log("game: shadows: %lu parts of objects threw theirs (%lu triangles, %lu tables made), %lu left out", drawn,
				triangles, builds, dropped);
		}
		{
			unsigned long light_parts, light_triangles, light_away;

			xr_mesh_light_statistics(&light_parts, &light_triangles, &light_away);
			if (light_parts || light_away)
				xr_log("game: dynamic lights over %lu parts of the level, %lu triangles (%lu faced away)", light_parts, light_triangles,
					light_away);
		}
		xr_log("game: mesh parts not drawn: %lu vertex type, %lu primitive, %lu constants, %lu texture, %lu memory or nodes",
			game.mesh_skipped[MESH_SKIPPED_VERTEX_TYPE], game.mesh_skipped[MESH_SKIPPED_PRIMITIVE],
			game.mesh_skipped[MESH_SKIPPED_CONSTANTS], game.mesh_skipped[MESH_SKIPPED_TEXTURE],
			game.mesh_skipped[MESH_SKIPPED_MEMORY]);
		/* (the mesh unit's own count of the last is the same draws) */
		(void)mesh_refused;
		log_untextured();
		game.draws = game.skipped = 0;
		game.mesh_untextured = 0;
		memset(game.mesh_skipped, 0, sizeof(game.mesh_skipped));
	}
}

void xr_game_set_window(long x0, long y0, long x1, long y1, long screen_width, long screen_height)
{
	long width = (long)xr_screen_width(), height = (long)xr_screen_height();
	const struct xr_viewport *viewport = xr_viewport();

	if (!xr_in_frame() || screen_width <= 0 || screen_height <= 0 || x1 <= x0 || y1 <= y0)
		return;
	/* the game's pixels to the frame buffer's (the same, when the game
	draws at the frame buffer's size), rounded to whole pixels */
	xr_set_viewport((x0 * width + screen_width / 2) / screen_width, (y0 * height + screen_height / 2) / screen_height,
		(x1 * width + screen_width / 2) / screen_width, (y1 * height + screen_height / 2) / screen_height, 0.0f, 1.0f);
	/* Nothing drawn for the window lands outside it. The programs map clip space onto the viewport, and the GPU clips
	only at the surface's edges: what a view's projection puts outside its frustum (the near ground, the first person
	weapon's far side) went on into the neighbouring view of a split screen. The Xbox 360 drew each such view into a
	surface of its own size (c_player_view::setup_camera, window_type), which cut it there. With one view the window is
	the whole screen, as the scissor was. */
	xr_set_scissor(viewport->left, viewport->top, viewport->right, viewport->bottom);
}

/* (build 93) the colours of the next XR_GAME_SHADER_CHUD_SIMPLE draw: primary, secondary, highlight */
static float chud_colors[3][3], chud_fade;

void xr_game_set_chud_colors(const float colors[3][3], float fade)
{
	memcpy(chud_colors, colors, sizeof(chud_colors));
	chud_fade = fade;
}

/* the level and the two colours of the next XR_GAME_SHADER_CHUD_METER draw */
static float chud_meter_colors[2][4];
static long chud_meter_level;

void xr_game_set_chud_meter(long level, const float filled[4], const float empty[4])
{
	chud_meter_level = level;
	memcpy(chud_meter_colors[0], filled, sizeof(chud_meter_colors[0]));
	memcpy(chud_meter_colors[1], empty, sizeof(chud_meter_colors[1]));
}

static const void *emblem_foreground;
static struct xr_glow_setup emblem_stages;

void xr_game_set_emblem(const void *foreground_header, const float colors[3][3], long flags)
{
	emblem_foreground = foreground_header;
	xr_emblem_setup(colors, flags, &emblem_stages);
}

void xr_game_draw_screen(long primitive, const void *vertices, long vertex_count, const void *texture_header,
	long blend_mode, long filter_mode, long address_mode, long shader)
{
	struct xr_2d_state state;
	int kind;

	if (!xr_in_frame() || !vertices || vertex_count <= 0)
		return;
	switch (primitive)
	{
	case XR_GAME_TRIANGLE_LIST: kind = XR_TRIANGLES; break;
	case XR_GAME_TRIANGLE_FAN: kind = XR_TRIANGLE_FAN; break;
	case XR_GAME_TRIANGLE_STRIP: kind = XR_TRIANGLE_STRIP; break;
	case XR_GAME_QUAD_LIST: kind = XR_QUADS; break;
	default: return;
	}
	xr_2d_state_default(&state);
	/* Every screen draw of the game's has a texture (a plain colour is the
	rasterizer globals' white texture times the vertex colour). One whose
	texture is not there (none recorded, not paged in yet, of a kind not
	drawn, no room in the cache) is left out: its vertices' colour alone
	would be a solid block where a picture belongs, or over the whole
	screen. */
	if (texture_header && texture_header != (const void *)-1)
		state.texture = xr_bitmap_texture(texture_header);
	if (!state.texture)
	{
		game.skipped++;
		return;
	}
	state.blend = blend_mode >= 0 && blend_mode < XR_BLEND_COUNT ? (int)blend_mode : XR_BLEND_OPAQUE;
	/* the game's filter modes: 0 trilinear, 1 point, 2 bilinear, 3 to 6
	anisotropic (drawn trilinear), 7 bilinear */
	state.filter = filter_mode == 1 ? XR_FILTER_POINT : filter_mode == 2 || filter_mode == 7 ? XR_FILTER_LINEAR :
		XR_FILTER_TRILINEAR;
	/* its address modes: 0 wrap, 1 clamp, 2 mirror, 3 border */
	state.address_u = state.address_v = address_mode == 0 ? XR_ADDRESS_WRAP : address_mode == 2 ? XR_ADDRESS_MIRROR :
		address_mode == 3 ? XR_ADDRESS_BORDER : XR_ADDRESS_CLAMP;
	if (shader == XR_GAME_SHADER_EMBLEM)
	{
		if (emblem_foreground && emblem_foreground != (const void *)-1)
			state.second = xr_bitmap_texture(emblem_foreground);
		if (!state.second)
		{
			game.skipped++;
			return;
		}
		state.stages = &emblem_stages;
		game.emblems++;
		if (state.blend == XR_BLEND_ALPHA)
			state.blend = XR_BLEND_PREMULTIPLIED_ALPHA;
	}
	/* (build 93) XR_GAME_SHADER_CHUD_SIMPLE: the HUD's chud_simple, its three colours the stages' constants. An
	alpha-only texture whose colour the header makes 0 (black on the Xbox 360, white as the NV2A's A8) has green and
	blue 0 there: the secondary colour alone */
	state.combine = shader == XR_GAME_SHADER_TEXTURE_ALPHA ? XR_COMBINE_ALPHA_TEXTURE :
		shader == XR_GAME_SHADER_CHUD_SIMPLE ? XR_COMBINE_CHUD_SIMPLE :
		shader == XR_GAME_SHADER_CHUD_METER ? XR_COMBINE_CHUD_METER : XR_COMBINE_MODULATE;
	if (state.combine == XR_COMBINE_CHUD_METER)
		xr_state_combine_chud_meter(chud_meter_level, chud_meter_colors[0], chud_meter_colors[1]);
	if (state.combine == XR_COMBINE_CHUD_SIMPLE)
	{
		float colors[3][3];
		int channel;

		for (channel = 0; channel < 3; channel++)
		{
			colors[0][channel] = state.texture->black ? chud_colors[1][channel] : chud_colors[0][channel];
			colors[1][channel] = chud_colors[1][channel];
			colors[2][channel] = state.texture->black ? 0.0f : chud_colors[2][channel];
		}
		xr_state_combine_chud_colors(colors, state.texture->black ? 0.0f : chud_fade);
	}
	/* a texture whose colour is 0 (the menus' dimming panels): black, however the vertices are tinted */
	if (state.combine == XR_COMBINE_MODULATE && state.texture->black)
		state.combine = XR_COMBINE_BLACK;
	state.space = XR_SPACE_CLIP;
	game.draws++;
	game.frame_draws++;
	xr_2d_draw(&state, kind, vertices, (unsigned long)vertex_count);
}

/* (xr_game.h) the view's exposure as the display shows it: on lit surfaces, over what their light was baked at; on glows;
on what nothing lights (particles, water, what is added to the frame); and on the sky, whose two colours are those of an
exposure of half a stop, about what the levels' open places have */
#define SKY_STOPS 0.5f
static float shot_light = 1.0f, shot_glow = 1.0f, view_light = 1.0f, sky_light = 1.0f;

/* ---------- the sky's stand-in */

static unsigned long sky_color(const char *name, unsigned long fallback)
{
	const char *text = port_xbox_getenv(name);
	char *end;
	unsigned long value;

	if (!text || !*text)
		return fallback;
	value = strtoul(text, &end, 16);
	return end != text ? (value & 0xFFFFFFUL) : fallback;
}

/* (build 87) the dome behind the air, a level at a time. On the Xbox 360 a level's sky dome is a mesh with a constant
colour lit by the sky's own light, seen through the atmosphere; the console paints the gradient in its place, and the
air (xr_fog_sky) over it. Fitted to the original's pictures of High Ground: its sky, (122 141 173) about 23 degrees up,
where the formula lets 45% of the dome through, wants the dome (82 108 160) there: a gradient from 324d87 overhead to
5f78aa at the horizon. Levels without an entry keep the old colours; the settings (HALO3_XBOX_SKY_ZENITH, _HORIZON)
override both. (The haze had fitted factors here too: they made up for an exposure counted 0.8 stops short.) */
static const struct sky_dome
{
	const char *map;
	unsigned long zenith, horizon;
} sky_domes[] =
{
	{ "deadlock", 0x324D87UL, 0x5F78AAUL },
	{ "shrine", 0xB9AF8DUL, 0xB9AF8DUL },
};
static const struct sky_dome *sky_dome_now;
static unsigned long sky_map_changes;

void xr_game_set_map(const char *name)
{
	unsigned long index;

	sky_dome_now = NULL;
	sky_map_changes++;
	xr_shadows_chosen();
	for (index = 0; name && index < sizeof(sky_domes) / sizeof(sky_domes[0]); index++)
	{
		if (strncmp(name, sky_domes[index].map, 32) == 0)
		{
			sky_dome_now = &sky_domes[index];
			xr_log("game: %s's sky dome: %06lx overhead, %06lx at the horizon", name, sky_dome_now->zenith,
				sky_dome_now->horizon);
		}
	}
}

/* (build 87) the sky's colours (0xRRGGBB) for the gradient and the water (xr_water.c): the settings
(HALO3_XBOX_SKY_ZENITH, _HORIZON), read once, where set; else the level's dome; else the old defaults. And a count
that changes with the map, for whoever keeps them */
static unsigned long zenith_setting = 0xFFFFFFFFUL, horizon_setting = 0xFFFFFFFFUL;

void xr_game_sky_colors(unsigned long *zenith, unsigned long *horizon)
{
	static int settings_read;

	if (!settings_read)
	{
		settings_read = 1;
		zenith_setting = sky_color("HALO3_XBOX_SKY_ZENITH", 0xFFFFFFFFUL);
		horizon_setting = sky_color("HALO3_XBOX_SKY_HORIZON", 0xFFFFFFFFUL);
	}
	*zenith = zenith_setting != 0xFFFFFFFFUL ? zenith_setting : sky_dome_now ? sky_dome_now->zenith : 0x2F5FA8UL;
	*horizon = horizon_setting != 0xFFFFFFFFUL ? horizon_setting : sky_dome_now ? sky_dome_now->horizon : 0xB9D2ECUL;
}

unsigned long xr_game_sky_changes(void)
{
	return sky_map_changes;
}

int xr_game_sky_is_gradient(void)
{
	static int answer = -1;

	if (answer < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_SKY");

		answer = !(text && text[0] == 'm');
	}
	return answer;
}

/* (build 84) the camera the sky is painted for (render_objects.cpp, c_player_view::render): its forward, up and right
vectors and the tangents of half its view across and up */
static struct
{
	int set;
	float forward[3], up[3], right[3];
	float tan_x, tan_y;
} sky_camera;

#define SKY_COLUMNS 9
#define SKY_ROWS 7

void xr_game_sky_camera(const float *forward, const float *up, float vertical_field_of_view, float aspect)
{
	float half;

	sky_camera.set = 0;
	/* (radians; degrees taken too) */
	if (vertical_field_of_view >= 3.1f && vertical_field_of_view < 179.0f)
		vertical_field_of_view *= 0.0174532925f;
	if (!forward || !up || !(vertical_field_of_view > 0.01f && vertical_field_of_view < 3.1f) || !(aspect > 0.1f))
		return;
	memcpy(sky_camera.forward, forward, sizeof(sky_camera.forward));
	memcpy(sky_camera.up, up, sizeof(sky_camera.up));
	/* right = forward x up (the game's left is up x forward) */
	sky_camera.right[0] = forward[1] * up[2] - forward[2] * up[1];
	sky_camera.right[1] = forward[2] * up[0] - forward[0] * up[2];
	sky_camera.right[2] = forward[0] * up[1] - forward[1] * up[0];
	half = 0.5f * vertical_field_of_view;
	sky_camera.tan_y = (float)(sin((double)half) / cos((double)half));
	sky_camera.tan_x = sky_camera.tan_y * aspect;
	sky_camera.set = 1;
}

static unsigned long exposed(unsigned long color, float light)
{
	unsigned long out = 0xFF000000UL;
	int shift;

	for (shift = 0; shift < 24; shift += 8)
	{
		const float value = (float)(color >> shift & 255UL) * light + 0.5f;

		out |= (value < 255.0f ? (unsigned long)value : 255UL) << shift;
	}
	return out;
}

/* the gradient's colour at a row of the screen (as the strip below draws it) */
static unsigned long sky_gradient_at(float y, float upper, float line, unsigned long zenith, unsigned long horizon)
{
	unsigned long color = 0xFF000000UL;
	float share;
	int channel;

	if (y <= upper || line <= upper)
		return y <= upper ? zenith : horizon;
	if (y >= line)
		return horizon;
	share = (y - upper) / (line - upper);
	for (channel = 0; channel < 3; channel++)
	{
		const float a = (float)((zenith >> (8 * channel)) & 0xFFUL), b = (float)((horizon >> (8 * channel)) & 0xFFUL);

		color |= (unsigned long)(a + (b - a) * share + 0.5f) << (8 * channel);
	}
	return color;
}

void xr_game_sky_gradient(float forward_up)
{
	static unsigned long logged_change;
	unsigned long zenith, horizon;
	const struct xr_viewport *viewport = xr_viewport();
	struct xr_2d_state state;
	struct xr_screen_vertex vertices[8];
	float left, right, top, bottom, height, line, upper;
	int count = 0;

	if (!xr_in_frame() || viewport->right <= viewport->left || viewport->bottom <= viewport->top)
		return;
	xr_game_sky_colors(&zenith, &horizon);
	zenith = exposed(zenith, sky_light);
	horizon = exposed(horizon, sky_light);
	if (logged_change != sky_map_changes + 1)
	{
		logged_change = sky_map_changes + 1;
		xr_log("game: the sky's gradient: %06lx overhead, %06lx at the horizon (%s)", zenith & 0xFFFFFFUL,
			horizon & 0xFFFFFFUL, zenith_setting != 0xFFFFFFFFUL || horizon_setting != 0xFFFFFFFFUL ? "the settings" :
			sky_dome_now ? "the level's dome" : "the default");
	}
	left = (float)viewport->left;
	right = (float)viewport->right;
	top = (float)viewport->top;
	bottom = (float)viewport->bottom;
	height = bottom - top;
	/* the horizon's line on the screen: in the middle when the camera looks level, a screen's height off for
	about 50 degrees of pitch; the gradient runs a screen and a half up from it */
	forward_up = forward_up < -1.0f ? -1.0f : forward_up > 1.0f ? 1.0f : forward_up;
	line = top + height * 0.5f + forward_up * height * 1.3f;
	upper = line - height * 1.5f;
	xr_2d_state_default(&state);
	state.space = XR_SPACE_PIXELS;
	state.blend = XR_BLEND_OPAQUE;
	/* a strip from the top of the view down: zenith above the gradient, the gradient, the horizon's colour below */
#define SKY_ROW(y_value, color_value) \
	do { \
		float row = (y_value) < top ? top : (y_value) > bottom ? bottom : (y_value); \
		vertices[count].x = left; vertices[count].y = row; vertices[count].u = 0.0f; vertices[count].v = 0.0f; \
		vertices[count].color = (color_value); count++; \
		vertices[count].x = right; vertices[count].y = row; vertices[count].u = 0.0f; vertices[count].v = 0.0f; \
		vertices[count].color = (color_value); count++; \
	} while (0)
	/* (build 84) with the level's atmosphere: a grid over the view, each vertex the gradient behind the air in its
	direction and the light the air scatters toward the eye along it (xr_fog_sky) */
	if (xr_fog_active() && sky_camera.set)
	{
		struct xr_screen_vertex grid[2 * SKY_COLUMNS];
		unsigned long colors[SKY_ROWS][SKY_COLUMNS];
		float ys[SKY_ROWS], xs[SKY_COLUMNS];
		int row, column;

		for (column = 0; column < SKY_COLUMNS; column++)
			xs[column] = left + (right - left) * (float)column / (float)(SKY_COLUMNS - 1);
		for (row = 0; row < SKY_ROWS; row++)
		{
			ys[row] = top + height * (float)row / (float)(SKY_ROWS - 1);
			for (column = 0; column < SKY_COLUMNS; column++)
			{
				/* (the screen's x and y to -1 to 1, right and up) */
				const float sx = 2.0f * (float)column / (float)(SKY_COLUMNS - 1) - 1.0f;
				const float sy = 1.0f - 2.0f * (float)row / (float)(SKY_ROWS - 1);
				float direction[3];
				int axis;

				for (axis = 0; axis < 3; axis++)
					direction[axis] = sky_camera.forward[axis] + sx * sky_camera.tan_x * sky_camera.right[axis] +
						sy * sky_camera.tan_y * sky_camera.up[axis];
				colors[row][column] = xr_fog_sky(direction, sky_gradient_at(ys[row], upper, line, zenith, horizon));
			}
		}
		for (row = 0; row + 1 < SKY_ROWS; row++)
		{
			for (column = 0; column < SKY_COLUMNS; column++)
			{
				grid[2 * column].x = xs[column];
				grid[2 * column].y = ys[row];
				grid[2 * column].u = grid[2 * column].v = 0.0f;
				grid[2 * column].color = colors[row][column];
				grid[2 * column + 1].x = xs[column];
				grid[2 * column + 1].y = ys[row + 1];
				grid[2 * column + 1].u = grid[2 * column + 1].v = 0.0f;
				grid[2 * column + 1].color = colors[row + 1][column];
			}
			xr_2d_draw(&state, XR_TRIANGLE_STRIP, grid, 2 * SKY_COLUMNS);
			game.frame_draws++;
		}
		return;
	}
	SKY_ROW(top, zenith);
	SKY_ROW(upper, zenith);
	SKY_ROW(line, horizon);
	SKY_ROW(bottom, horizon);
#undef SKY_ROW
	xr_2d_draw(&state, XR_TRIANGLE_STRIP, vertices, (unsigned long)count);
	game.frame_draws++;
}

/* ---------- the screen effect */

void xr_game_screen_bloom(float own)
{
	/* The engine adds the picture to itself at three sizes, a quarter to a sixty-fourth of its own, each blurred over some five
	texels: a glow of a few pixels, and one of most of the screen, which reaches into what stands dark before a bright sky. */
	static const unsigned short sizes[4][2] = { { 160, 120 }, { 40, 30 }, { 10, 8 }, { 5, 4 } };
	/* Two lights b (the picture's own round a place) and x add up to (x + own b) ^ (1 / 2.2) on the display. Laid over it by
	XR_BLEND_SCREEN, these parts of own b's come near that where x is b, and where it is black in the widest one's light. */
	static const float strengths[4] = { 0.0f, 0.13f, 0.0f, 0.46f };
	static struct xr_texture *pictures[4];
	const struct xr_viewport *viewport = xr_viewport();
	const long part[4] = { viewport->left, viewport->top, viewport->right, viewport->bottom };
	struct xr_2d_state state;
	int i;

	if (own < 0.3f || !xr_in_frame() || xr_scissor_empty())
		return;
	for (i = 0; i < 4; i++)
		if (!pictures[i])
			pictures[i] = xr_texture_create_evictable(sizes[i][0], sizes[i][1], 1, XR_FORMAT_A8R8G8B8, &pictures[i]);
	for (i = 0; i < 4; i++)
	{
		const long all[4] = { 0, 0, i ? sizes[i - 1][0] : 0, i ? sizes[i - 1][1] : 0 };

		if (!pictures[i])
			return;
		xr_copy_picture(pictures[i], i ? pictures[i - 1] : NULL, i ? all : part);
	}
	xr_2d_state_default(&state);
	state.space = XR_SPACE_PIXELS;
	state.blend = XR_BLEND_SCREEN;
	for (i = 0; i < 4; i++)
	{
		const unsigned long grey = (unsigned long)(strengths[i] * (float)pow(own < 1.0f ? own : 1.0f, 1.0 / 2.2) * 255.0f + 0.5f);

		if (!grey)
			continue;
		state.texture = pictures[i];
		xr_2d_rectangle(&state, (float)part[0], (float)part[1], (float)part[2], (float)part[3], 0.0f, 0.0f, 1.0f, 1.0f,
			0xFF000000UL | grey * 0x010101UL);
	}
}

/* The Xbox 360's Direct3D turned the finished picture into the television's own curve (BT.709: port/sdk/d3d/null_device.cpp),
which takes more off a dark value than off a bright one. The light of the levels was fitted without it; where one light becomes
three channels, as under a filter, it shows as a deeper colour: what the filter leaves of a channel against its strongest one,
to about this power (from 0.1 to 0.4 of the display's range, where the main menu lies; nearer 1.2 above) */
#define TELEVISION 1.4

void xr_game_screen_filter(const float *channels, const float *filter, const float *floor)
{
	static float logged[6];
	const struct xr_viewport *viewport = xr_viewport();
	struct xr_2d_state state;
	float scale, brightness, saturation, contrast, mean, strongest = 0.0f, multiply[3], subtract[3], largest = 0.0f, changed = 0.0f;
	unsigned long color;
	int channel, step;

	if (!xr_in_frame() || !channels || !filter || !floor)
		return;
	/* As rasterizer_set_hue_saturation_constants has them: the filter (0 to 1) times a brightness scale; the floor and
	the square of the brightness come off. The effect's light intensity is a boost of the camera's exposure, in stops
	(c_player_view::setup_camera_fx_parameters). All of it was done to light, before the display's curve: the frame here
	is what the display shows, so the factor is the 2.2th root of the light's.
	The contrast is a power of the luminance the filter leaves (final_composite: dot(blend, 1/3) ^ contrast / itself): of the
	picture's own, applied before it, times that of the filter's mean.
	ponytail: the effect's hue and a saturation over one are not applied; no retail level was seen to ask for them. */
	brightness = channels[5];
	saturation = 1.0f + channels[3] - channels[4];
	contrast = 1.0f + channels[6] - channels[7];
	contrast = contrast < 0.5f ? 0.5f : contrast > 2.0f ? 2.0f : contrast;
	scale = (brightness * brightness * 10.0f + 1.0f) * (float)pow(2.0, channels[0]);
	mean = 0.0f;
	for (channel = 0; channel < 3; channel++)
	{
		const float pinned = filter[channel] < 0.0f ? 0.0f : filter[channel] > 1.0f ? 1.0f : filter[channel];

		mean += scale / 3.0f * pinned;
		strongest = pinned > strongest ? pinned : strongest;
	}
	if (mean > 0.0001f)
		scale *= (float)pow(mean, contrast - 1.0f);
	for (channel = 0; channel < 3; channel++)
	{
		const float pinned = filter[channel] < 0.0f ? 0.0f : filter[channel] > 1.0f ? 1.0f : filter[channel];

		multiply[channel] = pinned > 0.0f ? (float)(pow(scale * strongest, 1.0 / 2.2) * pow(pinned / strongest, TELEVISION / 2.2)) : 0.0f;
		subtract[channel] = floor[channel] + brightness * brightness;
		if (multiply[channel] > largest)
			largest = multiply[channel];
		changed += (multiply[channel] - logged[channel]) * (multiply[channel] - logged[channel]) +
			(subtract[channel] - logged[3 + channel]) * (subtract[channel] - logged[3 + channel]);
	}
	if (changed > 0.0004f)
	{
		/* (each value in thousandths: the log has no floats) */
		xr_log("game: screen effect: the frame times (%ld %ld %ld)/1000 less (%ld %ld %ld)/1000; light intensity %ld/1000; saturation %ld/1000; contrast %ld/1000; hue %ld (not applied)",
			(long)(multiply[0] * 1000.0f), (long)(multiply[1] * 1000.0f), (long)(multiply[2] * 1000.0f),
			(long)(subtract[0] * 1000.0f), (long)(subtract[1] * 1000.0f), (long)(subtract[2] * 1000.0f),
			(long)(channels[0] * 1000.0f), (long)(saturation * 1000.0f),
			(long)(contrast * 1000.0f), (long)(channels[2] - channels[1]));
		memcpy(logged, multiply, sizeof(multiply));
		memcpy(logged + 3, subtract, sizeof(subtract));
	}
	{
		const long part[4] = { viewport->left, viewport->top, viewport->right, viewport->bottom };

		xr_grade_picture(part, saturation, contrast);
	}
	xr_2d_state_default(&state);
	state.space = XR_SPACE_PIXELS;
	/* a factor above two: the frame doubled first, as often as it takes (at most twice) */
	for (step = 0; step < 2 && largest > 2.0f; step++)
	{
		state.blend = XR_BLEND_DOUBLE_MULTIPLY;
		xr_2d_rectangle(&state, (float)viewport->left, (float)viewport->top, (float)viewport->right, (float)viewport->bottom,
			0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFFUL);
		for (channel = 0; channel < 3; channel++)
			multiply[channel] *= 0.5f;
		largest *= 0.5f;
	}
	if (largest > 1.004f || multiply[0] < 0.996f || multiply[1] < 0.996f || multiply[2] < 0.996f)
	{
		/* up to one: destination times source; up to two: twice that, of half the factor */
		const float divide = largest > 1.0f ? 2.0f : 1.0f;
		unsigned long bytes[3];

		for (channel = 0; channel < 3; channel++)
		{
			float value = multiply[channel] / divide;

			value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
			bytes[channel] = (unsigned long)(value * 255.0f + 0.5f);
		}
		color = 0xFF000000UL | (bytes[0] << 16) | (bytes[1] << 8) | bytes[2];
		state.blend = largest > 1.0f ? XR_BLEND_DOUBLE_MULTIPLY : XR_BLEND_MULTIPLY;
		xr_2d_rectangle(&state, (float)viewport->left, (float)viewport->top, (float)viewport->right, (float)viewport->bottom,
			0.0f, 0.0f, 1.0f, 1.0f, color);
	}
	if (subtract[0] > 0.004f || subtract[1] > 0.004f || subtract[2] > 0.004f || subtract[0] < -0.004f || subtract[1] < -0.004f ||
		subtract[2] < -0.004f)
	{
		/* (a negative floor adds) */
		const int adds = subtract[0] + subtract[1] + subtract[2] < 0.0f;
		unsigned long bytes[3];

		for (channel = 0; channel < 3; channel++)
		{
			float value = adds ? -subtract[channel] : subtract[channel];

			value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
			bytes[channel] = (unsigned long)(value * 255.0f + 0.5f);
		}
		color = 0xFF000000UL | (bytes[0] << 16) | (bytes[1] << 8) | bytes[2];
		state.blend = adds ? XR_BLEND_ADDITIVE : XR_BLEND_SUBTRACT;
		xr_2d_rectangle(&state, (float)viewport->left, (float)viewport->top, (float)viewport->right, (float)viewport->bottom,
			0.0f, 0.0f, 1.0f, 1.0f, color);
	}
}

/* ---------- meshes */

void xr_game_set_material_scale(long family, float scale)
{
	int index;

	if (!game.material_scale_set)
	{
		for (index = 0; index < XR_GAME_MATERIALS_COUNT; index++)
			game.material_scale[index] = 1.0f;
		game.material_scale_set = 1;
	}
	if (family < 0 || family >= XR_GAME_MATERIALS_COUNT)
		return;
	if (scale < 0.0f)
		scale = 0.0f;
	if (scale > 2.0f)
		scale = 2.0f;
	game.material_scale[family] = scale;
}

/* The surfaces drawn grey, or left out, for want of a texture: which materials, and why (the hook's state of its
search for the diffuse map; from 10 up, 10 + xr_bitmap_texture_missing's answer for a header that was found), with
the header's format. The most frequent are logged with the statistics. */
#define UNTEXTURED_COUNT 96
static struct
{
	long material;
	unsigned long reason, format, count;
} untextured[UNTEXTURED_COUNT];

static void note_untextured(const struct xr_game_mesh *source)
{
	unsigned long reason = (unsigned long)source->texture_state, format = 0;
	int index;

	if (source->texture_header && source->texture_header != (const void *)-1)
		reason = 10 + (unsigned long)xr_bitmap_texture_missing(source->texture_header, &format);
	for (index = 0; index < UNTEXTURED_COUNT; index++)
	{
		if (untextured[index].count && untextured[index].material == source->material && untextured[index].reason == reason)
		{
			untextured[index].count++;
			return;
		}
		if (!untextured[index].count)
		{
			untextured[index].material = source->material;
			untextured[index].reason = reason;
			untextured[index].format = format;
			untextured[index].count = 1;
			return;
		}
	}
}

static void log_untextured(void)
{
	int line, index;

	for (line = 0; line < 20; line++)
	{
		int best = -1;

		for (index = 0; index < UNTEXTURED_COUNT; index++)
			if (untextured[index].count && (best < 0 || untextured[index].count > untextured[best].count))
				best = index;
		if (best < 0)
			break;
		xr_log("game: untextured: material %08lx reason %lu format %08lx x%lu", (unsigned long)untextured[best].material,
			untextured[best].reason, untextured[best].format, untextured[best].count);
		untextured[best].count = 0;
	}
	memset(untextured, 0, sizeof(untextured));
}

static void mesh_skipped(int reason, const char *what, long number)
{
	game.mesh_skipped[reason]++;
	if (!(game.mesh_reported & (1UL << reason)))
	{
		game.mesh_reported |= 1UL << reason;
		xr_log("game: a mesh part is not drawn: %s (%ld); others like it are only counted", what, number);
	}
}

static int address_of(long mode)
{
	/* the game's e_sampler_address_mode */
	return mode == 0 ? XR_ADDRESS_WRAP : mode == 2 ? XR_ADDRESS_MIRROR : mode == 3 ? XR_ADDRESS_BORDER : XR_ADDRESS_CLAMP;
}

/* How bright a lit level is drawn (HALO3_XBOX_LIGHT_GAIN, 1.8 unless set): the Xbox 360 drew a level under a sun
several times "one" and an exposure; the baked lightmap's texels stop at one, so the gain stands in for both. The
converter chooses the lightmap's own strength with this gain in mind (converter/recipes.py, _LIGHT). The combiner
doubles and the colour stops at one, so the most a surface gets is twice its texture times its light. */
static float light_gain(void)
{
	static float gain = -1.0f;

	if (gain < 0.0f)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_LIGHT_GAIN");
		double value = text && *text ? strtod(text, NULL) : 1.8;

		gain = value < 0.25 ? 0.25f : value > 4.0 ? 4.0f : (float)value;
	}
	return gain;
}


void xr_game_shot_exposure(float stops, const float view[2])
{
	static float last[3], logged;
	const float glow = view ? view[1] : stops * 0.3f, own = view ? view[0] : 0.0f;

	if (stops == last[0] && own == last[1] && glow == last[2])
		return;
	last[0] = stops;
	last[1] = own;
	last[2] = glow;
	shot_light = (float)pow(2.0, stops / 2.2);
	shot_glow = (float)pow(2.0, glow / 2.2);
	view_light = view ? (float)pow(2.0, own / 2.2) : shot_light;
	sky_light = view ? (float)pow(2.0, (own - SKY_STOPS) / 2.2) : shot_light;
	if (!xr_game_camera_drawing() && (stops - logged > 0.5f || logged - stops > 0.5f))
	{
		logged = stops;
		xr_log("game: the view's exposure: %ld/1000 stops, %ld over the light's own; the light times %ld/1000, the glows %ld, "
			"the unlit %ld, the sky %ld", (long)(own * 1000.0f), (long)(stops * 1000.0f), (long)(shot_light * 1000.0f),
			(long)(shot_glow * 1000.0f), (long)(view_light * 1000.0f), (long)(sky_light * 1000.0f));
	}
}

int xr_game_light(const float position[3], const float color[3], float half, const float ahead[3], float slope)
{
	struct xr_light *light = &xr_lights[xr_light_count];
	int axis, k;

	if (!position)
		return xr_light_count = 0;
	if (xr_light_count >= XR_LIGHTS || !(half > 0.0f))
		return 0;
	/* (exp(-x x) is a half at 0.8326) */
	light->reach = half / 0.8326f;
	light->cone = slope > 0.0f;
	for (axis = 0; axis < 3; axis++)
	{
		light->position[axis] = position[axis];
		light->color[axis] = color[axis] > 0.0f ? 0.5f * view_light * (float)pow(color[axis], 1.0 / 2.2) : 0.0f;
		light->color[axis] = light->color[axis] < 1.0f ? light->color[axis] : 1.0f;
	}
	if (light->cone)
	{
		/* two directions across the axis: the world's axis furthest from it times it, and the two's product */
		const float *a = ahead;
		float length;

		k = (a[0] < 0.0f ? -a[0] : a[0]) < (a[1] < 0.0f ? -a[1] : a[1]) ? 0 : 1;
		k = (a[2] < 0.0f ? -a[2] : a[2]) < (a[k] < 0.0f ? -a[k] : a[k]) ? 2 : k;
		for (axis = 0; axis < 3; axis++)
			light->side[0][axis] = axis == k ? 0.0f : axis == (k + 1) % 3 ? -a[(k + 2) % 3] : a[(k + 1) % 3];
		length = (float)sqrt(light->side[0][0] * light->side[0][0] + light->side[0][1] * light->side[0][1] +
			light->side[0][2] * light->side[0][2]);
		if (!(length > 0.0f))
			return 0;
		for (axis = 0; axis < 3; axis++)
		{
			light->ahead[axis] = a[axis];
			light->side[0][axis] /= length;
		}
		for (axis = 0; axis < 3; axis++)
			light->side[1][axis] = a[(axis + 1) % 3] * light->side[0][(axis + 2) % 3] - a[(axis + 2) % 3] * light->side[0][(axis + 1) % 3];
		light->narrow = 0.25f * 0.8326f / slope;
	}
	xr_light_count++;
	return 1;
}

float xr_game_view_light(void)
{
	return view_light;
}

float xr_game_gain_exposure(void)
{
	static float exposure;

	if (exposure <= 0.0f)
		exposure = (float)pow(light_gain(), 2.2);
	return exposure;
}

static int lightmaps_enabled(void)
{
	static int enabled = -1;

	if (enabled < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_LIGHTMAP");

		enabled = !(text && text[0] == '0');
	}
	return enabled;
}

/* HALO3_XBOX_MESH_DEBUG=1: each skinned vertex buffer the game draws, once: its size, the nodes it was given, the
highest node number its vertices name, how many vertices' weights do not add up to one, and its first vertex. */
static void skinned_debug(const struct xr_game_mesh *source)
{
	static int enabled = -1;
	static const void *seen[160];
	static int seen_count;
	const unsigned char *vertex;
	unsigned long node_offset, weight_offset, index, highest = 0, uneven = 0, zero = 0;
	int entry;

	if (enabled < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_MESH_DEBUG");

		enabled = text && text[0] == '1';
	}
	if (!enabled || seen_count >= 160)
		return;
	for (entry = 0; entry < seen_count; entry++)
	{
		if (seen[entry] == (const void *)((const unsigned char *)source->vertices + (unsigned long)(source->indices - (const unsigned short *)0) % 8191))
			return;
	}
	seen[seen_count++] = (const void *)((const unsigned char *)source->vertices + (unsigned long)(source->indices - (const unsigned short *)0) % 8191);
	node_offset = source->vertex_stride < 32 ? source->vertex_stride - 8 : 24;
	weight_offset = node_offset + 4;
	if (source->vertex_stride < (long)weight_offset + 4)
		return;
	for (index = 0; index < (unsigned long)source->vertex_count; index++)
	{
		unsigned long sum = 0;
		int slot;

		vertex = (const unsigned char *)source->vertices + index * (unsigned long)source->vertex_stride;
		for (slot = 0; slot < 4; slot++)
		{
			if (vertex[weight_offset + slot] && vertex[node_offset + slot] > highest)
				highest = vertex[node_offset + slot];
			sum += vertex[weight_offset + slot];
		}
		if (sum < 250 || sum > 260)
			uneven++;
		if (!sum)
			zero++;
	}
	{
		/* (the first few vertices that blend several nodes; then where each node is: its matrix's last column) */
		char text[400];
		int length = 0, shown = 0;
		long node;

		for (index = 0; index < (unsigned long)source->vertex_count && shown < 6; index++)
		{
			vertex = (const unsigned char *)source->vertices + index * (unsigned long)source->vertex_stride;
			if ((vertex[weight_offset] != 0) + (vertex[weight_offset + 1] != 0) + (vertex[weight_offset + 2] != 0) +
				(vertex[weight_offset + 3] != 0) < 2)
				continue;
			length += snprintf(text + length, sizeof(text) - (size_t)length, " [%u %u %u %u / %u %u %u %u]",
				vertex[node_offset], vertex[node_offset + 1], vertex[node_offset + 2], vertex[node_offset + 3],
				vertex[weight_offset], vertex[weight_offset + 1], vertex[weight_offset + 2], vertex[weight_offset + 3]);
			shown++;
		}
		if (shown)
			xr_log("game: skinned %p: blended vertices (nodes / weights):%s", source->vertices, text);
		if (source->nodes && source->node_count > 8)
		{
			for (node = 0; node < source->node_count && node < 60; node += 6)
			{
				long each;

				length = 0;
				for (each = node; each < node + 6 && each < source->node_count; each++)
				{
					const float *rows = source->nodes + each * 12;

					length += snprintf(text + length, sizeof(text) - (size_t)length, " %ld:(%ld %ld %ld)", each,
						(long)(rows[3] * 1000.0f), (long)(rows[7] * 1000.0f), (long)(rows[11] * 1000.0f));
				}
				xr_log("game: skinned %p: nodes at (thousandths)%s", source->vertices, text);
			}
		}
	}
	if (source->nodes && source->compression && source->indices && source->index_count >= 3)
	{
		/* Every triangle of this draw, skinned here as the vertex program does it (the packed position into the
		model's box, then the nodes' matrices by the weights): how many come out with a side longer than a third
		of a world unit (a metre), and the first of them. */
		unsigned long triangles = 0, long_ones = 0, bad_node = 0, bind_long = 0;
		long first_bad = -1;
		long position;
		long bad_vertex[3] = { 0, 0, 0 };
		float bad_points[3][3];
		const int strip = source->primitive_type == 5;
		const long steps = strip ? source->index_count - 2 : source->index_count / 3;

		memset(bad_points, 0, sizeof(bad_points));
		for (position = 0; position < steps; position++)
		{
			float points[3][3], models[3][3];
			long corners[3];
			int corner, degenerate = 0;

			for (corner = 0; corner < 3; corner++)
			{
				corners[corner] = source->indices[strip ? position + corner : position * 3 + corner];
				if (corners[corner] == 0xFFFF || corners[corner] >= source->vertex_count)
					degenerate = 1;
			}
			if (degenerate || corners[0] == corners[1] || corners[1] == corners[2] || corners[0] == corners[2])
				continue;
			for (corner = 0; corner < 3; corner++)
			{
				const unsigned char *v = (const unsigned char *)source->vertices + corners[corner] * (unsigned long)source->vertex_stride;
				const unsigned short *packed = (const unsigned short *)v;
				float model[3], world[3] = { 0.0f, 0.0f, 0.0f }, total = 0.0f;
				int axis, slot;

				for (axis = 0; axis < 3; axis++)
					model[axis] = (float)packed[axis] * (1.0f / 65535.0f) * source->compression[axis] + source->compression[4 + axis];
				for (slot = 0; slot < 4; slot++)
				{
					const unsigned long node = v[node_offset + slot];
					const float weight = (float)v[weight_offset + slot] * (1.0f / 255.0f);
					const float *rows;

					if (weight == 0.0f)
						continue;
					if ((long)node >= source->node_count)
					{
						bad_node++;
						continue;
					}
					rows = source->nodes + node * 12;
					total += weight;
					for (axis = 0; axis < 3; axis++)
						world[axis] += weight * (rows[axis * 4] * model[0] + rows[axis * 4 + 1] * model[1] +
							rows[axis * 4 + 2] * model[2] + rows[axis * 4 + 3]);
				}
				for (axis = 0; axis < 3; axis++)
				{
					/* (by the weights' sum, as the vertex program: the bytes add up to 255 or to 256) */
					points[corner][axis] = total > 0.0f ? world[axis] / total : world[axis];
					models[corner][axis] = model[axis];
				}
			}
			triangles++;
			/* (the same test on the model's own positions, before any node moves them) */
			for (corner = 0; corner < 3; corner++)
			{
				const float *a = models[corner], *b = models[(corner + 1) % 3];
				const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];

				if (dx * dx + dy * dy + dz * dz > 0.3f * 0.3f)
				{
					bind_long++;
					break;
				}
			}
			for (corner = 0; corner < 3; corner++)
			{
				const float *a = points[corner], *b = points[(corner + 1) % 3];
				const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];

				if (dx * dx + dy * dy + dz * dz > 0.3f * 0.3f)
				{
					long_ones++;
					if (first_bad < 0)
					{
						first_bad = position;
						memcpy(bad_vertex, corners, sizeof(bad_vertex));
						memcpy(bad_points, points, sizeof(bad_points));
					}
					break;
				}
			}
		}
		xr_log("game: skinned %p: on the processor %lu triangles, %lu with a side over 0.3, %lu weights on nodes not given; "
			"model box (thousandths) %ld %ld %ld from %ld %ld %ld",
			source->vertices, triangles, long_ones, bad_node,
			(long)(source->compression[0] * 1000.0f), (long)(source->compression[1] * 1000.0f), (long)(source->compression[2] * 1000.0f),
			(long)(source->compression[4] * 1000.0f), (long)(source->compression[5] * 1000.0f), (long)(source->compression[6] * 1000.0f));
		xr_log("game: skinned %p: %lu of them long before skinning (the model's own positions)", source->vertices, bind_long);
		if (first_bad >= 0)
		{
			int corner;

			for (corner = 0; corner < 3; corner++)
			{
				const unsigned char *v = (const unsigned char *)source->vertices + bad_vertex[corner] * (unsigned long)source->vertex_stride;

				xr_log("game: skinned %p: long triangle %ld corner %d: vertex %ld at (%ld %ld %ld), nodes %u %u %u %u weights %u %u %u %u",
					source->vertices, first_bad, corner, bad_vertex[corner],
					(long)(bad_points[corner][0] * 1000.0f), (long)(bad_points[corner][1] * 1000.0f), (long)(bad_points[corner][2] * 1000.0f),
					v[node_offset], v[node_offset + 1], v[node_offset + 2], v[node_offset + 3],
					v[weight_offset], v[weight_offset + 1], v[weight_offset + 2], v[weight_offset + 3]);
				{
					/* where the model has this corner, and where each of its nodes alone would put it */
					const unsigned short *packed = (const unsigned short *)v;
					float model[3];
					int axis, slot;

					for (axis = 0; axis < 3; axis++)
						model[axis] = (float)packed[axis] * (1.0f / 65535.0f) * source->compression[axis] + source->compression[4 + axis];
					xr_log("game: skinned %p:   corner %d in the model at (%ld %ld %ld), packed %u %u %u %u", source->vertices, corner,
						(long)(model[0] * 1000.0f), (long)(model[1] * 1000.0f), (long)(model[2] * 1000.0f),
						packed[0], packed[1], packed[2], packed[3]);
					for (slot = 0; slot < 4; slot++)
					{
						const unsigned long node = v[node_offset + slot];
						const float *rows;
						float world[3], lengths[3];

						if (!v[weight_offset + slot] || (long)node >= source->node_count)
							continue;
						rows = source->nodes + node * 12;
						for (axis = 0; axis < 3; axis++)
						{
							world[axis] = rows[axis * 4] * model[0] + rows[axis * 4 + 1] * model[1] + rows[axis * 4 + 2] * model[2] +
								rows[axis * 4 + 3];
							lengths[axis] = rows[axis * 4] * rows[axis * 4] + rows[axis * 4 + 1] * rows[axis * 4 + 1] +
								rows[axis * 4 + 2] * rows[axis * 4 + 2];
						}
						xr_log("game: skinned %p:   corner %d by node %lu alone (%ld %ld %ld); rows' squared lengths x1000 %ld %ld %ld, "
							"last column %ld %ld %ld", source->vertices, corner, node,
							(long)(world[0] * 1000.0f), (long)(world[1] * 1000.0f), (long)(world[2] * 1000.0f),
							(long)(lengths[0] * 1000.0f), (long)(lengths[1] * 1000.0f), (long)(lengths[2] * 1000.0f),
							(long)(rows[3] * 1000.0f), (long)(rows[7] * 1000.0f), (long)(rows[11] * 1000.0f));
					}
				}
			}
		}
	}
	vertex = (const unsigned char *)source->vertices;
	xr_log("game: skinned %p: %ld vertices of %ld bytes, %ld nodes given, highest named %lu, weights: %lu not one, %lu none; "
		"first vertex nodes %u %u %u %u weights %u %u %u %u; material %08lx, %ld indices",
		source->vertices, source->vertex_count, source->vertex_stride, source->node_count, highest, uneven, zero,
		vertex[node_offset], vertex[node_offset + 1], vertex[node_offset + 2], vertex[node_offset + 3],
		vertex[weight_offset], vertex[weight_offset + 1], vertex[weight_offset + 2], vertex[weight_offset + 3],
		(unsigned long)source->material, source->index_count);
}

/* ---------- (h3_terrain.py) a terrain's layers

Halo 3's terrain shader ('rmtr') mixes up to four materials by the weights of its blend map, each its base map times
its detail map, tiled at scales of its own. The console's map converter (h3x_terrain.py) bakes the mix into one
colour map (B, tint_texture) laid once over the terrain and points the "diffuse map" at one layer's own map (A), so
the console drew A * B * 4 * lightmap: the grain of that one layer over rock, grass and snow alike. The other layers'
maps are still in the map, and the hook names them (render_mesh.cpp). Now each layer has its own grain:
- the weights: the renderer's texture of the blend map (xr_bitmap_terrain_weights): up to three more layers' shares
  in red, green and blue; in alpha A's weight: the rest (A's layer, and any layer with no map to draw), and the
  layers that keep A's grain under their own (below);
- the first pass: as before by A's weight, A's mean colour by the others';
- a second pass multiplies the frame by (1 - the three shares + the sum of each share times its map over the map's
  mean colour), so that where a layer lies, the colour map (which has the colours) is times that layer's own grain.
A layer whose only map is a small one (64 texels or less: the converter keeps a terrain's detail maps at 32) and more
than twice as coarse as A keeps A's grain under it, its own map over A as the Xbox 360's detail map was over its base
map: on its own it was a blur close up (Valhalla's grass layers: 32 texels 70 times across against A's 256 40 times).
A layer's map is its base map when that has a texture and repeats (more than 1.5 times across: a map laid once over
the terrain is in the colour map already), else its detail map. A material whose second pass would cover under 8% of
its blend map keeps the one pass. Worked out once a material (and again now and then while a map it wanted has no
texture yet); HALO3_XBOX_TERRAIN_LAYERS: 0 the one map (as before), 1 the layers (the default), 2 the two in turn
every 48 frames, named on the screen (a test). */
#define TERRAIN_SETUPS 16
#define TERRAIN_SHARE_MINIMUM 0.08f
#define TERRAIN_RECHECK_FRAMES 64

/* what a setup was worked out from: the hook's fields */
struct terrain_source
{
	const void *blend, *grain, *tint;
	float blend_transform[4];
	long blend_address_mode, mask, grain_layer;
	const void *headers[4][2];
	float transforms[4][2][4];
	long address_modes[4][2], filter_modes[4][2];
};

struct terrain_setup
{
	long material;
	struct terrain_source from;
	unsigned long frame;               /* when it was worked out */
	int complete;                      /* every map it looked at had its texture (else worked out again now and then) */
	int split;                         /* the layers are drawn: the weights and a second pass */
	int count;                         /* the second pass's layers */
	int layers[3], kinds[3];           /* each one's layer (0 to 3) and map (0 its base map, 1 its detail map) */
	const void *headers[3];
	float scales[3][2];
	int filters[3], addresses[3][2];
	float factors[3][3];               /* 0.125 / the map's mean colour */
	float grain_mean[3];               /* the diffuse map's (A) */
	float shares[3];                   /* of the blend map */
	int keeps[3];                      /* the layer keeps A's grain under its own map (its map small and coarse) */
	unsigned long reported;            /* the outcome last logged */
};

static struct terrain_setup terrain_setups[TERRAIN_SETUPS];
static unsigned long terrain_next;

static int terrain_mode(void)
{
	static int mode = -1;

	if (mode < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_TERRAIN_LAYERS");

		mode = text && text[0] >= '0' && text[0] <= '2' ? text[0] - '0' : 1;
		if (mode != 1)
			xr_log("terrain: HALO3_XBOX_TERRAIN_LAYERS=%d (%s)", mode, mode ? "the layers' own maps and the one map in "
				"turn, every 48 frames" : "one map for the whole terrain, as before");
	}
	return mode;
}

static int terrain_layers_now(void)
{
	const int mode = terrain_mode();

	return mode == 1 || (mode == 2 && (xr_frame_count() / 48) % 2 == 1);
}

static void terrain_source_of(const struct xr_game_mesh *source, struct terrain_source *from)
{
	memset(from, 0, sizeof(*from));
	from->blend = source->blend_texture_header;
	from->grain = source->texture_header;
	from->tint = source->tint_texture_header;
	memcpy(from->blend_transform, source->blend_transform, sizeof(from->blend_transform));
	from->blend_address_mode = source->blend_address_mode;
	from->mask = source->terrain_layer_mask;
	from->grain_layer = source->terrain_grain_layer;
	memcpy(from->headers, source->layer_texture_header, sizeof(from->headers));
	memcpy(from->transforms, source->layer_transform, sizeof(from->transforms));
	memcpy(from->address_modes, source->layer_address_mode, sizeof(from->address_modes));
	memcpy(from->filter_modes, source->layer_filter_mode, sizeof(from->filter_modes));
}

/* (a number for the log: tenths) */
static long terrain_tenths(float value)
{
	return (long)(value * 10.0f + (value < 0.0f ? -0.5f : 0.5f));
}

static void terrain_work_out(struct terrain_setup *setup, const struct xr_game_mesh *source,
	const struct xr_texture *grain)
{
	static const char *const kind_names[2] = { "base", "detail" };
	const long grain_layer = source->terrain_grain_layer;
	const float *blend = source->blend_transform;
	/* A's texels across the terrain (its texels along u times its repeats) */
	const float grain_density = (float)(grain ? grain->width : 0) * (source->texture_transform[0] < 0.0f ?
		-source->texture_transform[0] : source->texture_transform[0]);
	float total = 0.0f;
	unsigned long outcome;
	int layer, kind, index;

	setup->split = 0;
	setup->count = 0;
	setup->complete = 1;
	setup->frame = xr_frame_count();
	/* (the first pass reads the weights at the vertex's own coordinate) */
	if (grain_layer < 0 || grain_layer > 3 || !(source->terrain_layer_mask & (1L << grain_layer)) ||
		!source->blend_texture_header || blend[0] != 1.0f || blend[1] != 1.0f || blend[2] != 0.0f || blend[3] != 0.0f ||
		!xr_texture_mean_color(grain, setup->grain_mean))
		return;
	for (layer = 0; layer < 4 && setup->count < 3; layer++)
	{
		if (layer == grain_layer || !(source->terrain_layer_mask & (1L << layer)))
			continue;
		for (kind = 0; kind < 2; kind++)
		{
			const void *header = source->layer_texture_header[layer][kind];
			const float *transform = source->layer_transform[layer][kind];
			const float across_u = transform[0] < 0.0f ? -transform[0] : transform[0];
			const float across_v = transform[1] < 0.0f ? -transform[1] : transform[1];
			const int slot = setup->count;
			struct xr_texture *texture;
			unsigned long format;
			float mean[3];
			int channel;

			/* a map laid once over the terrain is in the colour map already; the second pass's program has no
			offsets */
			if (!header || header == (const void *)-1 || (across_u > across_v ? across_u : across_v) <= 1.5f ||
				transform[2] != 0.0f || transform[3] != 0.0f)
				continue;
			texture = xr_bitmap_texture(header);
			if (!texture)
			{
				/* (a map without data now: the converter's empty ones stay so, a page may yet come) */
				if (xr_bitmap_texture_missing(header, &format) != 3)
					setup->complete = 0;
				continue;
			}
			if (texture->linear || (texture->width <= 4 && texture->height <= 4) || !xr_texture_mean_color(texture, mean))
				continue;
			setup->layers[slot] = layer;
			setup->kinds[slot] = kind;
			setup->headers[slot] = header;
			setup->scales[slot][0] = transform[0];
			setup->scales[slot][1] = transform[1];
			setup->filters[slot] = source->layer_filter_mode[layer][kind] == 1 ? XR_FILTER_POINT :
				source->layer_filter_mode[layer][kind] == 2 ? XR_FILTER_LINEAR : XR_FILTER_TRILINEAR;
			setup->addresses[slot][0] = address_of(source->layer_address_mode[layer][kind] & 15);
			setup->addresses[slot][1] = address_of((source->layer_address_mode[layer][kind] >> 4) & 15);
			for (channel = 0; channel < 3; channel++)
			{
				const float factor = 0.125f / (mean[channel] > 0.004f ? mean[channel] : 0.004f);

				setup->factors[slot][channel] = factor > 1.0f ? 1.0f : factor;
			}
			/* A layer whose only map is a small one (the converter keeps a terrain's detail maps at 32 texels) and
			more than twice as coarse as A keeps A's grain under it: alone it was a blur close up (Valhalla's grass
			layers: 32 texels 70 times across, against A's 256 40 times); with A it is A times its own map, as the
			Xbox 360's base map times detail map was */
			setup->keeps[slot] = texture->width <= 64 && texture->height <= 64 &&
				2.0f * (float)texture->width * across_u < grain_density;
			setup->count++;
			break;
		}
	}
	if (setup->count)
	{
		int slots[3] = { -1, -1, -1 }, pass, kept;
		unsigned long keep;

		/* the weights; a layer that is next to nowhere in the blend map (under half a percent) is left to the rest
		(A's grain, as before) and the weights made again without it */
		for (pass = 0; pass < 2 && setup->count; pass++)
		{
			for (index = 0, keep = 0; index < 3; index++)
			{
				slots[index] = index < setup->count ? setup->layers[index] : -1;
				if (index < setup->count && setup->keeps[index])
					keep |= 1UL << index;
			}
			if (!xr_bitmap_terrain_weights(source->blend_texture_header, (unsigned long)source->terrain_layer_mask, slots,
				keep, (source->blend_address_mode & 15) == 0, setup->shares))
			{
				/* (no room in the texture cache now, or the blend map's page not in) */
				setup->complete = 0;
				setup->count = 0;
				break;
			}
			for (index = kept = 0; index < setup->count; index++)
			{
				if (setup->shares[index] < 0.005f)
					continue;
				setup->layers[kept] = setup->layers[index];
				setup->kinds[kept] = setup->kinds[index];
				setup->headers[kept] = setup->headers[index];
				memcpy(setup->scales[kept], setup->scales[index], sizeof(setup->scales[kept]));
				setup->filters[kept] = setup->filters[index];
				memcpy(setup->addresses[kept], setup->addresses[index], sizeof(setup->addresses[kept]));
				memcpy(setup->factors[kept], setup->factors[index], sizeof(setup->factors[kept]));
				setup->shares[kept] = setup->shares[index];
				setup->keeps[kept] = setup->keeps[index];
				kept++;
			}
			if (kept == setup->count)
				break;
			setup->count = kept;
		}
		for (index = 0; index < setup->count; index++)
			total += setup->shares[index];
		setup->split = setup->count && total >= TERRAIN_SHARE_MINIMUM;
	}
	/* the outcome, once (a material's setup may be worked out again) */
	outcome = 1 + (unsigned long)setup->split + 2UL * (unsigned long)setup->count;
	for (index = 0; index < setup->count; index++)
		outcome = outcome * 16 + (unsigned long)(setup->layers[index] * 4 + setup->kinds[index] * 2 + setup->keeps[index]);
	if (outcome == setup->reported || (!setup->complete && !setup->count))
		return;
	setup->reported = outcome;
	xr_log("terrain: material %08lx: %s; the diffuse map is layer %ld's, mean %ld %ld %ld of 255", (unsigned long)
		source->material, setup->split ? "each layer its own map" : setup->count ? "one map (the others cover under 8%)" :
		"one map (no other layer has one to draw)", grain_layer, (long)(setup->grain_mean[0] * 255.0f + 0.5f),
		(long)(setup->grain_mean[1] * 255.0f + 0.5f), (long)(setup->grain_mean[2] * 255.0f + 0.5f));
	for (index = 0; index < setup->count; index++)
		xr_log("terrain:   layer %d: its %s map (%p%s), repeats %ld.%ld x %ld.%ld, factor %ld %ld %ld of 255; %ld.%ld%% of "
			"the blend map", setup->layers[index], kind_names[setup->kinds[index]], setup->headers[index],
			setup->keeps[index] ? ", over A's grain" : "",
			terrain_tenths(setup->scales[index][0]) / 10, terrain_tenths(setup->scales[index][0]) % 10,
			terrain_tenths(setup->scales[index][1]) / 10, terrain_tenths(setup->scales[index][1]) % 10,
			(long)(setup->factors[index][0] * 255.0f + 0.5f), (long)(setup->factors[index][1] * 255.0f + 0.5f),
			(long)(setup->factors[index][2] * 255.0f + 0.5f), terrain_tenths(setup->shares[index] * 100.0f) / 10,
			terrain_tenths(setup->shares[index] * 100.0f) % 10);
}

/* the layers onto a terrain part's mesh (its diffuse map and colour map are there already) */
static void terrain_layers(const struct xr_game_mesh *source, struct xr_mesh *mesh)
{
	struct terrain_source from;
	struct terrain_setup *setup = NULL;
	struct xr_texture *weights;
	float shares[3];
	int index, slots[3] = { -1, -1, -1 };
	unsigned long keep = 0;

	if (!terrain_layers_now() || !mesh->texture || !mesh->tint_texture || mesh->kind != XR_MESH_WORLD ||
		!source->blend_texture_header)
		return;
	terrain_source_of(source, &from);
	for (index = 0; index < TERRAIN_SETUPS; index++)
	{
		if (terrain_setups[index].material == source->material && !memcmp(&terrain_setups[index].from, &from, sizeof(from)))
		{
			setup = &terrain_setups[index];
			break;
		}
	}
	if (!setup)
	{
		setup = &terrain_setups[terrain_next++ % TERRAIN_SETUPS];
		memset(setup, 0, sizeof(*setup));
		setup->material = source->material;
		setup->from = from;
		terrain_work_out(setup, source, mesh->texture);
	}
	else if (!setup->complete && xr_frame_count() - setup->frame >= TERRAIN_RECHECK_FRAMES)
		terrain_work_out(setup, source, mesh->texture);
	if (!setup->split)
		return;
	for (index = 0; index < setup->count; index++)
	{
		slots[index] = setup->layers[index];
		if (setup->keeps[index])
			keep |= 1UL << index;
	}
	weights = xr_bitmap_terrain_weights(source->blend_texture_header, (unsigned long)source->terrain_layer_mask, slots,
		keep, (source->blend_address_mode & 15) == 0, shares);
	if (!weights)
		return;
	mesh->terrain_weights = weights;
	mesh->terrain_weights_address[0] = address_of(source->blend_address_mode & 15);
	mesh->terrain_weights_address[1] = address_of((source->blend_address_mode >> 4) & 15);
	mesh->terrain_weights_scale[0] = mesh->terrain_weights_scale[1] = 1.0f;
	memcpy(mesh->terrain_grain_mean, setup->grain_mean, sizeof(mesh->terrain_grain_mean));
	for (index = 0; index < setup->count; index++)
	{
		struct xr_texture *texture = xr_bitmap_texture(setup->headers[index]);

		if (!texture)
		{
			/* (a map gone from the cache for now: this part's first pass only, A where the rest is) */
			mesh->terrain_layer_count = 0;
			return;
		}
		mesh->terrain_layer_texture[index] = texture;
		mesh->terrain_layer_scale[index][0] = setup->scales[index][0];
		mesh->terrain_layer_scale[index][1] = setup->scales[index][1];
		mesh->terrain_layer_filter[index] = setup->filters[index];
		mesh->terrain_layer_address[index][0] = setup->addresses[index][0];
		mesh->terrain_layer_address[index][1] = setup->addresses[index][1];
		memcpy(mesh->terrain_layer_factor[index], setup->factors[index], sizeof(mesh->terrain_layer_factor[index]));
	}
	mesh->terrain_layer_count = setup->count;
}

static int cull_of(const struct xr_game_mesh *source)
{
	return source->cull_mode == 2 ? XR_CULL_CLOCKWISE : source->cull_mode == 6 ? XR_CULL_COUNTERCLOCKWISE : XR_CULL_NONE;
}

/* The part's glows (xr_glow.h), one over the other: the mesh's vertices and transforms are set, nothing of its material. */
static void draw_glows(const struct xr_game_mesh *source, struct xr_mesh *mesh)
{
	const float layer = xr_game_sky_layer_now();
	long index, map;

	mesh->combine = XR_COMBINE_MODULATE;
	mesh->alpha_test = -1;
	mesh->cull = layer >= 0.0f ? XR_CULL_NONE : cull_of(source);
	for (index = 0; index < source->glow_count; index++)
	{
		const struct xr_glow *glow = &source->glow[index];
		const int solid = glow->blend_mode == XR_BLEND_OPAQUE;
		const long colors = glow->kind == XR_GLOW_PLASMA || glow->kind == XR_GLOW_CHANNELS ? 9 : 3;
		float mean[3], dimmed = 1.0f, brightest = 0.0f;

		/* (nothing to add: an explosion of the menu's sky between two of them) */
		for (map = 0; map < colors; map++)
			if (glow->colors[map / 3][map % 3] > brightest)
				brightest = glow->colors[map / 3][map % 3];
		if (glow->blend_mode == XR_BLEND_ADDITIVE && brightest < 0.002f)
			continue;
		for (map = 0; map < glow->map_count; map++)
		{
			mesh->glow_maps[map] = xr_bitmap_texture(glow->header[map]);
			if (!mesh->glow_maps[map])
				break;
			mesh->glow_address[map][0] = address_of(glow->address_mode[map] & 15);
			mesh->glow_address[map][1] = address_of((glow->address_mode[map] >> 4) & 15);
			mesh->glow_filter[map] = glow->filter_mode[map] == 1 ? XR_FILTER_POINT : glow->filter_mode[map] == 2 ?
				XR_FILTER_LINEAR : XR_FILTER_TRILINEAR;
		}
		if (map < glow->map_count)
		{
			/* (one of its maps is not in yet: left out until it is) */
			struct xr_game_mesh missing = *source;

			missing.texture_header = glow->header[map];
			game.mesh_skipped[MESH_SKIPPED_TEXTURE]++;
			note_untextured(&missing);
			continue;
		}
		/* (a map of nothing but alpha is black on the Xbox 360: nothing is added) */
		for (map = 0; map < (glow->alpha_from ? glow->alpha_from : glow->map_count) && !mesh->glow_maps[map]->black; map++)
			;
		if (glow->kind == XR_GLOW_PRODUCT && !solid && map < (glow->alpha_from ? glow->alpha_from : glow->map_count))
			continue;
		/* (a fifth map, by its mean) */
		if (glow->mean_header)
		{
			const struct xr_texture *texture = xr_bitmap_texture(glow->mean_header);

			if (texture && xr_texture_mean_color(texture, mean))
				dimmed = (mean[0] + mean[1] + mean[2]) / 3.0f;
		}
		mesh->glow = glow;
		mesh->texture = mesh->glow_maps[0];
		mesh->texture_scale[0] = glow->transform[0][0];
		mesh->texture_scale[1] = glow->transform[0][1];
		mesh->texture_shift[0] = glow->transform[0][2];
		mesh->texture_shift[1] = glow->transform[0][3];
		/* (what adds light goes over the picture as the display shows the sum of two lights) */
		mesh->blend = glow->blend_mode == XR_BLEND_ADDITIVE ? XR_BLEND_SCREEN : (int)glow->blend_mode;
		mesh->glow_scale = game.material_scale[solid ? XR_GAME_MATERIALS_OPAQUE : glow->blend_mode == XR_BLEND_ADDITIVE ?
			XR_GAME_MATERIALS_ADDED : XR_GAME_MATERIALS_BLENDED] * shot_glow * dimmed * (layer >= 0.0f ? layer : 1.0f);
		mesh->depth = !source->depth_test ? XR_DEPTH_OFF : solid && source->depth_write && layer < 0.0f ? XR_DEPTH_READ_WRITE :
			XR_DEPTH_READ;
		if (xr_mesh_draw(mesh))
		{
			game.frame_draws++;
			game.glow_draws++;
		}
		else
			mesh_skipped(MESH_SKIPPED_MEMORY, "a glow whose vertices are not in memory the GPU can read, or of too many nodes",
				(long)mesh->node_count);
	}
}

/* ---------- active camouflage

The Xbox 360 copied the view's picture once, at the first cloaked thing it drew, and drew each as that copy, shifted by
the way its surfaces face (c_object_renderer::render_active_camo_object_context). So here, into a texture of the cache
(which takes the room back once nothing is cloaked): the screen's size on 128 MB, half its sides on 64 MB. The smaller one
takes the part of the view the cloaked things cover, in the screen's own pixels as far as that fits. The player's own arms
come last, in a pass of their own: while they are cloaked the view's first copy is of all of it, and they take that one
(the texture the last draws read is not written again at once: the GPU's texture cache may still hold it). */

enum { CAMO_OBJECTS = 16 };
static struct
{
	struct xr_texture *picture;
	struct xr_camo setup;
	float spheres[CAMO_OBJECTS][4];
	int objects;                       /* since the last copy; more than CAMO_OBJECTS: the whole view */
	unsigned long first_person;        /* the last frame the player's own arms were cloaked in (from 1) */
	unsigned long whole;               /* the last frame all of a view was copied in, and that view's corner */
	long whole_left, whole_top;
} camo;

void xr_game_camo_object(const float sphere[4], int first_person)
{
	if (first_person)
		camo.first_person = xr_frame_count() + 1;
	if (first_person || !(sphere[3] > 0.0f))
		camo.objects = CAMO_OBJECTS;
	if (camo.objects < CAMO_OBJECTS)
		memcpy(camo.spheres[camo.objects], sphere, sizeof(camo.spheres[0]));
	if (camo.objects <= CAMO_OBJECTS)
		camo.objects++;
}

static float dot4(const float *row, const float *point, float w)
{
	return row[0] * point[0] + row[1] * point[1] + row[2] * point[2] + row[3] * w;
}

/* the part of the window (one side of it, size pixels long) the cloaked things cover, with what their shift can reach */
static void camo_extent(const float *m, int axis, float size, float *low, float *high)
{
	const float *row = m + 4 * axis, *depth = m + 12;
	int index;

	*low = size;
	*high = 0.0f;
	for (index = 0; index < camo.objects; index++)
	{
		const float *sphere = camo.spheres[index];
		const float radius = sphere[3] * xr_sqrtf(dot4(depth, depth, 0.0f)), reach = sphere[3] * xr_sqrtf(dot4(row, row, 0.0f));
		const float w = dot4(depth, sphere, 1.0f), place = dot4(row, sphere, 1.0f);
		float from, to, margin;

		if (camo.objects > CAMO_OBJECTS || w - radius < 0.5f)
		{
			*low = 0.0f;
			*high = size;
			return;
		}
		from = (place - reach) / (place < reach ? w - radius : w + radius);
		to = (place + reach) / (place + reach > 0.0f ? w - radius : w + radius);
		margin = 2.0f + size * (axis ? 0.25f / 9.0f : 0.25f / 16.0f) / (w - radius);
		if (axis)
		{
			const float over = from;

			from = -to;
			to = -over;
		}
		from = (0.5f + 0.5f * from) * size - margin;
		to = (0.5f + 0.5f * to) * size + margin;
		if (from < *low)
			*low = from;
		if (to > *high)
			*high = to;
	}
}

/* the least part of width by height, a side, whose picture fits the cache beside its other textures (they took 160 KB of it
at most so far: 192 are left to them) */
static unsigned long picture_divisor(unsigned long width, unsigned long height)
{
	unsigned long divisor = 1;

	while (width / divisor * (height / divisor) * 4 + 192 * 1024 > xr_texture_cache_bytes() && divisor < 8)
		divisor++;
	return divisor;
}

/* ---------- the game's second camera

The Xbox 360 drew it into a texture of its own before the player's view: the Spartan on the start menu's Appearance page, the
briefings' screens, Cortana's moments in the HUD. Here it is drawn into the frame's buffer before anything else of the frame,
copied into a texture of the cache, and the buffer is cleared again. Whoever then draws the game's texture gets that one
(xr_bitmap_texture).
ponytail: no fog, water or particles in it: a level's screen that needs them has to bring them here */

static struct
{
	const void *header;
	struct xr_texture *picture;
	int drawing;
} second_camera;

int xr_game_camera_begin(const void *texture_header, long width, long height, long screen_width, long screen_height)
{
	const unsigned long divisor = picture_divisor((unsigned long)width, (unsigned long)height);

	if (!texture_header || !xr_in_frame() || xr_scissor_empty())
		return 0;
	if (!second_camera.picture)
	{
		second_camera.picture = xr_texture_create_evictable((unsigned long)width / divisor, (unsigned long)height / divisor, 1,
			XR_FORMAT_A8R8G8B8, &second_camera.picture);
		if (!second_camera.picture)
			return 0;
		xr_log("game: the second camera's picture: %lux%lu", (unsigned long)width / divisor, (unsigned long)height / divisor);
	}
	second_camera.header = texture_header;
	second_camera.drawing = 1;
	xr_game_set_window(0, 0, width, height, screen_width, screen_height);
	xr_clear(XR_CLEAR_COLOR | XR_CLEAR_DEPTH | XR_CLEAR_STENCIL, 0, 1.0f, 0);
	xr_game_atmosphere(NULL, 0, NULL, NULL, 1.0f);
	return 1;
}

void xr_game_camera_end(void)
{
	const struct xr_viewport *viewport = xr_viewport();
	const long part[4] = { viewport->left, viewport->top, viewport->right, viewport->bottom };
	struct xr_2d_state state;

	if (!second_camera.drawing)
		return;
	second_camera.drawing = 0;
	/* (the materials wrote what they liked into the alpha) */
	xr_clear(XR_CLEAR_ALPHA, 0, 1.0f, 0);
	xr_2d_state_default(&state);
	state.blend = XR_BLEND_OPAQUE;
	state.cover = 1;
	xr_2d_rectangle(&state, (float)part[0], (float)part[1], (float)part[2], (float)part[3], 0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFFUL);
	if (second_camera.picture)
		xr_copy_picture(second_camera.picture, NULL, part);
	xr_clear(XR_CLEAR_COLOR | XR_CLEAR_DEPTH | XR_CLEAR_STENCIL, 0xFF000000UL, 1.0f, 0);
}

int xr_game_camera_drawing(void)
{
	return second_camera.drawing;
}

const void *xr_game_camera_header(void)
{
	return second_camera.picture ? second_camera.header : NULL;
}

struct xr_texture *xr_game_camera_picture(const void *texture_header)
{
	return texture_header == second_camera.header ? second_camera.picture : NULL;
}

static void camo_copy(const float *view_projection)
{
	const struct xr_viewport *viewport = xr_viewport();
	const long corner[2] = { viewport->left, viewport->top };
	const long size[2] = { viewport->right - viewport->left, viewport->bottom - viewport->top };
	const unsigned long screen[2] = { xr_screen_width(), xr_screen_height() };
	const unsigned long divisor = picture_divisor(screen[0], screen[1]);
	long part[4];
	int axis;

	if (!camo.picture)
	{
		camo.picture = xr_texture_create_evictable(screen[0] / divisor, screen[1] / divisor, 1, XR_FORMAT_X8R8G8B8, &camo.picture);
		if (camo.picture)
			xr_log("game: active camouflage: the picture behind it is copied to %lux%lu", screen[0] / divisor, screen[1] / divisor);
	}
	if (!camo.picture)
		return;
	if (camo.first_person && camo.first_person >= xr_frame_count())
		camo.objects = CAMO_OBJECTS + 1;
	if (camo.objects > CAMO_OBJECTS)
	{
		camo.whole = xr_frame_count() + 1;
		camo.whole_left = viewport->left;
		camo.whole_top = viewport->top;
	}
	for (axis = 0; axis < 2; axis++)
	{
		const long side = (long)(axis ? xr_texture_height(camo.picture) : xr_texture_width(camo.picture));
		float low, high;
		long length, start;

		camo_extent(view_projection, axis, (float)size[axis], &low, &high);
		if (low < 0.0f)
			low = 0.0f;
		if (high > (float)size[axis])
			high = (float)size[axis];
		if (high < low)
			high = low = 0.0f;
		/* (the whole texture is filled: past its edge it is clamped, as the Xbox 360's was past the window's) */
		length = (long)(high - low) + 1;
		if (length < side)
			length = side;
		if (length > size[axis])
			length = size[axis];
		start = (long)((low + high - (float)length) * 0.5f);
		if (start > size[axis] - length)
			start = size[axis] - length;
		if (start < 0)
			start = 0;
		part[axis] = corner[axis] + start;
		part[2 + axis] = part[axis] + length;
		camo.setup.corner[axis] = (float)part[axis];
		camo.setup.scale[axis] = (float)side / (float)length;
	}
	xr_copy_picture(camo.picture, NULL, part);
	game.camo_copies++;
}

static void draw_camo(const struct xr_game_mesh *source, struct xr_mesh *mesh)
{
	if (camo.objects)
	{
		if (!camo.picture || camo.whole != xr_frame_count() + 1 || camo.whole_left != xr_viewport()->left ||
			camo.whole_top != xr_viewport()->top)
			camo_copy(mesh->view_projection);
		camo.objects = 0;
	}
	if (!camo.picture)
	{
		mesh_skipped(MESH_SKIPPED_MEMORY, "no room to copy the picture for active camouflage", 0);
		return;
	}
	camo.setup.picture = camo.picture;
	camo.setup.amount = source->camo < 1.0f ? source->camo : 1.0f;
	mesh->camo = &camo.setup;
	mesh->alpha_test = -1;
	mesh->blend = XR_BLEND_ALPHA;
	mesh->cull = cull_of(source);
	mesh->depth = !source->depth_test ? XR_DEPTH_OFF : source->depth_write ? XR_DEPTH_READ_WRITE : XR_DEPTH_READ;
	if (xr_mesh_draw(mesh))
	{
		game.frame_draws++;
		game.camo_draws++;
	}
	else
		mesh_skipped(MESH_SKIPPED_MEMORY, "a cloaked mesh whose vertices are not in memory the GPU can read, or of too many nodes",
			(long)mesh->node_count);
}

/* the player's own body, which first person does not draw, throws its shadow: its meshes are only written down */
static int shadow_only;

int xr_game_shadow_only(int on)
{
	return shadow_only = on && xr_shadow_marking;
}

void xr_game_draw_mesh(const struct xr_game_mesh *source)
{
	/* (fast78) not zeroed here: memset to zero below, before its first use */
	struct xr_mesh mesh __attribute__((uninitialized));
	int family;
	float scale, tint[3];
	/* (h3_fx: a layer of the sky takes none of the level's light) */
	/* (fast78) not zeroed: used only after the whole struct copy sky_source = *source */
	struct xr_game_mesh sky_source __attribute__((uninitialized));

	if (source && xr_game_sky_layer_now() >= 0.0f)
	{
		sky_source = *source;
		sky_source.light_kind = 0;
		sky_source.tint_texture_header = NULL;
		sky_source.blend_texture_header = NULL;
		source = &sky_source;
	}

	if (!xr_in_frame() || !source || !source->vertices || !source->indices || source->vertex_count <= 0 ||
		source->index_count <= 0 || source->vertex_stride <= 0)
		return;
	{
		static long skip = -2;

		if (skip == -2)
		{
			const char *text = port_xbox_getenv("HALO3_XBOX_SKIP_MATERIAL");

			skip = text && *text ? (long)strtoul(text, NULL, 16) : -1;
		}
		if (skip != -1 && source->material == skip)
			return;
	}
	memset(&mesh, 0, sizeof(mesh));
	/* (build 84) the atmosphere's fog over all but the first-person meshes */
	mesh.fog = !source->first_person;

	/* ---------- the vertices: the game's three mesh layouts
	(g_rasterizer_vertex_buffer_declarations 1 to 3). A world vertex is a
	position of three floats, texture coordinates of two, then the normal,
	tangent and binormal packed in a word each (32 bytes); a rigid one has
	the position as four 16-bit numbers and the coordinates as two (24
	bytes); a skinned one adds four node numbers and four weights, a byte
	each (32). */
	switch (source->vertex_type)
	{
	case 0:
		mesh.kind = XR_MESH_WORLD;
		mesh.position_offset = 0;
		mesh.texcoord_offset = 12;
		if (source->vertex_stride < 20)
			mesh.kind = -1;
		break;
	case 1:
		mesh.kind = XR_MESH_RIGID;
		mesh.position_offset = 0;
		mesh.texcoord_offset = 8;
		if (source->vertex_stride < 12)
			mesh.kind = -1;
		break;
	case 2:
		mesh.kind = XR_MESH_SKINNED;
		mesh.position_offset = 0;
		mesh.texcoord_offset = 8;
		mesh.node_offset = 24;
		mesh.weight_offset = 28;
		skinned_debug(source);
		/* a vertex the console's map converter stripped of its normal,
		tangent and binormal (20 bytes), or of the last two (24): the node
		numbers and weights are its last eight bytes */
		if (source->vertex_stride == 20 || source->vertex_stride == 24)
		{
			mesh.node_offset = source->vertex_stride - 8;
			mesh.weight_offset = source->vertex_stride - 4;
		}
		else if (source->vertex_stride < 32)
			mesh.kind = -1;
		break;
	default:
		mesh.kind = -1;
		break;
	}
	if (mesh.kind < 0)
	{
		mesh_skipped(MESH_SKIPPED_VERTEX_TYPE, "its vertex type has no program here", source->vertex_type);
		return;
	}
	mesh.vertices = source->vertices;
	mesh.vertex_stride = (unsigned long)source->vertex_stride;
	mesh.vertex_count = (unsigned long)source->vertex_count;
	mesh.indices = source->indices;
	mesh.index_count = (unsigned long)source->index_count;
	if (source->primitive_type == 3)
		mesh.primitive = XR_TRIANGLES;
	else if (source->primitive_type == 5)
		mesh.primitive = XR_TRIANGLE_STRIP;
	else
	{
		mesh_skipped(MESH_SKIPPED_PRIMITIVE, "its index buffer is not triangles", source->primitive_type);
		return;
	}

	/* ---------- the transforms */
	mesh.view_projection = source->view_projection ? source->view_projection : game.view_projection_set ?
		game.view_projection : NULL;
	if (!mesh.view_projection || (mesh.kind != XR_MESH_WORLD && (!source->compression || !source->nodes ||
		source->node_count <= 0)))
	{
		mesh_skipped(MESH_SKIPPED_CONSTANTS, "the game set no transform for it", source->vertex_type);
		return;
	}
	/* (the game's camera projection puts the near plane at depth 1 and the
	far one at 0, whatever its depth buffer: render_camera_build_projection) */
	mesh.reversed_depth = 1;
	mesh.texture_scale[0] = source->texture_transform[0];
	mesh.texture_scale[1] = source->texture_transform[1];
	mesh.texture_shift[0] = source->texture_transform[2];
	mesh.texture_shift[1] = source->texture_transform[3];
	if (mesh.kind != XR_MESH_WORLD)
	{
		/* render_mesh_submit_compression's three constants: the bounding
		box's size, its low corner, and the texture rectangle's size (x, y)
		and low corner (z, w) */
		const float *compression = source->compression;

		mesh.position_scale[0] = compression[0];
		mesh.position_scale[1] = compression[1];
		mesh.position_scale[2] = compression[2];
		mesh.position_shift[0] = compression[4];
		mesh.position_shift[1] = compression[5];
		mesh.position_shift[2] = compression[6];
		mesh.texcoord_scale[0] = compression[8];
		mesh.texcoord_scale[1] = compression[9];
		mesh.texcoord_shift[0] = compression[10];
		mesh.texcoord_shift[1] = compression[11];
		mesh.nodes = source->nodes;
		mesh.node_count = mesh.kind == XR_MESH_RIGID ? 1 : (unsigned long)source->node_count;
		mesh.node_first = (unsigned long)source->node_first;
		mesh.nodes_serial = source->nodes_serial;
	}

	/* (xr_shadows.h) what throws a shadow, and what of the picture is no part of the level */
	mesh.object = source->object_light_set || source->first_person;
	mesh.caster = xr_shadow_marking && !source->alpha_test && !source->illum_kind &&
		(source->blend_mode <= 0 || source->blend_mode >= XR_BLEND_COUNT) && !(source->camo > 0.0f) &&
		(source->shadow_light[0] != 0.0f || source->shadow_light[1] != 0.0f || source->shadow_light[2] != 0.0f);
	memcpy(mesh.caster_light, source->shadow_light, sizeof(mesh.caster_light));
	if (shadow_only)
	{
		if (mesh.caster)
			xr_shadows_note(&mesh);
		return;
	}

	if (!game.material_scale_set)
		xr_game_set_material_scale(-1, 1.0f);
	if (source->camo > 0.0f)
	{
		draw_camo(source, &mesh);
		return;
	}
	if (source->glow_count || source->glow_late)
	{
		draw_glows(source, &mesh);
		return;
	}

	/* ---------- the material: its diffuse map, how it blends, whether its
	alpha cuts it out. The Xbox 360's shader for it did far more (several
	maps, lighting from the lightmap or from spherical harmonics, specular,
	environment maps, self-illumination); this is the first of those, alone. */
	mesh.blend = source->blend_mode >= 0 && source->blend_mode < XR_BLEND_COUNT ? (int)source->blend_mode :
		XR_BLEND_OPAQUE;
	if (mesh.blend == XR_BLEND_MOTION_BLUR_STATIC || mesh.blend == XR_BLEND_MOTION_BLUR_INHIBIT)
		mesh.blend = XR_BLEND_OPAQUE;
	if (source->texture_header && source->texture_header != (const void *)-1)
		mesh.texture = xr_bitmap_texture(source->texture_header);
	/* a glow's own map times its alpha (a screen's "simple with alpha mask" self-illumination): its alpha weighs
	what is added */
	if (source->illum_kind == 2 && mesh.blend == XR_BLEND_ADDITIVE)
		mesh.blend = XR_BLEND_ADD_SOURCE_TIMES_SOURCE_ALPHA;
	/* the armour's change colours: their map at the base map's coordinates (xr_mesh.c) */
	if (source->change_texture_header && source->change_texture_header != (const void *)-1 && mesh.texture &&
		(source->change_count == 2 || source->change_count == 4) && mesh.kind != XR_MESH_WORLD)
	{
		mesh.change_texture = xr_bitmap_texture(source->change_texture_header);
		mesh.change_count = (int)source->change_count;
		memcpy(mesh.change_colors, source->change_colors, sizeof(mesh.change_colors));
		mesh.change_scale[0] = source->change_transform[0];
		mesh.change_scale[1] = source->change_transform[1];
		mesh.change_shift[0] = source->change_transform[2];
		mesh.change_shift[1] = source->change_transform[3];
	}
	switch (mesh.blend)
	{
	case XR_BLEND_OPAQUE:
		family = XR_GAME_MATERIALS_OPAQUE;
		break;
	case XR_BLEND_ALPHA:
	case XR_BLEND_PREMULTIPLIED_ALPHA:
	case XR_BLEND_INVERSE_ALPHA:
		family = XR_GAME_MATERIALS_BLENDED;
		break;
	case XR_BLEND_ADDITIVE:
	case XR_BLEND_MAXIMUM:
	case XR_BLEND_MULTIPLY_ADD:
	case XR_BLEND_ADD_SOURCE_TIMES_DESTINATION_ALPHA:
	case XR_BLEND_ADD_SOURCE_TIMES_SOURCE_ALPHA:
		family = XR_GAME_MATERIALS_ADDED;
		break;
	default:
		/* the multiplying blends darken the frame by the texture as it is */
		family = -1;
		break;
	}
	scale = family < 0 ? 1.0f : game.material_scale[family];
	/* (the multiplying blends darken what is behind them and are not exposed; the others take the view's exposure) */
	if (family >= 0)
		scale *= source->illum_kind ? shot_glow : family == XR_GAME_MATERIALS_ADDED ? view_light : shot_light;
	/* the material's own colour: what the game's reading of a surface multiplies the map by */
	tint[0] = tint[1] = tint[2] = 1.0f;
	if (source->color_set)
	{
		int channel;

		for (channel = 0; channel < 3; channel++)
			tint[channel] = source->color[channel] < 0.0f ? 0.0f : source->color[channel] > 2.0f ? 2.0f : source->color[channel];
	}
	if (mesh.texture)
	{
		/* twice the texture times the colour, so that a scale above one can
		brighten: the colour carries half the scale */
		int channel;

		mesh.combine = XR_COMBINE_MODULATE_2X;
		for (channel = 0; channel < 3; channel++)
		{
			const float value = scale * 0.5f * tint[channel];

			mesh.color[channel] = value > 1.0f ? 1.0f : value;
		}
		mesh.color[3] = 1.0f;
	}
	else if (mesh.blend == XR_BLEND_OPAQUE && source->color_set && source->texture_state == 1)
	{
		/* a material of one plain colour (its template names no diffuse
		map): the colour */
		int channel;

		mesh.combine = XR_COMBINE_MODULATE;
		for (channel = 0; channel < 3; channel++)
		{
			const float value = scale * tint[channel];

			mesh.color[channel] = value > 1.0f ? 1.0f : value;
		}
		mesh.color[3] = 1.0f;
	}
	else if (mesh.blend == XR_BLEND_OPAQUE)
	{
		/* No texture to show yet (not paged in, of a kind not drawn, the
		cache full, or the material has no diffuse map): the surface in a
		middle grey, so the scene's shape is there while its textures arrive.
		A blended surface without its texture would be a block of colour over
		what is behind it, and is left out. */
		mesh.combine = XR_COMBINE_MODULATE;
		mesh.color[0] = mesh.color[1] = mesh.color[2] = 0.5f * (scale > 1.0f ? 1.0f : scale);
		mesh.color[3] = 1.0f;
		game.mesh_untextured++;
		note_untextured(source);
	}
	else
	{
		game.mesh_skipped[MESH_SKIPPED_TEXTURE]++;
		note_untextured(source);
		return;
	}
	/* ---------- the baked light (HALO3_XBOX_LIGHTMAP=0: none): the lightmap as a second texture. The colour
	already carries half the scale, the combiner doubles the product. */
	/* (mpvis: h3_selfillum.py) a self-illuminated surface (illum_kind) takes no light */
	if (source->light_kind == 1 && !source->illum_kind && mesh.texture && mesh.kind != XR_MESH_SKINNED &&
		source->light_texture_header && source->light_vertices && lightmaps_enabled())
	{
		struct xr_texture *light = xr_bitmap_texture(source->light_texture_header);

		if (light)
		{
			int channel;

			mesh.light_texture = light;
			mesh.light_coordinates = source->light_vertices;
			mesh.light_coordinate_stride = (unsigned long)source->light_stride;
			mesh.combine = XR_COMBINE_LIGHTMAP;
			if (source->tint_texture_header && mesh.kind == XR_MESH_WORLD)
				mesh.tint_texture = xr_bitmap_texture(source->tint_texture_header);
			/* (mpvis: h3_tintgain.py) the colour map's stored gain */
			mesh.tint_gain = source->tint_gain >= 3.0f ? 4 : source->tint_gain >= 1.5f ? 2 : 1;
			/* (h3_terrain.py) and the terrain's layers under it */
			if (mesh.tint_texture)
				terrain_layers(source, &mesh);
			for (channel = 0; channel < 3; channel++)
			{
				const float value = mesh.color[channel] * (source->light_scale > 0.0f ? source->light_scale : 1.0f) *
					light_gain();

				mesh.color[channel] = value;
			}
			game.mesh_lit++;
			game.lit_frame++;
		}
	}
	else if ((source->light_kind == 2 || source->light_kind == 3) && !source->illum_kind && mesh.texture &&
		mesh.kind != XR_MESH_SKINNED && mesh.combine == XR_COMBINE_MODULATE_2X && lightmaps_enabled())
	{
		/* an instance's own light: a colour a vertex (from the converter: the lightmap's colour in the light
		buffer's second word), or one colour for all of it */
		int channel;

		for (channel = 0; channel < 3; channel++)
		{
			const float value = mesh.color[channel] * (source->light_scale > 0.0f ? source->light_scale : 1.0f) *
				light_gain() * (source->light_kind == 3 ? source->light_color[channel] : 1.0f);

			mesh.color[channel] = value;
		}
		if (source->light_kind == 2 && source->light_vertices && (source->light_stride == 2 || source->light_stride == 3))
		{
			/* (h3x_geometry.py, light-pairs) a word a vertex for two instances: this one's half of it */
			mesh.vertex_colors = source->light_vertices;
			mesh.vertex_color_stride = 4;
			mesh.vertex_color_half = (int)source->light_stride - 1;
		}
		else if (source->light_kind == 2 && source->light_vertices && source->light_stride >= 4)
		{
			/* (word 1 of the light's five: the second of the words a map keeps, or its only one) */
			mesh.vertex_colors = (const unsigned char *)source->light_vertices + (source->light_stride >= 8 ? 4 : 0);
			mesh.vertex_color_stride = (unsigned long)source->light_stride;
		}
		game.mesh_lit++;
		game.lit_frame++;
	}
	else if (game.lit_last && !source->illum_kind && mesh.texture && mesh.combine == XR_COMBINE_MODULATE_2X &&
		mesh.blend == XR_BLEND_OPAQUE)
	{
		/* (mpvis: h3_objlight.py) an object's own light: the level's light where it stands (source->object_light, as
		the lightmap there would light a surface), at least OBJECT_LIGHT_FLOOR. Without one (an instance without
		light of its own, or HALO3_XBOX_OBJECT_LIGHT=0): the gain and a light of 0.8, a sunlit surface's, so that
		it does not stand out dark against the level. */
		const int own = source->object_light_set && object_light_enabled();
		float half[3];
		int channel;

		/* (h3_fpshade) and shaded by the way its surfaces face (above, "shading"): the colour may then go past one,
		the program's product with the shading is what the display gets (and stops at one) */
		if (own && source->object_shade && mesh.kind != XR_MESH_WORLD &&
			(object_shading() == 2 || (object_shading() == 1 && source->first_person)) &&
			shade_constants(source->object_sh, mesh.shade_constants))
		{
			mesh.shade = 1;
			game.object_shaded++;
			if (source->first_person)
			{
				game.object_shaded_fp++;
				if (!game.fp_seen)
				{
					static const float axes[6][3] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
					int axis;

					game.fp_seen = 1;
					for (channel = 0; channel < 3; channel++)
						game.fp_light[channel] = (unsigned long)(source->object_light[channel] * 1000.0f);
					game.fp_boost = (unsigned long)(source->object_light_boost * 1000.0f);
					game.fp_low = 1000000;
					game.fp_high = 0;
					for (axis = 0; axis < 6; axis++)
					{
						/* (green: the brightest part of the light, as the luminance weighs it) */
						const unsigned long f = (unsigned long)(shade_ratio((const float (*)[4])mesh.shade_constants, 1,
							axes[axis][0], axes[axis][1], axes[axis][2]) * 1000.0f);

						if (f < game.fp_low)
							game.fp_low = f;
						if (f > game.fp_high)
							game.fp_high = f;
					}
				}
			}
		}
		for (channel = 0; channel < 3; channel++)
		{
			float light = 0.8f, value;

			if (own)
			{
				const unsigned long thousandths = (unsigned long)(source->object_light[channel] * 1000.0f);

				light = source->object_light[channel] < OBJECT_LIGHT_FLOOR ? OBJECT_LIGHT_FLOOR : source->object_light[channel];
				game.object_light_sum[channel] += thousandths;
				if (!game.object_light_low || thousandths + 1 < game.object_light_low)
					game.object_light_low = thousandths + 1;
				if (thousandths > game.object_light_high)
					game.object_light_high = thousandths;
			}
			half[channel] = scale * 0.5f * light_gain() * light;
			value = mesh.color[channel] * light_gain() * light;
			mesh.color[channel] = value > (mesh.shade ? 2.0f : 1.0f) ? (mesh.shade ? 2.0f : 1.0f) : value;
		}
		if (mesh.shade)
			object_specular(source, &mesh, half);
		if (own)
			game.object_lit++;
		else if (source->object_light_set || mesh.kind != XR_MESH_WORLD)
			game.object_unlit++;
	}
	/* ---------- (build 85) the material's detail map and sheen (xr_game.h; render_mesh.cpp, port_xbox_material_look):
	for the mesh program's draws that the light above left as twice the texture times the colour (with the lightmap
	or without), not a terrain's colour map or the change colours. The sheen is the level's alone (a lightmap, a
	colour a vertex, one colour for an instance): it is the stage's constant C0 = sheen / (2 * the material's colour),
	which the combiners add to the texture (times the detail map, or a half) before the colour and the light
	(xr_mesh.c, sheen_combine); a colour too dark to carry it is raised to sheen / 1.8, the constant then 0.9. */
	if (mesh.texture && (mesh.kind != XR_MESH_SKINNED || mesh.shade) && !mesh.tint_texture && !source->illum_kind &&
		!source->change_texture_header && (mesh.combine == XR_COMBINE_LIGHTMAP || mesh.combine == XR_COMBINE_MODULATE_2X) &&
		xr_game_sky_layer_now() < 0.0f)
	{
		const int level = mesh.combine == XR_COMBINE_LIGHTMAP || source->light_kind == 2 || source->light_kind == 3;
		int channel;

		if (source->detail_texture_header)
		{
			mesh.detail_texture = xr_bitmap_texture(source->detail_texture_header);
			if (mesh.detail_texture && mesh.detail_texture->linear)
				mesh.detail_texture = NULL;
			mesh.detail_scale[0] = source->detail_transform[0];
			mesh.detail_scale[1] = source->detail_transform[1];
			mesh.detail_shift[0] = source->detail_transform[2];
			mesh.detail_shift[1] = source->detail_transform[3];
			mesh.detail_address[0] = address_of(source->detail_address_mode & 15);
			mesh.detail_address[1] = address_of((source->detail_address_mode >> 4) & 15);
			if (mesh.detail_texture)
				game.detail_draws++;
			/* (build 87) two_detail's second detail map: with the first only (else neither) */
			if (mesh.detail_texture && source->detail2_texture_header)
			{
				mesh.detail2_texture = xr_bitmap_texture(source->detail2_texture_header);
				if (mesh.detail2_texture && mesh.detail2_texture->linear)
					mesh.detail2_texture = NULL;
				if (!mesh.detail2_texture)
					mesh.detail_texture = NULL;
				mesh.detail2_scale[0] = source->detail2_transform[0];
				mesh.detail2_scale[1] = source->detail2_transform[1];
				mesh.detail2_shift[0] = source->detail2_transform[2];
				mesh.detail2_shift[1] = source->detail2_transform[3];
				mesh.detail2_address[0] = address_of(source->detail2_address_mode & 15);
				mesh.detail2_address[1] = address_of((source->detail2_address_mode >> 4) & 15);
				if (mesh.detail2_texture)
					game.detail2_draws++;
			}
		}
		for (channel = 0; level && channel < 3; channel++)
		{
			const float sheen = source->sheen[channel] > 1.0f ? 1.0f : source->sheen[channel];
			float own = tint[channel];

			if (sheen <= 0.0f)
				continue;
			if (own < sheen / 1.8f)
			{
				/* the colour the light multiplies (as above: the scale's half, the light's scale and gain, an
				instance's one colour) for the raised colour */
				const float light = (source->light_scale > 0.0f ? source->light_scale : 1.0f) * light_gain() *
					(source->light_kind == 3 && mesh.combine != XR_COMBINE_LIGHTMAP ? source->light_color[channel] : 1.0f);
				const float value = scale * 0.5f * (sheen / 1.8f) * light;

				own = sheen / 1.8f;
				mesh.color[channel] = value;
			}
			mesh.sheen[channel] = sheen / (2.0f * own);
			if (mesh.sheen[channel] > 1.0f)
				mesh.sheen[channel] = 1.0f;
		}
		mesh.sheen_mask = source->sheen_mask ? 1 : 0;
		if (mesh.sheen[0] > 0.0f || mesh.sheen[1] > 0.0f || mesh.sheen[2] > 0.0f)
			game.sheen_draws++;
	}
	/* the level's surfaces lit past one: half the colour, which the combiners double once more (xr_state_bright), up to two */
	if (mesh.combine == XR_COMBINE_LIGHTMAP || ((source->light_kind == 2 || source->light_kind == 3) && !source->illum_kind &&
		mesh.combine == XR_COMBINE_MODULATE_2X && mesh.kind != XR_MESH_SKINNED))
	{
		int channel;

		mesh.bright = mesh.color[0] > 1.0f || mesh.color[1] > 1.0f || mesh.color[2] > 1.0f;
		for (channel = 0; mesh.bright && channel < 3; channel++)
			mesh.color[channel] = mesh.color[channel] > 2.0f ? 1.0f : mesh.color[channel] * 0.5f;
	}
	/* the game's e_sampler_filter_mode: 0 trilinear, 1 point, 2 bilinear, 3
	to 6 anisotropic (drawn trilinear) */
	mesh.filter = source->filter_mode == 1 ? XR_FILTER_POINT : source->filter_mode == 2 ? XR_FILTER_LINEAR :
		XR_FILTER_TRILINEAR;
	mesh.address_u = address_of(source->address_mode & 15);
	mesh.address_v = address_of((source->address_mode >> 4) & 15);
	/* the Xbox 360's shaders cut out at half (clip(alpha - 0.5)); without a
	texture there is no alpha to test */
	mesh.alpha_test = source->alpha_test && mesh.texture ? 128 : -1;

	/* ---------- the pass's state */
	mesh.depth = !source->depth_test ? XR_DEPTH_OFF : source->depth_write ? XR_DEPTH_READ_WRITE : XR_DEPTH_READ;
	mesh.cull = cull_of(source);
	/* h3_fx: a layer of the level's sky over the gradient (SKY.md): its texture as it stands, times the material's
	colour; behind everything, so it reads the depth and writes none; an opaque layer (the far mountains) lets
	some of the gradient through, which stands in for the haze the console has no pass for; what the Xbox 360
	added (the sun) is added by the texture's alpha, so that a map that is all alpha is not a white square */
	if (xr_game_sky_layer_now() >= 0.0f)
	{
		const float opacity = xr_game_sky_layer_now();
		int channel;

		if (!mesh.texture)
			return;
		mesh.combine = XR_COMBINE_MODULATE;
		for (channel = 0; channel < 3; channel++)
		{
			const float value = source->color_set ? source->color[channel] : 1.0f;

			mesh.color[channel] = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
		}
		mesh.color[3] = opacity > 1.0f ? 1.0f : opacity;
		if (mesh.blend == XR_BLEND_OPAQUE && opacity < 1.0f)
			mesh.blend = XR_BLEND_ALPHA;
		else if (mesh.blend == XR_BLEND_ADDITIVE)
			mesh.blend = XR_BLEND_ADD_SOURCE_TIMES_SOURCE_ALPHA;
		mesh.alpha_test = -1;
		mesh.depth = XR_DEPTH_READ;
		mesh.cull = XR_CULL_NONE;
	}

	/* (mpvis: h3_falsecolor.py) HALO3_XBOX_FALSE_COLOR=1: each material in one flat colour of its own (logged once);
	=<material id in hex>: that material alone in magenta. A diagnostic for finding what draws a wrong colour. */
	{
		static long false_mode = -2;
		static long false_seen[400];
		static int false_seen_count;

		if (false_mode == -2)
		{
			const char *text = port_xbox_getenv("HALO3_XBOX_FALSE_COLOR");

			false_mode = !text || !*text || (text[0] == '0' && !text[1]) ? -1 : (text[0] == '1' && !text[1]) ? 0 :
				(long)strtoul(text, NULL, 16);
			if (false_mode != -1)
				xr_log("falsecolor: HALO3_XBOX_FALSE_COLOR=%s", text);
		}
		if (false_mode == 0 || (false_mode > 0 && source->material == false_mode))
		{
			const unsigned long hash = ((unsigned long)source->material * 2654435761UL) >> 7;
			const int levels[6] = { 0, 51, 102, 153, 204, 255 };
			int r = levels[hash % 6], g = levels[(hash / 6) % 6], b = levels[(hash / 36) % 6];
			int index;

			if (false_mode > 0)
			{
				r = 255;
				g = 0;
				b = 255;
			}
			for (index = 0; index < false_seen_count && false_seen[index] != source->material; index++)
				;
			if (index == false_seen_count && false_seen_count < 400)
			{
				false_seen[false_seen_count++] = source->material;
				xr_log("falsecolor: material %08lx colour %02x%02x%02x kind %d blend %d light %ld texture %dx%d tint %p",
					(unsigned long)source->material, r, g, b, mesh.kind, mesh.blend, (long)source->light_kind,
					mesh.texture ? (int)mesh.texture->width : 0, mesh.texture ? (int)mesh.texture->height : 0,
					source->tint_texture_header);
			}
			mesh.texture = NULL;
			mesh.light_texture = NULL;
			mesh.tint_texture = NULL;
			mesh.terrain_weights = NULL;
			mesh.terrain_layer_count = 0;
			mesh.change_texture = NULL;
			mesh.vertex_colors = NULL;
			mesh.combine = XR_COMBINE_MODULATE;
			mesh.color[0] = (float)r / 255.0f;
			mesh.color[1] = (float)g / 255.0f;
			mesh.color[2] = (float)b / 255.0f;
			mesh.color[3] = 1.0f;
		}
	}

	if (source->illum_kind == 3 && mesh.texture && mesh.combine == XR_COMBINE_MODULATE_2X)
	{
		/* a meter: the "on" colour where the map's alpha is at most the value (the inverted alpha at least one less
		it), then the "off" colour where it is more; both added, both where the map's red is a half or more */
		struct xr_mesh off = mesh;
		const float value = source->illum_meter_value < 0.0f ? 0.0f : source->illum_meter_value > 1.0f ? 1.0f :
			source->illum_meter_value;
		int channel;

		/* (the colours as they are, times the family's scale: the meter's combiners do not double) */
		for (channel = 0; channel < 3; channel++)
		{
			const float on = scale * tint[channel], other = scale * source->illum_off_color[channel];

			mesh.color[channel] = on > 1.0f ? 1.0f : on < 0.0f ? 0.0f : on;
			off.color[channel] = other > 1.0f ? 1.0f : other < 0.0f ? 0.0f : other;
		}
		mesh.combine = XR_COMBINE_METER_INVERTED;
		mesh.alpha_test = (long)((1.0f - value) * 255.0f + 0.5f);
		off.combine = XR_COMBINE_METER;
		off.alpha_test = (long)(value * 255.0f + 0.5f) + 1;
		if (xr_mesh_draw(&mesh))
			game.frame_draws++;
		if (off.alpha_test <= 255 && xr_mesh_draw(&off))
			game.frame_draws++;
		return;
	}
	/* the level's solid surfaces take the view's dynamic lights */
	if (xr_light_count > 0 && mesh.blend == XR_BLEND_OPAQUE && mesh.depth != XR_DEPTH_OFF && !source->illum_kind &&
		xr_game_sky_layer_now() < 0.0f && mesh.kind != XR_MESH_SKINNED &&
		(mesh.combine == XR_COMBINE_LIGHTMAP || mesh.combine == XR_COMBINE_TERRAIN || source->light_kind == 2 || source->light_kind == 3))
	{
		int channel;

		mesh.light_takes = 1;
		for (channel = 0; channel < 3; channel++)
			mesh.light_tint[channel] = tint[channel] / (float)(mesh.tint_texture && mesh.tint_gain > 1 ? mesh.tint_gain : 1);
	}
	if (xr_mesh_draw(&mesh))
		game.frame_draws++;
	else
		mesh_skipped(MESH_SKIPPED_MEMORY, mesh.kind == XR_MESH_SKINNED && mesh.node_count > XR_MESH_NODE_MAXIMUM ?
			"it has more nodes than the constant table holds" : "its vertices are not in memory the GPU can read",
			mesh.kind == XR_MESH_SKINNED ? (long)mesh.node_count : (long)source->vertex_type);
}

/* ---------- (build 86) the level's decorators (xr_game.h; render_structure.cpp's render_decorators)

What the Xbox 360's decorator programs did with a copy (decorator_shaded and its kin, read from the retail shader
microcode): its position is the group's origin plus its four numbers times the group's step; its quaternion q, four
signed bytes over 127, turns and scales the model by q p q* (the scale is |q| squared; the programs' model
constants were doubled, so twice that here); its variant of the model is the high byte of its fourth number; its
light is its colour's red, green and blue over 255 times 2 to the (exponent byte - 127) / 4, in the units of the
level's light probes; its fade is saturate(distance * scale + offset), and its pixels are those whose texture alpha
times the fade is at least 0.3. The shaded type lights a vertex by x + y * the sun's share (the set's
pixel_constants_13), taken here at 0.4 of the share for all of it. The renderer lights a copy as an instance lit by
a probe (light kind 3 in xr_game_draw_mesh: the light over the lightmap's first scale, at most one, to the display's
gamma, times its second scale and the gain). Wind (the default and wavy types) is left out. */
/* indices that number count vertices from first (a decorator group's first copy; the others take the arrays' own) */
static const unsigned short *decorator_identity(long first, long count)
{
	static unsigned short identity[4096];
	static int made;

	if (!made)
	{
		long index;

		for (index = 0; index < 4096; index++)
			identity[index] = (unsigned short)index;
		made = 1;
	}
	if (first < 0 || count <= 0 || first + count > 4096)
		return NULL;
	return identity + first;
}

void xr_game_draw_decorators(const struct xr_game_decorators *group)
{
	static float gamma_table[257], exponent_table[256];
	/* (build 94) a signed byte (at least -127) over 127, by its bits, and a byte over 255 */
	static float turn_table[256], byte_table[256];
	static int tables_made;
	static unsigned long serial;
	static int logged;
	struct xr_mesh mesh;
	float node[3][4], base[3], sides[4][4], scale, shade, radius;
	long instance, variants;
	int drawn = 0, channel, lit, side;

	if (!xr_in_frame() || !group || !group->vertices || !group->instances || group->instance_count <= 0 ||
		group->index_count < 3 || group->vertex_stride < 12 || group->vertex_stride > 255 ||
		group->vertex_count < group->index_count || !game.view_projection_set)
		return;
	if (!tables_made)
	{
		int index;

		for (index = 0; index <= 256; index++)
			gamma_table[index] = powf((float)index / 256.0f, 1.0f / 2.2f);
		exponent_table[127] = 1.0f;
		for (index = 128; index < 256; index++)
			exponent_table[index] = exponent_table[index - 1] * 1.18920712f;
		for (index = 126; index >= 0; index--)
			exponent_table[index] = exponent_table[index + 1] / 1.18920712f;
		for (index = 0; index < 256; index++)
		{
			const int turn = index < 128 ? index : index - 256;

			turn_table[index] = (float)(turn < -127 ? -127 : turn) / 127.0f;
			byte_table[index] = (float)index / 255.0f;
		}
		tables_made = 1;
	}
	variants = group->vertex_count / group->index_count;
	memset(&mesh, 0, sizeof(mesh));
	mesh.kind = XR_MESH_RIGID;
	mesh.vertices = group->vertices;
	mesh.vertex_stride = (unsigned long)group->vertex_stride;
	mesh.vertex_count = (unsigned long)group->vertex_count;
	mesh.position_offset = 0;
	mesh.texcoord_offset = 8;
	mesh.primitive = XR_TRIANGLE_STRIP;
	mesh.view_projection = game.view_projection;
	mesh.reversed_depth = 1;
	mesh.position_scale[0] = group->compression[0];
	mesh.position_scale[1] = group->compression[1];
	mesh.position_scale[2] = group->compression[2];
	mesh.position_shift[0] = group->compression[4];
	mesh.position_shift[1] = group->compression[5];
	mesh.position_shift[2] = group->compression[6];
	mesh.texcoord_scale[0] = group->compression[8];
	mesh.texcoord_scale[1] = group->compression[9];
	mesh.texcoord_shift[0] = group->compression[10];
	mesh.texcoord_shift[1] = group->compression[11];
	mesh.texture_scale[0] = mesh.texture_scale[1] = 1.0f;
	mesh.nodes = &node[0][0];
	mesh.node_count = 1;
	if (group->texture_header && group->texture_header != (const void *)-1)
		mesh.texture = xr_bitmap_texture(group->texture_header);
	if (!mesh.texture)
		return;
	mesh.filter = XR_FILTER_LINEAR;
	mesh.address_u = mesh.address_v = XR_ADDRESS_WRAP;
	mesh.combine = XR_COMBINE_MODULATE_2X;
	mesh.blend = XR_BLEND_OPAQUE;
	mesh.depth = XR_DEPTH_READ_WRITE;
	mesh.cull = group->two_sided ? XR_CULL_NONE : XR_CULL_CLOCKWISE;
	mesh.fog = 1;
	mesh.color[3] = 1.0f;

	/* the colour before the copy's own light: the opaque materials' scale and the view's exposure (as
	xr_game_draw_mesh), half of it (the combiner doubles), the lightmap's second scale, the gain, the shading */
	if (!game.material_scale_set)
		xr_game_set_material_scale(-1, 1.0f);
	scale = game.material_scale[XR_GAME_MATERIALS_OPAQUE];
	scale *= shot_light;
	shade = 1.0f;
	if (group->render_type == 5)
	{
		shade = group->shade[0] + 0.4f * group->shade[1];
		if (!(shade > 0.05f) || shade > 2.0f)
			shade = 1.0f;
	}
	lit = lightmaps_enabled() && group->light_scale0 > 0.0f;
	for (channel = 0; channel < 3; channel++)
		base[channel] = scale * 0.5f * light_gain() * shade * (lit ? group->light_scale : 0.8f);

	/* the view's four sides, and how far the model reaches from its origin: a group in view has copies that are not */
	for (side = 0; side < 4; side++)
	{
		const float *m = game.view_projection, sign = side & 1 ? -1.0f : 1.0f;
		float length;

		for (channel = 0; channel < 4; channel++)
			sides[side][channel] = m[12 + channel] + sign * m[(side >> 1) * 4 + channel];
		length = xr_sqrtf(sides[side][0] * sides[side][0] + sides[side][1] * sides[side][1] + sides[side][2] * sides[side][2]);
		for (channel = 0; channel < 4 && length > 0.0f; channel++)
			sides[side][channel] /= length;
	}
	radius = 0.0f;
	for (channel = 0; channel < 3; channel++)
	{
		const float low = group->compression[4 + channel], high = low + group->compression[channel];
		const float most = -low > high ? -low : high;

		radius += most * most;
	}
	radius = xr_sqrtf(radius);

	for (instance = 0; instance < group->instance_count; instance++)
	{
		const unsigned char *record = group->instances + instance * 16;
		unsigned short numbers[4];
		const unsigned char *q = record + 8;
		float x, y, z, w, position[3], offset[3], distance, fade, light, reach;
		long variant;

		memcpy(numbers, record, sizeof(numbers));
		variant = numbers[3] >> 8;
		if (variant >= variants)
			variant = 0;
		for (channel = 0; channel < 3; channel++)
		{
			position[channel] = group->origin[channel] + (float)numbers[channel] * group->step[channel];
			offset[channel] = position[channel] - group->eye[channel];
		}
		distance = xr_sqrtf(offset[0] * offset[0] + offset[1] * offset[1] + offset[2] * offset[2]);
		fade = distance * group->fade_scale + group->fade_offset;
		if (fade > 1.0f)
			fade = 1.0f;
		if (!(fade > 0.3f))
			continue;
		/* the turn and scale: q p q* for q = (x, y, z, w), twice over for the programs' doubled model constants */
		x = turn_table[q[0]];
		y = turn_table[q[1]];
		z = turn_table[q[2]];
		w = turn_table[q[3]];
		reach = radius * 2.0f * (x * x + y * y + z * z + w * w);
		for (side = 0; side < 4 && sides[side][0] * position[0] + sides[side][1] * position[1] + sides[side][2] * position[2] +
			sides[side][3] >= -reach; side++)
			;
		if (side < 4)
		{
			game.decorator_culled++;
			continue;
		}
		node[0][0] = 2.0f * (w * w + x * x - y * y - z * z);
		node[0][1] = 4.0f * (x * y - w * z);
		node[0][2] = 4.0f * (x * z + w * y);
		node[0][3] = position[0];
		node[1][0] = 4.0f * (x * y + w * z);
		node[1][1] = 2.0f * (w * w - x * x + y * y - z * z);
		node[1][2] = 4.0f * (y * z - w * x);
		node[1][3] = position[1];
		node[2][0] = 4.0f * (x * z - w * y);
		node[2][1] = 4.0f * (y * z + w * x);
		node[2][2] = 2.0f * (w * w - x * x - y * y + z * z);
		node[2][3] = position[2];
		mesh.nodes_serial = ++serial;
		/* its light: blue, green, red, exponent */
		for (channel = 0; channel < 3; channel++)
		{
			float value = 1.0f;

			if (lit)
			{
				light = byte_table[record[14 - channel]] * exponent_table[record[15]] / group->light_scale0;
				light = light < 0.0f ? 0.0f : light > 1.0f ? 1.0f : light;
				{
					const float at = light * 256.0f;
					const int index = (int)at;
					const float part = at - (float)index;

					value = index >= 256 ? gamma_table[256] :
						gamma_table[index] + (gamma_table[index + 1] - gamma_table[index]) * part;
				}
			}
			value *= base[channel];
			mesh.color[channel] = value > 1.0f ? 1.0f : value;
		}
		/* the texture's alpha times the fade at least 0.3 */
		mesh.alpha_test = (long)(0.3f / fade * 255.0f + 0.5f);
		if (mesh.alpha_test > 255)
			continue;
		if (!drawn)
		{
			mesh.indices = decorator_identity(variant * group->index_count, group->index_count);
			if (!mesh.indices)
				return;
			mesh.index_count = (unsigned long)group->index_count;
			if (!xr_mesh_draw(&mesh))
				return;
			drawn = 1;
		}
		else if (!xr_mesh_draw_again(&mesh, (unsigned long)(variant * group->index_count), (unsigned long)group->index_count))
			return;
		game.frame_draws++;
		game.decorator_copies++;
		/* (the log takes no floats: thousandths) */
		if (logged < 8)
		{
			logged++;
			xr_log("decorators: type %ld, %ld copies, %ld vertices (%ld variants of %ld), texture %dx%d; a copy at %ld %ld "
				"%ld, scale %ld, light %02x%02x%02x e%d over scale0 %ld millionths -> colour %ld %ld %ld, fade %ld",
				group->render_type, group->instance_count, group->vertex_count, variants, group->index_count,
				(int)mesh.texture->width, (int)mesh.texture->height, (long)(position[0] * 1000.0f),
				(long)(position[1] * 1000.0f), (long)(position[2] * 1000.0f),
				(long)(2000.0f * (x * x + y * y + z * z + w * w)), record[14], record[13], record[12], (int)record[15],
				(long)(group->light_scale0 * 1000000.0f), (long)(mesh.color[0] * 1000.0f), (long)(mesh.color[1] * 1000.0f),
				(long)(mesh.color[2] * 1000.0f), (long)(fade * 1000.0f));
		}
	}
	game.decorator_groups++;
}

/* h3_fx: what the effects ask of this unit */
const float *xr_game_view_projection(void)
{
	return game.view_projection_set ? game.view_projection : NULL;
}

void xr_game_count_draw(void)
{
	game.frame_draws++;
}

/* ---------- the sky's middle step (port/xbox/render/SKY.md): HALO3_XBOX_SKY=layers keeps the gradient and lets the
level's sky model draw some of its layers over it (render_mesh.cpp's hook picks them: the matte painting, the far
mountains, the sun). The hook says of each part it is about to draw whether it is such a layer, and how much of the
gradient an opaque one lets through. */

int xr_game_sky_layers(void)
{
	static int answer = -1;

	if (answer < 0)
	{
		const char *text = port_xbox_getenv("HALO3_XBOX_SKY");

		answer = text && text[0] == 'l';
		if (answer)
			xr_log("game: the sky is the gradient with the sky model's matte painting, mountains and sun over it (HALO3_XBOX_SKY=layers)");
	}
	return answer;
}

static float sky_layer = -1.0f;

void xr_game_mesh_sky_layer(float opacity)
{
	sky_layer = opacity;
}

float xr_game_sky_layer_now(void)
{
	return sky_layer;
}
/* h3_fx: end of what the effects ask of this unit */
