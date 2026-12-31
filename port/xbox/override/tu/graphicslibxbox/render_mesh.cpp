#include "geometry/geometry_definitions.h"
#include "rasterizer/rasterizer_state_globals.h"
#include "render/camera_fx_globals_types.h"
// graphicslibxbox/render_mesh.obj: from the records 0x171020 0x174580 0x175810 0x175898 0x230668 0x459f78
// @compiler xdk6130
// @flags /TP /O2 /Oc
#include "tag_files/tag_groups.h"
#include "effects/effect_array_globals.h"
#include "rasterizer/rasterizer_primitives.h"
#include "math/matrix_math_types.h"
#include "memory/data_types.h"
#include <xtl.h>
#include "rasterizer/rasterizer.h"
#include <string.h>
#include "render/render_mesh.h"
#include "render/render_lightmap_shadows_globals.h"
#include "rasterizer/xenon/rasterizer_xenon_submit.h"
#include "render_methods/render_method_submit.h"
#include "render_methods/render_method_submit_globals.h"
#include "render_methods/render_method_data.h"
#include "effects/decals.h"
#include "rasterizer/xenon/rasterizer_xenon_main_globals.h"
// @address 0x8368d0 g_player_render_tuning
// @address 0x8c46eb ?m_valid@c_render_method_data@@2_NA
// @address 0x16fd28 rasterizer_set_alpha_test_enabled
// @address 0x16f0a8 rasterizer_set_packed_blend_state
#include "cache/cache_files.h"
#include "cache/cache_file_header.h"
#include "cache/cache_file_tag_resource_runtime_interface.h"
#include "cache/geometry_storage.h"
#include "cache/tag_resource_cache_thread_lock.h"
#include "geometry/geometry_block_types.h"
#include "memory/datum_index.h"
#include "multithreading/thread_tls.h"
#include "scenario/scenario.h"
#include "rasterizer/rasterizer_geometry_types.h"
#include "rasterizer/rasterizer_vertex_buffer.h"
#include "models/model_skinning_matrix_types.h"
#include "render/render.h"
#include "render/render_objects.h"
#include "rasterizer/rasterizer_vertex_types.h"
#include "render_methods/render_method.h"
#include "math/real_math_types.h"
#include "math/spherical_harmonics.h"
#include "render_methods/render_method_definitions.h"
#include "tag_files/tag_types.h"
#include "render/shader_extern_info_types.h"

// @address 0x81dc00 g_last_skinning_matrix_address
const s_model_skinning_matrix *g_last_skinning_matrix_address;


// @address 0x81dacc g_last_skinning_matrix_count


#include "geometry/render_geometry_mesh_types.h"
#include "geometry/render_geometry_parts.h"


#include "geometry/render_geometry_types.h"
#include "geometry/geometry_material_types.h"

#include "cutscene/cinematic_globals_types.h"
#include "scenario/scenario_structure_bsp_reference.h"  // (night render) the sky of a BSP
#include "models/render_model_definitions.h"  // (the sky model's light)
#include "sky_atm/atmosphere_external.h"
#include "sky_atm/real_linear_rgb_color_types.h"
#include "game/players_globals.h"


#include "effects/decal_definition_types.h"

#include "effects/decal_system_types.h"
#include "memory/data.h"

#include "effects/decal_types.h"

// port/xbox/render (the original Xbox's renderer; port/xbox/render/xr_game.h). This file is the playable build's unit
// (port/probe/tu/graphicslibxbox/render_mesh.cpp) with render_mesh_part handing each part to that renderer instead of
// to the Xbox 360's shaders, and with the two node submissions remembered for it. Each change is under
// PORT_XBOX_RENDER. c_decal::render and render_dynamic_mesh below are as they were: decals and the dynamic meshes
// still go to the shadow device, which draws nothing.
#define PORT_XBOX_RENDER 1
#ifdef PORT_XBOX_RENDER
#include "bitmaps/bitmap_group_definitions.h"
#include "bitmaps/bitmap_data.h"
#include "bitmaps/bitmap_group.h"
#include "rasterizer/rasterizer_textures_cache.h"
#include "rasterizer/rasterizer_implicit_geometry_types.h"
#include "rasterizer/rasterizer_index_buffer.h"
#include "rasterizer/rasterizer_render_globals_types.h"
#include "render/views/player_view_types.h"
#include "render/render_texture_camera_view_globals.h"
#include "scenario/scenario_tag.h"
#include "scenario/scenario_lightmap_types.h"
#include "scenario/scenario_lightmap_definitions.h"
extern unsigned long g_active_structure_bsp_mask;

#include "../../../render/xr_glow.h"

// (port/xbox/render/xr_game.h's, which this unit has no include path to: the two must match field for field)
struct xr_game_mesh
{
    const void *vertices;
    long vertex_stride;
    long vertex_count;
    long vertex_type;
    const unsigned short *indices;
    long index_count;
    long primitive_type;
    const float *view_projection;
    const float *compression;
    const float *nodes;
    long node_count;
    long node_first;
    unsigned long nodes_serial;
    const void *texture_header;
    float texture_transform[4];
    long address_mode;
    long filter_mode;
    long blend_mode;
    long alpha_test;
    long cull_mode;
    long depth_test, depth_write;
    long material;
    long texture_state;
    float color[3];
    long color_set;
    long light_kind;
    const void *light_texture_header;
    const void *light_vertices;
    long light_stride;
    float light_scale;
    float light_color[3];
    const void *tint_texture_header;
    float tint_gain;   // (mpvis: h3_tintgain.py, the struct's copy)
    const void *change_texture_header;
    long change_count;
    float change_colors[4][3];
    float change_transform[4];
    long illum_kind;
    float illum_off_color[3];
    float illum_meter_value;
    const void *blend_texture_header;
    float blend_transform[4];
    long blend_address_mode;
    long terrain_layer_mask;
    long terrain_grain_layer;
    const void *layer_texture_header[4][2];
    float layer_transform[4][2][4];
    long layer_address_mode[4][2];
    long layer_filter_mode[4][2];
    long object_light_set;
    float object_light[3];
    long object_shade;          // (h3_fpshade) object_sh holds the light's spherical harmonics
    float shadow_light[3], shadow_share;                    // (xr_shadows.h)
    float object_sh[3][9];
    float object_light_boost;   // what the game's minimum (light_scale) multiplied the light by (1: none)
    long first_person;          // drawn in the first-person pass (c_player_view::render_first_person)
    // (build 85) the material's detail map and specular (xr_game.h)
    const void *detail_texture_header;
    float detail_transform[4];
    long detail_address_mode;
    float sheen[3];
    long sheen_mask;
    // (build 87) two_detail's second detail map (xr_game.h)
    const void *detail2_texture_header;
    float detail2_transform[4];
    long detail2_address_mode;
    // an object's specular (xr_game.h)
    float mirror[3][3], slant, highlight[3], highlight_power;
    long cube_bsp, cube_image;
    // a surface that is nothing but its glow (xr_glow.h)
    const struct xr_glow *glow;
    long glow_count, glow_late;
    // active camouflage: how far it is in (xr_game.h)
    float camo;
};
extern "C" { float port_xbox_camo = 0.0f; }   // of the object being drawn at its entry point (render_objects.cpp)
extern "C" unsigned char g_render_first_person_active;   // render_player_view.cpp
extern "C" void xr_game_set_window(long x0, long y0, long x1, long y1, long screen_width, long screen_height);
extern "C" int xr_game_camera_drawing(void);
extern "C" const void *xr_game_camera_header(void);
extern "C" void xr_game_draw_mesh(const struct xr_game_mesh *mesh);
extern "C" const void *xr_copy(const void *data, unsigned long bytes);   // where to draw a buffer from: render/xr_copies.c
extern "C" void xr_game_set_map(const char *name);
extern "C" int xr_game_sky_layers(void);
extern "C" void xr_game_mesh_sky_layer(float opacity);
// the level's sky model's materials, which render_objects.cpp's hook notes when it submits the sky object
extern "C" { const void *port_xbox_sky_materials = 0; }
// the sky object a view sees (render_objects.cpp's hook), for the renderer: its model's light, and the words the converter
// writes where a cache file's tag reference keeps its name's length, 0 there: the bitmap tag that holds the sky's picture, in
// the first material's, the dome's word in the second's, the sun's two in the next, the sea's in the fifth's (port/xbox/tools/h3x_sky.py)
extern "C" const void *port_xbox_sky_model(long object_index);      // (geometry_sampling.cpp: a render_model_definition)
extern "C" void xr_game_sky_model(const float *light, const unsigned long words[4], const void *picture);
extern "C" void port_xbox_sky_seen(long object_index)
{
    const render_model_definition *model = (const render_model_definition *)port_xbox_sky_model(object_index);
    if (!model || model->materials.count < 2)
        return;
    unsigned long words[5] = { 0, 0, 0, 0, 0 };
    for (long index = 0; index < 5 && index < model->materials.count; index++)
        words[index] = *(const unsigned long *)((const char *)model->materials.address + index * 0x24 + 8);
    const unsigned long bitmap = words[0];
    c_rasterizer_texture_ref texture_ref;
    texture_ref.clear();
    const bitmap_data *entry;
    const bool here = bitmap != 0 && ::bitmap_group_get_xenon_hardware_format(bitmap, 0, &texture_ref, &entry, (__int64 *)0) &&
        texture_ref.valid();
    xr_game_sky_model(model->ravi_red, words + 1, here ? texture_ref.get_d3d_texture() : 0);
}
// (render_method_submit.cpp's: a material's constants with their animated values, as a pass of it would set them)
struct port_xbox_destination_info { short constant_index; short register_index; };
extern "C" void update_constants(long context, real_vector4d *constants, port_xbox_destination_info *destinations,
    short *destination_count, const s_tag_block_index &range, const s_tag_block &routes, const s_tag_block &parameters);
// (render_structure.cpp's: what lights the instance whose part is being drawn)
extern "C" {
struct port_xbox_instance_light_data
{
    long kind;
    const void *vertices;
    long stride;
    long count;
    float color[3];
    float scale0;
};
extern port_xbox_instance_light_data port_xbox_instance_light;
extern long port_xbox_drawing_bsp;     // (render_structure.cpp: the BSP of the level part being drawn; h3_campaign.py)
}

// The nodes the game last submitted for the meshes that follow (the Xbox 360's vertex shader constants from 16): one
// for a rigid mesh, a model's for a skinned one. The Xbox 360 device had them in its constants or its command buffer;
// here they are kept where the game has them (the caller's array lives until its meshes are drawn; a rigid matrix is
// copied, its caller's being a local), with a number that changes at every submission.
static s_model_skinning_matrix port_xbox_rigid_node;
static const float *port_xbox_nodes;
static long port_xbox_node_count;
static unsigned long port_xbox_nodes_serial;
#endif

void real_matrix4x3_to_s_model_skinning_matrix(s_model_skinning_matrix *skinning, const real_matrix4x3 *matrix)
{
    skinning->rows[0][0] = matrix->scale * matrix->rotation.forward.i;
    skinning->rows[0][1] = matrix->scale * matrix->rotation.left.i;
    skinning->rows[0][2] = matrix->scale * matrix->rotation.up.i;
    skinning->rows[0][3] = matrix->position.x;
    skinning->rows[1][0] = matrix->scale * matrix->rotation.forward.j;
    skinning->rows[1][1] = matrix->scale * matrix->rotation.left.j;
    skinning->rows[1][2] = matrix->scale * matrix->rotation.up.j;
    skinning->rows[1][3] = matrix->position.y;
    skinning->rows[2][0] = matrix->scale * matrix->rotation.forward.k;
    skinning->rows[2][1] = matrix->scale * matrix->rotation.left.k;
    skinning->rows[2][2] = matrix->scale * matrix->rotation.up.k;
    skinning->rows[2][3] = matrix->position.z;
}

// @address 0x175810 ?render_mesh_submit_rigid_matrix@@YAXPBUreal_matrix4x3@@@Z
void render_mesh_submit_rigid_matrix(struct real_matrix4x3 const * matrix)
{
    s_model_skinning_matrix constants;
    real_matrix4x3_to_s_model_skinning_matrix(&constants, matrix);
#ifdef PORT_XBOX_RENDER
    port_xbox_rigid_node = constants;
    port_xbox_nodes = &port_xbox_rigid_node.rows[0][0];
    port_xbox_node_count = 1;
    port_xbox_nodes_serial++;
    // (the nodes a skinned mesh was last given are not the renderer's any more: nothing may take them for sent)
    g_last_skinning_matrix_address = 0;
    g_last_skinning_matrix_count = 0;
#endif
    if (c_render_globals::get_skinning_constants_owned()) {
        D3DVECTOR4 *destination;
        c_rasterizer::get_device()->GpuBeginVertexShaderConstantF4(16, &destination, 4);
        memcpy(destination, &constants, sizeof(constants));
    } else {
        c_rasterizer::get_device()->SetVertexShaderConstantF(16, constants.rows[0], 3);
    }
}



void render_mesh_submit_skinning(const s_model_skinning_matrix *matrices, long matrix_count)
{
#ifdef PORT_XBOX_RENDER
    port_xbox_nodes = &matrices->rows[0][0];
    port_xbox_node_count = matrix_count;
    port_xbox_nodes_serial++;
#endif
    if (c_render_globals::get_skinning_constants_owned()) {
        D3DVECTOR4 *constants;
        c_rasterizer::get_device()->GpuBeginVertexShaderConstantF4(16, &constants, ((matrix_count + 1) * 3) & ~3);
        memcpy(constants, matrices, matrix_count * 3 * sizeof(real_vector4d));
    } else {
        ::c_rasterizer::set_vertex_shader_constant(16, matrix_count * 3, (real_vector4d const *)(const float *)matrices);
    }
    g_last_skinning_matrix_address = matrices;
    g_last_skinning_matrix_count = matrix_count;
}

// @address 0x4aee0 k_mesh_part_type_entry_points
// @rdata 0x8204aee0..0x8204aef0
const long k_mesh_part_type_entry_points[] = {
    _entry_point_static_sh, _entry_point_static_prt_ambient, _entry_point_static_prt_linear, _entry_point_static_prt_quadratic};
// @rdata-end

namespace {
__forceinline bool render_mesh_game_paused()
{
    bool paused = false;
    if (cinematic_globals)
        paused = cinematic_globals->in_progress;
    return paused;
}
}


#ifdef PORT_XBOX_RENDER
// Whether this renderer draws a part of a material when the game submits it at an entry point (a pass's shader).
//
// The Xbox 360 drew an opaque surface twice: its albedo into one buffer (entry point albedo), then its lighting into
// the frame (one of the static lighting entry points), reading the albedo back. Blended surfaces, and the kinds of
// material that have no albedo shader at all, were drawn once, later, with one shader that did both. This renderer
// has one buffer and no lighting yet, so each surface is drawn once, with its diffuse map:
//   - never at the entry points of passes it does not have (dynamic lights, shadows, the lightmap debug mode, the
//     water's tessellation), nor at one the material's template has no shader for (the game's own test,
//     render_method_submit_set_shader_state);
//   - at active camouflage's: whatever it is, as the picture behind it;
//   - an opaque material that has an albedo shader: at the albedo entry point only;
//   - any other: at whichever other entry point the game submits it.
static bool port_xbox_drawn_at_albedo(const rasterizer_implicit_geometry_template *shader_template, long alpha_blend_mode)
{
    return alpha_blend_mode == c_rasterizer::_alpha_blend_opaque && (shader_template->entry_point_mask & (1 << _entry_point_albedo)) != 0;
}
static bool port_xbox_mesh_draws_at(const rasterizer_implicit_geometry_template *shader_template, long alpha_blend_mode, int mode)
{
    switch (mode)
    {
    case _entry_point_dynamic_light:
    case _entry_point_shadow_generate:
    case _entry_point_shadow_apply:
    case _entry_point_lightmap_debug_mode:
    case _entry_point_water_tessellation:
    case _entry_point_dynamic_light_cinematic:
        return false;
    }
    if (mode < 0 || mode >= k_number_of_entry_points || !(shader_template->entry_point_mask & (1 << mode)))
        return false;
    if (mode == _entry_point_active_camo)
        return true;
    return port_xbox_drawn_at_albedo(shader_template, alpha_blend_mode) == (mode == _entry_point_albedo);
}

// The same rule for the renderers of objects and of the level (render_objects.cpp, render_structure.cpp), before they set a
// part's matrices, lighting and state: the engine submits every surface for both of the Xbox 360's passes. False: nothing of
// this material is drawn at this entry point. (Which of the lighting entry points it is may still change after this.)
extern "C" bool port_xbox_material_draws(const geometry_material *materials, long material_index, long mode)
{
    const long tag_index = material_index == NONE ? NONE : materials[material_index].render_method.index;
    if (tag_index == NONE || mode == _entry_point_active_camo)
        return true;
    const c_render_method *tag = TAG_GET('rm  ', c_render_method, tag_index);
    const s_render_method_postprocess_definition *postprocess = tag->postprocess.count > 0 ? tag->get_postprocess_definition() : 0;
    if (!postprocess || postprocess->template_reference.index == NONE)
        return true;
    return port_xbox_drawn_at_albedo((const rasterizer_implicit_geometry_template *)tag_get('rmt2',
        postprocess->template_reference.index), postprocess->alpha_blend_mode) == (mode == _entry_point_albedo);
}

