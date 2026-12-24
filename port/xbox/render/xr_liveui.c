/*
XR_LIVEUI.C

Draws the console's SlopBox Live screen (port/xbox/src/nx_liveui.c: the
sign-in, the accounts, the keyboard for a new gamertag) over the game's
frame, and the note in the corner when a player signs in. xr_game_frame_end
calls xr_liveui_draw last thing before the frame goes to the display.

The lettering and the buttons' pictures are the game's own fonts, out of the
glyph cache its text is drawn from (xbox_game_glyph), so the screen keeps no
font of its own. Every size is in lines of a 480-line picture, scaled to the
frame buffer; the panel stays 4:3 and centred on a wide one.

Before the game's fonts are loaded the renderer's dot-matrix stand-in font
(xr_font.c) draws a plain version of the same page.
*/

#include <string.h>
#include <stdio.h>

#include "xr_internal.h"
#include "../src/nx_liveui.h"

#include "xr_game_glyph.h"

void xr_liveui_draw(void);

/* (e_font_id, include/text/font_id_types.h: Conduit at 18 and 23 pixels) */
enum { BODY = 6, TITLE = 4 };
#define CAP_HEIGHT 15.0f     /* the body face's capitals */
#define BUTTON_GLYPHS 0xE100UL   /* A, B, X, Y (user_interface_text_character_types.h) */
#define START_GLYPH 0xE10CUL
#define LEFT_TRIGGER_GLYPH 0xE106UL
#define GLYPH_BATCH 64
#define LINE_CHARS 120

/* the panel, in lines of a 480-line picture */
#define PANEL_WIDTH 560.0f
#define PANEL_TOP 36.0f
#define PANEL_HEIGHT 408.0f
#define CONTENT_TOP 100.0f
#define CONTENT_BOTTOM (PANEL_HEIGHT - 54.0f)
#define ROW 34.0f

/* colours, 0xAARRGGBB */
#define C_SHADE 0xA0000000UL
#define C_PANEL 0xF4121519UL
#define C_HEADER 0xFF181D22UL
#define C_EDGE 0xFF2C333BUL
#define C_LINE 0xFF262C33UL
#define C_ACCENT 0xFF6CC24AUL
#define C_TEXT 0xFFEEF1F4UL
#define C_DIM 0xFF9AA3ADUL
#define C_FAINT 0xFF59616AUL
#define C_DARK 0xFF0E1013UL
#define C_GOOD 0xFF6CC24AUL
#define C_INFO 0xFF4AA3E8UL
#define C_ERROR 0xFFE5534BUL
#define C_AMBER 0xFFF0B43CUL

static struct
{
	float scale;                 /* frame buffer pixels a line */
	float canvas_width;          /* the picture's width in lines' units */
	float origin_x, origin_y;    /* what the drawing's coordinates are relative to, in pixels */
	float alpha;                 /* the whole screen's fade */
	float bar_y;                 /* the selection bar, gliding */
	int bar_page;
	float bar_list_y;            /* where the list started when the bar last moved (it snaps when the list moves) */
	struct xr_2d_state plain, glyphs;
	struct xr_screen_vertex vertices[GLYPH_BATCH * 4];
	int count;
} ui = { 1.0f, 640.0f, 0.0f, 0.0f, 1.0f, -1.0f, -1, -1.0f };

/* ---------- drawing in lines' units */

static float px(float x)
{
	return ui.origin_x + x * ui.scale;
}

static float py(float y)
{
	return ui.origin_y + y * ui.scale;
}

static float whole(float v)
{
	return (float)(long)(v + 0.5f);
}

static unsigned long faded(unsigned long color, float alpha)
{
	float a = (float)(color >> 24) * alpha * ui.alpha;

	if (a < 0.0f)
		a = 0.0f;
	if (a > 255.0f)
		a = 255.0f;
	return (color & 0x00FFFFFFUL) | ((unsigned long)(a + 0.5f) << 24);
}

