#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. It writes the runtime layout that the
# meta-android-4-linux Yocto layer defined for its a4l-aosp-runtime recipe (layout 3), from
# AOSP build outputs (Apache-2.0) and a4l's own tools. No GPL-3.0 sources.
#
# Stage everything a4l needs from an AOSP tree to run apps on one architecture, into one
# directory with one layout, and say what it was staged from. What a4l needs was spread over
# five scripts and several hand steps, and each rig did them a little differently.
#
# It only reads the AOSP tree, and builds nothing in it: everything it uses has to be built
# there already. It checks that first, and names all that is missing at once.
#
# Usage:
#   tools/stage-runtime.sh --arch x86_64|aarch64 --out DIR [options]
#   tools/stage-runtime.sh --check DIR
#
#   --arch ARCH     the machine a4l will run on
#   --out DIR       the runtime directory to write; must not exist, or be empty
#   --prefix DIR    where the directory will be on the target, if not at --out (default: the
#                   --out path). Only the boot image depends on it: ART finds an image only
#                   for jars at the paths the image was built for.
#   --tar FILE      also pack the directory as FILE (.tar.zst), reproducibly
#   --offsets FILE  where to write the bionic layout header for a4l's own build
#                   (-Dbionic_offsets); default DIR.bionic-offsets.h, beside the directory
#   --webview       add the tree's prebuilt Chromium WebView APK (about 100 MB)
#   --boot-image    build an ART boot image for the staged boot classpath
#   --cacerts       make the Android CA store (system/etc/security/cacerts) from this
#                   machine's trust bundle (tools/gen-cacerts.sh)
#   --no-strip      keep symbols in the ART libraries
#   --check DIR     check a staged directory against this checkout and exit: the manifest,
#                   the files of the layout, and the two JNI libraries' source stamps
#
#   ACL_AOSP_ROOT   the AOSP tree (required to stage)
#
# The checkout this script is in is the a4l the runtime is staged for: its two dex jars and
# its bionic-side libraries are built from it here, and the JNI libraries Soong built in the
# tree have to be from its sources (tools/sync-aosp-jni.sh, tools/stamp_jni.py).
#
# Layout 3:
#   art/      ACL_ART_HOME: lib64/, bin/, apex/*/javalib/, ICU and time-zone data, and
#             links fonts and etc/security/cacerts into system/, where ANDROID_ROOT has them
#   fw/       bcp/*.jar, aclshims.jar, hostboot.jar, framework-res.apk, a font, and
#             <isa>/boot.art with --boot-image
#   bionic/   linker64, stub, bionic/*.so: what an app's own native code loads against
#   system/   etc/fonts.xml and fonts/, which Android code reads at /system; and
#             etc/security/cacerts with --cacerts
#   webview/  webview.apk, with --webview
#   licenses/ NOTICE files of the AOSP projects most of it is built from (not all of them)
#   MANIFEST  what it was staged from, key=value a line
#
# On the target: `a4l run app.apk --runtime=<prefix>` (or ACL_RUNTIME=<prefix>) takes the rest
# from the directory (src/runtime/runtime_dir.cpp), and puts system/ at /system for the app when
# the machine has none (src/runtime/system_root.cpp).
set -euo pipefail
unset -f grep egrep fgrep sed awk ls find 2>/dev/null || true

LAYOUT=3
ME=stage-runtime
die() { echo "$ME: $*" >&2; exit 1; }
first() { local p; for p in "$@"; do [ -e "$p" ] && { printf '%s\n' "$p"; return; }; done; return 0; }

A4L=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)

# The stamp marker of one of a4l's JNI libraries, read from the file's bytes.
jni_stamp_of() { # <kind> <library>
  grep -a -o -m 1 "A4L_JNI_STAMP:$1:[0-9a-f]\{64\}" "$2" 2>/dev/null | sed -n '1s/.*://p' || true
}

