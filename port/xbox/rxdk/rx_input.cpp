/*
 * RX_INPUT.CPP
 *
 * RXDK XInput gamepad backend (replaces nx_input.c).
 * Uses XInitDevices, XGetDeviceChanges, XInputOpen, XInputGetState, XInputSetState.
 */
#include <xboxkrnl/xboxkrnl.h>

#include <string.h>

#include "nx.h"

extern "C" {

#define RUMBLE_INTERVAL_MS 60
#define RUMBLE_LEVEL(v)    ((unsigned)(v) >> 12)

struct rx_pad
{
    HANDLE handle;
    int connected;
    unsigned long packet;
    struct nx_gamepad_state state;
    int rumble_known;
    int rumble_pending;
    unsigned short rumble_left, rumble_right;
    unsigned short want_left, want_right;
    unsigned long rumble_sent_ms;
    XINPUT_FEEDBACK feedback;
};

static rx_pad g_pads[NX_INPUT_PORTS];
static int g_started = 0;

static int rumble_differs(const rx_pad *pad)
{
    if (!pad->rumble_known)
        return 1;
    if ((pad->want_left == 0) != (pad->rumble_left == 0) ||
        (pad->want_right == 0) != (pad->rumble_right == 0))
        return 1;
    return RUMBLE_LEVEL(pad->want_left) != RUMBLE_LEVEL(pad->rumble_left) ||
           RUMBLE_LEVEL(pad->want_right) != RUMBLE_LEVEL(pad->rumble_right);
}

int nx_input_start(void)
{
    if (g_started)
        return 1;
    XInitDevices(0, NULL);
    DWORD connected = XGetDevices(XDEVICE_TYPE_GAMEPAD);
    for (DWORD port = 0; port < NX_INPUT_PORTS; ++port)
    {
        if (connected & (1UL << port))
        {
            g_pads[port].handle = XInputOpen(XDEVICE_TYPE_GAMEPAD, port, XDEVICE_NO_SLOT, NULL);
            g_pads[port].connected = (g_pads[port].handle != NULL);
        }
    }
    g_started = 1;
    nx_print("halo3-xbox: rxdk input initialized (XInput)\n");
    return 1;
}

void nx_input_poll(void)
{
    if (!g_started)
        return;

    DWORD inserted = 0, removed = 0;
    if (XGetDeviceChanges(XDEVICE_TYPE_GAMEPAD, &inserted, &removed))
    {
        for (DWORD port = 0; port < NX_INPUT_PORTS; ++port)
        {
            DWORD mask = 1UL << port;
            if (removed & mask)
            {
                if (g_pads[port].handle)
                    XInputClose(g_pads[port].handle);
                memset(&g_pads[port], 0, sizeof(g_pads[port]));
            }
            if (inserted & mask)
            {
                if (g_pads[port].handle)
                    XInputClose(g_pads[port].handle);
                memset(&g_pads[port], 0, sizeof(g_pads[port]));
                g_pads[port].handle = XInputOpen(XDEVICE_TYPE_GAMEPAD, port, XDEVICE_NO_SLOT, NULL);
                g_pads[port].connected = (g_pads[port].handle != NULL);
            }
        }
    }

    unsigned long now = GetTickCount();
    for (DWORD port = 0; port < NX_INPUT_PORTS; ++port)
    {
        rx_pad *pad = &g_pads[port];
        if (!pad->connected || !pad->handle)
            continue;

        XINPUT_STATE raw;
        if (XInputGetState(pad->handle, &raw) == ERROR_SUCCESS)
        {
            pad->packet = raw.dwPacketNumber;
            pad->state.buttons = raw.Gamepad.wButtons;
            memcpy(pad->state.analog_buttons, raw.Gamepad.bAnalogButtons, 8);
            pad->state.thumb_left_x = raw.Gamepad.sThumbLX;
            pad->state.thumb_left_y = raw.Gamepad.sThumbLY;
            pad->state.thumb_right_x = raw.Gamepad.sThumbRX;
            pad->state.thumb_right_y = raw.Gamepad.sThumbRY;
        }

        if (pad->rumble_pending && pad->feedback.Header.dwStatus != ERROR_IO_PENDING)
        {
            int stopping = (pad->want_left == 0 && pad->want_right == 0);
            if (stopping || (now - pad->rumble_sent_ms) >= RUMBLE_INTERVAL_MS)
            {
                if (rumble_differs(pad))
                {
                    memset(&pad->feedback, 0, sizeof(pad->feedback));
                    pad->feedback.Rumble.wLeftMotorSpeed = pad->want_left;
                    pad->feedback.Rumble.wRightMotorSpeed = pad->want_right;
                    XInputSetState(pad->handle, &pad->feedback);
                    pad->rumble_left = pad->want_left;
                    pad->rumble_right = pad->want_right;
                    pad->rumble_known = 1;
                    pad->rumble_sent_ms = now;
                }
                pad->rumble_pending = 0;
            }
        }
    }
}

int nx_input_gamepad(unsigned long port, struct nx_gamepad_state *state, unsigned long *packet)
{
    if (port >= NX_INPUT_PORTS || !g_pads[port].connected)
        return 0;
    if (state)
        *state = g_pads[port].state;
    if (packet)
        *packet = g_pads[port].packet;
    return 1;
}

void nx_input_rumble(unsigned long port, unsigned short left, unsigned short right)
{
    if (port >= NX_INPUT_PORTS || !g_pads[port].connected)
        return;
    rx_pad *pad = &g_pads[port];
    pad->want_left = left;
    pad->want_right = right;
    pad->rumble_pending = 1;
}

} /* extern "C" */
