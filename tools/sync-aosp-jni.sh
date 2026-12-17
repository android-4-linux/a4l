#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. No GPL-3.0 sources.
#
# Copy a4l's two JNI library sources into the AOSP tree Soong builds them in:
#   tools/aosp/graphics_jni  ->  $ACL_AOSP_ROOT/vendor/acl/graphics_jni
#   tools/aosp/gles_jni      ->  $ACL_AOSP_ROOT/vendor/acl/gles_jni
# and, into gles_jni, the three glgen files of the tree's own frameworks/base that the
# library compiles beside a4l's (Android.bp names them).
#
# It only copies. Build afterwards, in the tree:
#   m libacl_graphics_jni libacl_gles_jni
# (for arm64, the outputs tools/aosp/glibc-arm64/README.md lists). The stamp each library
# carries is made by that build, from the files as they then are (tools/stamp_jni.py).
#
# The two directories under vendor/acl are made to hold exactly what a4l has: a file that
# a4l no longer has is removed from them. Nothing else in the tree is written.
#
# Usage: tools/sync-aosp-jni.sh [--dry-run]
#   ACL_AOSP_ROOT   the AOSP tree (required)
set -euo pipefail

DRY=0
case "${1:-}" in
  --dry-run) DRY=1 ;;
  "") ;;
  *) echo "usage: sync-aosp-jni.sh [--dry-run]" >&2; exit 2 ;;
esac

AOSP="${ACL_AOSP_ROOT:-}"
[ -n "$AOSP" ] || { echo "sync-aosp-jni: set ACL_AOSP_ROOT to the AOSP tree" >&2; exit 1; }
# A tree, and not some other directory the variable happens to name: this script removes
# files under it.
[ -f "$AOSP/build/envsetup.sh" ] && [ -d "$AOSP/frameworks/base/core/jni" ] || {
  echo "sync-aosp-jni: $AOSP is not an AOSP tree (no build/envsetup.sh or frameworks/base)" >&2
  exit 1
}
AOSP="$(cd "$AOSP" && pwd -P)"
HERE="$(cd "$(dirname "$0")" && pwd -P)"
SRC="$HERE/aosp"
DEST="$AOSP/vendor/acl"

# The glgen files gles_jni compiles that are the tree's, not a4l's.
GLGEN="android_opengl_GLES10.cpp android_opengl_GLES11.cpp android_opengl_GLES20.cpp android_opengl_GLES30.cpp com_google_android_gles_jni_GLImpl.cpp"

run() {
  if [ "$DRY" = 1 ]; then
    printf 'would:'
    printf ' %q' "$@"
    printf '\n'
  else
    "$@"
  fi
}

for lib in graphics_jni gles_jni; do
  from="$SRC/$lib"
  to="$DEST/$lib"
  [ -f "$from/Android.bp" ] || { echo "sync-aosp-jni: no $from/Android.bp" >&2; exit 1; }
  # Never through a link: the destination is a directory of the tree or it is not there.
  if [ -L "$to" ]; then
    echo "sync-aosp-jni: $to is a symbolic link; refusing to write through it" >&2
    exit 1
  fi
  run mkdir -p "$to"

  # What the directory is to hold: a4l's files, and for gles_jni the five glgen files.
  want="$(cd "$from" && find . -type f ! -name '.*' ! -name '*~' | LC_ALL=C sort)"
  if [ "$lib" = gles_jni ]; then
    for g in $GLGEN; do want="$want"$'\n'"./$g"; done
  fi

  # Remove what is there and not wanted. Only regular files and links, only inside $to.
  if [ -d "$to" ]; then
    while IFS= read -r have; do
      [ -n "$have" ] || continue
      if ! printf '%s\n' "$want" | grep -qxF -- "$have"; then
        run rm -f -- "$to/${have#./}"
      fi
    done < <(cd "$to" && find . \( -type f -o -type l \) | LC_ALL=C sort)
  fi

  while IFS= read -r f; do
    [ -n "$f" ] || continue
    rel="${f#./}"
    case "$rel" in
      android_opengl_GLES10.cpp|android_opengl_GLES11.cpp|\
      android_opengl_GLES20.cpp|android_opengl_GLES30.cpp|com_google_android_gles_jni_GLImpl.cpp)
        [ "$lib" = gles_jni ] || continue
        src="$AOSP/frameworks/base/core/jni/$rel"
        [ -f "$src" ] || { echo "sync-aosp-jni: the tree has no $src" >&2; exit 1; }
        ;;
      *) src="$from/$rel" ;;
    esac
    run mkdir -p "$(dirname "$to/$rel")"
    run cp -f -- "$src" "$to/$rel"
  done <<EOF
$want
EOF
  echo "sync-aosp-jni: $lib -> $to"
done
echo "sync-aosp-jni: now build in the tree: m libacl_graphics_jni libacl_gles_jni"
