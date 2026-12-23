# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/idle_gate/Main.java. No GPL-3.0
# sources.
#
# The idle gate on the default present path (the render thread's): a screen that has not
# changed since the last frame drawn is not drawn again, and a view that asks for frames gets
# them. The fixture shows one color, changes it once, animates for a second asking for each
# frame from onDraw while drawing the same color, and is still again. With ACL_DIRTY_STATS a4l
# reports how many of each 120 frames were skippable; most of a still screen's are. A skipped
# frame commits nothing to the compositor either: over the still spell, a4l's wl_surface
# commits (WAYLAND_DEBUG) come at about the 5 Hz safety redraw, not at every frame. The
# animation is drawn at about the display's rate. And the change shows: the last frame a4l
# drew (ACL_GPU_DUMP) has the new color.
#
# Then the gate's check (ACL_IDLE_GATE_CHECK), which draws every frame and compares what each
# one the gate would have skipped rendered with the frame before: none of this fixture's
# differ. With "no-views", which leaves views' invalidates out of the gate's decision, the
# color change is one that would have been skipped, and the check reports it with the view
# that recorded again.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_idle_gate_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
SKIPPABLE = re.compile(r"dirty-stats: (\d+)/(\d+) frames skippable")
CHECKED = re.compile(r"gate-check: 120 frames: (\d+) would have been skipped, (\d+) of them "
                     r"changed")
STILL = re.compile(r"IG: still (\d+) (\d+)")
COMMIT = re.compile(r"^\[(\d\d):(\d\d):(\d\d)\.(\d+)\].* -> wl_surface#\d+\.commit\(\)",
                    re.MULTILINE)
DAY_MS = 86_400_000


def commits_per_second(out):
    """wl_surface commits a second over the fixture's first still spell, or None."""
    m = STILL.search(out)
    if not m:
        return None
    start, end = int(m.group(1)), int(m.group(2))
    span = (end - start) % DAY_MS
    if span <= 0:
        return None
    n = 0
    for h, mi, sec, frac in COMMIT.findall(out):
        t = ((int(h) * 60 + int(mi)) * 60 + int(sec)) * 1000 + int(frac[:3].ljust(3, "0"))
        if (t - start) % DAY_MS < span:
            n += 1
    return n * 1000.0 / span


MISSED = re.compile(r"gate-check: frame \d+ changed but would have been skipped; recorded "
                    r"again: (.*)")


def colored(ppm, rgb):
    """How many pixels of a P6 dump are exactly `rgb`; -1 if it is not one."""
    with open(ppm, "rb") as fh:
        data = fh.read()
    parts = data.split(b"\n", 3)
    if len(parts) < 4 or parts[0] != b"P6":
        return -1
    px = parts[3]
    target = bytes(rgb)
    return sum(1 for i in range(0, len(px) - 2, 3) if px[i:i + 3] == target)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_idle_gate_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-idlegate-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "idle_gate/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.idlegate",
                                launcher="com.acl.idlegate.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "idle-gate.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        def launch(**extra):
            env = {k: v for k, v in os.environ.items() if k != "ACL_IDLE_GATE_CHECK"}
            env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_DIRTY_STATS="1",
                       ACL_GPU_DUMP=os.path.join(work, "last.ppm"),
                       XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, "data"), **extra)
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"],
                               env=env, capture_output=True, text=True, timeout=180)
            return p, p.stdout + p.stderr

        p, out = launch(WAYLAND_DEBUG="client")
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "IG: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        windows = [(int(a), int(b)) for a, b in SKIPPABLE.findall(out)]
        failed = []
        # Of each 120 frames of a still screen, all but the safety redraws (one every 200 ms)
        # and the change are skippable; ask for most.
        if not windows or max(a for a, _ in windows) < 90:
            failed.append(f"skippable frames per window: {windows}; a still screen's are "
                          f"mostly skippable")
        rate = commits_per_second(out)
        if rate is None or rate > 12:
            failed.append(f"{rate} commits a second while the screen was still; a skipped "
                          f"frame commits nothing")
        m = re.search(r"IG: animated draws=(\d+)", out)
        draws = int(m.group(1)) if m else -1
        if draws < 40:
            failed.append(f"the view was drawn {draws} times in the second it asked for every "
                          f"frame")
        blue = colored(os.path.join(work, "last.ppm"), (0, 0, 255))
        if blue < 1000:
            failed.append(f"the last frame drawn has {blue} pixels of the new color")

        # The check: nothing the gate would have skipped changed.
        _, out = launch(ACL_IDLE_GATE_CHECK="1")
        checked = [(int(a), int(b)) for a, b in CHECKED.findall(out)]
        m = re.search(r"IG: animated draws=(\d+)", out)
        if "IG: done" not in out or not checked:
            failed.append("check: no report" if "IG: done" in out
                          else "check: the fixture did not finish")
        elif sum(a for a, _ in checked) < 90 or sum(b for _, b in checked) != 0:
            failed.append(f"check: would have been skipped / of them changed, per 120 frames: "
                          f"{checked}; expected many skipped and none changed")
        if not m or int(m.group(1)) < 40:
            failed.append(f"check: the view was drawn {m.group(1) if m else '?'} times in the "
                          f"second it asked for every frame")
        # Leaving views' invalidates out, the color change would have been skipped: the check
        # sees it, and names the view.
        _, out = launch(ACL_IDLE_GATE_CHECK="no-views")
        missed = MISSED.findall(out)
        if not any("com.acl.idlegate.Main$Fill" in m for m in missed):
            failed.append(f"check without views' invalidates: reported {missed}, not the "
                          f"color change of Main$Fill")
        # With a second thread reading the connection, as a driver's swapchain does, the
        # frame callback is often read by it and wakes no one: the frames still come.
        _, out = launch(ACL_WL_SECOND_READER="1")
        m = re.search(r"IG: animated draws=(\d+)", out)
        shared = int(m.group(1)) if m else -1
        if "ACL_WL_SECOND_READER: a second thread" not in out:
            failed.append("second reader: it was not started")
        elif "IG: done" not in out:
            failed.append("second reader: the fixture did not finish")
        elif shared < 20:
            failed.append(f"second reader: the view was drawn {shared} times in the second "
                          f"it asked for every frame")
        elif colored(os.path.join(work, "last.ppm"), (0, 0, 255)) < 1000:
            failed.append("second reader: the last frame drawn has not the new color")
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        sys.stdout.write(f"OK: skippable {windows}; {rate:.1f} commits/s while still; "
                         f"{draws} animated draws; the change shows; checked {checked}; "
                         f"without views' invalidates {len(missed)} missed\n")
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
