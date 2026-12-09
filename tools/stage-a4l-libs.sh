#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. No GPL-3.0 sources.
#
# Copies a built a4l and the shared libraries it needs that a target may not have into one
# directory: <out>/a4l, and the libraries in <out>/a4l-lib/, where a4l's rpath looks
# ($ORIGIN/a4l-lib).
#
#   - libsdbus-c++.so.2, when it was built from subprojects/sdbus-c++.wrap;
#   - libc++.so.1, libc++abi.so.1 and libunwind.so.1, when a4l links libc++ shared (the arm64
#     board build, cross/arm64-glibc-clang.ini), from the sysroot.
#
# With them go their license texts and, for sdbus-c++ (LGPL-2.1), where its source is and how
# it was built, in <out>/a4l-lib/licenses/.
#
# A tool from the same build (acl-location-probe and the like) copied into <out> finds the same
# libraries: every executable under src/ has that rpath (a4l_lib_rpath in meson.build).
#
# Usage: stage-a4l-libs.sh <build-dir> <out-dir> [--sysroot <dir>]
set -euo pipefail
if (( $# != 2 && $# != 4 )) || { (( $# == 4 )) && [[ $3 != --sysroot ]]; }; then
  echo "usage: $0 <build-dir> <out-dir> [--sysroot <dir>]" >&2
  exit 2
fi
build=$1 out=$2 sysroot=${4:-}
src=$(cd "$(dirname "$0")/.." && pwd)
exe=$build/src/shell/a4l
[[ -x $exe ]] || { echo "no a4l at $exe: build it first" >&2; exit 1; }
readelf=$(command -v llvm-readelf || command -v readelf) || { echo "no readelf" >&2; exit 1; }

needed() { "$readelf" -d "$1" | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }

# Where each library this script ships is found.
find_lib() {
  local name=$1 f
  case $name in
    libsdbus-c++.so.2)
      for f in "$build"/subprojects/sdbus-cpp-*/libsdbus-c++.so.2; do
        [[ -e $f ]] && { echo "$f"; return; }
      done
      ;;
    libc++.so.1|libc++abi.so.1|libunwind.so.1)
      [[ -n $sysroot ]] || { echo "a4l links $name: give --sysroot" >&2; exit 1; }
      for f in "$sysroot"/usr/lib/llvm-*/lib/"$name" "$sysroot"/usr/lib/*-linux-gnu/"$name"; do
        [[ -e $f ]] && { echo "$f"; return; }
      done
      echo "$name is not in $sysroot" >&2
      exit 1
      ;;
  esac
}

mkdir -p "$out/a4l-lib/licenses"
cp "$exe" "$out/a4l"
declare -A done_=()
queue=("$exe")
while (( ${#queue[@]} )); do
  f=${queue[0]}
  queue=("${queue[@]:1}")
  for n in $(needed "$f"); do
    [[ -n ${done_[$n]:-} ]] && continue
    lib=$(find_lib "$n") || exit 1
    [[ -n $lib ]] || continue   # a system library the target has
    done_[$n]=1
    cp -L "$lib" "$out/a4l-lib/$n"
    queue+=("$lib")
    echo "  $n <- $lib"
  done
done

if [[ -n ${done_[libsdbus-c++.so.2]:-} ]]; then
  d=$(ls -d "$src"/subprojects/sdbus-cpp-*/ | head -1)
  d=${d%/}
  cp "$d/COPYING" "$out/a4l-lib/licenses/sdbus-c++.COPYING"
  cp "$d/COPYING-LGPL-Exception" "$out/a4l-lib/licenses/sdbus-c++.COPYING-LGPL-Exception"
  url=$(sed -n 's/^source_url = //p' "$src/subprojects/sdbus-c++.wrap")
  cat > "$out/a4l-lib/licenses/sdbus-c++.SOURCE" <<NOTE
libsdbus-c++.so.2 is sdbus-c++ $(basename "$d" | sed 's/^sdbus-cpp-//'), LGPL-2.1-only with the
sdbus-c++ LGPL Exception 1.0 (the two files beside this one), unmodified.
Source: $url
Built by a4l's subprojects/packagefiles/sdbus-c++/meson.build. a4l links it dynamically:
replace this library with one built from modified sources to use those instead.
NOTE
fi
for n in libc++.so.1 libc++abi.so.1 libunwind.so.1; do
  [[ -n ${done_[$n]:-} ]] || continue
  for c in "$sysroot"/usr/share/doc/libc++1-*/copyright; do
    [[ -e $c ]] && cp "$c" "$out/a4l-lib/licenses/llvm-libc++.copyright"
  done
  break
done
echo "staged a4l and ${#done_[@]} libraries in $out"
