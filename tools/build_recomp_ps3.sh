#!/bin/sh
# Compiles every generated file in recomp/out with the PS3 compiler into
# build-ps3/recomp/*.o, in parallel, and reports errors and the total size.
# usage: tools/build_recomp_ps3.sh [jobs]
set -e
cd "$(dirname "$0")/.."
JOBS=${1:-$(nproc)}
OUT=build-ps3/recomp
mkdir -p "$OUT"
CXX="$PS3DEV/ppu/bin/ppu-g++"
FLAGS="-std=gnu++17 -O2 -fwrapv -fno-strict-aliasing -Iruntime -Irecomp/out"
python3 tools/patch_phys.py
: > build-ps3/recomp_errors.log
start=$(date +%s)
ls recomp/out/*.cpp | xargs -P "$JOBS" -I{} sh -c '
  f="{}"; o="'"$OUT"'/$(basename "$f" .cpp).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ]; then
    '"$CXX"' '"$FLAGS"' -c "$f" -o "$o" 2>> build-ps3/recomp_errors.log || echo "FAILED $f" >> build-ps3/recomp_errors.log
  fi'
end=$(date +%s)
echo "objects: $(ls $OUT/*.o 2>/dev/null | wc -l) of $(ls recomp/out/*.cpp | wc -l), $(du -ch $OUT/*.o | tail -1 | cut -f1) total, $((end - start)) s"
echo "errors:  $(grep -c 'error' build-ps3/recomp_errors.log || true) (build-ps3/recomp_errors.log)"
$PS3DEV/ppu/bin/ppu-size -t $OUT/*.o | tail -1
