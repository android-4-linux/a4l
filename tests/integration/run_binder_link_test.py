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
#              A third package runs first, in the background, and ends: the client binds
#              one of its Services, and the broker starts it again for that (#155). The
#              server's APK is signed (scheme v2, a key made for the run), and the client
#              reads the server's and the third app's PackageInfo through the broker, and
#              loads a class and a native library of the server's (createPackageContext).
#              It sends PendingIntents the server made, for an Activity only the server may
#              start. It starts Activities of both: the third app, in the background, opens a
#              window for one, closes it when the Activity finishes, and runs on.
#              The native part needs a built bionic, and is left out with a note without one.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor; with --broker, openssl too. Exits 77 (skip) where any is missing.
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
from run_notify_test import start_bus

SKIP = 77
CHECKS = ("lookup", "descriptor", "echo", "nested", "identity", "fd", "back", "object",
          "exception", "unknown", "oneway", "onewayback", "big", "death")
# Each side its own application uid, so a call's calling uid tells them apart.
APP_UID = {"server": "10001", "client": "10002"}
# Only where the two are separate packages: the client binds the server app's Services, and
# those of a third app, which the broker starts.
BROKER_CHECKS = ("bind", "start", "broadcast", "unbound", "started", "package",
                 "context", "pending", "activity")
# How long the third app runs with no link before it ends (ACL_BACKGROUND_IDLE_MS).
IDLE_MS = "2000"
PKG = "com.acl.blink"
# The fixture's Services, for the bind check: (class, actions, attributes).
SERVICES = [
    (PKG + ".Main$Open", [], {"exported": True}),
    (PKG + ".Main$Closed", [], {"exported": False}),
    (PKG + ".Main$Guarded", [], {"exported": True, "permission": PKG + ".ASKED"}),
    (PKG + ".Main$Locked", [], {"exported": True, "permission": PKG + ".NOT_ASKED"}),
    (PKG + ".Main$Apart", [], {"exported": True, "process": ":apart"}),
    (PKG + ".Main$ApartClosed", [], {"exported": False, "process": ":apart"}),
]
# The activity check's Activities: (class, theme, attributes).
ACTIVITIES = [
    (PKG + ".Main$Shown", None, {"exported": True}),
    (PKG + ".Main$Hidden", None, {"exported": False}),
    (PKG + ".Main$Barred", None, {"exported": True, "permission": PKG + ".NOT_ASKED"}),
]
# The broadcast check's receivers: (class, actions, attributes).
RECEIVERS = [
    (PKG + ".Main$First", [PKG + ".ORDER"], {"exported": True, "priority": 10}),
    (PKG + ".Main$Second", [PKG + ".ORDER"], {"exported": True, "priority": 0}),
    (PKG + ".Main$Guard", [PKG + ".ORDER"],
     {"exported": True, "permission": PKG + ".ASKED", "priority": 3}),
    (PKG + ".Main$Lock", [PKG + ".ORDER"],
     {"exported": True, "permission": PKG + ".NOT_ASKED", "priority": 5}),
    (PKG + ".Main$Shut", [PKG + ".ORDER"], {"exported": False, "priority": 20}),
    (PKG + ".Main$Ping", [PKG + ".PING"], {"exported": True}),
    (PKG + ".Main$Pong", [PKG + ".PONG"], {"exported": True}),
]


def build_native(home, fixtures, app) -> bool:
    """Builds blink_native.c into app/lib; False, with a note, where that cannot be done."""
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    inter = os.path.join(root, "out/soong/.intermediates/bionic/libc")
    clang = os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang")
    libc = os.path.join(inter, "libc/android_x86_64_shared/libc.so")
    begin = os.path.join(inter, "crtbegin_so/android_x86_64/crtbegin_so.o")
    end = os.path.join(
        inter, "crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/crtend_so.o")
    for f in (clang, libc, begin, end):
        if not os.path.exists(f):
            print(f"note: no {os.path.basename(f)}; the native library is not checked")
            return False
    lib = os.path.join(app, "lib/x86_64")
    os.makedirs(lib)
    subprocess.run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
                    "-O1", "-Wl,-soname,libblink.so", "-I",
                    os.path.join(root, "libnativehelper/include_jni"), "-o",
                    os.path.join(lib, "libblink.so"), begin,
                    os.path.join(fixtures, "binder_link/blink_native.c"), end, libc,
                    "-fuse-ld=lld"], check=True)
    return True


