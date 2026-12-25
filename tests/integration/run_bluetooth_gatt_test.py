# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/bluetooth_gatt/Main.java and
# tests/fixtures/bluez_mock.py. No GPL-3.0 sources.
#
# LE scan and the GATT client over BlueZ. a4l's BluetoothLeScanner and BluetoothGatt are
# backed by the host's Bluetooth daemon over D-Bus (svc/bluetooth). The test runs a private
# bus with a stand-in for the daemon on it (bluez_mock.py: an adapter and one LE device with
# a small GATT database), names that bus as the system bus, and runs the fixture, which
# scans with a filter, connects, discovers, reads, writes, reads a descriptor, is refused a
# read, takes a notification, asks the MTU, pairs and disconnects. Then it checks what the
# daemon was asked: an LE discovery filter, a write with a response, StartNotify for the
# write to the client configuration descriptor, and a pairing agent.
#
# The device pairs by numeric comparison. Three runs: ACL_BT_PAIRING=accept (bonded),
# =reject (not bonded, and the daemon was told Rejected), and unset, where a4l shows its
# pairing dialog and the run ends with it up.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon, and Python's dbus and gi modules. Exits 77 (skip) where any is
# missing.
#
# Usage: run_bluetooth_gatt_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip, start_weston

SKIP = 77
STEPS = ("found", "scan", "batch", "first", "opportunistic", "lost", "uuids", "rssi", "connect", "discover",
         "read", "write", "descriptor", "refused", "notify", "mtu", "reliable", "bond",
         "disconnect", "dropped", "unexplained", "held")
ASKED = ("SetDiscoveryFilter DuplicateData=1 Transport=le", "StartDiscovery", "StopDiscovery",
         "Connect", "ReadValue level", "WriteValue 1 2 3 type=request",
         "WriteValue 7 8 type=reliable", "StartNotify",
         "RegisterAgent KeyboardDisplay", "Pair", "Disconnect",
         "Connect, to be dropped", "Connect, to be dropped unexplained")
# What the daemon logs of the pairing, by what was answered.
PAIRED = {"accept": "pairing confirmed", "reject": "pairing refused org.bluez.Error.Rejected",
          "dialog": "Pair"}


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_bluetooth_gatt_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-btgatt-")
    weston = bus = mock = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "bluetooth_gatt/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.btgatt",
                                launcher="com.acl.btgatt.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "btgatt.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        # 2. Three runs, each against a daemon of its own: the pairing confirmed, the
        #    pairing refused, and the pairing left to a4l's dialog, which nobody answers.
        for mode in ("accept", "reject", "dialog"):
            run_dir = os.path.join(work, mode)
            os.makedirs(run_dir)
            address = "unix:path=" + os.path.join(run_dir, "bus")
            bus = subprocess.Popen([daemon, "--session", "--nofork", "--address=" + address],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            for _ in range(50):
                if os.path.exists(os.path.join(run_dir, "bus")):
                    break
                time.sleep(0.1)
            mock_log = os.path.join(run_dir, "mock.log")
            with open(mock_log, "wb") as log:
                mock = subprocess.Popen(
                    [sys.executable, os.path.join(fixtures, "bluez_mock.py")],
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

            env = dict(os.environ)
            env.update(WAYLAND_DISPLAY=display, ACL_BIN=acl, ACL_PRESENT_GPU="1",
                       ACL_ALLOW_DEVICES="nearby",
                       ACL_RUN_TIMEOUT="20" if mode == "dialog" else "30",
                       DBUS_SYSTEM_BUS_ADDRESS=address,
                       XDG_CACHE_HOME=os.path.join(run_dir, "cache"),
                       XDG_DATA_HOME=os.path.join(run_dir, "data"))
            env.pop("ACL_BT_PAIRING", None)
            if mode != "dialog":
                env["ACL_BT_PAIRING"] = mode
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env, capture_output=True,
                               text=True, timeout=180)
            out = p.stdout + p.stderr
            if p.returncode == SKIP:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            for proc in (mock, bus):
                proc.terminate()
                proc.wait(timeout=5)
            mock = bus = None
            with open(mock_log) as fh:
                asked = fh.read()
            # The dialog is not answered: the run ends with it up, before the disconnect.
            steps = STEPS if mode != "dialog" else STEPS[:STEPS.index("bond")]
            want = list(ASKED) + [PAIRED[mode]]
            if mode == "dialog":
                want.remove("Disconnect")
                want.remove("Connect, to be dropped")
                want.remove("Connect, to be dropped unexplained")
            failed = [line.split("BTGATT: ", 1)[1] for line in out.splitlines()
                      if "BTGATT: " in line and " FAIL " in line]
            failed += [f"{s}: not logged" for s in steps if f"BTGATT: {s} ok" not in out
                       and not any(f.startswith(s + " ") for f in failed)]
            failed += [f"the daemon did not log: {a}" for a in want if "MOCK: " + a not in asked]
            # The link the app had up when it ended is dropped by a4l: the daemon keeps one
            # that nobody drops, and the device is not found by the next run. With the
            # dialog up the run is stopped with the first link up, and with no other.
            drops = sum(1 for line in asked.splitlines() if line.strip() == "MOCK: Disconnect")
            if drops != (2 if mode != "dialog" else 1):
                failed.append(f"the daemon was asked to disconnect {drops} time(s): the link "
                              "up at the end was not dropped")
            # The daemon answers after the link has gone, later than a4l waits as it ends:
            # that is no failure to drop it, and is not logged as one.
            said = "asked BlueZ to drop 1 link(s) this process made: 0 confirmed, 0 refused, 1 not"
            if said not in out:
                failed.append("a4l did not log what became of the link it made: "
                              + str([line for line in out.splitlines() if "to drop" in line]))
            # The second read, taken while the first is under way, is refused here, and the
            # first such refusal is warned of, once.
            busy = "readCharacteristic refused: another operation is under way"
            if out.count(busy) != 1:
                failed.append(f"warned {out.count(busy)} times of a refused read, not once")
            if "FATAL EXCEPTION" in out:
                failed.append("an exception reached the main loop")
            if mode == "dialog" and "pairing dialog shown (step 0)" not in out:
                failed.append("a4l did not show its pairing dialog")
            if failed:
                sys.stderr.write(f"FAIL ({mode}):\n  " + "\n  ".join(failed)
                                 + f"\n--- daemon:\n{asked[-1500:]}\n--- app:\n{out[-5000:]}\n")
                return 1
        sys.stdout.write(f"OK: {len(STEPS)} LE scan, GATT and pairing steps against a stand-in "
                         "Bluetooth daemon; pairing confirmed, refused, and asked in a dialog\n")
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