// A material texture's bitmap as the pass at this entry point binds it (render_method_submit_update_animated_state):
// its frame animated by the object's functions where the pass animates it (a weapon's ammunition counter picks its
// digits so), else the material's own; and the texture's transform. NULL: no bitmap.
static const void *port_xbox_material_texture(const s_render_method_postprocess_definition *postprocess, long tag_index,
    int mode, long texture_index, real_vector4d *transform, const s_render_method_texture **out)
{
    if (texture_index < 0 || texture_index >= postprocess->textures.count)
        return 0;
    const s_render_method_texture *texture = &((const s_render_method_texture *)postprocess->textures.address)[texture_index];
    if (transform)
    {
        transform->i = transform->j = 1.0f;
        transform->k = transform->l = 0.0f;
        if (texture->transform != 255 && texture->transform < postprocess->real_constants.count())
            *transform = ((const real_vector4d *)((const s_tag_block &)postprocess->real_constants).address)[texture->transform];
    }
    // (a screen that shows the second camera's picture: render_method_submit_set_dynamic_texture's first)
    if (texture->type == 1 && xr_game_camera_header())
    {
        if (out)
            *out = texture;
        return xr_game_camera_header();
    }
    if (texture->bitmap.index == NONE)
        return 0;
    const bitmap_group *group = (const bitmap_group *)tag_get('bitm', texture->bitmap.index);
    long frame = texture->index;
    if (mode >= 0 && mode < postprocess->entry_points.count)
    {
        const s_rm_postprocess_pass *pass = &postprocess->passes[((const unsigned short *)postprocess->entry_points.address)[mode] & 0x3ff];
        for (long index = 0; index < (long)(pass->textures.value >> 10); index++)
        {
            const s_rm_constant_route *route = &((const s_rm_constant_route *)postprocess->routing_info.address)[(pass->textures.value & 0x3ff) + index];
            if (route->constant_index != texture_index)
                continue;
            const s_render_method_animated_parameter *animated = &postprocess->animations[route->parameter_index];
            float value = evaluate_function(tag_index, animated);
            frame = (long)((float)floor((float)fmod((double)animated->function.map_to_output_range_legacy(value),
                (double)(float)group->bitmaps.count)) + 0.5f);
        }
    }
    if (frame < 0)
        frame = 0;
    if (frame > group->bitmaps.count - 1)
        frame = group->bitmaps.count - 1;
    if (out)
        *out = texture;
    c_rasterizer_texture_ref texture_ref;
    texture_ref.clear();
    const bitmap_data *entry;
    if (frame < 0 || !::bitmap_group_get_xenon_hardware_format(texture->bitmap.index, frame, &texture_ref, &entry, (__int64 *)0) ||
        !texture_ref.valid())
        return 0;
    return texture_ref.get_d3d_texture();
}

// What the common shaders' ('rmsh') options ask beyond a diffuse map, as far as this renderer draws it. The options
// (c_render_method::options, a category's chosen option; the template's name lists them) of shaders\shader: category 0
// albedo (2 a constant colour, 3 two change colours, 4 four), 6 self-illumination (1 simple, 8 simple with an alpha
// mask). A shader's textures and real constants come in its options' order: the change colour map is texture 2 after
// the base and detail maps; a constant albedo has no texture, so its self-illumination map is texture 0, and that
// map's transform is followed by its colour and its intensity.
//   - Change colours: the object's (render_method_submit_set_extern_info leaves them in c_render_method_data, as the
//     Xbox 360's shader read them through render_method_submit_get_extern_constant). Without them the armour was its
//     light grey base map: white Spartans and Elites, in the lobby and in game.
//   - A surface that only adds light (the ammunition counters, the energy sword): its glows (port_xbox_glows).
//   - A surface of constant albedo that glows (the rifle's display and compass, a meter, a sky's stars, the Monitor's
//     eye): drawn as its self-illumination map times colour and intensity.
extern "C" char *port_xbox_getenv(const char *name);
extern "C" void xr_log(const char *format, ...);
static float port_xbox_gamma(float value);
static bool port_xbox_glows(xr_game_mesh *draw, const c_render_method *tag,
    const s_render_method_postprocess_definition *postprocess, long tag_index, int mode, bool hologram);
static void port_xbox_shader_options(xr_game_mesh *draw, const c_render_method *tag,
    const s_render_method_postprocess_definition *postprocess, long tag_index, int mode, bool diffuse_found)
{
    long albedo = tag->get_selected_option(0);
    long illumination = tag->get_selected_option(6);
    // one that only adds light is nothing but its glow
    if (port_xbox_glows(draw, tag, postprocess, tag_index, mode, false))
        return;
    if ((albedo == 3 || albedo == 4) && diffuse_found)
    {
        real_vector4d change_transform;
        const void *header = port_xbox_material_texture(postprocess, tag_index, mode, 2, &change_transform, 0);
        if (header)
        {
            draw->change_texture_header = header;
            draw->change_transform[0] = change_transform.i;
            draw->change_transform[1] = change_transform.j;
            draw->change_transform[2] = change_transform.k;
            draw->change_transform[3] = change_transform.l;
            draw->change_count = albedo == 3 ? 2 : 4;
            for (long index = 0; index < 4; index++)
            {
                real_vector4d color;
                render_method_submit_get_extern_constant(_render_method_extern_object_change_color_primary + index, &color);
                // The engine multiplies in linear light (albedo.fx: DETAIL_MULTIPLIER * base * detail * change_color, the
                // base through its texture's curve and the object's colour as it is stored); this renderer multiplies
                // the display's values, so the colour goes through the curve first. (Until 2026-12-25 it did not: armour
                // was drawn far too dark, a grey of 0.157 as 0.157 where the Xbox 360 showed 0.43.)
                draw->change_colors[index][0] = port_xbox_gamma(color.i);
                draw->change_colors[index][1] = port_xbox_gamma(color.j);
                draw->change_colors[index][2] = port_xbox_gamma(color.k);
            }
        }
    }
    // a meter (the plasma pistol's display): its map, its "off" and "on" colours and its value follow the transform
    if (albedo == 2 && (illumination == 1 || illumination == 5 || illumination == 8 || illumination == 6) && !diffuse_found)
    {
        real_vector4d transform;
        const s_render_method_texture *texture = 0;
        const void *header = port_xbox_material_texture(postprocess, tag_index, mode, 0, &transform, &texture);
        if (!header || !texture || texture->transform == 255)
            return;
        // the colour and the intensity with their animated values (a weapon's functions may drive them)
        real_vector4d constants[64];
        port_xbox_destination_info destinations[64];
        short destination_count = 0;
        long count = postprocess->real_constants.count();
        if (count > 64)
            count = 64;
        memcpy(constants, ((const s_tag_block &)postprocess->real_constants).address, count * sizeof(real_vector4d));
        if (mode >= 0 && mode < postprocess->entry_points.count)
        {
            const s_rm_postprocess_pass *pass = &postprocess->passes[((const unsigned short *)postprocess->entry_points.address)[mode] & 0x3ff];
            update_constants(tag_index, constants, destinations, &destination_count, pass->pixel_constants,
                postprocess->routing_info, postprocess->animations);
        }
        // (5, "illum detail": its detail map's transform comes between; the map is left out)
        const long after = illumination == 5 && postprocess->textures.count >= 2 ? 1 : 0;
        long color_index = texture->transform + 1 + after, intensity_index = texture->transform + 2 + after;
        if (illumination == 6)
        {
            if (texture->transform + 3 >= count)
                return;
            for (long channel = 0; channel < 3; channel++)
                draw->illum_off_color[channel] = port_xbox_gamma(constants[texture->transform + 1].n[channel]);
            draw->illum_meter_value = constants[texture->transform + 3].i;
            color_index = texture->transform + 2;
        }
        else if (intensity_index >= count)
            return;
        draw->texture_header = header;
        draw->texture_state = 0;
        draw->texture_transform[0] = transform.i;
        draw->texture_transform[1] = transform.j;
        draw->texture_transform[2] = transform.k;
        draw->texture_transform[3] = transform.l;
        draw->address_mode = texture->address_mode;
        draw->filter_mode = texture->filter_mode;
        for (long channel = 0; channel < 3; channel++)
            draw->color[channel] = port_xbox_gamma(constants[color_index].n[channel] * (illumination == 6 ? 1.0f : constants[intensity_index].i));
        draw->color_set = 1;
        draw->illum_kind = illumination == 8 ? 2 : illumination == 6 ? 3 : 1;
    }
}

// One part to the NV2A renderer: what render_mesh_part below did for the Xbox 360 (the material's shaders and their
// constants and textures through render_method_submit, the vertex streams, DrawIndexedPrimitive), reduced to what that
// renderer draws: the first vertex stream (position and texture coordinates), the part's indices, the view and
// projection and the mesh's compression as the game left them in the shadow device's vertex shader constants, the
// nodes last submitted, and of the material its diffuse map, its blend mode and its alpha test.
// The level's baked light, as the console's map converter leaves it (h3x_lightmap.py): the lightmap's first image is
// one 2D texture (the constant term of the Xbox 360's coefficients, encoded as the base maps are), to be multiplied
// into the surface. (The factor in coefficients_map_scale[1] is not taken: it brought every area's brightest tenth to
// "one" and so undid the exposure the light was baked at, by up to four stops.) A map that was not converted has
// eight layers there, which the renderer does not take: its surfaces stay unlit.
extern "C" float port_xbox_area_light(float scale0);
static bool port_xbox_level_lightmap(const void **texture_header, float *scale)
{
    if (!global_scenario || global_scenario->lightmap.index == NONE)
        return false;
    long bsp = 0;
    while (bsp < 16 && !(g_active_structure_bsp_mask & (1ul << bsp)))
        bsp++;
    if (bsp >= 16)
        return false;
    // PORT_XBOX (h3_campaign.py): a campaign zone set has several BSPs, each lit by its own lightmap: the one being drawn
    if (port_xbox_drawing_bsp >= 0 && port_xbox_drawing_bsp < 16 && (g_active_structure_bsp_mask & (1ul << port_xbox_drawing_bsp)))
        bsp = port_xbox_drawing_bsp;
    const s_scenario_lightmap_bsp_data *data = scenario_lightmap_find_bsp(global_scenario->lightmap.index, bsp);
    if (!data || data->coefficients_bitmap.index == NONE)
        return false;
    c_rasterizer_texture_ref texture_ref;
    texture_ref.clear();
    const bitmap_data *entry;
    if (!::bitmap_group_get_xenon_hardware_format(data->coefficients_bitmap.index, 0, &texture_ref, &entry, (__int64 *)0) ||
        !texture_ref.valid())
        return false;
    *texture_header = texture_ref.get_d3d_texture();
    *scale = port_xbox_area_light(data->coefficients_map_scale[0].scale);
    return true;
}

// (mpvis: h3_objlight.py) The light on an object's parts: the constant term of the light the game worked out for the
// object (object_lights.cpp samples the level under it through geometry_sampling.cpp; render_objects.cpp's hook names it
// while the object's parts are drawn), as a lightmap texel there would hold it (h3x_lightmap.py: min(1, c0 / scale[0])
// ^ (1 / 2.2)), so that the object is as light as the level where it stands. The game's own minimum
// (render_objects_set_lighting_constants: light_scale over the light's luminance) is kept.
extern "C" const void *port_xbox_object_lighting;
// (night render) HALO3_XBOX_OBJECT_LIGHT_LOG=1 (a test setting, off by default): 'object light: ...' lines (below)
extern "C" void xr_log(const char *format, ...);
static int port_xbox_object_light_logging = 0;

// (night render) The sun of a BSP's sky, as the game finds it (atmosphere_query_sky_sun_parameters: the sky model's last
// lightgen light), towards the sun: the BSP's default sky's, else the scenario's first sky that has one (a BSP may name
// no default sky: the game itself picks a sky per cluster, render_structure.cpp's
// scenario_zone_set_structure_bsp_cluster_visible_sky_index_get). False without one (no sky, or no lightgen light:
// the query then leaves white and straight down).
static bool port_xbox_sky_sun(long bsp, float direction[3])
{
    static const void *cached_scenario = 0;
    static long cached_bsp = -1;
    static bool found = false;
    static float sun[3];
    if (cached_scenario != (const void *)global_scenario || cached_bsp != bsp)
    {
        cached_scenario = (const void *)global_scenario;
        cached_bsp = bsp;
        found = false;
        long preferred = NONE, used = NONE;
        real_linear_rgb_color color;
        real_vector3d d;
        color.red = color.green = color.blue = 0.0f;
        d.i = d.j = d.k = 0.0f;
        if (bsp >= 0 && bsp < global_scenario->structure_bsps.count)
            preferred = ((const scenario_structure_bsp_reference *)global_scenario->structure_bsps.address)[bsp].default_sky_index;
        for (long attempt = -1; attempt < global_scenario->skies.count && !found; attempt++)
        {
            const long sky = attempt < 0 ? preferred : attempt;
            if (sky < 0 || sky >= global_scenario->skies.count || (attempt >= 0 && sky == preferred))
                continue;
            atmosphere_query_sky_sun_parameters(sky, &color, &d);
            const float length = sqrtf(d.i * d.i + d.j * d.j + d.k * d.k);
            used = sky;
            if (length > 0.5f && length < 2.0f &&
                !(color.red == 1.0f && color.green == 1.0f && color.blue == 1.0f && d.k < -0.999f))
            {
                // (a sun is above the horizon: a direction that points down is the light's way, turned round)
                const float sign = d.k < 0.0f ? -1.0f : 1.0f;
                sun[0] = sign * d.i / length;
                sun[1] = sign * d.j / length;
                sun[2] = sign * d.k / length;
                found = true;
            }
        }
        if (port_xbox_object_light_logging)
            xr_log("object light: BSP %ld of %ld, its default sky %ld of %ld skies: sky %ld %s, colour %ld %ld %ld, direction "
                "%ld %ld %ld (thousandths)", bsp, (long)global_scenario->structure_bsps.count, preferred,
                (long)global_scenario->skies.count, used, found ? "has a sun" : "has none", (long)(1000.0f * color.red),
                (long)(1000.0f * color.green), (long)(1000.0f * color.blue), (long)(1000.0f * d.i), (long)(1000.0f * d.j),
                (long)(1000.0f * d.k));
    }
    if (found)
    {
        direction[0] = sun[0];
        direction[1] = sun[1];
        direction[2] = sun[2];
    }
    return found;
}

// (night render) HALO3_XBOX_OBJECT_LIGHT_LOG=1 (a test setting, off by default): a line for every 4000 third-person
// lights (20 lines at most) saying what the direction below did with them. what: 0 no constant term, 1 a light of its
// own, 2 a direction made up; t: how sunlit the spot is (c0 / scale[0]); share: the direction's weight
static void port_xbox_object_light_note(int what, float t, float share, long bsp)
{
    static long lines = 0, calls = 0, counts[3] = { 0, 0, 0 };
    static float t_sum = 0.0f, share_sum = 0.0f, share_max = 0.0f;
    if (!port_xbox_object_light_logging || lines >= 20)
        return;
    calls++;
    counts[what]++;
    if (what)
        t_sum += t;
    if (what == 2)
    {
        share_sum += share;
        share_max = share > share_max ? share : share_max;
    }
    if (calls < 4000)
        return;
    float sun[3] = { 0.0f, 0.0f, 0.0f };
    const bool found = port_xbox_sky_sun(bsp, sun);
    const long lit = counts[1] + counts[2];
    xr_log("object light: %ld third-person lights in BSP %ld: %ld given a direction (weight mean %ld, largest %ld "
        "thousandths), %ld with their own, %ld without light; sunlit mean %ld thousandths; sun %s (%ld %ld %ld thousandths)",
        calls, bsp, counts[2], counts[2] ? (long)(1000.0f * share_sum / (float)counts[2]) : 0L, (long)(1000.0f * share_max),
        counts[1], counts[0], lit ? (long)(1000.0f * t_sum / (float)lit) : 0L, found ? "found" : "not found",
        (long)(1000.0f * sun[0]), (long)(1000.0f * sun[1]), (long)(1000.0f * sun[2]));
    lines++;
    calls = counts[0] = counts[1] = counts[2] = 0;
    t_sum = share_sum = share_max = 0.0f;
}

// (night render) A direction for a third-person object's light whose linear terms are weak (the converted lightmaps
// keep only the constant term): the sun's, as much as the spot is sunlit, plus a little from above. In Halo's order the
// light is E(n) = 0.282095 s0 + 0.325735 (-x s3 - y s1 + z s2) + ..., so s3 = -a v.x, s1 = -a v.y, s2 = a v.z with
// a = 0.866025 s0 make the shading's ratio (xr_game.c, shade_constants) 1 + v.n. HALO3_XBOX_OBJECT_DIRECTION=0: none.
// Returns what the object's light is to be multiplied by, to be in the level's unit. The Xbox 360 lit both by the same E(n)
// (spherical_harmonics.fx, ravi_order_3). The level's is baked as E(n) / (2 * 0.282095), a surface lit evenly from its half
// of the sky being "one" (h3x_lightdir.py, along); the shading's ratio is E(n) / (0.282095 s0): twice that. So a light of
// its own is halved (until 2026-12-29 it was not: people, vehicles and weapons stood out pale), and one made up from the
// ground's colour, which is E already, gives a surface that faces up what the ground has.
static float port_xbox_object_light_direction(long bsp, float scale0, float red[9], float green[9], float blue[9], bool first_person)
{
    static int mode = -1;
    if (mode < 0)
    {
        const char *text = port_xbox_getenv("HALO3_XBOX_OBJECT_DIRECTION");
        mode = text && text[0] == '0' ? 0 : 1;
        text = port_xbox_getenv("HALO3_XBOX_OBJECT_LIGHT_LOG");
        port_xbox_object_light_logging = text && text[0] == '1';
    }
    const float c0 = red[0] * 0.212656f + green[0] * 0.715158f + blue[0] * 0.0721856f;
    if (!(c0 > 1.0e-6f) || !(c0 < 1.0e9f))
    {
        if (!first_person)
            port_xbox_object_light_note(0, 0.0f, 0.0f, bsp);
        return 1.0f;
    }
    float linear = 0.0f;
    for (long i = 1; i < 4; i++)
        linear += (float)fabs(red[i]) * 0.212656f + (float)fabs(green[i]) * 0.715158f + (float)fabs(blue[i]) * 0.0721856f;
    // (a light of its own nearby already gives it one)
    if (linear > 0.25f * c0)
    {
        if (!first_person)
            port_xbox_object_light_note(1, c0 / scale0, 0.0f, bsp);
        return 0.5f;
    }
    if (!mode || first_person)
        return 1.0f;
    // how sunlit the spot is: the constant term as the lightmap holds it (h3x_lightmap.py: t = c0 / scale[0])
    float share = (c0 / scale0 - 0.25f) / 0.45f;
    share = share < 0.0f ? 0.0f : share > 1.0f ? 1.0f : share;
    float key[3] = { 0.0f, 0.0f, 1.0f };
    share *= port_xbox_sky_sun(bsp, key) ? 0.45f : 0.2f;
    port_xbox_object_light_note(2, c0 / scale0, share, bsp);
    const float v[3] = { 2.0f * share * key[0], 2.0f * share * key[1], 2.0f * share * key[2] + 0.3f };
    float *channels[3] = { red, green, blue };
    for (long channel = 0; channel < 3; channel++)
    {
        float *s = channels[channel];
        const float a = 0.866025f * s[0];
        s[3] -= a * v[0];
        s[1] -= a * v[1];
        s[2] += a * v[2];
    }
    return 1.0f / (1.0f + v[2]);
}

