#include "Pch/LauncherPch.h"
#include "LauncherInput.h"

namespace Launcher
{
    static const uint32_t KU_BTN_COUNT = static_cast<uint32_t>(ELauncherButton::E_COUNT);
    static const uint32_t KU_MAX_PORTS = 4;

    // Analog face buttons read as 0..255; 30 feels crisp without accidental brush triggers.
    static const BYTE KU_BTN_ON = 30;

    // Triggers have a longer pull than face buttons, so give them genuine hysteresis so resting a
    // finger on LT/RT never chatters tabs.
    static const BYTE KU_TRIG_ON = 76;
    static const BYTE KU_TRIG_OFF = 36;

    // Stick -> direction needs HYSTERESIS now that auto-repeat exists. Engage high, release low.
    static const SHORT KI_STICK_ON = 15500;
    static const SHORT KI_STICK_OFF = 9500;
    static const float KF_RSTICK_DEADZONE = 7500.0f;

    // Snappy two-stage accelerating auto-repeat for directions: quick enough to feel responsive
    // immediately, then shifts into fast cruise after holding so long lists/grids glide effortlessly.
    static const float KF_REPEAT_DELAY = 0.27f;
    static const float KF_REPEAT_RATE = 0.085f;
    static const float KF_REPEAT_FAST_AFTER = 0.85f;
    static const float KF_REPEAT_FAST_RATE = 0.048f;

    static HANDLE sahPads[KU_MAX_PORTS] = {};
    static bool sbInitialised = false;
    static bool sabPrevDown[KU_BTN_COUNT];
    static float safRepeatTimer[KU_BTN_COUNT];
    static float safHeldFor[KU_BTN_COUNT];
    static bool sabStickLatch[4]; // E_UP..E_RIGHT hysteresis state
    static bool sabTrigLatch[2];  // E_LT / E_RT hysteresis state

    static bool IsDirection(uint32_t luBtn)
    {
        return luBtn <= static_cast<uint32_t>(ELauncherButton::E_RIGHT);
    }

    static float NormalizeStick(SHORT liRaw)
    {
        float lfVal = static_cast<float>(liRaw);

        if (lfVal > -KF_RSTICK_DEADZONE && lfVal < KF_RSTICK_DEADZONE)
            return 0.0f;

        float lfSign = (lfVal < 0.0f)
            ? -1.0f
            : 1.0f;
        float lfMag = (lfVal < 0.0f
            ? -lfVal
            : lfVal)
            - KF_RSTICK_DEADZONE;
        float lfNorm = lfMag / (32767.0f - KF_RSTICK_DEADZONE);

        if (lfNorm > 1.0f)
            lfNorm = 1.0f;

        return lfSign * lfNorm;
    }

    void LauncherInput_Init()
    {
        if (sbInitialised)
            return;

        XDEVICE_PREALLOC_TYPE laTypes[] = {
            { XDEVICE_TYPE_GAMEPAD, KU_MAX_PORTS }
        };

        XInitDevices(1, laTypes);

        for (uint32_t i = 0; i < KU_MAX_PORTS; ++i)
            sahPads[i] = nullptr;

        for (uint32_t i = 0; i < KU_BTN_COUNT; ++i)
        {
            sabPrevDown[i] = false;
            safRepeatTimer[i] = 0.0f;
            safHeldFor[i] = 0.0f;
        }

        for (uint32_t i = 0; i < 4; ++i)
            sabStickLatch[i] = false;

        sabTrigLatch[0] = false;
        sabTrigLatch[1] = false;

        // Open any controller already plugged in at boot across ports 0..3.
        DWORD luInsert = 0, luRemove = 0;
        XGetDeviceChanges(XDEVICE_TYPE_GAMEPAD, &luInsert, &luRemove);
        DWORD luPresent = luInsert | XGetDevices(XDEVICE_TYPE_GAMEPAD);

        for (uint32_t i = 0; i < KU_MAX_PORTS; ++i)
        {
            if (luPresent & (1u << i))
                sahPads[i] = XInputOpen(XDEVICE_TYPE_GAMEPAD, i, XDEVICE_NO_SLOT, nullptr);
        }

        sbInitialised = true;
    }

    // Stick axis -> a latched boolean. lbPositive picks which end of the axis this direction is.
    static bool StickLatch(uint32_t luSlot, SHORT liAxis, bool lbPositive)
    {
        bool& lbLatched = sabStickLatch[luSlot];
        int32_t liValue = lbPositive
            ? static_cast<int32_t>(liAxis)
            : -static_cast<int32_t>(liAxis);

        if (lbLatched)
            lbLatched = (liValue > KI_STICK_OFF);
        else
            lbLatched = (liValue > KI_STICK_ON);

        return lbLatched;
    }

