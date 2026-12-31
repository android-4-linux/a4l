# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/brightness/Main.java. No GPL-3.0 sources.
#
# The screen's brightness while an app is on it: its window's screenBrightness, and the level a
# camera's preview raises it to, each put back after. The backlight is a pretend one of 51 steps
# that starts at 2, in place of /sys/class/backlight inside bubblewrap: a real one is not
# touched. The camera is libcamera's simulated one, as in run_camera_preview_test.py.
#
# Needs what that test needs, and a kernel with /sys/class/backlight. Exits 77 (skip) otherwise.
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_camera_preview_test import CAMERA, no_module
from run_texture_view_test import first, skip, start_weston

SKIP = 77
STEPS = 10


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_brightness_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1:]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    bwrap = shutil.which("bwrap")
    if bwrap is None or not os.path.isdir("/usr/share/libcamera"):
        return skip("no bubblewrap, or no libcamera installed in /usr")
    if not os.path.isdir("/sys/class/backlight"):
        return skip("no /sys/class/backlight")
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
    work = tempfile.mkdtemp(prefix="a4l-brightness-")
    weston = None
    try:
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        light = os.path.join(work, "a4l-test")
        for d in (app, cls, light):
            os.makedirs(d)
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "brightness/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", app]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.brightness",
                                launcher="com.acl.brightness.Main",
                                permissions=["android.permission.CAMERA"]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "brightness.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])
        described = os.path.join(work, "virtual.yaml")
        with open(described, "w") as fh:
            fh.write(CAMERA)
        for name, value in (("type", "raw"), ("max_brightness", "51"), ("brightness", "2")):
            with open(os.path.join(light, name), "w") as fh:
                fh.write(value + "\n")

        def level(new=None):
            path = os.path.join(light, "brightness")
            if new is not None:
                with open(path, "w") as fh:
                    fh.write(f"{new}\n")
            with open(path) as fh:
                text = fh.read().strip()
            return int(text) if text else -1

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_ALLOW_DEVICES="camera",
                   LIBCAMERA_PIPELINES_MATCH_LIST="virtual",
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.Popen(
            [bwrap, "--dev-bind", "/", "/", "--tmpfs", "/usr/share/libcamera", "--ro-bind",
             described, "/usr/share/libcamera/pipeline/virtual/virtual.yaml",
             "--tmpfs", "/sys/class/backlight", "--bind", light, "/sys/class/backlight/a4l-test",
             os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--present"],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            errors="replace")
        late = threading.Timer(150, p.kill)
        late.start()
        lines, steps, wrong = [], 0, []
        try:
            for line in p.stdout:
                lines.append(line)
                m = re.search(r"BRIGHT: (\S+) (\d+)\s*$", line)
                if not m:
                    continue
                steps += 1
                want = int(m[2])
                if m[1] == "slider":  # someone moves the slider while the preview runs
                    time.sleep(0.4)
                    if level() != 31:
                        wrong.append(f"slider: {level()} before it is moved, not 31")
                    level(want)
                # The fixture goes on 0.9 s after it said this.
                end = time.monotonic() + 0.7
                while level() != want and time.monotonic() < end:
                    time.sleep(0.02)
                if level() != want:
                    wrong.append(f"{m[1]}: {level()}, not {want}")
            p.wait()
        finally:
            late.cancel()
        out = "".join(lines)
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "bwrap:" in out and not steps:
            return skip("bubblewrap could not start", out[-2000:])
        if no_module(out):
            sys.stderr.write(f"FAIL: the camera module did not load\n{out[-4000:]}\n")
            return 1
        if " 0 camera(s) from" in out:
            return skip("no libcamera with a simulated camera", out[-2000:])
        if "no capture buffers" in out:
            return skip("no device to take the simulated camera's buffers from", out[-2000:])
        if level() != 40:
            wrong.append(f"after the exit: {level()}, not 40")
        if wrong or steps != STEPS or "BRIGHT: done" not in out:
            sys.stderr.write(out[-5000:])
            sys.stderr.write(f"\nFAIL: {steps} steps of {STEPS}\n")
            sys.stderr.write("".join(w + "\n" for w in wrong))
            return 1
        sys.stdout.write("OK: the backlight follows the window and a camera's preview, and is "
                         "put back, but not over a level set meanwhile\n")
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
