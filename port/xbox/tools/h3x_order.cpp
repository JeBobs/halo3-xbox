// h3x_order.cpp: the console's own byte-order code (port/data) as a library for h3x_order.py, which puts a finished map
// in the console's order on the converting computer. Built with port/data's resource_swap.cpp and geometry_swap.cpp and
// the switches the console builds them with: -DPORT_XBOX=1 -DPORT_MS_ABI=
#include <stddef.h>
// (where the tags' private copies go, cache_swap.cpp privatize_shared_block: a place inside the tag section, on 16 bytes)
static void *copies_at;
#ifdef _WIN32
#define EXPORT extern "C" __declspec(dllexport)
extern "C" void *port_low4g_reserve_commit(size_t) { return copies_at; }
extern "C" void port_low4g_release(void *) {}
#else
#define EXPORT extern "C"
#include <sys/mman.h>
#define mmap(...) copies_at
#define munmap(...) 0
#endif
#include "../../data/cache_swap.cpp"
#include "../../data/resource_swap.h"

// The header (0x3000 bytes) and the tags to the console's order; the copies from free_at on. Returns the bytes they
// took, -1 if the tags did not convert.
EXPORT int h3o_tags(void *header, unsigned char *tags, unsigned int free_at, struct s_port_cache_swap_stats *stats)
{
    copies_at = tags + free_at;
    g_private_arenas = 0;       // (a map a process, or a check's second one: the arena's few bytes are not given back)
    port_cache_swap_header(header);
    if (!port_cache_swap_tags(header, tags, 1, stats))
        return -1;
    if (!g_private_arenas)
        return 0;
    return g_private_arenas->next ? -1 : (int)g_private_arenas->used;   // (a second arena would lie on the first)
}

// The header alone, for the one the file gets.
EXPORT void h3o_header(void *header)
{
    port_cache_swap_header(header);
}

// A page, by the header and tags h3o_tags converted (from_big_endian 0: back, for the check). 0: it did not convert.
EXPORT int h3o_page(const void *header, const void *tags, unsigned int index, void *page, unsigned int size,
    int from_big_endian, struct s_port_resource_swap_stats *stats)
{
    struct s_port_resource_zone_view view;
    return port_resource_zone_view_init(header, tags, &view) && port_resource_swap_page(&view, index, page, size, from_big_endian, stats);
}
