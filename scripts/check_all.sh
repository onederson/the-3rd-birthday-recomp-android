#!/bin/bash
# Quick gate without a device: Java compiles + Android runtime C compiles (syntax, arm64).
#   bash scripts/check_all.sh
cd "$(dirname "$0")/.."
bash scripts/android_java_check.sh || exit 1
bash scripts/android_syntax.sh runtime/src/rt/platform/android/*.c $(ls runtime/src/rt/gui.c runtime/src/rt/ge.c runtime/src/rt/hle.c runtime/src/rt/gpu_sdl3vk/sdl3vk.c) >/dev/null || { bash scripts/android_syntax.sh runtime/src/rt/platform/android/*.c runtime/src/rt/gui.c runtime/src/rt/ge.c runtime/src/rt/hle.c runtime/src/rt/gpu_sdl3vk/sdl3vk.c | grep -v '^ok'; exit 1; }
echo "check_all ok"