    static bool TriggerLatch(uint32_t luSlot, BYTE luValue)
    {
        bool& lbLatched = sabTrigLatch[luSlot];

        if (lbLatched)
            lbLatched = (luValue > KU_TRIG_OFF);
        else
            lbLatched = (luValue > KU_TRIG_ON);

        return lbLatched;
    }

    void LauncherInput_Poll(LauncherInputState* lpOut, float lfDeltaSeconds)
    {
        if (!lpOut)
            return;

        LauncherInput_Init();

        bool labDown[KU_BTN_COUNT];

        for (uint32_t i = 0; i < KU_BTN_COUNT; ++i)
            labDown[i] = false;

        // Hot-plug across all 4 Xbox controller ports so plugging into port 2 never strands the UI.
        DWORD luInsert = 0, luRemove = 0;

        if (XGetDeviceChanges(XDEVICE_TYPE_GAMEPAD, &luInsert, &luRemove))
        {
            for (uint32_t p = 0; p < KU_MAX_PORTS; ++p)
            {
                if (luRemove & (1u << p))
                {
                    if (sahPads[p])
                    {
                        XInputClose(sahPads[p]);
                        sahPads[p] = nullptr;
                    }
                }

                if (luInsert & (1u << p))
                {
                    if (sahPads[p])
                        XInputClose(sahPads[p]);

                    sahPads[p] = XInputOpen(XDEVICE_TYPE_GAMEPAD, p, XDEVICE_NO_SLOT, nullptr);
                }
            }
        }

        uint32_t luConnectedMask = 0;
        int32_t liBestLX = 0;
        int32_t liBestLY = 0;
        BYTE luBestLT = 0;
        BYTE luBestRT = 0;
        float lfBestRX = 0.0f;
        float lfBestRY = 0.0f;

        for (uint32_t p = 0; p < KU_MAX_PORTS; ++p)
        {
            if (!sahPads[p])
                continue;

            XINPUT_STATE lState;

            if (XInputGetState(sahPads[p], &lState) != ERROR_SUCCESS)
            {
                XInputClose(sahPads[p]);
                sahPads[p] = nullptr;
                continue;
            }

            luConnectedMask |= (1u << p);
            const XINPUT_GAMEPAD& lPad = lState.Gamepad;

            // Face buttons, white/black and triggers are ANALOG on original Xbox; dpad, START and
            // BACK live in wButtons.
            labDown[static_cast<uint32_t>(ELauncherButton::E_A)] |= (lPad.bAnalogButtons[XINPUT_GAMEPAD_A] > KU_BTN_ON);
            labDown[static_cast<uint32_t>(ELauncherButton::E_B)] |= (lPad.bAnalogButtons[XINPUT_GAMEPAD_B] > KU_BTN_ON);
            labDown[static_cast<uint32_t>(ELauncherButton::E_X)] |= (lPad.bAnalogButtons[XINPUT_GAMEPAD_X] > KU_BTN_ON);
            labDown[static_cast<uint32_t>(ELauncherButton::E_Y)] |= (lPad.bAnalogButtons[XINPUT_GAMEPAD_Y] > KU_BTN_ON);
            labDown[static_cast<uint32_t>(ELauncherButton::E_WHITE)] |= (lPad.bAnalogButtons[XINPUT_GAMEPAD_WHITE] > KU_BTN_ON);
            labDown[static_cast<uint32_t>(ELauncherButton::E_BLACK)] |= (lPad.bAnalogButtons[XINPUT_GAMEPAD_BLACK] > KU_BTN_ON);

            labDown[static_cast<uint32_t>(ELauncherButton::E_START)] |= ((lPad.wButtons & XINPUT_GAMEPAD_START) != 0);
            labDown[static_cast<uint32_t>(ELauncherButton::E_BACK)] |= ((lPad.wButtons & XINPUT_GAMEPAD_BACK) != 0);

            labDown[static_cast<uint32_t>(ELauncherButton::E_UP)] |= ((lPad.wButtons & XINPUT_GAMEPAD_DPAD_UP) != 0);
            labDown[static_cast<uint32_t>(ELauncherButton::E_DOWN)] |= ((lPad.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) != 0);
            labDown[static_cast<uint32_t>(ELauncherButton::E_LEFT)] |= ((lPad.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) != 0);
            labDown[static_cast<uint32_t>(ELauncherButton::E_RIGHT)] |= ((lPad.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0);

            // Pick the strongest deflected analog input across connected pads.
            int32_t liAbsLX = (lPad.sThumbLX < 0)
                ? -static_cast<int32_t>(lPad.sThumbLX)
                : static_cast<int32_t>(lPad.sThumbLX);
            int32_t liAbsBestLX = (liBestLX < 0)
                ? -liBestLX
                : liBestLX;

            if (liAbsLX > liAbsBestLX)
                liBestLX = lPad.sThumbLX;

            int32_t liAbsLY = (lPad.sThumbLY < 0)
                ? -static_cast<int32_t>(lPad.sThumbLY)
                : static_cast<int32_t>(lPad.sThumbLY);
            int32_t liAbsBestLY = (liBestLY < 0)
                ? -liBestLY
                : liBestLY;

            if (liAbsLY > liAbsBestLY)
                liBestLY = lPad.sThumbLY;

            if (lPad.bAnalogButtons[XINPUT_GAMEPAD_LEFT_TRIGGER] > luBestLT)
                luBestLT = lPad.bAnalogButtons[XINPUT_GAMEPAD_LEFT_TRIGGER];

            if (lPad.bAnalogButtons[XINPUT_GAMEPAD_RIGHT_TRIGGER] > luBestRT)
                luBestRT = lPad.bAnalogButtons[XINPUT_GAMEPAD_RIGHT_TRIGGER];

            float lfRX = NormalizeStick(lPad.sThumbRX);
            float lfRY = NormalizeStick(lPad.sThumbRY);

            if ((lfRX * lfRX + lfRY * lfRY) > (lfBestRX * lfBestRX + lfBestRY * lfBestRY))
            {
                lfBestRX = lfRX;
                lfBestRY = lfRY;
            }
        }

        if (luConnectedMask != 0)
        {
            SHORT liClampedLX = static_cast<SHORT>(liBestLX > 32767
                ? 32767
                : (liBestLX < -32768
                    ? -32768
                    : liBestLX));
            SHORT liClampedLY = static_cast<SHORT>(liBestLY > 32767
                ? 32767
                : (liBestLY < -32768
                    ? -32768
                    : liBestLY));

            labDown[static_cast<uint32_t>(ELauncherButton::E_UP)] |= StickLatch(0, liClampedLY, true);
            labDown[static_cast<uint32_t>(ELauncherButton::E_DOWN)] |= StickLatch(1, liClampedLY, false);
            labDown[static_cast<uint32_t>(ELauncherButton::E_LEFT)] |= StickLatch(2, liClampedLX, false);
            labDown[static_cast<uint32_t>(ELauncherButton::E_RIGHT)] |= StickLatch(3, liClampedLX, true);

            labDown[static_cast<uint32_t>(ELauncherButton::E_LT)] = TriggerLatch(0, luBestLT);
            labDown[static_cast<uint32_t>(ELauncherButton::E_RT)] = TriggerLatch(1, luBestRT);
        }
        else
        {
            for (uint32_t i = 0; i < 4; ++i)
                sabStickLatch[i] = false;

            sabTrigLatch[0] = false;
            sabTrigLatch[1] = false;
        }

        for (uint32_t i = 0; i < KU_BTN_COUNT; ++i)
        {
            bool lbDown = labDown[i];
            bool lbEdge = lbDown && !sabPrevDown[i];

            lpOut->abDown[i] = lbDown;
            lpOut->abEdge[i] = lbEdge;

            if (!lbDown)
            {
                safRepeatTimer[i] = 0.0f;
                safHeldFor[i] = 0.0f;
                lpOut->abRepeat[i] = false;
            }
            else
            {
                safHeldFor[i] += lfDeltaSeconds;

                bool lbRepeat = lbEdge;

                if (lbEdge)
                {
                    safRepeatTimer[i] = KF_REPEAT_DELAY;
                }
                else if (IsDirection(i)) // repeat is for navigation, not for actions
                {
                    safRepeatTimer[i] -= lfDeltaSeconds;

                    if (safRepeatTimer[i] <= 0.0f)
                    {
                        lbRepeat = true;
                        float lfRate = (safHeldFor[i] >= KF_REPEAT_FAST_AFTER)
                            ? KF_REPEAT_FAST_RATE
                            : KF_REPEAT_RATE;
                        safRepeatTimer[i] += lfRate;

                        // A long stall (a slow frame) must not fire a burst of steps.
                        if (safRepeatTimer[i] < 0.0f)
                            safRepeatTimer[i] = lfRate;
                    }
                }

                lpOut->abRepeat[i] = lbRepeat;
            }

            lpOut->afHeldFor[i] = safHeldFor[i];
            sabPrevDown[i] = lbDown;
        }

        lpOut->fRightStickX = lfBestRX;
        lpOut->fRightStickY = lfBestRY;
        lpOut->bPadPresent = (luConnectedMask != 0);
        lpOut->uConnectedMask = luConnectedMask;
    }
}
