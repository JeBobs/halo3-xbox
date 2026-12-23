# The original Xbox build (included by port/build/CMakeLists.txt when HALO3_PORT_TARGET is xbox, after halo3_game,
# halo3_runtime and halo3_data are declared).
#
# halo3_game     the decompiled game (tu/), compiled as for the PC (MS ABI, the Xbox 360 SDK headers), Pentium III.
# halo3_runtime  the port's shared host code (port/sdk/*/*.c) that the console keeps, plus the console's own platform
#                files (port/sdk/*/*_xbox.c), against nxdk's C library and Win32 subset.
# halo3_sdk      SDK implementations built like the game (port/sdk/*/*.cpp) that the console keeps; the D3D device is
#                the console's own (port/xbox/render).
# halo3_xbox     the console layer (port/xbox/src: memory, video, GPU push buffer, input, sound, network, crash
#                screen; after JackTulli/halo-ce-universal port/xbox) and the renderer (port/xbox/render).
# The XBE is linked by port/xbox/build/link-xbox.sh.

set(HALO3_XBOX "${HALO3_PORT}/xbox")
if(NOT DEFINED HALO3_XBOX_SDK)
  if(DEFINED ENV{RXDK_LIBS} AND NOT DEFINED ENV{NXDK_DIR})
    set(HALO3_XBOX_SDK rxdk CACHE STRING "Original Xbox SDK backend: rxdk or nxdk")
  else()
    set(HALO3_XBOX_SDK nxdk CACHE STRING "Original Xbox SDK backend: rxdk or nxdk")
  endif()
endif()

if(HALO3_XBOX_SDK STREQUAL "rxdk")
  if(DEFINED ENV{RXDK_LIBS})
    file(TO_CMAKE_PATH "$ENV{RXDK_LIBS}" HALO3_RXDK_DIR)
  else()
    set(HALO3_RXDK_DIR "C:/Program Files (x86)/RXDK/xbox")
  endif()
  string(REGEX REPLACE "/+$" "" HALO3_RXDK_DIR "${HALO3_RXDK_DIR}")
  if(NOT EXISTS "${HALO3_RXDK_DIR}/lib/xboxkrnl.lib")
    message(FATAL_ERROR "RXDK not found at ${HALO3_RXDK_DIR}: set RXDK_LIBS")
  endif()
  message(STATUS "halo3: Xbox build over RXDK at ${HALO3_RXDK_DIR}")
  set(halo3_backend_includes
      "${HALO3_XBOX}/rxdk/include"
      "${HALO3_RXDK_DIR}/include")
  set(halo3_backend_system_includes)
  set(halo3_backend_defines _XBOX XBOX _X86_ WIN32_LEAN_AND_MEAN _NTOS_ _MT NDEBUG HALO3_RXDK=1)
  set(halo3_backend_flags
      -U_DLL
      -fms-extensions -fms-compatibility -fms-compatibility-version=13.10
      -fno-exceptions -Wno-builtin-macro-redefined
      -Wno-microsoft-include -Wno-pragma-pack -Wno-ignored-pragmas
      -Wno-deprecated-declarations -Wno-writable-strings
      -Wno-microsoft-cast -Wno-unknown-pragmas -Wno-extra-tokens
      -Wno-nonportable-include-path -Wno-typedef-redefinition
      -Wno-comment -Wno-ignored-pragma-intrinsic
      -Wno-missing-prototype-for-cc -Wno-incompatible-library-redeclaration
      "SHELL:-include rxdk_compat.h")