// (fast78) powf(value, 1 / 2.2), the converter's light curve, remembered by value: the objects' parts and the level's
// one-light instances ask it three times a draw with the same few values frame after frame, and each answer is a call
// into the C library's pow (1.2% of the render thread). The same powf expression gives every answer it has not seen;
// a value seen before gets the float that call returned for it, bit for bit (pow is a pure function of its value:
// no state, and no errno for these). Each slot keeps its value's bits with the answer's bits in ONE 64-bit word, read
// and written whole (an aligned 8-byte atomic: x87 fild/fistp on the Pentium III), so even a second thread could only
// ever see a whole pair; every slot starts as the answer for +0 (worked out by the same call), published with a
// release store of the flag, so no bit pattern can find a slot that does not hold its own answer.
#define PORT_XBOX_GAMMA_SLOTS 256
static float port_xbox_gamma(float value)
{
    static unsigned long long slots[PORT_XBOX_GAMMA_SLOTS]; // answer bits << 32 | value bits
    static bool filled = false;
    if (!__atomic_load_n(&filled, __ATOMIC_ACQUIRE))
    {
        const float zero = 0.0f;
        const float answer = powf(zero, 1.0f / 2.2f);
        unsigned long answer_bits;
        memcpy(&answer_bits, &answer, sizeof(answer_bits));
        for (long i = 0; i < PORT_XBOX_GAMMA_SLOTS; i++)
            __atomic_store_n(&slots[i], (unsigned long long)answer_bits << 32, __ATOMIC_RELAXED);
        __atomic_store_n(&filled, true, __ATOMIC_RELEASE);
    }
    unsigned long key;
    memcpy(&key, &value, sizeof(key));
    // (the low mantissa bits vary most between nearby values; the exponent's low bits fold in for 0..1)
    const unsigned long slot = (key ^ (key >> 7) ^ (key >> 19)) & (PORT_XBOX_GAMMA_SLOTS - 1);
    unsigned long long entry = __atomic_load_n(&slots[slot], __ATOMIC_RELAXED);
    if ((unsigned long)entry != key)
    {
        const float answer = powf(value, 1.0f / 2.2f);
        unsigned long answer_bits;
        memcpy(&answer_bits, &answer, sizeof(answer_bits));
        entry = (unsigned long long)answer_bits << 32 | key;
        __atomic_store_n(&slots[slot], entry, __ATOMIC_RELAXED);
    }
    const unsigned long answer_bits = (unsigned long)(entry >> 32);
    float answer;
    memcpy(&answer, &answer_bits, sizeof(answer));
    return answer;
}

// (h3_fpshade) sh: the light's nine spherical harmonic coefficients a colour, for the renderer to shade the object's
// surfaces by the way they face (xr_game.c, "shading"); boost: the game's minimum's factor
// The view's exposure over the one its level's light was baked at (render_objects.cpp, port_xbox_adapt_exposure), in stops;
// a cutscene shot's own is in it (render_objects_apply_cinematic_lighting has turned the actors' lamps up by as much).
extern "C" { float port_xbox_exposure_stops; }
static float port_xbox_shot_exposure()
{
    return port_xbox_exposure_stops == 0.0f ? 1.0f : (float)pow(2.0, (double)port_xbox_exposure_stops);
}

// The scale of the lightmap of the BSP that the last object's light was worked out for.
static float port_xbox_object_scale0 = 1.0f;

// The view's dynamic lights (muzzle flashes, explosions, plasma), the game's own list for its shaders: render_objects.cpp's
// hook. One radiance with the light E of the level's lightmap: the shaders add the two up (diffuse_light + simple_light).
extern "C" { const simple_light *port_xbox_lights = 0; long port_xbox_light_count = 0, port_xbox_light_lamps = 0; }

// What they add to an object's light at a place, as the Xbox 360's shader has it (simple_lights.fx: the falling off, the cone,
// the cosine), in the spherical harmonics that the object is shaded by: all nine, or a strong light takes light away from the
// sides that face off it.
// ponytail: worked out at one place, the object's middle, for all of it; by the part's middle if a light beside a ship shows it
static void port_xbox_object_add_lights(float light[3], float sh[3][9], const float place[3])
{
    float added[3][9];
    bool any = false;
    memset(added, 0, sizeof(added));
    for (long i = 0; i < port_xbox_light_count; i++)
    {
        const simple_light *lamp = &port_xbox_lights[i];
        const float toward[3] = { lamp->position.x - place[0], lamp->position.y - place[1], lamp->position.z - place[2] };
        const float squared = toward[0] * toward[0] + toward[1] * toward[1] + toward[2] * toward[2];
        if (!(squared < lamp->radius_squared))
            continue;
        const float away = sqrtf(squared), inverse = away > 0.001f ? 1.0f / away : 0.0f;
        float strength = lamp->radius_scale / (lamp->intensity + squared) + lamp->radius_offset;
        strength = strength > 1.0f ? 1.0f : strength;
        if (lamp->angle_scale != 0.0f)
        {
            const float facing = (toward[0] * lamp->direction.i + toward[1] * lamp->direction.j + toward[2] * lamp->direction.k) * inverse;
            const float inside = facing * lamp->angle_scale + lamp->angle_offset;
            const float cone = powf(inside > 0.0001f ? inside : 0.0001f, lamp->exponent) + lamp->diffuse;
            strength *= cone < 1.0f ? cone : 1.0f;
        }
        const float color[3] = { lamp->color.red * strength, lamp->color.green * strength, lamp->color.blue * strength };
        if (!(color[0] + color[1] + color[2] > 0.01f))
            continue;
        any = true;
        // (times pi: the terms' own reckoning, xr_game.c's E(n), has the cosine lobe over it)
        const real_vector3d way = { toward[0] * inverse, toward[1] * inverse, toward[2] * inverse };
        float terms[16];
        sh_eval_direction(terms, 3, &way);
        for (long channel = 0; channel < 3; channel++)
            for (long i = 0; i < 9; i++)
                added[channel][i] += 3.1415927f * color[channel] * terms[i];
    }
    if (!any)
        return;
    const float most = 1.0f / port_xbox_shot_exposure();
    for (long channel = 0; channel < 3; channel++)
    {
        // (light is E / (2 * 0.282095 scale0), as the display has it: the terms to that E, then the lights')
        const float constant = 2.0f * port_xbox_object_scale0 * powf(light[channel], 2.2f);
        const float whole = sh[channel][0] > 1.0e-6f ? constant / sh[channel][0] : 0.0f;
        sh[channel][0] = constant + added[channel][0];
        for (long i = 1; i < 9; i++)
            sh[channel][i] = sh[channel][i] * whole + added[channel][i];
        const float value = sh[channel][0] / (2.0f * port_xbox_object_scale0);
        light[channel] = port_xbox_gamma(value < most ? value : most);
    }
}

// The way to the light an object throws its shadow from (port/xbox/render/xr_shadows.h): the first band of its harmonics, green the
// most as the eye has it, and never flatter than a shadow of two and a half times its height. Zeros: its light comes from all around.
extern "C" int xr_shadow_marking;
static void port_xbox_object_shadow_light(const float sh[3][9], float out[3])
{
    const float middle = 0.3f * sh[0][0] + 0.59f * sh[1][0] + 0.11f * sh[2][0];
    const float x = -(0.3f * sh[0][3] + 0.59f * sh[1][3] + 0.11f * sh[2][3]);
    const float y = -(0.3f * sh[0][1] + 0.59f * sh[1][1] + 0.11f * sh[2][1]);
    const float z = 0.3f * sh[0][2] + 0.59f * sh[1][2] + 0.11f * sh[2][2];
    const float length = sqrtf(x * x + y * y + z * z);
    // (a single light's first band is 1.73 times its middle)
    if (!(middle > 1.0e-6f) || !(length > 0.3f * middle))
        return;
    const float up = z / length > 0.4f ? z / length : 0.4f;
    const float inverse = 1.0f / sqrtf((x * x + y * y) / (length * length) + up * up);
    out[0] = x / length * inverse;
    out[1] = y / length * inverse;
    out[2] = up * inverse;
}

// how much light a colour of the display is, green the most as the eye has it
static float port_xbox_seen_light(const float color[3])
{
    return 0.3f * powf(color[0], 2.2f) + 0.59f * powf(color[1], 2.2f) + 0.11f * powf(color[2], 2.2f);
}

static bool port_xbox_object_light_compute(float light[3], float sh[3][9], float *boost, bool first_person)
{
    const render_lighting *lighting = (const render_lighting *)port_xbox_object_lighting;
    if (!lighting || !global_scenario || global_scenario->lightmap.index == NONE)
        return false;
    long bsp = 0;
    while (bsp < 16 && !(g_active_structure_bsp_mask & (1ul << bsp)))
        bsp++;
    if (bsp >= 16)
        return false;
    if (port_xbox_drawing_bsp >= 0 && port_xbox_drawing_bsp < 16 && (g_active_structure_bsp_mask & (1ul << port_xbox_drawing_bsp)))
        bsp = port_xbox_drawing_bsp;
    const s_scenario_lightmap_bsp_data *data = scenario_lightmap_find_bsp(global_scenario->lightmap.index, bsp);
    if (!data)
        return false;
    const float scale0 = data->coefficients_map_scale[0].scale;
    if (!(scale0 > 0.0f))
        return false;
    port_xbox_object_scale0 = scale0;
    const s_geometry_sample *sample = &lighting->sample;
    // (night render) the sample's terms, with a direction made up for a third-person object (above)
    float red[9], green[9], blue[9];
    for (long i = 0; i < 9; i++)
    {
        red[i] = sample->red[i];
        green[i] = sample->green[i];
        blue[i] = sample->blue[i];
    }
    const float unit = port_xbox_object_light_direction(bsp, scale0, red, green, blue, first_person);
    float sum = 0.0f;
    for (long i = 0; i < 4; i++)
        sum += (float)fabs(green[i]) * 0.715158f + (float)fabs(red[i]) * 0.212656f +
            (float)fabs(blue[i]) * 0.0721856f;
    if (!(sum < 1.0e6f))
        return false;
    // (an object in the dark, as the epilogue's in the ship: black until a lamp shines on it, not a light that is not known)
    if (!(sum > 0.0001f))
    {
        light[0] = light[1] = light[2] = 0.0f;
        memset(sh, 0, 3 * 9 * sizeof(float));
        *boost = 1.0f;
        return true;
    }
    // (h3_fpshade) the game's minimum (sqrt(value / exposure), against the port's exposure: port_xbox_view_exposure
    // below); HALO3_XBOX_OBJECT_MINIMUM=0 leaves it out. An unbounded one (an exposure of 0) is not kept: it made
    // every object as bright as the renderer allows
    static int minimum = -1;
    if (minimum < 0)
    {
        const char *text = port_xbox_getenv("HALO3_XBOX_OBJECT_MINIMUM");
        minimum = text && text[0] == '0' ? 0 : 1;
    }
    float scale = 1.0f;
    if (minimum && sample->light_scale > 0.0f && sample->light_scale < 1.0e6f && sample->light_scale / sum > scale)
        scale = sample->light_scale / sum;
    const float terms[3] = { red[0], green[0], blue[0] };
    // (the light is at its most at "one" as the shot shows it: xr_game_shot_exposure takes the exposure off when it draws)
    const float most = 1.0f / port_xbox_shot_exposure();
    for (long channel = 0; channel < 3; channel++)
    {
        float value = terms[channel] * scale * unit / scale0;
        value = value > 0.0f ? (value < most ? value : most) : 0.0f;
        light[channel] = port_xbox_gamma(value);
    }
    for (long i = 0; i < 9; i++)
    {
        sh[0][i] = red[i];
        sh[1][i] = green[i];
        sh[2][i] = blue[i];
    }
    *boost = scale;
    return true;
}

// (build 83) The answers for the last few objects' lights, each by its sample's every byte: an object's parts are drawn
// one after another, and each part asked for the same light again (2.2% of the render thread). The answer depends only
// on the sample, first person or not, the BSP and its lightmap data, the sky's sun (port_xbox_sky_sun: by scenario and
// BSP) and settings read once: a part whose key matches gets that call's floats, bit for bit. Not while the light log
// (a test setting) counts every call.
#define PORT_XBOX_OBJECT_LIGHT_MEMO 8
struct s_port_xbox_object_light_memo
{
    const void *scenario, *data;
    long bsp;
    bool first_person, result;
    s_geometry_sample sample;
    float light[3], sh[3][9], boost, shot;
};
static s_port_xbox_object_light_memo port_xbox_object_light_memo[PORT_XBOX_OBJECT_LIGHT_MEMO];
static long port_xbox_object_light_memo_count = 0, port_xbox_object_light_memo_next = 0;

static bool port_xbox_object_light(float light[3], float sh[3][9], float *boost, bool first_person)
{
    const render_lighting *lighting = (const render_lighting *)port_xbox_object_lighting;
    if (!lighting || !global_scenario || global_scenario->lightmap.index == NONE || port_xbox_object_light_logging)
        return port_xbox_object_light_compute(light, sh, boost, first_person);
    long bsp = 0;
    while (bsp < 16 && !(g_active_structure_bsp_mask & (1ul << bsp)))
        bsp++;
    if (bsp >= 16)
        return false;
    if (port_xbox_drawing_bsp >= 0 && port_xbox_drawing_bsp < 16 && (g_active_structure_bsp_mask & (1ul << port_xbox_drawing_bsp)))
        bsp = port_xbox_drawing_bsp;
    const s_scenario_lightmap_bsp_data *data = scenario_lightmap_find_bsp(global_scenario->lightmap.index, bsp);
    if (!data)
        return false;
    for (long m = 0; m < port_xbox_object_light_memo_count; m++)
    {
        const s_port_xbox_object_light_memo *entry = &port_xbox_object_light_memo[m];
        if (entry->data == (const void *)data && entry->scenario == (const void *)global_scenario && entry->bsp == bsp &&
            entry->first_person == first_person && entry->shot == port_xbox_shot_exposure() && memcmp(&entry->sample, &lighting->sample, sizeof(entry->sample)) == 0)
        {
            if (!entry->result)
                return false;
            port_xbox_object_scale0 = data->coefficients_map_scale[0].scale;
            memcpy(light, entry->light, sizeof(entry->light));
            memcpy(sh, entry->sh, sizeof(entry->sh));
            *boost = entry->boost;
            return true;
        }
    }
    s_port_xbox_object_light_memo *entry = &port_xbox_object_light_memo[port_xbox_object_light_memo_next];
    port_xbox_object_light_memo_next = (port_xbox_object_light_memo_next + 1) % PORT_XBOX_OBJECT_LIGHT_MEMO;
    if (port_xbox_object_light_memo_count < PORT_XBOX_OBJECT_LIGHT_MEMO)
        port_xbox_object_light_memo_count++;
    entry->scenario = (const void *)global_scenario;
    entry->data = (const void *)data;
    entry->bsp = bsp;
    entry->first_person = first_person;
    entry->shot = port_xbox_shot_exposure();
    memcpy(&entry->sample, &lighting->sample, sizeof(entry->sample));
    entry->result = port_xbox_object_light_compute(entry->light, entry->sh, &entry->boost, first_person);
    // (the compute may have turned the light log on: it reads the settings at its first call)
    if (port_xbox_object_light_logging)
        entry->data = 0;
    if (!entry->result)
        return false;
    memcpy(light, entry->light, sizeof(entry->light));
    memcpy(sh, entry->sh, sizeof(entry->sh));
    *boost = entry->boost;
    return true;
}

// (h3_fpshade) The exposure the port's views carry (render_objects.cpp, c_player_view::render): the Xbox 360 measured
// one each frame (the camera's effects and the tone curve, dropped here), and the objects' lighting still divides by it
// (render_object_compute_light_scale: an object's minimum light, sqrt(value / exposure)). The port shows the level's
// light as h3x_lightmap.py baked it, c0 / scale[0], times the renderer's light gain in linear light. The Xbox 360's
// shaders make 0.282095 c0 of it and as much again of the linear terms, for a surface lit evenly from its half of the sky
// (h3x_lightdir.py, along), times two to the exposure: that is the exposure the port's picture has, as the game counts it.
extern "C" float xr_game_gain_exposure(void);   // (xr_game.h)
static float port_xbox_view_scale(void)      // (the view's: its first BSP's)
{
    if (!global_scenario || global_scenario->lightmap.index == NONE)
        return 0.0f;
    long bsp = 0;
    while (bsp < 16 && !(g_active_structure_bsp_mask & (1ul << bsp)))
        bsp++;
    if (bsp >= 16)
        return 0.0f;
    const s_scenario_lightmap_bsp_data *data = scenario_lightmap_find_bsp(global_scenario->lightmap.index, bsp);
    const float scale0 = data ? data->coefficients_map_scale[0].scale : 0.0f;
    return scale0 > 0.001f && scale0 < 1000.0f ? scale0 : 0.0f;
}

