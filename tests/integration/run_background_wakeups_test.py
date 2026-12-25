# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/bluetooth_idle/Main.java and
# tests/fixtures/bluez_mock.py. No GPL-3.0 sources.
#
# An app in the background is left asleep. The stand-in for the Bluetooth daemon
# (bluez_mock.py --busy) sends what BlueZ does while another program scans: a change of
# signal strength for a device in range, a hundred times a second, and a device that comes
# and goes. The app has nothing to do with Bluetooth. Each of its threads is watched for a
# few seconds, by thread id, as several have the same name: none may be woken with those
# signals, and the thread that ends an idle app may not wake to look at the time.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, dbus-daemon, and Python's
# dbus and gi modules. Exits 77 (skip) where any is missing.
#
# Usage: run_background_wakeups_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip

SKIP = 77
SECONDS = 5
SIGNALS = 100  # a second; under half of them, and the machine is too busy to judge by
IDLE_THREAD = "a4l-background"


def threads(pid):
    """Each thread's name and how often it has gone to sleep, by thread id."""
    out = {}
    for task in glob.glob(f"/proc/{pid}/task/*"):
        try:
            with open(task + "/comm") as fh:
                name = fh.read().strip()
            with open(task + "/status") as fh:
                n = re.search(r"^voluntary_ctxt_switches:\s+(\d+)", fh.read(), re.M)
            out[os.path.basename(task)] = (name, int(n.group(1)))
        except OSError:
            pass  # it ended
    return out


def members(session):
    """The processes of a session: the launcher puts the app in a group of its own."""
    out = []
    for stat in glob.glob("/proc/[0-9]*/stat"):
        try:
            with open(stat) as fh:
                if int(fh.read().rsplit(")", 1)[1].split()[3]) == session:
                    out.append(int(stat.split("/")[2]))
        except OSError:
            pass  # it ended
    return out


def app_pid(session):
    """The process of the session that has the idle thread, or None."""
    for pid in members(session):
        if any(name == IDLE_THREAD for name, _ in threads(pid).values()):
            return pid
    return None


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_background_wakeups_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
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

    work = tempfile.mkdtemp(prefix="a4l-wake-")
    bus = mock = app = None
    try:
        cls, dexdir, pkg = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, pkg):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "bluetooth_idle/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), pkg)
        with open(os.path.join(pkg, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.btidle",
                                launcher="com.acl.btidle.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "btidle.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=pkg)
        run([zipalign, "-f", "4", unaligned, apk])

        address = "unix:path=" + os.path.join(work, "bus")
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--address=" + address],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(50):
            if os.path.exists(os.path.join(work, "bus")):
                break
            time.sleep(0.1)
        mock_log = os.path.join(work, "mock.log")
        with open(mock_log, "wb") as log:
            mock = subprocess.Popen(
                [sys.executable, os.path.join(fixtures, "bluez_mock.py"), "--busy"],
                env=dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address),
                stdout=log, stderr=subprocess.STDOUT)

        def asked():
            with open(mock_log, errors="replace") as fh:
                return fh.read()
        for _ in range(50):
            if "MOCK: ready" in asked() or mock.poll() is not None:
                break
            time.sleep(0.1)
        if "MOCK: ready" not in asked():
            return skip("the stand-in Bluetooth daemon did not start", asked()[-2000:])

        env = dict(os.environ)
        env.update(ACL_BIN=acl, ACL_RUN_TIMEOUT="90", ACL_BACKGROUND_IDLE_MS="60000",
                   WAYLAND_DISPLAY="a4l-wakeups-test-none", DBUS_SYSTEM_BUS_ADDRESS=address,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        for name in ("ACL_PROCESS", "ACL_BROKER", "ACL_BROKER_FD", "ACL_APP_UID"):
            env.pop(name, None)
        app_log = os.path.join(work, "app.log")
        with open(app_log, "wb") as log:
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--background"], env=env, stdout=log,
                                   stderr=subprocess.STDOUT, start_new_session=True)

        def said():
            with open(app_log, errors="replace") as fh:
                return fh.read()
        pid = None
        deadline = time.monotonic() + 90
        while pid is None and app.poll() is None and time.monotonic() < deadline:
            time.sleep(0.2)
            pid = app_pid(app.pid)
        if pid is None:
            if app.poll() == SKIP:
                return skip("run-apk.sh (vendored framework not built)", said()[-2000:])
            sys.stderr.write(f"FAIL: the app did not start\n{said()[-5000:]}\n")
            return 1
        if "bluetooth backend: bluez" not in said():
            sys.stderr.write(f"FAIL: the app did not find the daemon\n{said()[-5000:]}\n")
            return 1
        time.sleep(4)  # its start is over

        sent = asked().count("MOCK: heard 10")
        before = threads(pid)
        time.sleep(SECONDS)
        after = threads(pid)
        sent = 10 * (asked().count("MOCK: heard 10") - sent)
        if sent < SIGNALS * SECONDS / 2:
            return skip(f"the machine is too busy: {sent} signals sent in {SECONDS} s")
        woke = {tid: (name, n - before[tid][1]) for tid, (name, n) in after.items()
                if tid in before and n > before[tid][1]}
        listed = ", ".join(f"{name} {n}" for name, n in
                           sorted(woke.values(), key=lambda w: -w[1])) or "none"
        failed = []
        if not after:
            failed.append("the app ended")
        failed += [f"thread {name} woke {n} times" for name, n in woke.values()
                   if n > sent / 10]
        failed += [f"the idle thread woke {n} times" for name, n in woke.values()
                   if name == IDLE_THREAD and n > 1]
        if failed:
            sys.stderr.write(f"FAIL: in {SECONDS} s, with {sent} signals sent:\n  "
                             + "\n  ".join(failed) + f"\nwoken: {listed}\n{said()[-3000:]}\n")
            return 1
        sys.stdout.write(f"OK: {sent} Bluetooth signals in {SECONDS} s; threads woken: "
                         f"{listed}\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if app is not None:
            for pid in members(app.pid):
                try:
                    os.kill(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            app.wait()
        for proc in (mock, bus):
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
