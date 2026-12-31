# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/process_name/Main.java. No GPL-3.0
# sources.
#
# `a4l run --process=:two` runs the app as its process "<package>:two": the Application reads
# that name from Application.getProcessName(), Process.myProcessName() and its
# ApplicationInfo, and only the provider the manifest puts in ":two" is made. A run without
# --process is the main process and still makes every provider, as before. Zoom starts a
# meeting only in its ":conf" process.
#
# With the app broker, the main process registers; a lookup of "a4l.app:<package>:two" (what
# bindService to a service in that process will ask) has the broker start the ":two" process
# with --process, and that process finds both in ActivityManager.getRunningAppProcesses(),
# which Zoom reads to find its ":conf" process. This script speaks the broker's wire as a
# third app for the lookup, and for FindPackage: the main process's package is found, with
# its APK, and one that never registered is not.
#
# The main process binds a Service and starts another that the manifest puts in ":two". Run
# as before, the main process hosts both. With ACL_PROCESSES=split and the broker, the calls
# go to the ":two" process, which the broker starts, and the Services run there; so does
# an Activity of ":two" the main process starts. With no compositor, ":two" cannot open a
# window for it, and ends.
#
# Without --process and with the processes apart, a run takes its name from the manifest: the
# Activity's android:process, or the application's for a run with no Activity. Android Auto
# has every component in ":projection" and ends a run under another name. Its launch record
# starts the other processes, the main one too. Not apart, such a run stays the main process.
#
# /proc/self/cmdline is the process name alone, as on Android.
#
# The runs are in the background (--background), so no compositor is needed.
#
# Needs: a host ART build (ACL_ART_HOME) and the AOSP toolchain. Exits 77 (skip) where either
# is missing.
#
# Usage: run_process_name_test.py <a4l> <android.jar>

import glob
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first
from run_video_plane_test import skip

PACKAGE = "com.acl.proc"
IDLE_MS = "4000"
# What the broker gives every app it starts from its own environment.
QUIET = "com.acl.quiet"
# The broker's wire (src/broker/broker.h).
BROKER_VERSION = 11
REGISTER, REGISTERED, LOOKUP, LOOKED_UP = 1, 2, 4, 5
FIND_PACKAGE, PACKAGE_FOUND = 9, 10
LINK_NEW, STARTING, NOT_FOUND = 0, 4, 2


def wire(*fields):
    """A broker datagram: the frame word, then u32s and strings (bytes)."""
    out = struct.pack("<I", 1)
    for f in fields:
        if isinstance(f, bytes):
            out += struct.pack("<I", len(f)) + f
        elif isinstance(f, tuple):  # ("q", value): a u64
            out += struct.pack("<Q", f[1])
        else:
            out += struct.pack("<I", f)
    return out


