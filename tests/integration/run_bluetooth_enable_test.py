# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/bluetooth_enable/Main.java and
# bluez_mock.py. No GPL-3.0 sources.
#
# An app asks to have Bluetooth turned on (BluetoothAdapter.ACTION_REQUEST_ENABLE). The request
# was dropped, and an app that waits for the answer only ever saw Bluetooth off. The user is
# asked with the desktop's dialog: a no leaves it off and gives RESULT_CANCELED; a yes lifts the
# radio's block, turns the adapter on and gives RESULT_OK; with Bluetooth on nobody is asked;
# and an app that may not use Bluetooth is refused without a question. No answer is stored.
# The radio's block is a file of the test's (ACL_RFKILL_DEVICE), so the machine's own is not
# touched, and the daemon is a stand-in on a bus of the test's.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, dbus-daemon,
# Python's dbus and gi modules, and a Wayland compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_bluetooth_enable_test.py <a4l> <android.jar> <permission stub>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip, start_weston

SKIP = 77
QUESTION = ("STUB: dialog com.acl.btenable | Allow Example to turn on Bluetooth? | "
            "Android app: com.acl.btenable | It is off now. It goes on for the whole device. -> ")
# What each run gives: whether the app may use Bluetooth, the user's answers, and what the app,
# the daemon and the desktop saw, in order.
RUNS = {
    "allowed": (True, "100",
                ["at first on false", "request 1 result 0 on false", "request 2 result -1 on true",
                 "request 3 result -1 on true", "turned off true", "state changed to 10",
                 "state changed to 12", "done"],
                ["Set Powered=1 refused: blocked", "Set Powered=1", "Set Powered=0",
                 "Set Powered=1"],
                [QUESTION + "1", QUESTION + "0", QUESTION + "0"]),
    "not allowed": (False, "",
                    ["at first on false", "request 1 result 0 on false",
                     "request 2 result 0 on false", "done"], [], []),
}


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_bluetooth_enable_test.py <a4l> <android.jar> <stub>\n")
        return 2
    acl, android_jar, stub_exe = sys.argv[1:4]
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

    work = tempfile.mkdtemp(prefix="a4l-bton-")
    weston = bus = mock = stub = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "bluetooth_enable/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.btenable",
                                launcher="com.acl.btenable.Main", target_sdk=31,
                                permissions=["android.permission.BLUETOOTH_CONNECT"]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "bton.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        # 2. The runs, each with a bus, a daemon and a desktop of its own.
        for name, (allowed, answers, want, daemon_saw, desktop_saw) in RUNS.items():
            run_dir = os.path.join(work, name.replace(" ", "-"))
            conf = os.path.join(run_dir, "config", "xdg-desktop-portal")
            portals = os.path.join(run_dir, "share", "xdg-desktop-portal", "portals")
            for d in (conf, portals):
                os.makedirs(d)
            with open(os.path.join(conf, "portals.conf"), "w") as fh:
                fh.write("[preferred]\ndefault=a4ltest\n")
            with open(os.path.join(portals, "a4ltest.portal"), "w") as fh:
                fh.write("[portal]\nDBusName=a4l.test.Dialog\n"
                         "Interfaces=org.freedesktop.impl.portal.Access;\n")
            rfkill = os.path.join(run_dir, "rfkill")
            open(rfkill, "wb").close()
            address = "unix:path=" + os.path.join(run_dir, "bus")
            bus = subprocess.Popen([daemon, "--session", "--nofork", "--address=" + address],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            for _ in range(50):
                if os.path.exists(os.path.join(run_dir, "bus")):
                    break
                time.sleep(0.1)
            env = {k: v for k, v in os.environ.items() if k != "ACL_ALLOW_DEVICES"}
            env.update(WAYLAND_DISPLAY=display, ACL_BIN=acl, ACL_PRESENT_GPU="1",
                       ACL_RUN_TIMEOUT="30", ACL_RFKILL_DEVICE=rfkill,
                       DBUS_SYSTEM_BUS_ADDRESS=address, DBUS_SESSION_BUS_ADDRESS=address,
                       XDG_CONFIG_HOME=os.path.join(run_dir, "config"),
                       XDG_DATA_DIRS=os.path.join(run_dir, "share") + ":" + (
                           os.environ.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share"),
                       XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(run_dir, "data"))
            if allowed:
                env["ACL_ALLOW_DEVICES"] = "nearby"
            logs = {}
            procs = []
            for what, cmd in (("mock", [sys.executable, os.path.join(fixtures, "bluez_mock.py"),
                                        "--off"]),
                              ("stub", [stub_exe, os.path.join(run_dir, "grant"), answers])):
                logs[what] = os.path.join(run_dir, what + ".log")
                with open(logs[what], "wb") as log:
                    procs.append(subprocess.Popen(cmd, env=env, stdout=log,
                                                  stderr=subprocess.STDOUT))
            mock, stub = procs
            for what, path in logs.items():
                for _ in range(50):
                    with open(path) as fh:
                        ready = ": ready" in fh.read()
                    if ready:
                        break
                    time.sleep(0.1)
                if not ready:
                    with open(path) as fh:
                        return skip(f"the {what} did not start", fh.read()[-2000:])
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env, capture_output=True,
                               text=True, timeout=120)
            out = p.stdout + p.stderr
            if p.returncode == SKIP:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            for proc in (stub, mock, bus):
                proc.terminate()
                proc.wait(timeout=5)
            stub = mock = bus = None
            failed = []
            # The broadcast of the first turning on may come before or after its result.
            app = [ln.split("BTON: ", 1)[1] for ln in out.splitlines() if "BTON: " in ln]
            if allowed and "state changed to 12" in app:
                app.remove("state changed to 12")
            if app != want:
                failed.append(f"the app saw {app}")
            with open(logs["mock"]) as fh:
                saw = [ln.strip()[len("MOCK: "):] for ln in fh if ln.startswith("MOCK: Set ")]
            if saw != daemon_saw:
                failed.append(f"the daemon saw {saw}")
            with open(logs["stub"]) as fh:
                saw = [ln.strip() for ln in fh
                       if ln.startswith(("STUB: dialog ", "STUB: set "))]
            if saw != desktop_saw:
                failed.append(f"the desktop saw {saw}")
            if failed:
                sys.stderr.write(f"FAIL ({name}):\n  " + "\n  ".join(failed)
                                 + f"\n--- app:\n{out[-5000:]}\n")
                return 1
        sys.stdout.write("OK: Bluetooth was turned on when the user allowed it, and only then\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (stub, mock, bus, weston):
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