static void rect(float left, float top, float right, float bottom, unsigned long color)
{
	if (right <= left || bottom <= top)
		return;
	xr_2d_rectangle(&ui.plain, px(left), py(top), px(right), py(bottom), 0.0f, 0.0f, 0.0f, 0.0f, faded(color, 1.0f));
}

/* a rectangle from one colour at the left to another at the right */
static void gradient(float left, float top, float right, float bottom, unsigned long from, unsigned long to)
{
	struct xr_screen_vertex v[4];

	v[0].x = v[3].x = px(left);
	v[1].x = v[2].x = px(right);
	v[0].y = v[1].y = py(top);
	v[2].y = v[3].y = py(bottom);
	v[0].u = v[0].v = v[1].u = v[1].v = v[2].u = v[2].v = v[3].u = v[3].v = 0.0f;
	v[0].color = v[3].color = faded(from, 1.0f);
	v[1].color = v[2].color = faded(to, 1.0f);
	xr_2d_draw(&ui.plain, XR_QUADS, v, 4);
}

/* a rectangle from one colour at the top to another at the bottom */
static void vgradient(float left, float top, float right, float bottom, unsigned long from, unsigned long to)
{
	struct xr_screen_vertex v[4];

	v[0].x = v[3].x = px(left);
	v[1].x = v[2].x = px(right);
	v[0].y = v[1].y = py(top);
	v[2].y = v[3].y = py(bottom);
	v[0].u = v[0].v = v[1].u = v[1].v = v[2].u = v[2].v = v[3].u = v[3].v = 0.0f;
	v[0].color = v[1].color = faded(from, 1.0f);
	v[2].color = v[3].color = faded(to, 1.0f);
	xr_2d_draw(&ui.plain, XR_QUADS, v, 4);
}

static void outline(float left, float top, float right, float bottom, unsigned long color)
{
	rect(left, top, right, top + 1.0f, color);
	rect(left, bottom - 1.0f, right, bottom, color);
	rect(left, top + 1.0f, left + 1.0f, bottom - 1.0f, color);
	rect(right - 1.0f, top + 1.0f, right, bottom - 1.0f, color);
}

static void triangle(float x0, float y0, float x1, float y1, float x2, float y2, unsigned long color)
{
	struct xr_screen_vertex v[3];

	memset(v, 0, sizeof(v));
	v[0].x = px(x0);
	v[0].y = py(y0);
	v[1].x = px(x1);
	v[1].y = py(y1);
	v[2].x = px(x2);
	v[2].y = py(y2);
	v[0].color = v[1].color = v[2].color = faded(color, 1.0f);
	xr_2d_draw(&ui.plain, XR_TRIANGLES, v, 3);
}

/* ---------- text */

/* (the character's, until the next call; nothing to draw while the game has it not) */
static const struct xr_game_glyph *glyph(int face, unsigned long c)
{
	static struct xr_game_glyph g;

	if (!xbox_game_glyph(face, c < 32 || (c > 126 && c < BUTTON_GLYPHS) ? '?' : c, &g))
		memset(&g, 0, sizeof(g));
	return &g;
}

static void flush(void)
{
	if (ui.count)
		xr_2d_draw(&ui.glyphs, XR_QUADS, ui.vertices, (unsigned long)ui.count * 4);
	ui.count = 0;
}

/* a glyph's quad at the pen (pixels) */
static void quad(const struct xr_game_glyph *g, float pen_x, float pen_y, unsigned long color)
{
	struct xr_screen_vertex *v;
	float left, top, right, bottom, u0, v0, u1, v1;

	if (!g->w || !g->h)
		return;
	if (ui.count == GLYPH_BATCH)
		flush();
	v = &ui.vertices[ui.count * 4];
	left = whole(pen_x + g->left * ui.scale);
	top = whole(pen_y + g->top * ui.scale);
	right = left + g->w * ui.scale;
	bottom = top + g->h * ui.scale;
	u0 = (float)g->x / XR_GAME_GLYPHS_SIDE;
	v0 = (float)g->y / XR_GAME_GLYPHS_SIDE;
	u1 = (float)(g->x + g->w) / XR_GAME_GLYPHS_SIDE;
	v1 = (float)(g->y + g->h) / XR_GAME_GLYPHS_SIDE;
	v[0].x = left;
	v[0].y = top;
	v[0].u = u0;
	v[0].v = v0;
	v[1].x = right;
	v[1].y = top;
	v[1].u = u1;
	v[1].v = v0;
	v[2].x = right;
	v[2].y = bottom;
	v[2].u = u1;
	v[2].v = v1;
	v[3].x = left;
	v[3].y = bottom;
	v[3].u = u0;
	v[3].v = v1;
	v[0].color = v[1].color = v[2].color = v[3].color = color;
	ui.count++;
}