else()
  if(NOT DEFINED ENV{NXDK_DIR})
    message(FATAL_ERROR "NXDK_DIR is not set: build inside localhost/halo3-xbox-build (port/xbox/container)")
  endif()
  set(HALO3_NXDK "$ENV{NXDK_DIR}")
  message(STATUS "halo3: Xbox build over nxdk at ${HALO3_NXDK}")

  # What nxdk's compiler wrapper (bin/nxdk-cc) gives every unit, less -fno-builtin and -nostdlib (the link decides the
  # libraries): its C library (PDCLib), its Win32 subset, its MSVC runtime pieces and the kernel's declarations.
  set(halo3_backend_includes
      "${HALO3_NXDK}/lib"
      "${HALO3_NXDK}/lib/xboxrt/libc_extensions"
      "${HALO3_NXDK}/lib/pdclib/platform/xbox/include"
      "${HALO3_NXDK}/lib/winapi"
      "${HALO3_NXDK}/lib/xboxrt/vcruntime")
  set(halo3_backend_system_includes "${HALO3_NXDK}/lib/pdclib/include")
  set(halo3_backend_defines NXDK __STDC__=1)
  set(halo3_backend_flags -ffreestanding -U__STDC_NO_THREADS__ -fno-exceptions -Wno-builtin-macro-redefined)
endif()
set(halo3_nxdk_includes ${halo3_backend_includes})
set(halo3_nxdk_system_includes ${halo3_backend_system_includes})
set(halo3_nxdk_defines ${halo3_backend_defines})
set(halo3_nxdk_flags ${halo3_backend_flags})

# The Win32 calls that take a path (the game names the 360's drives: game:\, cache:, ...), the reads and writes
# (completion ports and the map header hooks), and getenv (nxdk's C library has no environment) reach the console
# layer's wrappers under these names (port/xbox/src/xbox_win32.c, xbox_runtime.c), which then call nxdk's own. The
# game, the SDK files and the shared runtime are compiled with them; the console layer is not.
set(halo3_xbox_renames
    CreateFileA=port_xbox_CreateFileA ReadFile=port_xbox_ReadFile WriteFile=port_xbox_WriteFile
    GetFileAttributesA=port_xbox_GetFileAttributesA GetFileAttributesExA=port_xbox_GetFileAttributesExA
    SetFileAttributesA=port_xbox_SetFileAttributesA CreateDirectoryA=port_xbox_CreateDirectoryA
    RemoveDirectoryA=port_xbox_RemoveDirectoryA DeleteFileA=port_xbox_DeleteFileA MoveFileA=port_xbox_MoveFileA
    CopyFileA=port_xbox_CopyFileA FindFirstFileA=port_xbox_FindFirstFileA
    GetDiskFreeSpaceExA=port_xbox_GetDiskFreeSpaceExA GetVolumeInformationA=port_xbox_GetVolumeInformationA
    SetFileInformationByHandle=port_xbox_SetFileInformationByHandle FlushFileBuffers=port_xbox_FlushFileBuffers
    getenv=port_xbox_getenv)
# HALO3_VMX_INLINE: the vector helpers inline (port/sdk/include/vectorintrinsics.h), for the game and the SDK code
target_compile_definitions(halo3_game PRIVATE ${halo3_xbox_renames} HALO3_VMX_INLINE=1)
# (h3_fps.py) The game with the compiler's own memcpy, memset, memcmp, strlen and sqrt: the shared flags'
# -fno-builtin (for the PC port's matching) made every small copy, clear and compare a call, and a call costs the
# console's emulated processor more than the copy. The same results (sqrt is correctly rounded either way). The
# library's sines, cosines, tangents, their inverses, exponentials, logarithms, powers and fmod stay calls, never
# folded at compile time, so the game's arithmetic is the PC builds' (co-op and network games).
# (build 94) The game's units, for the Pentium III:
# -slow-unaligned-mem-16: a structure of 16 bytes and more is copied with movups. clang takes the Pentium III for a
# processor where that is slow and copies with rep movs (tens of cycles before the first word: 163 of the game's 724
# are one 52-byte matrix) or four integer moves for each 16 bytes. The game only runs on threads, whose SSE registers
# the kernel keeps; the console layer (port/xbox/src), part of which runs in interrupts, does without this.
# -ffunction-sections: a function a section, so that the link leaves out those nothing calls (/opt:ref) and puts the
# ones a frame runs side by side (/order, port/xbox/build/function-order.txt).
target_compile_options(halo3_game PRIVATE "SHELL:-Xclang -target-feature -Xclang -slow-unaligned-mem-16"
  -ffunction-sections)
