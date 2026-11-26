#!/bin/bash
# Compiles org.t3brecomp.port.recomp/*.java, runs prxload/imports/analyze/entry on the reference ELF,
# and byte-compares outputs against the Python reference with cmp.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MAIN="${T3B_MAIN:-C:/Users/Vendel/Desktop/Projetos/13birthdy/port}"

find_jdk_bin() {
  if [ -n "${JAVA_HOME:-}" ]; then
    local jh="$JAVA_HOME"
    if command -v cygpath >/dev/null 2>&1; then
      jh="$(cygpath -u "$jh")"
    fi
    if [ -x "$jh/bin/javac" ] && [ -x "$jh/bin/java" ]; then
      echo "$jh/bin"
      return 0
    fi
    if [ -x "$jh/bin/javac.exe" ] && [ -x "$jh/bin/java.exe" ]; then
      echo "$jh/bin"
      return 0
    fi
  fi
  local studio_jbr="/c/Program Files/Android/Android Studio/jbr/bin"
  if [ -x "$studio_jbr/javac.exe" ] && [ -x "$studio_jbr/java.exe" ]; then
    echo "$studio_jbr"
    return 0
  fi
  if command -v javac >/dev/null 2>&1 && command -v java >/dev/null 2>&1; then
    dirname "$(command -v javac)"
    return 0
  fi
  echo "error: JDK 17+ not found (checked JAVA_HOME, Android Studio JBR, PATH)" >&2
  return 1
}

to_host_path() {
  if command -v cygpath >/dev/null 2>&1; then
    cygpath -m "$1"
  else
    echo "$1"
  fi
}

JDK_BIN="$(find_jdk_bin)"
JAVAC="$JDK_BIN/javac"
JAVA="$JDK_BIN/java"

REF_ELF="$MAIN/dumps/ULUS10567_EBOOT.elf"
REF_BUILD="$MAIN/build/ULUS10567"
REF_IMAGE="$REF_BUILD/image.bin"
REF_IMPORTS="$REF_BUILD/imports.toml"
REF_FUNCTIONS="$REF_BUILD/functions.toml"
REF_LAUNCH="$REF_BUILD/launch.cfg"
REF_HOOKS="$REF_BUILD/hooks.txt"
REF_RECOMP="$REF_BUILD/recomp.c"
REF_GEN="$REF_BUILD/gen"

for req in "$REF_ELF" "$REF_IMAGE" "$REF_IMPORTS" "$REF_FUNCTIONS" "$REF_LAUNCH" "$REF_HOOKS" "$REF_RECOMP"; do
  if [ ! -f "$req" ]; then
    echo "error: reference file missing: $req" >&2
    exit 1
  fi
done
if [ ! -d "$REF_GEN" ]; then
  echo "error: reference directory missing: $REF_GEN" >&2
  exit 1
fi

OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

OUT_HOST="$(to_host_path "$OUT")"
CLASSES_HOST="$(to_host_path "$OUT/classes")"
mkdir -p "$OUT/classes"

SRC_DIR="$ROOT/android/app/src/main/java/org/t3brecomp/port/recomp"
SRCS=()
for f in "$SRC_DIR"/*.java; do
  SRCS+=("$(to_host_path "$f")")
done

"$JAVAC" -encoding UTF-8 --release 17 -d "$CLASSES_HOST" "${SRCS[@]}"

ELF_HOST="$(to_host_path "$REF_ELF")"
HOOKS_HOST="$(to_host_path "$REF_HOOKS")"
BASE_HEX="0x08804000"

"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli prxload "$ELF_HOST" "$BASE_HEX" "$OUT_HOST/image.bin" >/dev/null
"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli imports "$ELF_HOST" "$BASE_HEX" "$OUT_HOST/imports.toml" >/dev/null
"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli analyze "$ELF_HOST" "$BASE_HEX" "$OUT_HOST/functions.toml" >/dev/null
"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli entry "$ELF_HOST" "$BASE_HEX" | tr -d '\r' > "$OUT/entry.txt"
"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli codegen "$ELF_HOST" "$BASE_HEX" "$OUT_HOST/functions.toml" "$HOOKS_HOST" "$OUT_HOST/recomp.c" >/dev/null
"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli split "$OUT_HOST/recomp.c" "$OUT_HOST/gen" >/dev/null

grep '^entry=' "$REF_LAUNCH" | tr -d '\r' > "$OUT/ref_entry.txt"

compare_cmp() {
  local name="$1"
  local got="$2"
  local ref="$3"
  local msg
  if ! msg="$(cmp "$got" "$ref" 2>&1)"; then
    echo "error: $name differs from reference: $msg" >&2
    exit 1
  fi
}

compare_gen_dir() {
  local label="$1"
  local got_dir="$2"
  local ref_dir="$3"
  (cd "$got_dir" && ls -1 recomp_*.c recomp_*.h 2>/dev/null | LC_ALL=C sort) > "$OUT/got_gen_list.txt"
  (cd "$ref_dir" && ls -1 recomp_*.c recomp_*.h 2>/dev/null | LC_ALL=C sort) > "$OUT/ref_gen_list.txt"
  if ! cmp -s "$OUT/got_gen_list.txt" "$OUT/ref_gen_list.txt"; then
    echo "error: $label file list differs from reference" >&2
    diff -u "$OUT/ref_gen_list.txt" "$OUT/got_gen_list.txt" >&2 || true
    exit 1
  fi
  while IFS= read -r fname; do
    compare_cmp "$label/$fname" "$got_dir/$fname" "$ref_dir/$fname"
  done < "$OUT/ref_gen_list.txt"
}

compare_cmp "image.bin" "$OUT/image.bin" "$REF_IMAGE"
compare_cmp "imports.toml" "$OUT/imports.toml" "$REF_IMPORTS"
compare_cmp "functions.toml" "$OUT/functions.toml" "$REF_FUNCTIONS"
compare_cmp "launch.cfg entry=" "$OUT/entry.txt" "$OUT/ref_entry.txt"
compare_cmp "recomp.c" "$OUT/recomp.c" "$REF_RECOMP"
compare_gen_dir "gen" "$OUT/gen" "$REF_GEN"

T0_MS=$(date +%s%3N 2>/dev/null || echo "")
"$JAVA" -cp "$CLASSES_HOST" org.t3brecomp.port.recomp.RecompCli all "$ELF_HOST" "$BASE_HEX" "$HOOKS_HOST" "$OUT_HOST/all_out" >/dev/null
T1_MS=$(date +%s%3N 2>/dev/null || echo "")

if [ -e "$OUT/all_out/recomp.c" ]; then
  echo "error: RecompCli all did not delete recomp.c" >&2
  exit 1
fi
compare_cmp "all/image.bin" "$OUT/all_out/image.bin" "$REF_IMAGE"
compare_cmp "all/imports.toml" "$OUT/all_out/imports.toml" "$REF_IMPORTS"
compare_cmp "all/functions.toml" "$OUT/all_out/functions.toml" "$REF_FUNCTIONS"
tr -d '\r' < "$OUT/all_out/launch_entry.txt" > "$OUT/all_entry.txt"
compare_cmp "all/launch_entry.txt" "$OUT/all_entry.txt" "$OUT/ref_entry.txt"
compare_gen_dir "all/gen" "$OUT/all_out/gen" "$REF_GEN"

if [ -n "$T0_MS" ] && [ -n "$T1_MS" ]; then
  ELAPSED_MS=$((T1_MS - T0_MS))
  echo "all elapsed: ${ELAPSED_MS} ms"
fi
echo "recomp_java ok"