static float width_n(int face, const char *text, unsigned long n)
{
	float width = 0.0f;
	unsigned long i;

	for (i = 0; i < n && text[i]; i++)
		width += glyph(face, (unsigned char)text[i])->advance;
	return width;
}

static float width_of(int face, const char *text)
{
	return width_n(face, text, (unsigned long)-1);
}

/* the text from x on the baseline (lines' units); its width */
static float text_n(int face, float x, float baseline, unsigned long color, const char *text, unsigned long n)
{
	float pen = whole(px(x)), base = whole(py(baseline)), start = pen;
	unsigned long i;

	color = faded(color, 1.0f);
	for (i = 0; i < n && text[i]; i++)
	{
		const struct xr_game_glyph *g = glyph(face, (unsigned char)text[i]);

		quad(g, pen, base, color);
		pen += g->advance * ui.scale;
	}
	flush();
	return (pen - start) / ui.scale;
}

static float text(int face, float x, float baseline, unsigned long color, const char *s)
{
	return text_n(face, x, baseline, color, s, (unsigned long)-1);
}

static void text_right(int face, float right, float baseline, unsigned long color, const char *s)
{
	text(face, right - width_of(face, s), baseline, color, s);
}

static void text_centred(int face, float centre, float baseline, unsigned long color, const char *s)
{
	text(face, centre - width_of(face, s) * 0.5f, baseline, color, s);
}

/* the text cut to the width with "..." */
static void text_fit(int face, float x, float baseline, float width, unsigned long color, const char *s)
{
	unsigned long n = (unsigned long)strlen(s);
	float dots = width_of(face, "...");

	if (width_of(face, s) <= width)
	{
		text(face, x, baseline, color, s);
		return;
	}
	while (n && width_n(face, s, n) + dots > width)
		n--;
	x += text_n(face, x, baseline, color, s, n);
	text(face, x, baseline, color, "...");
}

/* the text in lines no wider than width, at most max_lines (the last cut with "..."); the count */
static int wrap(int face, const char *s, float width, char lines[][LINE_CHARS], int max_lines)
{
	int count = 0;

	while (*s && count < max_lines)
	{
		unsigned long n = 0, last_space = 0, end;
		float line_width;

		while (*s == ' ')
			s++;
		if (!*s)
			break;
		for (line_width = 0.0f; s[n] && s[n] != '\n' && n < LINE_CHARS - 4; n++)
		{
			float advance = glyph(face, (unsigned char)s[n])->advance;

			if (line_width + advance > width)
				break;
			line_width += advance;
			if (s[n] == ' ')
				last_space = n;
		}
		end = n;
		if (s[n] && s[n] != '\n' && s[n] != ' ' && last_space)
			end = last_space;
		if (!end)
			end = 1;
		memcpy(lines[count], s, end);
		lines[count][end] = 0;
		s += end;
		if (*s == '\n')
			s++;
		count++;
	}
	while (*s == ' ' || *s == '\n')
		s++;
	if (*s && count)
	{
		/* more than fits: the last line ends "..." */
		char *line = lines[count - 1];
		unsigned long n = (unsigned long)strlen(line);

		while (n && width_n(face, line, n) + width_of(face, "...") > width)
			n--;
		strcpy(line + n, "...");
	}
	return count;
}

