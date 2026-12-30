#include "Pch/LauncherPch.h"
#include "LauncherUI.h"
#include "Core/Log.h"
#include "LauncherBodyAtlas.h"
#include "LauncherHeadingAtlas.h"
#include "LauncherBodyHDAtlas.h"
#include "LauncherHeadingHDAtlas.h"
#if !LAUNCHER_PC || !defined(LAUNCHER_ENABLE_ASSERTS) || !defined(LAUNCHER_PREVIEW)
#include <xgraphics.h>
#endif

#include <math.h>

// Launcher widget layer. Deliberately NOT Engine/Render/Screen2D: that header drags
// XboxRenderDevice.cpp into MSVC builds and breaks Makefile.xbox parity.
namespace Launcher
{
    namespace UI
    {
        struct UIVert
        {
            float x, y, z;
            uint32_t color;
        };

        struct UITexVert
        {
            float x, y, z;
            uint32_t color;
            float u, v;
        };

        static const uint32_t KU_FVF_FLAT = D3DFVF_XYZ | D3DFVF_DIFFUSE;
        static const uint32_t KU_FVF_TEX = D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1;

        static LPDIRECT3DDEVICE8 spDevice = nullptr;
        static bool sbFontOpen = false;
        static float sfAlphaScale = 1.0f;
        static uint32_t suAccent = KU_COL_ACCENT;
        static float sfPixel = 1.0f; // pixels per canvas unit

        float gfScreenW = 640.0f;
        float gfSafeR = 592.0f;
        float gfSafeW = 544.0f;

        // Every buffer here is file-static. This XBE links /stack:65536 - nothing UI-sized goes on
        // the stack.
        static UIVert saVerts[192];
        static UITexVert saTexVerts[6];
        static UITexVert saGlyphVerts[192 * 6];
        static char sacClip[192];
        static char sacWrapLine[192];

        static const uint32_t KU_SHAPES = 64;
        static const float KF_GLYPH = 20.0f; // face button, D-pad and START height
        static const float KF_TRIGGER_W = 24.0f;
        static uint8_t sauShapes[KU_SHAPES * KU_SHAPES];
        static LPDIRECT3DTEXTURE8 spShapes = nullptr;

        struct DashboardFont
        {
            uint32_t uWidth, uHeight, uCellW, uCellH;
            uint32_t uTop, uInkH;
            float fUnit; // canvas units per texel
            const uint8_t* pAdvances;
            const uint8_t* pPixels;
            LPDIRECT3DTEXTURE8 pTexture;
        };

        // Body and display face, once per pixel scale. Only the active pair is uploaded.
        static const float KF_HD_PIXEL = 1.5f;

        static DashboardFont saFontSets[2][2] = {
            { { KU_NXBODY_ATLAS_WIDTH, KU_NXBODY_ATLAS_HEIGHT, KU_NXBODY_CELL_WIDTH, KU_NXBODY_CELL_HEIGHT,
                  2, 19, 1.0f, KAU8_NXBODY_ADVANCE, KAU8_NXBODY_ATLAS_DATA, nullptr },
                { KU_NXHEADING_ATLAS_WIDTH, KU_NXHEADING_ATLAS_HEIGHT, KU_NXHEADING_CELL_WIDTH, KU_NXHEADING_CELL_HEIGHT,
                    2, 39, 1.0f, KAU8_NXHEADING_ADVANCE, KAU8_NXHEADING_ATLAS_DATA, nullptr } },
            { { KU_NXBODYHD_ATLAS_WIDTH, KU_NXBODYHD_ATLAS_HEIGHT, KU_NXBODYHD_CELL_WIDTH, KU_NXBODYHD_CELL_HEIGHT,
                  3, 28, 1.0f / KF_HD_PIXEL, KAU8_NXBODYHD_ADVANCE, KAU8_NXBODYHD_ATLAS_DATA, nullptr },
                { KU_NXHEADINGHD_ATLAS_WIDTH, KU_NXHEADINGHD_ATLAS_HEIGHT, KU_NXHEADINGHD_CELL_WIDTH, KU_NXHEADINGHD_CELL_HEIGHT,
                    3, 58, 1.0f / KF_HD_PIXEL, KAU8_NXHEADINGHD_ADVANCE, KAU8_NXHEADINGHD_ATLAS_DATA, nullptr } }
        };

        static DashboardFont* saFonts = saFontSets[0];

        // ---- helpers --------------------------------------------------------------------------

        static float Clamp01(float lfV)
        {
            if (lfV < 0.0f)
                return 0.0f;

            if (lfV > 1.0f)
                return 1.0f;

            return lfV;
        }

        uint32_t UI_Argb(float lfA, uint32_t luRgb)
        {
            lfA = Clamp01(lfA);
            return (static_cast<uint32_t>(lfA * 255.0f) << 24) | (luRgb & 0x00FFFFFFu);
        }

