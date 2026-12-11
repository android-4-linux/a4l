# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/binder_link/Main.java. No GPL-3.0
# sources.
#
# Binder between two a4l processes, over a Unix socket in place of the kernel driver (#155).
# The harness runs the fixture twice, as a server that publishes a service and a client that
# calls it, and checks what the client logs (see the fixture). The server ends itself in the
# last check. The two are joined one of two ways:
#
#   (default)  a SOCK_SEQPACKET pair the harness makes, one end each (ACL_BINDER_LINK_FD),
#              and each its own uid (ACL_APP_UID);
#   --broker   an app broker (`a4l broker`) the two register with (ACL_BROKER): it gives
#              each package its uid and makes the link when the client looks the service up.
#              The two are separate packages here, as they must be to have separate uids.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_binder_link_test.py <a4l> <android.jar> [--broker]
import glob
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip, start_weston

SKIP = 77
CHECKS = ("lookup", "descriptor", "echo", "nested", "identity", "fd", "back", "object",
          "exception", "unknown", "oneway", "big", "death")
# Each side its own application uid, so a call's calling uid tells them apart.
APP_UID = {"server": "10001", "client": "10002"}
# Only where the two are separate packages: the client binds the server app's Services.
BROKER_CHECKS = ("bind", "unbound")
PKG = "com.acl.blink"
# The fixture's Services, for the bind check: (class, actions, attributes).
SERVICES = [
    (PKG + ".Main$Open", [], {"exported": True}),
    (PKG + ".Main$Closed", [], {"exported": False}),
    (PKG + ".Main$Guarded", [], {"exported": True, "permission": PKG + ".ASKED"}),
    (PKG + ".Main$Locked", [], {"exported": True, "permission": PKG + ".NOT_ASKED"}),
]


def main() -> int:
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--broker"):
        sys.stderr.write("usage: run_binder_link_test.py <a4l> <android.jar> [--broker]\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    use_broker = len(sys.argv) == 4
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

    work = tempfile.mkdtemp(prefix="a4l-blink-")
    weston = None
    procs = []
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "binder_link/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        apks = {}
        for role in ("server", "client"):
            pkg = PKG + "." + role if use_broker else PKG
            with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package=pkg, launcher=PKG + ".Main",
                                    permissions=[PKG + ".ASKED"], services=SERVICES))
            unaligned = os.path.join(work, role + "-u.apk")
            apks[role] = os.path.join(work, role + ".apk")
            run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
                cwd=app)
            run([zipalign, "-f", "4", unaligned, apks[role]])

        broker_sock = os.path.join(work, "run", "broker.sock")
        uids_file = os.path.join(work, "uids")
        if use_broker:
            os.mkdir(os.path.dirname(broker_sock), 0o700)
            broker_log = open(os.path.join(work, "broker.log"), "w+")
            procs.append(subprocess.Popen(
                [acl, "broker", "--socket=" + broker_sock, "--uids=" + uids_file],
                stdout=broker_log, stderr=subprocess.STDOUT))
            for _ in range(100):
                if os.path.exists(broker_sock) or procs[-1].poll() is not None:
                    break
                time.sleep(0.05)
            if not os.path.exists(broker_sock):
                broker_log.seek(0)
                sys.stderr.write("FAIL: the broker did not start\n" + broker_log.read())
                return 1

        # 2. Run it twice, joined by a socket pair or by the broker.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        ends = {}
        if not use_broker:
            ends = dict(zip(("server", "client"),
                            socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)))
        logs = {}
        apps = []
        for role in ("server", "client"):
            env = dict(os.environ)
            env.pop("ACL_BROKER", None)
            env.pop("ACL_APP_UID", None)
            env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", A4L_BINDER_ROLE=role,
                       XDG_CACHE_HOME=os.path.join(work, role, "cache"),
                       XDG_DATA_HOME=os.path.join(work, role, "data"))
            if use_broker:
                env.update(ACL_BROKER=broker_sock)
            else:
                env.update(ACL_APP_UID=APP_UID[role],
                           ACL_BINDER_LINK_FD=str(ends[role].fileno()))
            logs[role] = open(os.path.join(work, role + ".log"), "w+")
            apps.append(subprocess.Popen(
                [os.path.join(src_root, "tools/run-apk.sh"), apks[role], "--verify=off",
                 "--present"],
                env=env, stdout=logs[role], stderr=subprocess.STDOUT,
                pass_fds=(ends[role].fileno(),) if ends else ()))
        procs.extend(apps)
        # Each child has its end; the harness keeps none, so one side ending closes the link.
        for end in ends.values():
            end.close()
        server, client = apps
        try:
            client.wait(timeout=240)
        except subprocess.TimeoutExpired:
            pass
        out = {}
        for role, fh in logs.items():
            fh.flush()
            fh.seek(0)
            out[role] = fh.read()
        if client.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out["client"][-2000:])
        if "BLINK: done" not in out["client"]:
            sys.stderr.write("FAIL: the client did not finish\n--- client\n"
                             f"{out['client'][-4000:]}\n--- server\n{out['server'][-4000:]}\n")
            return 1
        failed = re.findall(r"BLINK: (\S+ FAIL.*)", out["client"] + out["server"])
        checks = CHECKS + (BROKER_CHECKS if use_broker else ())
        missing = [n for n in checks if f"BLINK: {n} ok" not in out["client"]
                   and not any(f.startswith(n + " ") for f in failed)]
        failed += [f"{n}: not logged" for n in missing]
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n--- server\n"
                             + out["server"][-3000:] + "\n")
            return 1
        if use_broker:
            # The broker gave each package a uid of its own, and wrote both down.
            with open(uids_file) as fh:
                given = dict(line.split() for line in fh if line.strip())
            want = {PKG + ".server", PKG + ".client"}
            if set(given) != want or len(set(given.values())) != 2:
                sys.stderr.write(f"FAIL: the broker's uid file has {given}\n")
                return 1
        rtt = re.search(r"BLINK: rtt median (\d+) us p99 (\d+) us", out["client"])
        sys.stdout.write(("OK (broker): " if use_broker else "OK: ")
                         + "a service found by name across processes; calls with bytes, a "
                         "callback on the calling thread, the caller's identity, a descriptor, "
                         "binders both ways, an "
                         "exception, oneway order, 300 KiB, death"
                         + ("; bindService to the other app's Services, refused where Android "
                            "refuses it, and disconnected when that app ends"
                            if use_broker else "")
                         + (f"; round trip median {rtt.group(1)} us, p99 {rtt.group(2)} us"
                            if rtt else "") + "\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for p in procs:
            if p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    p.kill()
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
