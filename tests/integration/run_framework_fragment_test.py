# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/framework_fragment/Main.java. No GPL-3.0
# sources.
#
# The framework's own fragments (android.app.Fragment) live as their Activity does: one added in
# code has its view made, is started, resumed, paused, stopped and destroyed, and a loader begun
# in it runs. a4l made such fragments and told them nothing more, and Gmail's setup screen, which
# loads its accounts that way, listed none. For the app's first screen, which native code
# launches, and for a second, which HostBootstrap does.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston and a render node. Exits
# 77 (skip) where any of these is missing.
#
# Usage: run_framework_fragment_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
PACKAGE = "com.acl.fragments"
# What each screen's fragment is told, in order. The first is looked at until it is resumed again.
WANT = {"Main": ["view", "start", "resume", "loaded", "pause", "stop", "start", "resume"],
        "Two": ["view", "start", "resume", "loaded", "pause", "stop", "destroy"]}


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_framework_fragment_test.py <a4l> <android.jar>\n")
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
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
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

    work = tempfile.mkdtemp(prefix="a4l-frag-")
    weston = None
    try:
        cls, app = os.path.join(work, "cls"), os.path.join(work, "app")
        os.makedirs(cls)
        os.makedirs(app)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "framework_fragment/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", app]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                                activities=[(f"{PACKAGE}.Main$Two", None, {})]))
        unaligned, apk = os.path.join(work, "u.apk"), os.path.join(work, "fragment.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="30", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))

        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=120)
        rc, out = p.returncode, p.stdout + p.stderr
        if rc == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        told = {name: re.findall(rf"FRAG: {name} (\w+)", out) for name in WANT}
        told["Main"] = told["Main"][:len(WANT["Main"])]
        if told != WANT or "FRAG: done" not in out or rc != 0:
            sys.stderr.write(f"FAIL: exit {rc}, the fragments were told {told}\n{out[-6000:]}\n")
            return 1
        sys.stdout.write("OK: both screens' fragments and loaders went with their Activity\n")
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
    sys.exit(main())