# --- --check ------------------------------------------------------------------
check_dir() {
  local d="$1" bad=0 k v want got arch isa
  [ -f "$d/MANIFEST" ] || die "$d has no MANIFEST: not a staged runtime"
  note() { echo "  $*"; bad=1; }
  mval() { sed -n "s/^$1=//p" "$d/MANIFEST" | head -n 1; }
  v=$(mval layout)
  [ "$v" = "$LAYOUT" ] || note "layout is '$v'; this checkout stages and reads layout $LAYOUT"
  arch=$(mval arch)
  case "$arch" in
    x86_64) isa=x86_64 ;;
    aarch64) isa=arm64 ;;
    *) note "arch is '$arch'"; isa= ;;
  esac
  for k in a4l_rev aosp_tag prefix jni_stamp_graphics jni_stamp_gles; do
    [ -n "$(mval "$k")" ] || note "MANIFEST has no $k"
  done
  for k in art/lib64/libart.so art/lib64/libandroid_runtime.so art/lib64/libacl_graphics_jni.so \
           art/lib64/libacl_gles_jni.so art/apex/com.android.art/javalib/core-oj.jar \
           fw/bcp/framework-minus-apex.jar fw/aclshims.jar fw/hostboot.jar fw/framework-res.apk \
           bionic/linker64 system/etc/fonts.xml; do
    [ -f "$d/$k" ] || note "missing $k"
  done
  # ANDROID_ROOT's views of the fonts and the CA store (links into system/).
  [ -n "$(find -L "$d/art/fonts" -maxdepth 1 -name '*.ttf' -print -quit 2>/dev/null)" ] ||
    note "art/fonts has no fonts (a WebView crashes without them)"
  [ -d "$d/art/etc/security/cacerts" ] || note "art/etc/security/cacerts is not a directory"
  if [ "$(mval cacerts)" = 1 ]; then
    [ -n "$(find -L "$d/art/etc/security/cacerts" -type f -print -quit 2>/dev/null)" ] ||
      note "MANIFEST says a CA store, and art/etc/security/cacerts is empty"
  fi
  [ "$(mval boot_image)" != 1 ] || [ -z "$isa" ] || [ -f "$d/fw/$isa/boot.art" ] ||
    note "MANIFEST says a boot image, and there is no fw/$isa/boot.art"
  [ "$(mval webview)" != 1 ] || [ -f "$d/webview/webview.apk" ] ||
    note "MANIFEST says a WebView, and there is no webview/webview.apk"
  for k in graphics gles; do
    want=$(python3 "$A4L/tools/stamp_jni.py" stamp "$A4L/tools/aosp/${k}_jni") ||
      die "tools/stamp_jni.py could not stamp tools/aosp/${k}_jni"
    got=$(jni_stamp_of "$k" "$d/art/lib64/libacl_${k}_jni.so")
    if [ -z "$got" ]; then
      note "libacl_${k}_jni.so has no source stamp"
    elif [ "$got" != "$want" ]; then
      note "libacl_${k}_jni.so is from other sources than this checkout (library $got, checkout $want)"
    fi
    [ -z "$got" ] || [ "$got" = "$(mval "jni_stamp_$k")" ] ||
      note "libacl_${k}_jni.so's stamp is not the one in MANIFEST"
  done
  if [ "$bad" = 0 ]; then
    echo "$ME: $d: layout $LAYOUT, $arch, a4l $(mval a4l_rev | cut -c1-12), matches this checkout"
  else
    echo "$ME: $d does not check out (above)" >&2
  fi
  return "$bad"
}
if [ "${1:-}" = "--check" ]; then
  [ $# -eq 2 ] && [ -d "$2" ] || die "usage: $ME.sh --check DIR"
  check_dir "$(cd "$2" && pwd)"
  exit $?
fi

# --- arguments ----------------------------------------------------------------
ARCH="" OUT="" PREFIX="" TAR="" OFFSETS="" WEBVIEW=0 BOOTIMG=0 CACERTS=0 STRIP=1
while [ $# -gt 0 ]; do
  case "$1" in
    --arch) ARCH="${2:-}"; shift 2 ;;
    --out) OUT="${2:-}"; shift 2 ;;
    --prefix) PREFIX="${2:-}"; shift 2 ;;
    --tar) TAR="${2:-}"; shift 2 ;;
    --offsets) OFFSETS="${2:-}"; shift 2 ;;
    --webview) WEBVIEW=1; shift ;;
    --boot-image) BOOTIMG=1; shift ;;
    --cacerts) CACERTS=1; shift ;;
    --no-strip) STRIP=0; shift ;;
    -h | --help) sed -n '7,51p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) die "unknown argument: $1 (see --help)" ;;
  esac
