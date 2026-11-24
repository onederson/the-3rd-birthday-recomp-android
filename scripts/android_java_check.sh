#!/bin/bash
# Compiles the app's Java (GameActivity, TouchControls, ...) against android.jar and the SDL3
# Java sources, without Gradle or the native build. Exit 0 = compiles.
#   bash scripts/android_java_check.sh
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${ANDROID_HOME:-$LOCALAPPDATA/Android/Sdk}"
[ -d "$SDK" ] || SDK="/c/Users/$USERNAME/AppData/Local/Android/Sdk"
JAR="$SDK/platforms/android-36/android.jar"
# android/deps is not in git: in a worktree use the main checkout's copy
SDLJ="$ROOT/android/deps/SDL3-3.4.20/android-project/app/src/main/java"
[ -d "$SDLJ" ] || SDLJ="${T3B_MAIN:-/c/Users/Vendel/Desktop/Projetos/13birthdy/port}/android/deps/SDL3-3.4.20/android-project/app/src/main/java"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
javac -encoding UTF-8 -nowarn -source 17 -target 17 -cp "$JAR" -d "$OUT" \
  $(find "$ROOT/android/app/src/main/java" -name '*.java') \
  $(find "$SDLJ" -name '*.java') 2>&1 | grep -v "^Note:" || true
test -f "$OUT/org/t3brecomp/port/GameActivity.class"
echo "java ok"
