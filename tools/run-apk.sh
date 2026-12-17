#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original run harness; plan.md §5 (Tier B), docs/framework-bootstrap.md (A1.1),
# docs/art-host-spike.md (M3); AOSP host toolchain (d8, javac) + framework-minus-apex boot jars
# (Apache-2.0). No GPL-3.0 sources.
#
# Run an unmodified APK on the real host-ART backend (--vm=art) with a4l's vendored framework and
# the org.acl.internal.HostBootstrap runtime environment. This is the developer counterpart to the
# tests/integration/run_*_art_test.py harnesses; unlike them it is interactive (--present) and takes
# an arbitrary APK.
#
# THE KEY MECHANISM (docs/framework-bootstrap.md A3) — the boot-vs-app classpath split:
#   framework-minus-apex sits on the ART BOOT classpath (-Xbootclasspath). A boot-classpath class
#   can only resolve other boot-classpath classes, so a4l's clean-room android.* shims (which the
#   framework references — android.net.ConnectivityManager, android.bluetooth.*, ...) MUST also be
#   on the boot classpath, not the app classpath, or every such reference is an Unresolved Reference
#   that becomes a bare NoClassDefFoundError when called (this silently broke Dialog.setView). So we
#   compile framework/acl_host once and split it into TWO dex jars:
#     - boot jar (aclshims):  android/**  +  org/acl/internal/{BluetoothBridge,NsdBridge}
#                             reference only framework classes + each other)  -> ACL_ART_BOOTCLASSPATH
#     - app  jar (hostboot):  the rest of org/acl/internal/**  (HostBootstrap/PresentDriver, which
#                             reference app-bundled androidx/Compose)          -> ACL_ART_HOST_BOOTSTRAP
#   HostBootstrap is still found by native FindClass because the system classloader delegates to boot.
#
# Usage:   tools/run-apk.sh <app.apk> [extra a4l args, e.g. --present --main=...]
# Env:     ACL_ART_HOME   (required) host ART build out/host/linux-x86 (libart.so + apex/com.android.art)
#          ACL_BIN        a4l binary            (default: <repo>/build/src/shell/a4l)
#          ACL_RUN_TIMEOUT seconds              (default: 60; 0 disables the timeout)
#          ACL_APK        APK path if $1 omitted
# Exits 77 (meson "skip" convention) when the host-ART build or toolchain is absent.
set -u
# AOSP's environment sometimes shadows coreutils with shell functions; use the real binaries.
unset -f grep egrep fgrep sed awk ls find 2>/dev/null || true

SKIP=77
die_skip() { printf 'SKIP: %s\n' "$1" >&2; exit "$SKIP"; }

HOME_DIR="${ACL_ART_HOME:-}"
[ -n "$HOME_DIR" ] && [ -d "$HOME_DIR" ] || die_skip "ACL_ART_HOME not set to a host ART build (out/host/linux-x86)"
[ -f "$HOME_DIR/lib64/libart.so" ] || die_skip "no libart.so under ACL_ART_HOME ($HOME_DIR)"

# The AOSP tree root is three levels above out/host/linux-x86.
ROOT=$(cd "$HOME_DIR/../../.." && pwd)
# The repo root is two levels above this script (tools/run-apk.sh).
ACLROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
ACL_BIN="${ACL_BIN:-$ACLROOT/build/src/shell/a4l}"
[ -x "$ACL_BIN" ] || die_skip "no a4l binary at $ACL_BIN (build it, or name another with ACL_BIN)"

APK="${1:-${ACL_APK:-}}"
[ -n "$APK" ] && [ -f "$APK" ] || { printf 'usage: %s <app.apk> [acl args...]\n' "$0" >&2; exit 2; }
# Absolute: it is the app's dex location, and ART finds compiled code (ACL_AOT) only for one.
case "$APK" in /*) ;; *) APK="$PWD/$APK" ;; esac
shift 2>/dev/null || true

first() { for p in "$@"; do [ -e "$p" ] && { printf '%s\n' "$p"; return; }; done; }

D8="$HOME_DIR/bin/d8"
JAVAC=$(first "$ROOT"/prebuilts/jdk/jdk11/linux-x86/bin/javac "$ROOT"/prebuilts/jdk/jdk17/linux-x86/bin/javac)
[ -x "$D8" ] || die_skip "d8 not found at $D8"
[ -x "${JAVAC:-}" ] || die_skip "javac not found under $ROOT/prebuilts/jdk"

# Framework the acl_host shims compile against (real android.* to bind method signatures).
FWCLASSES=$(first "$ROOT"/out/target/common/obj/JAVA_LIBRARIES/framework-minus-apex_intermediates/classes.jar)
CORECLASSES=$(first "$ROOT"/out/host/common/obj/JAVA_LIBRARIES/core-libart-hostdex_intermediates/classes.jar)
[ -n "${FWCLASSES:-}" ] || die_skip "framework-minus-apex classes.jar not built (m framework-minus-apex)"

# Framework BOOT jars (PRODUCT_BOOT_JARS, system), in order; framework-minus-apex is the anchor.
# Every framework module builds to <module>_intermediates/javalib.jar, i.e. they ALL share the
# basename "javalib.jar". dex2oat's boot image is multi-image (--single-image is rejected for a
# primary boot image on host) and names each component after that basename, so they would all
# collide on boot-javalib.art and overwrite each other. Expose each jar under a unique name via a
# stable symlink and use THAT as the bootclasspath entry, so image components are unique and the
# baked dex locations match at run time.
BCPLINKS="$ACLROOT/build/framework/artjars/bcp"
mkdir -p "$BCPLINKS"
BOOT=""
for m in framework-minus-apex framework-graphics ext telephony-common voip-common ims-common; do
  j=$(first "$ROOT"/out/target/product/*/obj/JAVA_LIBRARIES/${m}_intermediates/javalib.jar)
  if [ -n "$j" ]; then
    ln -sfn "$j" "$BCPLINKS/${m}.jar"
    BOOT="${BOOT:+$BOOT:}$BCPLINKS/${m}.jar"
  fi
