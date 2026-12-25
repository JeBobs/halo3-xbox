// The menus' map pictures (maps\images\*.blf) are the console's own textures here: port/xbox/tools/h3x_pictures.py makes
// them from the disc's JPEG and PNG files, and the console reads one into its place and draws it, decoding and
// converting nothing. The widget is the game's; only the task that loads the file is ours. The link script does not see
// changes to the file below: touch this one after any.
#define network_storage_cache_load_bitmap_file xbox_map_picture_load_file
#include "../../../../../tu/interfacelibxbox/gui_custom_bitmap_widget.cpp"
#include "tag_files/files_windows.h"
#include <xgraphics.h>

extern "C" void xr_log(const char *format, ...);
extern "C" void xr_game_host_texture_changed(const void *texture_header);

struct s_xbox_map_picture
{
    char magic[4];
    unsigned long width, height, bytes;
};

// the picture in its storage, or what is wrong with it
static const char *xbox_map_picture_load(s_file_reference *file, c_gui_custom_bitmap_storage_item *item)
{
    void *const place = reinterpret_cast<void *>(item->m_allocated_size);
    s_xbox_map_picture picture = {};
    const char *problem = 0;
    unsigned long error, size;
    if (!file_open(file, 1, &error))
        return "is not there";
    if (!file_get_size(file, &size) || size < sizeof(picture) || !file_read(file, sizeof(picture), true, &picture) ||
        memcmp(picture.magic, "H3P1", 4) != 0)
        problem = "is not a console picture (h3x_pictures.py makes them)";
    else if (picture.width > 1024 || picture.height > 1024 || picture.bytes != size - sizeof(picture) ||
        (picture.bytes != picture.width * picture.height / 2 && picture.bytes != picture.width * picture.height) ||
        static_cast<long>(picture.bytes) > item->m_overhang_size)
        problem = "does not fit its place";
    else if (!file_read(file, picture.bytes, true, place))
        problem = "cannot be read";
    file_close(file);
    if (problem)
        return problem;
    // (the texture's header follows the item: s_gui_custom_bitmap_storage_xenon. The format is the converted maps'
    // DXT5 or DXT1, h3x_native.py: not tiled, no byte order to undo, the number format's bit set)
    D3DTexture *texture = reinterpret_cast<D3DTexture *>(item + 1);
    const D3DFORMAT format = (D3DFORMAT)(0x1a220000 | (picture.bytes == picture.width * picture.height ? 20 : 18));
    XGSetTextureHeader(picture.width, picture.height, 1, 4, format, D3DPOOL_DEFAULT, 0, XGHEADER_CONTIGUOUS_MIP_OFFSET, 0, texture, 0, 0);
    XGOffsetResourceAddress(texture, place);
    // (the renderer is told: the storage may be where the last picture was)
    xr_game_host_texture_changed(texture);
    item->m_hardware_format_bitmap = c_rasterizer_texture_ref(reinterpret_cast<D3DBaseTexture *>(texture));
    (c_rasterizer_texture_ref &)item->m_bitmap.texture_ref = item->m_hardware_format_bitmap;
    item->m_bitmap.flags |= 128;
    item->m_bitmap_ready = true;
    static long said;
    if (said++ < 16)
        xr_log("menus: a map picture of %lux%lu for a place of %ldx%ld", picture.width, picture.height, item->m_width,
            item->m_height);
    return 0;
}

extern "C" e_async_completion xbox_map_picture_load_file(s_cache_load_operation *operation)
{
    s_gui_custom_bitmap_widget_file_load_task *task = reinterpret_cast<s_gui_custom_bitmap_widget_file_load_task *>(operation);
    const long index = task->storage_index;
    s_data_array *array = g_gui_custom_bitmap_storage_data.data;
    gui_custom_bitmap_storage_slot *slot = 0;
    internal_critical_section_enter(20);
    if (!task->cancel->peek() && index != -1 && (index & 0xffff) < array->first_unallocated)
    {
        slot = (gui_custom_bitmap_storage_slot *)(array->data + array->element_size * (index & 0xffff));
        if (slot->identifier != 0 && slot->identifier == index >> 16)
            slot->state = 1; // (not thrown away while it is written)
        else
            slot = 0;
    }
    internal_critical_section_leave(20);
    if (slot)
    {
        const char *problem = xbox_map_picture_load(task->file, &slot->item);
        internal_critical_section_enter(20);
        slot->state = problem ? 0 : 2;
        internal_critical_section_leave(20);
        if (problem)
        {
            char path[256];
            xr_log("menus: the map picture %s %s", file_reference_get_name(task->file, 13, path, 256), problem);
        }
        task->success->set(problem == 0);
    }
    return _async_completion_done;
}
