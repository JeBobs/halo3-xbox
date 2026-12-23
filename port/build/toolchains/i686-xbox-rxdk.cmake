# The original Xbox over RXDK (stock XDK 5849): 32-bit x86 with the MS ABI,
# Pentium III (SSE1, x87 for doubles), linked natively on Windows via lld-link
# and imagebld.exe (port/xbox/build/link-xbox-rxdk.py).
#
#   cmake -S port/build -B build-xbox-rxdk -G Ninja --toolchain port/build/toolchains/i686-xbox-rxdk.cmake
#   ninja -C build-xbox-rxdk halo3_xbox halo3_runtime
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86)
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET i386-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET i386-pc-windows-msvc)
set(CMAKE_LINKER lld-link)
set(HALO3_PORT_TARGET xbox)
set(HALO3_XBOX_SDK rxdk CACHE STRING "Original Xbox SDK backend: rxdk or nxdk")
# Compiler checks would try to link before the port has a runtime.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
