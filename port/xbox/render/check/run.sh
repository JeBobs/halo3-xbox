#!/bin/bash
# port/xbox/render/check/run.sh: builds and runs mesh_check.c (and meter_check.c), checks of the renderer's arithmetic on the build
# machine (no GPU, no console, no emulator), with the clang the port is built with (Windows: "long" is 32 bits, as on
# the console). Run from anywhere: port/xbox/render/check/run.sh
# The console's own headers are replaced by a few stubs written below. Objects go to build-xbox-rxdk/check.
set -e
render=$(cd "$(dirname "$0")/.." && pwd)
out=$render/../../../build-xbox-rxdk/check
mkdir -p "$out/stub/xboxkrnl"
cd "$out"
cat > stub/nx.h <<STUB
#ifndef STUB_NX_H
#define STUB_NX_H
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
extern unsigned long *nx_gpu_put;
unsigned long *nx_gpu_reserve(unsigned long dwords);
void nx_gpu_end(unsigned long *end);
void *nx_physical_alloc(unsigned long size, unsigned long physical_address, unsigned long alignment, unsigned long protect);
void nx_physical_free(void *address);
unsigned long long nx_microseconds(void);
char *port_xbox_getenv(const char *name);
#define NX_PICTURE_COLUMNS 36
#define NX_PICTURE_ROWS 20
const unsigned long *nx_gpu_picture(void);
void nx_gpu_count_begin(void);
void nx_gpu_count_end(unsigned long slot);
int nx_gpu_count(unsigned long slot, unsigned long *pixels);
#endif
STUB
printf "#define PAGE_READWRITE 4\n#define PAGE_WRITECOMBINE 0x400\n" > stub/windows.h
: > stub/xboxkrnl/xboxkrnl.h
render=$(cygpath -m "$render" 2>/dev/null || echo "$render")
FLAGS=(-m32 -O1 -Istub -I"$render" -Wall -Wno-unused-parameter -Wno-format -Wno-deprecated-declarations)
clang "${FLAGS[@]}" -c "$render/xr_mesh.c" -o xr_mesh.o
clang "${FLAGS[@]}" -c "$render/xr_fog.c" -o xr_fog.o
clang "${FLAGS[@]}" -Dxr_mesh_draw=check_mesh_draw -c "$render/xr_test.c" -o xr_test.o
clang "${FLAGS[@]}" -c "$render/check/mesh_check.c" -o mesh_check.o
clang "${FLAGS[@]}" -c "$render/xr_glow.c" -o xr_glow.o
clang -m32 mesh_check.o xr_mesh.o xr_glow.o xr_fog.o xr_test.o -o mesh_check.exe
./mesh_check.exe
# the HUD's meters (xr_meter.c) against the original's rules
clang "${FLAGS[@]}" "$render/check/meter_check.c" "$render/xr_meter.c" -o meter_check.exe
./meter_check.exe
# the memory of the water's meshes (xr_water.c; what the check does not call stays unresolved)
clang "${FLAGS[@]}" -Wno-unused-function "$render/check/water_check.c" -o water_check.exe -Xlinker -force:unresolved > water_check.log 2>&1 || { cat water_check.log; exit 1; }
./water_check.exe
# the copies meshes are drawn from (xr_copies.c)
clang "${FLAGS[@]}" "$render/check/copies_check.c" -o copies_check.exe -Xlinker -force:unresolved > copies_check.log 2>&1 || { cat copies_check.log; exit 1; }
./copies_check.exe
# how bright a picture is, for the exposure (xr_exposure.c)
clang "${FLAGS[@]}" "$render/check/exposure_check.c" "$render/xr_exposure.c" -o exposure_check.exe
./exposure_check.exe
# the glows' pixel stages (xr_glow.c) against the engine's formulas
clang "${FLAGS[@]}" "$render/check/glow_check.c" "$render/xr_glow.c" -o glow_check.exe
./glow_check.exe
# the ambient occlusion's passes (xr_ao.h) over a made scene
clang "${FLAGS[@]}" -O2 "$render/check/ao_check.c" -o ao_check.exe
./ao_check.exe
# the part of the picture active camouflage copies (xr_game.c; what the check does not call stays unresolved)
clang "${FLAGS[@]}" -Wno-unused-function "$render/check/camo_check.c" -o camo_check.exe -Xlinker -force:unresolved > camo_check.log 2>&1 || { cat camo_check.log; exit 1; }
./camo_check.exe