done

# ARCH is what Meson and Yocto call the machine; the others are AOSP's and ART's names.
case "$ARCH" in
  x86_64) ISA=x86_64; WV=x86_64; BARCH=x86_64 ;;
  aarch64 | arm64) ARCH=aarch64; ISA=arm64; WV=arm64; BARCH=arm64 ;;
  *) die "--arch must be x86_64 or aarch64" ;;
esac
[ -n "$OUT" ] || die "--out DIR is required"
case "$OUT" in /*) ;; *) OUT="$PWD/$OUT" ;; esac
if [ -e "$OUT" ]; then
  [ -d "$OUT" ] && [ -z "$(find "$OUT" -mindepth 1 -print -quit)" ] ||
    die "$OUT exists and is not an empty directory; it is not written over"
fi
PREFIX="${PREFIX:-$OUT}"
case "$PREFIX" in /*) ;; *) die "--prefix must be absolute" ;; esac
OFFSETS="${OFFSETS:-$OUT.bionic-offsets.h}"
case "$OFFSETS" in /*) ;; *) OFFSETS="$PWD/$OFFSETS" ;; esac
if [ -n "$TAR" ]; then case "$TAR" in /*) ;; *) TAR="$PWD/$TAR" ;; esac; fi

AOSP="${ACL_AOSP_ROOT:-}"
[ -n "$AOSP" ] || die "set ACL_AOSP_ROOT to the AOSP tree"
[ -d "$AOSP/out/host/linux-x86" ] || die "no host build under $AOSP/out/host/linux-x86"
AOSP=$(cd "$AOSP" && pwd)
export ACL_AOSP_ROOT="$AOSP"
X="$AOSP/out/host/linux-x86"
INT="$AOSP/out/soong/.intermediates"

# --- what has to be there, all of it, before anything is written --------------
MISSING=()
need() { [ -e "$1" ] || MISSING+=("$1${2:+   ($2)}"); }
need_tool() { command -v "$1" >/dev/null 2>&1 || MISSING+=("the $1 command"); }
for t in readelf zip python3 sha256sum; do need_tool "$t"; done
[ -z "$TAR" ] || { need_tool tar; need_tool zstd; }
LLVM="$AOSP/prebuilts/clang/host/linux-x86/clang-r450784d/bin"
need "$LLVM/llvm-strip" "the tree's prebuilt clang"
if [ "$ARCH" = aarch64 ]; then
  need "$INT/art/runtime/libart/linux_glibc_arm64_shared/libart.so" \
    "the linux_glibc_arm64 outputs: tools/aosp/glibc-arm64/README.md"
  for k in graphics gles; do
    need "$INT/vendor/acl/${k}_jni/libacl_${k}_jni/linux_glibc_arm64_shared/libacl_${k}_jni.so" \
      "tools/sync-aosp-jni.sh, then build it as tools/aosp/glibc-arm64/README.md says"
  done
else
  for l in libart libandroid_runtime libjavacore libopenjdk libnativehelper libopenjdkjvm \
           libjavacrypto libicu_jni; do
    need "$X/lib64/$l.so" "m build-art-host, and the framework"
  done
  for k in graphics gles; do
    need "$X/lib64/libacl_${k}_jni.so" "tools/sync-aosp-jni.sh, then m libacl_${k}_jni"
  done
fi
for j in core-oj core-libart okhttp bouncycastle apache-xml; do
  need "$X/apex/com.android.art/javalib/$j.jar" "m build-art-host"
done
need "$X/apex/com.android.i18n/javalib/core-icu4j.jar" "m build-art-host"
need "$X/apex/com.android.conscrypt/javalib/conscrypt.jar" "m build-art-host"
BCPMODS="framework-minus-apex framework-graphics ext telephony-common voip-common ims-common"
for m in $BCPMODS; do
  [ -n "$(first "$AOSP"/out/target/product/*/obj/JAVA_LIBRARIES/"${m}"_intermediates/javalib.jar)" ] ||
    MISSING+=("the boot jar $m   (m $m)")
