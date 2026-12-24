# halo3-xbox: RXDK Migration & Sunder-Grade NV2A Roadmap

Concrete architecture plan for **Phase 2 (RXDK migration)** and **Phase 3
(Sunder-grade NV2A GPU pipeline)**, building on the Phase 1 diagnostics contract
in [xbox_diag.h](include/xbox_diag.h).

---

## Phase 2 — Migrate Platform & Build Layer from NXDK to RXDK

### 2.1 Toolchain & Build (Mirroring Sunder's `Makefile.xbox`)
- Use host **Clang (`-target i386-pc-windows-msvc -march=pentium3`) + `lld-link`
  + `cxbe`** against `RXDK_LIBS` (`C:\Program Files (x86)\RXDK\xbox\`).
- Run `python port/xbox/tools/rxdk_check.py` as a preflight check.
- Link retail RXDK libs: `libcmt.lib`, `oldnames.lib`, `xapilib.lib`,
  `d3d8.lib`, `d3dx8.lib`, `xgraphics.lib`, `dsound.lib`, **`xonline.lib`**
  (never `xonlineS.lib`, which drops untrusted LAN/PC traffic), `xboxkrnl.lib`.
- Keep RXDK headers (`xtl.h`, `d3d8.h`, `xgraphics.h`, `dsound.h`,
  `winsockx.h`) strictly isolated inside `port/xbox/src` and `port/xbox/render`
  behind plain-C `nx.h` / `xbox_diag.h` / `xr.h` / `xr_game.h`. Keep the
  `port_xbox_*` Win32 macro renames on `halo3_game` so nothing collides with
  `xapilib.lib`.
- Keep `/safeseh:no /merge:.edata=.edataxb /base:0x00010000` and the
  `xbe_sse_alignment_check.py` post-link gate.

### 2.2 Flipped 128 MB Pool Layout for Retail `d3d8.lib`
- Retail Halo 3 maps are prelinked at `0xBC000000–0xBFC00000`, so keep the
  custom page-table mapper (`reserve_pool` in `nx_kernel.c`, using only
  `xboxkrnl.lib` exports).
- **Flip the physical backing order:**
  - **Upper 64 MB (128 MB consoles):** CPU-only game state, Havok, tag data.
  - **Low 64 MB (DMA-reachable by retail `d3d8.lib`):** Streamed GPU textures,
    vertex/index buffers, write-combined texture/vertex staging caches, and
    render targets.
- Use `XPhysicalAllocEx` / `PAGE_WRITECOMBINE` for all GPU-read buffers and
  register in-place assets with `XGSetTextureHeader` /
  `XGSetVertexBufferHeader` — eliminating CPU copies and `wbinvd` permanently.

### 2.3 Subsystem Replacements
- `nx_gpu.c` / `nx_video.c` → RXDK `Direct3DCreate8` + `IDirect3DDevice8`
  (`D3DFMT_F24S8` float-Z, real `InsertFence`/`BlockOnFence`, `SetRenderTarget`).
- `nx_apu.c` / `nx_audio.c` → `dsound.lib` MCPX APU hardware ADPCM mixing (done: `rxdk/rx_audio.cpp`).
- `nx_input.c` → `xapilib.lib` (`XInitDevices`, `XInputGetState`).
- `nx_net.c` → `xonline.lib` (`XNetStartup` with `XNET_STARTUP_BYPASS_SECURITY`).
- Remove the three custom NXDK patches (`pbkit`, `lwIP`, `libusbohci`).

### 2.4 Sunder Diagnostics, Remote Control & Crash Integration
- Implement the Phase 2 extension points documented in `xbox_diag.h`:
  - `RemoteControl` TCP port **1001** (`LOGS`, `SHOT`, `EXIT`, `PERF`),
    matching Sunder's `Engine/Net/RemoteControl.cpp` and
    `Engine/Platform/Xbox/XboxRemoteTransport.cpp`.
  - Structured `T:\crash_dump.txt` with `halo3.map` symbolication and optional
    `libsmb2` SMB upload (`crash_upload.cfg`).
  - Sunder Launcher FTP deploy workflow (no more ISO repacks per test).

---

## Phase 3 — Sunder-Grade NV2A Renderer & Asset Converter

### 3.1 Core Pipeline & Performance
- **In-place vertex & index buffers:** Replace inline `NV097_ARRAY_ELEMENT16`
  pushbuffer writes in `xr_mesh.c` with `DrawIndexedPrimitive` over in-place
  `D3DIndexBuffer` / `D3DVertexBuffer`.
- **Write-combined GPU memory:** Allocate texture cache, dynamic buffers, and
  water/particle staging as `PAGE_WRITECOMBINE`; upload via `XGSwizzleRect` +
  `sfence`. Zero `wbinvd` calls.
- **Native `D3DVSDT_NORMPACKED3` normals offline:** Update
  `port/xbox/tools/h3x_geometry.py` to convert Halo 3's `10:11:11` (`DHenN3`)
  normals/tangents offline into NV2A's native 4-byte `11:11:10` signed
  `D3DVSDT_NORMPACKED3`. Delete runtime CPU `normals_build` in `xr_mesh.c` and
  reclaim **1 MB of low contiguous RAM**.
- **24-bit floating-point depth (`D3DFMT_F24S8`):** Matches Halo 3's reversed-Z
  projection (`near=1, far=0`) directly and fixes distant z-fighting.
- **State-sorted submission & single-walk scene pass:** Sort draws by
  shader/material state (mirroring Sunder's `RenderSubmissionOrder`), split
  1-bone vs. 4-bone GPU skinning vertex programs, and merge `render_albedo()` /
  `render_static_lighting()` into one CPU visibility walk.

### 3.2 Visual Quality (Porting Sunder's Proven NV2A Techniques)
- **DL1-Texel directional lightmaps + normal maps:** Convert Halo 3 DXN normal
  maps offline to NV2A signed `Q8W8V8U8`/`V8U8`, and bake SH layers 0–7 into
  Sunder's `(B, D)` pair evaluated in 1 pass via register combiners.
- **Additive dynamic normal-mapped lights:** Re-enable
  `lights_view->build_simple_light_draw_list()` and render nearby muzzle
  flashes, plasma, and explosions using Sunder's `DynamicNormalLightXboxVS` +
  combiner PS.
- **Cubemap & bump-env reflections:** Support Halo 3 cubemaps with
  `PS_TEXTUREMODES_CUBEMAP` / `BUMPENVMAP` + Fresnel/F0 scaling (mirroring
  Sunder's `suReflectionAmbientPS` / `suPBREnvironmentPS`).
- **256×256 `D3DFMT_D16` hardware shadow maps (128 KB):** Port Sunder's
  `FlashlightShadowReceiver*` / `GPUSkinFlashlightShadow*` for dynamic/actor
  shadows.
- **Texture budget upgrades:** Raise default `HALO3_XBOX_TEXTURE_SIDE` on
  128 MB consoles (up to 256×256), add `P8` palettized texture support for
  UI/HUD/emblems/masks, and use real D3D8 offscreen render targets where needed
  (HUD text widgets, emblems, scopes/model widgets).
