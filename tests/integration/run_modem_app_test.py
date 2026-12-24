# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_net_changes_test.py; run_modem_test.py;
# tests/fixtures/modem/Main.java; Android's public TelephonyManager documentation.
# No GPL-3.0 sources.
#
# An app sees the host's modem. The fixture starts with no modem and registers a
# TelephonyCallback and a subscription listener; run_modem_test.py's pretend ModemManager then
# plugs one in that wants its PIN, takes it to the home network, weakens its signal, connects,
# roams and unplugs it. After each step the app is told, and reads the same from
# TelephonyManager and SubscriptionManager. A callback that was taken back is told nothing,
# and the IMEI, the number, the IMSI and the ICCID are never given.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, dbus-daemon and python-dbusmock. It starts a headless Weston on its own socket
# unless ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_modem_app_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

from run_modem_test import ICCID, IMSI, Mock, locked, register, roam
from run_notify_test import first, skip, start_bus, start_weston, stop

PACKAGE = "com.acl.modem"


def read(sim, network="//", roaming="false", kind=0, data=0, level=0):
    # getSimState, then getSimApplicationState: a SIM that is ready is LOADED (10) there, and
    # one that is locked is the same in both.
    app = 10 if sim == 5 else sim
    return (f"read feature=true phone=1 sim={sim}/{app} card=true sim-operator=00101/Home "
            f"network={network} roaming={roaming} type={kind} data={data} "
            f"enabled={'true' if data == 2 else 'false'} level={level} "
            # Android's default carrier config, marked as an identified carrier's once the
            # SIM has been read.
            f"carrier={'true' if sim == 5 else 'false'}/307200 number=empty "
            "sub=1/001/01/Home")


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_modem_app_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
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
    work = tempfile.mkdtemp(prefix="a4l-modem-app-")
    weston = daemon = app = mock = None
    log_path = os.path.join(work, "app.log")
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        appdir = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (appdir, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "modem/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "modem.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        # The private bus is the system bus, where ModemManager is, and nothing else.
        bus_env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                       DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        bus_env.pop("ACL_MODEM_BACKEND", None)
        mock = Mock(dbus, dbus.bus.BusConnection(address), bus_env)

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        # The phone's state is the app's to read (READ_PHONE_STATE): there is no permission store.
        env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="120", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_AUDIO="null", ACL_ALLOW_DEVICES="phone-state",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        with open(log_path, "wb") as log:
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--present"], env=env, stdout=log,
                                   stderr=subprocess.STDOUT, start_new_session=True)

        def told():
            with open(log_path, errors="replace") as fh:
                return re.findall(r"PHONE: (.*)", fh.read())

        def expect(step, seen, want, limit):
            """Every wanted line comes, and the last reading is the wanted one."""
            end = time.monotonic() + limit
            while time.monotonic() < end and app.poll() is None:
                got = told()[seen:]
                readings = [ln for ln in got if ln.startswith("read ")]
                last = [ln for ln in want if ln.startswith("read ")]
                if set(want) <= set(got) and readings[-1:] == last[-1:]:
                    sys.stdout.write(f"ok: {step}\n")
                    return True
                time.sleep(0.1)
            sys.stderr.write(f"FAIL: {step}\n  told:\n    " + "\n    ".join(told()[seen:])
                             + "\n  wanted:\n    " + "\n    ".join(want) + "\n")
            with open(log_path, errors="replace") as fh:
                sys.stderr.write("".join([ln for ln in fh if "PresentDriver" not in ln][-25:]))
            return False

        # With no modem the app is told nothing, and reads Android's own defaults.
        none = ("read feature=false phone=0 sim=0/0 card=false sim-operator=/ network=// "
                "roaming=false type=0 data=0 enabled=false level=none carrier=null "
                "number=IllegalStateException sub=none")
        if not expect("at the start, with no modem", 0, [none, "ready"], 90):
            return 1
        time.sleep(0.5)
        if told() != [none, "ready"]:
            sys.stderr.write("FAIL: told of a modem there is not:\n  " + "\n  ".join(told())
                             + "\n")
            return 1
        steps = [
            ("a SIM that wants its PIN", lambda: locked(mock), [
                "told service=1 roaming=false operator=null/null", "told signal level=0",
                "told data=0 type=0", "told call=0", "told subscriptions",
                "identity nothing nothing nothing nothing", read(2)]),
            ("on the home network", lambda: register(mock), [
                "told service=0 roaming=false operator=00101/Home", "told signal level=3",
                "told data=0 type=13", read(5, "00101/Home/", kind=13, level=3)]),
            ("a weaker signal", lambda: mock.signal(20), [
                "told signal level=1", read(5, "00101/Home/", kind=13, level=1)]),
            ("a data connection", lambda: mock.modem(State=dbus.Int32(11)), [
                "told data=2 type=13", read(5, "00101/Home/", kind=13, data=2, level=1)]),
            ("roaming, on 3G", lambda: roam(mock), [
                "told service=0 roaming=true operator=20201/Away", "told data=2 type=3",
                "told signal level=1", read(5, "20201/Away/gr", "true", 3, 2, 1)]),
            ("unplugged", mock.unplug, [
                "told service=1 roaming=false operator=null/null", "told signal level=0",
                "told data=0 type=0", "told subscriptions",
                # Known now to be absent. The subscription service the app has is still there.
                none.replace("sim=0/0", "sim=1/0").replace("IllegalStateException", "empty")]),
        ]
        for step, act, want in steps:
            seen = len(told())
            act()
            if not expect(step, seen, want, 15):
                return 1
        with open(log_path, errors="replace") as fh:
            log = fh.read()
        if IMSI in log or ICCID in log:
            sys.stderr.write("FAIL: the SIM's identity was logged\n")
            return 1
        if any("taken back" in ln for ln in told()):
            sys.stderr.write("FAIL: a callback that was taken back was called\n")
            return 1
        sys.stdout.write("OK: an app follows the host's modem\n")
        return 0
    finally:
        for proc in (app, mock.proc if mock else None, weston, daemon):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