/* a filled circle */
static void disc(float cx, float cy, float diameter, unsigned long color)
{
	static const float quarter[4][2] = { { 1.0f, 0.0f }, { 0.924f, 0.383f }, { 0.707f, 0.707f }, { 0.383f, 0.924f } };
	struct xr_screen_vertex v[16];
	int i;

	memset(v, 0, sizeof(v));
	for (i = 0; i < 16; i++)
	{
		float x = quarter[i & 3][0], y = quarter[i & 3][1], t;
		int turns;

		for (turns = i >> 2; turns; turns--)
		{
			t = x;
			x = -y;
			y = t;
		}
		v[i].x = px(cx + x * diameter * 0.5f);
		v[i].y = py(cy + y * diameter * 0.5f);
		v[i].color = faded(color, 1.0f);
	}
	xr_2d_draw(&ui.plain, XR_TRIANGLE_FAN, v, 16);
}

/* a controller button's picture at x, on the text's line; its width */
static float button(int which, float x, float baseline)
{
	const struct xr_game_glyph *g = glyph(BODY, which <= NX_LIVEUI_BUTTON_Y ? BUTTON_GLYPHS + (unsigned long)which :
		which == NX_LIVEUI_BUTTON_START ? START_GLYPH : LEFT_TRIGGER_GLYPH);

	quad(g, whole(px(x)), whole(py(baseline)), faded(0xFFFFFFFFUL, 1.0f));   /* (its own colours) */
	flush();
	return g->advance;
}

/* ---------- the parts of a page */

static unsigned long note_color(int kind)
{
	return kind == NX_LIVEUI_NOTE_GOOD ? C_GOOD : kind == NX_LIVEUI_NOTE_ERROR ? C_ERROR : C_INFO;
}

/* the notice in a box from y; its height */
static float notice_box(float y, int kind, const char *s, int max_lines)
{
	static char lines[8][LINE_CHARS];
	unsigned long color = note_color(kind);
	int count = wrap(BODY, s, PANEL_WIDTH - 72.0f, lines, max_lines > 8 ? 8 : max_lines), i;
	float height = count * 22.0f + 14.0f;

	if (!count)
		return 0.0f;
	rect(24.0f, y, PANEL_WIDTH - 24.0f, y + height, (color & 0x00FFFFFFUL) | 0x26000000UL);
	rect(24.0f, y, 28.0f, y + height, color);
	for (i = 0; i < count; i++)
		text(BODY, 40.0f, y + 25.0f + i * 22.0f, C_TEXT, lines[i]);
	return height;
}

static void header(const struct nx_liveui_view *view)
{
	static const char *const states[] = { "Off", "Signed out", "Signing in", "Signed in" };
	static const unsigned long state_colors[] = { C_ERROR, C_DIM, C_AMBER, C_GOOD };
	int status = view->status >= 0 && view->status <= NX_LIVEUI_STATUS_SIGNED_IN ? view->status : 0;
	float state_width = width_of(BODY, states[status]);

	/* the panel, its edge, the band at the top */
	rect(0.0f, 0.0f, PANEL_WIDTH, PANEL_HEIGHT, C_PANEL);
	vgradient(0.0f, 4.0f, PANEL_WIDTH, 90.0f, C_HEADER, C_PANEL);
	outline(0.0f, 0.0f, PANEL_WIDTH, PANEL_HEIGHT, C_EDGE);
	gradient(0.0f, 0.0f, PANEL_WIDTH, 4.0f, C_ACCENT, 0xFF3E8F2CUL);
	/* the player's status at the right */
	text_right(BODY, PANEL_WIDTH - 24.0f, 46.0f, state_colors[status], states[status]);
	if (status == NX_LIVEUI_STATUS_CONNECTING && (view->now_ms / 400) % 2)
		disc(PANEL_WIDTH - 36.0f - state_width, 46.0f - CAP_HEIGHT * 0.5f, 9.0f, 0xFF7A5A1EUL);
	else
		disc(PANEL_WIDTH - 36.0f - state_width, 46.0f - CAP_HEIGHT * 0.5f, 9.0f, state_colors[status]);
	/* the title and the line under it */
	text_fit(TITLE, 24.0f, 48.0f, PANEL_WIDTH - 72.0f - state_width, C_TEXT, view->title);
	text_fit(BODY, 24.0f, 76.0f, PANEL_WIDTH - 48.0f, C_DIM, view->subtitle);
	rect(24.0f, 90.0f, PANEL_WIDTH - 24.0f, 91.0f, C_LINE);
}

