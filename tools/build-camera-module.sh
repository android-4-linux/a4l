#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. No GPL-3.0 sources.
#
# Builds a4l's camera module (libacl-camera.so) alone, for the libcamera of the system it is to
# run on. a4l's own build makes one for the machine it builds on; this is for a copy of a4l that
# goes to another. libcamera's soname changes with each release, and a module for another one
# does not load: a4l then has no camera, and says why in its log.
#
# The module and a4l share no C++ type, so the two may use different C++ libraries. The module
# has to use libcamera's: libstdc++ on most distributions, also where a4l has libc++.
#
# Usage: build-camera-module.sh <out.so> [libcamera prefix]
#
#   libcamera prefix  a copy of the target's /usr/include/libcamera and /usr/lib/libcamera*.so*
#                     in <prefix>/include and <prefix>/lib. Without it, pkg-config finds the
#                     one to build for (PKG_CONFIG_PATH, PKG_CONFIG_SYSROOT_DIR)
#   CXX, CXXFLAGS     the compiler, and what it needs for the target (--target=, --sysroot=)
#
# On the target the file goes into a4l-lib/, beside a4l. Several may be there for several
# versions, under names that begin with libacl-camera: the first that loads is used.
set -euo pipefail
(( $# == 1 || $# == 2 )) || { echo "usage: $0 <out.so> [libcamera prefix]" >&2; exit 2; }
out=$1
src=$(cd "$(dirname "$0")/.." && pwd)/src
if (( $# == 2 )); then
  [[ -f $2/include/libcamera/libcamera/libcamera.h ]] ||
    { echo "no libcamera headers in $2/include/libcamera" >&2; exit 1; }
  # Its own libraries (libudev and others) are the target's, and need not be here.
  flags=("-I$2/include/libcamera" "-L$2/lib" -lcamera -lcamera-base
         -Wl,--allow-shlib-undefined)
else
  read -ra flags <<< "$(pkg-config --cflags --libs libcamera)"
fi
read -ra cxx <<< "${CXX:-c++}"
read -ra cxxflags <<< "${CXXFLAGS:--O2}"
"${cxx[@]}" -std=c++20 "${cxxflags[@]}" -Wall -fPIC -fvisibility=hidden -shared "-I$src" \
  "$src/svc/camera/module.cpp" "${flags[@]}" -Wl,-z,defs -o "$out"
echo "$out"