// What a BSP's light is multiplied by, as the display shows it, for the exposure of the whole view: each BSP's is baked at
// an exposure of its own (up to four stops from its neighbour's), and the Xbox 360 draws all that is seen at one.
extern "C" float port_xbox_area_light(float scale0)
{
    static float ratios[16], lights[16];
    static long next;
    const float view = port_xbox_view_scale();
    const float ratio = view > 0.0f && scale0 > 0.001f && scale0 < 1000.0f ? scale0 / view : 1.0f;
    if (ratio == 1.0f)
        return 1.0f;
    for (long i = 0; i < 16; i++)
        if (ratios[i] == ratio)
            return lights[i];
    next = (next + 1) & 15;
    ratios[next] = ratio;
    return lights[next] = (float)pow((double)ratio, 1.0 / 2.2);
}

extern "C" float port_xbox_view_exposure(void)
{
    const float scale0 = port_xbox_view_scale();
    return scale0 > 0.0f ? xr_game_gain_exposure() * port_xbox_shot_exposure() / (0.56419f * scale0) : 1.0f;
}

// (h3_terrain.py) A terrain material's layers, for the renderer to give each part of the terrain its own material's
// grain (xr_game.c, "a terrain's layers"). The Xbox 360's terrain shader mixed up to four materials (the template's
// options 2 to 5, material_0 to material_3; off: option 2, or 0 for the fourth) by the blend map's red, green, blue
// and alpha, each its base map times its detail map. The material's textures come in the template's order: the blend
// map; then for each material that is on, a run of four (base map, detail map, bump map, detail bump map), or of
// three when all four are on (no detail bumps); then an environment map's, if the material has one (option 1). The
// release build has no string table to read the parameters' names by, so the runs are counted; the count agrees with
// the names in every terrain material of Valhalla and Guardian. The converter's colour map (the "diffuse map green"
// query) took over one layer's base map entry: that base map is not given. The diffuse map (A) is one layer's map:
// that layer's number is given. Worked out at a material's first part in a frame, kept for its other parts.
extern "C" unsigned long xr_frame_count(void);
struct port_xbox_terrain_layers
{
    long tag_index;
    unsigned long frame;     // xr_frame_count() + 1 when worked out
    const void *blend;
    float blend_transform[4];
    long blend_address_mode;
    long mask, grain_layer;
    const void *headers[4][2];
    float transforms[4][2][4];
    long address_modes[4][2], filter_modes[4][2];
};
static port_xbox_terrain_layers port_xbox_terrain_cache[8];

// one texture entry: its texture header (0: none), its scale and offset, address and filter modes
static const void *port_xbox_terrain_texture(const s_render_method_postprocess_definition *postprocess, long entry,
    float *transform, long *address_mode, long *filter_mode)
{
    transform[0] = transform[1] = 1.0f;
    transform[2] = transform[3] = 0.0f;
    *address_mode = *filter_mode = 0;
    if (entry < 0 || entry >= postprocess->textures.count)
        return 0;
    const s_render_method_texture *texture = &((const s_render_method_texture *)postprocess->textures.address)[entry];
    *address_mode = texture->address_mode;
    *filter_mode = texture->filter_mode;
    if (texture->transform != 255 && texture->transform < postprocess->real_constants.count())
    {
        const real_vector4d *value = &((const real_vector4d *)((const s_tag_block &)postprocess->real_constants).address)[texture->transform];
        transform[0] = value->i;
        transform[1] = value->j;
        transform[2] = value->k;
        transform[3] = value->l;
    }
    if (texture->bitmap.index == NONE)
        return 0;
    const bitmap_group *group = (const bitmap_group *)tag_get('bitm', texture->bitmap.index);
    long frame = texture->index;
    if (frame > group->bitmaps.count - 1)
        frame = group->bitmaps.count - 1;
    if (frame < 0)
        return 0;
    c_rasterizer_texture_ref texture_ref;
    texture_ref.clear();
    const bitmap_data *data;
    if (!::bitmap_group_get_xenon_hardware_format(texture->bitmap.index, frame, &texture_ref, &data, (__int64 *)0) ||
        !texture_ref.valid())
        return 0;
    return texture_ref.get_d3d_texture();
}

static void port_xbox_terrain_layers_find(port_xbox_terrain_layers *layers, const c_render_method *tag,
    const s_render_method_postprocess_definition *postprocess)
{
    layers->grain_layer = -1;
    // the "morph" blending (category 0, option 0), and every category there (up to material_3, category 5)
    if (tag->get_selected_option(0) != 0 || tag->get_selected_option(5) < 0 || postprocess->query_constants[0] != 0)
        return;
    bool on[4];
    long count = 0;
    for (long layer = 0; layer < 4; layer++)
    {
        on[layer] = tag->get_selected_option((short)(2 + layer)) != (layer < 3 ? 2 : 0);
        count += on[layer] ? 1 : 0;
    }
    const long textures = postprocess->textures.count;
    const long per = 1 + 4 * count <= textures ? 4 : 3;
    const long extra = textures - 1 - per * count;
    if (!count || extra < 0 || extra > (tag->get_selected_option(1) == 0 ? 0 : 2))
        return;
    long filter_mode;
    layers->blend = port_xbox_terrain_texture(postprocess, 0, layers->blend_transform, &layers->blend_address_mode,
        &filter_mode);
    if (!layers->blend)
        return;
    long run = 0;
    for (long layer = 0; layer < 4; layer++)
    {
        if (!on[layer])
            continue;
        const long base = 1 + run * per;
        run++;
        layers->mask |= 1L << layer;
        if (postprocess->query_constants[1] == base || postprocess->query_constants[1] == base + 1)
            layers->grain_layer = layer;
        for (long kind = 0; kind < 2; kind++)
        {
            if (kind == 0 && postprocess->query_constants[2] == base)
                continue;
            layers->headers[layer][kind] = port_xbox_terrain_texture(postprocess, base + kind, layers->transforms[layer][kind],
                &layers->address_modes[layer][kind], &layers->filter_modes[layer][kind]);
        }
    }
}

static void port_xbox_terrain_layers_fill(xr_game_mesh *draw, const c_render_method *tag,
    const s_render_method_postprocess_definition *postprocess, long tag_index)
{
    const unsigned long frame = xr_frame_count() + 1;
    port_xbox_terrain_layers *layers = &port_xbox_terrain_cache[(((unsigned long)tag_index * 2654435761UL) >> 16) & 7];
    if (layers->tag_index != tag_index || layers->frame != frame)
    {
        memset(layers, 0, sizeof(*layers));
        layers->tag_index = tag_index;
        layers->frame = frame;
        port_xbox_terrain_layers_find(layers, tag, postprocess);
    }
    if (!layers->blend || layers->grain_layer < 0)
        return;
    draw->blend_texture_header = layers->blend;
    memcpy(draw->blend_transform, layers->blend_transform, sizeof(draw->blend_transform));
    draw->blend_address_mode = layers->blend_address_mode;
    draw->terrain_layer_mask = layers->mask;
    draw->terrain_grain_layer = layers->grain_layer;
    memcpy(draw->layer_texture_header, layers->headers, sizeof(draw->layer_texture_header));
    memcpy(draw->layer_transform, layers->transforms, sizeof(draw->layer_transform));
    memcpy(draw->layer_address_mode, layers->address_modes, sizeof(draw->layer_address_mode));
    memcpy(draw->layer_filter_mode, layers->filter_modes, sizeof(draw->layer_filter_mode));
}

// (build 85) A common shader's ('rmsh') look beyond its diffuse map, as its template's options and named parameters
// give it (a material's real constants are in the order of its template's names, a block of string ids at +0x48 of
// the 'rmt2' tag; its textures in the order of the names at +0x6C), worked out once a material and map:
//   - its colour: the Xbox 360's shaders multiply the albedo colour (and a lit material's diffuse coefficient) in
//     linear light, so in the display's terms, which this renderer works in, it is that colour to the power 1 / 2.2
//     (Guardian's metals hold 16/255: drawn as it stands that was a fifth of the colour, nearly black). Not for the
//     converter's baked albedos (their colours are the display's already) or the colour mask templates.
//   - its detail map: the default albedo is the base map times the detail map times 4.59 (2 to the power 2.2) in
//     linear light, twice the detail map in the display's terms (neutral at its middle grey).
//   - its specular (material models 1 cook-torrance and 2 two-lobe phong): what the Xbox 360 added from the
//     lightmap's dominant light, its area light and the level's cube map (the surface's normals and the cube maps
//     are not on the console), as a constant sheen in the display's terms under the same light: the specular
//     coefficient times the contributions (the cube map's times its tint) times the tint (between the normal and
//     the glancing tints, blended toward the albedo colour as the material asks), to the power 1 / 2.2, times
//     HALO3_XBOX_SHEEN hundredths (36); times the base map's alpha where the template takes its specular mask from it,
//     and what the converter says of the rest of that mask (below).
// HALO3_XBOX_MATERIALS: bit 1 the colours, 2 the detail maps, 4 the specular (7, all; 0 none). HALO3_XBOX_MATERIAL_LOG=n:
// the first n materials' looks logged.
// (build 87) two_detail (albedo option 7: High Ground's cliffs and concrete): the base map times both detail maps, each
// 4.59 times over in linear light, twice over in the display's terms: drawn when both detail maps' colours are the
// display's (their bitmaps' curve is not linear: the converter's --linear-colours display takes linear ones there,
// h3x_display.py; a linear detail map drawn as it stands is about half as bright as it should be, twice over here).
extern "C" unsigned long xbox_map_generation(void);
// (build 87) The parameter names the look reads, as the map's own string ids. A Halo 3 map's string ids are places in
// its own string table (the engine's 1882 strings, then the rest: an id is its string's place less 1882 on Guardian,
// High Ground and Valhalla alike), and the names move with each map's strings: detail_map is 0x688 on Guardian, 0x69a
// on High Ground, 0x693 on Valhalla. Build 85 had Guardian's ids written in, so on every other map no diffuse
// coefficient, detail map or specular was found. They are read from the map's string table as it loads
// (port_xbox_render_names_load, from cache_files.cpp after the tags); NONE until then, or where a name is not there.
enum
{
    k_port_xbox_name_albedo_color,
    k_port_xbox_name_detail_map,
    k_port_xbox_name_detail_map2,
    k_port_xbox_name_diffuse_coefficient,
    k_port_xbox_name_specular_coefficient,
    k_port_xbox_name_area_specular,
    k_port_xbox_name_analytical_specular,
    k_port_xbox_name_environment_specular,
    k_port_xbox_name_normal_specular_tint,
    k_port_xbox_name_glancing_specular_tint,
    k_port_xbox_name_albedo_specular_tint_blend,
    k_port_xbox_name_env_tint_color,
    k_port_xbox_name_base_map,
    k_port_xbox_name_fresnel_color,
    k_port_xbox_name_albedo_blend,
    k_port_xbox_name_roughness,
    k_port_xbox_name_normal_specular_power,
    k_port_xbox_name_fresnel_steepness,
    // (the glows')
    k_port_xbox_name_detail_map_overlay,
    k_port_xbox_name_self_illum_map,
    k_port_xbox_name_self_illum_detail_map,
    k_port_xbox_name_self_illum_color,
    k_port_xbox_name_self_illum_intensity,
    k_port_xbox_name_noise_map_a,
    k_port_xbox_name_noise_map_b,
    k_port_xbox_name_alpha_mask_map,
    k_port_xbox_name_color_wide,
    k_port_xbox_name_color_medium,
    k_port_xbox_name_color_sharp,
    k_port_xbox_name_thinness_wide,
    k_port_xbox_name_thinness_medium,
    k_port_xbox_name_thinness_sharp,
    k_port_xbox_name_channel_a,
    k_port_xbox_name_channel_b,
    k_port_xbox_name_channel_c,
    k_port_xbox_name_layer_contrast,
    k_port_xbox_name_layers_of_4,
    k_port_xbox_name_depth_darken,
    k_port_xbox_name_primary_change_color_blend,
    k_port_xbox_name_overlay_map,
    k_port_xbox_name_overlay_detail_map,
    k_port_xbox_name_overlay_multiply_map,
    k_port_xbox_name_overlay_tint,
    k_port_xbox_name_overlay_intensity,
    k_port_xbox_name_edge_fade_edge_tint,
    k_port_xbox_name_edge_fade_center_tint,
    k_port_xbox_name_edge_fade_power,
    // (the water materials', in the order render_water.cpp's hook has them)
    k_port_xbox_name_water,
    k_port_xbox_name_count = k_port_xbox_name_water + 8
};
static const char *const port_xbox_name_strings[k_port_xbox_name_count] =
{
    "albedo_color", "detail_map", "detail_map2", "diffuse_coefficient", "specular_coefficient",
    "area_specular_contribution", "analytical_specular_contribution", "environment_map_specular_contribution",
    "normal_specular_tint", "glancing_specular_tint", "albedo_specular_tint_blend", "env_tint_color", "base_map",
    "fresnel_color", "albedo_blend", "roughness", "normal_specular_power", "fresnel_curve_steepness",
    "detail_map_overlay", "self_illum_map", "self_illum_detail_map", "self_illum_color", "self_illum_intensity",
    "noise_map_a", "noise_map_b", "alpha_mask_map", "color_wide", "color_medium", "color_sharp", "thinness_wide",
    "thinness_medium", "thinness_sharp", "channel_a", "channel_b", "channel_c", "layer_contrast", "layers_of_4",
    "depth_darken", "primary_change_color_blend", "overlay_map", "overlay_detail_map", "overlay_multiply_map",
    "overlay_tint", "overlay_intensity", "edge_fade_edge_tint", "edge_fade_center_tint", "edge_fade_power",
    "time_warp", "wave_slope_array", "water_diffuse", "water_murkiness", "water_color_pure", "watercolor_coefficient",
    "bankalpha_infuence_depth", "fresnel_coefficient"
};
static long port_xbox_name_ids[k_port_xbox_name_count];     // (set as a map loads, below)
extern "C" const long *port_xbox_water_name_ids(void)
{
    return &port_xbox_name_ids[k_port_xbox_name_water];
}
#define PORT_XBOX_ENGINE_STRINGS 1882
#define PORT_XBOX_ENGINE_FIRST_STRINGS 0x4B7
#define PORT_XBOX_NAME_CHUNK 0x4000

// (build 92) The motion tracker's art (ui\chud\bitmaps\motion_tracker): its tag's index, found by name in the map's
// tag name table as it loads (the table's strings are in tag order; the name's entry in the index table is checked);
// NONE where it is not there. Build 92 drew that bitmap's widgets by the texture's green alone; since build 93 every
// chud_simple widget is drawn as Bungie's shader draws it (chud_draw.cpp, xr_core.c XR_COMBINE_CHUD_SIMPLE) and nothing
// reads this any more: it stays only so that the source builds the programs that were tested (its log line too).
extern "C" { long port_xbox_chud_tracker_tag = NONE; }

static void port_xbox_tag_names_load(const s_cache_file_header *header, char *chunk, long chunk_size)
{
    static const char tracker[] = "ui\\chud\\bitmaps\\motion_tracker";
    port_xbox_chud_tracker_tag = NONE;
    if (!header || header->tag_name_count <= 0 || header->tag_name_buffer_size <= 0)
    {
        xr_log("HUD: the map has no tag name table");
        return;
    }
    const long size = header->tag_name_buffer_size;
    const long table = (long)header->tag_name_buffer_offset;
    char current[64];
    long length = 0, index = 0, start = 0, found = NONE, found_offset = 0;
    bool too_long = false;
    for (long at = 0; at < size && found == NONE; at += chunk_size)
    {
        const long wanted = size - at < chunk_size ? size - at : chunk_size;
        // (whole 4 KB pieces, in the debug section, as the string table's reads)
        const long rounded = (wanted + 4095) & ~4095L;
        if (!cache_file_blocking_read(0, table + at, rounded, chunk))
        {
            xr_log("HUD: the tag name table could not be read at %ld", at);
            return;
        }
        for (long offset = 0; offset < wanted; offset++)
        {
            const char c = chunk[offset];
            if (c)
            {
                if (length < (long)sizeof(current) - 1)
                    current[length++] = c;
                else
                    too_long = true;
                continue;
            }
            current[length] = 0;
            if (!too_long && strcmp(current, tracker) == 0)
            {
                found = index;
                found_offset = start;
                break;
            }
            index++;
            start = at + offset + 1;
            length = 0;
            too_long = false;
        }
    }
    if (found == NONE || found >= header->tag_name_count)
    {
        xr_log("HUD: no motion tracker art among the map's %ld tag names", (long)header->tag_name_count);
        return;
    }
    const long entry = (long)header->tag_name_indices_offset + found * 4;
    const long piece = entry & ~4095L;
    if (!cache_file_blocking_read(0, piece, 4096, chunk))
    {
        xr_log("HUD: the tag name index could not be read at %ld", entry);
        return;
    }
    const unsigned long value = *(const unsigned long *)(chunk + (entry - piece));
    const unsigned long swapped = (value >> 24) | ((value >> 8) & 0xFF00UL) | ((value << 8) & 0xFF0000UL) | (value << 24);
    if (value != (unsigned long)found_offset && swapped != (unsigned long)found_offset)
    {
        xr_log("HUD: the motion tracker art's name is not tag %ld's (%lx, the name at %lx)", found, value,
            (unsigned long)found_offset);
        return;
    }
    port_xbox_chud_tracker_tag = found;
    xr_log("HUD: the motion tracker art is tag %ld (drawn by its green)", found);
}

