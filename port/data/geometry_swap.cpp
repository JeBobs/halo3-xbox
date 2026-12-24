#include "geometry_swap.h"

#include "data_crt.h"

namespace {

// MAKED3DDECLTYPE (the XDK's d3d9types.h): GPUVERTEXFORMAT | GPUENDIAN << 6 | GPUVERTEXSIGN << 8 |
// GPUNUMFORMAT << 9 | swizzle << 10, the swizzle being GPUSWIZZLE x | y << 3 | z << 6 | w << 9.
constexpr uint32_t decltype_of(uint32_t format, uint32_t endian, uint32_t sign, uint32_t numformat, uint32_t swizzle)
{
    return format | endian << 6 | sign << 8 | numformat << 9 | swizzle << 10;
}
constexpr uint32_t swizzle_of(uint32_t x, uint32_t y, uint32_t z, uint32_t w) { return x | y << 3 | z << 6 | w << 9; }

constexpr uint32_t k_xyzw = swizzle_of(0, 1, 2, 3);
constexpr uint32_t k_zyxw = swizzle_of(2, 1, 0, 3);
constexpr uint32_t k_xyz1 = swizzle_of(0, 1, 2, 5);
constexpr uint32_t k_xy01 = swizzle_of(0, 1, 4, 5);
constexpr uint32_t k_x001 = swizzle_of(0, 4, 4, 5);

// The D3DDECLTYPE of each e_rasterizer_vertex_format (rasterizer_vertex_types.h). The element sizes are
// rasterizer_vertex_get_stride_from_declaration's; the types are the ones c_vertex_declaration_table
// (tu/graphicslibxbox/rasterizer_resource_definitions.cpp) declares for the same elements: world FLOAT3 position,
// FLOAT2 texcoord, DHEN3N normal/tangent/binormal; rigid USHORT4N / USHORT2N; skinned UBYTE4 indices and UBYTE4N
// weights; per-vertex lighting BYTE4N; PRT UBYTE4N / BYTE4N / DEC3N; D3DCOLOR colors.
const uint32_t k_rasterizer_vertex_format_decltypes[18] = {
    decltype_of(36, 2, 1, 1, k_x001), //  0 FLOAT1
    decltype_of(37, 2, 1, 1, k_xy01), //  1 FLOAT2
    decltype_of(57, 2, 1, 1, k_xyz1), //  2 FLOAT3
    decltype_of(38, 2, 1, 1, k_xyzw), //  3 FLOAT4
    decltype_of(6, 2, 0, 1, k_xyzw),  //  4 UBYTE4
    decltype_of(6, 2, 0, 0, k_xyzw),  //  5 UBYTE4N
    decltype_of(6, 2, 0, 0, k_zyxw),  //  6 D3DCOLOR
    decltype_of(25, 1, 1, 1, k_xy01), //  7 SHORT2
    decltype_of(26, 1, 1, 1, k_xyzw), //  8 SHORT4
    decltype_of(25, 1, 1, 0, k_xy01), //  9 SHORT2N
    decltype_of(26, 1, 1, 0, k_xyzw), // 10 SHORT4N
    decltype_of(25, 1, 0, 0, k_xy01), // 11 USHORT2N
    decltype_of(26, 1, 0, 0, k_xyzw), // 12 USHORT4N
    decltype_of(6, 2, 1, 0, k_xyzw),  // 13 BYTE4N
    decltype_of(17, 2, 1, 0, k_xyz1), // 14 DHEN3N
    decltype_of(31, 1, 1, 1, k_xy01), // 15 FLOAT16_2
    decltype_of(32, 1, 1, 1, k_xyzw), // 16 FLOAT16_4
    decltype_of(7, 2, 1, 0, k_xyz1),  // 17 DEC3N
};

// g_rasterizer_vertex_buffer_declarations (tu/graphicslibxbox/rasterizer_vertex_definitions.cpp, 0x730580): the
// element formats of each declaration in order (-1 ends it). Entries 16..19 and 29 are empty there; 20..28 belong to
// the GPU effect units (particles, contrails, light volumes, beams), whose buffers the game writes itself.
const int8_t k_declaration_formats[PORT_GEOMETRY_VERTEX_BUFFER_DECLARATION_COUNT][9] = {
    { -1 },
    { 2, 1, 14, 14, 14, -1 },               //  1 world
    { 12, 11, 14, 14, 14, -1 },             //  2 rigid
    { 12, 11, 14, 14, 14, 4, 5, -1 },       //  3 skinned
    { 11, -1 },                             //  4 per-pixel lightmap texcoord
    { 6, -1 },                              //  5 color
    { 6, 6, 6, 6, 6, -1 },                  //  6 per-vertex lighting (BYTE4N in the D3D declaration)
    { 0, 3, -1 },                           //  7
    { -1 },                                 //  8
    { 5, -1 },                              //  9 PRT ambient
    { 5, -1 },                              // 10 PRT linear
    { 17, 17, 17, -1 },                     // 11 PRT quadratic
    { 1, 1, 6, -1 },                        // 12
    { 2, 6, -1 },                           // 13
    { 2, -1 },                              // 14
    { 2, 1, 6, -1 },                        // 15
    { -1 }, { -1 }, { -1 }, { -1 },         // 16..19
    { 12, 4, 6, -1 },                       // 20
    { 7, -1 },                              // 21
    { 7, -1 },                              // 22
    { 7, -1 },                              // 23
    { 12, 11, 14, -1 },                     // 24
    { 12, 11, 14, -1 },                     // 25
    { 7, 7, 7, -1 },                        // 26
    { 2, 2, 2, -1 },                        // 27
    { 3, 3, 3, 3, 3, 3, 3, 3, -1 },         // 28
    { -1 },                                 // 29
};

inline uint16_t load_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
inline uint32_t load_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
inline void store_u16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
inline void store_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
inline uint16_t bswap16(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
inline uint32_t bswap32(uint32_t v)
{
    return (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24);
}

void swap_units(uint8_t *p, uint32_t size, uint32_t endian)
{
    switch (endian) {
    case 1: // 8in16
        for (uint32_t b = 0; b + 2 <= size; b += 2) store_u16(p + b, bswap16(load_u16(p + b)));
        break;
    case 2: // 8in32
        for (uint32_t b = 0; b + 4 <= size; b += 4) store_u32(p + b, bswap32(load_u32(p + b)));
        break;
    case 3: // 16in32
        for (uint32_t b = 0; b + 4 <= size; b += 4) {
            uint32_t v = load_u32(p + b);
            store_u32(p + b, (v >> 16) | (v << 16));
        }
        break;
    default:
        break;
    }
}

// Bytes of a GPUVERTEXFORMAT (d3d9gpu.h), 0 for one no D3DDECLTYPE uses.
uint32_t vertex_format_size(uint32_t format)
{
    switch (format) {
    case 6: case 7: case 16: case 17: case 25: case 31: case 33: case 36:
        return 4;
    case 26: case 32: case 34: case 37:
        return 8;
    case 57:
        return 12;
    case 35: case 38:
        return 16;
    default:
        return 0;
    }
}

} // namespace

extern "C" uint32_t port_geometry_decltype_size(uint32_t d3d_decltype, uint32_t *out_swap_unit)
{
    const uint32_t size = d3d_decltype == 0xffffffffu ? 0 : vertex_format_size(d3d_decltype & 0x3fu);
    if (out_swap_unit) {
        static const uint32_t k_units[4] = { 1, 2, 4, 4 };
        *out_swap_unit = size ? k_units[(d3d_decltype >> 6) & 3u] : 0;
    }
    return size;
}

extern "C" uint32_t port_geometry_swap_element(uint32_t d3d_decltype, void *element)
{
    const uint32_t size = port_geometry_decltype_size(d3d_decltype, NULL);
    if (size)
        swap_units((uint8_t *)element, size, (d3d_decltype >> 6) & 3u);
    return size;
}

extern "C" int port_geometry_vertex_declaration_element(uint32_t declaration, uint32_t index,
                                                        uint32_t *out_d3d_decltype, uint32_t *out_offset)
{
    if (declaration >= PORT_GEOMETRY_VERTEX_BUFFER_DECLARATION_COUNT || index >= 8)
        return 0;
    const int8_t *formats = k_declaration_formats[declaration];
    uint32_t offset = 0;
    for (uint32_t i = 0; formats[i] >= 0; i++) {
        const uint32_t type = k_rasterizer_vertex_format_decltypes[formats[i]];
        if (i == index) {
            if (out_d3d_decltype) *out_d3d_decltype = type;
            if (out_offset) *out_offset = offset;
            return 1;
        }
        offset += port_geometry_decltype_size(type, NULL);
    }
    return 0;
}

extern "C" uint32_t port_geometry_vertex_declaration_stride(uint32_t declaration)
{
    uint32_t stride = 0, type = 0, offset = 0;
    for (uint32_t i = 0; port_geometry_vertex_declaration_element(declaration, i, &type, &offset); i++)
        stride = offset + port_geometry_decltype_size(type, NULL);
    return stride;
}

extern "C" uint32_t port_geometry_swap_vertices(uint32_t declaration, uint32_t stride, uint32_t vertex_count,
                                                void *data, uint32_t data_size)
{
    const uint32_t declaration_stride = port_geometry_vertex_declaration_stride(declaration);
    if (declaration_stride == 0)
        return k_port_geometry_unknown_declaration;
    if ((uint64_t)vertex_count * stride > data_size)
        return k_port_geometry_size_mismatch;
    if (declaration == 6 && stride == 2) {
        // Two buffers of per-vertex light in one (port/xbox/tools64/h3x_geometry.py, light-pairs): a word a vertex,
        // whatever the stride says. The other buffer of the pair (stride 3) has no size and does not come here.
        uint8_t *word = (uint8_t *)data;
        for (uint32_t offset = 0; offset + 4 <= data_size; offset += 4, word += 4) {
            const uint8_t first = word[0], second = word[1];
            word[0] = word[3], word[1] = word[2], word[2] = second, word[3] = first;
        }
        return k_port_geometry_ok;
    }

    uint32_t types[8], offsets[8], count = 0;
    while (port_geometry_vertex_declaration_element(declaration, count, &types[count], &offsets[count]))
        count++;
    if (stride < declaration_stride) {
        // A vertex buffer the original Xbox's map converter stripped (port/xbox/tools/h3x_geometry.py): the
        // declaration's elements in their order, each as the Xbox 360 stores it, without what the console's renderer
        // never reads. Two forms:
        //   - without the packed vectors (format 14: the normal, tangent and binormal of world, rigid and skinned
        //     vertices): world 32 -> 20 bytes, rigid 24 -> 12, skinned 32 -> 20 (position, texture coordinates, node
        //     numbers, weights);
        //   - cut short after its first elements (per-vertex lighting, five words: the first one or two kept).
        // Anything else of a smaller stride is refused as before.
        uint32_t kept_types[8], kept_offsets[8], kept = 0, offset = 0;
        for (uint32_t e = 0; e < count; e++) {
            if (types[e] == k_rasterizer_vertex_format_decltypes[14])
                continue;
            kept_types[kept] = types[e];
            kept_offsets[kept] = offset;
            offset += port_geometry_decltype_size(types[e], NULL);
            kept++;
        }
        if (kept != count && offset == stride) {
            count = kept;
            for (uint32_t e = 0; e < count; e++) {
                types[e] = kept_types[e];
                offsets[e] = kept_offsets[e];
            }
        } else {
            uint32_t fitting = 0;
            while (fitting < count && offsets[fitting] + port_geometry_decltype_size(types[fitting], NULL) <= stride)
                fitting++;
            if (fitting == 0 || fitting == count ||
                offsets[fitting - 1] + port_geometry_decltype_size(types[fitting - 1], NULL) != stride)
                return k_port_geometry_stride_mismatch;
            count = fitting;
        }
    }

    // The swap of one vertex worked out once for the buffer (it was worked out again for every element of every
    // vertex: port_geometry_swap_element -> port_geometry_decltype_size -> swap_units, two calls and two switches an
    // element). Each element's units, as swap_units visits them, become runs of 32-bit words of one kind (a 16-bit
    // unit left over at an element's end, which no D3DDECLTYPE here has, becomes a run of its own); consecutive words
    // of one kind are one run. The same bytes are swapped the same way: each word's transform is exactly the
    // unit swaps swap_units makes on its bytes (two 8in16 swaps of a word's halves are the masked shift below), the
    // elements do not overlap (their offsets are the running sum of their sizes) and the runs keep their order.
    enum { k_run_8in16_words, k_run_8in32_words, k_run_16in32_words, k_run_8in16_half };
    struct s_swap_run { uint32_t offset, units, kind; };
    s_swap_run runs[8 * 8]; // at most 8 elements of at most 16 bytes: 8 runs an element at worst
    uint32_t run_count = 0;
    for (uint32_t e = 0; e < count; e++) {
        const uint32_t size = port_geometry_decltype_size(types[e], NULL), endian = (types[e] >> 6) & 3u;
        if (!size || !endian)
            continue;
        for (uint32_t b = 0; b + (endian == 1 ? 2u : 4u) <= size;) {
            uint32_t kind, step;
            if (endian != 1) {
                kind = endian == 2 ? k_run_8in32_words : k_run_16in32_words;
                step = 4;
            } else if (b + 4 <= size) {
                kind = k_run_8in16_words;
                step = 4;
            } else {
                kind = k_run_8in16_half;
                step = 2;
            }
            const uint32_t offset = offsets[e] + b;
            s_swap_run *last = run_count ? &runs[run_count - 1] : NULL;
            if (last && kind != k_run_8in16_half && last->kind == kind && last->offset + last->units * 4 == offset)
                last->units++;
            else
                runs[run_count++] = { offset, 1, kind };
            b += step;
        }
    }

    uint8_t *vertex = (uint8_t *)data;
    for (uint32_t v = 0; v < vertex_count; v++, vertex += stride) {
        for (uint32_t r = 0; r < run_count; r++) {
            uint8_t *p = vertex + runs[r].offset;
            uint32_t n = runs[r].units;
            switch (runs[r].kind) {
            case k_run_8in32_words:
                for (; n; n--, p += 4) store_u32(p, bswap32(load_u32(p)));
                break;
            case k_run_8in16_words:
                for (; n; n--, p += 4) {
                    const uint32_t w = load_u32(p);
                    store_u32(p, ((w >> 8) & 0x00ff00ffu) | ((w << 8) & 0xff00ff00u));
                }
                break;
            case k_run_16in32_words:
                for (; n; n--, p += 4) {
                    const uint32_t w = load_u32(p);
                    store_u32(p, (w >> 16) | (w << 16));
                }
                break;
            default: // k_run_8in16_half
                store_u16(p, bswap16(load_u16(p)));
                break;
            }
        }
    }
    return k_port_geometry_ok;
}

extern "C" void port_geometry_swap_indices(uint32_t index_size, uint32_t index_count, void *data)
{
    swap_units((uint8_t *)data, index_size * index_count, index_size == 4 ? 2u : 1u);
}