target_compile_options(halo3_game PRIVATE -fbuiltin
    -fno-builtin-sin -fno-builtin-sinf -fno-builtin-sinl -fno-builtin-cos -fno-builtin-cosf -fno-builtin-cosl
    -fno-builtin-tan -fno-builtin-tanf -fno-builtin-tanl -fno-builtin-asin -fno-builtin-asinf -fno-builtin-asinl
    -fno-builtin-acos -fno-builtin-acosf -fno-builtin-acosl -fno-builtin-atan -fno-builtin-atanf -fno-builtin-atanl
    -fno-builtin-atan2 -fno-builtin-atan2f -fno-builtin-atan2l -fno-builtin-sinh -fno-builtin-sinhf
    -fno-builtin-sinhl -fno-builtin-cosh -fno-builtin-coshf -fno-builtin-coshl -fno-builtin-tanh -fno-builtin-tanhf
    -fno-builtin-tanhl -fno-builtin-asinh -fno-builtin-asinhf -fno-builtin-asinhl -fno-builtin-acosh
    -fno-builtin-acoshf -fno-builtin-acoshl -fno-builtin-atanh -fno-builtin-atanhf -fno-builtin-atanhl
    -fno-builtin-exp -fno-builtin-expf -fno-builtin-expl -fno-builtin-exp2 -fno-builtin-exp2f -fno-builtin-exp2l
    -fno-builtin-expm1 -fno-builtin-expm1f -fno-builtin-expm1l -fno-builtin-log -fno-builtin-logf -fno-builtin-logl
    -fno-builtin-log2 -fno-builtin-log2f -fno-builtin-log2l -fno-builtin-log10 -fno-builtin-log10f
    -fno-builtin-log10l -fno-builtin-log1p -fno-builtin-log1pf -fno-builtin-log1pl -fno-builtin-logb
    -fno-builtin-logbf -fno-builtin-logbl -fno-builtin-pow -fno-builtin-powf -fno-builtin-powl -fno-builtin-cbrt
    -fno-builtin-cbrtf -fno-builtin-cbrtl -fno-builtin-hypot -fno-builtin-hypotf -fno-builtin-hypotl
    -fno-builtin-fmod -fno-builtin-fmodf -fno-builtin-fmodl -fno-builtin-remainder -fno-builtin-remainderf
    -fno-builtin-remainderl -fno-builtin-remquo -fno-builtin-remquof -fno-builtin-remquol -fno-builtin-erf
    -fno-builtin-erff -fno-builtin-erfl -fno-builtin-erfc -fno-builtin-erfcf -fno-builtin-erfcl -fno-builtin-tgamma
    -fno-builtin-tgammaf -fno-builtin-tgammal -fno-builtin-lgamma -fno-builtin-lgammaf -fno-builtin-lgammal
    -fno-builtin-sincos -fno-builtin-sincosf -fno-builtin-sincosl)

# --- halo3_runtime: the shared runtime files the console keeps ------------------------------------------------------
# Left out: the in-game Guide and its invites and lobby codes (guide*.c, invite.c, keyboard_ui), Bink video, voice chat
# (xhv), keyboard and mouse devices (their binding table, kbm_bindings.c, stays: the settings reader normalises the
# binding settings on every machine and uses the table's text), the XMA decoder and Waves effects (the converter turns
# sound into Xbox ADPCM), DLC packages (stfs), the PC's high-resolution text, the clipboard. xex_crypt.c stays:
# XHashMemory*, XeCrypt* and XexGetModuleSection (the maps' digests and signatures) are there. System Link (lan.c) and
# the client of the Live server (live.c) stay: their host side is the console layer's (port/xbox/src/nx_lan.c,
# nx_live.c, nx_tls.c), and both are upstream's own, so the console speaks to the PC port's builds and servers.
set(halo3_xbox_dropped_runtime
    online/invite.c xam/guide.c xam/guide_ingame.c xam/clipboard.c
    bink/bink_codec.c bink/bink_file.c bink/bink_xmp.c xhv/xhv_codec.c xhv/xhv_voice.c
    input/keyboard_mouse.c
    kernel/stfs.c runtime/hd_font.c)