extern "C" void port_xbox_render_names_load(const s_cache_file_header *header)
{
    static char chunk[PORT_XBOX_NAME_CHUNK];
    // (build 92) the motion tracker art's tag
    port_xbox_tag_names_load(header, chunk, PORT_XBOX_NAME_CHUNK);
    for (long name = 0; name < k_port_xbox_name_count; name++)
        port_xbox_name_ids[name] = NONE;
    // (the map's name, for its sky dome: xr_game.c)
    if (header)
    {
        char map_name[33];
        memcpy(map_name, header->name, 32);
        map_name[32] = 0;
        xr_game_set_map(map_name);
    }
    if (!header || header->string_id_count <= 0 || header->string_id_buffer_size <= 0)
    {
        xr_log("material names: the map has no string table");
        return;
    }
    const long size = header->string_id_buffer_size;
    // (the table's offset is an address in the debug section, section 0; cache_file_blocking_read's first argument is
    // the section whose delta it adds, header +0x46C: 2 the tags, 3 the language packs. The game itself never reads
    // this table in a release build)
    const long table = (long)header->string_id_buffer_offset;
    char current[64];
    long length = 0, index = 0;
    bool too_long = false;
    for (long at = 0; at < size; at += PORT_XBOX_NAME_CHUNK)
    {
        const long wanted = size - at < PORT_XBOX_NAME_CHUNK ? size - at : PORT_XBOX_NAME_CHUNK;
        // (reads of whole 4 KB pieces, as the language packs' are; the table starts on one)
        const long rounded = (wanted + 4095) & ~4095L;
        if (!cache_file_blocking_read(0, table + at, rounded, chunk))
        {
            xr_log("material names: the string table could not be read at %ld", at);
            for (long name = 0; name < k_port_xbox_name_count; name++)
                port_xbox_name_ids[name] = NONE;
            return;
        }
        for (long offset = 0; offset < wanted; offset++)
        {
            const char c = chunk[offset];
            if (c)
            {
                if (length < (long)sizeof(current) - 1)
                    current[length++] = c;
                else
                    too_long = true;
                continue;
            }
            current[length] = 0;
            // (the first 1207 of the engine's strings are their places: "overlay_intensity")
            if (!too_long && (index >= PORT_XBOX_ENGINE_STRINGS || index < PORT_XBOX_ENGINE_FIRST_STRINGS))
            {
                for (long name = 0; name < k_port_xbox_name_count; name++)
                {
                    if (port_xbox_name_ids[name] == NONE && strcmp(current, port_xbox_name_strings[name]) == 0)
                        port_xbox_name_ids[name] = index < PORT_XBOX_ENGINE_FIRST_STRINGS ? index : index - PORT_XBOX_ENGINE_STRINGS;
                }
            }
            index++;
            length = 0;
            too_long = false;
        }
    }
    xr_log("material names: %ld strings (the header says %ld); base_map 0x%lx, detail_map 0x%lx, detail_map2 0x%lx, "
        "albedo_color 0x%lx, diffuse_coefficient 0x%lx, specular_coefficient 0x%lx", index, (long)header->string_id_count,
        port_xbox_name_ids[k_port_xbox_name_base_map], port_xbox_name_ids[k_port_xbox_name_detail_map],
        port_xbox_name_ids[k_port_xbox_name_detail_map2], port_xbox_name_ids[k_port_xbox_name_albedo_color],
        port_xbox_name_ids[k_port_xbox_name_diffuse_coefficient], port_xbox_name_ids[k_port_xbox_name_specular_coefficient]);
    if (index != header->string_id_count)
    {
        xr_log("material names: the count does not match: none used");
        for (long name = 0; name < k_port_xbox_name_count; name++)
            port_xbox_name_ids[name] = NONE;
    }
}

struct s_port_xbox_material_look
{
    long tag_index;             // the material; an empty slot holds 0 with generation 0
    unsigned long generation;   // the map it was worked out on (xbox_map_generation, from 1)
    long template_index;
    bool gamma;                 // the albedo colour taken to the display's terms
    float diffuse;              // the diffuse coefficient in the display's terms (1: none)
    long detail;                // the detail map's entry in the material's textures (NONE: none)
    long detail2;               // (build 87) two_detail's second detail map's entry (NONE: none)
    float sheen[3];
    long sheen_mask;
    float mirror[3][3], slant, highlight[3], highlight_power;   // an object's specular (xr_game.h)
};

// What light (linear, times the light on the surface) adds to a surface of the given albedo: the frame holds the
// display's terms, where two lights' sum is less than the sum of the two (and the Wraith's hull, whose albedo is black,
// is nothing but the light added to it).
static float port_xbox_added_light(float value, float albedo)
{
    return value > 0.0f ? port_xbox_gamma(albedo + value) - port_xbox_gamma(albedo) : 0.0f;
}

// (build 87) a material texture's bitmap's curve (bitmap_data: 1 xRGB, 3 linear, 0 unknown); -1 without a bitmap
static long port_xbox_texture_curve(const s_render_method_postprocess_definition *postprocess, long texture_index)
{
    if (texture_index < 0 || texture_index >= postprocess->textures.count)
        return -1;
    const s_render_method_texture *texture = &((const s_render_method_texture *)postprocess->textures.address)[texture_index];
    if (texture->bitmap.index == NONE)
        return -1;
    const bitmap_group *group = (const bitmap_group *)tag_get('bitm', texture->bitmap.index);
    if (!group || group->bitmaps.count <= 0)
        return -1;
    long image = texture->index;
    if (image >= group->bitmaps.count)
        image = group->bitmaps.count - 1;
    return ((const bitmap_data *)group->bitmaps.address)[image].curve;
}
#define PORT_XBOX_MATERIAL_LOOKS 512
static s_port_xbox_material_look port_xbox_material_looks[PORT_XBOX_MATERIAL_LOOKS];

static long port_xbox_template_name(const char *shader_template, long offset, long name)
{
    if (name == NONE)
        return NONE;
    const s_tag_block *names = (const s_tag_block *)(shader_template + offset);
    for (long index = 0; index < names->count; index++)
    {
        if (((const long *)names->address)[index] == name)
            return index;
    }
    return NONE;
}

// ---------- a surface that is nothing but its glow (render/xr_glow.h): a hologram ('rmhg', whose material model takes
// no light at all, so that its albedo shows only where the self-illumination asks for it), or a common shader that only
// adds light. What each option reads is the engine's (its self-illumination, overlay and edge fade shaders), found by
// the parameters' names.

// a material's constants as the pass at this entry point animates them, and its textures, both by name
struct s_port_xbox_glow_source
{
    const s_render_method_postprocess_definition *postprocess;
    const char *shader_template;
    long tag_index;
    int mode;
    long count;
    bool late;      // a map it asked for is not in memory yet
    real_vector4d constants[64];

    const real_vector4d *constant(long name) const
    {
        const long at = port_xbox_template_name(shader_template, 0x48, port_xbox_name_ids[name]);
        return at != NONE && at < count ? &constants[at] : 0;
    }
    float scalar(long name, float otherwise) const
    {
        const real_vector4d *value = constant(name);
        return value ? value->i : otherwise;
    }
    // a colour constant (white without one) times a factor, in the display's terms
    void color(float out[3], long name, float factor) const
    {
        const real_vector4d *value = constant(name);
        for (long channel = 0; channel < 3; channel++)
        {
            const float light = (value ? value->n[channel] : 1.0f) * factor;
            out[channel] = light > 0.0f ? port_xbox_gamma(light) : 0.0f;
        }
    }
    // the glow's next map; false: the material has none of that name, or it is not in memory yet (late)
    bool map(xr_glow *glow, long name, bool detail = false)
    {
        const long entry = port_xbox_template_name(shader_template, 0x6C, port_xbox_name_ids[name]);
        const long k = glow->map_count;
        if (entry == NONE || entry >= postprocess->textures.count || k >= XR_GLOW_MAPS)
            return false;
        real_vector4d transform;
        const s_render_method_texture *texture = 0;
        glow->header[k] = port_xbox_material_texture(postprocess, tag_index, mode, entry, &transform, &texture);
        if (!texture)
            return false;
        if (!glow->header[k])
        {
            late = true;
            return false;
        }
        if (texture->transform < count)
            transform = constants[texture->transform];
        for (long i = 0; i < 4; i++)
            glow->transform[k][i] = transform.n[i];
        glow->address_mode[k] = texture->address_mode;
        glow->filter_mode[k] = texture->filter_mode;
        if (port_xbox_texture_curve(postprocess, entry) == 3)
            glow->linear |= 1 << k;
        if (detail)
            glow->doubled |= 1 << k;
        glow->map_count++;
        return true;
    }
};

// The part's glows into draw; false: its material is not one that is only a glow.
static bool port_xbox_glows(xr_game_mesh *draw, const c_render_method *tag,
    const s_render_method_postprocess_definition *postprocess, long tag_index, int mode, bool hologram)
{
    static xr_glow glows[2];        // (drawn before the next part is read)
    static s_port_xbox_glow_source from;
    static int enabled = -1;
    static long log_left = 0, floor_thousandths = 500;
    if (enabled < 0)
    {
        const char *text = port_xbox_getenv("HALO3_XBOX_GLOWS");
        enabled = text && text[0] == '0' ? 0 : 1;
        text = port_xbox_getenv("HALO3_XBOX_GLOW_LOG");
        log_left = text ? atol(text) : 0;
        text = port_xbox_getenv("HALO3_XBOX_SHIELD_GLOW");
        if (text && text[0] >= '0' && text[0] <= '9')
            floor_thousandths = atol(text);
    }
    const long blend = postprocess->alpha_blend_mode;
    const long albedo = tag->get_selected_option(0);
    const long illumination = tag->get_selected_option(hologram ? 1 : 6);
    const long overlay = hologram ? tag->get_selected_option(5) : 0;
    // (6, a meter; a common shader's 8, an alpha mask: port_xbox_shader_options)
    if (!enabled || illumination < 1 || illumination == 6 || (hologram ? illumination > 9 : illumination > 7 || blend != 1) ||
        postprocess->template_reference.index == NONE)
        return false;
    from.shader_template = (const char *)tag_get('rmt2', postprocess->template_reference.index);
    if (!from.shader_template)
        return false;
    from.postprocess = postprocess;
    from.tag_index = tag_index;
    from.mode = mode;
    from.late = false;
    from.count = postprocess->real_constants.count();
    if (from.count > 64)
        from.count = 64;
    memcpy(from.constants, ((const s_tag_block &)postprocess->real_constants).address, from.count * sizeof(real_vector4d));
    if (mode >= 0 && mode < postprocess->entry_points.count)
    {
        port_xbox_destination_info destinations[64];
        short destination_count = 0;
        const s_rm_postprocess_pass *pass = &postprocess->passes[((const unsigned short *)postprocess->entry_points.address)[mode] & 0x3ff];
        update_constants(tag_index, from.constants, destinations, &destination_count, pass->pixel_constants,
            postprocess->routing_info, postprocess->animations);
    }

    xr_glow *glow = &glows[0];
    memset(glows, 0, sizeof(glows));
    glow->blend_mode = blend;
    glow->alpha = 1.0f;
    for (long channel = 0; channel < 3; channel++)
        glow->edge[channel] = glow->center[channel] = 1.0f;
    if (hologram && tag->get_selected_option(6) == 1)
    {
        from.color(glow->edge, k_port_xbox_name_edge_fade_edge_tint, 1.0f);
        from.color(glow->center, k_port_xbox_name_edge_fade_center_tint, 1.0f);
        glow->edge_power = from.scalar(k_port_xbox_name_edge_fade_power, 0.0f) / 2.2f;
    }
    glows[1] = glows[0];

    const float intensity = from.scalar(k_port_xbox_name_self_illum_intensity, 1.0f);
    bool found;
    switch (illumination)
    {
    case 2:
        {
            static const long names[3] = { k_port_xbox_name_channel_a, k_port_xbox_name_channel_b, k_port_xbox_name_channel_c };
            glow->kind = XR_GLOW_CHANNELS;
            found = from.map(glow, k_port_xbox_name_self_illum_map);
            for (long k = 0; k < 3; k++)
            {
                const real_vector4d *color = from.constant(names[k]);
                from.color(glow->colors[k], names[k], (color ? color->l : 1.0f) * intensity);
            }
        }
        break;
    case 3:
        {
            static const long names[3][2] = { { k_port_xbox_name_color_wide, k_port_xbox_name_thinness_wide },
                { k_port_xbox_name_color_medium, k_port_xbox_name_thinness_medium },
                { k_port_xbox_name_color_sharp, k_port_xbox_name_thinness_sharp } };
            glow->kind = XR_GLOW_PLASMA;
            found = from.map(glow, k_port_xbox_name_noise_map_a) && from.map(glow, k_port_xbox_name_noise_map_b) &&
                from.map(glow, k_port_xbox_name_alpha_mask_map);
            for (long k = 0; k < 3; k++)
            {
                const real_vector4d *color = from.constant(names[k][0]);
                from.color(glow->colors[k], names[k][0], (color ? color->l : 1.0f) * intensity);
                glow->power[k] = from.scalar(names[k][1], 1.0f);
            }
            // (the wide one is what its power has over the medium one's)
            if (glow->power[0] >= glow->power[1])
                glow->colors[0][0] = glow->colors[0][1] = glow->colors[0][2] = 0.0f;
        }
        break;
    case 4:
        found = from.map(glow, k_port_xbox_name_base_map);
        from.color(glow->colors[0], k_port_xbox_name_self_illum_color, intensity);
        if (albedo == 6)
        {
            found = found && from.map(glow, k_port_xbox_name_detail_map, true) && from.map(glow, k_port_xbox_name_detail_map2, true) &&
                from.map(glow, k_port_xbox_name_detail_map_overlay);
            glow->kind = XR_GLOW_DETAIL_BLEND;
        }
        else
        {
            float own[3];
            from.map(glow, k_port_xbox_name_detail_map, true);
            if (albedo == 7)
                from.map(glow, k_port_xbox_name_detail_map2, true);
            from.color(own, k_port_xbox_name_albedo_color, 1.0f);
            for (long channel = 0; channel < 3; channel++)
                glow->colors[0][channel] *= own[channel];
        }
        break;
    case 7:
        {
            const float mix = from.scalar(k_port_xbox_name_primary_change_color_blend, 0.0f);
            glow->kind = XR_GLOW_TIMES_DIFFUSE;
            found = from.map(glow, k_port_xbox_name_self_illum_map);
            if (from.map(glow, k_port_xbox_name_base_map))
                from.map(glow, k_port_xbox_name_detail_map, true);
            from.color(glow->colors[0], k_port_xbox_name_self_illum_color, intensity);
            from.color(glow->colors[1], k_port_xbox_name_albedo_color, 1.0f);
            if (mix > 0.0f)
            {
                real_vector4d color;
                const real_vector4d *own = from.constant(k_port_xbox_name_self_illum_color);
                render_method_submit_get_extern_constant(_render_method_extern_object_change_color_primary, &color);
                for (long channel = 0; channel < 3; channel++)
                {
                    const float light = ((own ? own->n[channel] : 1.0f) * (1.0f - mix) + color.n[channel] * mix) * intensity;
                    glow->colors[0][channel] = light > 0.0f ? port_xbox_gamma(light) : 0.0f;
                }
            }
        }
        break;
    case 8:
        {
            // the map's layers, each darker than the last, on one another: their mean to the contrast's power.
            // ponytail: the layers lie at depths under the surface and part where it is seen at a slant; that takes
            // the surface's tangents, which the console's vertices do not have
            const float contrast = from.scalar(k_port_xbox_name_layer_contrast, 1.0f);
            const float darken = from.scalar(k_port_xbox_name_depth_darken, 1.0f);
            const float layers = 4.0f * from.scalar(k_port_xbox_name_layers_of_4, 1.0f);
            const float mean = darken > 0.999f && darken < 1.001f || layers < 1.0f || darken <= 0.0f ? 1.0f :
                (1.0f - powf(darken, layers)) / (layers * (1.0f - darken));
            glow->kind = XR_GLOW_POWER;
            glow->power[0] = contrast < 0.1f ? 0.1f : contrast > 8.0f ? 8.0f : contrast;
            found = from.map(glow, k_port_xbox_name_self_illum_map);
            from.color(glow->colors[0], k_port_xbox_name_self_illum_color, intensity * powf(mean, glow->power[0]));
        }
        break;
    default:
        // simple, scope blur (its middle), illum detail
        found = from.map(glow, k_port_xbox_name_self_illum_map);
        from.color(glow->colors[0], k_port_xbox_name_self_illum_color, intensity);
        if (illumination == 5)
            from.map(glow, k_port_xbox_name_self_illum_detail_map, true);
        // The bubble shield's dome: a rim whose intensity comes from an object function that is at rest here. The Xbox
        // 360 showed the dome mostly by its distortion, which this renderer does not draw; so half of its colour
        // (HALO3_XBOX_SHIELD_GLOW, thousandths) all over
        if (illumination == 1 && glow->edge_power < 0.0f && intensity <= 0.001f)
        {
            const real_vector4d *own = from.constant(k_port_xbox_name_self_illum_color);
            for (long channel = 0; channel < 3; channel++)
            {
                glow->colors[0][channel] = own ? own->n[channel] * (float)floor_thousandths / 1000.0f : 0.0f;
                glow->edge[channel] = glow->center[channel] = 1.0f;
            }
            glow->edge_power = 0.0f;
        }
        break;
    }
    // (a map the material does not name, a scope's picture: as any other surface)
    if (!found && !from.late)
        return false;

    // ---------- the overlay: one that multiplies is a map more, one that adds a glow of its own
    const float overlay_intensity = from.scalar(k_port_xbox_name_overlay_intensity, 1.0f);
    if (overlay == 3 || overlay == 4)
    {
        const long name = overlay == 3 ? k_port_xbox_name_overlay_map : k_port_xbox_name_overlay_multiply_map;
        if (glow->map_count < XR_GLOW_MAPS)
            from.map(glow, name);
        else
            glow->mean_header = port_xbox_material_texture(postprocess, tag_index, mode,
                port_xbox_template_name(from.shader_template, 0x6C, port_xbox_name_ids[name]), 0, 0);
        if (overlay == 3)
        {
            float tint[3];
            from.color(tint, k_port_xbox_name_overlay_tint, overlay_intensity);
            for (long k = 0; k < (glow->kind == XR_GLOW_PLASMA || glow->kind == XR_GLOW_CHANNELS ? 3 : 1); k++)
                for (long channel = 0; channel < 3; channel++)
                    glow->colors[k][channel] *= tint[channel];
        }
    }
    // an alpha-blended one's alpha is its albedo's (High Charity's and the base's wisps: two detail maps by the base
    // map's alpha, here the first, times their overlay's)
    if (blend == 3)
    {
        glow->alpha_from = glow->map_count;
        if (!from.map(glow, albedo == 6 ? k_port_xbox_name_detail_map : k_port_xbox_name_base_map))
            glow->alpha_from = 0;
        else
            from.map(glow, albedo == 6 ? k_port_xbox_name_detail_map_overlay : k_port_xbox_name_detail_map);
        const real_vector4d *own = from.constant(k_port_xbox_name_albedo_color);
        if (own)
            glow->alpha = own->l;
    }
    draw->glow = glows;
    draw->glow_count = from.late ? 0 : 1;
    if ((overlay == 1 || overlay == 2 || overlay == 4) && blend != 3)
    {
        xr_glow *over = &glows[1];
        const bool was_late = from.late;
        from.late = false;
        over->blend_mode = 1;
        from.color(over->colors[0], k_port_xbox_name_overlay_tint, overlay_intensity);
        if (from.map(over, k_port_xbox_name_overlay_map))
        {
            if (overlay != 1)
                from.map(over, k_port_xbox_name_overlay_detail_map, true);
            if (!from.late)
            {
                if (was_late)
                    glows[0] = glows[1];
                draw->glow_count++;
            }
        }
    }
    if (!draw->glow_count)
        draw->glow = 0;
    draw->glow_late = draw->glow_count == 0;
    if (log_left > 0)
    {
        static long logged[64];
        static long logged_count = 0;
        long known = 0;
        for (long index = 0; index < logged_count; index++)
            known |= logged[index] == tag_index;
        if (!known && logged_count < 64)
        {
            logged[logged_count++] = tag_index;
            log_left--;
            for (long index = 0; index < draw->glow_count; index++)
                xr_log("glow: material %08lx (%s, illumination %ld, overlay %ld): kind %ld of %ld maps (linear %lx, doubled %lx), "
                    "colour %ld %ld %ld, power %ld, edge %ld to %ld by %ld (hundredths), blend %ld", (unsigned long)tag_index,
                    hologram ? "rmhg" : "rmsh", illumination, overlay, glows[index].kind, glows[index].map_count,
                    glows[index].linear, glows[index].doubled, (long)(glows[index].colors[0][0] * 100.0f),
                    (long)(glows[index].colors[0][1] * 100.0f), (long)(glows[index].colors[0][2] * 100.0f),
                    (long)(glows[index].power[0] * 100.0f), (long)(glows[index].edge[1] * 100.0f),
                    (long)(glows[index].center[1] * 100.0f), (long)(glows[index].edge_power * 100.0f), glows[index].blend_mode);
        }
    }
    return true;
}

