#include "Pch/LauncherPch.h"
#include "LauncherBrowser.h"
#include "LauncherMusic.h"
#include "LauncherUI.h"

#include <math.h>

namespace Launcher
{
    using namespace Launcher::UI;
    using Render::EBitmapFont;

    enum class EEntryKind : uint8_t
    {
        E_CONFIRM = 0,
        E_NEW_DIR,
        E_UP,
        E_DRIVE,
        E_DIR,
        E_FILE
    };

    struct BrowseEntry
    {
        char acName[KU_BROWSE_NAME_LEN];
        char acMeta[28]; // free space on drives, or formatted file size
        EEntryKind eKind;
        uint32_t uSizeLow;
    };

    // All static: this XBE links /stack:65536.
    static BrowseEntry saEntries[KU_BROWSE_MAX_ENTRIES];
    static uint32_t suEntryCount = 0;
    static uint32_t suSelected = 0;
    static uint32_t suFirstRow = 0;
    static bool sbOpen = false;
    static bool sbTruncated = false;

    static char sacCurrent[MAX_PATH] = "";
    static char sacTitle[64] = "";
    static char sacHint[128] = "";
    static bool sbFoldersOnly = true;

    // Smooth visual state
    static float sfScrollPx = 0.0f;
    static float sfOpenAnim = 0.0f;
    static float sfPrevTime = 0.0f;

    static const uint32_t KU_VISIBLE_ROWS = 8;
    static const float KF_ROW_H = 30.0f;

    // The browser is a full-screen page: title, path, list, hints, top to bottom.
    static const float KF_PAGE_TITLE_Y = 32.0f;
    static const float KF_PAGE_NOTE_Y = 72.0f;
    static const float KF_PAGE_FIELD_Y = 98.0f;
    static const float KF_PAGE_BODY_Y = 132.0f;
    static const float KF_PAGE_HINT_Y = 420.0f;

    static const uint32_t KU_NEW_DIR_MAX_LEN = 42;
    static const uint32_t KU_KEY_CHAR_ROWS = 4;
    static const uint32_t KU_KEY_COLS = 10;
    static const uint32_t KU_KEY_ACTION_ROW = 4;
    static const uint32_t KU_KEY_ACTION_COLS = 4;

    static bool sbCreatingDir = false;
    static char sacNewDirName[KU_NEW_DIR_MAX_LEN + 1] = "";
    static uint32_t suNewDirLen = 0;
    static bool sbUpperCase = true;
    static uint32_t suKeyRow = 1;
    static uint32_t suKeyCol = 0;
    static char sacCreateError[96] = "";
    static char sacCreatePath[MAX_PATH] = "";

    static const char* KAP_KEY_ROWS_UPPER[KU_KEY_CHAR_ROWS] = {
        "1234567890",
        "QWERTYUIOP",
        "ASDFGHJKL-",
        "ZXCVBNM_.+"
    };

    static const char* KAP_KEY_ROWS_LOWER[KU_KEY_CHAR_ROWS] = {
        "1234567890",
        "qwertyuiop",
        "asdfghjkl-",
        "zxcvbnm_.+"
    };

    static const char* KAP_DRIVES[] = { "C:", "D:", "E:", "F:", "G:", "X:", "Y:", "Z:" };

    static void FormatBytesShort(uint64_t luBytes, char* lpOut, uint32_t luOutSize)
    {
        if (luBytes >= 1024ull * 1024ull * 1024ull)
        {
            uint32_t luGb10 = static_cast<uint32_t>((luBytes * 10ull) / (1024ull * 1024ull * 1024ull));
            snprintf(lpOut, luOutSize, "%u.%u GB", luGb10 / 10u, luGb10 % 10u);
        }
        else if (luBytes >= 1024ull * 1024ull)
        {
            uint32_t luMb10 = static_cast<uint32_t>((luBytes * 10ull) / (1024ull * 1024ull));
            snprintf(lpOut, luOutSize, "%u.%u MB", luMb10 / 10u, luMb10 % 10u);
        }
        else if (luBytes >= 1024ull)
        {
            snprintf(lpOut, luOutSize, "%u KB", static_cast<uint32_t>(luBytes / 1024ull));
        }
        else
        {
            snprintf(lpOut, luOutSize, "%u B", static_cast<uint32_t>(luBytes));
        }
    }

