#pragma once

#include "Core/LauncherTypes.h"
#include "Render/BitmapFont.h"

namespace Launcher
{
    namespace UI
    {
        // ---- Screen metrics -------------------------------------------------------------------
        // The canvas is always 480 units tall with a ~7.5% title-safe inset: a TV overscans, and
        // anything outside that rect is not reliably visible. At 640x480 a unit is a pixel and the
        // canvas is 640 wide. At 720p a unit is 1.5 pixels and the canvas is 853 wide, so layouts
        // anchor to gfScreenW / gfSafeR and never assume 640.
        static const float KF_SCREEN_H = 480.0f;
        static const float KF_SAFE_L = 48.0f;
        static const float KF_SAFE_T = 36.0f;
        static const float KF_SAFE_B = 444.0f;
        static const float KF_SAFE_H = KF_SAFE_B - KF_SAFE_T; // 408
        extern float gfScreenW;
        extern float gfSafeR;
        extern float gfSafeW;

        // Back buffer size in pixels. Call before UI_Init; the default is 640x480.
        void UI_SetDisplay(uint32_t luPixelW, uint32_t luPixelH);

        // The animated scene is the surface, so chrome is ink, type and one accent. Scrims are
        // gradients of KU_RGB_SCRIM under text; only decisions get KU_COL_SHEET, which is opaque
        // so nothing behind a decision ghosts through it.
        static const uint32_t KU_RGB_SCRIM = 0x05080C;
        static const uint32_t KU_COL_SHEET = 0xFF0A0F14;
        static const uint32_t KU_COL_FIELD = 0x16FFFFFF;
        static const uint32_t KU_COL_RULE = 0x38FFFFFF;
        static const uint32_t KU_COL_ACCENT = 0xFF96DCC3;
        static const uint32_t KU_COL_ON_ACCENT = 0xFF081014;
        static const uint32_t KU_COL_TEXT = 0xFFF2F0E8;
        static const uint32_t KU_COL_TEXT_DIM = 0xFFB9C1C4;
        static const uint32_t KU_COL_TEXT_FAINT = 0xFF87949A;
        static const uint32_t KU_COL_WARN = 0xFFF2C46D;
        static const uint32_t KU_COL_BAD = 0xFFFF8E7E;

        // Restrained Xbox controller glyph tints (recognizable without candy-bright chrome).
        static const uint32_t KU_COL_BTN_A = 0xFF68BA82;
        static const uint32_t KU_COL_BTN_B = 0xFFCB6762;
        static const uint32_t KU_COL_BTN_X = 0xFF6C9DD0;
        static const uint32_t KU_COL_BTN_Y = 0xFFD4B25E;

        // Display glyphs (E_UI) put their cap top this far below the draw y and want this line step.
        static const float KF_DISPLAY_CAP = 4.0f;
        static const float KF_DISPLAY_STEP = 34.0f;

        enum class EButtonGlyph : uint8_t
        {
            E_A = 0,
            E_B,
            E_X,
            E_Y,
            E_LT,
            E_RT,
            E_START,
            E_BACK,
            E_LR,
            E_UD,
            E_COUNT
        };

        // ---- Lifetime -------------------------------------------------------------------------
        void UI_Init(void* lpDevice);
        void UI_Shutdown();

        // Establishes EVERY render state the 2D pass depends on, inheriting nothing.
        void UI_Set2DState(void* lpDevice);

        // Global alpha multiplier applied to all primitives & text (used for Showcase fades and
        // smooth tab/modal transitions). Always reset to 1.0f when done.
        void UI_SetAlphaScale(float lfScale);
        float UI_GetAlphaScale();

        // The accent follows the active scene; the shell sets it once per frame.
        void UI_SetAccent(uint32_t luArgb);
        uint32_t UI_Accent();

        // ---- Primitives -----------------------------------------------------------------------
        // Horizontal strokes should be at least 2 px tall: one scanline flickers on an interlaced TV.
        void UI_Rect(float lfX, float lfY, float lfW, float lfH, uint32_t luArgb);

        void UI_RectGradient(float lfX, float lfY, float lfW, float lfH,
            uint32_t luTL, uint32_t luTR, uint32_t luBR, uint32_t luBL);

        // Vertical KU_RGB_SCRIM gradient that keeps type readable over any scene.
        void UI_Scrim(float lfX, float lfY, float lfW, float lfH, float lfTopAlpha, float lfBottomAlpha);

