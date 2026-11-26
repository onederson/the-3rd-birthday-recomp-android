#!/bin/bash
# Syntax/semantic check of the runtime for Android arm64 (no link). Exit 0 = all files compile.
#   bash scripts/android_syntax.sh [file.c ...]     (default: the Android runtime file list)
set -u
cd "$(dirname "$0")/.."
SDK="${ANDROID_SDK_ROOT:-$LOCALAPPDATA/Android/Sdk}"
NDK="${ANDROID_NDK:-$SDK/ndk/30.0.16248370}"
TC="$NDK/toolchains/llvm/prebuilt/windows-x86_64"
CC="$TC/bin/clang.exe"
INC=build/android_inc
# build/ is not in git: in a worktree use the main checkout's copy
MAIN="${T3B_MAIN:-/c/Users/Vendel/Desktop/Projetos/13birthdy/port}"
GEN=build/ULUS10567
[ -d "$GEN" ] || GEN="$MAIN/build/ULUS10567"
[ -d "$INC/SDL3" ] || [ ! -d "$MAIN/$INC/SDL3" ] || INC="$MAIN/$INC"
if [ ! -d "$INC/SDL3" ]; then mkdir -p "$INC"; cp -r /c/Users/Vendel/tools/msys64/ucrt64/include/SDL3 "$INC/"; fi
if [ ! -f "$INC/xxhash.h" ]; then cp /c/Users/Vendel/tools/msys64/ucrt64/include/xxhash.h "$INC/"; fi
RT=runtime/src/rt
FILES=("$@")
if [ ${#FILES[@]} -eq 0 ]; then
  FILES=(recomp.c vfpu_interp.c hle.c hle_ext.c sched.c iso.c mpeg.c pgf.c gui.c audio.c
         savedata.c atrac_hle.c sas_hle.c twinstick.c mods.c cheats.c ctrl_server.c funcdiff.c
         game_glue.c gpu_sdl3vk/sdl3vk.c gpu_sdl3vk/ge_gpu.c gpu_sdl3vk/texpack_ppsspp.c
         platform/win_compat.c)
  FILES=("${FILES[@]/#/$RT/}")
fi
fail=0
for f in "${FILES[@]}"; do
  [ -f "$f" ] || { echo "MISSING $f"; fail=1; continue; }
  out=$("$CC" --target=aarch64-linux-android29 -fsyntax-only -std=gnu11 -DSR_SDL3VK -D_GNU_SOURCE \
        -I"$RT" -I"$RT/platform" -I"$INC" -I "$GEN" -w -Werror=implicit-function-declaration \
        -Werror=int-conversion -Werror=incompatible-pointer-types "$f" 2>&1)
  if [ $? -ne 0 ]; then echo "FAIL $f"; echo "$out" | grep -E 'error' | head -15; fail=1; else echo "ok   $f"; fi
done
exit $fail
