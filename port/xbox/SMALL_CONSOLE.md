# A console of 64 MB

What the main menu costs in memory, what was cut to make it load on a stock console, and how it was
measured. All figures are from the hidden rig (xemu, BIOS Complex 4627, `RIG_MEM=64`), 2026-11-30.
A level (Valhalla) does not fit yet; the last section says by how much.

## Which consoles this is about

`reserve_pool()` (port/xbox/src/nx_kernel.c) finds the pool one of three ways. Only the last is
"a console of 64 MB" here: the kernel reports 64 MB and the probe above it finds no memory, so the
pool is one contiguous block of the kernel's own free memory. That path sets `pool_small`, and
`xbox_memory_small()` is what every cut below asks. A 128 MB console, and the emulator set to
128 MB (whose kernel also reports 64), take the other paths and nothing below changes for them,
except the two items marked "all consoles". `HALO3_XBOX_SMALL=0` on the disc (halo3-xbox.txt)
runs a 64 MB console with the sizes of a larger one.

## Before: where 64 MB went (the main menu)

| | KB |
|---|---|
| the console | 65,536 |
| the kernel and what it holds before the title runs | 2,236 |
| the program's image | 23,408 |
| free at start-up | 39,892 |

The image: code 7,252, constants 420, initialized data 1,082, zeroed data 14,615 (the largest
pieces: Havok's pools 4,558, the network's session objects 1,403, System Link's sockets 1,302,
frame interpolation 733).

The game's pool, fixed blocks (the log's `pool:` lines, named with halo3.map):

| stage | block | KB | who |
|---|---|---|---|
| 1 | game state | 16,320 | game_state_allocate_buffer: header 64, region 1 2,048, region 2 1,856, shared region 4,096 and its two mirrors 8,192 |
| 1 | runtime state | 3,008 | shell_initialize |
| 1 | the shell's physical stage | 1,728 | shell_initialize |
| 1 | Xbox 360 command-buffer cache | 1,792 | c_rasterizer_xenon_memory::initialize |
| 1 | sound cache | 1,024 | sound_cache_new |
| 1 | Havok (shell) | 320 | shell_initialize |
| 1 | network: views, heap | 64 + 1,536 | network_memory_initialize |
| 1 | resource manager, loading screen | 64 + 64 + 64 | c_physical_memory_allocation::allocate, rasterizer_main_initialize_loading_resources |
| 1 | the renderer's region | 512 | render_initialize |
| 4 | "optional cache" (the map copy's buffer) | 1,344 | s_async_xoverlapped_memory::set_mode |
| 4 | network, shared | 64 + 704 | network_memory_shared_initialize |
| 4 | interface pool | 4,160 | user_interface_memory_initialize |
| 4 | online files | 320 | c_online_file_manager |
| 5 | the map's tags | 6,208 | scenario_tags_load |
| 5 | language pack | 64 + 192 | c_language_pack::load_data |
| | **fixed** | **39,552** | |
| 6 | the map's resources (page cache) | 11,636 + up to 856 | the converted menu's 11.36 MB, and the manager's own tables |

Outside the pool with the menu up: about 12 MB on a 64 MB console (13.5 with the 128 MB layout's
2 MB texture cache): three frame buffers 3,600 and the push buffer 512, the depth buffer 1,200,
the renderer's texture cache 512, the game's own Direct3D resources 2,046 (a 384x384 and a 512x512
texture, vertex and index buffers), thread stacks 2,200, the heap 1,400, drives, network and log
250.

So the menu wanted 23.4 (image) + 51.2 (pool) + 12 (outside) = 86.6 MB of the 63.3 the kernel
leaves: 23.3 MB too much. The first run at 64 MB stopped at stage 4 (the pool was 27,584 KB, its
first stage alone 26,496).

## After

| | KB |
|---|---|
| the program's image, committed | 17,656 |
| free at start-up | 45,640 |
| the pool | 35,008 (45,640 less the margin, in 64 KB) |
| fixed blocks | 25,728 |
| the page cache's block | what is left: 9,280; the cut-down menu needs 8,104 and the tables |
| left outside the pool | 10,632; about 1.1 MB of it free with the menu up |

### What was cut, and what each gave

The program's image (KB):

- **System Link's socket inboxes: 1,272, all consoles.** `g_lan` held sixteen sockets' inboxes
  (64 datagrams each). A socket's inbox is now allocated when the socket is first made
  (port/sdk/online/lan.c, PORT_XBOX only). On the console no socket is made today (the host side
  is stubs).
- **Frame interpolation's records: 732, all consoles.** Allocated at the first frame that
  interpolates or traces (port/xbox/override/extra/high_hz_interpolation.cpp). Interpolation is
  off on the console, so nothing is allocated.
- **Havok's runtime pool: 3,084, given back.** 450 pages of 8 KB inside the executable; the menu
  takes 6, a Valhalla game 70. A 64 MB console keeps 64: the pool starts with its last 386
  pages counted as taken (it takes small pages from the first up, large ones from the last down,
  and stops at 450 in all), its "how full" answers are of the 64, and the 386 untouched pages are
  returned to the kernel (below).
- **Havok's overflow pool: 668, given back.** 800 KB of zeroed data, empty with the menu up and
  in a Valhalla game; 128 KB are kept.

"Given back": the kernel commits a title's image page by page and takes pages back the same way
(XFreeSection does it for a section: NtFreeVirtualMemory, MEM_DECOMMIT). `xbox_release_pages`
does that for the whole pages inside a range, in `reserve_pool()` before the pool is measured,
so the pool gets them. The override that cuts a buffer names its untouched part
(`xbox_havok_small_range`). A touch of such a page is an access violation at its address.

The pool's fixed blocks, 39,552 -> 25,728 (KB saved):

- **Game state: 5,568.** One mirror of the shared region instead of two (4,096); the region and
  its mirror 3,375 KB each instead of 4,096 (1,280: 3,349 are in use, in the menu and in a
  Valhalla game alike); region 1 1,856 instead of 2,048 (192: 1,760 in use)
  (override/tu/blamlibxbox/game_state.cpp). With one mirror the render thread's hand-off is slow
  (notes/ONE_MIRROR_NOTES.md), so on such a console **the main thread draws**: the game's own
  single-threaded loop (main_loop -> c_rasterizer::dispose: the pass, the copy to the mirror, the
  frame), asked for by bit 1 of g_single_thread_request_flags. `HALO3_XBOX_MAIN_THREAD_DRAWS=1`
  tries it on any console, `=0` keeps the render thread. 36.5 ms a frame at the menu on the rig
  on a quiet afternoon; against 128 MB under the same load, below ("The menu at 64 MB against
  128 MB").
- **Interface pool: 3,072 in a game, 1,536 at the menus.** 1 MB instead of 4 in a game, 2.5 at the menus since
  2026-12-28 (the carnage report needs 1.5: "Glows, emblems and the game's keyboard"). It had held 51 KB at the menu
  and 661 KB in the Custom Games lobby. The 10 MB the shell asks of it at every main-menu map
  (user_interface_initialize_for_new_map: `g_gui_custom_bitmap_storage_data.buffer`) is not asked
  for on such a console (override/tu/interfacelibxbox/user_interface_memory.cpp): it is the Xbox
  360 D3DX's scratch for decoding a picture file, lent to the shell allocator hook while
  D3DXLoadSurfaceFromFileInMemory runs, and the port's decoder (port/sdk/d3d/d3dx_image.cpp) takes
  its memory from the heap and never reads it. The storage keeps buffer 0 as after a refusal, so
  nothing else changes: only the log's "THE UI'S MEMORY POOL IS FULL: bytes asked 00a00000" is
  gone (a larger console's 4 MB pool still refuses it and says so).
- **The shell's physical stage: 1,664.** 64 KB instead of 1,728: nothing had taken a byte of it,
  in the menu or in a Valhalla game. What does not fit is refused and logged.
- **Xbox 360 command-buffer cache: 1,728, and 704 of the runtime state.** The console's renderer
  draws the game's meshes itself; the cache had taken no request, in the menu or in a game. 64 KB
  and 4 KB are kept and both are marked full, so a draw that asked would be drawn uncached, the
  game's own path for a full cache.
- **Map copy buffer: 1,088.** 128 KB instead of 1 MB for the copy to the utility drive, and the
  pool it comes from to fit.

Outside the pool:

- **Two frame buffers instead of three: 1,200**, and **nxdk's text screen as the depth buffer:
  1,200** (port/xbox/src/nx_gpu.c; the 720p code's two modes, now also at 480 on such a console;
  `HALO3_XBOX_TWO_BUFFERS=0`, `HALO3_XBOX_SHARED_DEPTH=0` undo them). The text screen shows only
  before the game does and after a stop, when it is cleared first.
- **The tag conversion's working tables: 1 to 2 MB at one moment.** They are kept in the part of
  the pool nothing has taken yet while a map loads, not in the heap
  (port/data/cache_swap.cpp port_cache_swap_set_scratch, set by the override of cache_files.cpp).
  Before that the menu's tags failed to convert whenever the margin was under 10 MB.
- The margin: `XBOX_POOL_FREE_MARGIN_SMALL`, 10.375 MB (the larger consoles' stays 12).

The map (port/xbox/tools/h3x_resources.py, local/h3x/mainmenu.next.map): 11.36 -> 7.91 MB
necessary: the two emblem sheets at 32 a side, no data for bump maps, and **no Elite**: the
scenario's three Elite bipeds (mp_elite, dervish, elite_cheap) are not placed (`--unplace`) and
their models, animations and textures get no data (`--drop`). A placed biped is animated from
the map's first tick: with the data dropped and the bipeds still placed the menu stopped in
`c_channel_base::internal_apply_weighted_node_orientations`.

### The menu at 64 MB against 128 MB

The same cut-down menu (local/h3x/mainmenu.next.map) at both sizes, one run after another on the rig
(h3x-work/rig/menu_run.sh), 2026-11-30. Other agents' emulators shared the rig's four
processors, so the times swing with them: compare runs of one row's pair, not rows with each other.
"Steady" is from frame 600 on, after the menu's load (the renderer's line every 600 frames).

| | 64 MB | 128 MB | 128 MB drawing as 64 MB does |
|---|---|---|---|
| 19:28-19:45, load average 5 to 7 (r64c, r128c): ms a frame, steady | 148.6, 146.1, 147.8 | 178.4, 164.3 | |
| 18:00-18:40, load average 15 to 17 (r64b, r128a, r128m): ms a frame, steady | 411 | 345 | 405 |
| frames that waited for their buffer, of 600 (load 5 to 7; 15 to 17) | 4 to 8; 173 | 0 to 3; 1 | 102 |
| screen draws, of them without their texture, a 600-frame window | 11,400, 600 | 11,400, 600 | 11,400, 600 |
| mesh parts not drawn for want of a texture, a window | 4,610 to 5,187 | 3,915 to 5,379 | 4,750 |
| "THE UI'S MEMORY POOL IS FULL" | no | yes (the 10 MB scratch) | yes |

So with the rig less loaded the 64 MB menu is the faster of the two (about 147 ms a frame against
164 to 178), and under five emulators at once it was the slower (411 against 345, and 405 for the
128 MB layout drawing as 64 MB does: `HALO3_XBOX_MAIN_THREAD_DRAWS=1`, `HALO3_XBOX_TWO_BUFFERS=1`,
`HALO3_XBOX_SHARED_DEPTH=1`). With two buffers a frame waits for the previous one to leave the
screen, which on a starved host (the GPU is a thread of the emulator) is often; with the host less
busy it almost never happens. Pictures: r64b.png and r128m.png show the same moment of the menu's
camera path (both draw on the main thread), r128a.png a later one; r64c.png and r128c.png the
final program; e64b.1.png the menu at 64 MB on the way to Forge.

The sampling profiler (p64, p128: `HALO3_XBOX_PROFILE=60`, the same menu, under the heavy load)
says where the time goes. At both sizes the processor is never idle with the menu up (the kernel's
idle loop under 1% of a report), so a frame is as long as the work in it. At 64 MB the main thread
can run at 96 to 98% of the ticks and waits at 1 to 4%; 11% of its samples are the copy of the
shared state into the one mirror (memcpy from xbox_mirror_copy), 5% the push buffer waiting for
room (ensure_room), the rest the game's own work and the drawing. At 128 MB the main thread spends
32 to 38% of its samples copying into the two mirrors (it publishes at every pass of its loop),
while the render thread draws. That copy is why the smaller console can come out ahead. The halted
render thread of a 64 MB console takes no time (3 ms in a minute).

What is not drawn is the same at both sizes, and is the renderer's, not memory's: one screen draw
a frame without its texture (bitmap "no texture (Xbox 360 format 18287fb2, 160x120)", a picture the
game makes at run time in the heap, 8_8_8_8_AS_16_16_16_16), and the mesh parts whose material has
no diffuse map (render_mesh.cpp texture_state 1: self-illuminated and effect materials, the
"untextured: material ... reason 1" lines).

### What to watch

- The page cache's block is what the pool has left after the fixed blocks, and the cut-down menu
  fits it with about 300 KB to spare. A console whose kernel leaves less free at start-up than the
  rig's (10,472 pages) by more than that will show "THIS MAP DOES NOT FIT IN MEMORY YET".
- About 1.1 MB stays free outside the pool with the menu up. Everything made at run time through
  XPhysicalAlloc comes from there.
- The three region sizes and the runtime state's are close to what is in use (98, 109 and 114 KB
  to spare). The amounts in use were the same in the menu and in a Valhalla game.
- Not tried on a real 64 MB console. What the rig cannot show: the kernel's free memory there,
  and anything that depends on the processor's caches.

## A level on 64 MB: not yet

When a game starts, the pool's fourth stage is made again for the game (network shared 64 + 704,
the interface pool 1,088; no map copy buffer, no online files): 1,856 KB, so the fifth stage has
**16,320 KB** for the level's tags, the language pack (192 in a game) and the page cache's block
with the resource manager's tables (e64a.log: "16320 KB left in the stage" before the tags; the
pool is 35,008 KB). What the converted levels need (local/h3x, their reports):

| map | tags | resources necessary | together | short by |
|---|---|---|---|---|
| Valhalla, riverworld.next.map (crossplay cuts only) | 18,112 | 31,440 | 49,552 | about 34 MB |
| Epitaph, salvation.next.map (64 MB-only gameplay cuts) | 14,272 | 17,616 | 31,888 | 16.8 MB (tried) |
| Epitaph at the converter's measured floor (below) | 14,272 | 14,040 | 28,312 | about 13 MB |

(plus the resource manager's own tables and control data at the far end of the page cache's block:
1,176 KB with the menu, 1,060 KB with Epitaph.) Valhalla stops at its tags: "THIS MAP DOES NOT FIT
IN MEMORY YET. Its tags need 18 MB; the console has 15 MB left for them and the map's resources"
(xbox_tags_do_not_fit; f64.game.png). Epitaph was tried (h3x-work/rig/e64.sh, e64a.log,
e64a.3.png): its 14,272 KB of tags load, the language pack takes 192 KB, and the page cache's block
is the last 1,856 KB, of which the tables take 1,060 and the cache gets 796 KB against the 17,616
necessary: "THE PAGE CACHE COULD NOT BE SIZED", then "THIS MAP DOES NOT FIT IN MEMORY YET. Its
resources need 18 MB at once" (xbox_page_cache_check). Short by 16.8 MB, measured. (Its message
said "the console has 9 MB for them": the room it names was the largest block since start-up, the
menu's; it is now the current map's, nx_kernel.c xbox_pool_log, and says 1 MB: e64b.4.png.)

What it would take for Epitaph, every item for a console of 64 MB only, with what each would give
(estimates where not measured):

