#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test driver; Mutter's RemoteDesktop and ScreenCast D-Bus interfaces
# as it describes them itself. No GPL-3.0 sources.
"""What follows a finger goes in even steps. A finger goes over a headless Mutter's touchscreen at
an even speed, and is reported each 11 ms, which is no multiple of a frame.
tests/fixtures/touch_scroll tells where the finger was at each frame. How far behind the frame that
is varies by milliseconds where the reports are handed on as they come (ACL_TOUCH_RESAMPLE=0), and
hardly where a4l works out the place for the frame.

Exit 77 (SKIP) when the AOSP host toolchain, host ART, Mutter or python-dbus is missing.
"""
import glob
import os
import re
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import time

from run_notify_test import first, skip, start_bus, stop
from run_permission_test import start_mutter

SKIP = 77
REPORT = 0.011  # seconds
SPEED = 0.5     # pixels a millisecond
LENGTH = 1.2    # seconds


class Finger:
    def __init__(self, address):
        import dbus
        self.dbus = dbus
        bus = dbus.bus.BusConnection(address)
        rd = "org.gnome.Mutter.RemoteDesktop"
        sc = "org.gnome.Mutter.ScreenCast"
        for _ in range(100):
            if bus.name_has_owner(rd) and bus.name_has_owner(sc):
                break
            time.sleep(0.1)
        path = dbus.Interface(bus.get_object(rd, "/org/gnome/Mutter/RemoteDesktop"),
                              rd).CreateSession()
        desk = bus.get_object(rd, path)
        self.desk = dbus.Interface(desk, rd + ".Session")
        ident = desk.Get(rd + ".Session", "SessionId",
                         dbus_interface="org.freedesktop.DBus.Properties")
        path = dbus.Interface(bus.get_object(sc, "/org/gnome/Mutter/ScreenCast"),
                              sc).CreateSession({"remote-desktop-session-id": ident})
        cast = dbus.Interface(bus.get_object(sc, path), sc + ".Session")
        self.stream = cast.RecordMonitor("", dbus.Dictionary({}, signature="sv"))
        self.desk.Start()

    def tap(self, x, y):
        """The first touch makes the touchscreen, which the app is then yet to ask for."""
        slot = self.dbus.UInt32(0)
        self.desk.NotifyTouchDown(self.stream, slot, float(x), float(y))
        self.desk.NotifyTouchUp(slot)

    def sweep(self, x, y):
        slot = self.dbus.UInt32(0)
        self.desk.NotifyTouchDown(self.stream, slot, float(x), float(y))
        start = time.monotonic()
        n = 0
        while (at := time.monotonic() - start) < LENGTH:
            self.desk.NotifyTouchMotion(self.stream, slot, x + at * 1000 * SPEED, float(y),
                                        ignore_reply=True)
            n += 1
            time.sleep(max(0.0, start + n * REPORT - time.monotonic()))
        self.desk.NotifyTouchUp(slot)


def wait_for(path, text, seconds):
    for _ in range(int(seconds * 10)):
        with open(path, errors="replace") as fh:
            out = fh.read()
        if text in out:
            return out
        time.sleep(0.1)
    return None


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_touch_scroll_test.py <a4l> <android.jar>\n")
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
    try:
        import dbus.bus  # noqa: F401
    except ImportError:
        return skip("no python-dbus")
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

    work = tempfile.mkdtemp(prefix="a4l-touchscroll-")
    bus = mutter = app = None
    try:
        cls, dexdir, pkg = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, pkg):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "touch_scroll/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), pkg)
        with open(os.path.join(pkg, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.touchscroll",
                                launcher="com.acl.touchscroll.Main"))
        unaligned, apk = os.path.join(work, "u.apk"), os.path.join(work, "touch-scroll.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=pkg)
        run([zipalign, "-f", "4", unaligned, apk])

        bus, address = start_bus(work)
        if bus is None:
            return skip(address)
        bus_env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS=address)
        mutter, display = start_mutter(bus_env, runtime_dir, os.path.join(work, "mutter.log"))
        if mutter is None:
            return skip(display)
        finger = Finger(address)

        spread = {}
        for on in ("1", "0"):
            env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_TOUCH_RESAMPLE=on,
                       XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, "data"))
            log = os.path.join(work, f"app{on}.log")
            with open(log, "wb") as fh:
                app = subprocess.Popen(
                    [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                     "--present"], env=env, stdout=fh, stderr=subprocess.STDOUT,
                    start_new_session=True)
            for _ in range(600):
                with open(log, errors="replace") as fh:
                    if "TS: ready" in fh.read() or app.poll() is not None:
                        break
                time.sleep(0.1)
            if app.poll() == SKIP:
                with open(log, errors="replace") as fh:
                    return skip("run-apk.sh (vendored framework not built)", fh.read()[-2000:])
            time.sleep(1.5)  # the window and its first frames
            finger.tap(220, 320)
            time.sleep(0.5)
            finger.sweep(220, 320)
            out = wait_for(log, "TS: done", 10)
            os.killpg(app.pid, signal.SIGTERM)
            app.wait(timeout=10)
            app = None
            if out is None:
                with open(log, errors="replace") as fh:
                    sys.stderr.write(f"FAIL: no report\n{fh.read()[-4000:]}\n")
                return 1
            events, late = map(int, re.search(r"TS: events (\d+) late (\d+)", out).groups())
            frames = [tuple(map(float, f.split(","))) for f in
                      "".join(re.findall(r"TS: frames (.*)\|", out)).split()]
            # How far the place is behind the frame, in ms, but for a part that is the same for
            # all. The first frames and the last have too few reports about them.
            behind = [t / 1000 - x / SPEED for t, x in frames][5:-3]
            if len(behind) < 30 or late:
                sys.stderr.write(f"FAIL: {len(frames)} frames, {events} events, {late} of them "
                                 "older than the one before\n")
                return 1
            spread[on] = statistics.pstdev(behind)
            sys.stdout.write(f"resample={on}: {len(frames)} frames, {events} events, "
                             f"{spread[on]:.2f} ms spread\n")
        if spread["1"] > 0.6 * spread["0"]:
            sys.stderr.write("FAIL: the steps are no more even than the reports\n")
            return 1
        sys.stdout.write("OK: what follows the finger goes in even steps\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if app is not None and app.poll() is None:
            os.killpg(app.pid, signal.SIGKILL)
        for proc in (mutter, bus):
            if proc is not None:
                stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