static const s_port_xbox_material_look *port_xbox_material_look(const c_render_method *tag,
    const s_render_method_postprocess_definition *postprocess, long tag_index)
{
    static long settings = -1;
    static float sheen_scale = 0.36f, object_scale = 1.0f;
    static long log_left = 0;
    if (settings < 0)
    {
        const char *text = port_xbox_getenv("HALO3_XBOX_MATERIALS");
        settings = text && text[0] >= '0' && text[0] <= '9' ? atol(text) & 7 : 7;
        text = port_xbox_getenv("HALO3_XBOX_SHEEN");
        if (text && text[0] >= '0' && text[0] <= '9')
            sheen_scale = (float)atol(text) / 100.0f;
        // (the specular of the shaded objects, in hundredths of what the material's constants give)
        text = port_xbox_getenv("HALO3_XBOX_OBJECT_SPECULAR");
        if (text && text[0] >= '0' && text[0] <= '9')
            object_scale = (float)atol(text) / 100.0f;
        text = port_xbox_getenv("HALO3_XBOX_MATERIAL_LOG");
        log_left = text ? atol(text) : 0;
        xr_log("materials: colours %s, detail maps %s, specular %s (sheen %ld hundredths)", settings & 1 ? "on" : "off",
            settings & 2 ? "on" : "off", settings & 4 ? "on" : "off", (long)(sheen_scale * 100.0f + 0.5f));
    }
    if (!settings)
        return 0;
    const unsigned long generation = xbox_map_generation() + 1;
    s_port_xbox_material_look *look = &port_xbox_material_looks[(unsigned long)tag_index % PORT_XBOX_MATERIAL_LOOKS];
    if (look->generation == generation && look->tag_index == tag_index &&
        look->template_index == postprocess->template_reference.index)
        return look;
    memset(look, 0, sizeof(*look));
    look->tag_index = tag_index;
    look->generation = generation;
    look->template_index = postprocess->template_reference.index;
    look->diffuse = 1.0f;
    look->detail = NONE;
    look->detail2 = NONE;
    if (postprocess->template_reference.index == NONE)
        return look;
    const char *shader_template = (const char *)tag_get('rmt2', postprocess->template_reference.index);
    if (!shader_template)
        return look;
    const real_vector4d *constants = (const real_vector4d *)((const s_tag_block &)postprocess->real_constants).address;
    const long count = postprocess->real_constants.count();
    const long albedo = tag->get_selected_option(0);
    const long specular_mask = tag->get_selected_option(3);
    const long model = tag->get_selected_option(4);
    struct { long name; const real_vector4d *value; } found[] =
    {
        { k_port_xbox_name_albedo_color, 0 }, { k_port_xbox_name_diffuse_coefficient, 0 },
        { k_port_xbox_name_specular_coefficient, 0 }, { k_port_xbox_name_area_specular, 0 },
        { k_port_xbox_name_analytical_specular, 0 }, { k_port_xbox_name_environment_specular, 0 },
        { k_port_xbox_name_normal_specular_tint, 0 }, { k_port_xbox_name_glancing_specular_tint, 0 },
        { k_port_xbox_name_albedo_specular_tint_blend, 0 }, { k_port_xbox_name_env_tint_color, 0 },
        { k_port_xbox_name_fresnel_color, 0 }, { k_port_xbox_name_albedo_blend, 0 },
        { k_port_xbox_name_roughness, 0 }, { k_port_xbox_name_normal_specular_power, 0 },
        { k_port_xbox_name_fresnel_steepness, 0 },
    };
    for (long index = 0; index < (long)(sizeof(found) / sizeof(found[0])); index++)
    {
        const long at = port_xbox_template_name(shader_template, 0x48, port_xbox_name_ids[found[index].name]);
        found[index].value = at != NONE && at < count ? &constants[at] : 0;
    }
    const real_vector4d *albedo_color = found[0].value, *diffuse = found[1].value, *specular = found[2].value;
    const real_vector4d *area = found[3].value, *analytical = found[4].value, *environment = found[5].value;
    const real_vector4d *normal_tint = found[6].value, *glancing_tint = found[7].value, *blend = found[8].value;
    const real_vector4d *env_tint = found[9].value;
    const bool lit_model = model == 1 || model == 2;
    // (albedo options 0 default, 1 detail blend, 2 constant colour: their colour is the template's albedo_color)
    if ((settings & 1) && (albedo == 0 || albedo == 1 || albedo == 2))
        look->gamma = true;
    // (every material model multiplies the light by it: glass, whose coefficient may be nothing, is its reflection alone.
    // Not organism, 6: its skin and eyes make up for it with the light from under the surface, which is not drawn here)
    if ((settings & 1) && model != 6 && diffuse)
        look->diffuse = port_xbox_gamma(diffuse->i < 0.0f ? 0.0f : diffuse->i > 1.0f ? 1.0f : diffuse->i);
    if ((settings & 2) && (albedo == 0 || albedo == 7))
    {
        const long entry = port_xbox_template_name(shader_template, 0x6C, port_xbox_name_ids[k_port_xbox_name_detail_map]);
        if (entry != NONE && entry < postprocess->textures.count)
            look->detail = entry;
        // (build 87) two_detail: both detail maps, if both are in the display's terms; else the base map alone, as before
        if (albedo == 7)
        {
            const long entry2 = port_xbox_template_name(shader_template, 0x6C, port_xbox_name_ids[k_port_xbox_name_detail_map2]);
            if (look->detail != NONE && entry2 != NONE && entry2 < postprocess->textures.count &&
                port_xbox_texture_curve(postprocess, look->detail) != 3 && port_xbox_texture_curve(postprocess, entry2) != 3)
                look->detail2 = entry2;
            else
                look->detail = NONE;
        }
    }
    if ((settings & 4) && lit_model && specular)
    {
        const float coefficient = specular->i < 0.0f ? 0.0f : specular->i;
        const float direct = (area ? area->i : 0.0f) + (analytical ? analytical->i : 0.0f);
        const float mirror = environment ? environment->i : 0.0f;
        // (tools/h3x_albedo.py, shine) the mean of what the console has not of the material's specular mask: the detail
        // maps' alpha, the base map's where its texture lost it, a mask texture. A byte, four times, in 32 bits of the
        // block that the game does not name; 0: nothing to add
        const unsigned long mask = *(const unsigned long *)((const char *)postprocess + 0x70) & 0xFF;
        const float masked = mask ? (float)mask / 255.0f : 1.0f;
        const float mix = blend ? (blend->i < 0.0f ? 0.0f : blend->i > 1.0f ? 1.0f : blend->i) : 0.0f;
        for (long channel = 0; channel < 3; channel++)
        {
            const float normal = normal_tint ? normal_tint->n[channel] : 1.0f;
            const float glancing = glancing_tint ? glancing_tint->n[channel] : normal;
            const float own = albedo_color ? albedo_color->n[channel] : 1.0f;
            const float tint = (0.5f * (normal + glancing)) * (1.0f - mix) + own * mix;
            const float reflected = env_tint ? env_tint->n[channel] : 1.0f;
            float value = coefficient * tint * (direct + mirror * reflected);
            value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
            look->sheen[channel] = masked * sheen_scale * port_xbox_gamma(value);
        }
        look->sheen_mask = specular_mask == 1 ? 1 : 0;
        // An object's: cook_torrance's (model 1) colour is its fresnel_color, so much of it the albedo's (the map's own is
        // not known here: a dark metal's, 0.2), its highlight as wide as its roughness; two_lobe_phong's (2) goes from the
        // colour it has where the surface faces the eye to the one along it, by its fresnel_curve_steepness (0.1 on the
        // Banshee: teal only face on, purple everywhere else). The highlight, and what has one colour for all, take them
        // as at a slant of 0.4. The highlight is (power + 1) / 2 of the light, what the lobe holds.
        const real_vector4d *fresnel = found[10].value, *albedo_blend = found[11].value;
        const float rough = found[12].value ? found[12].value->i : 0.3f;
        float power = model == 1 ? 0.5f / (rough * rough + 0.005f) : found[13].value ? found[13].value->i : 10.0f;
        power = power < 1.0f ? 1.0f : power > 60.0f ? 60.0f : power;
        const float share = model == 1 ? (albedo_blend ? albedo_blend->i : 0.0f) : mix;
        look->highlight_power = power;
        look->slant = model == 2 && found[14].value && found[14].value->i > 0.01f ? found[14].value->i : 0.01f;
        const float between = model == 2 && glancing_tint ? powf(0.4f, look->slant) : 0.0f;
        for (long channel = 0; channel < 3; channel++)
        {
            const float color = albedo_color && albedo_color->n[channel] < 1.0f ? albedo_color->n[channel] : 1.0f;
            const float own = 0.2f * color, albedo = 0.1332f * (color > 0.0f ? color : 0.0f);   // (0.4 on the display)
            const float base = model == 1 ? (fresnel ? fresnel->n[channel] : 0.5f) : normal_tint ? normal_tint->n[channel] : 1.0f;
            const float along = model == 2 && glancing_tint ? glancing_tint->n[channel] : base;
            const float seen[3] = { base, along, base + (along - base) * between };
            float tint = 0.0f;
            for (long view = 0; view < 3; view++)
            {
                tint = masked * coefficient * (seen[view] + (own - seen[view]) * share);
                look->mirror[view][channel] = object_scale * port_xbox_added_light(tint * ((area ? area->i : 0.0f) +
                    (tag->get_selected_option(5) ? mirror * (env_tint ? env_tint->n[channel] : 1.0f) : 0.0f)), albedo);
            }
            look->highlight[channel] = object_scale * port_xbox_added_light(tint * (analytical ? analytical->i : 0.0f) *
                (power + 1.0f) * 0.5f, albedo);
        }
    }
    if (log_left > 0)
    {
        log_left--;
        xr_log("material %08lx: albedo option %ld, specular mask %ld, model %ld: colour %s, diffuse %ld/1000, "
            "detail maps %ld %ld, sheen %ld %ld %ld/1000%s", tag_index, albedo, specular_mask, model,
            look->gamma ? "to the display's terms" : "as it is", (long)(look->diffuse * 1000.0f), look->detail, look->detail2,
            (long)(look->sheen[0] * 1000.0f), (long)(look->sheen[1] * 1000.0f), (long)(look->sheen[2] * 1000.0f),
            look->sheen_mask ? " times the base map's alpha" : "");
        xr_log("material %08lx: on an object: mirrors %ld %ld %ld/1000, highlight %ld %ld %ld/1000, power %ld/10", tag_index,
            (long)(look->mirror[2][0] * 1000.0f), (long)(look->mirror[2][1] * 1000.0f), (long)(look->mirror[2][2] * 1000.0f),
            (long)(look->highlight[0] * 1000.0f), (long)(look->highlight[1] * 1000.0f), (long)(look->highlight[2] * 1000.0f),
            (long)(look->highlight_power * 10.0f));
    }
    return look;
}

// Detail levels (port/xbox/tools/h3x_lod.py): behind a model's indices the converter left shorter lists of triangles, each
// with the distance its surface may lie from the mesh's. The coarsest is drawn whose distance is under
// HALO3_XBOX_MESH_DETAIL pixels (1.5; 0: always the whole mesh) at the nearest the model's bounds come to the camera.
static void port_xbox_choose_detail(const s_mesh *mesh, const s_part *part, const unsigned short *numbers, long count, xr_game_mesh *draw)
{
    static float pixels = -1.0f;
    if (pixels < 0.0f)
    {
        const char *text = port_xbox_getenv("HALO3_XBOX_MESH_DETAIL");
        pixels = text ? (float)atof(text) : 1.5f;
    }
    c_player_view *view = c_player_view::get_current();
    if (pixels <= 0.0f || mesh->vertex_type == _vertex_type_world || !port_xbox_nodes || !view || count < 4 ||
        numbers[count - 2] != 0x4C4F || numbers[count - 1] != 0x4453)
        return;
    const long levels = numbers[count - 4], parts = numbers[count - 3], row = 2 + 4 * parts, index = part - (const s_part *)mesh->parts.address;
    const unsigned short *level = numbers + count - 4 - levels * row;
    if (parts != mesh->parts.count || index < 0 || index >= parts || level < numbers)
        return;

    // how many pixels a unit of the model is, where its bounds are nearest
    const float *size = draw->compression, *corner = draw->compression + 4, *node = port_xbox_nodes;
    const real_matrix4x3 &camera = view->render_projection_state.world_to_view;
    real_point3d middle;
    float at[3];
    for (long k = 0; k < 3; k++)
        at[k] = node[4 * k] * (corner[0] + size[0] * 0.5f) + node[4 * k + 1] * (corner[1] + size[1] * 0.5f) +
            node[4 * k + 2] * (corner[2] + size[2] * 0.5f) + node[4 * k + 3];
    middle.x = at[0], middle.y = at[1], middle.z = at[2];
    const float scale = sqrtf(node[0] * node[0] + node[4] * node[4] + node[8] * node[8]);
    const float radius = sqrtf(size[0] * size[0] + size[1] * size[1] + size[2] * size[2]) * 0.5f * scale;
    float depth = camera.rotation.forward.k * middle.x + camera.rotation.left.k * middle.y + camera.rotation.up.k * middle.z + camera.position.z;
    depth = fabsf(depth) - radius;
    if (depth <= 0.0f)
        return;
    const float allowed = pixels * depth / (view->render_projection_state.world_to_screen_size.j * scale);
    const unsigned short *chosen = 0;
    for (long k = 0; k < levels; k++, level += row)
    {
        const union { unsigned long bits; float value; } error = { (unsigned long)level[0] << 16 | level[1] };
        if (error.value > allowed)
            break;
        chosen = level + 2 + 4 * index;
    }
    if (!chosen)
        return;
    const unsigned long start = (unsigned long)chosen[0] << 16 | chosen[1], length = (unsigned long)chosen[2] << 16 | chosen[3];
    if (start > (unsigned long)count || length > (unsigned long)count - start)
        return;
    draw->indices = numbers + start;
    draw->index_count = length;
    draw->primitive_type = c_rasterizer_index_buffer::_primitive_type_triangle_list;
}

// What is drawn of a part: its indices, or the runs of them its selected subparts make, in the window and with the state the
// game set
static void port_xbox_draw_runs(const s_mesh *mesh, const s_part *part, const unsigned long *selection,
    const unsigned short *indices, long index_count, xr_game_mesh *draw)
{
    D3DDevice *device = c_rasterizer::get_device();
    // the pass's state, as the game set it on the shadow device (the pass's code sets these, not the material's)
    draw->cull_mode = D3DDevice_GetRenderState_CullMode(device);
    draw->depth_test = D3DDevice_GetRenderState_ZEnable(device);
    draw->depth_write = D3DDevice_GetRenderState_ZWriteEnable(device);

    // the window the view and projection map onto: the player view's, as the game's viewport was, at its place on the
    // screen (window_offset: a split screen's views each start at their own surface's corner; xr_game.h)
    {
        rectangle2d window;
        long offset_x = 0, offset_y = 0;
        if (c_player_view::get_current())
        {
            const render_camera *camera = c_player_view::get_current()->get_rasterizer_camera();
            window = camera->window_pixel_bounds;
            offset_x = camera->window_offset.x;
            offset_y = camera->window_offset.y;
        }
        else
        {
            window.x0 = window.y0 = 0;
            window.x1 = (short)c_rasterizer::render_globals.width;
            window.y1 = (short)c_rasterizer::render_globals.height;
        }
        xr_game_set_window(window.x0 + offset_x, window.y0 + offset_y, window.x1 + offset_x, window.y1 + offset_y,
            c_rasterizer::render_globals.width, c_rasterizer::render_globals.height);
    }

    // the part's indices, or the runs of them its selected subparts make (as below)
    if (!selection)
    {
        draw->indices = indices + part->index_start;
        draw->index_count = part->index_count;
        port_xbox_choose_detail(mesh, part, indices, index_count, draw);
        if (draw->index_count)
            xr_game_draw_mesh(draw);
        return;
    }
    int start = -1;
    int last = -1;
    for (int i = 0; i < part->subpart_count; i++)
    {
        if (!((1 << (i & 31)) & selection[i >> 5]))
            continue;
        const s_subpart *range = &static_cast<const s_subpart *>(mesh->subparts.address)[part->first_subpart + i];
        if (start != -1 && range->index_start != last + 1)
        {
            draw->indices = indices + start;
            draw->index_count = last - start + 1;
            xr_game_draw_mesh(draw);
            start = -1;
        }
        if (start == -1)
            start = range->index_start;
        last = range->index_count + range->index_start - 1;
    }
    if (start != -1)
    {
        draw->indices = indices + start;
        draw->index_count = last - start + 1;
        xr_game_draw_mesh(draw);
    }
}