static void hints(const struct nx_liveui_view *view)
{
	float x = 24.0f, baseline = PANEL_HEIGHT - 17.0f;
	int i;

	rect(24.0f, PANEL_HEIGHT - 46.0f, PANEL_WIDTH - 24.0f, PANEL_HEIGHT - 45.0f, C_LINE);
	for (i = 0; i < view->hint_count; i++)
	{
		x += button(view->hints[i].button, x, baseline) + 7.0f;
		x += text(BODY, x, baseline, C_TEXT, view->hints[i].text) + 20.0f;
	}
	/* where the screen came from: the console's own, not the game's */
	if (x < PANEL_WIDTH - 140.0f)
		text_right(BODY, PANEL_WIDTH - 24.0f, baseline, C_FAINT, "BACK + START");
}

/* the items from y down to bottom */
static void rows(const struct nx_liveui_view *view, float y, float bottom)
{
	int fit = (int)((bottom - y) / ROW), start = 0, i;
	float target;

	if (fit < 1)
		fit = 1;
	if (view->selection >= fit)
		start = view->selection - fit + 1;
	/* the bar under the chosen item, gliding to it (snapping on a new page) */
	target = y + (view->selection - start) * ROW;
	if (ui.bar_page != view->page || ui.bar_y < 0.0f || view->page_ms < 60 || ui.bar_list_y != y)
		ui.bar_y = target;
	else
		ui.bar_y += (target - ui.bar_y) * 0.4f;
	ui.bar_page = view->page;
	ui.bar_list_y = y;
	if (view->item_count && view->selection < view->item_count)
	{
		int danger = view->items[view->selection].kind == NX_LIVEUI_ITEM_DANGER;
		float top = ui.bar_y + 2.0f, end = ui.bar_y + ROW - 2.0f;

		gradient(16.0f, top, PANEL_WIDTH - 16.0f, end, danger ? 0xFFB23C33UL : 0xFF3F8F2EUL,
			danger ? 0x40B23C33UL : 0x403F8F2EUL);
		rect(16.0f, top, 20.0f, end, danger ? 0xFFF06A60UL : 0xFF8FE36BUL);
	}
	for (i = start; i < view->item_count && i - start < fit; i++)
	{
		const struct nx_liveui_item *item = &view->items[i];
		float top = y + (i - start) * ROW, baseline = top + 23.0f, x = 34.0f;
		int chosen = i == view->selection;
		unsigned long color = !item->enabled ? C_FAINT : chosen ? 0xFFFFFFFFUL :
			item->kind == NX_LIVEUI_ITEM_PRIMARY ? 0xFFA8E58FUL : item->kind == NX_LIVEUI_ITEM_DANGER ? 0xFFF29A93UL :
			C_TEXT;

		if (item->kind == NX_LIVEUI_ITEM_ACCOUNT)
		{
			char initial[2];

			/* the account's picture: a disc with its first letter */
			initial[0] = item->text[0] ? item->text[0] : '?';
			initial[1] = 0;
			disc(x + 11.0f, top + ROW * 0.5f, 24.0f, item->enabled ? 0xFF2F6E9EUL : 0xFF30363DUL);
			text_centred(BODY, x + 11.0f, top + ROW * 0.5f + CAP_HEIGHT * 0.5f, C_TEXT, initial);
			x += 34.0f;
		}
		if (item->value[0])
		{
			float value_width = width_of(BODY, item->value);
			float room = PANEL_WIDTH - 34.0f - value_width - 16.0f - x;

			text_fit(BODY, x, baseline, room, color, item->text);
			text(BODY, PANEL_WIDTH - 34.0f - value_width, baseline, chosen ? 0xFFDCEFD5UL : C_DIM, item->value);
		}
		else
			text_fit(BODY, x, baseline, PANEL_WIDTH - 34.0f - x, color, item->text);
	}
	/* more above or below: arrows at the right */
	if (view->more_above || start > 0)
		triangle(PANEL_WIDTH - 30.0f, y - 2.0f, PANEL_WIDTH - 24.0f, y - 9.0f, PANEL_WIDTH - 18.0f, y - 2.0f, C_DIM);
	if (view->more_below || start + fit < view->item_count)
	{
		float end = y + fit * ROW + 2.0f;

		triangle(PANEL_WIDTH - 30.0f, end, PANEL_WIDTH - 18.0f, end, PANEL_WIDTH - 24.0f, end + 7.0f, C_DIM);
	}
}

