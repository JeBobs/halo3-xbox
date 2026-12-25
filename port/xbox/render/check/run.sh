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
#endif
STUB
echo "#define PAGE_READWRITE 4" > stub/windows.h
: > stub/xboxkrnl/xboxkrnl.h
render=$(cygpath -m "$render" 2>/dev/null || echo "$render")
FLAGS=(-m32 -O1 -Istub -I"$render" -Wall -Wno-unused-parameter -Wno-format -Wno-deprecated-declarations)
clang "${FLAGS[@]}" -c "$render/xr_mesh.c" -o xr_mesh.o
clang "${FLAGS[@]}" -c "$render/xr_fog.c" -o xr_fog.o
clang "${FLAGS[@]}" -Dxr_mesh_draw=check_mesh_draw -c "$render/xr_test.c" -o xr_test.o
clang "${FLAGS[@]}" -c "$render/check/mesh_check.c" -o mesh_check.o
clang -m32 mesh_check.o xr_mesh.o xr_fog.o xr_test.o -o mesh_check.exe
./mesh_check.exe
# the HUD's meters (xr_meter.c) against the original's rules
clang "${FLAGS[@]}" "$render/check/meter_check.c" "$render/xr_meter.c" -o meter_check.exe
./meter_check.exe
