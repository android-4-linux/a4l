# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_location_nmea_test.py and
# run_location_auto_test.py. No GPL-3.0 sources.
#
# An app that stops listening for locations, as one does when its map goes out of sight. The
# source is a stand-in GeoClue2 (geoclue_stub_main.cpp) on a private bus standing in for the
# system bus. tests/fixtures/location_stop_app gets a fix and stops listening, three times over.
# a4l closes its GeoClue2 connection each time, and the thread that brought the fixes ends with
# it. The thread stayed attached to the VM, and ART ended the app.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, dbus-daemon, a render node and a
# Wayland compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_location_stop_app_test.py <a4l> <android.jar> <acl-geoclue-stub>
import glob
import os
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_location_stop_app_test.py <a4l> <android.jar> "
                         "<acl-geoclue-stub>\n")
        return 2
    acl, android_jar, stub = sys.argv[1:4]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        return skip("dbus-daemon not installed")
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

    work = tempfile.mkdtemp(prefix="a4l-locstop-")
    weston = None
    procs = []
    try:
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "location_stop_app/Main.java")])
        run([d8, "--min-api", "31", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.locstop",
                                launcher="com.acl.locstop.Main",
                                permissions=["android.permission.ACCESS_FINE_LOCATION"]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "locstop.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={work}/bus"],
                               stdout=subprocess.PIPE, text=True)
        procs.append(bus)
        address = bus.stdout.readline().strip()
        geoclue = subprocess.Popen([stub], stdout=subprocess.PIPE, text=True,
                                   env={"PATH": "/usr/bin:/bin",
                                        "DBUS_SYSTEM_BUS_ADDRESS": address})
        procs.append(geoclue)
        if geoclue.stdout.readline().strip() != "STUB: ready":
            sys.stderr.write("FAIL: the stand-in GeoClue2 did not start\n")
            return 1

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ)
        env.pop("ACL_LOCATION_LATLON", None)
        env.pop("ACL_LOCATION_FILTER", None)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_ALLOW_DEVICES="location",
                   ACL_LOCATION="geoclue",
                   DBUS_SYSTEM_BUS_ADDRESS=address,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=240)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if p.returncode != 0 or any(f"STOP: {w}" not in out
                                    for w in ("fix 1", "fix 2", "fix 3", "done")):
            sys.stderr.write(f"FAIL: exit {p.returncode}; wanted three fixes and the end\n"
                             f"{out[:6000]}\n")
            return 1
        sys.stdout.write("OK: the app had a fix and stopped listening, three times over\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in reversed(procs):
            proc.terminate()
            proc.wait(timeout=5)
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
