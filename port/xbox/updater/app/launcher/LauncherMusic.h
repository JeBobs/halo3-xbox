#pragma once
namespace Launcher {
	enum class ELauncherSFX { E_MOVE, E_TICK, E_TAB, E_CONFIRM, E_BACK, E_ERROR, E_LAUNCH, E_COUNT };
	inline void LauncherMusic_PlaySFX(ELauncherSFX, float = 1.0f) {}
}