| item | gives | what it costs, what it needs |
|---|---|---|
| the game state's mirror (3,375 KB) made copy-on-write or dropped while the main thread draws | 3.3 MB | the renderer writes into its copy (nx_kernel.c xbox_mirror_copy's comment), so the mirror cannot simply be the primary: a write must go to a page of its own; page faults in the window, handled and resumed |
| the converter's floor for Epitaph (local/smallmap: `--geometry-strip all`, no objective game types) | 3.5 MB | geometry_sampling.cpp must read stripped level vertices; no CTF, Oddball or Assault on that map |
| the tag section rebuilt without what the console never reads (the Xbox 360 shaders' microcode next to the shader templates, 1.94 MB; the cache builder's padding, 1.53 MB) | up to 3.4 MB | a packer that moves every tag: those blocks carry raw addresses the swap tables do not describe (h3x_tagpack.py's head) |
| the tags of what the converter drops (Forge palettes, the weapons only custom options name, the Elite, the Monitor) | 1 to 3 MB (not measured) | the same packer |
| the sound cache (1 MB, stage 1) given back in a level with no sound | 1 MB | the cache is made once at start-up and kept for the menu's music |
| the interface pool at 512 KB in a game (the lobby needs 661 KB) | 0.5 MB | the pool is made again with each map's configuration: a size by configuration |
| the code: the link keeps whole objects; with function sections, the functions nothing references at the image's end and given back | 1 to 2 MB (not measured) | a change of the build for every console (code addresses move) |
| the zeroed data still zero with the menu up (network session objects 690, preferences 344, profiles 250 KB) | about 1 MB | an override per buffer, as for Havok's pools |
| the halted render thread's stack (400 KB) | 0.3 MB | the render thread draws until the main loop's first pass halts it |
| the resource manager's tables (1,060 KB for Epitaph) | not studied | what they are sized by is not known yet |
| 16-bit frame buffers | 0.6 to 1.2 MB | colour banding |

That is about 15 to 18 MB: Epitaph would need very nearly all of it, and Valhalla (34 MB short)
cannot get there this way. Also: Havok's runtime pool keeps 64 pages on such a console, and a
Valhalla game took 70 (128 MB rig, g128b.log): a level would need the cut eased a little.

## The hard disk as memory: a level at 64 MB, more room at 128 MB

Epitaph loads and plays at 64 MB (the rig, 2026-11-30 and 2026-12-01: h3x-work/paging/mg3.15.png, mg3.11.png). What it took:

- **the pager** (port/xbox/src/nx_pager.c): processor-only memory on the hard disk, in a swap file, with a few
  megabytes of memory for the pages in use: a level's tags (Epitaph's 14,272 KB; a console of 64 MB only), and four
  blocks moved out of the pool into an area of addresses below its window: the runtime state (2,304 KB), the network's
  heap (1,536), the network's shared world (704, made again with each map) and a game's interface pool (1,088 on 64 MB,
  4,160 on 128; the main menu's stays). Moving a block out moves every block after it down, so the page cache gets its
  room. `HALO3_XBOX_PAGED_BLOCKS`: "auto" moves all four on a console of 64 MB and the runtime state and the interface
  pool on a larger one (the network's two stay in memory there until a network game has been measured); "1" all four
  on every console; "0" none;
- **the unused blocks cut on every console** (`xbox_memory_trimmed`, `HALO3_XBOX_TRIM_UNUSED=0` for 64 MB only as
  before): the Xbox 360's command-buffer cache with its part of the runtime state, and the shell's physical stage;
- **the sound cache** at 64 KB instead of 1 MB on a console of 64 MB (xbox_sound_cache.cpp, `sound_cache_pages`): the
  sounds themselves are in the map's bank ("Sound", below).

At 128 MB (the rig's layout: the emulator's upper memory), Valhalla in Forge with the scripted play, 2026-12-01
(h3x-work/paging/v1.log, v0.log, v1.11.png):

| the page cache's block (stage 6) at 128 MB, KB | before (`HALO3_XBOX_PAGED_BLOCKS=0 HALO3_XBOX_TRIM_UNUSED=0`, v0) | the blocks moved and the cuts (v1) |
|---|---|---|
| the main menu | 48,448 | 57,088 (+8,640) |
| Valhalla | 38,272 | 46,912 (+8,640) |

The +8,640 KB: the runtime state 2,304, the network's heap 1,536 and shared world 704 moved, and the cuts 4,096 (the
command-buffer cache with its part of the runtime state, the shell's physical stage). A game's interface pool,
4,160 KB at 128 MB, did not fit the block area then (8 MB: "stays in the pool: the block area is full"); the area is
12 MB now, which makes Valhalla's block 51,072 KB with all four moved. The pager's memory there is 1 MB of the low
64 MB of its own (`HALO3_XBOX_BLOCK_MEMORY_KB`, 1024): 366 faults in the main menu's 22 minutes (the runtime state's
start), 17 around Valhalla's load, then 1 in 206 s of play; the frame times were those of the same run without it
(195 to 480 ms on the loaded rig in both: TCG). Not tested: a network game. The network's heap and shared world are
what a network game uses, and with 1 MB of memory for every moved block's pages they might be read often there; so at
128 MB `HALO3_XBOX_PAGED_BLOCKS` "auto" now moves the runtime state and the interface pool only (Valhalla's block
48,832 KB, +10,560), "1" all four (51,072, +12,800), "0" none. The tags are not paged at 128 MB (the census put that
at about 12 MB more for about 0.1 reads a second, which the texture room may want later); `HALO3_XBOX_TAG_PAGING`
does nothing there.

| a game at 64 MB, KB | before | now |
|---|---|---|
| the pool's last stages (tags, language pack, page cache) | 16,320 | 22,912 of addresses, of which the pager's memory 3,072 |
| Epitaph's tags | 14,272 in memory | on the disk, in the pager's memory |
| the page cache's block | 1,856 | 19,584 |
| Epitaph's page cache: necessary, held | 17,616, refused | 17,616, held (with the manager's tables, about 1,060, about 900 KB to spare) |

Valhalla is still about 13 MB short (22,912 KB of room against its necessary resources' 31,440, the manager's tables,
the language pack and the pager's memory), and its 18,112 KB of tags are more than the room for their load (below):
it needs the converter.

### What was measured first (the page census)

`HALO3_XBOX_PAGE_CENSUS=<ms>` samples the page table entries' accessed and dirty bits of five ranges (the map's tags,
the program's code in the kernel's page tables, the page cache's block less its last 8 MB, those 8 MB, and the pool
below the block), clearing them each sample, and logs every ten seconds the pages touched in one sample, in the ten
seconds, for the first time, ever, the pages written, how many pages a least-recently-used memory of 0.5 ... 12 MB
would have read back (from each touch's reuse distance at the sample's grain: pages touched in the same sample count
as more recent, so the reads are an upper bound), and for ranges of 8 MB and more each megabyte's pages touched. The
play: Forge, the scripted controller walking, turning, firing, switching weapons, jumping, throwing, meleeing and
picking up, again every minute (`HALO3_XBOX_INPUT_SCRIPT2`, `HALO3_XBOX_INPUT_REPEAT`: the rig's input script got a
second setting and repeats for this; that change is the rig's only, apply_paging.py --rig-input). At 128 MB, where
both levels load. The rig's guest clock ran at about 0.4 of the wall clock under load; the seconds here are the
guest's. Logs in h3x-work/paging: cv1.log (Valhalla), ce2.log (Epitaph, ten minutes), ce3.log (Epitaph,
each megabyte of the pool), ce1.log (the main menu at 250 ms samples); census_sum.py sums one.

| a game at 128 MB | Valhalla | Epitaph | the main menu |
|---|---|---|---|
| tags, KB | 18,112 | 14,272 | 6,208 |
| tags touched in a second / in ten seconds (average, most) | 1,855 / 2,482, 2,972 | 1,560 / 2,171, 2,620 | 823 / 961 (250 ms samples) |
| tags touched ever after the load | | 4,556 in ten minutes | 1,588 |
| tag pages written (distinct, ever) | | 524 | 180 |
| reads a second at 2, 3, 4 MB of tag memory (upper bound) | 135, 3.4, 1.0 | 17, 0.7, 0.2 | 0 at 2 MB |
| the program's code, 7,264 KB: in ten seconds, ever | 3,966, 4,764 | 3,944, 4,608 | 3,260, 4,332 |
| the page cache's block: the processor's touches in ten seconds | 1,617 | 742 | 212 |

The pool below the page cache, each megabyte, in an Epitaph game (ce3.log): the game state's header and first two
regions about 350 KB a ten seconds (2.4 MB ever of 3.9); its shared region and mirrors all of them (at 128 MB the copy
to the two mirrors is whole); the runtime state 0.5 to 0.7 MB a ten seconds (0.7 ever of 3 MB); the shell's stage,
the command-buffer cache, the sound cache and the network's heap nothing; the network's shared world and the
interface pool (4 MB there) almost nothing in a game. The manager's tables at the page cache's far end: about 160 KB
a ten seconds, 750 ever.

So the tags and those blocks are what the pager takes. The code (4 to 4.7 MB of 7.3 run) and the game state's regions
could follow (below).

### How it works

- The window (nx_kernel.c reserve_pool): 24 MB more addresses than memory at the window's top (40 MB with the page
  cache split, below), where every map's tags are prelinked, and a 12 MB block area below the window's start (page
  directory entries of its own, outside the pool the game knows; 8 MB at first, which the 128 MB console's interface
  pool did not fit). From the window's start each page is the pool's memory page at the same offset (the bottom); at the
  top are the tags' pages; between them a hole that is never present. After each map's tags the override of
  cache_files.cpp takes the hole out of the stage as one more block (the filler, "flags 4, stage 5" in the pool's log),
  so the language pack and the page cache come from the bottom, memory.
- The frames: the pool's last pages, counted from its end. The first `HALO3_XBOX_BLOCK_MEMORY_KB` (256) are the
  blocks' always; the others hold a map's tags while they load (all of them, in one run for the read), and for good
  when they are not paged (the main menu); once a map's tags are paged the frames are `HALO3_XBOX_TAG_MEMORY_KB` (3072)
  in all, shared by the tags and the blocks.
- A map's tags, in three steps: placed (every tag page in memory for the load: the tags must fit the pool's room past
  its fixed blocks, else "THIS MAP DOES NOT FIT"); converted (read, in the processor's order, written whole to the swap
  file, the frames down to the tag memory, the rest back to the bottom); in play.
- The blocks: the override of physical_memory_map.cpp asks `xbox_pager_relocate` at each block; the pager takes the
  network's heap and shared world by their callers (network_memory_initialize, network_memory_shared_initialize), the
  runtime state and a game's interface pool when their owners announce them (shell_xenon.cpp, user_interface_memory.cpp:
  `xbox_pager_announce`). A block's pages start absent and come in as zeros; one made again (a map's) gets the same
  addresses, wiped. `HALO3_XBOX_PAGED_BLOCKS=0` keeps all four in the pool, `HALO3_XBOX_PAGED_RUNTIME=0` the runtime
  state alone.
- The swap file: `<utility drive>:\halo3x.swp` (Z: or Y:, beside the game's folder, which the game empties), 36 MB
  (60 MB with the split), unbuffered: the block area's pages first, then the tags' (with the split, from 8 MB below
  the extra addresses: the page cache's part of the hole). Epitaph's 14 MB of tags went there in 1 to 3 s on the rig.
  It holds nothing across a start: which of its pages are good is a table in memory, empty at each start (and the
  tags' and the page cache's part emptied at each map), so a page is read from it only after this run wrote it there;
  before that it comes in as zeros (a block) or is written first (a map's tags). A console switched off in the middle
  leaves a file whose contents are never read again; the next start opens it as it is (OPEN_ALWAYS) or makes it anew.
  Nothing in it needs a flush.
- The fault: the IDT's page fault gate is ours, in front of the kernel's (installed with the first block, at the
  shell's start; the kernel's put back by a shutdown notification). A fault from the block area to the window's end
  goes to the C side, which takes a page of the blocks or the tags on the faulting thread with interrupts on, as the NT
  kernel reads a page: up to `HALO3_XBOX_TAG_READ_KB` (32) of absent pages from the faulting one on in one read, each
  into a frame, the faulting one's entry made, the instruction run again. A frame comes free, or from the page
  unused for the most frames of the game; a page whose dirty bit is set is written back first. Every other fault goes to the
  kernel unchanged, as does one where the thread cannot wait (interrupts off, an IRQL above APC level) and any touch of
  the hole (with a line saying so, then the crash report).
- Why the IDT and not the exception handlers: an access violation goes down the thread's chain of handler frames
  innermost first, and the game's own filters and the kernel's frames inside its calls see it before the console
  layer's (nx_crash.c); the gate sees every fault first, in any code, and costs no dispatch.
- Alignment: nothing here moves data within a page. A moved block's new base is on 64 KB (its size is rounded up to
  64 KB and the block area starts on a page directory entry), the page cache's pages sit at the buffer's start plus a
  multiple of its page size (4 KB and up, split or not), the tags keep their prelinked addresses, and the window's
  extra addresses move the pool by whole megabytes. So every block and page keeps the low four bits it had (an SSE
  access that relied on 16-byte alignment sees the same alignment). A general protection fault from such an access
  inside the pager's range is the kernel's, not the pager's (the gate passes on every fault whose page is present).
- `xbox_pool_physical_address` answers 0 for a page that is not present, which the renderer refuses
  (xr_physical_run), instead of the GPU being given physical 0.
- `HALO3_XBOX_TAG_PAGING`: "auto" (the default) pages every map's tags; "0" none of this, with the pool exactly as
  before. (Until 2026-12-29 "auto" left the main menu's in memory. A console whose BIOS, kernel 1.0.8008.135, leaves the
  game 1,256 KB less than ours then stopped at "THIS MAP DOES NOT FIT IN MEMORY YET" in the menu: 10,816 KB of the
  11,264 it needs. Paged, the menu has about 6 MB to spare on the emulator, which has less still.)
- A line every ten seconds with faults in them (from a thread of its own, never from a fault): "pager: N faults in
  the last T s, B of them blocks' (R ms reading, the longest L us; A pages more read ahead), W written back; ...".
- cr0's write protection bit is set on the console's kernel (the gate's line prints cr0): a read-only page stops this
  program's own writes, which a copy-on-write game state mirror would need.

### What it did at 64 MB

The rig at 64 MB, 2026-11-30, the host loaded (load average 3 to 15: other agents' emulators); logs and pictures in
h3x-work/paging:

- The main menu with its tags paged too (`HALO3_XBOX_TAG_PAGING=all`, 2 MB of frames; tm1.log, tm1.9.png): its load
  took 447 faults in 10 s (2 ms a read on average, the longest 43 ms), then one in two minutes; 158 to 218 ms a
  frame, as the same menu without paging under a similar load. Its page cache's block grew from 9,280 to 13,440 KB.
- The main menu as it is by default (tags in memory, the blocks moved out; e4.log): its block is 14,464 KB (9,280
  before), the blocks' pages took 475 faults in 22 minutes of the menu, almost all of them the runtime state's start.
- Epitaph (e4.log; the pictures of that run are gone, mg3.log and mg3.15.png are the same build a day later): loaded and played for 25 minutes of the scripted play (470 presses) with no
  fault of the program's. Its tags went to the swap file in 2.9 s; the stage's last block was 19,584 KB and held the
  17,616 KB the page cache needs. The level's load after the tags: about 1,900 faults in two minutes (57 s of reading
  on the rig: its emulated disk took 30 ms a read under the load). In play: 3.6 faults a second (5% of them the
  blocks'), 11% of the time reading, about 1,000 pages written back in 22 minutes, the longest stall 1.4 s;
  800 ms a frame against about 500 at 128 MB on the same host an hour earlier (both slow: TCG and the load).
- Not tried on a real console. Its disk answers a random read in about 10 to 15 ms (the rig's took 30 to 45 under
  load), so a level's load would gain 20 to 30 s and play would read about 4 to 5% of the time.
- Room left with Epitaph: about 900 KB in the page cache's block (19,584 less 17,616 and the manager's tables). It
  is kept for the sound coming back (music streamed, a few sounds: about 256 to 512 KB) and is not given to the
  pager's frames.

### The page cache split by its readers (built 2026-12-01; first runs below)

The page cache holds two kinds of pages. The converter (h3x_resources.py) already puts one resource type on a page,
so every page is one or the other:

| class | resource types | Valhalla | Epitaph | the main menu |
|---|---|---|---|---|
| the GPU's (read in place: vertex and index buffers, textures) | render_geometry_api_resource_definition (mode, sbsp, sLdT, pmdf), bitmap_texture_interop_resource, bitmap_texture_interleaved_interop_resource | 19,598 KB | 9,601 | 6,219 |
| the processor's only | model_animation_tag_resource (jmad), structure_bsp_tag_resources (collision, Havok's data) | 11,593 | 7,892 | 1,764 |

(the required pages of the converted maps, KB; h3x-work/paging/class_sums.py). A processor-only page can
live where a tag lives: on the disk, in the pager's frames. Then the pool's memory is for the GPU's pages alone, and
Valhalla's 31 MB of page cache need 19.6 MB of memory instead.

- **One virtual buffer.** The page cache keeps its one buffer (its lruv cache numbers pages from the buffer's start;
  every address in the game is the buffer plus a page number). The buffer grows past the pool's memory into the hole
  below the tags: the filler goes, so the stage's last block (the manager's, "flags a, stage 6") runs from the
  bottom's free memory to the tags: [memory][the pager's][memory]. `PAGER_EXTRA` is 40 MB with the split (Valhalla's
  hole is then 25 MB; the swap file 60 MB). The block's top stays memory (`HALO3_XBOX_SPLIT_TABLES_KB`, 1024: the
  bottom's last pages mapped there instead): the manager keeps its tables at the block's far end, and among them is its
  128 KB "decompression buffer", which the disk reads compressed pages into straight (the files are opened unbuffered)
  and which cannot take a page fault. The summary line after each load says how much of that memory the tables touched
  and whether any of them reached the pager's part.
- **Backing given per block at placement, by class.** `allocate_page_storage` asks the page's class (below):
  - a GPU page is placed only in the memory part: a copy of `lruv_cache_find_hole` limited to a range of pages
    (`lruv_block_new_in`, the hole search and its evictions confined to [0, memory pages)). The pool at 64 MB is one
    run of physical memory, so any span of the memory part is one run: the "run allocator" is the lruv's own hole
    search, and its waste is the lruv's holes. If no room is found after the evictions the page is not placed (the
    game asks again later, as it does when the cache is full) and a line says so: never a silent fallback into the
    addresses-only part;
  - a processor page goes to the addresses-only part first (the pager: zeros at first, then the swap file), else
    anywhere: memory is fine for it;
  - a second guard: `xbox_pool_physical_address` answers 0 for every address of the addresses-only part, present or
    not (a frame is lent, not given), with a line the first time for each page, so a GPU resource on a processor page
    is refused loudly by the renderer (xr_physical_run) instead of drawn from a frame the clock takes back.