        // ---- Clipping -------------------------------------------------------------------------
        void UI_SetClip(float lfX, float lfY, float lfW, float lfH);
        void UI_ClearClip();

        // ---- Composite Widgets ----------------------------------------------------------------
        void UI_Bar(float lfX, float lfY, float lfW, float lfH, float lfFill01,
            uint32_t luFg, uint32_t luBg);

        enum class ERowState : uint8_t
        {
            E_REST = 0,
            E_FOCUS, // the cursor: a solid bar with dark ink
            E_GHOST  // selected, but the cursor is in another pane
        };

        // One selectable line with an optional right-aligned value. Focus is inverse video in
        // luColor, which stays unmistakable through composite blur. Returns the ink colour for
        // anything else the caller draws on the row.
        uint32_t UI_Row(float lfX, float lfY, float lfW, float lfH, ERowState leState, uint32_t luColor,
            const char* lpLabel, const char* lpValue, float lfIndent = 12.0f);

        // Brightening sweep over a focused row while a hold-to-confirm action charges.
        void UI_HoldBar(float lfX, float lfY, float lfW, float lfH, float lfFill01);

        // Stepped meter: one segment per press of the control behind it. Returns the width drawn.
        float UI_Segments(float lfX, float lfY, uint32_t luCount, uint32_t luFilled,
            uint32_t luOnCol, uint32_t luOffCol);

        // An original Xbox pad control (round jewel face button, L/R trigger, oval START/BACK,
        // D-pad) with an optional label. lfY is the top of an 18-unit text line. Returns the width.
        float UI_ButtonBadge(float lfX, float lfY, EButtonGlyph leGlyph,
            const char* lpLabel, uint32_t luLabelCol);

        float UI_ButtonBadgeWidth(EButtonGlyph leGlyph, const char* lpLabel);

        // Slim vertical position marker for lists.
        void UI_Scrollbar(float lfX, float lfY, float lfH,
            float lfNormPos, float lfNormSize, uint32_t luAccentCol);

        // lpTexture is an IDirect3DTexture8*. Sets LINEAR filtering for the draw and hands POINT back.
        void UI_Texture(void* lpTexture, float lfX, float lfY, float lfW, float lfH, uint32_t luTint);

        // ---- Text -----------------------------------------------------------------------------
        // E_DEBUG selects dashboard body text, E_UI the condensed display face (set it in
        // capitals). The engine's font atlases remain a fallback. Keep the scale at 1: at 720p a
        // second pair of atlases baked at 1.5x is drawn pixel-for-pixel instead of being stretched.
        void UI_Text(Render::EBitmapFont leFont, float lfX, float lfY, float lfScale,
            const char* lpText, uint32_t luArgb);

        void UI_TextCentered(Render::EBitmapFont leFont, float lfCenterX, float lfY, float lfScale,
            const char* lpText, uint32_t luArgb);

        void UI_TextRight(Render::EBitmapFont leFont, float lfRightX, float lfY, float lfScale,
            const char* lpText, uint32_t luArgb);

        // Draws at most lfMaxW pixels, appending ".." when it has to cut.
        void UI_TextClipped(Render::EBitmapFont leFont, float lfX, float lfY, float lfScale,
            float lfMaxW, const char* lpText, uint32_t luArgb);

        // Word-wraps text cleanly across up to luMaxLines lines; appends ".." on the final line if
        // anything remains. Returns the number of lines drawn.
        uint32_t UI_TextWrapped(Render::EBitmapFont leFont, float lfX, float lfY, float lfScale,
            float lfMaxW, uint32_t luMaxLines, float lfLineStep, const char* lpText, uint32_t luArgb);

        float UI_TextWidth(Render::EBitmapFont leFont, float lfScale, const char* lpText);
        float UI_TextHeight(Render::EBitmapFont leFont, float lfScale);

        // Close any open font bracket. Call once before EndScene.
        void UI_Flush();

        // ---- Small helpers used across the shell ----------------------------------------------
        uint32_t UI_Argb(float lfA, uint32_t luRgb);
        uint32_t UI_ScaleAlpha(uint32_t luArgb, float lfScale);
        uint32_t UI_LerpColor(uint32_t luA, uint32_t luB, float lfT);
        float UI_Approach(float lfCurrent, float lfTarget, float lfRate, float lfDelta);
    }
}