static void port_xbox_render_mesh_part(const s_mesh *mesh, const s_part *part, int mode, const unsigned long *selection,
    const geometry_material *materials, const c_rasterizer_index_buffer *buffer, const c_rasterizer_vertex_buffer *resource,
    const c_rasterizer_vertex_buffer *light)
{
    if (!buffer || !resource || !buffer->get_d3d_buffer() || !resource->get_d3d_buffer())
        return;
    // A texture camera's view (render_texture_camera_view.cpp), the scene from another camera: the renderer takes the first
    // one's (render_player_view.cpp's hook, xr_game_camera_begin), not the reflection's and the refraction's.
    if (g_texture_camera_render_active && !xr_game_camera_drawing())
        return;
    long tag_index = materials[part->material_index].render_method.index;
    if (tag_index == NONE)
        return;
    // a water material ('rmw '): the level's water has a path of its own (render_water.cpp's hook, xr_water.c)
    if (materials[part->material_index].render_method.group_tag == 'rmw ')
        return;
    const c_render_method *tag = TAG_GET('rm  ', c_render_method, tag_index);
    const s_render_method_postprocess_definition *postprocess = tag->get_postprocess_definition();
    if (tag->postprocess.count <= 0 || !postprocess || postprocess->template_reference.index == NONE)
        return;
    const rasterizer_implicit_geometry_template *shader_template =
        (const rasterizer_implicit_geometry_template *)tag_get('rmt2', postprocess->template_reference.index);
    if (!port_xbox_mesh_draws_at(shader_template, postprocess->alpha_blend_mode, mode))
        return;
    // The sky's middle step (HALO3_XBOX_SKY=layers; port/xbox/render/SKY.md): of the level's sky model (whose
    // materials render_objects.cpp's hook names) only the layers whose diffuse map IS their picture are drawn, over
    // the gradient: the far mountains (opaque), the sun (additive; albedo options default and two_detail) and the
    // matte painting (alpha blended, the default albedo with the 1x1 default detail map). The dome (a constant
    // colour: its blue was the atmosphere pass) and the clouds (a mask times scrolling detail maps) are left out.
    struct port_xbox_sky_layer_scope
    {
        ~port_xbox_sky_layer_scope() { xr_game_mesh_sky_layer(-1.0f); }
    } sky_layer_scope;
    if (xr_game_sky_layers() && port_xbox_sky_materials && (const void *)materials == port_xbox_sky_materials)
    {
        long albedo = tag->get_selected_option(0);
        long blend = postprocess->alpha_blend_mode;
        bool picture = false;
        if (postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map] != NONE)
        {
            if (blend == c_rasterizer::_alpha_blend_opaque)
                picture = true;
            else if (blend == 1)
                picture = albedo == 0 || albedo == 7;
            else if (blend == 3 && albedo == 0 && postprocess->textures.count >= 2)
            {
                const s_render_method_texture *detail = &((const s_render_method_texture *)postprocess->textures.address)[1];
                if (detail->bitmap.index != NONE)
                {
                    const bitmap_group *detail_group = (const bitmap_group *)tag_get('bitm', detail->bitmap.index);
                    picture = detail_group->bitmaps.count > 0 && ((const bitmap_data *)detail_group->bitmaps.address)->width <= 4;
                }
            }
        }
        if (!picture)
            return;
        // (an opaque layer, the mountains, lets a third of the gradient through: the haze there is no pass for)
        xr_game_mesh_sky_layer(blend == c_rasterizer::_alpha_blend_opaque ? 0.68f : 1.0f);
    }

    D3DDevice *device = c_rasterizer::get_device();
    const D3DIndexBuffer *index_buffer = buffer->get_d3d_buffer();
    // (the game's index buffers are 16-bit)
    if (index_buffer->Common & D3DINDEXBUFFER_INDEX32)
        return;
    xr_game_mesh draw;
    memset(&draw, 0, sizeof(draw));
    draw.vertex_stride = resource->get_vertex_stride();
    draw.vertex_count = resource->get_vertex_count();
    // (with them a node-runs mesh's order of nodes: below)
    draw.vertices = xr_copy((const void *)((size_t)resource->get_d3d_buffer()->Format.BaseAddress << 2),
        draw.vertex_count * draw.vertex_stride + (mesh->vertex_type == _vertex_type_skinned && mesh->alignment[0] == 1 ? 128 : 0));
    const unsigned short *indices = (const unsigned short *)xr_copy((const void *)(size_t)index_buffer->Address, index_buffer->Size);
    if (!draw.vertices || !indices)
        return;
    draw.vertex_type = mesh->vertex_type;
    draw.primitive_type = buffer->get_primitive_type();
    // The view and projection: render_setup_window hands them to the renderer itself (render.cpp's hook), because the
    // shadow device does not keep constants 0 to 3: they are set four at once, and the console's device drops a set of
    // several constants (D3DDevice_SetVertexShaderConstantFN without a renderer behind it). The compression's 12 to 14
    // are set one at a time (render_mesh_submit_compression), which the shadow does keep.
    draw.view_projection = 0;
    if (mesh->vertex_type != _vertex_type_world)
    {
        draw.compression = &device->m_Constants.VertexShaderF[12].x;
        draw.nodes = port_xbox_nodes;
        draw.node_count = port_xbox_node_count;
        draw.nodes_serial = port_xbox_nodes_serial;
    }
    // (h3x_geometry.py, node-runs) of a model of more nodes than the shaded program has constants for (53): how many of
    // them this mesh uses
    if (mesh->vertex_type == _vertex_type_skinned && (unsigned char)mesh->alignment[0] > 1)
    {
        if (draw.node_count > 53)
            draw.node_count = (unsigned char)mesh->alignment[0];
    }
    else if (mesh->vertex_type == _vertex_type_skinned && mesh->alignment[0])
    {
        // (h3x_geometry.py, node-runs) a mesh of more nodes than the shaded program has constants for: the part's own,
        // a run in the order the converter put after the vertices (a byte a place: the node)
        static s_model_skinning_matrix part_nodes[128];
        static unsigned long part_serial;
        const unsigned char *order = (const unsigned char *)draw.vertices + draw.vertex_count * draw.vertex_stride;
        const s_model_skinning_matrix *nodes = (const s_model_skinning_matrix *)port_xbox_nodes;
        draw.node_first = part->vertex_count >> 8;
        draw.node_count = part->vertex_count & 0xFF;
        for (long i = 0; i < draw.node_count && draw.node_first + i < 128; i++)
            if (order[draw.node_first + i] < port_xbox_node_count)
                part_nodes[i] = nodes[order[draw.node_first + i]];
        draw.nodes = &part_nodes[0].rows[0][0];
        draw.nodes_serial = ++part_serial;
    }

    // Active camouflage: the picture behind it, whatever the material (xr_game.c)
    if (mode == _entry_point_active_camo)
    {
        draw.material = tag_index;
        draw.camo = port_xbox_camo;
        port_xbox_draw_runs(mesh, part, selection, indices, (long)(index_buffer->Size / 2), &draw);
        return;
    }

    // The diffuse map: the texture the material's template marks as such (the "base map" of the common shaders, the
    // first material's of a terrain), with its transform (its scale and offset, animated or not) and the bitmap of
    // its group the material names, as render_method_submit_apply_bindings picks it.
    real_vector4d transform = { 1.0f, 1.0f, 0.0f, 0.0f };
    long bitmap_group_index = NONE;
    long bitmap_index = 0;
    short texture_index = postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map];
    // (for the renderer's count of surfaces drawn without a texture: the material, and how far the search for its
    // diffuse map got: 1 the template names none, 2 its number is past the material's textures, 3 the map's transform
    // or bitmap could not be had, 4 the bitmap has no texture header yet, 0 a header was found)
    draw.material = tag_index;
    draw.texture_state = texture_index == NONE ? 1 : texture_index >= postprocess->textures.count ? 2 : 3;
    if (texture_index != NONE && texture_index < postprocess->textures.count &&
        postprocess->query_texture_transform(s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map,
            &transform, &bitmap_group_index, &bitmap_index) &&
        bitmap_group_index != NONE)
    {
        draw.texture_state = 4;
        const s_render_method_texture *texture = &((const s_render_method_texture *)postprocess->textures.address)[texture_index];
        const bitmap_group *group = (const bitmap_group *)tag_get('bitm', bitmap_group_index);
        long maximum = group->bitmaps.count - 1;
        if (bitmap_index < 0)
            bitmap_index = 0;
        if (bitmap_index > maximum)
            bitmap_index = maximum;
        draw.address_mode = texture->address_mode;
        draw.filter_mode = texture->filter_mode;
        c_rasterizer_texture_ref texture_ref;
        texture_ref.clear();
        const bitmap_data *entry;
        if (bitmap_index >= 0 &&
            ::bitmap_group_get_xenon_hardware_format(bitmap_group_index, bitmap_index, &texture_ref, &entry, (__int64 *)0) &&
            texture_ref.valid())
        {
            draw.texture_header = texture_ref.get_d3d_texture();
            draw.texture_state = 0;
        }
    }
    draw.texture_transform[0] = transform.i;
    draw.texture_transform[1] = transform.j;
    draw.texture_transform[2] = transform.k;
    draw.texture_transform[3] = transform.l;
    draw.blend_mode = postprocess->alpha_blend_mode;
    draw.alpha_test = (postprocess->flags & 2) != 0;
    const bool diffuse_found = draw.texture_header != 0;
    // (build 85) a common shader's look beyond its map (port_xbox_material_look); not for the converter's baked
    // albedos (their "diffuse map green" names the bake)
    const s_port_xbox_material_look *look = 0;
    if (materials[part->material_index].render_method.group_tag == 'rmsh')
        look = port_xbox_material_look(tag, postprocess, tag_index);
    // (every lit material's, a baked one's too, whether or not its template names a colour: without one it was dropped,
    // and Sandtrap's Elephants, the Elites' armour, crates and Sentinels were drawn 1.1 to 1.4 times too bright)
    const float coefficient = look ? look->diffuse : 1.0f;
    if (postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green] != NONE)
        look = 0;
    // The material's diffuse colour: one of its real constants, which the template marks as the diffuse map is. The
    // game's own reading of a surface's colour (sample_diffuse_textures, geometry_sampling.cpp) is the map, white
    // where there is none, times this constant; a material of one plain colour has only the constant. (Build 85: the
    // Xbox 360's shaders multiply it in linear light, so a common shader's is taken to the display's terms, times
    // its diffuse coefficient: port_xbox_material_look.)
    {
        short color_index = postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_color];
        if (color_index != NONE && color_index >= 0 && color_index < postprocess->real_constants.count())
        {
            const real_vector4d *color = &((const real_vector4d *)((const s_tag_block &)postprocess->real_constants).address)[color_index];
            draw.color[0] = color->i;
            draw.color[1] = color->j;
            draw.color[2] = color->k;
            for (long channel = 0; channel < 3; channel++)
            {
                if (look && look->gamma)
                    draw.color[channel] = port_xbox_gamma(draw.color[channel] < 0.0f ? 0.0f : draw.color[channel]);
                draw.color[channel] *= coefficient;
            }
            draw.color_set = 1;
        }
        else if (diffuse_found && coefficient < 1.0f)
        {
            draw.color[0] = draw.color[1] = draw.color[2] = coefficient;
            draw.color_set = 1;
        }
    }
    // (build 85) its detail map, and its specular
    if (look && diffuse_found)
    {
        if (look->detail != NONE)
        {
            real_vector4d detail_transform;
            const s_render_method_texture *detail_texture = 0;
            const void *header = port_xbox_material_texture(postprocess, tag_index, mode, look->detail, &detail_transform,
                &detail_texture);
            if (header && detail_texture)
            {
                draw.detail_texture_header = header;
                draw.detail_transform[0] = detail_transform.i;
                draw.detail_transform[1] = detail_transform.j;
                draw.detail_transform[2] = detail_transform.k;
                draw.detail_transform[3] = detail_transform.l;
                draw.detail_address_mode = detail_texture->address_mode;
            }
        }
        if (look->detail2 != NONE && draw.detail_texture_header)
        {
            real_vector4d detail_transform;
            const s_render_method_texture *detail_texture = 0;
            const void *header = port_xbox_material_texture(postprocess, tag_index, mode, look->detail2, &detail_transform,
                &detail_texture);
            if (header && detail_texture)
            {
                draw.detail2_texture_header = header;
                draw.detail2_transform[0] = detail_transform.i;
                draw.detail2_transform[1] = detail_transform.j;
                draw.detail2_transform[2] = detail_transform.k;
                draw.detail2_transform[3] = detail_transform.l;
                draw.detail2_address_mode = detail_texture->address_mode;
            }
            else
                draw.detail_texture_header = 0;
        }
        draw.sheen[0] = look->sheen[0];
        draw.sheen[1] = look->sheen[1];
        draw.sheen[2] = look->sheen[2];
        draw.sheen_mask = look->sheen_mask;
        memcpy(draw.mirror, look->mirror, sizeof(draw.mirror));
        memcpy(draw.highlight, look->highlight, sizeof(draw.highlight));
        draw.highlight_power = look->highlight_power;
        draw.slant = look->slant;
    }

    // the common shaders' change colours and glows
    if (materials[part->material_index].render_method.group_tag == 'rmsh')
        port_xbox_shader_options(&draw, tag, postprocess, tag_index, mode, diffuse_found);
    // a hologram is its glow and nothing else
    else if (materials[part->material_index].render_method.group_tag == 'rmhg')
        port_xbox_glows(&draw, tag, postprocess, tag_index, mode, true);

    // The level's own surfaces (its clusters: world vertices with a second buffer of lightmap coordinates, two
    // 16-bit numbers a vertex) under the baked lightmap.
    if (light && light->get_d3d_buffer() && light->get_vertex_stride() == 4 &&
        light->get_vertex_count() == resource->get_vertex_count() &&
        port_xbox_level_lightmap(&draw.light_texture_header, &draw.light_scale))
    {
        draw.light_kind = 1;
        draw.light_stride = light->get_vertex_stride();
        draw.light_vertices = xr_copy((const void *)((size_t)light->get_d3d_buffer()->Format.BaseAddress << 2),
            light->get_vertex_count() * draw.light_stride);
    }
    // A terrain material ('rmtr') of a converted map: its "diffuse map" is a repeating detail map (one of its layers'
    // base maps) and its "diffuse map green" the converter's colour map of all its layers, which lies once over the
    // mesh (h3x_terrain.py): the renderer multiplies the two. Only under the lightmap, whose program hands on the
    // second coordinate; a map that was not converted has another layer's repeating base map there, which is told
    // apart by its scale (the colour map's is 1, 1).
    // (mpvis: h3_albedo.py) and a common shader whose albedo the converter baked the tint way (h3x_albedo.py): its
    // "diffuse map green" names the bake (the base map's entry, scale 1, 1), its diffuse map the overlay
    if (draw.light_kind == 1 && (materials[part->material_index].render_method.group_tag == 'rmtr' ||
        (materials[part->material_index].render_method.group_tag == 'rmsh' &&
        postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green] != NONE)))
    {
        real_vector4d tint_transform = { 1.0f, 1.0f, 0.0f, 0.0f };
        long tint_group = NONE;
        long tint_index = 0;
        short tint_entry = postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green];
        if (tint_entry != NONE && tint_entry >= 0 && tint_entry < postprocess->textures.count &&
            postprocess->query_texture_transform(s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green,
                &tint_transform, &tint_group, &tint_index) &&
            tint_group != NONE && tint_transform.i == 1.0f && tint_transform.j == 1.0f)
        {
            const bitmap_group *tint_bitmaps = (const bitmap_group *)tag_get('bitm', tint_group);
            if (tint_index < 0)
                tint_index = 0;
            if (tint_index > tint_bitmaps->bitmaps.count - 1)
                tint_index = tint_bitmaps->bitmaps.count - 1;
            c_rasterizer_texture_ref tint_ref;
            tint_ref.clear();
            const bitmap_data *tint_data;
            if (tint_index >= 0 &&
                ::bitmap_group_get_xenon_hardware_format(tint_group, tint_index, &tint_ref, &tint_data, (__int64 *)0) &&
                tint_ref.valid())
            {
                draw.tint_texture_header = tint_ref.get_d3d_texture();
                // (mpvis: h3_tintgain.py) how many times brighter the converter stored it: its constant's x offset
                // (2 or 4; 0 in maps converted before: as stored)
                draw.tint_gain = tint_transform.k >= 1.5f && tint_transform.k <= 4.5f ? tint_transform.k : 1.0f;
            }
        }
        // (h3_terrain.py) and the material's layers, which the renderer blends under that colour map
        if (draw.tint_texture_header && materials[part->material_index].render_method.group_tag == 'rmtr')
            port_xbox_terrain_layers_fill(&draw, tag, postprocess, tag_index);
    }
    // An instance of the level (render_structure.cpp left what lights it): its own lightmap coordinates, a colour a
    // vertex, or one light for all of it. The converter's light is min(1, c0 / scale0) ^ (1 / 2.2).
    else if (port_xbox_instance_light.kind == 1 && port_xbox_instance_light.stride == 4 &&
        port_xbox_instance_light.count == (long)resource->get_vertex_count() &&
        port_xbox_level_lightmap(&draw.light_texture_header, &draw.light_scale))
    {
        draw.light_kind = 1;
        draw.light_vertices = port_xbox_instance_light.vertices;
        draw.light_stride = port_xbox_instance_light.stride;
    }
    // (h3_campaign.py: a stripped per-vertex lighting buffer, --geometry-light-words, is 8 bytes a vertex with the
    // converter's colour still at offset 4, or 4 bytes, the colour alone; "strides" 2 and 3 are the halves of a pair:
    // xr_game.c)
    else if (port_xbox_instance_light.kind == 2 && port_xbox_instance_light.stride >= 2 &&
        port_xbox_instance_light.count == (long)resource->get_vertex_count())
    {
        draw.light_kind = 2;
        draw.light_vertices = port_xbox_instance_light.vertices;
        draw.light_stride = port_xbox_instance_light.stride;
        draw.light_scale = port_xbox_area_light(port_xbox_instance_light.scale0);
    }
    else if (port_xbox_instance_light.kind == 3 && port_xbox_instance_light.scale0 > 0.0f)
    {
        draw.light_kind = 3;
        draw.light_scale = port_xbox_area_light(port_xbox_instance_light.scale0);
        for (long channel = 0; channel < 3; channel++)
        {
            float value = port_xbox_instance_light.color[channel] / port_xbox_instance_light.scale0;
            value = value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;
            draw.light_color[channel] = port_xbox_gamma(value);
        }
    }
    // (mpvis: h3_objlight.py) a part of an object: the level's light where the object stands
    else if (port_xbox_object_lighting)
    {
        draw.object_light_set = port_xbox_object_light(draw.object_light, draw.object_sh, &draw.object_light_boost,
            g_render_first_person_active != 0) ? 1 : 0;
        draw.object_shade = draw.object_light_set;
        // (before the dynamic lights: a shadow does not turn with a muzzle's flash)
        if (xr_shadow_marking && draw.object_light_set && g_render_first_person_active == 0)
            port_xbox_object_shadow_light(draw.object_sh, draw.shadow_light);
        draw.shadow_share = 1.0f;
        if (port_xbox_light_count > 0 && draw.object_light_set && draw.nodes && draw.compression)
        {
            // (the middle of the model's bounds, as its first node carries it)
            const float *node = port_xbox_nodes, *bounds = draw.compression;
            float place[3];
            for (long row = 0; row < 3; row++, node += 4)
                place[row] = node[0] * (bounds[4] + 0.5f * bounds[0]) + node[1] * (bounds[5] + 0.5f * bounds[1]) +
                    node[2] * (bounds[6] + 0.5f * bounds[2]) + node[3];
            const float before[3] = { draw.object_light[0], draw.object_light[1], draw.object_light[2] };
            port_xbox_object_add_lights(draw.object_light, draw.object_sh, place);
            if (xr_shadow_marking)
            {
                const float all = port_xbox_seen_light(draw.object_light);
                draw.shadow_share = all > 0.0f ? port_xbox_seen_light(before) / all : 1.0f;
            }
        }
        // (the game fades from the cube map it last had to the one here: the nearer of the two)
        const c_dynamic_cubemap_sample *cubemap = &((const render_lighting *)port_xbox_object_lighting)->cubemap;
        const c_dynamic_cubemap_sample::s_sample *sample = cubemap->m_blend_factor < 0.5f ? &cubemap->m_last : &cubemap->m_current;
        draw.cube_bsp = sample->cluster_reference.bsp_index;
        draw.cube_image = sample->next_cubemap_index;
    }
    draw.first_person = g_render_first_person_active ? 1 : 0;
    // (mpvis: h3_albedo.py) a common shader baked the tint way, on a surface without the lightmap: its colour map
    // alone, times the constant's y offset (4 * the overlay's mean / the gain), without the overlay's grain
    if (!draw.tint_texture_header && materials[part->material_index].render_method.group_tag == 'rmsh' &&
        postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green] != NONE)
    {
        real_vector4d bake_transform = { 1.0f, 1.0f, 0.0f, 0.0f };
        long bake_group = NONE;
        long bake_index = 0;
        if (postprocess->query_texture_transform(s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green,
                &bake_transform, &bake_group, &bake_index) &&
            bake_group != NONE && bake_transform.i == 1.0f && bake_transform.j == 1.0f && bake_transform.l > 0.0f)
        {
            const bitmap_group *bake_bitmaps = (const bitmap_group *)tag_get('bitm', bake_group);
            if (bake_index < 0)
                bake_index = 0;
            if (bake_index > bake_bitmaps->bitmaps.count - 1)
                bake_index = bake_bitmaps->bitmaps.count - 1;
            c_rasterizer_texture_ref bake_ref;
            bake_ref.clear();
            const bitmap_data *bake_data;
            if (bake_index >= 0 &&
                ::bitmap_group_get_xenon_hardware_format(bake_group, bake_index, &bake_ref, &bake_data, (__int64 *)0) &&
                bake_ref.valid())
            {
                draw.texture_header = bake_ref.get_d3d_texture();
                draw.texture_state = 0;
                draw.texture_transform[0] = 1.0f;
                draw.texture_transform[1] = 1.0f;
                draw.texture_transform[2] = 0.0f;
                draw.texture_transform[3] = 0.0f;
                for (long channel = 0; channel < 3; channel++)
                    draw.color[channel] = bake_transform.l;
                draw.color_set = 1;
            }
        }
    }
    // (mpvis: h3_untextured.py) a terrain the converter left as it was (its postprocess block shared with another
    // material, or a single layer): its template names no diffuse map, which drew it in its colour alone (Isolation's
    // walls white). Its "diffuse map green", its first material's base map, with that map's own transform, is its
    // colour under the lightmap, alone: no colour map over it, no layers.
    if (!draw.texture_header && materials[part->material_index].render_method.group_tag == 'rmtr' &&
        postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green] != NONE)
    {
        real_vector4d base_transform = { 1.0f, 1.0f, 0.0f, 0.0f };
        long base_group = NONE;
        long base_index = 0;
        short base_entry = postprocess->query_constants[s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green];
        if (base_entry >= 0 && base_entry < postprocess->textures.count &&
            postprocess->query_texture_transform(s_render_method_postprocess_definition::_runtime_queryable_property_diffuse_map_green,
                &base_transform, &base_group, &base_index) &&
            base_group != NONE)
        {
            const bitmap_group *base_bitmaps = (const bitmap_group *)tag_get('bitm', base_group);
            if (base_index < 0)
                base_index = 0;
            if (base_index > base_bitmaps->bitmaps.count - 1)
                base_index = base_bitmaps->bitmaps.count - 1;
            c_rasterizer_texture_ref base_ref;
            base_ref.clear();
            const bitmap_data *base_data;
            if (base_index >= 0 &&
                ::bitmap_group_get_xenon_hardware_format(base_group, base_index, &base_ref, &base_data, (__int64 *)0) &&
                base_ref.valid())
            {
                const s_render_method_texture *base_texture = &((const s_render_method_texture *)postprocess->textures.address)[base_entry];
                draw.texture_header = base_ref.get_d3d_texture();
                draw.texture_state = 0;
                draw.texture_transform[0] = base_transform.i;
                draw.texture_transform[1] = base_transform.j;
                draw.texture_transform[2] = base_transform.k;
                draw.texture_transform[3] = base_transform.l;
                draw.address_mode = base_texture->address_mode;
                draw.filter_mode = base_texture->filter_mode;
                draw.tint_texture_header = 0;
                draw.tint_gain = 0.0f;
                draw.blend_texture_header = 0;
            }
        }
    }

    port_xbox_draw_runs(mesh, part, selection, indices, (long)(index_buffer->Size / 2), &draw);
}
#endif // PORT_XBOX_RENDER