done
FRES=$(first "$AOSP"/out/target/product/*/system/framework/framework-res.apk)
[ -n "$FRES" ] || MISSING+=("framework-res.apk   (m framework-res)")
need "$AOSP/external/roboto-fonts/Roboto-Regular.ttf"
SYSXML=$(first "$AOSP"/out/target/product/*/system/etc/fonts.xml)
[ -n "$SYSXML" ] || MISSING+=("the target's system/etc/fonts.xml and system/fonts")
[ "$WEBVIEW" = 0 ] || need "$AOSP/external/chromium-webview/prebuilt/$WV/webview.apk"
[ "$BOOTIMG" = 0 ] || need "$X/bin/dex2oat64" "m build-art-host"
for n in art bionic/libc libcore frameworks/base external/conscrypt external/icu external/roboto-fonts; do
  need "$AOSP/$n/NOTICE"
done
if [ "${#MISSING[@]}" -gt 0 ]; then
  echo "$ME: cannot stage for $ARCH from $AOSP. Missing:" >&2
  printf '  %s\n' "${MISSING[@]}" >&2
  exit 1
fi

# The two JNI libraries have to be from this checkout's sources. Checked now: a runtime
# with an older one loads and runs with parts missing, and warns at every start.
if [ "$ARCH" = aarch64 ]; then
  jni_lib() { echo "$INT/vendor/acl/${1}_jni/libacl_${1}_jni/linux_glibc_arm64_shared/libacl_${1}_jni.so"; }
else
  jni_lib() { echo "$X/lib64/libacl_${1}_jni.so"; }
fi
JNI_STAMPS=""
for k in graphics gles; do
  want=$(python3 "$A4L/tools/stamp_jni.py" stamp "$A4L/tools/aosp/${k}_jni") ||
    die "tools/stamp_jni.py could not stamp tools/aosp/${k}_jni"
  got=$(jni_stamp_of "$k" "$(jni_lib "$k")")
  [ -n "$got" ] ||
    die "libacl_${k}_jni.so in the tree has no source stamp: run tools/sync-aosp-jni.sh and build it there again"
  [ "$got" = "$want" ] ||
    die "libacl_${k}_jni.so in the tree is from other sources than this checkout (library $got, checkout $want): run tools/sync-aosp-jni.sh and build it there again"
  JNI_STAMPS="${JNI_STAMPS}jni_stamp_$k=$got"$'\n'
done

A4L_REV=unknown A4L_DIRTY=unknown
if git -C "$A4L" rev-parse HEAD >/dev/null 2>&1; then
  A4L_REV=$(git -C "$A4L" rev-parse HEAD)
  A4L_DIRTY=no
  [ -z "$(git -C "$A4L" status --porcelain --untracked-files=no)" ] || A4L_DIRTY=yes
fi
AOSP_TAG=$(sed -n 's/^  branch: "\(.*\)".*/\1/p' "$A4L/third_party/aosp/METADATA")

# Staged beside --out and moved into place at the end, so that --out is whole or absent.
mkdir -p "$(dirname "$OUT")"
W=$(mktemp -d "$(dirname "$OUT")/.a4l-stage.XXXXXX")
trap 'rm -rf "$W"' EXIT
R="$W/root"
mkdir -p "$R"

# --- art/ ---------------------------------------------------------------------
echo "== art/ ($ARCH)"
if [ "$ARCH" = aarch64 ]; then
  ACL_ART_LIBC=glibc ACL_ART_STRIP=0 "$A4L/tools/assemble-arm64-art.sh" "$R/art" "$AOSP" > "$W/art.log" 2>&1 || {
    tail -n 20 "$W/art.log" >&2
    die "tools/assemble-arm64-art.sh failed"
  }