get_target_property(halo3_runtime_all halo3_runtime SOURCES)
set(halo3_runtime_kept)
foreach(source IN LISTS halo3_runtime_all)
  file(RELATIVE_PATH rel "${HALO3_PORT}/sdk" "${source}")
  if(NOT rel IN_LIST halo3_xbox_dropped_runtime)
    list(APPEND halo3_runtime_kept "${source}")
  endif()
endforeach()
set_property(TARGET halo3_runtime PROPERTY SOURCES ${halo3_runtime_kept})
# xapi_io.c's SleepEx (the game's alertable wait, which runs its completion routines) is the link's one SleepEx:
# it comes before nxdk's, whose own Sleep is SleepEx(ms, FALSE). Its plain Sleep must therefore not be nxdk's
# (the two would call each other until the stack ran out): it is the console layer's, straight to the kernel
# (port/xbox/src/xbox_win32.c).
set_source_files_properties("${HALO3_PORT}/sdk/kernel/xapi_io.c" PROPERTIES COMPILE_DEFINITIONS "Sleep=port_xbox_Sleep")
target_compile_definitions(halo3_runtime PRIVATE ${halo3_nxdk_defines} PORT_XBOX=1 ${halo3_xbox_renames})
target_compile_options(halo3_runtime PRIVATE ${halo3_nxdk_flags})
target_include_directories(halo3_runtime PRIVATE "${HALO3_XBOX}/include" ${halo3_nxdk_includes})
target_include_directories(halo3_runtime SYSTEM PRIVATE ${halo3_nxdk_system_includes})
list(LENGTH halo3_runtime_kept halo3_runtime_count)
message(STATUS "halo3: Xbox runtime: ${halo3_runtime_count} files")

# --- halo3_sdk: SDK implementations built like the game -------------------------------------------------------------
# The null device (port/sdk/d3d/null_device.cpp) stays: it is the shadow D3D device the game's inline D3D code writes
# into, with resources backed by real allocations; its calls into the PC's Vulkan frontend (port_vk_*) are the
# console's no-ops (port/xbox/src/vk_null.c) and our renderer draws from the seams (port/xbox/RENDERER.md). The
# XAudio engine stays too (a software mixer; its host output is port/sdk/audio/audio_xbox.c).
# D3DX's image file calls stay as well (d3dx_image.cpp and its JPEG and PNG coders): the lobbies decode each map's
# preview picture (maps/images/*.blf) with D3DXLoadSurfaceFromFileInMemory, and without it Custom Games stopped at
# "not implemented" as soon as a map with a picture was on the disc.
# Left out: the PC renderer, Bink, voice chat, the Guide and
# keyboard screens.
file(GLOB halo3_sdk_sources CONFIGURE_DEPENDS "${HALO3_PORT}/sdk/*/*.cpp")
list(FILTER halo3_sdk_sources EXCLUDE REGEX
     "/sdk/(d3d/(vulkan|gpu|xenos|d3d12)[^/]*|bink/[^/]*|xhv/[^/]*|online/(guide_ui|keyboard_ui))\\.cpp$")
add_library(halo3_sdk OBJECT ${halo3_sdk_sources})
target_compile_definitions(halo3_sdk PRIVATE ${halo3_defines} PORT_XBOX=1 HALO3_VMX_INLINE=1 ${halo3_xbox_renames} _In_=)
target_compile_options(halo3_sdk PRIVATE ${halo3_flags} -include "${HALO3_PORT}/sdk/runtime/port_abi.h")
target_include_directories(halo3_sdk PRIVATE ${halo3_includes})
target_include_directories(halo3_sdk SYSTEM PRIVATE ${halo3_system_includes})
list(LENGTH halo3_sdk_sources halo3_sdk_count)
message(STATUS "halo3: Xbox SDK implementations: ${halo3_sdk_count} files")

# (h3_v9.py) the data converters (port/data) as the console's: v0.9.0's tag conversion makes no big-endian snapshot
# there (port/data/cache_swap.cpp, #if defined(PORT_XBOX))
target_compile_definitions(halo3_data PRIVATE PORT_XBOX=1)
if(HALO3_XBOX_SDK STREQUAL "rxdk")
  target_compile_definitions(halo3_data PRIVATE ${halo3_backend_defines})
  target_compile_options(halo3_data PRIVATE ${halo3_backend_flags})
  target_include_directories(halo3_data PRIVATE ${halo3_backend_includes})