done
# framework-mediaprovider: the com.android.mediaprovider apex's exported framework. android.provider
# .MediaStore and its nested classes ($Images$Media, $Files, $Audio, ...) live HERE, not in
# framework-minus-apex, so any app touching the gallery/media store hits NoClassDefFoundError on
# MediaStore without it (Telegram's LaunchActivity.onCreate, castlab's expo-media-library, F-Droid).
# Its dex jar is under the soong intermediates tree, not the JAVA_LIBRARIES dir the loop scans.
MPJAR=$(first "$ROOT"/out/soong/.intermediates/packages/providers/MediaProvider/apex/framework/framework-mediaprovider/*/dex/framework-mediaprovider.jar)
if [ -n "$MPJAR" ]; then
  ln -sfn "$MPJAR" "$BCPLINKS/framework-mediaprovider.jar"
  BOOT="${BOOT:+$BOOT:}$BCPLINKS/framework-mediaprovider.jar"
fi
[ -n "$BOOT" ] || die_skip "framework boot jars not built (m framework-minus-apex framework-graphics ...)"
FRES=$(first "$ROOT"/out/target/product/*/system/framework/framework-res.apk)

W=$(mktemp -d "${TMPDIR:-/tmp}/acl-run-apk-XXXXXX")
trap 'rm -rf "$W"' EXIT

# --- App-bundle input (.apkm / .apks / .xapk = a zip of split APKs) -----------------------------
# An app-bundle install is base.apk + split_config.{abi,density,language}.apk. a4l runs the base
# directly, so: merge the host-abi split's lib/ into the run APK (a4l's native-lib extractor reads
# the run APK), and hand the density/language RESOURCE splits to a4l via ACL_SPLIT_APKS — the
# framework ResourcesManager stacks them onto base so split-only resources resolve (see
# HostBootstrap.appResourcesViaSplits). Without this, bundle apps miss config-split resources
# (a -xxhdpi drawable, a localized string) and throw Resources$NotFoundException.
SPLITS=""
BUNDLE=""
case "$APK" in
  *.apkm|*.apks|*.xapk)
    BUNDLE=1
    BDIR="$W/bundle"; mkdir -p "$BDIR"
    unzip -o -q "$APK" '*.apk' -d "$BDIR" 2>/dev/null || die_skip "cannot unzip app-bundle $APK"
    # An .xapk (APKPure's) names its splits in manifest.json: the base as <package>.apk, the
    # config splits config.<abi|density|lang>.apk. They are renamed to the names a Play bundle
    # uses (base.apk, split_config.*.apk, split_<id>.apk), which the rest of this reads. The
    # names come from a downloaded file: only a plain file name of the bundle's top level, and
    # an id of letters, digits, '.', '_' and '-', is used; a split already so named is left.
    if unzip -o -q "$APK" manifest.json -d "$BDIR" 2>/dev/null && [ -f "$BDIR/manifest.json" ]; then
      python3 -I - "$BDIR" <<'XAPK' || die_skip "cannot read the manifest.json of app-bundle $APK"
import json
import os
import re
import sys

d = sys.argv[1]
with open(os.path.join(d, "manifest.json"), encoding="utf-8") as fh:
    m = json.load(fh)
NAME = re.compile(r"[A-Za-z0-9._-]+")
for s in m.get("split_apks") or []:
    f, i = s.get("file"), s.get("id")
    if not (isinstance(f, str) and isinstance(i, str) and NAME.fullmatch(i)
            and NAME.fullmatch(f) and f.endswith(".apk") and not f.startswith(".")):
        continue
    to = "base.apk" if i == "base" else "split_" + i + ".apk"
    src, dst = os.path.join(d, f), os.path.join(d, to)
    if f != to and os.path.isfile(src) and not os.path.lexists(dst):
        os.rename(src, dst)
