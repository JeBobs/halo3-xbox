#pragma once

#include "Core/LauncherTypes.h"

namespace Launcher
{
    enum class ELauncherButton : uint8_t
    {
        E_UP = 0,
        E_DOWN,
        E_LEFT,
        E_RIGHT,
        E_A,
        E_B,
        E_X,
        E_Y,
        E_WHITE,
        E_BLACK,
        E_LT,
        E_RT,
        E_START,
        E_BACK,
        E_COUNT
    };

    struct LauncherInputState
    {
        // abDown = held this frame. abEdge = went down THIS frame (true press only).
        // abRepeat = edge OR auto-repeat - what list/grid navigation should read, because a
        // 32-entry library is unusable if a held direction only moves one cell.
        // afHeldFor = seconds held, for hold-to-confirm on destructive actions.
        bool abDown[static_cast<uint32_t>(ELauncherButton::E_COUNT)];
        bool abEdge[static_cast<uint32_t>(ELauncherButton::E_COUNT)];
        bool abRepeat[static_cast<uint32_t>(ELauncherButton::E_COUNT)];
        float afHeldFor[static_cast<uint32_t>(ELauncherButton::E_COUNT)];
        float fRightStickX; // -1..+1 with deadzone applied
        float fRightStickY; // -1..+1 with deadzone applied
        bool bPadPresent;
        uint32_t uConnectedMask; // bit i = port i connected (0..3)
    };

    // Owns XInitDevices, multi-port hot-plug polling and pad handles across all 4 Xbox ports.
    void LauncherInput_Init();
    void LauncherInput_Poll(LauncherInputState* lpOut, float lfDeltaSeconds);

    inline bool LauncherInput_Down(const LauncherInputState& lIn, ELauncherButton leBtn)
    {
        return lIn.abDown[static_cast<uint32_t>(leBtn)];
    }

    inline bool LauncherInput_Pressed(const LauncherInputState& lIn, ELauncherButton leBtn)
    {
        return lIn.abEdge[static_cast<uint32_t>(leBtn)];
    }

    inline bool LauncherInput_Repeated(const LauncherInputState& lIn, ELauncherButton leBtn)
    {
        return lIn.abRepeat[static_cast<uint32_t>(leBtn)];
    }

    inline float LauncherInput_HeldFor(const LauncherInputState& lIn, ELauncherButton leBtn)
    {
        return lIn.afHeldFor[static_cast<uint32_t>(leBtn)];
    }

    // Convenience: true on any newly pressed button this frame (useful for dismissing showcase).
    inline bool LauncherInput_AnyPressed(const LauncherInputState& lIn)
    {
        for (uint32_t i = 0; i < static_cast<uint32_t>(ELauncherButton::E_COUNT); ++i)
        {
            if (lIn.abEdge[i])
                return true;
        }

        return false;
    }
}