- **Classes are written down, and checked.** The converter marks each processor page in its page record (flags bit
  0x80; bit 0 is the hashes'; that no other bit of the byte is read by the runtime's element set is still to be
  confirmed, else the mark goes into a table of its own after the header), refuses to write a page mixing classes
  and orders the processor pages last in the file (a bulk read into a window then fills the window's memory part with
  the GPU's pages first). At a map's load the console works each page's class out again from the resources on it
  (`port_resource_zone_view`, which the byte swap already walks: page -> segments -> resources -> type), and refuses
  the map, naming the page and the resource, when a marked page holds a GPU type. An unmarked map (an older
  conversion) has every page in the GPU's class and loads as today.
- **Moves.** The game moves blocks only down (`tag_resource_page_table_compact_pages`) and calls `prepare_for_move`
  first; a GPU page stays in the memory part (down is still memory), a processor page may move from the hole into
  memory (the pager's pages are read by the memmove, faulting in). A GPU page moved is what happens today already;
  where the game compacts with its resource lock taken for writing (`revoke_active_access_cache`,
  tag_resource_cache_new_handle_space_demand) no draw being built points at the old place. Not known: whether a
  frame already sent (the renderer runs at most one frame ahead: xr_core.c) can still read the old place while the
  game moves a page; that is so today without the split, which adds no move of a GPU page that does not happen today.
  A wait for the renderer's last fence before such a move would close it; it needs the renderer's fence readable from
  the game's thread (xr_fence_passed reads it; xr_fence_wait pushes to the ring and is the render thread's only).
- **The switch.** `HALO3_XBOX_PAGE_CACHE_SPLIT`: "auto" (the default) splits on a console of 64 MB; "0" never
  (the page cache in memory, as today); "1" forces it. At 128 MB the addresses-only part is backed by the kernel's
  upper single pages (NtAllocateVirtualMemory, scattered: the processor does not need runs), which leaves the pool's
  runs to the GPU's pages: the room for larger textures. That step comes after 64 MB.
- **Never quiet.** The game goes on without a page it could not place (it reported "the required pages are
  loaded" with one of 73 KB missing, and drew on), so every page of the GPU's the split refuses is counted, and the
  first 16 get a line naming the page, its size, the resource and its tag (the name read from the map file's table of
  tag names). The memory report (BACK and both sticks) and the "does not fit" report say "N pages for the graphics
  chip did not fit: the largest X KB, the largest free run of memory then Y KB". One refused while a map's required
  pages load stops the game on the "does not fit" report: the map does not fit.
- **No compaction with room to spare.** The game compacts its page cache (tag_resource_page_table_compact_pages:
  every block moved down over the holes, after `prepare_for_move`, which releases the resources' page references).
  With the split's buffer, larger than its pages, it had holes to close, moved animation pages from the pager's part
  down into memory, and the animation code read a page's old place afterwards, by then another page's: crashes in
  c_channel_base::internal_apply_weighted_node_orientations (from c_animation_manager::get_node_orientations), Epitaph
  30 s into a game (s1b.log: the data pointer bcf0f010, in the pager's part, the page moved just before) and
  Valhalla two minutes in (s3.log). Which code keeps the old address across the move is not found yet: something
  above the resource's published address (the animation manager's channels hold the graph between ticks). So no
  compaction moves anything while the cache's buffer is larger than its pages need (always with the split; at 128 MB
  whenever the cache is sized above "necessary"). Without the split, a map's cache is sized to exactly what it needs
  (Epitaph and Valhalla, 64 and 128 MB: "the page cache holds" equals "bytes necessary"), its load leaves no holes and
  nothing moves; pages leave it only when the game drops them (a new zone set), and only then does it compact, as
  before. A campaign's zone switches do exactly that: the hazard is the same there, with or without this work.
- **Largest first.** When a load runs with the split on, the pages it reads are given their places before any read,
  largest first, while the memory is empty: a part needs one run (Valhalla's faux lightmap is one of 3,801 KB).
- **After each load a line** (`page cache split: memory ...`): the memory part, the GPU's and the processor's pages
  in it, its free pages and largest free run, the pager's part and the processor's pages there, any GPU page in the
  pager's part (always 0), the refusals, the pager's memory, the cache's buffer, the tables' memory and how much of
  it the manager touched (776 KB for Epitaph, 712 for Valhalla: hence 1,024 kept, not 1,536).

What Valhalla at 64 MB needs (first runs, 2026-12-01, h3x-work/paging/s1.log, s2.log): the memory part is
18,048 KB with 1,536 KB of tables' memory (about 18,560 KB with 1,024), and Valhalla as the team converts it has
19,598 KB of GPU pages: the page refused was the faux lightmap, 3,801 KB, with 2,096 KB free. The animations and
collision (11,684 KB) all went to the pager's part. So a console of 64 MB gets a Valhalla converted for it, with these
left out (KB of required pages):

| left out on a 64 MB Valhalla (h3x-work/paging/convert64.sh) | KB (the GPU's) | what the 64 MB player loses |
|---|---|---|
| the vehicles in Valhalla's palette that its scenario never places (h3place.py: Scorpion, Hornet, Ghost, Chopper; the Wraith is placed twice and stays) | 2,089 (855, 499, 312, 423) | Forge cannot place them |
| the weapons only Forge places there: the needler (in its palette, never placed), the sentinel beam and the beam rifle (not in its palette at all) | 510 (208, 168, 134) | Forge cannot place them; a custom game that hands them out (random starting weapons) is not for a 64 MB console |
| the Wraith's anti-air turret (objects\vehicles\wraith\turrets\anti_air): only the Wraith's variant 1 carries it, and both Wraiths Valhalla places, and Forge's, are variant 0 (mortar and anti-infantry; vehicle_variants.py, model_variants.py) | 248 | nothing a game on Valhalla shows |
| next, when its pictures show it changes nothing: the vertex streams and light words the console's renderer never reads (the campaign agent's `--geometry-strip all --geometry-light-words 0,1`, with its geometry_sampling.cpp and render_mesh.cpp changes; measured on its Valhalla: geometry 12.65 -> 11.17 MB) | about 1,500 | nothing, if the picture is unchanged |

Such a map is not for cross-play games that use those objects (a 64 MB console cannot show them); the default game
types are unchanged. Not taken (2026-12-01): the snow layer of the terrain (the texture agent's), the start menu's
sheets at half size (the UI agent's HUD work needs them).

### Not done

- A map whose tags are larger than the pool's room past its fixed blocks (Valhalla's 18,112 KB) is refused at its
  tags: their load needs every page in memory once. Reading them in pieces straight to the swap file and converting
  them through the pager would load them, at the cost of the conversion's faults.
- The program's code is not paged. Only the game's own objects could be (the link puts them first, up to zutil.cpp):
  the console layer's and nxdk's code runs at raised IRQL (USB, network and sound DPCs), where a fault cannot wait.
  Its frames could only stand in for the pager's: the code's pages are not next to the pool.
- The game state's first two regions (3.7 MB, about 350 KB of them touched a ten seconds) could be moved out too, but
  saved games are read into and written from them by the disk drivers, which do not take a page fault.

## The hard disk as memory: a level at 64 MB, more room at 128 MB

Epitaph loads and plays at 64 MB (the rig, 2026-11-30: h3x-work/paging/e4.7.png). What it took:

- **the pager** (port/xbox/src/nx_pager.c): processor-only memory on the hard disk, in a swap file, with a few
  megabytes of memory for the pages in use: a level's tags (Epitaph's 14,272 KB; a console of 64 MB only), and four
  blocks moved out of the pool into an area of addresses below its window: the runtime state (2,304 KB), the network's
  heap (1,536), the network's shared world (704, made again with each map) and a game's interface pool (1,088 on 64 MB,
  4,160 on 128; the main menu's stays). Moving a block out moves every block after it down, so the page cache gets its
  room. The blocks are moved on every console (`HALO3_XBOX_PAGED_BLOCKS`, "auto"; "0" keeps them in the pool);
- **the unused blocks cut on every console** (`xbox_memory_trimmed`, `HALO3_XBOX_TRIM_UNUSED=0` for 64 MB only as
  before): the Xbox 360's command-buffer cache with its part of the runtime state, and the shell's physical stage;
- **the sound cache** at 64 KB instead of 1 MB on a console of 64 MB (xbox_sound_cache.cpp, `sound_cache_pages`): the
  sounds themselves are in the map's bank ("Sound", below).

LARGE_CONSOLE

| a game at 64 MB, KB | before | now |
|---|---|---|
| the pool's last stages (tags, language pack, page cache) | 16,320 | 22,912 of addresses, of which the pager's memory 3,072 |
| Epitaph's tags | 14,272 in memory | on the disk, in the pager's memory |
| the page cache's block | 1,856 | 19,584 |
| Epitaph's page cache: necessary, held | 17,616, refused | 17,616, held (with the manager's tables, about 1,060, about 900 KB to spare) |

Valhalla is still about 13 MB short (22,912 KB of room against its necessary resources' 31,440, the manager's tables,
the language pack and the pager's memory), and its 18,112 KB of tags are more than the room for their load (below):
it needs the converter.

### What was measured first (the page census)

`HALO3_XBOX_PAGE_CENSUS=<ms>` samples the page table entries' accessed and dirty bits of five ranges (the map's tags,
the program's code in the kernel's page tables, the page cache's block less its last 8 MB, those 8 MB, and the pool
below the block), clearing them each sample, and logs every ten seconds the pages touched in one sample, in the ten
seconds, for the first time, ever, the pages written, how many pages a least-recently-used memory of 0.5 ... 12 MB
would have read back (from each touch's reuse distance at the sample's grain: pages touched in the same sample count
as more recent, so the reads are an upper bound), and for ranges of 8 MB and more each megabyte's pages touched. The
play: Forge, the scripted controller walking, turning, firing, switching weapons, jumping, throwing, meleeing and
picking up, again every minute (`HALO3_XBOX_INPUT_SCRIPT2`, `HALO3_XBOX_INPUT_REPEAT`: the rig's input script got a
second setting and repeats for this; that change is the rig's only, apply_paging.py --rig-input). At 128 MB, where
both levels load. The rig's guest clock ran at about 0.4 of the wall clock under load; the seconds here are the
guest's. Logs in h3x-work/paging: cv1.log (Valhalla), ce2.log (Epitaph, ten minutes), ce3.log (Epitaph,
each megabyte of the pool), ce1.log (the main menu at 250 ms samples); census_sum.py sums one.

| a game at 128 MB | Valhalla | Epitaph | the main menu |
|---|---|---|---|
| tags, KB | 18,112 | 14,272 | 6,208 |
| tags touched in a second / in ten seconds (average, most) | 1,855 / 2,482, 2,972 | 1,560 / 2,171, 2,620 | 823 / 961 (250 ms samples) |
| tags touched ever after the load | | 4,556 in ten minutes | 1,588 |
| tag pages written (distinct, ever) | | 524 | 180 |
| reads a second at 2, 3, 4 MB of tag memory (upper bound) | 135, 3.4, 1.0 | 17, 0.7, 0.2 | 0 at 2 MB |
| the program's code, 7,264 KB: in ten seconds, ever | 3,966, 4,764 | 3,944, 4,608 | 3,260, 4,332 |
| the page cache's block: the processor's touches in ten seconds | 1,617 | 742 | 212 |

The pool below the page cache, each megabyte, in an Epitaph game (ce3.log): the game state's header and first two
regions about 350 KB a ten seconds (2.4 MB ever of 3.9); its shared region and mirrors all of them (at 128 MB the copy
to the two mirrors is whole); the runtime state 0.5 to 0.7 MB a ten seconds (0.7 ever of 3 MB); the shell's stage,
the command-buffer cache, the sound cache and the network's heap nothing; the network's shared world and the
interface pool (4 MB there) almost nothing in a game. The manager's tables at the page cache's far end: about 160 KB
a ten seconds, 750 ever.

So the tags and those blocks are what the pager takes. The code (4 to 4.7 MB of 7.3 run) and the game state's regions
could follow (below).

### How it works

- The window (nx_kernel.c reserve_pool): 24 MB more addresses than memory at the window's top, where every map's tags
  are prelinked, and an 8 MB block area below the window's start (a page directory entry of its own, outside the pool
  the game knows). From the window's start each page is the pool's memory page at the same offset (the bottom); at the
  top are the tags' pages; between them a hole that is never present. After each map's tags the override of
  cache_files.cpp takes the hole out of the stage as one more block (the filler, "flags 4, stage 5" in the pool's log),
  so the language pack and the page cache come from the bottom, memory.
- The frames: the pool's last pages, counted from its end. The first `HALO3_XBOX_BLOCK_MEMORY_KB` (256) are the
  blocks' always; the others hold a map's tags while they load (all of them, in one run for the read), and for good
  when they are not paged (the main menu); once a map's tags are paged the frames are `HALO3_XBOX_TAG_MEMORY_KB` (3072)
  in all, shared by the tags and the blocks.
- A map's tags, in three steps: placed (every tag page in memory for the load: the tags must fit the pool's room past
  its fixed blocks, else "THIS MAP DOES NOT FIT"); converted (read, in the processor's order, written whole to the swap
  file, the frames down to the tag memory, the rest back to the bottom); in play.
- The blocks: the override of physical_memory_map.cpp asks `xbox_pager_relocate` at each block; the pager takes the
  network's heap and shared world by their callers (network_memory_initialize, network_memory_shared_initialize), the
  runtime state and a game's interface pool when their owners announce them (shell_xenon.cpp, user_interface_memory.cpp:
  `xbox_pager_announce`). A block's pages start absent and come in as zeros; one made again (a map's) gets the same
  addresses, wiped. `HALO3_XBOX_PAGED_BLOCKS=0` keeps all four in the pool, `HALO3_XBOX_PAGED_RUNTIME=0` the runtime
  state alone.
- The swap file: `<utility drive>:\halo3x.swp` (Z: or Y:, beside the game's folder, which the game empties), 32 MB,
  unbuffered: the block area's pages first, then the tags'. Epitaph's 14 MB of tags went there in 1 to 3 s on the rig.
- The fault: the IDT's page fault gate is ours, in front of the kernel's (installed with the first block, at the
  shell's start; the kernel's put back by a shutdown notification). A fault from the block area to the window's end
  goes to the C side, which takes a page of the blocks or the tags on the faulting thread with interrupts on, as the NT
  kernel reads a page: up to `HALO3_XBOX_TAG_READ_KB` (32) of absent pages from the faulting one on in one read, each
  into a frame, the faulting one's entry made, the instruction run again. A frame comes free, or from the page
  unused for the most frames of the game; a page whose dirty bit is set is written back first. Every other fault goes to the
  kernel unchanged, as does one where the thread cannot wait (interrupts off, an IRQL above APC level) and any touch of
  the hole (with a line saying so, then the crash report).
- Why the IDT and not the exception handlers: an access violation goes down the thread's chain of handler frames
  innermost first, and the game's own filters and the kernel's frames inside its calls see it before the console
  layer's (nx_crash.c); the gate sees every fault first, in any code, and costs no dispatch.
- `xbox_pool_physical_address` answers 0 for a page that is not present, which the renderer refuses
  (xr_physical_run), instead of the GPU being given physical 0.
- `HALO3_XBOX_TAG_PAGING`: "auto" (the default) pages every map's tags; "0" none of this, with the pool exactly as
  before. (Until 2026-12-29 "auto" left the main menu's in memory. A console whose BIOS, kernel 1.0.8008.135, leaves the
  game 1,256 KB less than ours then stopped at "THIS MAP DOES NOT FIT IN MEMORY YET" in the menu: 10,816 KB of the
  11,264 it needs. Paged, the menu has about 6 MB to spare on the emulator, which has less still.)
- A line every ten seconds with faults in them (from a thread of its own, never from a fault): "pager: N faults in
  the last T s, B of them blocks' (R ms reading, the longest L us; A pages more read ahead), W written back; ...".
- cr0's write protection bit is set on the console's kernel (the gate's line prints cr0): a read-only page stops this
  program's own writes, which a copy-on-write game state mirror would need.

### What it did at 64 MB

The rig at 64 MB, 2026-11-30, the host loaded (load average 3 to 15: other agents' emulators); logs and pictures in
h3x-work/paging:

- The main menu with its tags paged too (`HALO3_XBOX_TAG_PAGING=all`, 2 MB of frames; tm1.log, tm1.9.png): its load
  took 447 faults in 10 s (2 ms a read on average, the longest 43 ms), then one in two minutes; 158 to 218 ms a
  frame, as the same menu without paging under a similar load. Its page cache's block grew from 9,280 to 13,440 KB.
- The main menu as it is by default (tags in memory, the blocks moved out; e4.log): its block is 14,464 KB (9,280
  before), the blocks' pages took 475 faults in 22 minutes of the menu, almost all of them the runtime state's start.
- Epitaph (e4.log, e4.7.png, e4.25.png): loaded and played for 25 minutes of the scripted play (470 presses) with no
  fault of the program's. Its tags went to the swap file in 2.9 s; the stage's last block was 19,584 KB and held the
  17,616 KB the page cache needs. The level's load after the tags: about 1,900 faults in two minutes (57 s of reading
  on the rig: its emulated disk took 30 ms a read under the load). In play: 3.6 faults a second (5% of them the
  blocks'), 11% of the time reading, about 1,000 pages written back in 22 minutes, the longest stall 1.4 s;
  800 ms a frame against about 500 at 128 MB on the same host an hour earlier (both slow: TCG and the load).
- Not tried on a real console. Its disk answers a random read in about 10 to 15 ms (the rig's took 30 to 45 under
  load), so a level's load would gain 20 to 30 s and play would read about 4 to 5% of the time.
- Room left with Epitaph: about 900 KB in the page cache's block (19,584 less 17,616 and the manager's tables). It
  is kept for the sound coming back (music streamed, a few sounds: about 256 to 512 KB) and is not given to the
  pager's frames.

### Next: the page cache split by its readers (the design; not built yet)

The page cache holds two kinds of pages. The converter (h3x_resources.py) already puts one resource type on a page,
so every page is one or the other:

| class | resource types | Valhalla | Epitaph | the main menu |
|---|---|---|---|---|
| the GPU's (read in place: vertex and index buffers, textures) | render_geometry_api_resource_definition (mode, sbsp, sLdT, pmdf), bitmap_texture_interop_resource, bitmap_texture_interleaved_interop_resource | 19,598 KB | 9,601 | 6,219 |
| the processor's only | model_animation_tag_resource (jmad), structure_bsp_tag_resources (collision, Havok's data) | 11,593 | 7,892 | 1,764 |

(the required pages of the converted maps, KB; h3x-work/paging/class_sums.py). A processor-only page can
live where a tag lives: on the disk, in the pager's frames. Then the pool's memory is for the GPU's pages alone, and
Valhalla's 31 MB of page cache need 19.6 MB of memory instead.

- **One virtual buffer.** The page cache keeps its one buffer (its lruv cache numbers pages from the buffer's start;
  every address in the game is the buffer plus a page number). The buffer grows past the pool's memory into the hole
  below the tags: the filler goes, so the stage's last block (the manager's, "flags a, stage 6") runs from the
  bottom's free memory to the tags. Its first part is memory, the rest addresses only. `PAGER_EXTRA` grows to 40 MB
  (Valhalla's hole would be 22 MB; the swap file 48 MB). The manager's tables, at the block's far end, land in the
  hole too: the processor's alone, so the pager takes them.
- **Backing given per block at placement, by class.** `allocate_page_storage` asks the page's class (below):
  - a GPU page is placed only in the memory part: a copy of `lruv_cache_find_hole` limited to a range of pages
    (`lruv_block_new_in`, the hole search and its evictions confined to [0, memory pages)). The pool at 64 MB is one
    run of physical memory, so any span of the memory part is one run: the "run allocator" is the lruv's own hole
    search, and its waste is the lruv's holes. If no room is found after the evictions the page is not placed (the
    game asks again later, as it does when the cache is full) and a line says so: never a silent fallback into the
    addresses-only part;
  - a processor page goes to the addresses-only part first (the pager: zeros at first, then the swap file), else
    anywhere: memory is fine for it;
  - a second guard: `xbox_pool_physical_address` answers 0 for every address of the addresses-only part, present or
    not (a frame is lent, not given), with a line the first time for each page, so a GPU resource on a processor page
    is refused loudly by the renderer (xr_physical_run) instead of drawn from a frame the clock takes back.