XAPK
    fi
    BASEAPK=$(first "$BDIR/base.apk" "$BDIR"/*base*.apk)
    [ -n "$BASEAPK" ] || die_skip "no base.apk inside app-bundle $APK"
    # The APKs run as they were signed, as an installed bundle does: base.apk is the app, and
    # the host-abi split goes with the resource splits in ACL_SPLIT_APKS, which a4l extracts the
    # native libraries from. Merging the split's lib/ into a copy of the base, as was done, ran
    # an APK no publisher made, and one whose signature no longer verified.
    RUNAPK="$BASEAPK"
    HOSTABI=x86_64; case "$(uname -m)" in aarch64|arm64) HOSTABI=arm64_v8a;; esac
    ABISPLIT=$(first "$BDIR/split_config.$HOSTABI.apk" "$BDIR"/*"$HOSTABI"*.apk)
    # Density resource split matching a4l's advertised DPI (default mdpi=160), + the host-locale
    # language split. The base language/densities stay in base.apk; splits only supplement.
    DPI="${ACL_DENSITY_DPI:-160}"
    if   [ "$DPI" -le 140 ]; then DENS=ldpi
    elif [ "$DPI" -le 200 ]; then DENS=mdpi
    elif [ "$DPI" -le 220 ]; then DENS=tvdpi
    elif [ "$DPI" -le 280 ]; then DENS=hdpi
    elif [ "$DPI" -le 400 ]; then DENS=xhdpi
    elif [ "$DPI" -le 560 ]; then DENS=xxhdpi
    else DENS=xxxhdpi; fi
    add_split() { [ -f "$1" ] && SPLITS="${SPLITS:+$SPLITS:}$1"; }
    add_split "$ABISPLIT"
    DENSSPLIT=$(first "$BDIR/split_config.$DENS.apk")
    [ -z "$DENSSPLIT" ] && DENSSPLIT=$(first "$BDIR"/split_config.xxhdpi.apk "$BDIR"/split_config.xhdpi.apk \
                                            "$BDIR"/split_config.hdpi.apk "$BDIR"/split_config.mdpi.apk)
    add_split "$DENSSPLIT"
    LANG2="${LANG%%_*}"; LANG2="${LANG2%%.*}"; [ -n "$LANG2" ] && add_split "$BDIR/split_config.$LANG2.apk"
    # Install-time asset packs and feature splits (every split_*.apk that is not a config
    # split): Android installs them with the base, and their assets are the app's. A Unity game
    # keeps its data in one (split_UnityDataAssetPack.apk); left out, Gems of War found none.
    for f in "$BDIR"/split_*.apk; do
      case "$(basename "$f")" in split_config.*) ;; *) add_split "$f";; esac
    done
    APK="$RUNAPK"
    printf 'run-apk: app-bundle -> base + %s natives; resource splits: %s\n' "$HOSTABI" "${SPLITS:-none}" >&2
    ;;
esac

# The two dex jars live at a STABLE path, not in $W: a dex2oat boot image bakes in the dex
# *locations* of every bootclasspath entry, so aclshims.jar must sit at the same path when the
# image is built (tools/build-boot-image.sh) and when the app runs, or ART rejects the image
# ("Image component ... does not match a boot class path component") and silently falls back to
# imageless. Rebuilt only when a framework/acl_host source is newer than the jar.
JARDIR="$ACLROOT/build/framework/artjars"
ACLSHIMS="$JARDIR/aclshims.jar"
HOSTBOOT="$JARDIR/hostboot.jar"
mkdir -p "$JARDIR"
jars_stale() {
  [ -f "$ACLSHIMS" ] && [ -f "$HOSTBOOT" ] || return 0
  [ -n "$(find "$ACLROOT/framework/acl_host" -name '*.java' -newer "$ACLSHIMS" -print -quit 2>/dev/null)" ]
}
# Built under a lock, as tests run this script in parallel. A build that fails leaves the jars
# as they were and stops the run: started without them, the app dies in its first call into
# them, far from the cause.
build_jars() {
  # tools/build-host-jars.sh makes both under new names and moves them into place only when
  # both exist, from the tree the host ART build is in.
  if ! ACL_AOSP_ROOT="$ROOT" "$ACLROOT/tools/build-host-jars.sh" "$JARDIR"; then
    printf 'run-apk: the host jars (framework/acl_host) did not build\n' >&2
    return 1
  fi
  # The jars changed, so any previously built boot image no longer matches them.
  rm -rf "$JARDIR/x86_64" 2>/dev/null
}
if jars_stale; then
  ( flock 8; if jars_stale; then build_jars; fi ) 8> "$JARDIR/.jars.lock" || exit 1
fi

# aclshims.jar joins the BOOT classpath so framework-minus-apex resolves the android.* shims.
BOOT="$BOOT:$ACLSHIMS"

# A boot image built for exactly this bootclasspath (tools/build-boot-image.sh) lets ART run the
# framework compiled ahead of time, where without one it is interpreted until the JIT gets to the
# parts that run hot. It is built here when there is none or a bootclasspath jar or dex2oat is
# newer, under a lock, as tests run this script in parallel; it takes seconds.
# ACL_USE_BOOT_IMAGE=0 runs imageless.
if [ "${ACL_USE_BOOT_IMAGE:-1}" != "0" ] && [ -z "${ACL_ART_BOOT_IMAGE:-}" ]; then
  IMG="$JARDIR/x86_64/boot.art"
  image_stale() {
    [ -f "$IMG" ] && [ -f "$JARDIR/x86_64/boot.bcp" ] || return 0
    local j
    for j in ${BOOT//:/ } "$ACL_ART_HOME"/apex/com.android.{art,i18n,conscrypt}/javalib/*.jar \
             "$ACL_ART_HOME"/bin/dex2oat64; do
      [ "$j" -nt "$IMG" ] && return 0
    done
    return 1
  }
  if image_stale; then
    (
      flock 9
      if image_stale; then
        echo "run-apk: building the boot image for this bootclasspath" >&2
        "$ACLROOT/tools/build-boot-image.sh" "$JARDIR" > "$JARDIR/boot-image.log" 2>&1 || true
        grep '^warning: ' "$JARDIR/boot-image.log" >&2 || true
      fi
    ) 9> "$JARDIR/.boot-image.lock"
  fi
  if image_stale; then
    echo "run-apk: no boot image (see $JARDIR/boot-image.log); running imageless" >&2
  else
    export ACL_ART_BOOT_IMAGE="$JARDIR/boot.art"
  fi
fi

# The app's own code. Without this its dex is interpreted at every start until the JIT compiles
# what runs hot. dex2oat compiles it ahead of time against the boot image, to where ART looks:
# oat/x86_64/ beside the APK when the APK's directory is writable, $ANDROID_DATA/dalvik-cache
# when it is not. tools/desktop-entry.sh compiles at install, and its entries start the app with
# ACL_AOT=1, which compiles again first if the APK, the boot image or hostboot.jar has changed.
#   ACL_AOT=1        compile if what is there is out of date, then run
#   ACL_AOT=only     compile if what is there is out of date, then exit
#   ACL_AOT=remove   delete what was compiled for this APK, then exit
#   ACL_AOT_FILTER   speed-profile (the default) compiles the classes and methods listed in the
#                    baseline profile the APK carries; an APK with none is left to the JIT.
#                    speed compiles all of it: for Spotify, 334 MB against 6 MB.
# What a4l knows about each compile (a stamp, a lock, dex2oat's log) is kept in the
# dalvik-cache, and compiling deletes what was compiled for APKs that are gone.
aot() {
  local mode="$1" data cache key odex stamp want filter imgdir bcp ctx dir file
  if [ -n "${ANDROID_DATA+x}" ]; then
    data="$ANDROID_DATA"
  else
    case "${XDG_DATA_HOME:-}" in
      /*) data="$XDG_DATA_HOME/a4l/android-data" ;;
      *) data="$HOME/.local/share/a4l/android-data" ;;
    esac
  fi
  case "$data" in
    /*) ;;
    *) echo "run-apk: not compiled: ANDROID_DATA is not absolute" >&2; return 1 ;;
  esac
  cache="$data/dalvik-cache/x86_64"
  # ART's dalvik-cache name: the path without its leading /, each / an @, then @classes.dex.
  key="${APK#/}"
  key="$cache/${key//\//@}@classes"
  stamp="$key.a4l"
  dir="${APK%/*}"
  file="${APK##*/}"
  if [ -w "$dir" ]; then
    # ART's name beside the APK: oat/<isa>/, then the file name with .odex for its extension.
    case "$file" in
      *.*) odex="$dir/oat/x86_64/${file%.*}.odex" ;;
      *) echo "run-apk: not compiled: the APK's file name has no extension" >&2; return 1 ;;
    esac
  else
    odex="$key.dex"
  fi
  if [ "$mode" = remove ]; then
    rm -f "$odex" "${odex%.*}.vdex" "$stamp" "$key.log" "$key.lock"
    rmdir "$dir/oat/x86_64" "$dir/oat" 2>/dev/null
    echo "run-apk: removed what was compiled for $APK" >&2
    return 0
  fi
  if [ -n "$BUNDLE" ]; then
    echo "run-apk: not compiled: an app bundle runs from a new copy each time" >&2
    return 1
  fi
  imgdir="${ACL_ART_BOOT_IMAGE:+${ACL_ART_BOOT_IMAGE%/*}/x86_64}"
  if [ -z "$imgdir" ] || [ ! -f "$imgdir/boot.bcp" ]; then
    echo "run-apk: not compiled: no boot image with its boot.bcp" >&2
    return 1
  fi
  filter="${ACL_AOT_FILTER:-speed-profile}"
  want="a4l-aot 1 $filter $(stat -Lc '%s %Y' "$APK" "$imgdir/boot.art" "$HOSTBOOT" | paste -sd' ')"
  # The stamp's first line; the second names the APK, the third what was compiled for it.
  current() { local l; { IFS= read -r l < "$stamp"; } 2>/dev/null && [ "$l" = "$want" ]; }
  current && return 0
  (umask 077 && mkdir -p "$cache") || return 1
  mkdir -p "${odex%/*}" || return 1
  (
    flock 9
    current && exit 0
    for s in "$cache"/*@classes.a4l; do
      [ -f "$s" ] || continue
      a=$(sed -n 2p "$s")
      o=$(sed -n 3p "$s")
      if [ -n "$a" ] && [ ! -e "$a" ]; then
        case "$o" in *.odex|*@classes.dex) rm -f "$o" "${o%.*}.vdex" ;; esac
        case "$o" in */oat/x86_64/*) rmdir "${o%/*}" "${o%/*/*}" 2>/dev/null ;; esac
        rm -f "${s%.a4l}".{a4l,log,lock}
      fi
    done
    rm -f "$odex" "${odex%.*}.vdex"
    work="$cache/.${key##*/}.$$"
    tmp="${odex%/*}/.${file}.$$"
    trap 'rm -f "$work".* "$tmp".*' EXIT
    done_stamp() { printf '%s\n%s\n%s\n' "$want" "$APK" "$odex" > "$stamp"; }
    prof=()
    if [ "$filter" = speed-profile ]; then
      "$ACL_BIN" profile "$APK" "$work.prof" 2> "$work.err"
      rc=$?
      if [ "$rc" -ne 0 ]; then
        if [ "$rc" -eq 4 ]; then
          echo "run-apk: not compiled: the APK has no baseline profile" \
               "(ACL_AOT_FILTER=speed compiles all of it)" >&2
        else
          echo "run-apk: not compiled: $(tail -1 "$work.err")" >&2
        fi
        done_stamp
        exit 0
      fi
      prof=(--profile-file="$work.prof")
    fi
    bcp=$(cat "$imgdir/boot.bcp")
    ctx="${ACL_ART_FRAMEWORK:+$ACL_ART_FRAMEWORK:}$HOSTBOOT"
    echo "run-apk: compiling the app ($filter)" >&2
    if "$HOME_DIR/bin/dex2oat64" --instruction-set=x86_64 --instruction-set-features=default \
         --compiler-filter="$filter" "${prof[@]}" --boot-image="$ACL_ART_BOOT_IMAGE" \
         --runtime-arg -Xbootclasspath:"$bcp" --runtime-arg -Xbootclasspath-locations:"$bcp" \
         --class-loader-context="PCL[$ctx]" --dex-file="$APK" --dex-location="$APK" \
         --oat-file="$tmp.odex" --android-root="$HOME_DIR" --host > "$key.log" 2>&1 \
       && mv -f "$tmp.vdex" "${odex%.*}.vdex" && mv -f "$tmp.odex" "$odex"; then
      echo "run-apk: compiled the app: $(du -h "$odex" | cut -f1) in $odex" >&2
    else
      echo "run-apk: not compiled: dex2oat failed (see $key.log)" >&2
    fi
    # Also after a failure, so that it is not tried at every start; it is tried again when
    # something it depends on changes.
    done_stamp
  ) 9> "$key.lock"
}
case "${ACL_AOT:-0}" in
  0) ;;
  only|remove) aot "$ACL_AOT"; exit $? ;;
  *) aot "$ACL_AOT" ;;
