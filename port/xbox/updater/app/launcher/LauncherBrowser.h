#pragma once

#include "Core/LauncherTypes.h"
#include "LauncherInput.h"

namespace Launcher
{
    // A reusable modal file/folder browser for the launcher.
    //
    // Deliberately a standalone component rather than something welded into first-time setup:
    // picking a directory on a console with no keyboard comes up repeatedly (the title root, a
    // music folder, an MS-dash path), and each of those wanting its own ad-hoc list is how a
    // launcher ends up with three half-working pickers.
    //
    // One browser is open at a time - it is modal by nature, and a second instance would have
    // nothing sensible to mean.
    static const uint32_t KU_BROWSE_MAX_ENTRIES = 96;
    static const uint32_t KU_BROWSE_NAME_LEN = 64;

    struct LauncherBrowserConfig
    {
        const char* pcTitle;     // shown in the panel header
        const char* pcHint;      // one line under it; "" for none
        const char* pcStartPath; // "" opens the drive list
        bool bFoldersOnly;       // hide files; the confirm row selects the current directory
    };

    enum class EBrowserResult : uint8_t
    {
        E_NONE = 0, // still open
        E_CHOSE,    // user confirmed - the out path is filled
        E_CANCELLED
    };

    void LauncherBrowser_Open(const LauncherBrowserConfig& lrConfig);
    void LauncherBrowser_Close();
    bool LauncherBrowser_IsOpen();

    // Drives input while open. Returns E_CHOSE / E_CANCELLED exactly once, on the frame it
    // happens, and closes itself.
    EBrowserResult LauncherBrowser_Update(const LauncherInputState& lIn, float lfDelta,
        char* lpOutPath, uint32_t luOutSize);

    // Draws the modal. Call inside the 2D pass, after whatever it sits on top of.
    void LauncherBrowser_Render(float lfSeconds);

    // The directory currently being shown ("" at the drive list).
    const char* LauncherBrowser_CurrentPath();
}
