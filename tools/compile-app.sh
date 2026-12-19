#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling; AOSP host dex2oat (Apache-2.0) invoked as a black box per its
# documented command line. No GPL-3.0 sources.
#
# Compile an app's own code ahead of time for a machine that runs a4l from a staged runtime
# (tools/stage-runtime.sh), such as an arm64 board. A runtime staged for arm64 has no dex2oat,
# so an app there runs from the JIT, which compiles while the app is used. run-apk.sh (ACL_AOT)
# does the same for an app run from this checkout.
#
# Usage:
#   tools/compile-app.sh <app.apk> --runtime DIR --location PATH [options]
#
#   <app.apk>        the APK, the same file as on the target; of an app bundle the base APK,
#                    the one a4l takes an app's code from
#   --runtime DIR    the runtime directory as staged for the target with --boot-image, on this
#                    machine. The target's copy has to be the same one.
#   --location PATH  where the APK is on the target (absolute)
#   --out DIR        where to write oat/<isa>/<name>.odex and .vdex (default: beside the APK)
#   --filter F       speed-profile (the default) compiles what the baseline profile in the APK
#                    lists; speed compiles all of it, which is many times the size
#
#   ACL_ART_HOME     the host ART build with dex2oat64, from the tree the runtime was staged from
#                    (default: $ACL_AOSP_ROOT/out/host/linux-x86)
#   ACL_BIN          the a4l binary, for `a4l profile` (default: build/src/shell/a4l)
#
# Copy the oat directory to beside the APK on the target while the app is not running; a4l's
# user must be able to write the APK's directory there, or ART does not look in it. ART checks
# what it finds against the APK and the boot image, and leaves it alone when either is another:
# the app then runs from the JIT again, and has to be compiled again.
#
# Exits 4 when the APK has no baseline profile to compile with.
set -euo pipefail
unset -f grep egrep fgrep sed awk ls find 2>/dev/null || true

ME=compile-app
die() { echo "$ME: $*" >&2; exit 1; }
A4L=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

APK='' RT='' LOC='' OUT='' FILTER=speed-profile
while [ $# -gt 0 ]; do
  case "$1" in
    --runtime) RT="${2:-}"; shift 2 || die "--runtime needs a directory" ;;
    --location) LOC="${2:-}"; shift 2 || die "--location needs a path" ;;
    --out) OUT="${2:-}"; shift 2 || die "--out needs a directory" ;;
    --filter) FILTER="${2:-}"; shift 2 || die "--filter needs a name" ;;
    -h | --help) sed -n '/^# Usage:/,/^set /{/^set /d;s/^# \{0,1\}//;p}' "$0"; exit 0 ;;
    -*) die "unknown option $1" ;;
    *) [ -z "$APK" ] || die "one APK at a time"; APK="$1"; shift ;;
  esac
done
[ -n "$APK" ] || die "no APK named (--help)"
[ -f "$APK" ] || die "no such file: $APK"
[ -n "$RT" ] || die "--runtime DIR is required"
[ -f "$RT/MANIFEST" ] || die "$RT has no MANIFEST: not a staged runtime"
[ -n "$LOC" ] || die "--location PATH is required: where the APK is on the target"
case "$FILTER" in speed-profile | speed) ;; *) die "--filter must be speed-profile or speed" ;; esac
# The path is ART's name for the app's code, and is compared as text. ':' separates paths in
# the lists dex2oat takes.
case "$LOC" in
  *:* | *//* | */./* | */../* | */) die "--location must be a plain path: $LOC" ;;
  /*) ;;
  *) die "--location must be absolute: $LOC" ;;
esac
NAME="${LOC##*/}"
case "$NAME" in ?*.*) ;; *) die "--location: the APK's file name has no extension: $NAME" ;; esac