- **Classes are written down, and checked.** The converter marks each processor page in its page record (flags bit
  0x80; bit 0 is the hashes'; that no other bit of the byte is read by the runtime's element set is still to be
  confirmed, else the mark goes into a table of its own after the header), refuses to write a page mixing classes
  and orders the processor pages last in the file (a bulk read into a window then fills the window's memory part with
  the GPU's pages first). At a map's load the console works each page's class out again from the resources on it
  (`port_resource_zone_view`, which the byte swap already walks: page -> segments -> resources -> type), and refuses
  the map, naming the page and the resource, when a marked page holds a GPU type. An unmarked map (an older
  conversion) has every page in the GPU's class and loads as today.
- **Moves.** The game moves blocks only down (`tag_resource_page_table_compact_pages`) and calls `prepare_for_move`
  first; a GPU page stays in the memory part (down is still memory), a processor page may move from the hole into
  memory (the pager's pages are read by the memmove, faulting in). A GPU page moved is what happens today already;
  where the game compacts with its resource lock taken for writing (`revoke_active_access_cache`,
  tag_resource_cache_new_handle_space_demand) no draw being built points at the old place. Not known yet: whether a
  push buffer already sent can still read the old place. The split adds a check: a move of a GPU page while the
  GPU's last fence is unfinished waits for it and logs a line (and the processor's cache is written back, `wbinvd`,
  before the next draw, as after any load into the cache).
- **The switch.** `HALO3_XBOX_PAGE_CACHE_SPLIT`: "auto" (the default) splits on a console of 64 MB; "0" never
  (the page cache in memory, as today); "1" forces it. At 128 MB the addresses-only part is backed by the kernel's
  upper single pages (NtAllocateVirtualMemory, scattered: the processor does not need runs), which leaves the pool's
  runs to the GPU's pages: the room for larger textures. That step comes after 64 MB.
- **"Does not fit" shows both pools:** the GPU's necessary pages against the memory part, the processor's against
  the rest, the pager's memory, the largest free span of the memory part and its holes (the lruv's waste) after
  each map: menu -> Valhalla -> menu -> Epitaph is the run that checks it.

What Valhalla at 64 MB would still need: its GPU pages (19,598 KB) against the memory part (about 19,584 KB with the
tags paged, less the 900 KB kept for sound, less the pager's frames growing for the animations and collision: their
working set is not measured yet). So about 2 to 3 MB of the GPU's pages have to go for a console of 64 MB, from a
Valhalla converted for it. The cheapest, in what the converter can leave out (KB of required pages, all classes):

| left out on a 64 MB Valhalla | KB | what the 64 MB player loses |
|---|---|---|
| the vehicles no default game type places: Wraith 993, Scorpion 864, Hornet 502, Chopper 426, Ghost 317 | 3,102 | Forge cannot place them, and a custom game type that adds them shows nothing there |
| (if more is needed) textures of the level and the vehicles one level smaller | about 1,000 to 2,000 | sharpness close up |

Such a map is not for cross-play games that place those vehicles (a 64 MB console cannot show them); the default
game types are unchanged.

### Not done

- A map whose tags are larger than the pool's room past its fixed blocks (Valhalla's 18,112 KB) is refused at its
  tags: their load needs every page in memory once. Reading them in pieces straight to the swap file and converting
  them through the pager would load them, at the cost of the conversion's faults.
- The program's code is not paged. Only the game's own objects could be (the link puts them first, up to zutil.cpp):
  the console layer's and nxdk's code runs at raised IRQL (USB, network and sound DPCs), where a fault cannot wait.
  Its frames could only stand in for the pager's: the code's pages are not next to the pool.
- The game state's first two regions (3.7 MB, about 350 KB of them touched a ten seconds) could be moved out too, but
  saved games are read into and written from them by the disk drivers, which do not take a page fault.

## The hard disk as memory: a level at 64 MB, more room at 128 MB

Epitaph loads and plays at 64 MB (the rig, 2026-11-30 and 2026-12-01: h3x-work/paging/mg3.15.png, mg3.11.png). What it took:

- **the pager** (port/xbox/src/nx_pager.c): processor-only memory on the hard disk, in a swap file, with a few
  megabytes of memory for the pages in use: a level's tags (Epitaph's 14,272 KB; a console of 64 MB only), and four
  blocks moved out of the pool into an area of addresses below its window: the runtime state (2,304 KB), the network's
  heap (1,536), the network's shared world (704, made again with each map) and a game's interface pool (1,088 on 64 MB,
  4,160 on 128; the main menu's stays). Moving a block out moves every block after it down, so the page cache gets its
  room. `HALO3_XBOX_PAGED_BLOCKS`: "auto" moves all four on a console of 64 MB and the runtime state and the interface
  pool on a larger one (the network's two stay in memory there until a network game has been measured); "1" all four
  on every console; "0" none;
- **the unused blocks cut on every console** (`xbox_memory_trimmed`, `HALO3_XBOX_TRIM_UNUSED=0` for 64 MB only as
  before): the Xbox 360's command-buffer cache with its part of the runtime state, and the shell's physical stage;
- **the sound cache** at 64 KB instead of 1 MB on a console of 64 MB (xbox_sound_cache.cpp, `sound_cache_pages`): the
  sounds themselves are in the map's bank ("Sound", below).

At 128 MB (the rig's layout: the emulator's upper memory), Valhalla in Forge with the scripted play, 2026-12-01
(h3x-work/paging/v1.log, v0.log, v1.11.png):

| the page cache's block (stage 6) at 128 MB, KB | before (`HALO3_XBOX_PAGED_BLOCKS=0 HALO3_XBOX_TRIM_UNUSED=0`, v0) | the blocks moved and the cuts (v1) |
|---|---|---|
| the main menu | 48,448 | 57,088 (+8,640) |
| Valhalla | 38,272 | 46,912 (+8,640) |

The +8,640 KB: the runtime state 2,304, the network's heap 1,536 and shared world 704 moved, and the cuts 4,096 (the
command-buffer cache with its part of the runtime state, the shell's physical stage). A game's interface pool,
4,160 KB at 128 MB, did not fit the block area then (8 MB: "stays in the pool: the block area is full"); the area is
12 MB now, which makes Valhalla's block 51,072 KB with all four moved. The pager's memory there is 1 MB of the low
64 MB of its own (`HALO3_XBOX_BLOCK_MEMORY_KB`, 1024): 366 faults in the main menu's 22 minutes (the runtime state's
start), 17 around Valhalla's load, then 1 in 206 s of play; the frame times were those of the same run without it
(195 to 480 ms on the loaded rig in both: TCG). Not tested: a network game. The network's heap and shared world are
what a network game uses, and with 1 MB of memory for every moved block's pages they might be read often there; so at
128 MB `HALO3_XBOX_PAGED_BLOCKS` "auto" now moves the runtime state and the interface pool only (Valhalla's block
48,832 KB, +10,560), "1" all four (51,072, +12,800), "0" none. The tags are not paged at 128 MB (the census put that
at about 12 MB more for about 0.1 reads a second, which the texture room may want later); `HALO3_XBOX_TAG_PAGING`
does nothing there.

| a game at 64 MB, KB | before | now |
|---|---|---|
| the pool's last stages (tags, language pack, page cache) | 16,320 | 22,912 of addresses, of which the pager's memory 3,072 |
| Epitaph's tags | 14,272 in memory | on the disk, in the pager's memory |
| the page cache's block | 1,856 | 19,584 |
| Epitaph's page cache: necessary, held | 17,616, refused | 17,616, held (with the manager's tables, about 1,060, about 900 KB to spare) |

Valhalla is still about 13 MB short (22,912 KB of room against its necessary resources' 31,440, the manager's tables,
the language pack and the pager's memory), and its 18,112 KB of tags are more than the room for their load (below):
it needs the converter.

### What was measured first (the page census)

`HALO3_XBOX_PAGE_CENSUS=<ms>` samples the page table entries' accessed and dirty bits of five ranges (the map's tags,
the program's code in the kernel's page tables, the page cache's block less its last 8 MB, those 8 MB, and the pool
below the block), clearing them each sample, and logs every ten seconds the pages touched in one sample, in the ten
seconds, for the first time, ever, the pages written, how many pages a least-recently-used memory of 0.5 ... 12 MB
would have read back (from each touch's reuse distance at the sample's grain: pages touched in the same sample count
as more recent, so the reads are an upper bound), and for ranges of 8 MB and more each megabyte's pages touched. The
play: Forge, the scripted controller walking, turning, firing, switching weapons, jumping, throwing, meleeing and
picking up, again every minute (`HALO3_XBOX_INPUT_SCRIPT2`, `HALO3_XBOX_INPUT_REPEAT`: the rig's input script got a
second setting and repeats for this; that change is the rig's only, apply_paging.py --rig-input). At 128 MB, where
both levels load. The rig's guest clock ran at about 0.4 of the wall clock under load; the seconds here are the
guest's. Logs in h3x-work/paging: cv1.log (Valhalla), ce2.log (Epitaph, ten minutes), ce3.log (Epitaph,
each megabyte of the pool), ce1.log (the main menu at 250 ms samples); census_sum.py sums one.

| a game at 128 MB | Valhalla | Epitaph | the main menu |
|---|---|---|---|
| tags, KB | 18,112 | 14,272 | 6,208 |
| tags touched in a second / in ten seconds (average, most) | 1,855 / 2,482, 2,972 | 1,560 / 2,171, 2,620 | 823 / 961 (250 ms samples) |
| tags touched ever after the load | | 4,556 in ten minutes | 1,588 |
| tag pages written (distinct, ever) | | 524 | 180 |
| reads a second at 2, 3, 4 MB of tag memory (upper bound) | 135, 3.4, 1.0 | 17, 0.7, 0.2 | 0 at 2 MB |
| the program's code, 7,264 KB: in ten seconds, ever | 3,966, 4,764 | 3,944, 4,608 | 3,260, 4,332 |
| the page cache's block: the processor's touches in ten seconds | 1,617 | 742 | 212 |

The pool below the page cache, each megabyte, in an Epitaph game (ce3.log): the game state's header and first two
regions about 350 KB a ten seconds (2.4 MB ever of 3.9); its shared region and mirrors all of them (at 128 MB the copy
to the two mirrors is whole); the runtime state 0.5 to 0.7 MB a ten seconds (0.7 ever of 3 MB); the shell's stage,
the command-buffer cache, the sound cache and the network's heap nothing; the network's shared world and the
interface pool (4 MB there) almost nothing in a game. The manager's tables at the page cache's far end: about 160 KB
a ten seconds, 750 ever.

So the tags and those blocks are what the pager takes. The code (4 to 4.7 MB of 7.3 run) and the game state's regions
could follow (below).

### How it works

- The window (nx_kernel.c reserve_pool): 24 MB more addresses than memory at the window's top (40 MB with the page
  cache split, below), where every map's tags are prelinked, and a 12 MB block area below the window's start (page
  directory entries of its own, outside the pool the game knows; 8 MB at first, which the 128 MB console's interface
  pool did not fit). From the window's start each page is the pool's memory page at the same offset (the bottom); at the
  top are the tags' pages; between them a hole that is never present. After each map's tags the override of
  cache_files.cpp takes the hole out of the stage as one more block (the filler, "flags 4, stage 5" in the pool's log),
  so the language pack and the page cache come from the bottom, memory.
- The frames: the pool's last pages, counted from its end. The first `HALO3_XBOX_BLOCK_MEMORY_KB` (256) are the
  blocks' always; the others hold a map's tags while they load (all of them, in one run for the read), and for good
  when they are not paged (the main menu); once a map's tags are paged the frames are `HALO3_XBOX_TAG_MEMORY_KB` (3072)
  in all, shared by the tags and the blocks.
- A map's tags, in three steps: placed (every tag page in memory for the load: the tags must fit the pool's room past
  its fixed blocks, else "THIS MAP DOES NOT FIT"); converted (read, in the processor's order, written whole to the swap
  file, the frames down to the tag memory, the rest back to the bottom); in play.
- The blocks: the override of physical_memory_map.cpp asks `xbox_pager_relocate` at each block; the pager takes the
  network's heap and shared world by their callers (network_memory_initialize, network_memory_shared_initialize), the
  runtime state and a game's interface pool when their owners announce them (shell_xenon.cpp, user_interface_memory.cpp:
  `xbox_pager_announce`). A block's pages start absent and come in as zeros; one made again (a map's) gets the same
  addresses, wiped. `HALO3_XBOX_PAGED_BLOCKS=0` keeps all four in the pool, `HALO3_XBOX_PAGED_RUNTIME=0` the runtime
  state alone.
- The swap file: `<utility drive>:\halo3x.swp` (Z: or Y:, beside the game's folder, which the game empties), 36 MB
  (60 MB with the split), unbuffered: the block area's pages first, then the tags' (with the split, from 8 MB below
  the extra addresses: the page cache's part of the hole). Epitaph's 14 MB of tags went there in 1 to 3 s on the rig.
  It holds nothing across a start: which of its pages are good is a table in memory, empty at each start (and the
  tags' and the page cache's part emptied at each map), so a page is read from it only after this run wrote it there;
  before that it comes in as zeros (a block) or is written first (a map's tags). A console switched off in the middle
  leaves a file whose contents are never read again; the next start opens it as it is (OPEN_ALWAYS) or makes it anew.
  Nothing in it needs a flush.
- The fault: the IDT's page fault gate is ours, in front of the kernel's (installed with the first block, at the
  shell's start; the kernel's put back by a shutdown notification). A fault from the block area to the window's end
  goes to the C side, which takes a page of the blocks or the tags on the faulting thread with interrupts on, as the NT
  kernel reads a page: up to `HALO3_XBOX_TAG_READ_KB` (32) of absent pages from the faulting one on in one read, each
  into a frame, the faulting one's entry made, the instruction run again. A frame comes free, or from the page
  unused for the most frames of the game; a page whose dirty bit is set is written back first. Every other fault goes to the
  kernel unchanged, as does one where the thread cannot wait (interrupts off, an IRQL above APC level) and any touch of
  the hole (with a line saying so, then the crash report).
- Why the IDT and not the exception handlers: an access violation goes down the thread's chain of handler frames
  innermost first, and the game's own filters and the kernel's frames inside its calls see it before the console
  layer's (nx_crash.c); the gate sees every fault first, in any code, and costs no dispatch.
- Alignment: nothing here moves data within a page. A moved block's new base is on 64 KB (its size is rounded up to
  64 KB and the block area starts on a page directory entry), the page cache's pages sit at the buffer's start plus a
  multiple of its page size (4 KB and up, split or not), the tags keep their prelinked addresses, and the window's
  extra addresses move the pool by whole megabytes. So every block and page keeps the low four bits it had (an SSE
  access that relied on 16-byte alignment sees the same alignment). A general protection fault from such an access
  inside the pager's range is the kernel's, not the pager's (the gate passes on every fault whose page is present).
- `xbox_pool_physical_address` answers 0 for a page that is not present, which the renderer refuses
  (xr_physical_run), instead of the GPU being given physical 0.
- `HALO3_XBOX_TAG_PAGING`: "auto" (the default) pages every map's tags; "0" none of this, with the pool exactly as
  before. (Until 2026-12-29 "auto" left the main menu's in memory. A console whose BIOS, kernel 1.0.8008.135, leaves the
  game 1,256 KB less than ours then stopped at "THIS MAP DOES NOT FIT IN MEMORY YET" in the menu: 10,816 KB of the
  11,264 it needs. Paged, the menu has about 6 MB to spare on the emulator, which has less still.)
- A line every ten seconds with faults in them (from a thread of its own, never from a fault): "pager: N faults in
  the last T s, B of them blocks' (R ms reading, the longest L us; A pages more read ahead), W written back; ...".
- cr0's write protection bit is set on the console's kernel (the gate's line prints cr0): a read-only page stops this
  program's own writes, which a copy-on-write game state mirror would need.

### What it did at 64 MB

The rig at 64 MB, 2026-11-30, the host loaded (load average 3 to 15: other agents' emulators); logs and pictures in
h3x-work/paging:

- The main menu with its tags paged too (`HALO3_XBOX_TAG_PAGING=all`, 2 MB of frames; tm1.log, tm1.9.png): its load
  took 447 faults in 10 s (2 ms a read on average, the longest 43 ms), then one in two minutes; 158 to 218 ms a
  frame, as the same menu without paging under a similar load. Its page cache's block grew from 9,280 to 13,440 KB.
- The main menu as it is by default (tags in memory, the blocks moved out; e4.log): its block is 14,464 KB (9,280
  before), the blocks' pages took 475 faults in 22 minutes of the menu, almost all of them the runtime state's start.
- Epitaph (e4.log; the pictures of that run are gone, mg3.log and mg3.15.png are the same build a day later): loaded and played for 25 minutes of the scripted play (470 presses) with no
  fault of the program's. Its tags went to the swap file in 2.9 s; the stage's last block was 19,584 KB and held the
  17,616 KB the page cache needs. The level's load after the tags: about 1,900 faults in two minutes (57 s of reading
  on the rig: its emulated disk took 30 ms a read under the load). In play: 3.6 faults a second (5% of them the
  blocks'), 11% of the time reading, about 1,000 pages written back in 22 minutes, the longest stall 1.4 s;
  800 ms a frame against about 500 at 128 MB on the same host an hour earlier (both slow: TCG and the load).
- Not tried on a real console. Its disk answers a random read in about 10 to 15 ms (the rig's took 30 to 45 under
  load), so a level's load would gain 20 to 30 s and play would read about 4 to 5% of the time.
- Room left with Epitaph: about 900 KB in the page cache's block (19,584 less 17,616 and the manager's tables). It
  is kept for the sound coming back (music streamed, a few sounds: about 256 to 512 KB) and is not given to the
  pager's frames.

### The page cache split by its readers (built 2026-12-01; first runs below)

The page cache holds two kinds of pages. The converter (h3x_resources.py) already puts one resource type on a page,
so every page is one or the other:

| class | resource types | Valhalla | Epitaph | the main menu |
|---|---|---|---|---|
| the GPU's (read in place: vertex and index buffers, textures) | render_geometry_api_resource_definition (mode, sbsp, sLdT, pmdf), bitmap_texture_interop_resource, bitmap_texture_interleaved_interop_resource | 19,598 KB | 9,601 | 6,219 |
| the processor's only | model_animation_tag_resource (jmad), structure_bsp_tag_resources (collision, Havok's data) | 11,593 | 7,892 | 1,764 |

(the required pages of the converted maps, KB; h3x-work/paging/class_sums.py). A processor-only page can
live where a tag lives: on the disk, in the pager's frames. Then the pool's memory is for the GPU's pages alone, and
Valhalla's 31 MB of page cache need 19.6 MB of memory instead.

- **One virtual buffer.** The page cache keeps its one buffer (its lruv cache numbers pages from the buffer's start;
  every address in the game is the buffer plus a page number). The buffer grows past the pool's memory into the hole
  below the tags: the filler goes, so the stage's last block (the manager's, "flags a, stage 6") runs from the
  bottom's free memory to the tags: [memory][the pager's][memory]. `PAGER_EXTRA` is 40 MB with the split (Valhalla's
  hole is then 25 MB; the swap file 60 MB). The block's top stays memory (`HALO3_XBOX_SPLIT_TABLES_KB`, 1024: the
  bottom's last pages mapped there instead): the manager keeps its tables at the block's far end, and among them is its
  128 KB "decompression buffer", which the disk reads compressed pages into straight (the files are opened unbuffered)
  and which cannot take a page fault. The summary line after each load says how much of that memory the tables touched
  and whether any of them reached the pager's part.