else
  mkdir -p "$R/art/lib64" "$R/art/bin"
  declare -A seen=()
  closure() { # an ELF file's NEEDED libraries that the host tree has, into art/lib64
    local dep
    for dep in $(readelf -d "$1" 2>/dev/null | awk '/NEEDED/{gsub(/[][]/,"",$5);print $5}'); do
      [ -n "${seen[$dep]:-}" ] && continue
      seen["$dep"]=1
      if [ -f "$X/lib64/$dep" ]; then
        cp "$X/lib64/$dep" "$R/art/lib64/"
        closure "$X/lib64/$dep"
      fi
    done
  }
  # libart, then what ART and the framework load by name and no NEEDED entry lists
  # (tools/assemble-arm64-art.sh has the reasons), then a4l's two.
  for l in libart libandroid_runtime libicu_jni libjavacore libopenjdk libandroidio \
           libnativehelper libopenjdkjvm libart-compiler libjavacrypto \
           libopenjdkjvmti libart-dexlayout libacl_graphics_jni libacl_gles_jni; do
    if [ -f "$X/lib64/$l.so" ]; then
      seen["$l.so"]=1
      cp "$X/lib64/$l.so" "$R/art/lib64/"
      closure "$X/lib64/$l.so"
    fi
  done
  # dex2oat64 compiles an app's own code on the target (ACL_AOT).
  for b in dalvikvm64 dex2oat64; do
    [ -f "$X/bin/$b" ] || continue
    cp "$X/bin/$b" "$R/art/bin/"
    closure "$X/bin/$b"
  done
  for a in com.android.art com.android.i18n com.android.conscrypt; do
    mkdir -p "$R/art/apex/$a/javalib"
  done
  for j in core-oj core-libart okhttp bouncycastle apache-xml; do
    cp "$X/apex/com.android.art/javalib/$j.jar" "$R/art/apex/com.android.art/javalib/"
  done
  cp "$X/apex/com.android.i18n/javalib/core-icu4j.jar" "$R/art/apex/com.android.i18n/javalib/"
  cp "$X/apex/com.android.conscrypt/javalib/conscrypt.jar" "$R/art/apex/com.android.conscrypt/javalib/"
  for d in com.android.i18n/etc/icu com.android.tzdata/etc/tz com.android.tzdata/etc/icu \
           com.android.tzdata/etc/tzdata; do
    if [ -e "$X/$d" ]; then
      mkdir -p "$R/art/$(dirname "$d")"
      cp -r "$X/$d" "$R/art/$d"
    fi
  done
fi
for l in libart libandroid_runtime libacl_graphics_jni libacl_gles_jni libjavacrypto; do
  [ -f "$R/art/lib64/$l.so" ] || die "$l.so was not staged"
done
if [ "$STRIP" = 1 ]; then
  for f in "$R"/art/lib64/*.so "$R"/art/bin/*; do
    [ -f "$f" ] || continue
    chmod u+w "$f"
    "$LLVM/llvm-strip" --strip-unneeded "$f" 2>/dev/null || true
  done
  # A stripped library keeps its stamp marker; make sure of it.
  for k in graphics gles; do
    [ -n "$(jni_stamp_of "$k" "$R/art/lib64/libacl_${k}_jni.so")" ] ||
      die "stripping removed the source stamp of libacl_${k}_jni.so"
  done
fi

# --- fw/ ----------------------------------------------------------------------
# All of it is dex or data, so the one x86-64 AOSP build serves both architectures.
echo "== fw/"
mkdir -p "$R/fw/bcp"
BCP=()
for m in $BCPMODS; do
  cp "$(first "$AOSP"/out/target/product/*/obj/JAVA_LIBRARIES/"${m}"_intermediates/javalib.jar)" \
    "$R/fw/bcp/$m.jar"
  BCP+=("fw/bcp/$m.jar")
done
MP=$(first "$INT"/packages/providers/MediaProvider/apex/framework/framework-mediaprovider/*/dex/framework-mediaprovider.jar)
if [ -n "$MP" ]; then
  cp "$MP" "$R/fw/bcp/framework-mediaprovider.jar"
  BCP+=("fw/bcp/framework-mediaprovider.jar")
else
  echo "  NOTE: framework-mediaprovider is not built; apps that use MediaStore will fail"
fi
# Shared libraries an app may ask for with <uses-library>, as fw/lib/<name>.jar.
mkdir -p "$R/fw/lib"
for lib in org.apache.http.legacy; do
  J=$(first "$AOSP"/out/target/product/*/system/framework/"$lib".jar)
  if [ -n "$J" ]; then
    cp "$J" "$R/fw/lib/$lib.jar"
  else
    echo "  NOTE: $lib is not built (m $lib); apps that ask for it will not find its classes"
  fi
done
cp "$FRES" "$R/fw/"
cp "$AOSP/external/roboto-fonts/Roboto-Regular.ttf" "$R/fw/"
echo "== fw/ a4l's dex jars, from ${A4L_REV:0:12}"
"$A4L/tools/build-host-jars.sh" "$R/fw" || die "tools/build-host-jars.sh failed"
BCP+=("fw/aclshims.jar")

