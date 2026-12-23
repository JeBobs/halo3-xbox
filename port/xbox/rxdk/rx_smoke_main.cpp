/*
 * RX_SMOKE_MAIN.CPP
 *
 * Standalone Phase 2 RXDK verification entry point (built into
 * build-xbox-rxdk/smoke/default.xbe by port/xbox/build/link-xbox-rxdk.py).
 *
 * Exercises the real RXDK halo3_xbox layer end-to-end:
 *   - Early startup (nx_startup_screen, drive mounts, HDD log T:\halo3.log)
 *   - Watchdog + crash dump handler
 *   - RXDK Direct3D8 GPU backend (rx_gpu) + renderer test screen
 *   - RXDK XInput gamepads (rx_input)
 *   - RXDK DirectSound 48kHz audio ring (rx_audio)
 *   - RXDK XNet/xonline.lib networking + RemoteControl TCP port 1001 (rx_remote)
 *   - Clean exit to dashboard on Back+Start or RemoteControl EXIT
 */
#include <xboxkrnl/xboxkrnl.h>

#include <stdio.h>
#include <string.h>

#include "nx.h"
#include "rx_gpu.h"
#include "rx_remote.h"

extern "C" {

static void silence_audio_fill(short *samples, unsigned long frames)
{
    if (samples && frames)
        memset(samples, 0, frames * 2UL * sizeof(short));
}

int halo3_shell_main(void)
{
    nx_log_breadcrumb("rxdk smoke: starting");
    nx_input_start();
    nx_audio_start(silence_audio_fill, "dsound", 0);

    if (!nx_gpu_start(512 * 1024))
    {
        nx_print("halo3-xbox: rxdk smoke: GPU start failed\n");
        Sleep(5000);
        return 1;
    }

    IDirect3DDevice8 *dev = (IDirect3DDevice8 *)rx_gpu_device();
    unsigned long frame = 0;

    for (;;)
    {
        nx_input_poll();
        rx_remote_poll();

        struct nx_gamepad_state pad;
        unsigned long packet = 0;
        if (nx_input_gamepad(0, &pad, &packet))
        {
            /* Back (0x20) + Start (0x10) exits cleanly to dashboard. */
            if ((pad.buttons & 0x0030) == 0x0030)
                break;
        }

        if (dev)
        {
            unsigned long r = (frame * 2UL) & 0xFFUL;
            unsigned long g = 64UL;
            unsigned long b = 128UL;
            D3DCOLOR clear_color = D3DCOLOR_XRGB(r, g, b);
            dev->Clear(0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
                clear_color, 1.0f, 0);
        }

        nx_gpu_finish();
        if ((frame % 60UL) == 0)
        {
            char line[128];
            unsigned long total = 0, avail = 0;
            nx_memory_status(&total, &avail);
            snprintf(line, sizeof(line),
                "halo3-xbox: rxdk smoke frame=%lu mem_free=%lu MB\n",
                frame, avail / (1024UL * 1024UL));
            nx_log_quiet(line);
        }
        frame++;
    }

    nx_print("halo3-xbox: rxdk smoke exiting cleanly\n");
    nx_log_flush();
    rx_remote_shutdown();
    return 0;
}

/* ---- Standalone smoke stubs for halo3_runtime / halo3_sdk / halo3_game hooks ----
 * Only linked in the standalone smoke XBE (never in the full game link). */
#define SMOKE_ZERO(fn) int fn(void) { return 0; }
SMOKE_ZERO(dlmalloc_footprint)
SMOKE_ZERO(dlmalloc_trim)
SMOKE_ZERO(dlmallopt)
SMOKE_ZERO(live_host_delete_file)
SMOKE_ZERO(network_memory_initialize)
SMOKE_ZERO(network_memory_shared_initialize)
SMOKE_ZERO(port_config_init)
SMOKE_ZERO(port_d3d_texture_get_source)
SMOKE_ZERO(port_live_enabled)
SMOKE_ZERO(port_live_sign_out)
SMOKE_ZERO(port_live_user_auth_result)
SMOKE_ZERO(port_live_user_connecting)
SMOKE_ZERO(port_live_user_gamertag)
SMOKE_ZERO(port_live_user_generation)
SMOKE_ZERO(port_live_user_signed_in)
SMOKE_ZERO(port_live_xbox_account_copy)
SMOKE_ZERO(port_live_xbox_account_info)
SMOKE_ZERO(port_live_xbox_connect)
SMOKE_ZERO(port_live_xbox_data_file)
SMOKE_ZERO(port_live_xbox_profile_file)
SMOKE_ZERO(port_map_swap_after_read)
SMOKE_ZERO(port_map_swap_before_write)
SMOKE_ZERO(port_profile_count)
SMOKE_ZERO(port_profile_sign_in)
SMOKE_ZERO(port_profile_signed_in)
SMOKE_ZERO(port_profile_signed_in_on)
SMOKE_ZERO(port_profile_user)
SMOKE_ZERO(port_storage_data_read)
SMOKE_ZERO(port_storage_data_write)
SMOKE_ZERO(port_volume_information)
SMOKE_ZERO(port_xam_guide_begin)
SMOKE_ZERO(port_xam_guide_end)
SMOKE_ZERO(port_xam_guide_pulse)
SMOKE_ZERO(port_xam_last_used_controller)
SMOKE_ZERO(port_xam_signin_changed)
SMOKE_ZERO(xaudio_xs_statistics)
SMOKE_ZERO(xbox_havok_small_range)
SMOKE_ZERO(xbox_report_game_state)
SMOKE_ZERO(xbox_report_havok)
SMOKE_ZERO(xbox_report_interface)
SMOKE_ZERO(xbox_report_rasterizer)
SMOKE_ZERO(xbox_report_shell)
SMOKE_ZERO(xenos_texture_get_layout)
SMOKE_ZERO(xenos_tiled_offset_2d)

/* Minimal pass-through path resolver so HDD logging (T:\halo3.log) works in the smoke XBE. */
int port_storage_path(const char *name, int access, char *out, unsigned long *error)
{
    (void)access;
    if (error)
        *error = 0;
    if (!name || !name[0] || !out)
        return 0;
    snprintf(out, 260, "%s", name);
    return 1;
}

} /* extern "C" */