- **Backing given per block at placement, by class.** `allocate_page_storage` asks the page's class (below):
  - a GPU page is placed only in the memory part: a copy of `lruv_cache_find_hole` limited to a range of pages
    (`lruv_block_new_in`, the hole search and its evictions confined to [0, memory pages)). The pool at 64 MB is one
    run of physical memory, so any span of the memory part is one run: the "run allocator" is the lruv's own hole
    search, and its waste is the lruv's holes. If no room is found after the evictions the page is not placed (the
    game asks again later, as it does when the cache is full) and a line says so: never a silent fallback into the
    addresses-only part;
  - a processor page goes to the addresses-only part first (the pager: zeros at first, then the swap file), else
    anywhere: memory is fine for it;
  - a second guard: `xbox_pool_physical_address` answers 0 for every address of the addresses-only part, present or
    not (a frame is lent, not given), with a line the first time for each page, so a GPU resource on a processor page
    is refused loudly by the renderer (xr_physical_run) instead of drawn from a frame the clock takes back.
- **Classes are written down, and checked.** The converter marks each processor page in its page record (flags bit
  0x80; bit 0 is the hashes'; that no other bit of the byte is read by the runtime's element set is still to be
  confirmed, else the mark goes into a table of its own after the header), refuses to write a page mixing classes
  and orders the processor pages last in the file (a bulk read into a window then fills the window's memory part with
  the GPU's pages first). At a map's load the console works each page's class out again from the resources on it
  (`port_resource_zone_view`, which the byte swap already walks: page -> segments -> resources -> type), and refuses
  the map, naming the page and the resource, when a marked page holds a GPU type. An unmarked map (an older
  conversion) has every page in the GPU's class and loads as today.
- **Moves.** The game moves blocks only down (`tag_resource_page_table_compact_pages`) and calls `prepare_for_move`
  first; a GPU page stays in the memory part (down is still memory), a processor page may move from the hole into
  memory (the pager's pages are read by the memmove, faulting in). A GPU page moved is what happens today already;
  where the game compacts with its resource lock taken for writing (`revoke_active_access_cache`,
  tag_resource_cache_new_handle_space_demand) no draw being built points at the old place. Not known: whether a
  frame already sent (the renderer runs at most one frame ahead: xr_core.c) can still read the old place while the
  game moves a page; that is so today without the split, which adds no move of a GPU page that does not happen today.
  A wait for the renderer's last fence before such a move would close it; it needs the renderer's fence readable from
  the game's thread (xr_fence_passed reads it; xr_fence_wait pushes to the ring and is the render thread's only).
- **The switch.** `HALO3_XBOX_PAGE_CACHE_SPLIT`: "auto" (the default) splits on a console of 64 MB; "0" never
  (the page cache in memory, as today); "1" forces it. At 128 MB the addresses-only part is backed by the kernel's
  upper single pages (NtAllocateVirtualMemory, scattered: the processor does not need runs), which leaves the pool's
  runs to the GPU's pages: the room for larger textures. That step comes after 64 MB.
- **Never quiet.** The game goes on without a page it could not place (it reported "the required pages are
  loaded" with one of 73 KB missing, and drew on), so every page of the GPU's the split refuses is counted, and the
  first 16 get a line naming the page, its size, the resource and its tag (the name read from the map file's table of
  tag names). The memory report (BACK and both sticks) and the "does not fit" report say "N pages for the graphics
  chip did not fit: the largest X KB, the largest free run of memory then Y KB". One refused while a map's required
  pages load stops the game on the "does not fit" report: the map does not fit.
- **No compaction with room to spare.** The game compacts its page cache (tag_resource_page_table_compact_pages:
  every block moved down over the holes, after `prepare_for_move`, which releases the resources' page references).
  With the split's buffer, larger than its pages, it had holes to close, moved animation pages from the pager's part
  down into memory, and the animation code read a page's old place afterwards, by then another page's: crashes in
  c_channel_base::internal_apply_weighted_node_orientations (from c_animation_manager::get_node_orientations), Epitaph
  30 s into a game (s1b.log: the data pointer bcf0f010, in the pager's part, the page moved just before) and
  Valhalla two minutes in (s3.log). Which code keeps the old address across the move is not found yet: something
  above the resource's published address (the animation manager's channels hold the graph between ticks). So no
  compaction moves anything while the cache's buffer is larger than its pages need (always with the split; at 128 MB
  whenever the cache is sized above "necessary"). Without the split, a map's cache is sized to exactly what it needs
  (Epitaph and Valhalla, 64 and 128 MB: "the page cache holds" equals "bytes necessary"), its load leaves no holes and
  nothing moves; pages leave it only when the game drops them (a new zone set), and only then does it compact, as
  before. A campaign's zone switches do exactly that: the hazard is the same there, with or without this work.
- **Largest first.** When a load runs with the split on, the pages it reads are given their places before any read,
  largest first, while the memory is empty: a part needs one run (Valhalla's faux lightmap is one of 3,801 KB).
- **After each load a line** (`page cache split: memory ...`): the memory part, the GPU's and the processor's pages
  in it, its free pages and largest free run, the pager's part and the processor's pages there, any GPU page in the
  pager's part (always 0), the refusals, the pager's memory, the cache's buffer, the tables' memory and how much of
  it the manager touched (776 KB for Epitaph, 712 for Valhalla: hence 1,024 kept, not 1,536).

What Valhalla at 64 MB needs (first runs, 2026-12-01, h3x-work/paging/s1.log, s2.log): the memory part is
18,048 KB with 1,536 KB of tables' memory (about 18,560 KB with 1,024), and Valhalla as the team converts it has
19,598 KB of GPU pages: the page refused was the faux lightmap, 3,801 KB, with 2,096 KB free. The animations and
collision (11,684 KB) all went to the pager's part. So a console of 64 MB gets a Valhalla converted for it, with these
left out (KB of required pages):

| left out on a 64 MB Valhalla (h3x-work/paging/convert64.sh) | KB (the GPU's) | what the 64 MB player loses |
|---|---|---|
| the vehicles in Valhalla's palette that its scenario never places (h3place.py: Scorpion, Hornet, Ghost, Chopper; the Wraith is placed twice and stays) | 2,089 (855, 499, 312, 423) | Forge cannot place them |
| the weapons only Forge places there: the needler (in its palette, never placed), the sentinel beam and the beam rifle (not in its palette at all) | 510 (208, 168, 134) | Forge cannot place them; a custom game that hands them out (random starting weapons) is not for a 64 MB console |
| the Wraith's anti-air turret (objects\vehicles\wraith\turrets\anti_air): only the Wraith's variant 1 carries it, and both Wraiths Valhalla places, and Forge's, are variant 0 (mortar and anti-infantry; vehicle_variants.py, model_variants.py) | 248 | nothing a game on Valhalla shows |
| next, when its pictures show it changes nothing: the vertex streams and light words the console's renderer never reads (the campaign agent's `--geometry-strip all --geometry-light-words 0,1`, with its geometry_sampling.cpp and render_mesh.cpp changes; measured on its Valhalla: geometry 12.65 -> 11.17 MB) | about 1,500 | nothing, if the picture is unchanged |

Such a map is not for cross-play games that use those objects (a 64 MB console cannot show them); the default game
types are unchanged. Not taken (2026-12-01): the snow layer of the terrain (the texture agent's), the start menu's
sheets at half size (the UI agent's HUD work needs them).

### Not done

- A map whose tags are larger than the pool's room past its fixed blocks (Valhalla's 18,112 KB) is refused at its
  tags: their load needs every page in memory once. Reading them in pieces straight to the swap file and converting
  them through the pager would load them, at the cost of the conversion's faults.
- The program's code is not paged. Only the game's own objects could be (the link puts them first, up to zutil.cpp):
  the console layer's and nxdk's code runs at raised IRQL (USB, network and sound DPCs), where a fault cannot wait.
  Its frames could only stand in for the pager's: the code's pages are not next to the pool.
- The game state's first two regions (3.7 MB, about 350 KB of them touched a ten seconds) could be moved out too, but
  saved games are read into and written from them by the disk drivers, which do not take a page fault.

## Campaign levels at 64 MB (2026-12-23)

`converter/recipes.py` (a level alone: `verify_recipes.py ... --console 64 --maps <level>`), `tools/look/mb64/campaign64.args`. On the console Arrival holds 28 to 30 frames a second. Sierra 117 plays, at 25 to
30 where its pages are in memory and 5 to 10 where they are read back from the drive.

- **Tags larger than the memory** (Sierra 117: 39 MB) are paged from their first byte (`load_paged`, `nx_pager.c`) and
  read a megabyte at a time.
- **The program's own zeroed data** is lent to the pager as frames, 8 MB of it, and comes back a page at a time when it
  is touched (`lend_zeroes`; `HALO3_XBOX_LEND=0`: none). Every three seconds what came back, is zeroes again and nobody
  used since the last look is lent again (`lend_again`): before, a level only ever lost frames. What multiplayer does without and start-up gave back to the
  kernel counts as lent too on a campaign level: more of Havok's runtime pool, and its overflow pool, which path finding
  borrows.
- **The graphics memory a zone set leaves free** (1.5 to 9 MB in Sierra 117; 0.8 to 4 MB in other maps) is borrowed by
  the pager until the cache places a page there (`xbox_pager_borrow`; `HALO3_XBOX_BORROW=0`: none).
- **Which page goes** (WHICH PAGE GOES, `nx_pager.c`): the one unused for the most frames of the game, not a clock's. A
  page read ahead leaves early only if nothing ever used it.
- **A fight, measured** (Sierra 117, zone set 6, 26 actors placed by a probe, on the console): 40% of real time and 5.7 to
  6.7 frames a second before these three, 80 to 88% and 7.8 to 9.2 after; reading takes 1.7 of ten seconds, not 4.7. The
  rest is the actors' thinking. In xemu, the same fight: 1,919 reads in ten seconds before, 571 after.
  `HALO3_PROBE_MAP=010_jungle HALO3_PROBE_TOUR=20 HALO3_PROBE_TOUR_FIRST=6 HALO3_PROBE_SQUADS=26 HALO3_PROBE_FACE=2`, with
  `HALO3_DATA=T:\h3xtest` so that its checkpoints do not take the place of the player's.
- **The light a vertex** is its colour alone (`--geometry-light-words=1`), and in a campaign level 16 bits of it
  (`--geometry-strip=...,light-pairs`, `h3x_geometry.py`): two instances share a buffer, each in its half of the four
  bytes, because the NV2A takes no stride that is not a multiple of 4. The mesh program picks the half
  (`programs/xr_mesh.vp`, c[90] and c[91]). At most 7 of 255 from the colour in 32 bits, 2 on average; 2 MB less in
  zone set 9. (Until 2026-12-23 `render_mesh.cpp` refused a light of 4 bytes a vertex: on 64 MB every instance of every
  map, its trees and rocks, was drawn without its baked light.)
- **No decorators.** A console of 64 MB draws none, so a campaign level's map has no data for them (`decorators`, and
  `--drop=levels\shared\decorators\*`): 1.2 MB less in zone set 11. `HALO3_XBOX_DECORATORS=1` draws none either then.
- **What fits.** A zone set's graphics pages must be in memory together: 19.4 MB on the console, 18.6 MB in xemu, less
  0.1 to 0.6 MB that objects still in use hold of the last one. Sierra 117's need 8.3 to 17.8 MB, and 19.0 in the
  closing scene (zone set 11: 0.4 MB to spare on the console; it does not fit in xemu). A switch to one that does not fit
  stops with "THIS MAP DOES NOT FIT", not at a null vertex buffer.
- **The free memory is one run.** A page needs its memory in one piece (Sierra 117's largest: 3.1 MB), and what the last
  zone set leaves is in many. Before a load the graphics pages that stay are moved together
  (`xbox_page_cache_join`, `tag_resource_cache_paging.cpp`; once the GPU is idle): 3 to 370 ms, a line in the log.
- **One campaign level is cached at a time** (`xbox_storage.c` cache_layout), so the loader's copy of Arrival ahead of
  time waits while another level is loaded (`cache_files_windows_request_map_load`).

## Equal blocks of two types (2026-12-24)

Halo 3's cache builder stores equal blocks once, whatever their types. The load turns each block's bytes round once, as
the type that reaches it first needs, so a pair of 16-bit numbers that shares its bytes with a 32-bit one came out
swapped: 5 to 34 blocks of a few bytes in every map. Crow's Nest stopped at its second change of area (an object
reference "biped 16" read as type 16) and The Storm at its third (a cluster's list of portals), on every console; the
others are animation events, physics and sound clusters, wrong without a stop. A PC keeps the tags a second time and
gives the second type a copy from there. Here the copy is made from the first type's bytes turned back
(`privatize_shared_block`, `port/data/cache_swap.cpp`): 10 to 99 copies a map. `tests/byte_order.py <map>...` runs that
code on this computer and compares every struct.

## The same map twice in a row (2026-12-24)

A page still in memory when its map is loaded again is turned back to the disc's order, then checked and converted like
one just read. For the lossy animation codec (10) the way back read two offsets after turning them, found them out of
range and stopped half way: 38 of Valhalla's 129 pages held broken animations after the second load, and the game
stopped in `rotation_keys` (128 MB) at the first spawn. `resource_swap.cpp` reads them first now, and
`tests/byte_order.py` turns every page of a map there and back.

On 64 MB the processor's pages do not outlive a load: they read as zeroes, fail their hash and are read again. The step
that turned such a page "back as it was" also recorded the zeroes as a converted page, so the *third* load took them as
good and the game looped in an empty BSP (`bsp3d_test_point`). That step is gone, on the PC as well.

To load maps one after another:
`HALO3_PROBE_CYCLE="8 riverworld shrine"` with `HALO3_PROBE_MAP=riverworld` (eight seconds in each). With
`HALO3_XBOX_PAGER_CHECK=4` the pager compares every page it holds with its books and the swap file every four seconds;
the report of an exception has the same line.

## A console of 128 MB reads the drive as little as it can (2026-12-24)

Until now its maps spent the memory on larger textures, and in play the drive was read all the time: every sound from the
disc, a campaign level's tags and geometry from the swap file. The memory now goes to those first.

- **A map is read where it is** when the game was started from the hard disk (`xbox_maps_in_place`, `xbox_storage.c`;
  `HALO3_XBOX_MAPS_IN_PLACE` 1 or 0 forces it). The copy to the cache partition is for a disc. It is the game's own mode
  without a cache; what it lacked was the header's byte order (`game_state_read_from_file`). The same on 64 MB. Sierra
  117's load and first 30 seconds: 71 MB read and 17 written, not 201 and 147; the load holds the game 2.9 s, not 10.9.
- **The sound bank stays in memory** (`THE BANK KEPT IN MEMORY`, `xbox_sound.c`; `HALO3_XBOX_SOUND_MEMORY_MAPS`), as much
  as the map leaves room for: all or most of it in eight of the eleven multiplayer maps and the main menu, 7 to 8 MB in
  Snowbound, High Ground and Last Resort, 4 MB in a campaign level (7.4 in Arrival, 12.7 in the Epilogue). Blocks of
  64 KB, the one not heard for the longest goes first. Sierra 117's tour: 64 reads for sounds, not 1,185.
- **Each level's tag memory** is what its largest zone set leaves (`HALO3_XBOX_TAG_MEMORY_MAPS`), 16 to 37 MB instead of
  20 for all; Arrival and the Epilogue keep all their tags and geometry in memory.
- **The room** comes from the maps (`recipes.py`, `_LEAN128`, `tools/look/lean128.args`): DXT1 where nothing reads the
  alpha, the levels' textures at 256 made by the sharper filter, the baked light in pairs at half the lightmap's side.
  Narrows' resources: 37.1 MB before, 28.7 now.
- `tools/h3x_memory128.py <maps> <banks>` works both lists out from the converted maps: the largest zone set **with every
  cutscene's resources on top** (the Epilogue starts with three: 33.6 MB, not the 19.3 of its zone set). Run it when a
  recipe changes a map's size.
- A test run of a campaign level needs a controller in the emulator: without one the game is paused, and it looks as if
  the level had loaded and the drive had nothing to do (`port1 = 'keyboard'` in xemu.toml).

## What objects mirror (2026-12-23)

Weapons, vehicles and characters are shaded on 64 MB too now (`HALO3_XBOX_OBJECT_SHADING=2`), and take from the Xbox
360's shaders what gives metal its colour: the level's cube map in the reflected direction, tinted as the material says,
and a highlight of the strongest light. The Banshee's and the Wraith's purple is nothing else: the Wraith's hull is
black in its own albedo.

- **The cube maps** are in a file beside the map, `maps/<map>.h3c` (`h3x_cubes.py`): 32 texels a side, two levels, DXT1,
  26 to 361 KB a map. They stay in memory while the map is played, in 384 KB set aside at start. Without the file
  objects have highlights only. A place without a cube of its own mirrors the engine's default one, as on the Xbox 360
  (the rasterizer globals' default texture 2, the last of every file): the main menu has no other.
- **The mirror's colour** goes from the material's normal_specular_tint, seen face on, to its glancing_specular_tint,
  seen along the surface (two_lobe_phong). A material with four change colours leaves no combiner stage for that and has
  one colour, as at a slant of 0.4.
- **The masks** (the base maps' alpha) are kept in every multiplayer map and Arrival (`_MB64_MASKS` in
  `converter/recipes.py`). What the console has not of a material's mask is in its colours as a mean: see "Masks and
  waters" below.
- `HALO3_XBOX_OBJECT_SPECULAR=N`: per cent of it, 100; 0 draws none.
- Not done: bump maps, so a surface mirrors by its vertices' normals; the level's own surfaces mirror nothing.

## Sound (2026-12-23)

The sound chip (the MCPX) decodes, resamples, sets the volumes of and mixes every sound (`rxdk/rx_audio.cpp`); the
processor only passes 36-byte ADPCM blocks along, up to 5% of it in a fight. Before, it decoded and mixed them all, and a
console of 64 MB held 40 KB of sounds (footsteps, gunfire, the menu's clicks) and refused every other.

- **The chip's voices**: 28 mono and 12 stereo that never stop, each going round a ring of 56 blocks written 45 ms ahead of
  it (a voice stopped or started would click, and takes the chip milliseconds). A last silent voice is the engine's clock.
- **Every sound from the drive**: a bank's tables (up to 235 KB) are in the pager's memory, and 26 rings of 16 KB each
  hold a sound while it plays; one that fits its ring stays until another needs it, so gunfire is read once. A ring is
  read on when 0.3 s of it is left: few, large reads, as the pager waits for the same drive.
- **What the converter left out** for want of memory (the far gunfire, casings, debris and dropped weapons, vehicle
  collisions: 284 of Sierra 117's sound tags) is in the banks, at the lowest priority. A sound of 0.15 s or more is a
  whole number of blocks, so that a loop has no gap.
- **Rates**: a streamed sound is at its kind's rate (22050 Hz for music, dialogue and ambience, 16000 for the rest) or, by
  how much treble it has, at 16000 or 11025 (`STREAM_RATES`, `h3x_sound.py`): 1,000 of Sierra 117's 3,315. Ambience and
  loops were three of four reads in a fight, and may lose more than the others. A quarter fewer reads there, 30% in
  Valhalla.
- **Memory**: 110 KB for the chip's rings, 416 KB for the drive's. 380 KB of the kernel's is left in Sierra 117.
- **Measured** in the fight above, on the console: 33 voices at most, 787 sounds asked for in 90 seconds, none refused, none
  ran dry. Reading them takes an eighth of the drive's time, and the fight gets to 72% of real time (8.5 frames a second);
  62% and 7.6 with every sound at its kind's rate, 80 to 88% nearly silent. Valhalla: 30 frames a second, 9 voices, 3% of
  the processor.
- **A resource page's conversion** needed a bit for each byte of the page, 650 KB for Sierra 117's largest, and without
  them left the page in the disc's byte order and said nothing: the game then went round in a collision tree for ever.
  It keeps the offsets of the page's blocks instead (`s_claims`, `port/data/resource_swap.cpp`): 4 to 32 KB.
- `HALO3_XBOX_VOLUME` (0 to 200, 100 as it is) is the loudness, `HALO3_XBOX_SOUND_AUDIT=1` names each sound played and refused.
- **Not done**: reverb (the chip's effects processor), muffling behind walls, and the full length of the short sounds
  (gunfire is cut to 0.6 s, a reload to 1.2, for the set a console of 128 MB holds in memory).

## Measuring

- `HALO3_XBOX_MEMORY_REPORT=1`: with the watchdog's `memory now` lines (the first four, then every
  tenth), what the game's own pools hold: the game state's regions, the runtime state, the shell's
  stage, the interface pool's least free, Havok's pools, the command-buffer cache
  (`tags: memory: ...`, both numbers hexadecimal). The lines read the game's globals from the
  watchdog's thread: off unless asked for.
- `HALO3_XBOX_ZERO_PAGES=1` (with the above): at the third report, the executable's zeroed data
  that is still zero, in runs of 64 KB and more. h3x-work/rig/zero_runs.py names them
  from halo3.map. With the menu up 5,172 KB were still zero; the runs not taken, and why: the
  network's session objects (690 KB), preferences (344), the profiles of controllers not signed in
  (250), the content package install's buffers (392: reachable code), the command-buffer cache's
  tables (280: read as well as written).
- `HALO3_XBOX_POOL_MARGIN_MB=N` sets the margin in whole megabytes for one disc.
- The rig at 64 MB: `RIG_MEM=64 bin/rig_disc.sh ...` (bin/rig.sh writes it into its own xemu.toml).
- h3x-work/rig/menu_run.sh `<name> <MB> <menu map> <seconds>` runs the program already
  built with a menu map from local/h3x until that long after the game's first frame (the renderer's
  frame lines come every 600 frames: under load give it 480 s for a steady one), keeps the log and a
  picture. e64.sh packs a disc whose only multiplayer map is salvation.next.map and starts Forge on
  it (the coordinator's input script). profile_share.py turns the sampling profiler's reports
  (`HALO3_XBOX_PROFILE=60`) into each thread's share of the processor.
- `HALO3_XBOX_PAGE_CENSUS=1000`: the page census ("The hard disk as memory" above; on a paged map the pager's own, a
  sample a frame, a line every 300);
  h3x-work/paging/census_sum.py `<log> [--from s]` sums its lines. The paging's runs used
  h3x-work/paging/run.sh `<name> <MB> <valhalla|epitaph|menu> <seconds> [disc arguments]`, which runs
  xemu and a log receiver of its own in a network namespace of their own, on a display inside it (Xvfb :89): the
  console logs by UDP to port 9999, which every rig's receiver binds, and a run's lines can land in another rig's
  log otherwise.
- Under load, compare runs made one after another, not with figures from another hour: the
  start-up's "renderer test: 180 frames ... in N ms" says how fast the host was (4 s on a quiet
  afternoon, 35 s with five emulators running).

## Not done

- The Xbox 360 command-buffer cache (2.5 MB) and the shell's physical stage (1.7 MB) are unused on
  every console; they are cut only where memory is short.
- A third of the image is code (7.3 MB). The link keeps whole objects (no function sections).
- The 4 KB a texture's part is rounded to costs the menu about 1.2 MB over its 619 textures.

## All eleven levels at 64 MB (2026-12-24)

A level is in the campaign's list when both its `.mapinfo` (`maps/info`) and its `.map` are there (`levels.cpp`). What the
graphics of each level's areas (zone sets) need together, in KB; the console has about 19,900, less what objects still in
use hold of the last area (100 to 600):

| level | areas | the largest |
|---|---|---|
| Arrival | 1 | 12,096 |
| Sierra 117 | 13 | 19,412 |
| Crow's Nest | 12 | 23,508 (8 over 19,900) |
| Tsavo Highway | 7 | 30,040 (6 over) |
| The Storm | 18 | 24,236 (7 over) |
| Floodgate | 9 | 22,548 (2 over) |
| The Ark | 13 | 19,776; now 17,952 |
| The Covenant | 19 | 20,960; now 19,104 |
| Cortana | 7 | 17,204 |
| Halo | 8 | 18,344; now 17,572 |
| Epilogue | 4 | 7,064 |

A cutscene's own graphics come on top of its area's: The Ark's most is 18,764 with them, The Covenant's 19,604, Halo's
18,300. So seven levels are drawn in place: Arrival, Sierra 117, The Ark, The Covenant, Cortana, Halo and the Epilogue. The
other four are drawn from copies ("Geometry drawn from copies", below).

What made room for The Ark, The Covenant and Halo, all in the models (`tools64/h3x_geometry.py`; the level's own geometry
has next to nothing to gain):

- **`twins`**: the vertices the console cannot tell apart become one. Retail splits a vertex where its normal, tangent or
  a dropped word differs, and most of those words are gone here. Two
  are joined only where the retail normals are within 8 degrees. No triangle changes. 1.4 MB over The Ark, 1 MB over Halo.
- **`--geometry-reduce=SHARE`** (`tools64/h3x_reduce.py`; The Ark 0.005, The Covenant 0.008, nothing else): fewer triangles.
  An edge is taken out where the surface moves by less than that share of the model's diagonal, half of it on a character;
  borders, seams and first-person models stay, and so do 60% of a mesh's triangles. 11% of The Covenant's model bytes. Seen
  close, an arm or a neck is a little more angular.
- **addresses**: the tags, the pages only the processor reads and 1 MB of tables share the addresses above the pool
  (`PAGER_EXTRA_SPLIT`, `nx_pager.c`): 84 MB, where it was 64 (Halo needs 67.8, The Ark 75.8, The Covenant 82.5), and 96
  since 2026-12-28. The swap file is about 104 MB with that (128 now), which `Z:` has no room for, since the game fills it with its map cache: it is on `T:` (the
  title's folder on `E:`). The scratch window went below the pool's (`scratch_window_below`, `nx_kernel.c`): the pool's
  window covers its old place.

What the other four lack, at least: Crow's Nest 3.8 MB, Tsavo Highway 10, The Storm 4.5, Floodgate 2.8. Taking that out of
triangles alone would show: their models are 8 to 10 MB, the level's geometry 5 to 13 and textures 5.

**`node-runs`** (both consoles' campaign): a mesh with more bones than the vertex program's constants hold (53 with shading)
was drawn without shading, or not at all past 57. Its bones are put in an order in which each part uses one run of them,
and the renderer loads that run (`render_mesh.cpp`, `node_first`). That draws the officers' uniform of the Epilogue and shades
marines, elites and the Arbiter. A map made so needs a program that knows it. Left: Truth's robe (68 bones in one part)
and his hologram (70).

The real console's graphics pages have 19,840 KB in these levels, xemu's 896 KB less: The Ark and The Covenant say "THIS MAP
DOES NOT FIT" there, and fit on the console.

## Colours and light, one rule for every level (2026-12-24)

- **The fault**: a bitmap says whether its colours are gamma-encoded or linear. The renderer drew both alike, so the linear
  ones, about half of a level's colour maps, came out far too dark: The Covenant's grass was black (19 of 255), The Ark's
  cliffs (13 11 10). The light had been turned up for that, by level, and what was gamma-encoded was then too bright.
- **The rule** (`_LIGHT`, `converter/recipes.py`): the converter writes linear colour and detail maps in the display's terms
  (`tools/h3x_display.py`; also those whose record is shared with a blend map), and bakes the light at the exposure of the
  Xbox 360's camera, one strength for all. It costs no memory and no frame time. The levels' own corrections (Guardian,
  High Ground, Isolation, Sandtrap) are gone; Epitaph alone keeps its exposure.
- **The view's exposure** (`port_xbox_view_exposure`) is the lightmap's strength times the light gain in linear light
  (gain ^ 2.2). Without the gain the haze was too dark, and only High Ground's had been fitted by hand to hide it.
- Measured on the console, the original's pictures in brackets: The Covenant's grass (84 86 63) (69-111 75-117 58-83);
  Isolation's (88 93 68) (75-102 75-109 52-68); Sandtrap's sunlit sand (191 165 125) (185 165 125); High Ground's haze
  (151 165 181) (155 168 184).
- **Materials** (upstream's builds 96 and 97 had these for Sandtrap alone, the colours measured by hand):
  - The *diffuse coefficient* of a lit material counts always (`render_mesh.cpp`). It was dropped where the template names no
    colour: 4 to 30 materials a level (the Elephants, the Elites' armour, crates, Sentinels), 1.1 to 1.4 times too bright.
  - The maps the console draws nothing of ("two detail overlay", "color mask") give the material *their mean colour*, where
    the 128 MB maps cannot bake them and on 64 MB always (`--albedo-bake=mean`, `tools/h3x_albedo.py`, `mean_colours`): 56
    materials of the 18 levels, by 0.45 to 1.39. It takes a constant that nothing else reads, so no memory. The Elephants
    come out at (0.69 0.65 0.57); by hand they were (0.75 0.69 0.61). Where the base map is only a mask and the picture is
    the overlay (Snowbound's purple plates, 4 materials in all) the 64 MB maps have the bake too, 128 a side.
    `python tools/h3x_albedo_test.py` checks the sums.
  - A terrain whose base map lies once over it takes its *grain* from its detail map (`--terrain-grain-detail=*`), if that
    repeats 8 times or more: Sandtrap's dunes, the grounds of Last Resort, High Ground and The Storm, Sierra 117's crater.
  - The *haze* is brightest toward the sun, as the original's (the cosine had the wrong sign since build 84). High Ground's
    light, fitted to its pictures, went from (1.43 1.59 1.73) to (0.67 0.77 0.89), so near the formula's own 1.
  - Left: other albedos' detail maps have a mean of 1.00 but for a few props (the shield generator 0.66, a flag 1.45); two
    materials of Narrows have a mask the converter cannot read (`chill_centerblocker*`).
  - Run on every level in the emulator, which draws no pictures. Looked at on the console (64 MB): Sandtrap, High Ground,
    Valhalla, Snowbound, Epitaph, Construct, Narrows, Last Resort, Sierra 117, and The Ark indoors only.
- `python h3x_animpack.py --jobs N` packs a map's animations on N processors (The Covenant: 95 s instead of 509).

**The detail settings of split screen** (the `perf` tag, four profiles, for one to four players) are in use: the port always
plays with the four-player profile, the strongest (`HALO3_XBOX_DETAIL_PLAYERS`, 1 to 4).

**Detail levels** (2026-12-25; `--detail-levels`, `tools/h3x_lod.c` and `.py`; `port_xbox_choose_detail`, `render_mesh.cpp`).
Halo's last run has a floor of some 900 plates, each an object of its own with 992 triangles and more, and the original
has nothing shorter for them. The converter now leaves a shorter list of triangles behind a mesh's own:

- **Its error is a bound**: no surface, border or seam lies further from the original's than 2.5% of half the model's
  diagonal. The renderer takes the list where that is under 1.5 pixels (`HALO3_XBOX_MESH_DETAIL`; 0: never), a model about
  120 pixels across or less. An average error (quadrics) looked fine in numbers and lost whole faces: judge it by pictures.
- **A list that pays**: 500 triangles saved for each KB, times the objects the scenario places. By the share saved alone the
  plates lost to characters. It takes 30 to 300 KB of a map's fullest area on 64 MB (Halo 284; two lists a mesh: 1,084).
- **What a seam sweeps counts too** (`SWEEP`): an edge 60 pixels long that moves by 1.5 shows, a notch as deep does not.
- Halo's heaviest stretch: 774,000 indices a frame, 627,000 with it (emulator; not timed on the console yet). Halo then has
  820 KB of the console's graphics memory to spare, The Covenant 670; neither fits in xemu at 64 MB. Not for the level's own
  pieces (their light is a stream of its own, so they can have no new vertices), the sky or what the player holds.

**A rare freeze at the start** (about 1 start in 20; a guard is in, not proven): the console stopped inside
`DirectSoundCreate` (`nx_sound_start`, `rxdk/rx_audio.cpp`), the network with it. That call lets the chip's front end run
with its interrupt off and then waits without an end for room in the command queue (0xFE820010); a command the last title
left there that traps would be answered by nobody. `chip_queue_empties` now runs the queue empty first, for 20 ms at the
most, answers traps itself, and starts the game without sound if the chip does not answer. `halo3.log` says how the last
title left the chip ("sound: the chip as the last title left it": free room, traps) and names the last step reached:
"sound: the chip's queue", "starting the chip", "its voices", "the sound is up". No start with a trap or a full queue has
been logged yet: until one is, the cause is a guess.

## The network on the console (2026-12-24)

What kept System Link and SlopBox Live from working, for whoever changes `rx_net.cpp` or `lan.c`:

- **UDP 3074 is XNet's own.** The Xbox's network library takes what arrives there for its secured traffic, bypass flag or
  not; a socket bound to it never receives. The console uses the next slot's port; everybody broadcasts to all of them.
- **One thread in `select()` stops the others' `sendto()`** with WSAEINPROGRESS (10036). The System Link thread waits for
  an overlapped receive's event instead. `WSARecvFrom` writes its byte count and flags always: neither may be NULL.
- **A relayed frame may be a header alone** (connect, accept, disconnect).
- Title broadcasts also go to the Live server's relay for every console (`relay_broadcast`), so Internet games are in
  System Link's list. `port/server` has the server.
- Two machines test it: `HALO3_PROBE_NET=host` and `=join` with the same `HALO3_LIVE_SERVER`.

## 4:3 (2026-12-24)

With widescreen off in the dashboard the game is told what it is: a 640x480 display that is neither wide nor high
definition (`XGetVideoMode`, `port/sdk/xam/xconfig.c`). It then uses its own 4:3 menus, HUD, split screens and safe area; it
had been told "wide" at every size, and drew the 16:9 layout in the middle of the picture.

## The HUD's meters (2026-12-24)

The shield bar, heat, battery, scores and ammunition follow the original's own pixel shaders, read from the retail maps'
microcode (until now: a straight cut at a guess, the empty part at a guessed opacity).

- Those that fill along their texture (`chud_meter_shield`, `_gradient`, `_single_color`) are cut into a few pieces on the
  processor, each drawn with chud_simple's three colours (`render/xr_meter.c`; `render/check/run.sh` compares it with the
  original's rules).
- The ammunition (`chud_meter`) has each bullet's number, 1 to 60, in the blue of its picture; the combiners compare it with
  the rounds left (`XR_COMBINE_CHUD_METER`). The converter had stored that picture as DXT5, whose blue goes in steps of 8, so
  the wrong bullets lit: it is A8L8 now, the blue exact, one level (64 KB).
- On 64 MB the HUD's meters and outlines (`ui\chud\*meter*`, `*border*`) are halved once, not twice: at a quarter the
  ammunition had a texel a bullet and the shield bar no outline. About 0.1 MB a map.
- Approximate: a ramp (the shield just lost) is three steps; the scores' colour is a straight line where the original bends.
  Not done: the saved films' bar.
- `xbox_remote.py <console> shot --full <file>` takes a picture at full size (in strips, so of a still view): the usual one is
  half the size, too small for bullets under three pixels wide.

## The menus' map pictures, and nothing converted while running (2026-12-24)

After a game the menus showed no map pictures, and at times another map's from the start. They were the disc's files as they
are: JPEG and PNG, decoded on the console into an Xbox 360 texture, which the renderer converted once more for the NV2A. Two
faults lay there. The decoder never told the renderer that it had written a new picture where the last one was, so the old copy
was drawn; and the renderer knew the console-order memory from the map's by one span that only ever grew, so after a game it
took in the menu's own memory, and the pictures' bytes were swapped.

- `tools/h3x_pictures.py` makes each `maps/images/*.blf` one DXT1 or DXT5 texture (`H3P1`, 8 or 16 KB, 256x128 for the usual
  one), sized for what a menu shows of it at 640x480. 4.0 MB of files are 1.5 MB. **The program and the pictures go together**:
  this program shows no picture of the old files (the log says which), an older one none of the new.
- `override/tu/interfacelibxbox/gui_custom_bitmap_widget.cpp` reads one into its place, where the GPU draws it.
- D3DX's JPEG and PNG coders are out of the program: 60 KB. What is lost with them: pictures of saved films and screenshots,
  which the console never had (nothing draws into the surfaces they are taken from).
- The span starts anew at each map (`xr_game_memory_streamed`).
- **The renderer converts no texture any more**: the code for it (330 lines) and its 80 KB of buffers are gone. A map's
  texture the converter missed is not drawn, and the log has `ERROR: bitmap ... is not drawn` with its format and size. In the
  maps those had been the pairs, two small textures in one resource (the battle rifle's digits, its and the assault rifle's compass, some icons and decals):
  `tools64/h3x_cut.py` `_native_pair` writes them in the console's layout too, in 8 KB instead of 16 KB a pair. Then a pair
  with one texture left (the scorpion's icon: `_other_half`), and the covenant carbine's 16-bit one (5_6_5).
- **Models' normals** are the original's own now, in every map: two bytes in the place of the position's fourth 16-bit number,
  which is 0 in every rigid and skinned vertex of the retail maps (`tools/h3x_normals.py`: octahedral, at most 0.9 degrees
  off; the shaded vertex programs unfold them in 7 more instructions). Before, they took 4 bytes a vertex in the 64 MB
  multiplayer maps and Arrival, and everywhere else the console added them up from the triangles while playing, into a pool of
  256 KB (1 MB of a 128 MB console) that The Ark and Sierra 117 overran. That code (600 lines) and its memory are gone.
- **Marines, elites and the Arbiter** have 55 bones, two more than the shaded program holds, and were drawn unshaded even where
  a mesh uses 42 of them. The converter now says in each mesh how many it uses (`_order_nodes`; the mesh's byte 0x31).
- Program and maps go together here too: this program draws an older map's models unshaded.
- **The byte order** is the console's in the files now: `tools/h3x_order.py`, the last step of a map's conversion (1 to 5 s),
  turns the header, the tags, every page and the languages' string tables round with the console's own code (`port/data`, as
  `h3x_order.cpp`'s library) and writes "H3XO" at 0x2fb8 of the header. The console converts nothing of such a map
  (`port_cache_map_host_order`); one without the mark it still turns round itself. Over eight maps every page and every
  tag word is what a 32-bit build of the console's code makes, but for the page table, the languages' digests and the
  blocks that get a copy of their own (0.3 to 2.7 KB a map, now in zeros of the tag section instead of the heap).
  In the emulator, Sierra 117 on 64 MB: 9.5 s for the tags and 2.3 s for the first 256 pages before, 0.1 s to list the
  pages after; while the tags load 6,192 pages are written to the swap file instead of 11,080, and 31 read back instead of
  646. `h3x_order.py ... --check` turns a made map's pages back and compares them. The other tools read maps from before
  this step and say so. **A program from before it cannot read the maps made with it.**
- The menus' map list too (`tools/h3x_mapinfo.py`: `maps/info/*.mapinfo`, `halo3.campaign`; the game reads either order by
  the file's first chunk). The fonts are little-endian on the retail disc already.
- Still worked out while running: a terrain's layer weights, on 128 MB alone (`render/xr_bitmap.c`: 2 to 21 KB, once a
  terrain; which layers get one is the renderer's decision).

## The grounds' colours on the campaign levels (2026-12-24)

A ground's baked colour map lies in a bitmap tag the console has no use for (a bump map without data), and the game
loads a texture only where the level's zone manifests require it. The converter took the next free tag and left its
manifests alone, so on the campaign levels, which have many zone sets, 32 of 76 baked grounds of the 64 MB maps (48 of
105 of the 128 MB ones) were drawn somewhere without their colours: in their grain alone, white or grey where that is
a grey detail map (the crater Sierra 117 starts in). A multiplayer map has one zone set and never showed it. Now a
bake is required exactly where the retail map requires every texture of its material (`h3x_terrain.lists_of`,
`MapFile.require`), and no longer loaded where nothing draws it: of the 45 zone sets of Sierra 117, The Ark and The
Covenant 36 need less memory (up to 400 KB) and four more (up to 132 KB).

## Masks and waters (2026-12-25)

- **Models that shone like mirrors** (the pale Arbiter of Sierra 117's opening). On the Xbox 360 a common shader's specular is
  multiplied by a mask, mostly the albedo's alpha: the base map's times the detail maps'. The Arbiter's armour has 0.16 *
  0.47: 7.5% of its specular shows. The console knew the base map's alpha alone, and the 64 MB campaign maps have dropped
  most of those (`H3X_MASK_FLOOR=0`); for them the program took 0.35 of the specular instead, but only until it drew one
  material whose base map had kept its alpha (32 of Sierra 117's: the pelican's inside), and from then on until the next map
  all of it. Level surfaces always had all of it, and so had materials whose mask is a texture of its own (fences,
  frigates, a brute's hair: 0.04).
- Now the converter works out each material's mask (`tools/h3x_albedo.py`, `shine`, `mask_mean`) and writes what the console
  has not of it as a mean, a byte in 32 unused bits of the material's postprocess block (+0x70); the renderer multiplies the
  specular by it (`render_mesh.cpp`, `masked`). It costs no memory. Both consoles, every map: the median mask lets a
  quarter through, and in three of five materials the detail maps' alpha had been missing.
- A program from before it draws maps made with it as it drew them before; this program draws an older 64 MB campaign map
  with all of its specular, so the two go together.
- **Every level's water has its own numbers now**, not Valhalla's: `render/WATER.md`, "From the material".

## The swap file's writes, grouped (2026-12-25)

A page the clock took out went to the swap file by itself: 27,000 to 35,000 writes of 4 KB in a tour of Sierra 117 or The
Ark. A disk's cost is the seek, and the game writes memory in runs (a resource unpacked into the page cache, a heap's blocks),
so the written pages beside it now go in the same write, up to `HALO3_XBOX_TAG_WRITE_KB` (32; 4: as before), as NT writes
its modified pages. They stay in their frames and are clean: the clock takes them later without a write. On the rig, whose
disk is fast, for each page fault: Sierra 117 0.89 writes before and 0.19 after, 0.81 ms and 0.54; The Ark 0.78 and 0.18,
0.78 ms and 0.50; Valhalla, Guardian and Heretic 0.40 and 0.09. Cost: a buffer of 32 KB.

## The code that never runs, lent (2026-12-25)

An Xbox title is in memory whole from its first instruction, and half of this one's 7 MB of code is the Xbox 360's services,
tools and rare cases. On the 64 MB console the pager now treats it as a system with paging would (`src/nx_pager.c`, "THE
PROGRAM'S OWN ZEROES, LENT"; `HALO3_XBOX_LEND_CODE=0` turns it off):

- `build/function-order.txt` names the functions seen to run, and the link puts them first (since 2026-12-30 from the
  compiler's profile: the next chapter).
- `tools/lent_range.py` writes into the program which 4 KB pages hold only other functions, of the game's own units and
  BearSSL's. Not the console layer's or a library's: those run in the disk's path and in interrupts, where a page cannot be read.
- Those pages' accessed bits are cleared at the start. At a map's load the ones that still have not run go to the end of the
  swap file, and their memory to the map's pages.
- The first run of such a page reads it back (a disk read, some 10 ms on the console) and it stays. So a function missing
  from the list costs one short wait in a session, never a crash. If it matters, trace that place and add it.

In the emulator, two minutes of a level's tour at 64 MB, with and without: 1.8 MB more for the map's pages. Sierra 117:
8,044 reads since the map against 14,425. The Covenant: 9,979 against 13,796. With the old list of 2,005 functions, 3 MB of
code were lent and 348 pages of it came back in a tour of three multiplayer maps, the slowest in 8.5 ms.

## The code laid out by a recording (2026-12-30)

The processor's own counters on the 64 MB console (`HALO3_XBOX_COUNTERS=1`, `src/nx_profile.c`), in the heaviest place of
Halo's last run: 42% of the time it waits for code to arrive, and finishes 0.3 instructions a clock. Its first cache holds
16 KB of code, its second 128 KB of code and data, its table 32 code pages' addresses. 80% of the time went to code on 290
pages, which would fit on 114. So, as Microsoft's own titles were laid out with BBT:

- **A recording** (`build/halo3.profdata`): how often each way through the code ran, in 19 tours of levels, multiplayer maps
  and the menu in the emulator. The compiler lays the usual way of a function in a line and moves the ways that never ran
  into a function of their own (`name.cold.N`); everything is compiled for size (`build/xbox.cmake`, the last block).
- **The order** (`build/function-order.txt`, `tools/function_order.py`, from the same recordings): the functions of 80% of
  the counts, then up to 97%, up to 99.95%, the rest that ran; the campaign's own; multiplayer's and the menu's own.
- **The link** sorts by section names (`tools/order_sections.py`). Its `/order` places only functions other files can call:
  the static ones, 14% of the console's time, had stayed megabytes away from their callers, without a word.
- **The other kind of game's code is not in memory** (64 MB, `src/nx_pager.c`): a level load sends the pages only
  multiplayer or the menu ran to the swap file, a multiplayer map's the campaign's, and reads its own back in one go. Game
  code in memory: 5.2 MB before; about 4.0 in a campaign level now and 3.2 in a multiplayer map.

On the console, the first 40 seconds at that place, two runs of each program: 16.8 and 15.9 frames a second before, 19.8 and
19.4 now (it gets easier as the fight there ends: compare the same seconds); on the way there 10.3 and 10.4, 12.2 and 12.9.
The slowest 10 seconds of the way: 5.8 and 6.8 before, 6.5 and 11.3 now. Waiting for code: 42% of the time before, 26 now;
instructions: 0.30 a clock and 0.34; misses of the code's addresses: a third of before. The program: 8.76 MB and 7.76.

To record again, when much of the game's code has changed (what changed since is compiled without a recording, and its
functions count as they did): build with `-DHALO3_XBOX_PROFILE=generate` in the project's own folder (functions of an
unnamed namespace go by their file's path), run it in xemu on 128 MB (its tables take 4 MB), read them from xemu's monitor
with `tools/profile_raw.py`, then `llvm-profdata merge --sparse` and `tools/function_order.py`. A place the tours did not
visit is code that "never ran": it works, and costs a disk read the first time.

## Saving, and two faults it brought out (2026-12-26)

"No storage selected": the program's `XShowDeviceSelectorUI` was an empty stub. It now answers with the port's own data
folder (`src/xbox_runtime.c`). A checkpoint of the campaign is then also written there, 8 MB in one call, which stopped the
64 MB console's kernel. Two causes:

- **A memory page given out twice.** `lent_frames_off` (`src/nx_pager.c`) cleared `frame_pins` after it had packed the list
  of lent pages; a page of `frame_pins` can be lent itself, and its return took the list's last, which stayed on the list.
  Only where a map load followed another. From then on two owners wrote the same 4 KB, anywhere: a cause that fits the rare
  crash of 2026-12-23 and a checkpoint whose checksum fails (a skipped cutscene that starts again), proven for neither.
  Proven on the console: pages marked for a transfer were never given back, 338 at the first level, 713 at the second ("pages
  still kept (IO GUARD)" in the log), and then every read of 128 KB waited its 4 seconds: the main menu took 216 seconds to
  load, which looks like a freeze. With the fix, as many level changes: none kept, 2 seconds.
- **A transfer the pager did not keep in memory.** `src/xbox_storage.c` called the library's own `ReadFile` and `WriteFile`,
  and one call of 8 MB is more than the pager keeps at once. Now the guarded ones, in pieces of 128 KB (`src/xbox_win32.c`).

Two lines in the log are new, because both faults were silent: `file: a read|write of N bytes FAILED`, and `checkpoint revert
FAILED, the level starts again: <which check>`. The 4 KB read that fails with error 5 at the start of a multiplayer game is
the film recorder reading a file it opened to write; harmless.

**Tight levels.** The Covenant's zone set 2 and Halo's last one each lack a few KB of graphics memory at 64 MB (one page not
loaded: the Mauler's model, the sky's stars); so before this work too. Textures start on 4 KB pages, as the Xbox 360's header
can only name those, though the NV2A needs 128 bytes: 0.5 MB (Halo) to 0.8 MB (The Covenant) of a map's textures is padding.

## Geometry drawn from copies (2026-12-28)

Crow's Nest, Tsavo Highway, The Storm and Floodgate need 2 to 9 MB more graphics memory in their largest area than a 64 MB
console has. Triangles are not where to take that from: an area holds all the meshes one could see from anywhere in it, and a
frame draws 0.4 to 4 MB of them. So these levels' models and their own geometry are where the animations already are, in the
pager's part of the page cache on the hard disk, and what is drawn is drawn from copies in memory. Nothing else changes in
them, and the other levels are drawn in place as before.

- **The converter** (`tools64/h3x_resources.py --draw-from-copies`, `recipes.py`) marks the pages of `mode`, `sbsp` and `sLdT`
  as the processor's (the flag the animations' pages have) and writes in the header, at 0x2FB0, `H3XG` and the KB the pages that
  stay need at once: the textures and the particle models of the largest area with any one cutscene or designer zone, and
  1 MB for what objects still in use hold. 6.9 to 7.4 MB.
- **The pager** (`nx_pager.c`, "GEOMETRY DRAWN FROM COPIES") makes the rest of the graphics memory one block, 11.6 to 12.2 MB.
- **The renderer** (`render/xr_copies.c`) keeps the vertex and index buffers it draws in it: a ring, the oldest out first,
  never what this frame or the last one drew. A page placed anew by a change of area makes its addresses' copies stale by a
  number, so no other thread touches the ring. `render/check/copies_check.c` draws 200,000 meshes against a model of it.

In the emulator, all four toured through their areas and walked for a minute: no exception, nothing refused. The first picture
of an area copies 1 to 5 MB. Walking, most new things are a few KB, the most in a frame was 1.2 MB. The log's `copies:` line
says it every 300 frames.

On the console (a minute's walk in each, no exception, nothing refused): the first picture of an area takes 0.2 s (Tsavo) to
0.6 s (The Storm: 4.2 MB in its worst frame); walking, the copies' worst frame was 23 to 65 ms. Tsavo ran at 12 to 27 frames a second,
Floodgate at 10 to 29, The Storm at 6 to 20, Crow's Nest at 6 to 17. The stops of 2 to 7 s are the checkpoints' saves, which
The Ark has as well.

## Six faults upstream's builds pointed at (2026-12-28)

Upstream (compared up to its build 108) had patches for six things that go wrong here too. Each was taken back to its cause;
none is upstream's code.

- **Busy waits.** One processor and strict priorities: a thread that looks at a lock again and again never lets a holder of a
  lower priority run. All the port's waits, and the engine's through `SwitchToThread`, sleep a millisecond (`nx_spin_wait`).
- **Pages several resources share** (`tag_resource_cache_control.cpp`): a page has one reservation, and it was that of the
  resource the loop came to last. One nobody wanted took it from a page in use, which could then be put out of memory. The
  wanted ones now claim after all the releases. The Ark's area 7 needs 19,308 KB with those pages, not 19,132.
- **Surfaces submitted twice.** The engine submits each for both of the Xbox 360's passes and the port draws it in one. The other
  is left before its matrices, light and state are set (`port_xbox_material_draws`): 44 to 49% of the parts submitted. The
  gain on the console is not measured (up to 3% in the emulator, within its noise).
- **Water** (`xr_water.c`): when its room was full, all the meshes were forgotten, also those the GPU was drawing. Now the one
  drawn longest ago gives its place (`check/water_check.c`).
- **Cutscenes.** After a hitch the game ran up to five seconds of ticks in one pass: a still picture. A pass now runs what fits
  in a quarter of a second and owes the rest (`game_time.cpp`, `nx_pace.c`). And a shot's own exposure is applied: the engine
  turns the actors' lamps up by as much as the shot turns the level down, and only the first half was there.
- **The crosshair's colours and the motion tracker's dots** (`chud_draw.cpp`), from the retail shaders.

**Tight levels, on a console**: it has 19,776 KB for the graphics, the emulator 19,136. With `HALO3_XBOX_SPLIT_TABLES_KB=384` the
emulator has the console's. The stop's report now gives what all the required pages need (The Ark 19,308, Halo 19,232).

## Voices over the radio, and how bright the display is (2026-12-28)

- **Radio voices.** A line spoken over the radio leaves its voice twice: from its place (outputs 0 and 4 of the voice, the
  front and rear submixes) and by the radio, with the distance's loss made up for (output 6, the `environment` submix, to
  `m_radio_voice`: half to the left, half to the right). `xs_voice_gains` followed outputs 0 and 4 only, so a line that is all radio
  (`flags` 0, most of them: 100 to 145 lines a level) was silent under the radio's static, and one that is both faded with distance.
  It follows 6 too. The radio's effect (level, distortion, equalizer) changes a line's loudness by 0.98 to 1.03, measured on 48
  lines, so there is no level of its own.
- **The radio's sound** (a band of 1 to 5.3 kHz, distorted) is made when the banks are, not on the console: `h3s_radio` in
  `tools/h3x_sound_dsp.c` is the game's own effect (`c_xaudio_reverb_voice_effect::process_samples` and the `radio_qn` equalizer).
  A line heard over the radio alone is kept that way (22 to 145 a level); one heard from its speaker's place too (9 to 117) is kept
  both ways, one behind the other, and the console plays the one that is most of what is heard as the line starts
  (`xs_choose_way`). It does not change over when the speaker walks off in the middle of a line. No line's rate went up; a level's
  bank grows by 0.2 to 3 MB on the disc, nothing in memory but 16 bytes a line kept twice.
- **The display's curve.** The Xbox 360 shows linear light to the power 1 / (1.95 x the Brightness setting's scale)
  (`c_rasterizer_LUT_control`); the converter and the renderer make pictures at 1 / 2.2, and they were sent as they were: middle
  tones up to a fifth too bright, everywhere, and the Brightness setting did nothing. The rest, a power of 1.128 at the middle
  setting, is now the video output's own table (`nx_gpu_gamma`, `D3DDevice_SetGammaRamp`), which costs nothing. The launcher gets the
  table back as it was. A screenshot reads the frame before the table and does not show it.
- **The light was lifted twice.** The converter bakes each area's light at an exposure of its choice, and then wrote one more factor
  (`coefficients_map_scale[1]`) that brought the area's brightest tenth to full: it undid the choice. A dark hall came out as bright as
  a sunny yard, 0.7 to 2.2 stops over on most levels and up to 4 in areas of Tsavo Highway and Halo, and nothing counted it. The
  renderer no longer reads it and the converters write 1; maps made before are right as they are.
- **One exposure a view.** Areas are baked at different exposures and a view shows several: `port_xbox_area_light` brings each to
  that of the view's. `port_xbox_view_exposure` is now what the light really has (3.644 / (0.56419 x scale 0), in the original's
  terms, within 0.08 stops of the converter's intent). The two haze factors fitted by hand for High Ground and Sandtrap had made up for
  the old count, and are gone.
- **The exposure adapts.** The game's own exposure (`c_camera_fx_values::update`: the level's target, limits and speed) runs on the
  picture just shown: `take_picture` (`rxdk/rx_gpu.cpp`) reads 36 x 20 points of it, half of them a frame (300 us), and `xr_game_meter`
  weighs them as the original's `exposure_downsample` shaders do. Lit surfaces follow the difference from their baked light; the sky,
  the particles, the water and what is added to the frame follow the exposure itself; glows the camera settings' own share of it
  (`exposure_result`). It holds while a menu or a fade is over the picture. Up to 2.5 stops up: a surface lit past one has half the
  colour and combiners that double once more (`xr_state_bright`). `HALO3_XBOX_EXPOSURE=0` turns it off; the log says what it does
  every ten seconds ("exposure: the picture ...").
- **On the console (2026-12-28).** The picture settles on the level's own target where its limits let it: Crow's Nest -4.6 to -4.7 stops
  for -4.64, The Storm -3.9 to -4.0 for -4.18, High Ground -4.8 for -4.47, Sierra 117 -4.3 for -4.32. No fault in ten runs, the frame
  rate as it was (Sierra 117's start, old and new). Not judged against the original: the painted sky (its reference of half a stop,
  `SKY_STOPS`, is an estimate) and cutscene shots with an exposure of their own (Crow's Nest's opening: -0.5 to 2 stops, dark).

## The start-up's text (2026-12-28)

- The text screen scrolled by copying the frame buffer up a line, the progress squares with it, which left them in streaks. It now keeps
  its characters and draws the rows from them (`rxdk/rx_platform.cpp`), above the squares; it reads nothing back from the frame buffer,
  which is write-combined and slow to read.
- As soon as the game's font code runs (`shell_initialize`, long before the GPU starts) the text is in the game's own `fixedsys-9`,
  from its font package by its own look-up and unpacking (`port_xbox_screen_font`), and the squares go: the steps they count are done.
  A crash report after the GPU has started is in the small font, for its length.

## Glows, emblems and the game's keyboard (2026-12-28)

- **Holograms and what only adds light.** The Matchmaking lobby's Earth was a flat disc. Its material is a hologram (`rmhg`), whose
  colour is its self-illumination alone, by one of nine rules; each was drawn as one map times one colour. Now `port_xbox_glows`
  (`render_mesh.cpp`) reads the material by its parameters' names and `xr_glow.c` sets up the NV2A's combiners by the engine's own
  formulas: the layers' contrast (the Earth's is a power of 3.3), the plasma's three lines, the three channels' colours, the detail and
  overlay maps, and the edge fade at each vertex (`xr_mesh_glow.vp`). The common shaders that only add light go the same way.
  `check/glow_check.c` runs the stages against the formulas in linear light.
- **Adding light.** Pictures are kept as the display shows them, where two lights do not simply add: glows go over the picture by
  a + b - a x b (`XR_BLEND_SCREEN`), close to what the display shows of their sum.
- **Left out**: the depth of the layers (parallax wants tangents, which the console's vertices do not have) and the maps that warp
  others. The thinnest plasma lines come out a little wide; three channels lit at once differ by up to 41 of 255.
- **Their maps** have classes of their own (`h3x_policy.py`: `glow`, `glow_mask`); a hologram's base map, which it does not show, is
  4 texels. 0.07 to 0.09 MB more a level.
- **Emblems** were the background's picture as it is, red, green and blue. The three are shapes: blue the background's, green and red the
  two of the foreground, each in a colour of the player's (`xr_emblem_setup`, the engine's `player_emblem`), from two textures. The
  menus' and the HUD's.
- **The game's keyboard.** `XShowKeyboardUI` answered at once, with nothing: a service tag was "in an invalid format", and a map or a
  film could not be named. It opens SlopBox Live's keyboard now and answers as the Xbox 360's guide does.
- **The menus' pictures** were cut to 128 texels a side, some of them an eighth of the original. They are half the original now, the
  screen's scale: 2.9 MB more in the main menu, which has 13 MB in use where a level has up to 35.
- **The main menu keeps its surfaces' linear maps as they are.** Taken to the display's terms (`--linear-colours=display`) without the
  levels' light options, the desert's map and its detail map came out 2.3 and 2.1 times brighter and the ground was all white.
- **The carnage report froze a 64 MB console**: "THE UI'S MEMORY POOL IS FULL", then a write to address 0. The menus had 1 MB; the report
  over the lobby and a player's details over that hold 1.5 to 1.75. They have 2.5 now (a game's pool stays 1), and the log says when they
  hold a quarter of a megabyte more than before. `HALO3_PROBE_NET=alone` hosts, plays and ends a game to test it. The menu's map has
  11,392 KB left for its graphics and needs 10,680.
- **Grass on 128 MB.** Decorators were drawn at one player's distance while the rest has the four-player settings: each copy is a draw,
  1,490 a frame at Guardian's start, six times all the other parts. They have the three-player distance now (0.3), and a copy out of
  the view's sides is skipped: 78% of them on Sierra 117, 87% on Sandtrap. Without grass the 128 MB build still takes about a tenth more
  processor time than the 64 MB one (more objects, larger maps). Not measured on a 128 MB console.
- **Active camouflage** was not drawn at all: a cloaked unit was gone, and while its cloak faded so was its body. It is the engine's
  own pass now: the body as any other while the cloak is not all in, and over it the picture behind it, shifted by the way each
  surface faces, by the formula of `active_camo.fx` (the retail maps' compiled shader, disassembled, does the same and does not read
  the "distortion texture" its extern names). The picture is a copy (`xr_copy_picture`), one a view and frame as on the Xbox 360, in the
  texture cache, which has the room and takes it back: the screen's size on 128 MB; on 64 MB 320x240 (300 KB), of the part the
  cloaked things cover, so that a distant one has the screen's own pixels; the whole view at half its sides when the player is cloaked
  (`xr_game.c`, "active camouflage"). `HALO3_PROBE_CAMO=<seconds>` cloaks every biped by turns; in multiplayer the player's traits
  take it off again. Not seen on a console yet.
- **The frame counter.** D-pad up and Y together show or hide it (`counter_buttons`, xbox_runtime.c; the call had gone with
  nx_input.c when RXDK's input took its place), in the game's own font (`xr_liveui_print`), under the HUD's grenades.
- **Nobody could be in a party on Xbox LIVE.** An open party is not listed anywhere: a player comes in by an invite alone, and the
  console had none (`invite.c`, `invite_lobby.cpp` and the poll were left out with the PC's Guide). They are in the build now, and the
  SlopBox Live screen (`nx_liveui.c`) has the friends page, the invites received and the note that one came. The engine's own party
  code needed nothing: a party stays together after a game, and "Bring Party" takes it along. The poll (every 5 s on the kept
  connection) uses 64 KB for a moment instead of the PC's 256: The Covenant has some 220 KB of the kernel's memory free. To test it:
  `HALO3_PROBE_NET=live` or `=party` hosts, `=wait` is the one invited, and `HALO3_XBOX_INPUT_SCRIPT` presses the buttons.
- **Recent players**, as in the Xbox 360's Guide: `invite_lobby.cpp` names the lobby's players of other consoles once a UI update
  (`port_recent_player`), and the SlopBox Live screen lists the last 32 for an invite, also those who are nobody's friend; kept in
  `T:\sbl_recent.txt`, for one server. A guest is told by the XUID (the headers' `client.guest` is the right to use the file share).
  An invite the server refuses, a 404 too, no longer turns the invites off: that may be the player, not the route.
- **Find a player.** The game's own routes have no search, so `port_live_find_players` (live.c) reads the links of the website's
  (`GET /players?q=`, which is refused with `Accept: application/json`), and the XUID from the player's page there when one is invited
  or added. It fails if the site changes its links; slopbox_server.py serves the same ones. 88 KB of the kernel's memory for a moment.
  X adds a friend (`POST /xlive/v1/friends` with `xuid` and `gamertag`): works on slopboxlive.com (tried from the console).
- **SlopBox Live is one of the game's menus.** Its pages are the game's own screens (`override/extra/guide_menu.cpp`): the start
  menu with the settings menu's pane, the wide list of the controls page, the dialog, the "in progress" screen and the alert, from
  tags every map has, so nothing is added to the maps. They have names of their own (0x5B000000 + page), which the window manager's
  `load_screen` asks for first. `nx_liveui.c` holds what the pages say and do and draws nothing; `xr_liveui.c` draws the keyboard
  alone, which the game has none of. What there is to know when it is changed:
  - The string ids of a map's own strings differ from map to map (the pane's description group, the second header): those widgets are
    found by where they stand, not by id.
  - The game closes its start menu when the player is another one (a sign-in makes them that) or is not in use, which is the state it
    puts them in when it asks for a sign-in (a lobby on Xbox LIVE). Ours stays as long as `nx_liveui.c` shows.
  - The game's own network dialogs wait while ours shows (`last_request_time`), as they do for the Xbox 360's guide.
  - A title of a dialog has room for some 20 letters (270 units), its text for five lines.
- **The game's second camera** (`xr_game_camera_begin`, `render_player_view.cpp`): the Spartan in the frame of the Appearance page. It
  has the scripts' exposure and no tone curve, and none of the main menu's screen effect, whose filter takes off what the materials were
  drawn brighter by (`exposure_applied`): with that left on the Spartan was twice as bright as it should be.
- **An object's light had twice the level's unit.** The converter bakes a surface's light E as E / (2 x 0.282 x scale 0), and the
  shading multiplied an object's constant term by E / (0.282 s0): people, vehicles and weapons stood out pale on every level. Both are
  the level's now (`port_xbox_object_light_direction` says what a light is multiplied by); compared on the console on Sierra 117 and
  Crow's Nest. An object at one spot is up to 27 % darker on the screen than before.
- **The game's dynamic lights** (muzzle flashes, explosions, plasma, headlights; `HALO3_XBOX_DYNAMIC_LIGHTS=0`: none). The list is the
  engine's (`build_simple_light_draw_list`), and it is in the unit of the level's light: the Xbox 360's shaders add the two up. The
  game scales it by the glows' exposure over the view's. People and things take the lights into the harmonics they are shaded by
  (`port_xbox_object_add_lights`); on the level the four that show most are laid over the triangles they reach (`xr_lights.h`). To find
  those without looking at every vertex near a light, each part and every 96 of its indices have a box: a steady light on Guardian cost
  more than 20 ms a frame without them and costs 2 with. The boxes are 23 KB. Placement, cone and cost were seen on the console with
  two lights held still; the game's own on six levels only in the emulator, which has no pictures.
- **Lights that last** (lamps) are drawn in the menu and its lobbies only. How many the game draws is in its settings by the number
  of players (`simple_lighting_pass` of the 'perf' tag), and the four-player settings the console takes for the rest fade them all
  out: the lobbies' figures were black without their lamps. In a level the lamps are in the baked light too; drawing them again
  took 14 ms of 72 a frame at the start of Tsavo Highway. An object takes a light at the middle of its model, not at its feet, and
  with all nine terms: with four, a strong lamp took light away from the far side.

## The main menu as the Xbox 360 shows it (2026-12-30)

- **Its light is converted like the levels'**, at the one exposure its camera fx tag holds (0).
- **Its camera effects were never applied.** The exposure's hook leaves the menu before `setup_camera_fx_parameters`, so the
  start-up's values stood: a bloom of 0.18 instead of the tag's 0.54, which is the veil over the whole picture.
- **The bloom** (`xr_game_screen_bloom`) is two of the engine's three sizes, copies of the frame at 40x30 and 5x4 laid over it by
  "screen", and only for the light a picture gives off itself from 0.3 on: the menu, no level.
- **The screen effect** has its saturation, colour and contrast. DROPPED: hue.
- **The blue** is what a television shows. The Xbox 360 converts its ramp to the display's: none for VGA, BT.709 for an HDTV, which
  the menu's well-known pictures were taken on. `TELEVISION` in `xr_game.c` is that, for the effect's colour alone.
- 30 frames a second on the 64 MB console, in the menu and in the lobbies.

## Consoles with less memory than ours, and a section's own pages first (2026-12-29)

- **How much of the 64 MB the game gets depends on the BIOS.** Ours (kernel 1.0.5838.1) leaves 44,728 KB after the program is
  loaded, a tester's (1.0.8008.135) 43,472, the emulator's about 43,850. The pool is what is free less a margin the renderer, the
  sound and the kernel use up in a level (100 to 350 KB are left on the console), so all of the difference was the page cache's.
  What the pool is short of `PAGER_POOL_SEEN` now comes off the pager's own memory (1 MB, down to 320 KB) and then off the tables'
  (1 MB, down to 384 KB): the graphics keep the room the levels were played with down to 1,344 KB less than ours.
- **A zone set's pages are of two kinds**, by their reservation: 3, what it needs now; 2, what it will need (cutscenes and designer
  zones of it that are not on yet), read ahead and locked in memory like the first. Halo's zone sets 6 and 7, entered from the one
  before, stopped with "does not fit" on any console of 64 MB, for a few KB, with 0.5 to 1.3 MB of the second kind in memory. Where
  the two do not fit together the second go before the load (`xbox_page_cache_forget_later`) and are read when their zone is on.
- **The report** says what held the memory without being required, and its screen leaves with START (it wanted the power switch).
- `HALO3_XBOX_POOL_MARGIN_MB` takes KB from 1024 on: in the emulator 11008 is the tester's console.