# --- bionic/ ------------------------------------------------------------------
echo "== bionic/"
ACL_BIONIC_ARCH="$BARCH" "$A4L/tools/stage-bionic-runtime.sh" "$R/bionic" > "$W/bionic.log" 2>&1 || {
  tail -n 20 "$W/bionic.log" >&2
  die "tools/stage-bionic-runtime.sh failed"
}
[ -x "$R/bionic/linker64" ] || die "no bionic/linker64 was staged"
[ -f "$R/bionic/bionic/libstdc++.so" ] ||
  echo "  NOTE: no libstdc++.so in bionic/ (old-toolchain apps such as libGDX games need it; ACL_NDK)"
# The layout of the bionic just staged, which a4l is compiled with (-Dbionic_offsets). It
# goes beside the directory, not in it: it is an input of a4l's build, not of a run.
"$A4L/tools/gen-bionic-offsets.sh" --require "$W/bionic-offsets.h" "$ARCH" > "$W/offsets.log" 2>&1 || {
  cat "$W/offsets.log" >&2
  die "tools/gen-bionic-offsets.sh could not measure bionic's layout"
}

# --- system/ ------------------------------------------------------------------
echo "== system/"
SYSDIR=$(cd "$(dirname "$SYSXML")/.." && pwd)
mkdir -p "$R/system/etc/security/cacerts"
cp -r "$SYSDIR/fonts" "$R/system/fonts"
cp "$SYSXML" "$R/system/etc/fonts.xml"
# The same two things are read under ANDROID_ROOT, which is art/: Chromium's WebView takes
# its font files from $ANDROID_ROOT/fonts and crashes on a worker thread without them, and
# conscrypt (every Java HTTPS connection, and WebView's) reads $ANDROID_ROOT/etc/security/
# cacerts. Links, so that there is one copy and a store filled in later is seen at both.
ln -s ../system/fonts "$R/art/fonts"
mkdir -p "$R/art/etc/security"
ln -s ../../../system/etc/security/cacerts "$R/art/etc/security/cacerts"
if [ "$CACERTS" = 1 ]; then
  "$A4L/tools/gen-cacerts.sh" "$R/system/etc/security/cacerts" > "$W/cacerts.log" 2>&1 || {
    tail -n 10 "$W/cacerts.log" >&2
    die "tools/gen-cacerts.sh failed"
  }
  [ -n "$(find "$R/system/etc/security/cacerts" -type f -print -quit)" ] ||
    die "tools/gen-cacerts.sh wrote no certificates"
fi

# --- webview/ -----------------------------------------------------------------
if [ "$WEBVIEW" = 1 ]; then
  echo "== webview/"
  mkdir -p "$R/webview"
  cp "$AOSP/external/chromium-webview/prebuilt/$WV/webview.apk" "$R/webview/webview.apk"
fi

# --- boot image ---------------------------------------------------------------
# As tools/build-boot-image.sh, with two differences: the jars are compiled where they are
# staged and recorded at the paths they will have under --prefix, and the instruction set is
# the target's. The tree's x86-64 dex2oat compiles for either.
if [ "$BOOTIMG" = 1 ]; then
  echo "== fw/$ISA/boot.art, for jars under $PREFIX"
  FILES=() LOCS=() ARGS=()
  for spec in com.android.art:core-oj com.android.art:core-libart com.android.art:okhttp \
              com.android.art:bouncycastle com.android.art:apache-xml \
              com.android.i18n:core-icu4j com.android.conscrypt:conscrypt; do
    rel="art/apex/${spec%%:*}/javalib/${spec##*:}.jar"
    [ -f "$R/$rel" ] || die "missing $rel"
    FILES+=("$R/$rel")
    LOCS+=("$PREFIX/$rel")
  done
  for rel in "${BCP[@]}"; do
    FILES+=("$R/$rel")
    LOCS+=("$PREFIX/$rel")
  done
  for i in "${!FILES[@]}"; do ARGS+=(--dex-file="${FILES[$i]}" --dex-location="${LOCS[$i]}"); done
  BCP_FILES=$(IFS=:; printf '%s' "${FILES[*]}")
  BCP_LOCS=$(IFS=:; printf '%s' "${LOCS[*]}")
  mkdir -p "$R/fw/$ISA"
  "$X/bin/dex2oat64" --instruction-set="$ISA" --instruction-set-features=default \
    --compiler-filter=speed \
    --image="$R/fw/$ISA/boot.art" --oat-file="$R/fw/$ISA/boot.oat" \
    --base="${ACL_IMAGE_BASE:-0x70000000}" \
    --runtime-arg -Xms64m --runtime-arg -Xmx512m \
    --runtime-arg -Xbootclasspath:"$BCP_FILES" \
    --runtime-arg -Xbootclasspath-locations:"$BCP_LOCS" \
    --android-root="$X" --host "${ARGS[@]}" > "$W/dex2oat.log" 2>&1 || {
    tail -n 25 "$W/dex2oat.log" >&2
    die "dex2oat failed"
  }
  [ -f "$R/fw/$ISA/boot.art" ] || die "dex2oat wrote no boot.art"
  [ "$ISA" != x86_64 ] || "$A4L/tools/check-boot-image.py" "$R/fw/$ISA"/boot*.oat || true
  printf '%s\n' "$BCP_LOCS" > "$R/fw/$ISA/boot.bcp"
