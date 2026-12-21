# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/bluetooth_le/Main.java. No GPL-3.0
# sources.
#
# Bluetooth LE and GATT classes with no device in reach. An app that uses them (a sensor app
# with a BLE plugin) could not start: a4l had no BluetoothGattCallback, no GATT attribute
# classes, no advertiser and no ScanRecord, and loading the app's plugin failed on the first
# missing class. The fixture uses them as an app does: the GATT attribute classes hold and
# convert values and pass through a Parcel; advertising data is parsed and a scan filter
# matched against it; and with no Bluetooth daemon (the test names a system bus that is not
# there) a connection is reported failed, advertising unsupported, and a GATT server takes
# no service.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_bluetooth_le_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
SAMPLES = ("model", "parcel", "scan-record", "scan-filter", "connect", "discover",
           "advertise", "server")


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_bluetooth_le_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-btle-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "bluetooth_le/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.btle",
                                launcher="com.acl.btle.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "btle.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="20", ACL_BIN=acl,
                   ACL_ALLOW_DEVICES="nearby",
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   # No Bluetooth daemon, whatever this machine has: a bus that is not there.
                   DBUS_SYSTEM_BUS_ADDRESS="unix:path=" + os.path.join(work, "no-bus"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "BTLE: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        failed = [line for line in re.findall(r"BTLE: (\S+ FAIL.*)", out)]
        missing = [n for n in SAMPLES if f"BTLE: {n} ok" not in out
                   and not any(f.startswith(n + " ") for f in failed)]
        failed += [f"{n}: not logged" for n in missing]
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        sys.stdout.write(f"OK: {len(SAMPLES)} Bluetooth LE and GATT checks\n")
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