static void list_page(const struct nx_liveui_view *view)
{
	float y = CONTENT_TOP;

	if (view->notice[0])
		y += notice_box(y, view->notice_kind, view->notice, view->page == NX_LIVEUI_PAGE_MESSAGE ? 7 : 4) + 10.0f;
	rows(view, y, CONTENT_BOTTOM);
}

static void keyboard_page(const struct nx_liveui_view *view)
{
	float pitch = (PANEL_WIDTH - 48.0f + 4.0f) / NX_LIVEUI_KEY_COLUMNS, grid_top = 180.0f, end;
	char count[8];
	int i;

	/* the gamertag so far */
	rect(24.0f, 100.0f, PANEL_WIDTH - 24.0f, 146.0f, 0xFF0A0C0FUL);
	outline(24.0f, 100.0f, PANEL_WIDTH - 24.0f, 146.0f, 0xFF3F8F2EUL);
	end = 38.0f + (view->entry[0] ? text(TITLE, 38.0f, 134.0f, C_TEXT, view->entry) : 0.0f);
	if (!view->entry[0])
		text(BODY, 42.0f, 130.0f, C_FAINT, "Your gamertag");
	if ((view->now_ms / 530) % 2 == 0)
		rect(end + 2.0f, 110.0f, end + 4.0f, 137.0f, C_ACCENT);
	snprintf(count, sizeof(count), "%d/%d", (int)strlen(view->entry), NX_LIVEUI_GAMERTAG_MAX);
	text_right(BODY, PANEL_WIDTH - 36.0f, 130.0f, C_DIM, count);
	/* a word about it, one line */
	if (view->notice[0])
		text_fit(BODY, 26.0f, 170.0f, PANEL_WIDTH - 52.0f,
			view->notice_kind == NX_LIVEUI_NOTE_ERROR ? 0xFFF08A82UL : C_DIM, view->notice);
	/* the keys */
	for (i = 0; i < NX_LIVEUI_KEY_COUNT; i++)
	{
		const struct nx_liveui_key *key = &nx_liveui_keys[i];
		float left = 24.0f + key->column * pitch, top = grid_top + key->row * 36.0f;
		float right = left + key->span * pitch - 4.0f, bottom = top + 32.0f;
		int chosen = i == view->key, special = key->code < ' ' || key->code == ' ';
		char label[8];

		switch (key->code)
		{
		case NX_LIVEUI_KEY_SPACE: strcpy(label, "Space"); break;
		case NX_LIVEUI_KEY_DELETE: strcpy(label, "Delete"); break;
		case NX_LIVEUI_KEY_CAPS: strcpy(label, view->caps ? "ABC" : "abc"); break;
		case NX_LIVEUI_KEY_CANCEL: strcpy(label, "Cancel"); break;
		case NX_LIVEUI_KEY_DONE: strcpy(label, "Done"); break;
		default:
			label[0] = key->code >= 'A' && key->code <= 'Z' && !view->caps ? (char)(key->code + 32) : key->code;
			label[1] = 0;
			break;
		}
		if (chosen)
		{
			gradient(left, top, right, bottom, 0xFF5BB443UL, 0xFF3F8F2EUL);
			rect(left, bottom - 3.0f, right, bottom, 0xFF8FE36BUL);
		}
		else
			rect(left, top, right, bottom, key->code == NX_LIVEUI_KEY_DONE ? 0xFF24482AUL : special ? 0xFF1B2026UL :
				0xFF242A31UL);
		text_centred(BODY, (left + right) * 0.5f, top + 23.0f, chosen ? 0xFFFFFFFFUL :
			special ? C_DIM : C_TEXT, label);
	}
}