def main() -> int:
    if len(sys.argv) not in (3, 4, 5) or (len(sys.argv) > 3 and sys.argv[3] != "--broker"):
        sys.stderr.write("usage: run_binder_link_test.py <a4l> <android.jar> [--broker]\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    use_broker = len(sys.argv) > 3
    stub_exe = sys.argv[4] if len(sys.argv) == 5 else None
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
    import make_signed_apks as signer  # noqa: E402
    if use_broker and not shutil.which("openssl"):
        return skip("openssl not found")

    work = tempfile.mkdtemp(prefix="a4l-blink-")
    weston = None
    procs = []
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app, os.path.join(app, "assets")):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "binder_link/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        # A class of the server's alone, in a second dex (blink_native.c).
        only = os.path.join(work, "only")
        os.makedirs(only)
        with open(os.path.join(only, "Only.java"), "w", encoding="utf-8") as fh:
            fh.write("package com.acl.blink;\npublic class Only { }\n")
        run([javac, "--release", "8", "-nowarn", "-d", only, os.path.join(only, "Only.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", only,
             os.path.join(only, "com/acl/blink/Only.class")])
        shutil.move(os.path.join(only, "classes.dex"), os.path.join(app, "classes2.dex"))
        native = use_broker and build_native(home, fixtures, app)
        apks = {}
        for role in ("server", "client") + (("idle",) if use_broker else ()):
            pkg = PKG + "." + role if use_broker else PKG
            with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package=pkg, launcher=PKG + ".Main",
                                    permissions=[PKG + ".ASKED"], services=SERVICES,
                                    receivers=RECEIVERS, activities=ACTIVITIES,
                                    # The server's own, which the client reads of it, and one
                                    # of its launcher Activity, which is no part of that.
                                    application_meta=[("com.acl.binder.ROLE", role),
                                                      ("com.acl.binder.NUMBER", "12451000")],
                                    launcher_meta=[("com.acl.binder.LAUNCHER", role)]))
            with open(os.path.join(app, "assets", "role.txt"), "w", encoding="utf-8") as fh:
                fh.write(role)
            unaligned = os.path.join(work, role + "-u.apk")
            apks[role] = os.path.join(work, role + ".apk")
            run(["zip", "-X", "-0", "-q", "-r", unaligned, "AndroidManifest.xml", "classes.dex",
                 "assets"] + (["lib"] if native and role != "idle" else [])
                + (["classes2.dex"] if role == "server" else []), cwd=app)
            run([zipalign, "-f", "4", unaligned, apks[role]])
        server_cert = ""
        if use_broker:
            # The server's APK signed with scheme v2, ECDSA with SHA-256, a key of this run's.
            key = signer.Key(work, "ec", ["-algorithm", "EC", "-pkeyopt",
                                          "ec_paramgen_curve:P-256"])
            with open(apks["server"], "rb") as fh:
                z = fh.read()
            with open(apks["server"], "wb") as fh:
                fh.write(signer.with_block(
                    z, [(signer.V2, signer.block_value(signer.signer(z, key, [0x0201])))]))
            server_cert = key.cert_sha256

        store = {}
        if stub_exe:
            # A desktop permission store with the camera for the server only.
            bus, address = start_bus(work)
            if bus is None:
                return skip(address)
            store = {"DBUS_SESSION_BUS_ADDRESS": address, "A4L_BINDER_STORE": "1"}
            stub = subprocess.Popen([stub_exe, os.path.join(work, "none"), "2"],
                                    env=dict(os.environ, **store), stdout=subprocess.DEVNULL)
            procs.extend([stub, bus])  # ended in this order
            name = "org.freedesktop.impl.portal.PermissionStore"
            for _ in range(50):
                if subprocess.run(["busctl", "--address=" + address, "call", name,
                                   "/org/freedesktop/impl/portal/PermissionStore", name,
                                   "SetPermission", "sbssas", "devices", "true", "camera",
                                   PKG + ".server", "1", "yes"], capture_output=True).returncode == 0:
                    break
                time.sleep(0.1)
            else:
                sys.stderr.write("FAIL: the stand-in store did not start\n")
                return 1
        broker_sock = os.path.join(work, "run", "broker.sock")
        uids_file = os.path.join(work, "uids")
        if use_broker:
            os.mkdir(os.path.dirname(broker_sock), 0o700)
            broker_log = open(os.path.join(work, "broker.log"), "w+")
            # The apps it starts have its XDG homes where their record names none.
            benv = dict(os.environ)
            benv.update(XDG_DATA_HOME=os.path.join(work, "broker", "data"),
                        XDG_CACHE_HOME=os.path.join(work, "broker", "cache"))
            procs.append(subprocess.Popen(
                [acl, "broker", "--socket=" + broker_sock, "--uids=" + uids_file],
                stdout=broker_log, stderr=subprocess.STDOUT, env=benv))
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
        def app_env(role):
            env = dict(os.environ)
            env.pop("ACL_BROKER", None)
            env.pop("ACL_APP_UID", None)
            if store:
                env.pop("ACL_ALLOW_DEVICES", None)
                env.update(store)
            env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", A4L_BINDER_ROLE=role,
                       A4L_BINDER_SERVER_CERT=server_cert,
                       **({"A4L_BINDER_NATIVE": "1"} if native else {}),
                       XDG_CACHE_HOME=os.path.join(work, role, "cache"),
                       XDG_DATA_HOME=os.path.join(work, role, "data"))
            return env

        if use_broker:
            # The third app, once, in the background: it registers, so the broker keeps how
            # to start it, and ends when it has had no link for IDLE_MS.
            env = app_env("idle")
            env.update(ACL_BROKER=broker_sock, ACL_BACKGROUND_IDLE_MS=IDLE_MS,
                       ACL_PROCESSES="split")
            with open(os.path.join(work, "idle.log"), "w+") as fh:
                idle = subprocess.Popen(
                    [os.path.join(src_root, "tools/run-apk.sh"), apks["idle"], "--verify=off",
                     "--background"], env=env, stdout=fh, stderr=subprocess.STDOUT)
                procs.append(idle)
                try:
                    idle.wait(timeout=120)
                except subprocess.TimeoutExpired:
                    pass
                fh.seek(0)
                idle_out = fh.read()
            if idle.returncode == SKIP:
                return skip("run-apk.sh (vendored framework not built)", idle_out[-2000:])
            if idle.returncode != 0 or f"no Binder link for {IDLE_MS} ms" not in idle_out:
                sys.stderr.write(f"FAIL: the app in the background did not end by itself "
                                 f"(exit {idle.returncode})\n{idle_out[-4000:]}\n")
                return 1

        ends = {}
        if not use_broker:
            ends = dict(zip(("server", "client"),
                            socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)))
        logs = {}
        apps = []
        for role in ("server", "client"):
            env = app_env(role)
            if use_broker:
                env.update(ACL_BROKER=broker_sock)
                if role == "server":
                    # Its ":apart", which the broker starts as it starts the third app.
                    env.update(ACL_PROCESSES="split", ACL_BACKGROUND_IDLE_MS=IDLE_MS)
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
        checks = CHECKS + (BROKER_CHECKS if use_broker else ()) \
            + (("caller",) if store else ())
        missing = [n for n in checks if f"BLINK: {n} ok" not in out["client"]
                   and not any(f.startswith(n + " ") for f in failed)]
        failed += [f"{n}: not logged" for n in missing]
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n--- server\n"
                             + out["server"][-3000:] + "\n")
            if use_broker:
                broker_log.flush()
                broker_log.seek(0)
                # Its own lines: the apps it starts write to the same output.
                sys.stderr.write("--- broker\n" + "".join(
                    line for line in broker_log if "acl.broker" in line)[-3000:] + "\n")
            return 1
        if use_broker:
            # The broker gave each package a uid of its own, and wrote them down.
            with open(uids_file) as fh:
                given = dict(line.split() for line in fh if line.strip())
            want = {PKG + ".server", PKG + ".client", PKG + ".idle"}
            if set(given) != want or len(set(given.values())) != 3:
                sys.stderr.write(f"FAIL: the broker's uid file has {given}\n")
                return 1
            # The app it started ends by itself once the client is gone: the broker sees
            # it go a second time.
            gone = f"{PKG}.idle gone"
            for _ in range(150):
                broker_log.flush()
                broker_log.seek(0)
                blog = broker_log.read()
                if blog.count(gone) >= 2:
                    break
                time.sleep(0.1)
            if blog.count(gone) < 2 or "started it, pid" not in blog:
                sys.stderr.write("FAIL: the app the broker started did not end by itself\n"
                                 + blog[-3000:] + "\n")
                return 1
        rtt = re.search(r"BLINK: rtt median (\d+) us p99 (\d+) us", out["client"])
        sys.stdout.write(("OK (broker): " if use_broker else "OK: ")
                         + "a service found by name across processes; calls with bytes, a "
                         "callback on the calling thread, the caller's identity, a descriptor, "
                         "binders both ways, an "
                         "exception, oneway order, 300 KiB, death"
                         + ("; bindService to the other app's Services, refused where Android "
                            "refuses it, and disconnected when that app ends; to an app not "
                            "running, which the broker starts and which ends when unused; the "
                            "other apps' PackageInfo, with the server's uid and certificate"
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