endif()

# --- halo3_xbox: the console layer ----------------------------------------------------------------------------------
# port/xbox/src: plain C over nxdk's or RXDK's headers (nx.h is its interface: memory, files, threads, the GPU push
# buffer, video modes, controllers, sound, network, the crash screen).
file(GLOB halo3_xbox_sources CONFIGURE_DEPENDS "${HALO3_XBOX}/src/*.c")
list(FILTER halo3_xbox_sources EXCLUDE REGEX "/d3d8_nv2a\\.c$")
if(HALO3_XBOX_SDK STREQUAL "rxdk")
  # Exclude NXDK-only backends replaced by port/xbox/rxdk/*.cpp and RXDK libcmt.lib.
  list(FILTER halo3_xbox_sources EXCLUDE REGEX
       "/(nx_gpu|nx_video|nx_input|nx_audio|nx_apu|nx_net|nx_lan|nx_live|nx_stdlib|crt_printf|xbox_wide)\\.c$")
  file(GLOB halo3_xbox_rxdk_sources CONFIGURE_DEPENDS "${HALO3_XBOX}/rxdk/*.cpp")
  list(FILTER halo3_xbox_rxdk_sources EXCLUDE REGEX "/rx_smoke_main\\.cpp$")
  set_source_files_properties(${halo3_xbox_rxdk_sources} PROPERTIES COMPILE_OPTIONS
      "-std=c++17;-fno-rtti;-fno-threadsafe-statics;-fno-sized-deallocation;-Wno-dynamic-exception-spec")
  list(APPEND halo3_xbox_sources ${halo3_xbox_rxdk_sources})
endif()
# port/xbox/render: the console's renderer (xr.h; port/xbox/render/README.md), plain C over nx.h as well
file(GLOB halo3_xbox_render_sources CONFIGURE_DEPENDS "${HALO3_XBOX}/render/*.c")
add_library(halo3_xbox OBJECT ${halo3_xbox_sources} ${halo3_xbox_render_sources})
# (h3_fps.py) the renderer's files with the compiler's own memcpy, memset and memcmp (small copies and compares of
# its state caches inline); not port/xbox/src, whose nx_string.c is the memcpy itself
set_source_files_properties(${halo3_xbox_render_sources} PROPERTIES COMPILE_OPTIONS "-fbuiltin")
target_compile_definitions(halo3_xbox PRIVATE ${halo3_nxdk_defines} PORT_XBOX=1)
if(NOT HALO3_XBOX_SDK STREQUAL "rxdk")
  target_compile_definitions(halo3_xbox PRIVATE "USBH_USE_EXTERNAL_CONFIG=\"usbh_config_xbox.h\"")
  # The image's lwIP was built with these options (container/Containerfile); several change its structures (the
  # loopback fields and client data of struct netif, the socket table that sizes fd_set), so the files that include
  # its headers are compiled with the same ones.
  file(STRINGS "${HALO3_XBOX}/container/nxdk-patches/lwip-options.txt" halo3_lwip_options_text)
  separate_arguments(halo3_lwip_options UNIX_COMMAND "${halo3_lwip_options_text}")
else()
  set(halo3_lwip_options)
endif()
# -mno-implicit-float: no SSE register behind the code's back (structure copies, zeroed locals). Some of this runs
# from interrupts and deferred calls (controllers, sound, the copy routines nxdk's drivers call), where the
# kernel has not saved the interrupted thread's floating-point state.
# (build 94) -ffunction-sections: as for the game's units above (/opt:ref and /order in link-xbox.sh)
target_compile_options(halo3_xbox PRIVATE ${halo3_nxdk_flags} -fms-extensions -mno-implicit-float -ffunction-sections
                       ${halo3_lwip_options})
# Control D of port/xbox/tests: the whole executable with nxdk's hello sample as its first act (nx_crash.c).
option(HALO3_XBOX_CONTROL "Build the start-up control: the executable prints hello and runs nothing else" OFF)
if(HALO3_XBOX_CONTROL)
  target_compile_definitions(halo3_xbox PRIVATE NX_CONTROL_HELLO=1)
