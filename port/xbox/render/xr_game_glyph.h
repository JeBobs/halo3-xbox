/* A character of one of the game's fonts, in its glyph cache's texture (port/xbox/override/tu/blamlibxbox/draw_string.cpp
gives them, xr_liveui.c draws them). */
#ifndef XR_GAME_GLYPH_H
#define XR_GAME_GLYPH_H

#define XR_GAME_GLYPHS_SIDE 512  /* the texture's (rasterizer_text_cache_initialize) */

struct xr_game_glyph
{
	short x, y, w, h;        /* in the texture */
	short left, top;         /* from the pen on the baseline (top negative: above it) */
	short advance;
	const void *texture;     /* its Direct3D header, for xr_bitmap_texture */
};

#ifdef __cplusplus
extern "C"
#endif
/* font: an e_font_id. 0 when the game's fonts are not loaded */
int xbox_game_glyph(long font, unsigned long character, struct xr_game_glyph *glyph);

#endif