// @address 0x174580 render_mesh_part
extern "C" void render_mesh_part(const s_render_geometry *geometry,
        const s_mesh *mesh,
        const s_part *part,
        int mode,
        const unsigned long *selection,
        const geometry_material *materials)
{
    const c_tag_resource_cache_file_access_cache *cache =
        g_geometry_globals.manager->m_resource_cache.m_geometry_storage.m_per_thread_access_cache[get_current_thread_index()];
    const s_geometry_block *block = static_cast<const s_geometry_block *>(
        cache->m_resource_values[datum_index_to_absolute_index(geometry->api_resource_handle)]);
    const c_rasterizer_index_buffer *buffer = block->entries[(unsigned short)mesh->index_buffer_indices[0]].index_buffer;
    const c_rasterizer_vertex_buffer *resource = block->vertex_entries[(unsigned short)mesh->vertex_buffer_indices[0]].vertex_buffer;
#ifndef PORT_XBOX_RENDER
    c_rasterizer::set_vertex_stream(resource);
    unsigned int index = (unsigned short)mesh->vertex_buffer_indices[2];
    if (index != 0xffff || (index = (unsigned short)mesh->vertex_buffer_indices[1]) != 0xffff) {
        const c_rasterizer_vertex_buffer *other = block->vertex_entries[index].vertex_buffer;
        if (other)
            c_rasterizer::set_vertex_stream(other);
    }
    if ((unsigned short)mesh->vertex_buffer_indices[3] != 0xffff) {
        const c_rasterizer_vertex_buffer *extra = block->vertex_entries[(unsigned short)mesh->vertex_buffer_indices[3]].vertex_buffer;
        c_rasterizer::set_vertex_stream(extra);
    }
#endif
    int kind = mesh->prt_type;
    if (mode == _entry_point_static_prt_quadratic) {
        if (mesh->flags & 1) {
            mode = _entry_point_static_per_vertex_color;
        } else {
            bool fast = false;
            if (!render_mesh_game_paused() && !((s_players_globals *)tls_players_globals())->suppressed)
                fast = ((g_player_render_tuning.flags >> 1) & 1) != 0;
            if (!fast)
                mode = k_mesh_part_type_entry_points[kind];
            else
                mode = _entry_point_static_sh;
        }
    }
#ifdef PORT_XBOX_RENDER
    // The part goes to the NV2A renderer, at the entry point the game would have drawn it with (the lighting pass's
    // choice among its entry points, above, included). Nothing is set on the shadow device for it: not the material's
    // shaders, constants and textures (render_method_submit), not the vertex streams, not the draw; the game's record
    // of that device's state stays true because none of it changed.
    {
        const c_rasterizer_vertex_buffer *light = 0;
        if (mesh->vertex_type == _vertex_type_world && (unsigned short)mesh->vertex_buffer_indices[1] != 0xffff)
            light = block->vertex_entries[(unsigned short)mesh->vertex_buffer_indices[1]].vertex_buffer;
        port_xbox_render_mesh_part(mesh, part, mode, selection, materials, buffer, resource, light);
    }
#else
    long tag_index = materials[part->material_index].render_method.index;
    const c_render_method *tag = TAG_GET('rm  ', c_render_method, tag_index);
    bool enabled = false;
    if (::render_method_submit(tag_index, (c_render_method const *)(const c_render_method *)tag, (e_vertex_type)mesh->vertex_type,
            (e_transfer_vector_vertex_types)kind, (e_entry_point)mode, 0))
    {
        if (tag->get_postprocess_definition()->flags & 2) {
            rasterizer_set_alpha_test_enabled(1, (intptr_t)part >> 4);
            enabled = true;
        }
        {
            int start;
            int count;
            if (!selection) {
                count = part->index_count;
                start = part->index_start;
            } else {
                start = -1;
                int last = -1;
                int i = 0;
                if (part->subpart_count > 0)
                do {
                    if ((1 << (i & 31)) & selection[i >> 5]) {
                        const s_subpart *range = &static_cast<const s_subpart *>(mesh->subparts.address)[part->first_subpart + i];
                        if (start == -1) {
                            start = range->index_start;
                            last = range->index_count + start - 1;
                        } else {
                            unsigned short first = range->index_start;
                            if (first != last + 1) {
                                c_rasterizer::draw_indexed_primitive(buffer, 0, resource->get_vertex_count(), start, last - start + 1);
                                start = range->index_start;
                                last = range->index_count + start - 1;
                            } else {
                                last = range->index_count + first - 1;
                            }
                        }
                    }
                    i++;
                } while (i < part->subpart_count);
                if (start == -1)
                {
                    if (enabled)
                        rasterizer_set_alpha_test_enabled(0, 0);
                    return;
                }
                count = last - start + 1;
            }
            c_rasterizer::draw_indexed_primitive(buffer, 0, resource->get_vertex_count(), start, count);
        }
    }
    if (enabled)
        rasterizer_set_alpha_test_enabled(0, 0);
#endif // PORT_XBOX_RENDER
}


static __forceinline c_decal_system *render_mesh_decal_get_parent_system(const c_decal *decal)
{
    s_data_array *array = (s_data_array *)g_decal_system_data;
    return datum_get<c_decal_system>(array, decal->m_system_index);
}

static __forceinline const c_decal_definition *render_mesh_decal_get_definition(const c_decal *decal)
{
    const s_decals_system_definition *system = (const s_decals_system_definition *)
        TAG_GET('decs', s_decals_system_definition, render_mesh_decal_get_parent_system(decal)->m_definition_index);
    return &system->decals[decal->m_definition_index];
}

// @address 0x230668 ?render@c_decal@@QBAXXZ
void c_decal::render() const
{
    const c_decal_definition *definition = render_mesh_decal_get_definition(this);
    const c_decal_system *system = render_mesh_decal_get_parent_system(this);
    long pass = definition->pass;
    BOOL enabled = TRUE;
    c_rasterizer::get_device()->SetVertexShaderConstantB(2, &enabled, 1);
    x_currently_submitting_decal = this;
    unsigned long flags = definition->flags;
    if (!::render_method_submit(system->m_definition_index, &definition->shader,
            (e_vertex_type)(((~(flags >> 1)) << 2) & 4), _transfer_vector_vertex_none, _entry_point_default, 0))
        return;
    x_currently_submitting_decal = 0;
    if (pass == c_decal_definition::_pass_default) {
        if (definition->flags & 1) {
            D3DDevice_SetRenderState_ColorWriteEnable(c_rasterizer::get_device(), 15);
            // match: 0x230668: the constant-mode blend setup is inlined here; a call to the shared method stays a call.
            if (c_rasterizer::g_current_separate_alpha_blend_mode != c_rasterizer::_separate_alpha_blend_constant_alpha) {
                c_rasterizer::g_current_separate_alpha_blend_mode = c_rasterizer::_separate_alpha_blend_constant_alpha;
                c_rasterizer::get_device()->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, 1);
                c_rasterizer::get_device()->SetRenderState(D3DRS_BLENDOPALPHA, 0);
                c_rasterizer::get_device()->SetRenderState(D3DRS_SRCBLENDALPHA, 14);
                c_rasterizer::get_device()->SetRenderState(D3DRS_DESTBLENDALPHA, 7);
            }
            c_rasterizer::get_device()->SetRenderState(D3DRS_BLENDFACTOR, (long)(definition->multiplier * 255.0f) << 24);
        } else {
            D3DDevice_SetRenderState_ColorWriteEnable(c_rasterizer::get_device(), 7);
        }
        if ((unsigned char)((definition->flags >> 1) & 1))
            rasterizer_set_packed_blend_state(c_rasterizer::get_device(), 1, 0x10706);
    }

    float fade = decals_system_get_distance_fade(system) * get_fade();
    ::c_rasterizer::set_pixel_shader_constant(32, 1, (real_vector4d const *)&fade);
    ::c_rasterizer::set_vertex_shader_constant(228, 1, (real_vector4d const *)&m_texture_origin);
    if ((unsigned char)((m_flags >> 1) & 1)) {
        D3DDevice_DrawVerticesUP(c_rasterizer::get_device(), D3DPT_TRIANGLESTRIP, 4, m_vertices, 32);
    } else {
        c_rasterizer::set_vertex_stream(&((const c_mesh_allocator<c_rasterizer_vertex_buffer,
        rasterizer_vertex_world> *)get_vertex_allocator())->m_buffer);
        c_rasterizer::draw_indexed_primitive(
            &((const c_mesh_allocator<c_rasterizer_index_buffer, unsigned short> *)get_index_allocator())->m_buffer,
            get_vertex_start(),
            m_first_cache_count,
            get_index_start(),
            m_second_cache_count);
    }
}


// @address 0x459f78 ?render_dynamic_mesh@@YAXPAXJJJJPAUs_shader_extern_info@@_N@Z
void render_dynamic_mesh(void *vertices,
        long primitive_count,
        long render_method_index,
        long cull_mode,
        long entry_point,
        struct s_shader_extern_info *shader_extern_info,
        bool)
{
    bool submitted = true;
    if (shader_extern_info != 0)
    {
        render_method_submit_set_extern_info(
            31 - _CountLeadingZeros(-((long)g_active_structure_bsp_mask) & ((long)g_active_structure_bsp_mask)), shader_extern_info);
        if (entry_point >= 5)
            render_objects_set_lighting_constants(&shader_extern_info->lighting, 0, entry_point);
    }
    D3DDevice_SetRenderState_CullMode(c_rasterizer::get_device(), cull_mode);
    if (render_method_index != -1)
        submitted = ::render_method_submit(render_method_index,
        (c_render_method const *)TAG_GET('rm  ',
        const c_render_method,
        render_method_index),
        _vertex_type_world,
            _transfer_vector_vertex_none, (e_entry_point)entry_point, 0);
    if (submitted != 0)
        c_rasterizer::get_device()->DrawPrimitiveUP(g_primitive_types[c_rasterizer_index_buffer::_primitive_type_triangle_list],
        primitive_count,
        vertices,
        32);
    if (shader_extern_info != 0)
    {
        c_render_method_data::m_valid = false;
        render_method_submit_valid();
    }
}