static void working_page(const struct nx_liveui_view *view)
{
	float cx = PANEL_WIDTH * 0.5f, cy = 196.0f;
	unsigned long step = view->now_ms / 85;
	int i;

	/* ten dots around a circle, a bright one going round */
	static const float ring[10][2] =
	{
		{ 0.000f, -1.000f }, { 0.588f, -0.809f }, { 0.951f, -0.309f }, { 0.951f, 0.309f }, { 0.588f, 0.809f },
		{ 0.000f, 1.000f }, { -0.588f, 0.809f }, { -0.951f, 0.309f }, { -0.951f, -0.309f }, { -0.588f, -0.809f }
	};
	for (i = 0; i < 10; i++)
	{
		int age = (int)((step - (unsigned long)i) % 10);
		unsigned long level = 255UL - (unsigned long)age * 22UL;

		disc(cx + ring[i][0] * 24.0f, cy + ring[i][1] * 24.0f, age == 0 ? 10.0f : 8.0f,
			(level << 24) | (C_ACCENT & 0x00FFFFFFUL));
	}
	text_centred(BODY, cx, 256.0f, C_TEXT, view->working);
	text_centred(BODY, cx, 282.0f, C_DIM, view->shown_ms > 0 && view->page_ms > 8000 ?
		"Still waiting for the server..." : "This takes a few seconds.");
}

/* ---------- the note in the corner */

static void toast(const struct nx_liveui_view *view)
{
	static char lines[2][LINE_CHARS];
	float in = view->toast_ms < 220 ? (float)view->toast_ms / 220.0f : 1.0f, out = 1.0f, width = 0.0f, height;
	int count = wrap(BODY, view->toast, 360.0f, lines, 2), i;
	unsigned long color = note_color(view->toast_kind);

	if (view->toast_ms > 5400)
		out = view->toast_ms >= 6000 ? 0.0f : 1.0f - (float)(view->toast_ms - 5400) / 600.0f;
	ui.alpha = in * out;
	for (i = 0; i < count; i++)
	{
		float w = width_of(BODY, lines[i]);

		if (w > width)
			width = w;
	}
	width += 44.0f;
	height = count * 22.0f + 16.0f;
	ui.origin_x = (ui.canvas_width - 40.0f - width + (1.0f - in) * (1.0f - in) * 60.0f) * ui.scale;
	ui.origin_y = 34.0f * ui.scale;
	rect(0.0f, 0.0f, width, height, C_PANEL);
	outline(0.0f, 0.0f, width, height, C_EDGE);
	rect(0.0f, 0.0f, 4.0f, height, color);
	disc(18.0f, height * 0.5f, 8.0f, color);
	for (i = 0; i < count; i++)
		text(BODY, 30.0f, 26.0f + i * 22.0f, C_TEXT, lines[i]);
}

/* ---------- before the game's fonts are loaded: the stand-in font */

