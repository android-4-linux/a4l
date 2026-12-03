#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. Uses AOSP prebuilt clang + built bionic intermediates + the
# AOSP linker64 from a local checkout. Grounds docs/ndk-scope.md Stage 0b. No GPL-3.0 sources.
#
# Builds the in-process bionic-linker bootstrap spike:
#   1. a bionic-ABI target .so (libndktest.so, reusing tools/build-ndk-repro.sh)
#   2. a bionic sysroot dir (linker64 + libc/libm/libdl/liblog/ld-android.so)
#   3. a minimal bionic PIE stub exe
#   4. the glibc spike harness (bionic_bootstrap.cpp + spike_main.cpp), -fno-stack-protector
# Then: out/spike <linker64> <stub> <sysroot> <libndktest.so> <symbol>   → expect "42".
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
AOSP="${ACL_AOSP_ROOT:-}"
[ -n "$AOSP" ] || { echo "$(basename "$0"): set ACL_AOSP_ROOT to a built AOSP tree" >&2; exit 1; }
OUT="$HERE/out"
mkdir -p "$OUT"

CLANG="$AOSP/prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang"
INT="$AOSP/out/soong/.intermediates"
LINKER="$AOSP/out/target/product/generic_x86_64/apex/com.android.runtime/bin/linker64"
BLIBC="$INT/bionic/libc/libc/android_x86_64_shared/libc.so"
BLIBM="$INT/bionic/libm/libm/android_x86_64_shared/libm.so"
BLIBDL="$INT/bionic/libdl/libdl/android_x86_64_shared/libdl.so"
BLIBLOG="$INT/system/logging/liblog/liblog/android_x86_64_shared/liblog.so"
LDANDROID="$INT/bionic/linker/ld-android/android_x86_64_shared/ld-android.so"
BLIBCXX="$INT/external/libcxx/libc++/android_x86_64_shared/libc++.so"
CRTBEGIN="$INT/bionic/libc/crtbegin_dynamic/android_x86_64/crtbegin_dynamic.o"
CRTEND="$INT/bionic/libc/crtend_android/android_x86_64/obj/bionic/libc/arch-common/bionic/crtend.o"

for f in "$CLANG" "$LINKER" "$BLIBC" "$BLIBM" "$BLIBDL" "$BLIBLOG" "$LDANDROID" "$BLIBCXX" "$CRTBEGIN" "$CRTEND"; do
  [ -e "$f" ] || { echo "MISSING: $f  (build bionic in \$AOSP, or set AOSP=)" >&2; exit 1; }
done

# 1+2. bionic sysroot + PIE stub exe — the same runtime `a4l` itself stages, so the spike and the
# real run path bootstrap identical bits (tools/stage-bionic-runtime.sh owns what that means).
# Must come FIRST: the target .so links a4l's libandroid.so out of this sysroot.
echo "== [1/4] bionic sysroot + [2/4] stub exe =="
ACL_AOSP_ROOT="$AOSP" "$HERE/../stage-bionic-runtime.sh" "$OUT" >/dev/null
SYS="$OUT/bionic"

# 3. target .so, built against that sysroot
echo "== [3/4] target .so =="
ACL_AOSP_ROOT="$AOSP" ACL_BIONIC_SYSROOT="$SYS" "$HERE/../build-ndk-repro.sh" "$OUT/repro" >/dev/null
SO="$OUT/repro/libndktest.so"
SYM="Java_com_acl_ndktest_Main_nativeAnswer"

# 4. glibc spike harness (system clang; -fno-stack-protector for the %fs-swap windows)
echo "== [4/4] spike harness =="
c++ -std=c++20 -O0 -g -fno-stack-protector -I"$HERE" \
  -o "$OUT/spike" "$HERE/bionic_bootstrap.cpp" "$HERE/spike_main.cpp"

# Java fixture for the real-JVM end-to-end (acl-ndk-probe --realvm): a class matching the .so's
# JNI_OnLoad (FindClass com/acl/ndktest/Main) with a native answer() bound via RegisterNatives and
# a helper() the native up-calls. Compiled with the SAME JDK the probe links (class-file version).
JH="$(java -XshowSettings:properties -version 2>&1 | awk -F'= ' '/java.home/{print $2; exit}')"
if [ -n "$JH" ] && [ -x "$JH/bin/javac" ]; then
  cat >"$OUT/Main.java" <<'EOJ'
package com.acl.ndktest;
public class Main {
  public static native int answer();          // bound by the bionic .so's JNI_OnLoad
  public static int helper(int a, int b) { return a + b; }  // up-called by the native
}
EOJ
  rm -rf "$OUT/classes"; mkdir -p "$OUT/classes"
  "$JH/bin/javac" -d "$OUT/classes" "$OUT/Main.java" \
    && echo "== java fixture: $OUT/classes (ACL_NDK_TEST_CLASSES) =="
fi

echo
echo "== run =="
set -x
"$OUT/spike" "$LINKER" "$OUT/stub" "$SYS" "$SO" "$SYM"
