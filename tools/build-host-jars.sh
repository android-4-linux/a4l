#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l build tooling, taken out of tools/run-apk.sh so that the staging
# tool builds the same two jars the same way. Uses the AOSP tree's javac and d8 (Apache-2.0)
# as black boxes. No GPL-3.0 sources.
#
# Build a4l's two dex jars from framework/acl_host into <outdir>:
#   aclshims.jar   the framework-facing classes (android.** and the two bridges the framework
#                  instantiates), for the BOOT classpath
#   hostboot.jar   the rest of org/acl/internal/**, for the app classpath
# tools/run-apk.sh's header has why there are two. They are compiled against the tree's real
# framework, at --release 8 so that this ART's d8 takes the class files.
#
# Both are written under new names and moved into place only when both exist: a failed build
# leaves <outdir> as it was. Callers that run in parallel hold their own lock around this.
#
# Usage: tools/build-host-jars.sh <outdir>
#   ACL_AOSP_ROOT   the AOSP tree (required): prebuilts/jdk, out/host/linux-x86/bin/d8 and the
#                   framework classes
set -u
unset -f grep egrep fgrep sed awk ls find 2>/dev/null || true

OUT="${1:?usage: build-host-jars.sh <outdir>}"
AOSP="${ACL_AOSP_ROOT:-}"
[ -n "$AOSP" ] || { echo "build-host-jars: set ACL_AOSP_ROOT to a built AOSP tree" >&2; exit 1; }
ACLROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
first() { for p in "$@"; do [ -e "$p" ] && { printf '%s\n' "$p"; return; }; done; }

D8="$AOSP/out/host/linux-x86/bin/d8"
JAVAC=$(first "$AOSP"/prebuilts/jdk/jdk11/linux-x86/bin/javac "$AOSP"/prebuilts/jdk/jdk17/linux-x86/bin/javac)
FWCLASSES=$(first "$AOSP"/out/target/common/obj/JAVA_LIBRARIES/framework-minus-apex_intermediates/classes.jar)
CORECLASSES=$(first "$AOSP"/out/host/common/obj/JAVA_LIBRARIES/core-libart-hostdex_intermediates/classes.jar)
[ -x "$D8" ] || { echo "build-host-jars: d8 not found at $D8" >&2; exit 1; }
[ -x "${JAVAC:-}" ] || { echo "build-host-jars: javac not found under $AOSP/prebuilts/jdk" >&2; exit 1; }
[ -n "${FWCLASSES:-}" ] || {
  echo "build-host-jars: framework-minus-apex classes.jar is not built (m framework-minus-apex)" >&2
  exit 1
}
command -v zip >/dev/null 2>&1 || { echo "build-host-jars: zip not found" >&2; exit 1; }

mkdir -p "$OUT" || exit 1
OUT=$(cd "$OUT" && pwd)
W=$(mktemp -d "${TMPDIR:-/tmp}/acl-host-jars-XXXXXX") || exit 1
trap 'rm -rf "$W"' EXIT
log="$W/host-jars.log"
mkdir -p "$W/cls" "$W/bootdex" "$W/appdex"

fail() {
  rm -f "$OUT/aclshims.jar.new" "$OUT/hostboot.jar.new"
  echo "build-host-jars: the host jars (framework/acl_host) did not build:" >&2
  tail -n 40 "$log" >&2
  exit 1
}

find "$ACLROOT/framework/acl_host" -name '*.java' > "$W/sources.txt"
"$JAVAC" -cp "$FWCLASSES${CORECLASSES:+:$CORECLASSES}" --release 8 -d "$W/cls" \
  @"$W/sources.txt" > "$log" 2>&1 || fail

# Framework-facing -> the boot jar; the rest -> the app jar.
{
  find "$W/cls/android" -name '*.class' 2>/dev/null
  find "$W/cls/org/acl/internal" -name 'BluetoothBridge*.class' 2>/dev/null
  find "$W/cls/org/acl/internal" -name 'NsdBridge*.class' 2>/dev/null
} > "$W/boot.txt"
find "$W/cls/org" -name '*.class' 2>/dev/null | grep -vE '/(BluetoothBridge|NsdBridge)' > "$W/app.txt"
[ -s "$W/boot.txt" ] && [ -s "$W/app.txt" ] || { echo "no classes to dex" >> "$log"; fail; }
"$D8" --min-api 24 --output "$W/bootdex" @"$W/boot.txt" >> "$log" 2>&1 || fail
"$D8" --min-api 24 --output "$W/appdex" @"$W/app.txt" >> "$log" 2>&1 || fail

rm -f "$OUT/aclshims.jar.new" "$OUT/hostboot.jar.new"
( cd "$W/bootdex" && zip -X -0 -q "$OUT/aclshims.jar.new" classes*.dex ) >> "$log" 2>&1 || fail
( cd "$W/appdex" && zip -X -0 -q "$OUT/hostboot.jar.new" classes*.dex ) >> "$log" 2>&1 || fail
mv -f "$OUT/aclshims.jar.new" "$OUT/aclshims.jar" || fail
mv -f "$OUT/hostboot.jar.new" "$OUT/hostboot.jar" || fail