    static bool DirectoryExists(const char* lpPath)
    {
        if (!lpPath || !lpPath[0])
            return false;

        size_t luLen = strlen(lpPath);
        bool lbDriveRoot = (luLen == 2 && lpPath[1] == ':');
        char lacProbe[MAX_PATH];

        if (lbDriveRoot)
            snprintf(lacProbe, sizeof(lacProbe), "%s\\", lpPath);
        else
            snprintf(lacProbe, sizeof(lacProbe), "%s", lpPath);

        DWORD luAttr = GetFileAttributesA(lacProbe);

        if (luAttr != static_cast<DWORD>(-1))
            return (luAttr & FILE_ATTRIBUTE_DIRECTORY) != 0;

        if (!lbDriveRoot)
            return false;

        char lacPattern[MAX_PATH];
        snprintf(lacPattern, sizeof(lacPattern), "%s\\*", lpPath);
        WIN32_FIND_DATAA lFd;
        HANDLE lH = FindFirstFileA(lacPattern, &lFd);

        if (lH != INVALID_HANDLE_VALUE)
        {
            FindClose(lH);
            return true;
        }

        ULARGE_INTEGER luFree = {}, luTotal = {}, luTotalFree = {};
        return GetDiskFreeSpaceExA(lacProbe, &luFree, &luTotal, &luTotalFree) != 0;
    }

    static void ResetCreateDirState()
    {
        sbCreatingDir = false;
        sacNewDirName[0] = '\0';
        suNewDirLen = 0;
        sbUpperCase = true;
        suKeyRow = 1;
        suKeyCol = 0;
        sacCreateError[0] = '\0';
    }

    static void OpenCreateDir()
    {
        ResetCreateDirState();
        sbCreatingDir = true;
        LauncherMusic_PlaySFX(ELauncherSFX::E_CONFIRM);
    }

