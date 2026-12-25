/*
XBOX_ZERO.C

Host hooks the console does without, answered in one place: invites and
lobby codes, keyboard and mouse, DLC packages, Waves effects, voice chat, the in-game Guide,
minidumps, and the PC renderer's Vulkan frontend (port_vk_*: the null device,
port/sdk/d3d/null_device.cpp, calls it; the console's renderer draws from the
game's seams instead, port/xbox/RENDERER.md).

Every one is a cdecl function, where the caller removes its own arguments,
so one body that returns 0 serves them all whatever their parameters: void
results ignore it, integers read 0 (off, absent, nothing), pointers NULL.
The few whose 0 would mean success are answered 1 below, and the Vulkan
frontend's frame clock gives the console's real rates.
*/

#define ZERO(name) ".globl _" #name "\n_" #name ":\n"
#define ZERO_CXX(name) ".globl \"" name "\"\n\"" name "\":\n"

__asm__(
	".text\n"
	".p2align 4\n"
	/* the Vulkan frontend */
	ZERO(port_vk_begin_export) ZERO(port_vk_begin_texture_export) ZERO(port_vk_buffer_lock)
	ZERO(port_vk_buffer_was_mapped) ZERO(port_vk_buffer_written) ZERO(port_vk_clear) ZERO(port_vk_clear_edram)
	ZERO(port_vk_compute_constants) ZERO(port_vk_compute_dispatch) ZERO(port_vk_compute_resource)
	ZERO(port_vk_display_gamma_pwl) ZERO(port_vk_display_gamma_query) ZERO(port_vk_display_gamma_ramp)
	ZERO(port_vk_draw) ZERO(port_vk_draw_tessellated) ZERO(port_vk_end_export) ZERO(port_vk_frame_interpolation)
	ZERO(port_vk_geometry) ZERO(port_vk_indices) ZERO(port_vk_invalidate_draw_caches) ZERO(port_vk_present)
	ZERO(port_vk_query_begin) ZERO(port_vk_query_end) ZERO(port_vk_query_result) ZERO(port_vk_query_result_flush)
	ZERO(port_vk_record_acquire) ZERO(port_vk_record_drain) ZERO(port_vk_record_fence)
	ZERO(port_vk_record_fence_pending) ZERO(port_vk_record_release) ZERO(port_vk_record_resource_idle)
	ZERO(port_vk_render_state) ZERO(port_vk_resize_back_buffer) ZERO(port_vk_resolve) ZERO(port_vk_resource_touched)
	ZERO(port_vk_sampler) ZERO(port_vk_sampler_state) ZERO(port_vk_set_back_buffer) ZERO(port_vk_set_depth_stencil)
	ZERO(port_vk_set_display_gamma) ZERO(port_vk_set_render_target) ZERO(port_vk_set_shadows)
	ZERO(port_vk_shader_register) ZERO(port_vk_shadows) ZERO(port_vk_shell_analyze_shader)
	ZERO(port_vk_shell_apply_begin_clear) ZERO(port_vk_shell_available) ZERO(port_vk_shell_begin)
	ZERO(port_vk_shell_draw) ZERO(port_vk_shell_end) ZERO(port_vk_shell_trace) ZERO(port_vk_stream)
	ZERO(port_vk_surface) ZERO(port_vk_texture) ZERO(port_vk_texture_header_changed) ZERO(port_vk_texture_lock)
	ZERO(port_vk_texture_lock_mode) ZERO(port_vk_texture_written) ZERO(port_vk_config_revision)
	ZERO(port_vk_memory_placed) ZERO(port_vk_shader_forget)
	ZERO(port_vk_shader_pack_index) ZERO(port_vk_texels_written) ZERO(port_vk_presented_extent)
	ZERO(port_vk_frame_count) ZERO(port_vk_last_frame) ZERO(port_vk_export_read)
	/* (Xbox Live itself is upstream's live.c over nx_live.c; its invites and lobby codes, invite.c, are not built) */
	ZERO(port_invite_received)
	ZERO(port_invite_accepted) ZERO(port_invite_presence) ZERO(port_invite_presence_session)
	ZERO(port_invite_presence_session_deleted) ZERO(port_invite_trace) ZERO(invite_lobby_update)
	/* keyboard and mouse */
	ZERO(port_input_kbm_action_label) ZERO(port_input_keyboard_actions) ZERO(port_input_keyboard_context)
	ZERO(port_input_keyboard_diag_preset) ZERO(port_input_keyboard_report_game) ZERO(port_input_keyboard_report_player)
	ZERO(port_input_keyboard_report_zoom) ZERO(port_input_keyboard_state) ZERO(port_input_keyboard_suppress)
	ZERO(port_input_keyboard_trace) ZERO(port_input_keyboard_trace_actions) ZERO(port_input_last_source_is_kbm)
	ZERO(port_input_mouse_aiming) ZERO(port_input_mouse_look) ZERO(port_input_note_gamepad_activity)
	ZERO(port_input_script_state)
	/* (the key binding table, port_kbm_*, is upstream's own: port/sdk/input/kbm_bindings.c stays in the build.
	The settings reader normalises the binding settings whatever the machine, and takes the text
	port_kbm_action_default returns straight to its length: a NULL from here faulted the fifth test disc.) */
	/* (system link's host side is nx_lan.c) */
	/* Waves, voice chat, the Guide's widgets, minidumps, renderer odds and ends */
	/* (the Waves modules are port/sdk/audio/waves_bypass.c's: the game halts when its sound starts without them) */
	ZERO(_xhv_voicechat_mode)
	/* (LIVE UI: guide_button, guide_controller, guide_controller_lost and guide_showing are nx_liveui.c's) */
	ZERO(guide_ingame_ui_render) ZERO(guide_menu_update) ZERO(guide_toast_post_icon)
	ZERO(tag_resource_cache_module_get_section) ZERO(tag_resource_cache_module_section_count)
	ZERO(tag_resource_cache_next_readable_memory_range)
	ZERO(xenon_minidump_enumerate_thread_handles) ZERO(xenon_minidump_get_loaded_module_count)
	ZERO(xenon_minidump_get_module_info) ZERO(xenon_minidump_get_thread_context)
	ZERO(xenon_minidump_get_thread_handle) ZERO(xenon_minidump_get_thread_information)
	ZERO(rasterizer_device_prepare_thread_release) ZERO(rasterizer_set_packed_blend_state)
	ZERO_CXX("?rasterizer_set_packed_blend_state@@YAXPAUD3DDevice@@KUblend_state_value@@@Z")
	/* the PC renderer's start-up and high-resolution text (the null device stays headless) */
	ZERO(port_vulkan_device_startup) ZERO(port_vulkan_device_active)
	ZERO_CXX("?port_ui_hd_text_enabled@@YA_NXZ") ZERO_CXX("?port_ui_hd_text_prepare_atlas@@YA_NXZ")
	ZERO_CXX("?port_ui_hd_text_reserve_atlases@@YAXXZ")
	ZERO_CXX("?port_ui_hd_text_glyph@@YAPAUD3DTexture@@IIPAUs_port_ui_hd_glyph@@PATreal_rectangle2d@@@Z")
	/* the Guide's screens and the music player: shown at once, nothing to show (XShowSigninUI signs the waiting
	controllers in: xbox_runtime.c) */
	ZERO(XShowCustomMessageComposeUI) ZERO(XShowDeviceSelectorUI) ZERO(XShowFriendRequestUI) ZERO(XShowFriendsUI)
	ZERO(XShowGamerCardUI) ZERO(XShowKeyboardUI) ZERO(XShowMessageComposeUI) ZERO(XShowPlayerReviewUI)
	ZERO(XEnableGuestSignin) ZERO(XMPOverrideBackgroundMusic) ZERO(XMPRestoreBackgroundMusic)
	"\txorl %eax, %eax\n"
	"\tret\n"
	".p2align 4\n"
	/* HRESULT E_FAIL: no voice chat engine, and no JPEG or PNG files (the menus' map pictures are the console's own
	textures: override/tu/interfacelibxbox/gui_custom_bitmap_widget.cpp) */
	ZERO(XHVCreateEngine)
	ZERO(D3DXGetImageInfoFromFileInMemory) ZERO(D3DXLoadSurfaceFromFileInMemory) ZERO(D3DXSaveSurfaceToFileInMemory)
	"\tmovl $0x80004005, %eax\n"
	"\tret\n"
	".p2align 4\n"
	/* error codes where 0 would mean success: no DLC package, no Guide */
	ZERO(port_stfs_open) ZERO(port_stfs_path) ZERO(port_stfs_peek) ZERO(port_stfs_read) ZERO(guide_open)
	"\tmovl $1, %eax\n"
	"\tret\n");

/* the Vulkan frontend's frame clock (null_device.cpp paces Present by it):
the console's NTSC refresh, the game's 30 frames a second, two blanks a frame */
unsigned int port_vk_vertical_blank_rate(void)
{
	return 60;
}

unsigned int port_vk_frame_rate(void)
{
	return 30;
}

unsigned int port_vk_frame_blanks(void)
{
	return 2;
}

unsigned int port_vk_render_resolution_scale(void)
{
	return 1;
}

/* The game's pager tells the Vulkan frontend of every resource page it reads
in or moves (port/probe/include/cache/cache_file_byte_swap.h). On the
console the renderer takes the note (port/xbox/render, xr_game.c): it keeps
NV2A textures converted from those pages, and converts one again when its
page has been rewritten since. From any thread; it only records the range. */
void xr_game_memory_streamed(const void *base, unsigned long size);

void port_vk_memory_streamed(const void *base, unsigned int size)
{
	xr_game_memory_streamed(base, size);
}

/* the null device's resource epoch (it reads it atomically), and the Vulkan
device's start: never, so the null device stays headless (null_device.cpp gpu()) */
unsigned int g_port_vk_resource_touch_epoch;
int g_port_vulkan_device_started;