endif()
if(HALO3_XBOX_SDK STREQUAL "rxdk")
  target_include_directories(halo3_xbox PRIVATE "${HALO3_XBOX}/rxdk" "${HALO3_XBOX}/src" "${HALO3_XBOX}/include"
                             ${halo3_nxdk_includes} "${HALO3_XBOX}/third_party/bearssl/inc")
else()
  target_include_directories(halo3_xbox PRIVATE "${HALO3_XBOX}/src" "${HALO3_XBOX}/include" ${halo3_nxdk_includes}
                             "${HALO3_NXDK}/lib/net/lwip/src/include" "${HALO3_NXDK}/lib/net/nforceif/include"
                             "${HALO3_NXDK}/lib/usb/libusbohci/inc" "${HALO3_NXDK}/lib/usb/libusbohci_xbox/"
                             "${HALO3_XBOX}/third_party/bearssl/inc")
  target_include_directories(halo3_xbox SYSTEM PRIVATE ${halo3_nxdk_system_includes})
endif()

# --- halo3_bearssl: TLS for the console's HTTPS (port/xbox/src/nx_tls.c; port/xbox/third_party/bearssl/README.md) ---
# For the Pentium III over nxdk's C library: none of BearSSL's x86 extensions or system services (nx_tls.c gives it
# the clock and the entropy), each function and datum in a section of its own so that the link (/opt:ref) keeps only
# what nx_tls.c reaches. link-xbox.sh links its objects with the console layer's.
file(GLOB halo3_bearssl_sources CONFIGURE_DEPENDS "${HALO3_XBOX}/third_party/bearssl/src/*.c"
     "${HALO3_XBOX}/third_party/bearssl/src/*/*.c")
add_library(halo3_bearssl OBJECT ${halo3_bearssl_sources})
target_compile_definitions(halo3_bearssl PRIVATE ${halo3_nxdk_defines} BR_AES_X86NI=0 BR_SSE2=0 BR_RDRAND=0
                           BR_POWER8=0 BR_INT128=0 BR_UMUL128=0 BR_64=0 BR_USE_URANDOM=0 BR_USE_GETENTROPY=0
                           BR_USE_UNIX_TIME=0 BR_USE_WIN32_RAND=0 BR_USE_WIN32_TIME=0
                           # (no compiler-specific paths: with them the x86 units include the MSVC intrin.h,
                           # which nxdk's headers do not take; their x86 code is off above in any case)
                           BR_GCC=0 BR_CLANG=0 BR_MSC=0)
target_compile_options(halo3_bearssl PRIVATE ${halo3_nxdk_flags} -mno-implicit-float -ffunction-sections
                       -fdata-sections -O2 -w)
target_include_directories(halo3_bearssl PRIVATE "${HALO3_XBOX}/third_party/bearssl/inc"
                           "${HALO3_XBOX}/third_party/bearssl/src" ${halo3_nxdk_includes})
target_include_directories(halo3_bearssl SYSTEM PRIVATE ${halo3_nxdk_system_includes})
if(HALO3_XBOX_SDK STREQUAL "rxdk")
  # -O2 avoids -O3 unroll/inline bloat on 1,097 Halo 3 units (better PIII 16 KB I-cache & smaller XBE);
  # -fdata-sections lets MSVC link.exe /opt:ref strip dead static/global arrays across all targets.
  target_compile_options(halo3_game PRIVATE -O2 -fdata-sections)
  target_compile_options(halo3_sdk PRIVATE -fdata-sections)
  target_compile_options(halo3_runtime PRIVATE -fdata-sections)
  target_compile_options(halo3_data PRIVATE -fdata-sections)
  target_compile_options(halo3_xbox PRIVATE -fdata-sections)
  set_target_properties(halo3_game halo3_sdk halo3_data halo3_xbox halo3_bearssl halo3_runtime
                        PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
# (built with the console layer, so the scripts that build "halo3_xbox" build it too)
target_sources(halo3_xbox PRIVATE $<TARGET_OBJECTS:halo3_bearssl>)