    static void AppendCreateChar(char lcCh)
    {
        sacCreateError[0] = '\0';

        if (suNewDirLen >= KU_NEW_DIR_MAX_LEN)
        {
            snprintf(sacCreateError, sizeof(sacCreateError), "Name limit reached (42 chars).");
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        sacNewDirName[suNewDirLen++] = lcCh;
        sacNewDirName[suNewDirLen] = '\0';
        LauncherMusic_PlaySFX(ELauncherSFX::E_TICK, 1.06f);
    }

    static void BackspaceCreateChar()
    {
        sacCreateError[0] = '\0';

        if (suNewDirLen == 0)
        {
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        sacNewDirName[--suNewDirLen] = '\0';
        LauncherMusic_PlaySFX(ELauncherSFX::E_TICK, 0.90f);
    }

    static void AddEntry(const char* lpName, const char* lpMeta, EEntryKind leKind, uint32_t luSize)
    {
        if (suEntryCount >= KU_BROWSE_MAX_ENTRIES)
        {
            sbTruncated = true;
            return;
        }

        BrowseEntry& lE = saEntries[suEntryCount++];
        strncpy(lE.acName, lpName, sizeof(lE.acName) - 1);
        lE.acName[sizeof(lE.acName) - 1] = '\0';
        strncpy(lE.acMeta, lpMeta
            ? lpMeta
            : "", sizeof(lE.acMeta) - 1);
        lE.acMeta[sizeof(lE.acMeta) - 1] = '\0';
        lE.eKind = leKind;
        lE.uSizeLow = luSize;
    }

    static void Populate()
    {
        suEntryCount = 0;
        sbTruncated = false;

        if (!sacCurrent[0])
        {
            for (uint32_t i = 0; i < sizeof(KAP_DRIVES) / sizeof(KAP_DRIVES[0]); ++i)
            {
                if (!DirectoryExists(KAP_DRIVES[i]))
                    continue;

                char lacRoot[8];
                snprintf(lacRoot, sizeof(lacRoot), "%s\\", KAP_DRIVES[i]);
                ULARGE_INTEGER luFree = {}, luTotal = {}, luTotalFree = {};
                char lacMeta[28] = "";

                if (GetDiskFreeSpaceExA(lacRoot, &luFree, &luTotal, &luTotalFree))
                {
                    char lacSize[16];
                    FormatBytesShort(luFree.QuadPart, lacSize, sizeof(lacSize));
                    snprintf(lacMeta, sizeof(lacMeta), "%s free", lacSize);
                }

                AddEntry(KAP_DRIVES[i], lacMeta, EEntryKind::E_DRIVE, 0);
            }

            if (suEntryCount == 0)
                AddEntry("(no drives found)", "", EEntryKind::E_FILE, 0);

            if (suSelected >= suEntryCount)
                suSelected = 0;

            return;
        }

        AddEntry("Use this folder", "", EEntryKind::E_CONFIRM, 0);
        AddEntry("New folder...", "", EEntryKind::E_NEW_DIR, 0);
        AddEntry("Parent folder", "", EEntryKind::E_UP, 0);

        char lacPattern[MAX_PATH];
        snprintf(lacPattern, sizeof(lacPattern), "%s\\*", sacCurrent);

        WIN32_FIND_DATAA lFd;
        HANDLE lH = FindFirstFileA(lacPattern, &lFd);

        if (lH != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (strcmp(lFd.cFileName, ".") == 0 || strcmp(lFd.cFileName, "..") == 0)
                    continue;

                if (lFd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    AddEntry(lFd.cFileName, "", EEntryKind::E_DIR, 0);
            } while (FindNextFileA(lH, &lFd));
            FindClose(lH);

            if (!sbFoldersOnly)
            {
                lH = FindFirstFileA(lacPattern, &lFd);

                if (lH != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        if (lFd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                            continue;

                        char lacSize[20];
                        FormatBytesShort(lFd.nFileSizeLow, lacSize, sizeof(lacSize));
                        AddEntry(lFd.cFileName, lacSize, EEntryKind::E_FILE, lFd.nFileSizeLow);
                    } while (FindNextFileA(lH, &lFd));
                    FindClose(lH);
                }
            }
        }

        if (suSelected >= suEntryCount)
            suSelected = 0;
    }

    static void NavigateInto(const char* lpName)
    {
        char lacNext[MAX_PATH];

        if (!sacCurrent[0])
            snprintf(lacNext, sizeof(lacNext), "%s", lpName);
        else
            snprintf(lacNext, sizeof(lacNext), "%s\\%s", sacCurrent, lpName);

        if (!DirectoryExists(lacNext))
        {
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        strncpy(sacCurrent, lacNext, sizeof(sacCurrent) - 1);
        sacCurrent[sizeof(sacCurrent) - 1] = '\0';
        suSelected = 0;
        suFirstRow = 0;
        sfScrollPx = 0.0f;
        Populate();
        LauncherMusic_PlaySFX(ELauncherSFX::E_CONFIRM, 1.06f);
    }

    static void NavigateUp()
    {
        if (!sacCurrent[0])
            return;

        char* lpLast = nullptr;

        for (char* p = sacCurrent; *p; ++p)
            if (*p == '\\' || *p == '/')
                lpLast = p;

        if (!lpLast)
            sacCurrent[0] = '\0';
        else
            *lpLast = '\0';

        suSelected = 0;
        suFirstRow = 0;
        sfScrollPx = 0.0f;
        Populate();
        LauncherMusic_PlaySFX(ELauncherSFX::E_BACK);
    }

    static void TryCreateDir()
    {
        sacCreateError[0] = '\0';

        const char* lpStart = sacNewDirName;

        while (*lpStart == ' ')
            ++lpStart;

        size_t luLen = strlen(lpStart);

        while (luLen > 0 && lpStart[luLen - 1] == ' ')
            --luLen;

        if (luLen == 0)
        {
            snprintf(sacCreateError, sizeof(sacCreateError), "Enter a folder name.");
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        char lacTrimmed[KU_NEW_DIR_MAX_LEN + 1];

        if (luLen > KU_NEW_DIR_MAX_LEN)
            luLen = KU_NEW_DIR_MAX_LEN;

        memcpy(lacTrimmed, lpStart, luLen);
        lacTrimmed[luLen] = '\0';

        if (strcmp(lacTrimmed, ".") == 0 || strcmp(lacTrimmed, "..") == 0
            || lacTrimmed[luLen - 1] == '.')
        {
            snprintf(sacCreateError, sizeof(sacCreateError), "Invalid folder name.");
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        if (strlen(sacCurrent) + 1 + luLen >= MAX_PATH)
        {
            snprintf(sacCreateError, sizeof(sacCreateError), "Folder path is too long.");
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        snprintf(sacCreatePath, sizeof(sacCreatePath), "%s\\%s", sacCurrent, lacTrimmed);
        DWORD luExisting = GetFileAttributesA(sacCreatePath);

        if (luExisting != static_cast<DWORD>(-1))
        {
            snprintf(sacCreateError, sizeof(sacCreateError),
                (luExisting & FILE_ATTRIBUTE_DIRECTORY)
                    ? "Folder already exists."
                    : "A file with that name exists.");
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        if (!CreateDirectoryA(sacCreatePath, nullptr))
        {
            snprintf(sacCreateError, sizeof(sacCreateError),
                GetLastError() == ERROR_ALREADY_EXISTS
                    ? "Folder already exists."
                    : "Could not create folder.");
            LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
            return;
        }

        ResetCreateDirState();
        NavigateInto(lacTrimmed);
    }

    static void UpdateCreateDir(const LauncherInputState& lIn)
    {
        static const uint32_t KAU_TO_ACTION[KU_KEY_COLS] = { 0, 0, 1, 1, 1, 2, 2, 3, 3, 3 };
        static const uint32_t KAU_FROM_ACTION[KU_KEY_ACTION_COLS] = { 1, 3, 6, 8 };

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_B))
        {
            ResetCreateDirState();
            LauncherMusic_PlaySFX(ELauncherSFX::E_BACK);
            return;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_START))
        {
            TryCreateDir();
            return;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_X))
        {
            BackspaceCreateChar();
            return;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_Y))
        {
            AppendCreateChar(' ');
            return;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_LT)
            || LauncherInput_Pressed(lIn, ELauncherButton::E_RT))
        {
            sbUpperCase = !sbUpperCase;
            LauncherMusic_PlaySFX(ELauncherSFX::E_TICK, sbUpperCase
                ? 1.08f
                : 0.94f);
            return;
        }

        uint32_t luOldRow = suKeyRow;
        uint32_t luOldCol = suKeyCol;

        if (LauncherInput_Repeated(lIn, ELauncherButton::E_LEFT))
        {
            uint32_t luCols = (suKeyRow == KU_KEY_ACTION_ROW)
                ? KU_KEY_ACTION_COLS
                : KU_KEY_COLS;
            suKeyCol = (suKeyCol == 0)
                ? (luCols - 1u)
                : (suKeyCol - 1u);
        }

        if (LauncherInput_Repeated(lIn, ELauncherButton::E_RIGHT))
        {
            uint32_t luCols = (suKeyRow == KU_KEY_ACTION_ROW)
                ? KU_KEY_ACTION_COLS
                : KU_KEY_COLS;
            suKeyCol = (suKeyCol + 1u) % luCols;
        }

        if (LauncherInput_Repeated(lIn, ELauncherButton::E_UP))
        {
            if (suKeyRow == 0)
            {
                suKeyRow = KU_KEY_ACTION_ROW;
                suKeyCol = KAU_TO_ACTION[suKeyCol];
            }
            else if (suKeyRow == KU_KEY_ACTION_ROW)
            {
                suKeyRow = KU_KEY_CHAR_ROWS - 1u;
                suKeyCol = KAU_FROM_ACTION[suKeyCol];
            }
            else
            {
                --suKeyRow;
            }
        }

        if (LauncherInput_Repeated(lIn, ELauncherButton::E_DOWN))
        {
            if (suKeyRow == KU_KEY_ACTION_ROW)
            {
                suKeyRow = 0;
                suKeyCol = KAU_FROM_ACTION[suKeyCol];
            }
            else if (suKeyRow == KU_KEY_CHAR_ROWS - 1u)
            {
                suKeyRow = KU_KEY_ACTION_ROW;
                suKeyCol = KAU_TO_ACTION[suKeyCol];
            }
            else
            {
                ++suKeyRow;
            }
        }

        if (suKeyRow != luOldRow || suKeyCol != luOldCol)
            LauncherMusic_PlaySFX(ELauncherSFX::E_MOVE, 0.96f + 0.02f * static_cast<float>(suKeyCol & 3u));

        if (!LauncherInput_Pressed(lIn, ELauncherButton::E_A))
            return;

        if (suKeyRow < KU_KEY_CHAR_ROWS)
        {
            const char** lppRows = sbUpperCase
                ? KAP_KEY_ROWS_UPPER
                : KAP_KEY_ROWS_LOWER;
            AppendCreateChar(lppRows[suKeyRow][suKeyCol]);
            return;
        }

        switch (suKeyCol)
        {
            case 0:
                sbUpperCase = !sbUpperCase;
                LauncherMusic_PlaySFX(ELauncherSFX::E_TICK, sbUpperCase
                    ? 1.08f
                    : 0.94f);
                break;
            case 1:
                AppendCreateChar(' ');
                break;
            case 2:
                BackspaceCreateChar();
                break;
            case 3:
                TryCreateDir();
                break;
        }
    }

    static void RenderPageHeader(const char* lpTitle, const char* lpCount, const char* lpNote,
        const char* lpField, uint32_t luFieldCol, uint32_t luRuleCol)
    {
        UI_Text(EBitmapFont::E_UI, KF_SAFE_L, KF_PAGE_TITLE_Y, 1.0f, lpTitle, KU_COL_TEXT);
        UI_TextRight(EBitmapFont::E_DEBUG, gfSafeR, KF_PAGE_TITLE_Y + 12.0f, 1.0f, lpCount, KU_COL_TEXT_FAINT);
        UI_TextClipped(EBitmapFont::E_DEBUG, KF_SAFE_L, KF_PAGE_NOTE_Y, 1.0f, gfSafeW, lpNote, KU_COL_TEXT_DIM);
        UI_TextClipped(EBitmapFont::E_DEBUG, KF_SAFE_L, KF_PAGE_FIELD_Y, 1.0f, gfSafeW, lpField, luFieldCol);
        UI_Rect(KF_SAFE_L, KF_PAGE_FIELD_Y + 24.0f, gfSafeW, 2.0f, luRuleCol);
    }

    static void RenderCreateDir(float lfSeconds)
    {
        char lacCount[32];
        snprintf(lacCount, sizeof(lacCount), "%u / %u", suNewDirLen, KU_NEW_DIR_MAX_LEN);
        char lacIn[MAX_PATH + 8];
        snprintf(lacIn, sizeof(lacIn), "In %s", sacCurrent);
        char lacName[KU_NEW_DIR_MAX_LEN + 2];
        snprintf(lacName, sizeof(lacName), "%s%s", sacNewDirName,
            fmodf(lfSeconds, 0.9f) < 0.5f
                ? "_"
                : "");
        RenderPageHeader("NEW FOLDER", lacCount, lacIn,
            suNewDirLen
                ? lacName
                : "Folder name",
            suNewDirLen
                ? KU_COL_TEXT
                : KU_COL_TEXT_FAINT,
            sacCreateError[0]
                ? KU_COL_BAD
                : UI_Accent());
        UI_TextClipped(EBitmapFont::E_DEBUG, KF_SAFE_L, KF_PAGE_BODY_Y, 1.0f, gfSafeW,
            sacCreateError[0]
                ? sacCreateError
                : "Press Start or choose Create when done.",
            sacCreateError[0]
                ? KU_COL_BAD
                : KU_COL_TEXT_FAINT);

        const float lfGridY = KF_PAGE_BODY_Y + 30.0f;
        const float lfGap = 4.0f;
        const float lfCellW = (gfSafeW - static_cast<float>(KU_KEY_COLS - 1u) * lfGap) / static_cast<float>(KU_KEY_COLS);
        const float lfCellH = 36.0f;
        const char** lppRows = sbUpperCase
            ? KAP_KEY_ROWS_UPPER
            : KAP_KEY_ROWS_LOWER;

        for (uint32_t luRow = 0; luRow < KU_KEY_CHAR_ROWS; ++luRow)
        {
            float lfRy = lfGridY + static_cast<float>(luRow) * (lfCellH + lfGap);

            for (uint32_t luCol = 0; luCol < KU_KEY_COLS; ++luCol)
            {
                float lfCx = KF_SAFE_L + static_cast<float>(luCol) * (lfCellW + lfGap);
                bool lbSel = (suKeyRow == luRow && suKeyCol == luCol);
                UI_Rect(lfCx, lfRy, lfCellW, lfCellH,
                    lbSel
                        ? UI_Accent()
                        : KU_COL_FIELD);

                // Keys use the display face: large enough to read from the sofa.
                char lacKey[2] = { lppRows[luRow][luCol], '\0' };
                UI_TextCentered(EBitmapFont::E_UI, lfCx + lfCellW * 0.5f, lfRy, 1.0f,
                    lacKey,
                    lbSel
                        ? KU_COL_ON_ACCENT
                        : KU_COL_TEXT);
            }
        }

        const char* lapActLabels[KU_KEY_ACTION_COLS] = {
            sbUpperCase
                ? "abc"
                : "ABC",
            "Space",
            "Delete",
            "Create"
        };

        const float lfActY = lfGridY + static_cast<float>(KU_KEY_CHAR_ROWS) * (lfCellH + lfGap);
        const float lfActW = (gfSafeW - static_cast<float>(KU_KEY_ACTION_COLS - 1u) * lfGap)
            / static_cast<float>(KU_KEY_ACTION_COLS);

        for (uint32_t luCol = 0; luCol < KU_KEY_ACTION_COLS; ++luCol)
        {
            float lfAx = KF_SAFE_L + static_cast<float>(luCol) * (lfActW + lfGap);
            bool lbSel = (suKeyRow == KU_KEY_ACTION_ROW && suKeyCol == luCol);
            bool lbReady = (luCol == 3 && suNewDirLen > 0);
            UI_Rect(lfAx, lfActY, lfActW, 30.0f,
                lbSel
                    ? UI_Accent()
                    : KU_COL_FIELD);
            UI_TextCentered(EBitmapFont::E_DEBUG, lfAx + lfActW * 0.5f, lfActY + 5.0f, 1.0f,
                lapActLabels[luCol],
                lbSel
                    ? KU_COL_ON_ACCENT
                    : (lbReady
                        ? UI_Accent()
                        : KU_COL_TEXT_DIM));
        }

        const char* lpA = "Type";

        if (suKeyRow == KU_KEY_ACTION_ROW)
        {
            static const char* KAP_ACTIONS[KU_KEY_ACTION_COLS] = { "Switch case", "Space", "Delete", "Create" };
            lpA = KAP_ACTIONS[suKeyCol];
        }

        float lfBx = KF_SAFE_L;
        lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_A, lpA, KU_COL_TEXT_DIM) + 16.0f;
        lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_X, "Delete", KU_COL_TEXT_DIM) + 16.0f;
        lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_Y, "Space", KU_COL_TEXT_DIM) + 16.0f;
        lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_START, "Create", KU_COL_TEXT_DIM) + 16.0f;
        UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_B, "Cancel", KU_COL_TEXT_DIM);
    }

    void LauncherBrowser_Open(const LauncherBrowserConfig& lrConfig)
    {
        sbOpen = true;
        sbFoldersOnly = lrConfig.bFoldersOnly;
        ResetCreateDirState();
        snprintf(sacTitle, sizeof(sacTitle), "%s", lrConfig.pcTitle
            ? lrConfig.pcTitle
            : "Browse Folder");
        snprintf(sacHint, sizeof(sacHint), "%s", lrConfig.pcHint
            ? lrConfig.pcHint
            : "");

        sacCurrent[0] = '\0';

        if (lrConfig.pcStartPath && lrConfig.pcStartPath[0]
            && DirectoryExists(lrConfig.pcStartPath))
        {
            strncpy(sacCurrent, lrConfig.pcStartPath, sizeof(sacCurrent) - 1);
            sacCurrent[sizeof(sacCurrent) - 1] = '\0';

            size_t luLen = strlen(sacCurrent);

            while (luLen > 0 && (sacCurrent[luLen - 1] == '\\' || sacCurrent[luLen - 1] == '/'))
                sacCurrent[--luLen] = '\0';
        }

        suSelected = 0;
        suFirstRow = 0;
        sfScrollPx = 0.0f;
        sfOpenAnim = 0.0f;
        Populate();
        LauncherMusic_PlaySFX(ELauncherSFX::E_CONFIRM);
    }

    void LauncherBrowser_Close()
    {
        sbOpen = false;
        ResetCreateDirState();
    }

    bool LauncherBrowser_IsOpen()
    {
        return sbOpen;
    }

    const char* LauncherBrowser_CurrentPath()
    {
        return sacCurrent;
    }

    EBrowserResult LauncherBrowser_Update(const LauncherInputState& lIn, float lfDelta,
        char* lpOutPath, uint32_t luOutSize)
    {
        if (!sbOpen)
            return EBrowserResult::E_NONE;

        sfOpenAnim = UI_Approach(sfOpenAnim, 1.0f, 0.42f, lfDelta);

        if (sbCreatingDir)
        {
            UpdateCreateDir(lIn);
            return EBrowserResult::E_NONE;
        }

        uint32_t luOldSel = suSelected;

        if (suEntryCount > 0)
        {
            if (LauncherInput_Repeated(lIn, ELauncherButton::E_UP))
                suSelected = (suSelected == 0)
                    ? suEntryCount - 1
                    : suSelected - 1;

            if (LauncherInput_Repeated(lIn, ELauncherButton::E_DOWN))
                suSelected = (suSelected + 1) % suEntryCount;

            if (LauncherInput_Repeated(lIn, ELauncherButton::E_LEFT)
                || LauncherInput_Pressed(lIn, ELauncherButton::E_LT))
            {
                suSelected = (suSelected >= KU_VISIBLE_ROWS)
                    ? suSelected - KU_VISIBLE_ROWS
                    : 0;
            }

            if (LauncherInput_Repeated(lIn, ELauncherButton::E_RIGHT)
                || LauncherInput_Pressed(lIn, ELauncherButton::E_RT))
            {
                suSelected = (suSelected + KU_VISIBLE_ROWS < suEntryCount)
                    ? suSelected + KU_VISIBLE_ROWS
                    : suEntryCount - 1;
            }
        }

        if (suSelected != luOldSel)
            LauncherMusic_PlaySFX(ELauncherSFX::E_MOVE, 0.96f + 0.08f * static_cast<float>(suSelected & 3u) * 0.33f);

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_B))
        {
            if (sacCurrent[0])
            {
                NavigateUp();
                return EBrowserResult::E_NONE;
            }

            sbOpen = false;
            LauncherMusic_PlaySFX(ELauncherSFX::E_BACK);
            return EBrowserResult::E_CANCELLED;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_Y))
        {
            sbOpen = false;
            LauncherMusic_PlaySFX(ELauncherSFX::E_BACK);
            return EBrowserResult::E_CANCELLED;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_X))
        {
            if (sacCurrent[0])
                OpenCreateDir();
            else
                LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);

            return EBrowserResult::E_NONE;
        }

        if (LauncherInput_Pressed(lIn, ELauncherButton::E_A) && suSelected < suEntryCount)
        {
            const BrowseEntry& lE = saEntries[suSelected];

            switch (lE.eKind)
            {
                case EEntryKind::E_CONFIRM:
                    snprintf(lpOutPath, luOutSize, "%s", sacCurrent);
                    sbOpen = false;
                    LauncherMusic_PlaySFX(ELauncherSFX::E_CONFIRM);
                    return EBrowserResult::E_CHOSE;

                case EEntryKind::E_NEW_DIR:
                    OpenCreateDir();
                    break;

                case EEntryKind::E_UP:
                    NavigateUp();
                    break;

                case EEntryKind::E_DRIVE:
                case EEntryKind::E_DIR:
                    NavigateInto(lE.acName);
                    break;

                case EEntryKind::E_FILE:
                    if (!sbFoldersOnly)
                    {
                        snprintf(lpOutPath, luOutSize, "%s\\%s", sacCurrent, lE.acName);
                        sbOpen = false;
                        LauncherMusic_PlaySFX(ELauncherSFX::E_CONFIRM);
                        return EBrowserResult::E_CHOSE;
                    }
                    else
                    {
                        LauncherMusic_PlaySFX(ELauncherSFX::E_ERROR);
                    }
                    break;
            }
        }

        // Keep cursor comfortably in view.
        if (suSelected < suFirstRow)
            suFirstRow = suSelected;
        else if (suSelected >= suFirstRow + KU_VISIBLE_ROWS)
            suFirstRow = suSelected - (KU_VISIBLE_ROWS - 1);

        return EBrowserResult::E_NONE;
    }

    void LauncherBrowser_Render(float lfSeconds)
    {
        if (!sbOpen)
            return;

        float lfDelta = lfSeconds - sfPrevTime;

        if (lfDelta < 0.0f || lfDelta > 0.25f)
            lfDelta = 1.0f / 30.0f;

        sfPrevTime = lfSeconds;

        sfScrollPx = UI_Approach(sfScrollPx, static_cast<float>(suFirstRow) * KF_ROW_H, 0.36f, lfDelta);

        const float lfSavedAlpha = UI_GetAlphaScale();
        UI_SetAlphaScale(lfSavedAlpha * (sfOpenAnim < 0.15f
            ? 0.15f
            : sfOpenAnim));
        UI_Rect(0.0f, 0.0f, gfScreenW, KF_SCREEN_H, KU_COL_SHEET);

        if (sbCreatingDir)
        {
            RenderCreateDir(lfSeconds);
            UI_SetAlphaScale(lfSavedAlpha);
            return;
        }

        char lacCount[32] = "";

        if (suEntryCount > 0)
        {
            snprintf(lacCount, sizeof(lacCount), "%u / %u%s", suSelected + 1u, suEntryCount,
                sbTruncated
                    ? "+"
                    : "");
        }

        RenderPageHeader(sacTitle, lacCount, sacHint,
            sacCurrent[0]
                ? sacCurrent
                : "Xbox drives",
            sacCurrent[0]
                ? UI_Accent()
                : KU_COL_TEXT_DIM,
            KU_COL_RULE);

        const float lfListH = static_cast<float>(KU_VISIBLE_ROWS) * KF_ROW_H;
        const bool lbNeedsScroll = (suEntryCount > KU_VISIBLE_ROWS);
        const float lfListW = gfSafeW - (lbNeedsScroll
            ? 12.0f
            : 0.0f);
        UI_SetClip(KF_SAFE_L, KF_PAGE_BODY_Y, lfListW, lfListH);

        for (uint32_t i = 0; i < suEntryCount; ++i)
        {
            float lfRy = KF_PAGE_BODY_Y + static_cast<float>(i) * KF_ROW_H - sfScrollPx;

            if (lfRy + KF_ROW_H < KF_PAGE_BODY_Y || lfRy > KF_PAGE_BODY_Y + lfListH)
                continue;

            const BrowseEntry& lE = saEntries[i];
            const bool lbSel = (i == suSelected);
            uint32_t luInk = UI_Row(KF_SAFE_L, lfRy, lfListW, KF_ROW_H - 2.0f,
                lbSel
                    ? ERowState::E_FOCUS
                    : ERowState::E_REST,
                UI_Accent(), lE.acName, lE.acMeta, 40.0f);

            if (!lbSel)
            {
                luInk = (lE.eKind == EEntryKind::E_CONFIRM || lE.eKind == EEntryKind::E_NEW_DIR)
                    ? UI_Accent()
                    : KU_COL_TEXT_FAINT;
            }

            if (lE.eKind == EEntryKind::E_DIR || lE.eKind == EEntryKind::E_DRIVE)
            {
                // Folder pictogram: a tab on a body.
                UI_Rect(KF_SAFE_L + 12.0f, lfRy + 7.0f, 7.0f, 3.0f, luInk);
                UI_Rect(KF_SAFE_L + 12.0f, lfRy + 10.0f, 16.0f, 11.0f, luInk);
            }
            else if (lE.eKind != EEntryKind::E_FILE)
            {
                UI_Text(EBitmapFont::E_DEBUG, KF_SAFE_L + 14.0f, lfRy + 4.0f, 1.0f,
                    lE.eKind == EEntryKind::E_CONFIRM
                        ? ">"
                        : (lE.eKind == EEntryKind::E_NEW_DIR
                            ? "+"
                            : "<"),
                    luInk);
            }
        }

        UI_ClearClip();

        if (lbNeedsScroll)
        {
            float lfMaxScroll = static_cast<float>(suEntryCount - KU_VISIBLE_ROWS) * KF_ROW_H;
            UI_Scrollbar(gfSafeR - 3.0f, KF_PAGE_BODY_Y, lfListH - 2.0f,
                sfScrollPx / lfMaxScroll,
                static_cast<float>(KU_VISIBLE_ROWS) / static_cast<float>(suEntryCount), UI_Accent());
        }

        const char* lpAction = "Open";

        if (suEntryCount)
        {
            if (saEntries[suSelected].eKind == EEntryKind::E_CONFIRM)
                lpAction = "Use folder";
            else if (saEntries[suSelected].eKind == EEntryKind::E_NEW_DIR)
                lpAction = "New folder";
        }

        float lfBx = KF_SAFE_L;
        lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_A, lpAction, KU_COL_TEXT_DIM) + 16.0f;

        if (sacCurrent[0])
        {
            lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_B, "Up", KU_COL_TEXT_DIM) + 16.0f;
            lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_X, "New folder", KU_COL_TEXT_DIM) + 16.0f;
        }

        lfBx += UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_LR, "Page", KU_COL_TEXT_DIM) + 16.0f;
        UI_ButtonBadge(lfBx, KF_PAGE_HINT_Y, EButtonGlyph::E_Y, "Cancel", KU_COL_TEXT_DIM);
        UI_SetAlphaScale(lfSavedAlpha);
    }
}
