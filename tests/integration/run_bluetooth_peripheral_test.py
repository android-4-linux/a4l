# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/bluetooth_peripheral/Main.java and
# tests/fixtures/bluez_mock.py. No GPL-3.0 sources.
# The peripheral role over BlueZ: advertising and a GATT server. a4l serves an advertisement
# and each GATT service as objects on the bus and registers them with the daemon
# (LEAdvertisingManager1, GattManager1). The test runs a private bus with a stand-in for the
# daemon on it (bluez_mock.py), which reads what was registered and then plays a phone that
# connects: it reads a characteristic, writes it, reads a descriptor, is refused a read, and
# turns notifications on. The fixture answers each through BluetoothGattServerCallback and
# notifies. Both sides are checked: the fixture's steps, and what the daemon and the phone
# saw (the advertisement's fields, the tree with no 0x2902 in it, the values, the refusal as
# NotPermitted, the notification).
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon, and Python's dbus and gi modules. Exits 77 (skip) where any is
# missing.
#
# Usage: run_bluetooth_peripheral_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip, start_weston

SKIP = 77
STEPS = ("service", "advertise", "connected", "mtu", "read", "write", "descriptor", "refuse",
         "subscribed", "notified")
SAW = ("RegisterAdvertisement Type=peripheral "
       "ServiceUUIDs=0000fff0-0000-1000-8000-00805f9b34fb Includes=local-name "
       "ManufacturerData=06d5=1 Timeout=0 Discoverable=True",
       "RegisterApplication 1 service(s)",
       "  GattCharacteristic1 0000fff1-0000-1000-8000-00805f9b34fb read,write,notify",
       "  GattCharacteristic1 0000fff2-0000-1000-8000-00805f9b34fb read",
       "  GattDescriptor1 00002901-0000-1000-8000-00805f9b34fb read",
       "central read 1 2 3", "central write ok", "central descriptor a4l",
       "central refused org.bluez.Error.NotPermitted", "central notified 9",
       "UnregisterAdvertisement", "UnregisterApplication")


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_bluetooth_peripheral_test.py <a4l> <android.jar>\n")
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
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        return skip("dbus-daemon not installed")
    if subprocess.run([sys.executable, "-c", "import dbus, dbus.service, gi.repository.GLib"],
                      capture_output=True).returncode != 0:
        return skip("Python's dbus and gi modules are not installed")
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

    work = tempfile.mkdtemp(prefix="a4l-btperiph-")
    weston = bus = mock = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "bluetooth_peripheral/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.btperipheral",
                                launcher="com.acl.btperipheral.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "btperipheral.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        # 2. A private bus with the stand-in daemon on it.
        address = "unix:path=" + os.path.join(work, "bus")
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--address=" + address],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(50):
            if os.path.exists(os.path.join(work, "bus")):
                break
            time.sleep(0.1)
        mock_log = os.path.join(work, "mock.log")
        with open(mock_log, "wb") as log:
            mock = subprocess.Popen([sys.executable, os.path.join(fixtures, "bluez_mock.py")],
                                    env=dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address),
                                    stdout=log, stderr=subprocess.STDOUT)
        ready = False
        for _ in range(50):
            with open(mock_log) as fh:
                ready = "MOCK: ready" in fh.read()
            if ready or mock.poll() is not None:
                break
            time.sleep(0.1)
        if not ready:
            with open(mock_log) as fh:
                return skip("the stand-in Bluetooth daemon did not start", fh.read()[-2000:])

        # 3. Run the fixture with that bus as the system bus.
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="25", ACL_BIN=acl,
                   ACL_ALLOW_DEVICES="nearby",
                   ACL_PRESENT_GPU="1", DBUS_SYSTEM_BUS_ADDRESS=address,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        with open(mock_log) as fh:
            saw = fh.read()
        failed = [line.split("BTPERIPH: ", 1)[1] for line in out.splitlines()
                  if "BTPERIPH: " in line and " FAIL " in line]
        failed += [f"{s}: not logged" for s in STEPS if f"BTPERIPH: {s} ok" not in out
                   and not any(f.startswith(s + " ") for f in failed)]
        failed += [f"the daemon did not log: {a}" for a in SAW
                   if "MOCK: " + a + "\n" not in saw]
        if "00002902" in saw:
            failed.append("a client configuration descriptor was given to the daemon")
        if "FAILED" in saw:
            failed.append("the stand-in phone had a call fail")
        if "FATAL EXCEPTION" in out:
            failed.append("an exception reached the main loop")
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed)
                             + f"\n--- daemon:\n{saw[-2500:]}\n--- app:\n{out[-5000:]}\n")
            return 1
        sys.stdout.write(f"OK: {len(STEPS)} advertising and GATT server steps against a "
                         "stand-in Bluetooth daemon and phone\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (mock, bus, weston):
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