esac

# The bionic bridge (ADR-5): an app's lib/<abi>/*.so are bionic-ABI, so they load only through
# a4l's in-process bionic linker. Stage the runtime (linker + sysroot incl. a4l's libandroid.so +
# libz + the PIE stub) and point ACL_BIONIC_* at it. a4l's Runtime.nativeLoad hook is gated on
# ACL_BIONIC_LINKER, so without this a native app (React Native, Flutter, …) fails on the first
# System.loadLibrary. Best-effort: if a bionic runtime can't be staged (no built bionic in the AOSP tree),
# skip it — Java-only apps still run. See tools/stage-bionic-runtime.sh + docs/ndk-scope.md.
BIONIC_ARGS=()
# The tree the host ART build is in, unless another is named.
if ACL_AOSP_ROOT="${ACL_AOSP_ROOT:-$ROOT}" "$ACLROOT/tools/stage-bionic-runtime.sh" "$W/bionic-runtime" >/dev/null 2>&1; then
  BIONIC_ARGS=(ACL_BIONIC_LINKER="$W/bionic-runtime/linker64"
               ACL_BIONIC_SYSROOT="$W/bionic-runtime/bionic"
               ACL_BIONIC_STUB="$W/bionic-runtime/stub")
else
  printf 'run-apk: no bionic runtime staged (no built bionic in the AOSP tree?); native libs will not load\n' >&2
