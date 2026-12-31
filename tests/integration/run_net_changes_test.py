# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_mpris_test.py;
# tests/fixtures/net_changes/Main.java; Android's public ConnectivityManager documentation.
# No GPL-3.0 sources.
#
# An app hears of the host's network changing while it runs. The fixture starts with no
# network and watches it in each way there is; a stand-in systemd-networkd
# (networkd_stub_main.cpp) then brings up Wi-Fi, moves to Ethernet, and goes offline. The
# checks, after each step:
#   - a callback for the default network is told what changed, once, on the handler's thread
#     it was registered with, or on one of a4l's, never on the thread of the daemon's signal
#   - a request for Wi-Fi is met when Wi-Fi comes and lost when it goes; one whose time ran
#     out first stays unmet
#   - a callback that was unregistered, from outside or from within its own call, is told
#     nothing more
#   - CONNECTIVITY_ACTION reaches a receiver with its NetworkInfo
#   - WifiManager.getDhcpInfo has the address WifiInfo has on Wi-Fi, with its netmask, and
#     nothing on Ethernet or offline
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor and dbus-daemon. It starts a headless Weston on its own socket unless
# ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_net_changes_test.py <a4l> <android.jar> <acl-networkd-stub>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

from run_notify_test import first, skip, start_bus, start_weston, stop

PACKAGE = "com.acl.netchanges"
OWN = "@ConnectivityThread"
APP = "@app-net"


def up(name, kind, thread):
    return [f"{name} available {thread}", f"{name} capabilities {kind} {thread}",
            f"{name} link {thread}", f"{name} blocked=false {thread}"]


# What the fixture is to log after each step. The order is kept for each thread, not between
# threads.
START = ["plain lost @main", "own lost @main", "gone lost @main", "ready @main",
         f"hasty unavailable {APP}"]
STEPS = [
    ("wlan0", up("plain", "wifi", OWN) + up("request", "wifi", OWN) + up("own", "wifi", APP)
     + up("patient", "wifi", APP) + [f"once available {APP}"]
     + ["broadcast connected=true type=1 none=false dhcp=WIFI @main"]),
    ("eth0", up("plain", "ethernet", OWN) + [f"request lost {OWN}"] + up("own", "ethernet", APP)
     + [f"patient lost {APP}"] + ["broadcast connected=true type=9 none=false dhcp=none @main"]),
    ("off", [f"plain lost {OWN}", f"own lost {APP}",
             "broadcast connected=false type=9 none=true dhcp=none @main"]),
]


def by_thread(lines):
    out = {}
    for ln in lines:
        out.setdefault(ln.rsplit("@", 1)[1], []).append(ln)
    return out


def main():
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_net_changes_test.py <a4l> <android.jar> <acl-networkd-stub>\n")
        return 2
    acl, android_jar, stub_exe = sys.argv[1], sys.argv[2], sys.argv[3]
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
    work = tempfile.mkdtemp(prefix="a4l-netchanges-")
    weston = bus = app = stub = None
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
             os.path.join(fixtures, "net_changes/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "net.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        bus, address = start_bus(work)
        if bus is None:
            return skip(address)
        # The private bus is the system bus, where the network daemon is, and nothing else.
        bus_env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                       DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        stub = subprocess.Popen([stub_exe, "--answer"], env=bus_env, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, text=True, start_new_session=True)
        if stub.stdout.readline().strip() != "STUB: ready":
            sys.stderr.write("FAIL: the stand-in networkd did not start\n")
            return 1

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="120", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_AUDIO="null", ACL_NET_BACKEND="networkd",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("ACL_NET_WIRED_AS_WIFI", None)
        with open(log_path, "wb") as log:
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--present"], env=env, stdout=log,
                                   stderr=subprocess.STDOUT, start_new_session=True)

        def told():
            with open(log_path, errors="replace") as fh:
                # "none" on Wi-Fi too where this machine has no IPv4 address of its own.
                return [re.sub(r"(type=1 .*) dhcp=(ok|none) ", r"\1 dhcp=WIFI ", ln)
                        for ln in re.findall(r"NET: (.*)", fh.read())]

        def expect(step, seen, want, limit):
            """Wait for as many lines as wanted, then a little for any too many."""
            end = time.monotonic() + limit
            while len(told()) < seen + len(want) and time.monotonic() < end:
                if app.poll() is not None:
                    break
                time.sleep(0.1)
            time.sleep(0.5)
            got = told()[seen:]
            if by_thread(got) == by_thread(want):
                return True
            sys.stderr.write(f"FAIL: {step}\n  told:\n    " + "\n    ".join(got)
                             + "\n  wanted:\n    " + "\n    ".join(want) + "\n")
            with open(log_path, errors="replace") as fh:
                sys.stderr.write("".join(fh.readlines()[-25:]))
            return False

        if not expect("at the start, with no network", 0, START, 90):
            return 1
        for state, want in STEPS:
            seen = len(told())
            stub.stdin.write(state + "\n")
            stub.stdin.flush()
            if not expect(f"the network became: {state}", seen, want, 15):
                return 1
        sys.stdout.write("OK: callbacks, requests and the broadcast follow the host's network\n")
        return 0
    finally:
        for proc in (app, stub, weston, bus):
            stop(proc)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