static void plain_page(const struct nx_liveui_view *view)
{
	float x = (float)xr_screen_width() * 0.5f - 300.0f, y = 60.0f;
	char line[128];
	int i;

	if (x < 20.0f)
		x = 20.0f;
	xr_2d_rectangle(&ui.plain, 0.0f, 0.0f, (float)xr_screen_width(), (float)xr_screen_height(), 0, 0, 0, 0,
		0xE0000000UL);
	xr_font_print(x, y, 3.0f, 0xFF6CC24AUL, view->title);
	xr_font_print(x, y + 34.0f, 2.0f, 0xFFB0B8C0UL, view->subtitle);
	y += 64.0f;
	if (view->notice[0])
	{
		snprintf(line, sizeof(line), "%.70s", view->notice);
		xr_font_print(x, y, 2.0f, 0xFFFFFFFFUL, line);
		y += 24.0f;
	}
	if (view->page == NX_LIVEUI_PAGE_KEYBOARD)
	{
		snprintf(line, sizeof(line), "> %s_   (%c)", view->entry, view->key >= 0 && view->key < NX_LIVEUI_KEY_COUNT &&
			nx_liveui_keys[view->key].code > ' ' ? nx_liveui_keys[view->key].code : '#');
		xr_font_print(x, y, 3.0f, 0xFFFFFFFFUL, line);
		y += 32.0f;
	}
	else if (view->page == NX_LIVEUI_PAGE_WORKING)
	{
		xr_font_print(x, y, 2.0f, 0xFFFFFFFFUL, view->working);
		y += 24.0f;
	}
	for (i = 0; i < view->item_count; i++, y += 22.0f)
	{
		snprintf(line, sizeof(line), "%s %s  %s", i == view->selection ? ">" : " ", view->items[i].text,
			view->items[i].value);
		xr_font_print(x, y, 2.0f, !view->items[i].enabled ? 0xFF606060UL : i == view->selection ? 0xFF6CC24AUL :
			0xFFFFFFFFUL, line);
	}
	line[0] = 0;
	for (i = 0; i < view->hint_count; i++)
	{
		static const char *const names[] = { "A", "B", "X", "Y", "START", "LT" };
		unsigned long n = (unsigned long)strlen(line);

		snprintf(line + n, sizeof(line) - n, "%s %s   ", names[view->hints[i].button % 6], view->hints[i].text);
	}
	xr_font_print(x, y + 16.0f, 2.0f, 0xFFB0B8C0UL, line);
}

/* ---------- the frame's drawing */

void xr_liveui_draw(void)
{
	static struct nx_liveui_view view;
	const void *font;
	float height;

	if (!xr_in_frame())
		return;
	if (!nx_liveui_view(&view))
	{
		ui.bar_page = -1;
		return;
	}
	xr_reset_scissor();
	xr_2d_state_default(&ui.plain);
	ui.plain.space = XR_SPACE_PIXELS;
	ui.plain.texture = NULL;
	xr_2d_state_default(&ui.glyphs);
	ui.glyphs.space = XR_SPACE_PIXELS;
	font = glyph(BODY, 'H')->texture;
	ui.glyphs.texture = font ? xr_bitmap_texture(font) : NULL;
	ui.glyphs.filter = XR_FILTER_LINEAR;
	ui.count = 0;
	height = (float)xr_screen_height();
	ui.scale = height > 0.0f ? height / 480.0f : 1.0f;
	ui.canvas_width = (float)xr_screen_width() / ui.scale;

	if (!view.showing)
	{
		if (ui.glyphs.texture)
			toast(&view);
		return;
	}
	if (!ui.glyphs.texture)
	{
		plain_page(&view);
		return;
	}
	/* the game darkened under it, fading in */
	ui.alpha = view.shown_ms < 180 ? (float)view.shown_ms / 180.0f : 1.0f;
	ui.origin_x = ui.origin_y = 0.0f;
	rect(0.0f, 0.0f, ui.canvas_width, 480.0f, C_SHADE);
	ui.origin_x = whole((ui.canvas_width - PANEL_WIDTH) * 0.5f * ui.scale);
	ui.origin_y = whole(PANEL_TOP * ui.scale);
	header(&view);
	hints(&view);
	/* the page's contents slide in */
	{
		float t = view.page_ms < 160 ? (float)view.page_ms / 160.0f : 1.0f, shown = ui.alpha;

		ui.origin_x += whole((1.0f - t) * (1.0f - t) * 18.0f * ui.scale);
		ui.alpha = shown * (0.25f + 0.75f * t);
		switch (view.page)
		{
		case NX_LIVEUI_PAGE_KEYBOARD:
			keyboard_page(&view);
			break;
		case NX_LIVEUI_PAGE_WORKING:
			working_page(&view);
			break;
		default:
			list_page(&view);
			break;
		}
	}
}
