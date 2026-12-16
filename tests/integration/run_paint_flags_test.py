# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/paint_flags/Main.java. No GPL-3.0
# sources.
#
# Paint's flags given back as set, and a scaled bitmap filtered as FILTER_BITMAP_FLAG asks:
# through drawBitmap with a dst rect and with a Matrix, and through a BitmapShader, with
# Java's default paint, a paint without the flag, and no paint. The fixture draws each into
# a bitmap and reads the pixels back.
#
# Also text: getTextPath's outline, filled, against the same text drawn, and text drawn
# centered and right-aligned against the same drawn from where it then starts.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, and a render node. Exits 77
# (skip) where any is missing.
#
# Usage: run_paint_flags_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
CASES = ["default-flags", "flags-round-trip", "rect-filtered", "rect-unfiltered",
         "rect-no-paint", "matrix-filtered", "shader-filtered", "text-path",
         "text-path-chars", "text-path-empty", "text-align"]


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_paint_flags_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-paintflags-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "paint_flags/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.paintflags",
                                launcher="com.acl.paintflags.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "paint-flags.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"],
                           env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "PF: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        failed = []
        for case in CASES:
            m = re.search(rf"PF: {case} (ok|FAIL .*)", out)
            if not m:
                failed.append(f"{case}: no report")
            elif m.group(1) != "ok":
                failed.append(f"{case}: {m.group(1)[5:]}")
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        sys.stdout.write(f"OK: {len(CASES)} paint flag cases as Android has them\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