fi

# --- licenses/ ----------------------------------------------------------------
# The notices of the projects most of this comes from, and not all of them: a product that
# ships this goes by the tree it was built in.
echo "== licenses/"
mkdir -p "$R/licenses"
for n in art bionic/libc libcore frameworks/base external/conscrypt external/icu external/roboto-fonts; do
  cp "$AOSP/$n/NOTICE" "$R/licenses/$(printf %s "$n" | tr / -).NOTICE"
done
# dex2oat64 on arm64 is one static program: what is linked into it is distributed with it.
# All of it is under Apache-2.0, BSD-style, zlib or public-domain terms; the lz4 here is the
# library (lib/, BSD 2-clause), not the project's GPL command-line programs.
if [ "$ARCH" = aarch64 ] && [ -f "$R/art/bin/dex2oat64" ]; then
  for n in external/lz4/lib/LICENSE external/vixl/LICENCE external/zlib/LICENSE \
           external/lzma/NOTICE external/boringssl/NOTICE external/libcxx/NOTICE \
           external/libcxxabi/NOTICE bionic/libm/NOTICE; do
    if [ -f "$AOSP/$n" ]; then
      cp "$AOSP/$n" "$R/licenses/$(printf %s "${n%/*}" | tr / -).NOTICE"
    fi
  done
fi

# --- MANIFEST -----------------------------------------------------------------
{
  echo "layout=$LAYOUT"
  echo "arch=$ARCH"
  echo "a4l_rev=$A4L_REV"
  echo "a4l_dirty=$A4L_DIRTY"
  printf %s "$JNI_STAMPS"
  echo "aosp_tag=$AOSP_TAG"
  echo "prefix=$PREFIX"
  echo "boot_image=$BOOTIMG"
  echo "webview=$WEBVIEW"
  echo "cacerts=$CACERTS"
  echo "bionic_offsets_sha256=$(sha256sum "$W/bionic-offsets.h" | cut -d' ' -f1)"
  echo "staged=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
} > "$R/MANIFEST"
[ "$A4L_DIRTY" != yes ] || echo "WARNING: the a4l checkout has uncommitted changes"

chmod -R u+w,go=rX,u+rX "$R"
# Into place: --out is absent or an empty directory (checked above).
if [ -d "$OUT" ]; then rmdir "$OUT"; fi
mv "$R" "$OUT"
install -m 0644 "$W/bionic-offsets.h" "$OFFSETS"
check_dir "$OUT" >/dev/null || die "what was just staged does not check out: $OUT"

if [ -n "$TAR" ]; then
  tar --zstd --sort=name --owner=0 --group=0 --numeric-owner -cf "$TAR" -C "$OUT" .
  echo "packed: $TAR, sha256 $(sha256sum "$TAR" | cut -d' ' -f1)"
fi
echo "staged $(du -sh "$OUT" | cut -f1) for $ARCH at $OUT"
echo "bionic layout for a4l's build (-Dbionic_offsets): $OFFSETS"
cat "$OUT/MANIFEST"
