#pragma once
#include "Core/LauncherTypes.h"
/* (the engine's built-in font, for when an atlas has no memory: nothing here) */
namespace Launcher { namespace Render {
	enum class EBitmapFont : uint8_t { E_DEBUG = 0, E_UI = 1 };
	inline void BitmapFontBeginDraw() {}
	inline void BitmapFontEndDraw() {}
	inline void BitmapFontDrawTextScaledEx(EBitmapFont, float, float, float, const char *, uint32_t) {}
	inline float BitmapFontGetCharHeightScaledEx(EBitmapFont, float) { return 16.0f; }
	inline float BitmapFontMeasureTextScaledEx(EBitmapFont, float, const char *) { return 0.0f; }
} }