APK=$(realpath "$APK")
RT=$(realpath "$RT")
case "$APK$RT" in *:*) die "a path with ':' in it cannot be given to dex2oat" ;; esac
mval() { sed -n "s/^$1=//p" "$RT/MANIFEST" | head -n 1; }
case "$(mval arch)" in
  x86_64) ISA=x86_64 ;;
  aarch64) ISA=arm64 ;;
  *) die "$RT/MANIFEST: unknown arch '$(mval arch)'" ;;
esac
PREFIX=$(mval prefix)
[ -n "$PREFIX" ] || die "$RT/MANIFEST has no prefix"
for f in "fw/$ISA/boot.art" "fw/$ISA/boot.bcp" fw/hostboot.jar; do
  [ -f "$RT/$f" ] || die "$RT has no $f (stage-runtime.sh --boot-image)"
done

HOST="${ACL_ART_HOME:-${ACL_AOSP_ROOT:+$ACL_AOSP_ROOT/out/host/linux-x86}}"
[ -n "$HOST" ] || die "set ACL_ART_HOME or ACL_AOSP_ROOT: dex2oat64 comes from there"
[ -x "$HOST/bin/dex2oat64" ] || die "no $HOST/bin/dex2oat64 (m build-art-host)"
BIN="${ACL_BIN:-$A4L/build/src/shell/a4l}"

# The boot classpath: the paths on the target, and the same jars here.
LOCS=$(cat "$RT/fw/$ISA/boot.bcp")
FILES=()
IFS=: read -r -a JARS <<< "$LOCS"
for j in "${JARS[@]}"; do
  case "$j" in "$PREFIX"/*) ;; *) die "boot.bcp names $j, which is not under $PREFIX" ;; esac
  f="$RT/${j#"$PREFIX"/}"
  [ -f "$f" ] || die "$RT has no ${j#"$PREFIX"/}, which its boot image was built from"
  FILES+=("$f")
done

OUT="${OUT:-${APK%/*}}"
DIR="$OUT/oat/$ISA"
mkdir -p "$DIR"
W=$(mktemp -d "$DIR/.compile-app.XXXXXX")
trap 'rm -rf "$W"' EXIT

PROF=()
if [ "$FILTER" = speed-profile ]; then
  [ -x "$BIN" ] || die "no a4l at $BIN (ACL_BIN)"
  rc=0
  "$BIN" profile "$APK" "$W/app.prof" 2> "$W/profile.err" || rc=$?
  case "$rc" in
    0) PROF=(--profile-file="$W/app.prof") ;;
    4) echo "$ME: $APK has no baseline profile (--filter speed compiles all of it)" >&2; exit 4 ;;
    *) die "$(tail -n 1 "$W/profile.err")" ;;
  esac
fi

"$HOST/bin/dex2oat64" --instruction-set="$ISA" --instruction-set-features=default \
  --compiler-filter="$FILTER" "${PROF[@]}" --boot-image="$RT/fw/boot.art" \
  --runtime-arg -Xbootclasspath:"$(IFS=:; printf '%s' "${FILES[*]}")" \
  --runtime-arg -Xbootclasspath-locations:"$LOCS" \
  --class-loader-context="PCL[$RT/fw/hostboot.jar]" \
  --stored-class-loader-context="PCL[$PREFIX/fw/hostboot.jar]" \
  --dex-file="$APK" --dex-location="$LOC" --oat-file="$W/app.odex" \
  --android-root="$HOST" --host > "$W/dex2oat.log" 2>&1 || {
  tail -n 25 "$W/dex2oat.log" >&2
  die "dex2oat failed"
}
[ -f "$W/app.odex" ] && [ -f "$W/app.vdex" ] || die "dex2oat wrote no code"
chmod 0644 "$W/app.odex" "$W/app.vdex"
mv -f "$W/app.vdex" "$DIR/${NAME%.*}.vdex"
mv -f "$W/app.odex" "$DIR/${NAME%.*}.odex"
echo "$ME: $(du -h "$DIR/${NAME%.*}.odex" | cut -f1) of $ISA code in $DIR, for $LOC"