def receive(sock, timeout):
    """(type, body after the type, descriptors) of the next datagram, or None."""
    sock.settimeout(timeout)
    try:
        msg, anc, _, _ = sock.recvmsg(4096, socket.CMSG_SPACE(4 * 4))
    except (socket.timeout, OSError):
        return None
    fds = []
    for level, kind, data in anc:
        if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
            fds += list(struct.unpack(f"<{len(data) // 4}i", data[:len(data) // 4 * 4]))
    if len(msg) < 8:
        return None
    return struct.unpack("<I", msg[4:8])[0], msg[8:], fds


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_process_name_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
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
    work = tempfile.mkdtemp(prefix="a4l-process-name-")
    procs, files, sockets = [], [], []
    children = []  # runs the broker started, each in a session of its own
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "process_name/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])

        def make_apk(name, **manifest):
            with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                                    application=f"{PACKAGE}.Main$App", **manifest))
            unaligned = os.path.join(work, "u-" + name)
            out = os.path.join(work, name)
            run(["zip", "-X", "-0", "-j", "-q", unaligned,
                 os.path.join(appdir, "AndroidManifest.xml"),
                 os.path.join(appdir, "classes.dex")])
            run([zipalign, "-f", "4", unaligned, out])
            return out

        apk = make_apk(
                "proc.apk",
                providers=[(f"{PACKAGE}.Main$MainProvider", f"{PACKAGE}.main"),
                           (f"{PACKAGE}.Main$TwoProvider", f"{PACKAGE}.two",
                            {"process": ":two"})],
                services=[(f"{PACKAGE}.Main$TwoService", [], {"process": ":two"}),
                          (f"{PACKAGE}.Main$StartedService", [], {"process": ":two"})],
                activities=[(f"{PACKAGE}.Main$TwoActivity", None, {"process": ":two"})])
        # Every component in ":all".
        all_apk = make_apk("all.apk", application_process=":all",
                           providers=[(f"{PACKAGE}.Main$MainProvider", f"{PACKAGE}.main")])

        # No compositor: the runs are in the background, and ":two", asked to start an
        # Activity, must not open a window on the desktop the tests run from.
        no_display = {"WAYLAND_DISPLAY": "a4l-process-test-none"}

        def app_env(**more):
            env = dict(os.environ, ACL_RUN_TIMEOUT="60", ACL_BIN=acl, **no_display,
                       ACL_BACKGROUND_IDLE_MS=IDLE_MS,
                       XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, "data"))
            for name in ("ACL_PROCESS", "ACL_BROKER", "ACL_BROKER_FD", "ACL_APP_UID",
                         "ACL_AUDIO"):
                env.pop(name, None)
            env.update(more)
            return env

        def run_app(extra, which=None, **more):
            proc = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), which or apk,
                                   "--verify=off", "--background"] + extra,
                                  env=app_env(**more),
                                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                  errors="replace", timeout=120)
            return proc.returncode, proc.stdout

        def own(out):
            return [line.split("PROC: ", 1)[1].strip() for line in out.splitlines()
                    if "PROC: " in line]

        def fail(why, out):
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n" + "\n".join(own(out))
                             + f"\n{out[-6000:]}\n")
            return 1

        rc, out = run_app([])
        if rc == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        lines = own(out)
        main_name = f"app process={PACKAGE} argv0={PACKAGE} info={PACKAGE} cmdline={PACKAGE}"
        if main_name not in lines:
            return fail(f"the main run did not report \"{main_name}\"", out)
        # The shared directories are there before the app's Application is.
        if "shared directory, early: true" not in lines:
            return fail("no shared directory while the Application's class was set up", out)
        # Process.getGidForName and getUidForName have Android's numbers, not the host's.
        if "ids inet=3003 app=10007 none=-1" not in lines:
            return fail("the names of Android's users and groups have other numbers", out)
        for want in ("provider main", "provider two"):
            if want not in lines:
                return fail(f"the main run made no \"{want.split()[1]}\" provider", out)
        for want in (f"bound: two said {PACKAGE}", f"started in {PACKAGE}",
                     f"started stopped in {PACKAGE}", f"activity two created in {PACKAGE}",
                     f"provider call: two answered from {PACKAGE}"):
            if want not in lines:
                return fail(f"the main run did not log \"{want}\" (its Services in-process)",
                            out)
        if rc != 0:
            return fail(f"the main run ended with {rc}", out)

        rc, out = run_app(["--process=:two"])
        lines = own(out)
        two = f"{PACKAGE}:two"
        two_name = f"app process={two} argv0={two} info={two} cmdline={two}"
        if two_name not in lines:
            return fail(f"the :two run did not report \"{two_name}\"", out)
        if "provider two" not in lines:
            return fail("the :two run did not make its own provider", out)
        if "provider main" in lines:
            return fail("the :two run made the main process's provider", out)
        if rc != 0:
            return fail(f"the :two run ended with {rc}", out)

        rc, out = run_app(["--process=bad name"])
        if rc == 0:
            return fail("--process with a space was taken", out)

        # 3. With the broker.
        sock_path = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(sock_path), 0o700)
        blog = open(os.path.join(work, "broker.log"), "w+", errors="replace")
        mlog = open(os.path.join(work, "main.log"), "w+", errors="replace")
        files.extend((blog, mlog))
        benv = dict(os.environ, **no_display, XDG_DATA_HOME=os.path.join(work, "broker", "data"),
                    XDG_CACHE_HOME=os.path.join(work, "broker", "cache"),
                    ACL_NOTIFY_QUIET_ENTRY=QUIET, ACL_AUDIO="null")
        procs.append(subprocess.Popen(
            [acl, "broker", "--socket=" + sock_path, "--uids=" + os.path.join(work, "uids")],
            stdout=blog, stderr=subprocess.STDOUT, env=benv, start_new_session=True))

        def read(fh):
            fh.flush()
            fh.seek(0)
            return fh.read()

        def wait_for(fh, text, seconds):
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline:
                if text in read(fh):
                    return True
                time.sleep(0.2)
            return False

        for _ in range(100):
            if os.path.exists(sock_path):
                break
            time.sleep(0.05)
        if not os.path.exists(sock_path):
            return fail("the broker did not start", read(blog))
        # The main process, long enough idle to be running when ":two" starts. Its launch
        # record keeps the idle time, so ":two" has it too.
        procs.append(subprocess.Popen(
            [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--background"],
            env=app_env(ACL_BROKER=sock_path, ACL_BACKGROUND_IDLE_MS="20000"),
            stdout=mlog, stderr=subprocess.STDOUT, start_new_session=True))
        if not wait_for(mlog, f"registered {PACKAGE} with the broker", 90):
            return fail("the main process did not register", read(mlog) + read(blog))

        probe = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        sockets.append(probe)
        probe.connect(sock_path)
        probe.sendall(wire(REGISTER, BROKER_VERSION, b"com.acl.probe", b"", b"", 0, 0))
        got = receive(probe, 10)
        if got is None or got[0] != REGISTERED:
            return fail("the broker did not register the probe", read(blog))
        # The main process's package, as another app asks for it: its uid and facts, and its
        # APK, opened for reading; a package that never registered, none of those.
        for pkg, want in ((PACKAGE, "found"), ("com.acl.nobody", "not found")):
            probe.sendall(wire(FIND_PACKAGE, ("q", 3), pkg.encode()))
            got = receive(probe, 10)
            fds = got[2] if got else []
            ok = False
            if got is not None and got[0] == PACKAGE_FOUND and len(got[1]) >= 12:
                status = struct.unpack("<I", got[1][8:12])[0]
                if want == "found" and status == 0 and len(fds) == 1:
                    os.lseek(fds[0], 0, os.SEEK_SET)
                    ok = os.read(fds[0], 2) == b"PK" and len(got[1]) > 16
                elif want == "not found" and status == NOT_FOUND and not fds:
                    ok = len(got[1]) == 12
            for fd in fds:
                os.close(fd)
            if not ok:
                return fail(f"FindPackage {pkg}: not answered as {want}", read(blog))
        # An app that has ended is not one to link to, also when the broker reads the request
        # before the end: it is stopped, the request is sent, the other closes, it goes on.
        other = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        sockets.append(other)
        other.connect(sock_path)
        other.sendall(wire(REGISTER, BROKER_VERSION, b"com.acl.other", b"", b"", 0, 0))
        if receive(other, 10) is None:
            return fail("the broker did not register the second probe", read(blog))
        statuses = []
        for request in (5, 6):
            if request == 6:
                os.kill(procs[0].pid, signal.SIGSTOP)
            probe.sendall(wire(LOOKUP, ("q", request), b"a4l.app:com.acl.other"))
            if request == 6:
                other.close()
                os.kill(procs[0].pid, signal.SIGCONT)
            got = receive(probe, 10)
            if got is None or got[0] != LOOKED_UP:
                return fail("the broker did not answer a lookup", read(blog))
            statuses.append(struct.unpack("<I", got[1][8:12])[0])
            for fd in got[2]:
                os.close(fd)
        if statuses != [LINK_NEW, NOT_FOUND]:
            return fail(f"lookups of an app, and of it ended, were answered {statuses}",
                        read(blog))
        name = f"a4l.app:{PACKAGE}:two".encode()
        probe.sendall(wire(LOOKUP, ("q", 7), name))
        statuses = []
        link = None
        deadline = time.monotonic() + 90
        while link is None and time.monotonic() < deadline:
            got = receive(probe, max(1, deadline - time.monotonic()))
            if got is None:
                break
            kind, body, fds = got
            if kind != LOOKED_UP or len(body) < 12:
                for fd in fds:
                    os.close(fd)
                continue
            status = struct.unpack("<I", body[8:12])[0]
            statuses.append(status)
            if fds:
                link = fds[0]
                for fd in fds[1:]:
                    os.close(fd)
            if status not in (STARTING,):
                break
        if link is not None:
            os.close(link)
        if statuses[:1] != [STARTING] or LINK_NEW not in statuses:
            return fail(f"the lookup of :two was answered {statuses}, not starting and then "
                        f"a link", read(blog))
        out = read(blog)
        started = re.search(rf"asked for {re.escape(PACKAGE)}:two: started it, pid (\d+)", out)
        if started:
            children.append(int(started.group(1)))
            # The main process, which registered, had none: this one is the broker's own.
            with open(f"/proc/{started.group(1)}/environ", "rb") as fh:
                given = fh.read().split(b"\0")
            if f"ACL_NOTIFY_QUIET_ENTRY={QUIET}".encode() not in given:
                return fail("the app the broker started has no ACL_NOTIFY_QUIET_ENTRY", out)
            # Its record names no sound output either: it has the broker's.
            if b"ACL_AUDIO=null" not in given:
                return fail("the app the broker started has not the broker's ACL_AUDIO", out)
        if f"process: {PACKAGE}:two" not in out:
            return fail("the broker did not start the :two process with --process", out)
        want = f"processes in {PACKAGE}:two=[{PACKAGE}, {PACKAGE}:two]"
        if not wait_for(blog, want, 30):
            return fail(f"the :two process did not report \"{want}\"", read(blog))
        lines = own(read(blog))
        if "provider main" in lines:
            return fail("the :two process the broker started made the main provider",
                        read(blog))

        # 4. The processes apart: a broker of its own, and the main process with
        # ACL_PROCESSES=split. Its bind and start go to ":two", which the broker starts.
        sock2 = os.path.join(work, "run2", "broker.sock")
        os.mkdir(os.path.dirname(sock2), 0o700)
        blog2 = open(os.path.join(work, "broker2.log"), "w+", errors="replace")
        mlog2 = open(os.path.join(work, "main2.log"), "w+", errors="replace")
        files.extend((blog2, mlog2))
        benv2 = dict(os.environ, **no_display, XDG_DATA_HOME=os.path.join(work, "broker2", "data"),
                     XDG_CACHE_HOME=os.path.join(work, "broker2", "cache"))
        procs.append(subprocess.Popen(
            [acl, "broker", "--socket=" + sock2, "--uids=" + os.path.join(work, "uids2")],
            stdout=blog2, stderr=subprocess.STDOUT, env=benv2, start_new_session=True))
        for _ in range(100):
            if os.path.exists(sock2):
                break
            time.sleep(0.05)
        procs.append(subprocess.Popen(
            [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off", "--background"],
            env=app_env(ACL_BROKER=sock2, ACL_BACKGROUND_IDLE_MS="20000",
                        ACL_PROCESSES="split", ACL_BINDER_TRACE="1"),
            stdout=mlog2, stderr=subprocess.STDOUT, start_new_session=True))
        two = f"{PACKAGE}:two"
        if not wait_for(mlog2, f"PROC: bound: two said {two}", 120):
            return fail(f"split: the main process's bind was not answered from {two}",
                        read(mlog2) + read(blog2))
        for want in (f"PROC: service two created in {two}", f"PROC: started in {two}",
                     f"PROC: started stopped in {two}", f"PROC: activity two created in {two}"):
            if not wait_for(blog2, want, 30):
                return fail(f"split: {two} did not log \"{want[6:]}\"", read(blog2))
        if not wait_for(mlog2, f"PROC: provider call: two answered from {two}", 30):
            return fail(f"split: the main process's provider call was not answered from {two}",
                        read(mlog2))
        if not wait_for(blog2, f"PROC: ping in {two} code 7", 30):
            return fail(f"split: the main process's broadcast did not reach {two}",
                        read(blog2))
        if not wait_for(blog2, "started from another process", 30):
            return fail(f"split: {two} did not try to open a window for the Activity",
                        read(blog2))
        # ACL_BINDER_TRACE, which the launch record passes on to :two, logs the calls in.
        if not re.search(r"call in from uid \d+: \S+ code \d+", read(blog2)):
            return fail(f"split: {two} did not trace the calls it took", read(blog2))
        if "call in from uid" in read(blog):
            return fail("a run without ACL_BINDER_TRACE traced its calls", read(blog))
        started = re.search(rf"asked for {re.escape(two)}: started it, pid (\d+)", read(blog2))
        if started:
            children.append(int(started.group(1)))
        main_lines = own(read(mlog2))
        for gone in ("provider two", f"service two created in {PACKAGE}",
                     f"started in {PACKAGE}", f"activity two created in {PACKAGE}"):
            if gone in main_lines:
                return fail(f"split: the main process logged \"{gone}\"", read(mlog2))

        # 5. The process named by the manifest. Not apart, the run is the main process.
        rc, out = run_app([], all_apk)
        if main_name not in own(out) or "provider main" not in own(out) or rc != 0:
            return fail(f"not split, the run of \":all\" was not the main process ({rc})", out)
        for n, (what, args, proc) in enumerate((
                (all_apk, [], f"{PACKAGE}:all"),
                (apk, [f"--main={PACKAGE}.Main$TwoActivity"], f"{PACKAGE}:two"))):
            sock3 = os.path.join(work, f"run3{n}", "broker.sock")
            os.mkdir(os.path.dirname(sock3), 0o700)
            blog3 = open(os.path.join(work, f"broker3{n}.log"), "w+", errors="replace")
            files.append(blog3)
            benv3 = dict(os.environ, **no_display,
                         XDG_DATA_HOME=os.path.join(work, f"broker3{n}", "data"),
                         XDG_CACHE_HOME=os.path.join(work, f"broker3{n}", "cache"))
            procs.append(subprocess.Popen(
                [acl, "broker", "--socket=" + sock3,
                 "--uids=" + os.path.join(work, f"uids3{n}")],
                stdout=blog3, stderr=subprocess.STDOUT, env=benv3, start_new_session=True))
            for _ in range(100):
                if os.path.exists(sock3):
                    break
                time.sleep(0.05)
            rc, out = run_app(args, what, ACL_BROKER=sock3, ACL_PROCESSES="split")
            want = f"app process={proc} argv0={proc} info={proc} cmdline={proc}"
            if want not in own(out) or rc != 0:
                return fail(f"split, the run did not report \"{want}\" ({rc})", out)
            # Its record starts the main process, by name.
            probe = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            sockets.append(probe)
            probe.connect(sock3)
            probe.sendall(wire(REGISTER, BROKER_VERSION, b"com.acl.probe", b"", b"", 0, 0))
            if receive(probe, 10) is None:
                return fail("the broker did not register the probe", read(blog3))
            probe.sendall(wire(LOOKUP, ("q", 7), f"a4l.app:{PACKAGE}".encode()))
            ok = wait_for(blog3, f"PROC: {main_name}", 60)
            started = re.search(rf"asked for {re.escape(PACKAGE)}: started it, pid (\d+)",
                                read(blog3))
            if started:
                children.append(int(started.group(1)))
            if not ok:
                return fail(f"the record of {proc} did not start the main process",
                            read(blog3))

        sys.stdout.write("OK: --process named the process, and its run made only its own "
                         "provider; the main run made both; the broker started :two on a "
                         "lookup, and it listed both processes; split, the bind, the Service "
                         "start, the Activity start, the provider call and a broadcast went to :two, "
                         "and ACL_BINDER_TRACE logged the calls it took; a split run with no "
                         "--process took the manifest's\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for s in sockets:
            s.close()
        # The apps first: the broker's children (the :two run) end with their session.
        for proc in reversed(procs):
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        for pid in children:
            # Only while it is still this test's run: the pid may have been reused.
            try:
                with open(f"/proc/{pid}/environ", "rb") as fh:
                    mine = work.encode() in fh.read()
                if mine:
                    os.killpg(pid, 15)
            except OSError:
                pass
        for fh in files:
            fh.close()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