        uint32_t UI_ScaleAlpha(uint32_t luArgb, float lfScale)
        {
            if (lfScale >= 0.999f)
                return luArgb;

            if (lfScale <= 0.001f)
                return luArgb & 0x00FFFFFFu;

            uint32_t luA = (luArgb >> 24) & 0xFFu;
            uint32_t luOutA = static_cast<uint32_t>(static_cast<float>(luA) * lfScale);

            if (luOutA > 255u)
                luOutA = 255u;

            return (luOutA << 24) | (luArgb & 0x00FFFFFFu);
        }

        static uint32_t ApplyGlobalAlpha(uint32_t luArgb)
        {
            return UI_ScaleAlpha(luArgb, sfAlphaScale);
        }

        uint32_t UI_LerpColor(uint32_t luA, uint32_t luB, float lfT)
        {
            lfT = Clamp01(lfT);
            uint32_t luOut = 0;

            for (uint32_t i = 0; i < 4; ++i)
            {
                uint32_t luShift = i * 8u;
                float a = static_cast<float>((luA >> luShift) & 0xFFu);
                float b = static_cast<float>((luB >> luShift) & 0xFFu);
                luOut |= static_cast<uint32_t>(a + (b - a) * lfT) << luShift;
            }

            return luOut;
        }

        // Frame-rate-independent exponential approach anchored to 30 Hz.
        float UI_Approach(float lfCurrent, float lfTarget, float lfRate, float lfDelta)
        {
            float lfAlpha = 1.0f - powf(1.0f - lfRate, lfDelta * 30.0f);
            return lfCurrent + (lfTarget - lfCurrent) * lfAlpha;
        }

        void UI_SetAlphaScale(float lfScale)
        {
            sfAlphaScale = Clamp01(lfScale);
        }

        float UI_GetAlphaScale()
        {
            return sfAlphaScale;
        }

        void UI_SetAccent(uint32_t luArgb)
        {
            suAccent = luArgb | 0xFF000000u;
        }

        uint32_t UI_Accent()
        {
            return suAccent;
        }

        // ---- lifetime -------------------------------------------------------------------------

        // Swizzle only aligned CPU staging memory.
        static LPDIRECT3DTEXTURE8 UploadA8(const uint8_t* lpSource, uint32_t luW, uint32_t luH)
        {
            LPDIRECT3DTEXTURE8 lpTexture = nullptr;
            uint8_t* lpPixels = static_cast<uint8_t*>(_aligned_malloc(luW * luH, 16));
            HRESULT liResult = spDevice->CreateTexture(luW, luH, 1, 0, D3DFMT_A8, D3DPOOL_MANAGED, &lpTexture);
            D3DLOCKED_RECT lLock = {};

            if (lpPixels && SUCCEEDED(liResult) && SUCCEEDED(lpTexture->LockRect(0, &lLock, nullptr, 0)))
            {
                memcpy(lpPixels, lpSource, luW * luH);
                XGSwizzleRect(lpPixels, luW, nullptr, lLock.pBits, luW, luH, nullptr, 1);
                lpTexture->UnlockRect(0);
            }
            else if (SUCCEEDED(liResult) && lpTexture)
            {
                lpTexture->Release();
                lpTexture = nullptr;
            }

            _aligned_free(lpPixels);
            return lpTexture;
        }

        // The original Xbox pad's shapes as one 64x64 coverage mask, baked at the display's pixel
        // scale so edges are antialiased and every piece draws texel-for-pixel. Cells, by pixel
        // origin: a 20-unit disc at 0,0; a dome shade for it at 32,0; the left trigger at 0,32.
        static void BakeShapes()
        {
            for (uint32_t y = 0; y < KU_SHAPES; ++y)
            {
                for (uint32_t x = 0; x < KU_SHAPES; ++x)
                {
                    const bool lbTrigger = y >= 32;
                    const float lfX = ((lbTrigger
                        ? x
                        : (x & 31u))
                                          + 0.5f)
                        / sfPixel;
                    const float lfY = ((y & 31u) + 0.5f) / sfPixel;
                    float lfDist = 0.0f; // signed distance to the shape's edge, in canvas units
                    float lfTone = 1.0f;

                    if (lbTrigger)
                    {
                        // A rounded box whose outer top corner is one big shoulder.
                        const float lfPX = lfX - KF_TRIGGER_W * 0.5f, lfPY = lfY - KF_GLYPH * 0.5f;
                        const float lfR = (lfPX < 0.0f && lfPY < 0.0f)
                            ? 10.0f
                            : 3.0f;
                        const float lfQX = fabsf(lfPX) - KF_TRIGGER_W * 0.5f + lfR;
                        const float lfQY = fabsf(lfPY) - KF_GLYPH * 0.5f + lfR;
                        const float lfOutX = lfQX > 0.0f
                            ? lfQX
                            : 0.0f;
                        const float lfOutY = lfQY > 0.0f
                            ? lfQY
                            : 0.0f;
                        const float lfIn = lfQX > lfQY
                            ? lfQX
                            : lfQY;
                        lfDist = sqrtf(lfOutX * lfOutX + lfOutY * lfOutY) - lfR + (lfIn < 0.0f
                            ? lfIn
                            : 0.0f);
                    }
                    else
                    {
                        const float lfR = KF_GLYPH * 0.5f;
                        lfDist = sqrtf((lfX - lfR) * (lfX - lfR) + (lfY - lfR) * (lfY - lfR)) - lfR;

                        if (x >= 32)
                        {
                            // Deepens away from a light at the upper left: the dome of a jewel button.
                            const float lfDX = lfX - 7.0f, lfDY = lfY - 6.0f;
                            const float lfT = Clamp01((sqrtf(lfDX * lfDX + lfDY * lfDY) - 4.0f) / 10.0f);
                            lfTone = lfT * lfT * (3.0f - 2.0f * lfT);
                        }
                    }

                    sauShapes[y * KU_SHAPES + x] = static_cast<uint8_t>(Clamp01(0.5f - lfDist * sfPixel) * lfTone * 255.0f);
                }
            }
        }