fi

# Provision a CA trust store so app HTTPS works: a4l points ANDROID_ROOT at $HOME_DIR, and AOSP
# conscrypt reads system CAs from $ANDROID_ROOT/etc/security/cacerts. Without it every TLS
# handshake fails ("Trust anchor for certification path not found"). Idempotent + best-effort.
"$ACLROOT/tools/gen-cacerts.sh" "$HOME_DIR/etc/security/cacerts" || \
  printf 'run-apk: CA trust store not provisioned; app HTTPS may fail\n' >&2

TIMEOUT="${ACL_RUN_TIMEOUT:-60}"
RUNNER=(env
  ACL_ART_BOOTCLASSPATH="$BOOT"
  ACL_ART_NATIVE=1
  "${BIONIC_ARGS[@]}"
  ACL_ART_HOST_BOOTSTRAP="$HOSTBOOT")
# Where System.loadLibrary finds a4l's supplemental native libs (libsoundpool.so etc.). ART's
# boot-classloader loader resolves via both java.library.path (ACL_ART_LIBPATH) and the dynamic
# linker path, so set both.
# From the build ACL_BIN is in (<build>/src/shell/a4l, so <build>/src/audio), not from
# <repo>/build whatever is run: that paired a new a4l with an old library when the build under
# test was elsewhere. An installed a4l has none there and loads its installed one itself.
SOUNDPOOL_DIR="$(cd "$(dirname "$ACL_BIN")/.." 2>/dev/null && pwd)/audio"
if [ -f "$SOUNDPOOL_DIR/libsoundpool.so" ]; then
  RUNNER+=(ACL_ART_LIBPATH="$SOUNDPOOL_DIR"
           LD_LIBRARY_PATH="$SOUNDPOOL_DIR:${LD_LIBRARY_PATH:-}")