        void UI_SetDisplay(uint32_t luPixelW, uint32_t luPixelH)
        {
            sfPixel = static_cast<float>(luPixelH) / KF_SCREEN_H;
            gfScreenW = static_cast<float>(luPixelW) / sfPixel;
            gfSafeR = gfScreenW - KF_SAFE_L;
            gfSafeW = gfSafeR - KF_SAFE_L;
        }

        void UI_Init(void* lpDevice)
        {
            spDevice = static_cast<LPDIRECT3DDEVICE8>(lpDevice);
            sbFontOpen = false;
            sfAlphaScale = 1.0f;
            saFonts = saFontSets[sfPixel > 1.25f
                ? 1
                : 0];

            // Two A8 atlases: 256 KB at 640x480, 640 KB at 720p.
            for (uint32_t i = 0; i < 2; ++i)
            {
                DashboardFont& lrFont = saFonts[i];
                lrFont.pTexture = UploadA8(lrFont.pPixels, lrFont.uWidth, lrFont.uHeight);

                if (!lrFont.pTexture)
                {
                    LAUNCHER_WARN(RENDER, "Dashboard font unavailable; using built-in font");
                }
            }

            BakeShapes();
            spShapes = UploadA8(sauShapes, KU_SHAPES, KU_SHAPES);
        }

        void UI_Shutdown()
        {
            UI_Flush();

            for (uint32_t i = 0; i < 2; ++i)
            {
                if (saFonts[i].pTexture)
                {
                    saFonts[i].pTexture->Release();
                    saFonts[i].pTexture = nullptr;
                }
            }

            if (spShapes)
            {
                spShapes->Release();
                spShapes = nullptr;
            }

            spDevice = nullptr;
            sfAlphaScale = 1.0f;
        }

        void UI_SetClip(float lfX, float lfY, float lfW, float lfH)
        {
            if (!spDevice)
                return;

            UI_Flush();

            float lfX1 = lfX + lfW, lfY1 = lfY + lfH;

            if (lfX < 0.0f)
                lfX = 0.0f;

            if (lfY < 0.0f)
                lfY = 0.0f;

            if (lfX1 > gfScreenW)
                lfX1 = gfScreenW;

            if (lfY1 > KF_SCREEN_H)
                lfY1 = KF_SCREEN_H;

            if (lfX1 <= lfX || lfY1 <= lfY)
            {
                UI_ClearClip();
                return;
            }

            D3DRECT lRect;
            lRect.x1 = static_cast<LONG>(lfX * sfPixel);
            lRect.y1 = static_cast<LONG>(lfY * sfPixel);
            lRect.x2 = static_cast<LONG>(lfX1 * sfPixel);
            lRect.y2 = static_cast<LONG>(lfY1 * sfPixel);
            spDevice->SetScissors(1, FALSE, &lRect);
        }

        void UI_ClearClip()
        {
            if (!spDevice)
                return;

            UI_Flush();

            // Count 0 DISABLES scissoring so 1280x960 BackgroundPost is never clipped.
            spDevice->SetScissors(0, FALSE, nullptr);
        }

        void UI_Set2DState(void* lpDevice)
        {
            LPDIRECT3DDEVICE8 lpDev = static_cast<LPDIRECT3DDEVICE8>(lpDevice);

            if (!lpDev)
                return;

            // Half-pixel offset is load-bearing for crisp POINT-sampled glyphs on real NV2A.
            D3DMATRIX lOrtho = {};
            lOrtho._11 = 2.0f / gfScreenW;
            lOrtho._22 = -2.0f / KF_SCREEN_H;
            lOrtho._33 = 1.0f;
            lOrtho._41 = -1.0f - (1.0f / (gfScreenW * sfPixel));
            lOrtho._42 = 1.0f + (1.0f / (KF_SCREEN_H * sfPixel));
            lOrtho._44 = 1.0f;

            D3DMATRIX lId = {};
            lId._11 = lId._22 = lId._33 = lId._44 = 1.0f;

            lpDev->SetTransform(D3DTS_WORLD, &lId);
            lpDev->SetTransform(D3DTS_VIEW, &lId);
            lpDev->SetTransform(D3DTS_PROJECTION, &lOrtho);

            lpDev->SetRenderState(D3DRS_ZENABLE, FALSE);
            lpDev->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            lpDev->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);

            lpDev->SetRenderState(D3DRS_LIGHTING, FALSE);
            lpDev->SetRenderState(D3DRS_FOGENABLE, FALSE);
            lpDev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
            lpDev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);