fi
[ -n "${FRES:-}" ] && RUNNER+=(ACL_ART_FRAMEWORK_RES="$FRES")
# Shared libraries an app may ask for with <uses-library> (as <name>.jar): those AOSP has built.
LIBLINKS="$ACLROOT/build/framework/artjars/lib"
mkdir -p "$LIBLINKS"
for lib in org.apache.http.legacy; do
  j=$(first "$ROOT"/out/target/product/*/system/framework/"$lib".jar)
  if [ -n "$j" ]; then ln -sfn "$j" "$LIBLINKS/$lib.jar"; else rm -f "$LIBLINKS/$lib.jar"; fi
done
RUNNER+=(ACL_SHARED_LIBS="$LIBLINKS")
# Config-split resource APKs (from an app-bundle input) -> a4l loads base + these via the framework
# ResourcesManager so split-only resources resolve. An explicit ACL_SPLIT_APKS in the environment
# wins (manual override); otherwise use what the bundle extraction above found.
[ -n "${ACL_SPLIT_APKS:-}" ] && SPLITS="$ACL_SPLIT_APKS"
[ -n "${SPLITS:-}" ] && RUNNER+=(ACL_SPLIT_APKS="$SPLITS")
RGFONT=$(first "$ROOT"/external/roboto-fonts/Roboto-Regular.ttf)
[ -n "${RGFONT:-}" ] && RUNNER+=(ACL_GRAPHICS_FONT="$RGFONT")
[ -f "$HOME_DIR/lib64/libacl_graphics_jni.so" ] && RUNNER+=(ACL_ART_GRAPHICS_LIB="$HOME_DIR/lib64/libacl_graphics_jni.so")
# android.opengl.GLES20/GLES30 natives (GLSurfaceView path); binds to host Mesa libGLESv2.
[ -f "$HOME_DIR/lib64/libacl_gles_jni.so" ] && RUNNER+=(ACL_ART_GLES_LIB="$HOME_DIR/lib64/libacl_gles_jni.so")
# WebView: auto-discover the vendored Chromium WebView prebuilt from the AOSP tree so WebView apps
# need NO manual ACL_WEBVIEW_APK. Safe to set for every app because HostBootstrap arms the provider
# LAZILY — it only extracts/loads the ~96MB libwebviewchromium.so when the app FIRST constructs a
# WebView, so non-WebView apps (even ones that merely reference android.webkit) pay nothing. An
# explicit ACL_WEBVIEW_APK in the environment wins. The APK is readable in the sandbox (/mnt is bound).
if [ -z "${ACL_WEBVIEW_APK:-}" ]; then
  WVAPK=$(first "$ROOT"/external/chromium-webview/prebuilt/x86_64/webview.apk)
  [ -n "${WVAPK:-}" ] && ACL_WEBVIEW_APK="$WVAPK"
fi
if [ -n "${ACL_WEBVIEW_APK:-}" ]; then
  RUNNER+=(ACL_WEBVIEW_APK="$ACL_WEBVIEW_APK")
  printf 'run-apk: WebView provider available (lazy load on first use) -> %s\n' "$ACL_WEBVIEW_APK" >&2
fi
[ "$TIMEOUT" != "0" ] && RUNNER+=(timeout "$TIMEOUT")

# System fonts for the NATIVE (Flutter/Skia) engine. Skia's SkFontMgr_Android reads a HARDCODED
# /system/etc/fonts.xml and loads faces from $ANDROID_ROOT/fonts -- a4l has neither, so a real
# app's default (sans-serif/Roboto) text renders blank. Provide both by running a4l in a
# bubblewrap namespace that binds the AOSP target /system in place, plus the same fonts at
# $ANDROID_ROOT/fonts (= $HOME_DIR/fonts). No privilege needed; opt out with ACL_NO_SYSTEM=1,
# and it is skipped when bwrap or the font tree is absent (text then just falls back to missing).
SANDBOX=()
if [ -z "${ACL_NO_SYSTEM:-}" ] && command -v bwrap >/dev/null 2>&1; then
  SYSXML=$(first "$ROOT"/out/target/product/*/system/etc/fonts.xml)
  if [ -n "${SYSXML:-}" ]; then
    SYSDIR=$(cd "$(dirname "$SYSXML")/.." && pwd)   # .../<product>/system
    SANDBOX=(bwrap --dev-bind /dev /dev --proc /proc)
    # Optional kernel-level app-uid remap (ACL_SANDBOX_UID): a uid-1000 host user collides with
    # Android SYSTEM_UID, so Process.myUid()==SYSTEM_UID gates (WebViewFactory, ...) misfire. bwrap's
    # user namespace maps the host uid to a normal app uid, so getuid() is that value natively —
    # consistent for both framework identity and file ownership (the Java AclOs wrap is the fallback
    # for non-bwrap runs). e.g. ACL_SANDBOX_UID=10000.
    [ -n "${ACL_SANDBOX_UID:-}" ] && SANDBOX+=(--uid "$ACL_SANDBOX_UID" --gid "$ACL_SANDBOX_UID")
    for d in /*; do
      case "$d" in /proc|/dev|/system) continue ;; esac
      if [ -L "$d" ]; then SANDBOX+=(--symlink "$(readlink "$d")" "$d")
      elif [ -d "$d" ]; then SANDBOX+=(--bind "$d" "$d"); fi
    done
    # The engine's Skia (SkFontMgr_Android) resolves face filenames from fonts.xml against its
    # compiled-in SK_FONT_FILE_PREFIX, which in this engine build is "/fonts/" (root-relative), not
    # /system/fonts or $ANDROID_ROOT/fonts. Bind the AOSP fonts at all three so the faces resolve.
    SANDBOX+=(--ro-bind "$SYSDIR" /system \
              --ro-bind "$SYSDIR/fonts" "$HOME_DIR/fonts" \
              --ro-bind "$SYSDIR/fonts" /fonts)
    # The AOSP target's own fonts.xml is version 23 and maps sans-serif to a VARIABLE Roboto that
    # the engine's Skia yields no glyphs from (all default text renders blank). Override it with a
    # minimal config pointing at the STATIC faces in the same fonts dir. Opt out with ACL_AOSP_FONTS=1.
    FONTS_MIN="$ACLROOT/tools/aosp/fonts-min.xml"
    if [ -z "${ACL_AOSP_FONTS:-}" ] && [ -f "$FONTS_MIN" ]; then
      SANDBOX+=(--ro-bind "$FONTS_MIN" /system/etc/fonts.xml)
    fi
    # Dart's HttpClient (Flutter NetworkImage, dart:io TLS) loads its trusted roots on Android from
    # /system/etc/security/cacerts, which the AOSP target ships empty — so every HTTPS fetch fails
    # its cert check (network images never load). Bind the CA store gen-cacerts.sh already built
    # (hashed <subject>.0 PEMs) into that path. Opt out with ACL_NO_CACERTS=1.
    CACERTS="$HOME_DIR/etc/security/cacerts"
    if [ -z "${ACL_NO_CACERTS:-}" ] && [ -d "$CACERTS" ] && [ -n "$(ls -A "$CACERTS" 2>/dev/null)" ]; then
      # /system is bound read-only and the AOSP target has no .../security/cacerts dir, so bwrap
      # can't create that mountpoint under it. Overlay a writable tmpfs on the existing
      # /system/etc/security (its only contents, otacerts.zip + fsverity, aren't needed here) and
      # bind the CA store into it.
      SANDBOX+=(--tmpfs /system/etc/security --ro-bind "$CACERTS" /system/etc/security/cacerts)
    fi
    # Bionic's time zone loader, in the device build a4l stages for x86, opens only the fixed
    # /apex/com.android.tzdata/etc/tz/tzdata: without it an app's native clock is GMT whatever
    # its TZ says. Bind the ART home's there.
    if [ -f "$HOME_DIR/com.android.tzdata/etc/tz/tzdata" ]; then
      SANDBOX+=(--ro-bind "$HOME_DIR/com.android.tzdata" /apex/com.android.tzdata)
    fi
    printf 'run-apk: engine fonts via bwrap (/system/etc/fonts.xml + %s/fonts)\n' "$HOME_DIR" >&2
    # WebView command-line file (ACL_WEBVIEW_ARGS): Chromium's CommandLineUtil reads
    # /data/local/tmp/webview-command-line when the app is debuggable (HostBootstrap sets
    # FLAG_DEBUGGABLE under ACL_WEBVIEW_ARGS). The only way to pass Chromium flags (--disable-gpu,
    # --enable-logging=stderr) on the obfuscated release WebView APK. First token is argv[0] (ignored).
    # ACL_WEBVIEW_VULKAN drives the hardware AwDrawFn Vulkan functor (viz + functor share a4l's
    # Ganesh-Vulkan device, compositing straight into the present frame — no AHardwareBuffer copy).
    # That needs two Chromium switches: --webview-draw-functor-uses-vulkan (functor uses Vulkan) and
    # --disable-vulkan-surface (viz's GPU-init Vulkan runs headless — a4l has no Android WSI surface).
    # Auto-append them so ACL_WEBVIEW_VULKAN=1 is sufficient. NOTE: on a host with several Vulkan ICDs
    # installed, a non-matching ICD (e.g. intel on an AMD box) can crash the loader during Chromium's
    # vkCreateInstance — pin the loader to the working ICD via VK_DRIVER_FILES (it propagates into the
    # sandbox), e.g. VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.x86_64.json.
    WV_ARGS="${ACL_WEBVIEW_ARGS:-}"
    if [ -n "${ACL_WEBVIEW_VULKAN:-}" ]; then
      case "$WV_ARGS" in *webview-draw-functor-uses-vulkan*) ;; *) WV_ARGS="$WV_ARGS --webview-draw-functor-uses-vulkan" ;; esac
      case "$WV_ARGS" in *disable-vulkan-surface*) ;; *) WV_ARGS="$WV_ARGS --disable-vulkan-surface" ;; esac
      # Video is decoded by Chromium's own software decoders, not through MediaCodec. With MediaCodec
      # a stream plays (the clock runs) and the picture stays black: the frames go to a SurfaceTexture
      # that Chromium's compositor does not get them from here. Opt out with ACL_WEBVIEW_HW_VIDEO=1.
      if [ -z "${ACL_WEBVIEW_HW_VIDEO:-}" ]; then
        case "$WV_ARGS" in *disable-accelerated-video-decode*) ;; *) WV_ARGS="$WV_ARGS --disable-accelerated-video-decode" ;; esac
      fi
      # Reduce the checkerboard/blank-tile churn during zoom/scroll (opt out with ACL_NO_TILE_TUNING):
      #   --enable-low-res-tiling      with GPU raster cc disables low-res tiles, so a raster burst it
      #                                can't keep up with shows blank; force the low-res fallback back on
      #                                so those regions fill low-res -> sharp instead of blank.
      #   --enable-gpu-rasterization   force GPU raster even if a conservative host-GPU capability check
      #                                would leave it on the slower path.
      # These are cosmetic only: the ~2s map-zoom checkerboard is network tile-fetch latency (Blink
      # resource load), NOT an a4l throughput limit — proven by cc sitting fully idle (0 raster / 0
      # decode) for the whole ~2s stall while present runs at 240fps, and by 640x480 (1/8 the tiles)
      # taking the identical time. A --force-gpu-mem-available-mb budget bump did NOT help (1024==2048,
      # 4096 broke rendering). Low-res tiling just makes the wait fill low-res -> sharp instead of blank.
      if [ -z "${ACL_NO_TILE_TUNING:-}" ]; then
        case "$WV_ARGS" in *enable-low-res-tiling*) ;; *) WV_ARGS="$WV_ARGS --enable-low-res-tiling" ;; esac
        case "$WV_ARGS" in *enable-gpu-rasterization*) ;; *) WV_ARGS="$WV_ARGS --enable-gpu-rasterization" ;; esac
      fi
    fi
    if [ -n "$WV_ARGS" ]; then
      WVCL="$W/webview-command-line"
      printf '_ %s\n' "$WV_ARGS" > "$WVCL"
      SANDBOX+=(--tmpfs /data --dir /data/local/tmp --ro-bind "$WVCL" /data/local/tmp/webview-command-line)
      printf 'run-apk: WebView command line -> %s\n' "$WV_ARGS" >&2
    fi
  fi
fi

# Optional exec wrapper inserted just before the a4l binary (inside the sandbox), e.g. for
# tracing: ACL_EXEC_WRAP="strace -f -e trace=openat -qq -o /tmp/x.strace". Unset in normal runs.
read -r -a EXEC_WRAP <<< "${ACL_EXEC_WRAP:-}"
"${SANDBOX[@]}" "${RUNNER[@]}" "${EXEC_WRAP[@]}" "$ACL_BIN" run "$APK" --vm=art "$@" 2>&1