            lpDev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            lpDev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            lpDev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);

            lpDev->SetTexture(0, nullptr);
            lpDev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            lpDev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            lpDev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            lpDev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
            lpDev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            lpDev->SetVertexShader(KU_FVF_FLAT);

            sbFontOpen = false;
        }

        static void BeginFlat()
        {
            if (!spDevice)
                return;

            if (sbFontOpen)
            {
                Render::BitmapFontEndDraw();
                sbFontOpen = false;
            }

            spDevice->SetTexture(0, nullptr);
            spDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            spDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
            spDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
            spDevice->SetVertexShader(KU_FVF_FLAT);
        }

        static void BeginText()
        {
            if (!spDevice)
                return;

            if (!sbFontOpen)
            {
                Render::BitmapFontBeginDraw();
                sbFontOpen = true;
            }
        }

        // A8 coverage times vertex colour, one texel per pixel.
        static void BeginMask(LPDIRECT3DTEXTURE8 lpTexture)
        {
            BeginFlat();
            spDevice->SetTexture(0, lpTexture);
            spDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
            spDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
            spDevice->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_POINT);
            spDevice->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
            spDevice->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
            spDevice->SetTextureStageState(0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
            spDevice->SetVertexShader(KU_FVF_TEX);
        }

        void UI_Flush()
        {
            if (sbFontOpen)
            {
                Render::BitmapFontEndDraw();
                sbFontOpen = false;
            }
        }

        // ---- primitives -----------------------------------------------------------------------

        static void EmitQuad(float lfX, float lfY, float lfW, float lfH,
            uint32_t luTL, uint32_t luTR, uint32_t luBR, uint32_t luBL,
            UIVert* lpOut)
        {
            float lfX1 = lfX + lfW;
            float lfY1 = lfY + lfH;
            lpOut[0] = { lfX, lfY, 0.0f, luTL };
            lpOut[1] = { lfX1, lfY, 0.0f, luTR };
            lpOut[2] = { lfX1, lfY1, 0.0f, luBR };
            lpOut[3] = { lfX, lfY, 0.0f, luTL };
            lpOut[4] = { lfX1, lfY1, 0.0f, luBR };
            lpOut[5] = { lfX, lfY1, 0.0f, luBL };
        }

        void UI_RectGradient(float lfX, float lfY, float lfW, float lfH,
            uint32_t luTL, uint32_t luTR, uint32_t luBR, uint32_t luBL)
        {
            if (!spDevice || lfW <= 0.0f || lfH <= 0.0f || sfAlphaScale <= 0.001f)
                return;

            BeginFlat();
            EmitQuad(lfX, lfY, lfW, lfH,
                ApplyGlobalAlpha(luTL), ApplyGlobalAlpha(luTR),
                ApplyGlobalAlpha(luBR), ApplyGlobalAlpha(luBL), saVerts);
            spDevice->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, saVerts, sizeof(UIVert));
        }

        void UI_Rect(float lfX, float lfY, float lfW, float lfH, uint32_t luArgb)
        {
            UI_RectGradient(lfX, lfY, lfW, lfH, luArgb, luArgb, luArgb, luArgb);
        }

        void UI_Scrim(float lfX, float lfY, float lfW, float lfH, float lfTopAlpha, float lfBottomAlpha)
        {
            const uint32_t luTop = UI_Argb(lfTopAlpha, KU_RGB_SCRIM);
            const uint32_t luBottom = UI_Argb(lfBottomAlpha, KU_RGB_SCRIM);
            UI_RectGradient(lfX, lfY, lfW, lfH, luTop, luTop, luBottom, luBottom);
        }

        void UI_Bar(float lfX, float lfY, float lfW, float lfH, float lfFill01,
            uint32_t luFg, uint32_t luBg)
        {
            lfFill01 = Clamp01(lfFill01);
            UI_Rect(lfX, lfY, lfW, lfH, luBg);

            if (lfFill01 > 0.0f)
                UI_Rect(lfX, lfY, lfW * lfFill01, lfH, luFg);
        }

        uint32_t UI_Row(float lfX, float lfY, float lfW, float lfH, ERowState leState, uint32_t luColor,
            const char* lpLabel, const char* lpValue, float lfIndent)
        {
            const bool lbFocus = leState == ERowState::E_FOCUS;
            const uint32_t luInk = lbFocus
                ? KU_COL_ON_ACCENT
                : KU_COL_TEXT;

            if (lbFocus)
            {
                UI_Rect(lfX, lfY, lfW, lfH, luColor);
            }
            else if (leState == ERowState::E_GHOST)
            {
                UI_Rect(lfX, lfY, lfW, lfH, UI_Argb(0.24f, luColor));
            }

            const float lfTextY = lfY + (lfH - UI_TextHeight(Render::EBitmapFont::E_DEBUG, 1.0f)) * 0.5f;
            float lfValueW = 0.0f;

            if (lpValue && lpValue[0])
            {
                lfValueW = UI_TextWidth(Render::EBitmapFont::E_DEBUG, 1.0f, lpValue) + 14.0f;
                UI_TextRight(Render::EBitmapFont::E_DEBUG, lfX + lfW - 12.0f, lfTextY, 1.0f, lpValue, luInk);
            }

            UI_TextClipped(Render::EBitmapFont::E_DEBUG, lfX + lfIndent, lfTextY, 1.0f,
                lfW - lfIndent - 12.0f - lfValueW, lpLabel,
                leState == ERowState::E_REST
                    ? KU_COL_TEXT_DIM
                    : luInk);
            return luInk;
        }

        void UI_HoldBar(float lfX, float lfY, float lfW, float lfH, float lfFill01)
        {
            UI_Rect(lfX, lfY, lfW * Clamp01(lfFill01), lfH, 0x66FFFFFF);
        }

        float UI_Segments(float lfX, float lfY, uint32_t luCount, uint32_t luFilled,
            uint32_t luOnCol, uint32_t luOffCol)
        {
            for (uint32_t i = 0; i < luCount; ++i)
            {
                UI_Rect(lfX + static_cast<float>(i) * 7.0f, lfY, 5.0f, 12.0f,
                    i < luFilled
                        ? luOnCol
                        : luOffCol);
            }

            return static_cast<float>(luCount) * 7.0f - 2.0f;
        }

        // ---- controller glyphs ----------------------------------------------------------------
        // Drawn after the original Xbox pad: round jewel face buttons with the letter inside, black
        // triggers marked L and R, a small oval START and BACK, and a round D-pad.
        static const char* const KAPC_GLYPH_TEXT[] = { "A", "B", "X", "Y", "L", "R", "START", "BACK", "", "" };
        static const uint32_t KAU_FACE_COLORS[] = { KU_COL_BTN_A, KU_COL_BTN_B, KU_COL_BTN_X, KU_COL_BTN_Y };
        static const uint32_t KU_COL_PAD = 0xFF2A353D; // the pad's black plastic, lifted to read on a dark sheet

        // One piece of the shape mask. luOX/luOY is the cell's pixel origin; the rest is in canvas
        // units and must land on whole pixels.
        static void Shape(uint32_t luOX, uint32_t luOY, float lfSubX, float lfX, float lfY, float lfW, float lfH,
            uint32_t luArgb, bool lbMirror = false)
        {
            if (!spDevice || sfAlphaScale <= 0.001f)
                return;

            if (!spShapes)
            {
                UI_Rect(lfX, lfY, lfW, lfH, luArgb);
                return;
            }

            BeginMask(spShapes);

            const uint32_t luCol = ApplyGlobalAlpha(luArgb);
            const float lfX1 = lfX + lfW, lfY1 = lfY + lfH;
            float lfU = (luOX + lfSubX * sfPixel) / KU_SHAPES;
            float lfU1 = lfU + lfW * sfPixel / KU_SHAPES;
            const float lfV = static_cast<float>(luOY) / KU_SHAPES;
            const float lfV1 = lfV + lfH * sfPixel / KU_SHAPES;

            if (lbMirror)
            {
                const float lfSwap = lfU;
                lfU = lfU1;
                lfU1 = lfSwap;
            }

            saTexVerts[0] = { lfX, lfY, 0.0f, luCol, lfU, lfV };
            saTexVerts[1] = { lfX1, lfY, 0.0f, luCol, lfU1, lfV };
            saTexVerts[2] = { lfX1, lfY1, 0.0f, luCol, lfU1, lfV1 };
            saTexVerts[3] = saTexVerts[0];
            saTexVerts[4] = saTexVerts[2];
            saTexVerts[5] = { lfX, lfY1, 0.0f, luCol, lfU, lfV1 };
            spDevice->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, saTexVerts, sizeof(UITexVert));
            spDevice->SetTexture(0, nullptr);
        }

        static float GlyphWidth(EButtonGlyph leGlyph)
        {
            switch (leGlyph)
            {
                case EButtonGlyph::E_LT:
                case EButtonGlyph::E_RT:
                    return KF_TRIGGER_W;
                case EButtonGlyph::E_START:
                case EButtonGlyph::E_BACK:
                    return UI_TextWidth(Render::EBitmapFont::E_DEBUG, 1.0f,
                               KAPC_GLYPH_TEXT[static_cast<uint32_t>(leGlyph)])
                        + 18.0f;
                default:
                    return KF_GLYPH;
            }
        }

        float UI_ButtonBadgeWidth(EButtonGlyph leGlyph, const char* lpLabel)
        {
            float lfWidth = GlyphWidth(leGlyph);

            if (lpLabel && lpLabel[0])
                lfWidth += 6.0f + UI_TextWidth(Render::EBitmapFont::E_DEBUG, 1.0f, lpLabel);

            return lfWidth;
        }

        float UI_ButtonBadge(float lfX, float lfY, EButtonGlyph leGlyph,
            const char* lpLabel, uint32_t luLabelCol)
        {
            const uint32_t luIndex = static_cast<uint32_t>(leGlyph) < static_cast<uint32_t>(EButtonGlyph::E_COUNT)
                ? static_cast<uint32_t>(leGlyph)
                : 0;
            const char* lpText = KAPC_GLYPH_TEXT[luIndex];
            const float lfW = GlyphWidth(leGlyph);
            const float lfTh = UI_TextHeight(Render::EBitmapFont::E_DEBUG, 1.0f);
            const float lfTextY = lfY + (18.0f - lfTh) * 0.5f;
            uint32_t luInk = KU_COL_TEXT;

            // Shapes are 20 units tall, centred on the 18-unit line the callers lay out, and start on
            // a whole pixel so mask pieces and plain rects stay registered.
            lfX = floorf(lfX * sfPixel + 0.5f) / sfPixel;
            const float lfTop = floorf((lfY - 1.0f) * sfPixel + 0.5f) / sfPixel;

            if (luIndex < 4)
            {
                Shape(0, 0, 0.0f, lfX, lfTop, KF_GLYPH, KF_GLYPH, KAU_FACE_COLORS[luIndex]);
                Shape(32, 0, 0.0f, lfX, lfTop, KF_GLYPH, KF_GLYPH, 0x40000000);
                luInk = KU_COL_ON_ACCENT;
            }
            else if (leGlyph == EButtonGlyph::E_LT || leGlyph == EButtonGlyph::E_RT)
            {
                Shape(0, 32, 0.0f, lfX, lfTop, KF_TRIGGER_W, KF_GLYPH, KU_COL_PAD, leGlyph == EButtonGlyph::E_RT);
            }
            else if (leGlyph == EButtonGlyph::E_START || leGlyph == EButtonGlyph::E_BACK)
            {
                const float lfCap = KF_GLYPH * 0.5f;
                Shape(0, 0, 0.0f, lfX, lfTop, lfCap, KF_GLYPH, KU_COL_PAD);
                UI_Rect(lfX + lfCap, lfTop, lfW - KF_GLYPH, KF_GLYPH, KU_COL_PAD);
                Shape(0, 0, lfCap, lfX + lfW - lfCap, lfTop, lfCap, KF_GLYPH, KU_COL_PAD);
            }
            else
            {
                // D-pad: the bar to press is lit.
                const bool lbAcross = leGlyph == EButtonGlyph::E_LR;
                Shape(0, 0, 0.0f, lfX, lfTop, KF_GLYPH, KF_GLYPH, KU_COL_PAD);
                UI_Rect(lfX + (lbAcross
                    ? 8.0f
                    : 2.0f),
                    lfTop + (lbAcross
                        ? 2.0f
                        : 8.0f),
                    lbAcross
                        ? 4.0f
                        : 16.0f,
                    lbAcross
                        ? 16.0f
                        : 4.0f,
                    0xFF64727A);
                UI_Rect(lfX + (lbAcross
                    ? 2.0f
                    : 8.0f),
                    lfTop + (lbAcross
                        ? 8.0f
                        : 2.0f),
                    lbAcross
                        ? 16.0f
                        : 4.0f,
                    lbAcross
                        ? 4.0f
                        : 16.0f,
                    KU_COL_TEXT);
            }

            const float lfTextX = lfX + (lfW - UI_TextWidth(Render::EBitmapFont::E_DEBUG, 1.0f, lpText)) * 0.5f;
            UI_Text(Render::EBitmapFont::E_DEBUG, lfTextX, lfTextY, 1.0f, lpText, luInk);

            // Face letters are struck twice, a pixel apart: the body face is too light to read as
            // the letter moulded into a button.
            if (luIndex < 4)
            {
                UI_Text(Render::EBitmapFont::E_DEBUG, lfTextX + 1.0f / sfPixel, lfTextY, 1.0f, lpText, luInk);
            }

            float lfUsed = lfW;

            if (lpLabel && lpLabel[0])
            {
                UI_Text(Render::EBitmapFont::E_DEBUG, lfX + lfW + 6.0f, lfTextY, 1.0f, lpLabel, luLabelCol);
                lfUsed += 6.0f + UI_TextWidth(Render::EBitmapFont::E_DEBUG, 1.0f, lpLabel);
            }

            return lfUsed;
        }

        void UI_Scrollbar(float lfX, float lfY, float lfH,
            float lfNormPos, float lfNormSize, uint32_t luAccentCol)
        {
            if (lfH <= 8.0f || lfNormSize >= 0.999f)
                return;

            lfNormPos = Clamp01(lfNormPos);
            lfNormSize = Clamp01(lfNormSize);

            const float lfTrackW = 3.0f;
            UI_Rect(lfX, lfY, lfTrackW, lfH, KU_COL_FIELD);

            float lfThumbH = lfH * lfNormSize;

            if (lfThumbH < 18.0f)
                lfThumbH = 18.0f;

            if (lfThumbH > lfH)
                lfThumbH = lfH;

            float lfThumbY = lfY + (lfH - lfThumbH) * lfNormPos;
            UI_Rect(lfX, lfThumbY, lfTrackW, lfThumbH, luAccentCol);
        }

        void UI_Texture(void* lpTexture, float lfX, float lfY, float lfW, float lfH, uint32_t luTint)
        {
            if (!spDevice || !lpTexture || sfAlphaScale <= 0.001f)
                return;

            BeginFlat();

            uint32_t luCol = ApplyGlobalAlpha(luTint);
            float lfX1 = lfX + lfW;
            float lfY1 = lfY + lfH;
            saTexVerts[0] = { lfX, lfY, 0.0f, luCol, 0.0f, 0.0f };
            saTexVerts[1] = { lfX1, lfY, 0.0f, luCol, 1.0f, 0.0f };
            saTexVerts[2] = { lfX1, lfY1, 0.0f, luCol, 1.0f, 1.0f };
            saTexVerts[3] = { lfX, lfY, 0.0f, luCol, 0.0f, 0.0f };
            saTexVerts[4] = { lfX1, lfY1, 0.0f, luCol, 1.0f, 1.0f };
            saTexVerts[5] = { lfX, lfY1, 0.0f, luCol, 0.0f, 1.0f };

            spDevice->SetTexture(0, static_cast<LPDIRECT3DTEXTURE8>(lpTexture));
            spDevice->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
            spDevice->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            spDevice->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
            spDevice->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
            spDevice->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);

            spDevice->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
            spDevice->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
            spDevice->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
            spDevice->SetTextureStageState(0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);

            spDevice->SetVertexShader(KU_FVF_TEX);
            spDevice->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, saTexVerts, sizeof(UITexVert));

            spDevice->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_POINT);
            spDevice->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_POINT);
            spDevice->SetTexture(0, nullptr);
            spDevice->SetVertexShader(KU_FVF_FLAT);
        }

        // ---- text -----------------------------------------------------------------------------

        float UI_TextWidth(Render::EBitmapFont leFont, float lfScale, const char* lpText)
        {
            const DashboardFont& lrFont = saFonts[static_cast<uint32_t>(leFont)];

            if (!lrFont.pTexture)
            {
                return Render::BitmapFontMeasureTextScaledEx(leFont, lfScale, lpText);
            }

            float lfWidth = 0.0f;

            for (const char* lpChar = lpText; lpChar && *lpChar; ++lpChar)
            {
                uint32_t luChar = static_cast<uint8_t>(*lpChar);
                lfWidth += lrFont.pAdvances[(luChar >= 32 && luChar <= 126)
                    ? luChar - 32
                    : '?' - 32]
                    * lfScale * lrFont.fUnit;
            }

            return lfWidth;
        }

        float UI_TextHeight(Render::EBitmapFont leFont, float lfScale)
        {
            const DashboardFont& lrFont = saFonts[static_cast<uint32_t>(leFont)];
            return lrFont.pTexture
                ? lrFont.uInkH * lfScale * lrFont.fUnit
                : Render::BitmapFontGetCharHeightScaledEx(leFont, lfScale);
        }

        void UI_Text(Render::EBitmapFont leFont, float lfX, float lfY, float lfScale,
            const char* lpText, uint32_t luArgb)
        {
            if (!lpText || !lpText[0] || sfAlphaScale <= 0.001f)
                return;

            const DashboardFont& lrFont = saFonts[static_cast<uint32_t>(leFont)];

            if (!lrFont.pTexture)
            {
                BeginText();
                Render::BitmapFontDrawTextScaledEx(leFont, lfX, lfY, lfScale, lpText, ApplyGlobalAlpha(luArgb));
                return;
            }

            BeginMask(lrFont.pTexture);
            uint32_t luCount = 0;
            uint32_t luColor = ApplyGlobalAlpha(luArgb);

            // Glyphs start on a whole pixel and cover one texel per pixel, whatever the canvas scale.
            float lfPen = floorf(lfX * sfPixel + 0.5f) / sfPixel;
            lfY = floorf(lfY * sfPixel + 0.5f) / sfPixel;
            lfScale *= lrFont.fUnit;

            for (const char* lpChar = lpText; *lpChar && luCount < 192; ++lpChar)
            {
                uint32_t luChar = static_cast<uint8_t>(*lpChar);
                uint32_t luIndex = (luChar >= 32 && luChar <= 126)
                    ? luChar - 32
                    : '?' - 32;
                float lfU = static_cast<float>((luIndex % 16) * lrFont.uCellW) / lrFont.uWidth;
                float lfV = static_cast<float>((luIndex / 16) * lrFont.uCellH + lrFont.uTop) / lrFont.uHeight;
                float lfU1 = lfU + static_cast<float>(lrFont.uCellW) / lrFont.uWidth;
                float lfV1 = lfV + static_cast<float>(lrFont.uInkH) / lrFont.uHeight;
                float lfX1 = lfPen + lrFont.uCellW * lfScale;
                float lfY1 = lfY + lrFont.uInkH * lfScale;
                UITexVert* lpVerts = saGlyphVerts + luCount * 6;
                lpVerts[0] = { lfPen, lfY, 0.0f, luColor, lfU, lfV };
                lpVerts[1] = { lfX1, lfY, 0.0f, luColor, lfU1, lfV };
                lpVerts[2] = { lfX1, lfY1, 0.0f, luColor, lfU1, lfV1 };
                lpVerts[3] = lpVerts[0];
                lpVerts[4] = lpVerts[2];
                lpVerts[5] = { lfPen, lfY1, 0.0f, luColor, lfU, lfV1 };
                lfPen += lrFont.pAdvances[luIndex] * lfScale;
                ++luCount;
            }

            spDevice->DrawPrimitiveUP(D3DPT_TRIANGLELIST, luCount * 2, saGlyphVerts, sizeof(UITexVert));
            spDevice->SetTexture(0, nullptr);
        }

        void UI_TextCentered(Render::EBitmapFont leFont, float lfCenterX, float lfY, float lfScale,
            const char* lpText, uint32_t luArgb)
        {
            if (!lpText || !lpText[0])
                return;

            float lfW = UI_TextWidth(leFont, lfScale, lpText);
            UI_Text(leFont, lfCenterX - lfW * 0.5f, lfY, lfScale, lpText, luArgb);
        }

        void UI_TextRight(Render::EBitmapFont leFont, float lfRightX, float lfY, float lfScale,
            const char* lpText, uint32_t luArgb)
        {
            if (!lpText || !lpText[0])
                return;

            float lfW = UI_TextWidth(leFont, lfScale, lpText);
            UI_Text(leFont, lfRightX - lfW, lfY, lfScale, lpText, luArgb);
        }

        void UI_TextClipped(Render::EBitmapFont leFont, float lfX, float lfY, float lfScale,
            float lfMaxW, const char* lpText, uint32_t luArgb)
        {
            if (!lpText || !lpText[0] || lfMaxW <= 4.0f)
                return;

            if (UI_TextWidth(leFont, lfScale, lpText) <= lfMaxW)
            {
                UI_Text(leFont, lfX, lfY, lfScale, lpText, luArgb);
                return;
            }

            uint32_t luLen = static_cast<uint32_t>(strlen(lpText));

            if (luLen > sizeof(sacClip) - 3)
                luLen = sizeof(sacClip) - 3;

            while (luLen > 0)
            {
                memcpy(sacClip, lpText, luLen);
                sacClip[luLen] = '.';
                sacClip[luLen + 1] = '.';
                sacClip[luLen + 2] = '\0';

                if (UI_TextWidth(leFont, lfScale, sacClip) <= lfMaxW)
                    break;

                luLen--;
            }

            if (luLen == 0)
                return;

            UI_Text(leFont, lfX, lfY, lfScale, sacClip, luArgb);
        }

        uint32_t UI_TextWrapped(Render::EBitmapFont leFont, float lfX, float lfY, float lfScale,
            float lfMaxW, uint32_t luMaxLines, float lfLineStep, const char* lpText, uint32_t luArgb)
        {
            if (!lpText || !lpText[0] || luMaxLines == 0 || lfMaxW <= 8.0f)
                return 0;

            const char* lpCur = lpText;
            uint32_t luLines = 0;

            while (*lpCur && luLines < luMaxLines)
            {
                while (*lpCur == ' ')
                    lpCur++;

                if (!*lpCur)
                    break;

                // Last allowed line: clip with ellipsis if the remainder does not fit.
                if (luLines + 1u == luMaxLines)
                {
                    UI_TextClipped(leFont, lfX, lfY + static_cast<float>(luLines) * lfLineStep,
                        lfScale, lfMaxW, lpCur, luArgb);
                    luLines++;
                    break;
                }

                // Find the longest prefix that fits lfMaxW, preferring a space break.
                uint32_t luRem = static_cast<uint32_t>(strlen(lpCur));

                if (luRem > sizeof(sacWrapLine) - 1)
                    luRem = sizeof(sacWrapLine) - 1;

                uint32_t luBestFit = 0;
                uint32_t luBestSpace = 0;

                for (uint32_t i = 1; i <= luRem; ++i)
                {
                    if (lpCur[i - 1] == '\n')
                    {
                        luBestFit = i - 1;
                        luBestSpace = i - 1;
                        break;
                    }

                    sacWrapLine[i - 1] = lpCur[i - 1];
                    sacWrapLine[i] = '\0';

                    if (UI_TextWidth(leFont, lfScale, sacWrapLine) <= lfMaxW)
                    {
                        luBestFit = i;

                        if (lpCur[i] == ' ' || lpCur[i] == '\0' || lpCur[i] == '\n'
                            || lpCur[i - 1] == '\\' || lpCur[i - 1] == '/')
                        {
                            luBestSpace = i;
                        }
                    }
                    else
                    {
                        break;
                    }
                }

                uint32_t luTake = (luBestSpace > 0)
                    ? luBestSpace
                    : luBestFit;

                if (luTake == 0)
                    luTake = 1;

                memcpy(sacWrapLine, lpCur, luTake);
                sacWrapLine[luTake] = '\0';

                while (luTake > 0 && sacWrapLine[luTake - 1] == ' ')
                    sacWrapLine[--luTake] = '\0';

                UI_Text(leFont, lfX, lfY + static_cast<float>(luLines) * lfLineStep,
                    lfScale, sacWrapLine, luArgb);
                luLines++;

                lpCur += (luBestSpace > 0)
                    ? luBestSpace
                    : luBestFit;

                if (*lpCur == '\n')
                    lpCur++;
            }

            return luLines;
        }
    }
}
