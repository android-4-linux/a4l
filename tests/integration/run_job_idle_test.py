# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/job_idle/Main.java; the app broker's
# wire as src/broker/broker.h has it. No GPL-3.0 sources.
#
# When a background app ends, with a job scheduled. On a phone seven processes of one app
# stayed for an hour and more: each had a job due days later, and each had hung up on the
# broker over a message it did not know, so the broker started the next one.
#
#   far     a job due in three days: the app ends once it is idle
#   retry   a job that failed, to be tried again in two hours: the app ends too
#   soon    a job due in ten minutes, and a stand-in broker that sends a message of a type no
#           a4l has: the app stays, on its broker connection, until the broker hangs up
#
# Needs: a host ART build (ACL_ART_HOME) and the AOSP toolchain. Exits 77 (skip) otherwise.
#
# Usage: run_job_idle_test.py <a4l> <android.jar>
import glob
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip

SKIP = 77
IDLE_MS = 2000
ENDS = "not used for"
FRAME, REGISTERED, UNKNOWN = 1, 2, 9999


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_job_idle_test.py <a4l> <android.jar>\n")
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
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-jobidle-")
    apps = []
    try:
        cls, dexdir, pkg = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, pkg):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "job_idle/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), pkg)
        with open(os.path.join(pkg, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.jobidle", launcher=None,
                                application="com.acl.jobidle.Main",
                                services=[("com.acl.jobidle.Main$Later", [])]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "jobidle.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=pkg)
        run([zipalign, "-f", "4", unaligned, apk])

        sock = os.path.join(work, "broker.sock")
        listening = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        listening.bind(sock)
        listening.listen(4)
        listening.settimeout(60)

        def start(name, job_in_ms, **more):
            env = dict(os.environ)
            for k in ("ACL_PROCESS", "ACL_BROKER", "ACL_BROKER_FD", "ACL_APP_UID"):
                env.pop(k, None)
            env.update(ACL_BIN=acl, ACL_RUN_TIMEOUT="80", ACL_BACKGROUND_IDLE_MS=str(IDLE_MS),
                       JOB_IN_MS=str(job_in_ms), WAYLAND_DISPLAY="a4l-jobidle-test-none",
                       XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, name), **more)
            log = os.path.join(work, name + ".log")
            with open(log, "wb") as fh:
                p = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                      "--verify=off", "--background"], env=env, stdout=fh,
                                     stderr=subprocess.STDOUT, start_new_session=True)
            apps.append(p)

            def said():
                with open(log, errors="replace") as fh:
                    return fh.read()
            return p, said

        def until(p, said, what, seconds):
            """Whether the log has `what` within that time."""
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline:
                if what in said():
                    return True
                if p.poll() is not None:
                    return what in said()
                time.sleep(0.1)
            return False

        def fail(why, said):
            sys.stderr.write(f"FAIL: {why}\n{said()[-4000:]}\n")
            return 1

        p, said = start("far", 3 * 24 * 3600 * 1000)
        if not until(p, said, "schedule job 1", 90):
            if p.poll() == SKIP:
                return skip("run-apk.sh (vendored framework not built)", said()[-2000:])
            return fail("far: the app did not schedule its job", said)
        if not until(p, said, ENDS, 5 * IDLE_MS / 1000):
            return fail("far: a job days ahead keeps the app", said)

        p, said = start("retry", 0, JOB_RETRY_MS=str(2 * 3600 * 1000))
        if not until(p, said, "job 1 finished, to run again", 90):
            return fail("retry: the job did not fail", said)
        if not until(p, said, ENDS, 5 * IDLE_MS / 1000):
            return fail("retry: a job to be tried again in hours keeps the app", said)

        p, said = start("soon", 10 * 60 * 1000, ACL_BROKER=sock)
        conn, _ = listening.accept()
        conn.settimeout(60)
        conn.recv(256 * 1024)  # its Register
        conn.send(struct.pack("<IIII", FRAME, REGISTERED, 10001, 1))
        if not until(p, said, "schedule job 1", 60):
            return fail("soon: the app did not schedule its job", said)
        conn.send(struct.pack("<III", FRAME, UNKNOWN, 0))
        if not until(p, said, f"message type {UNKNOWN} is not known", 10):
            return fail("soon: nothing said of the unknown message", said)
        if until(p, said, ENDS, 4 * IDLE_MS / 1000):
            return fail("soon: the app ended under a job due in ten minutes", said)
        if "broker connection closed" in said():
            return fail("soon: the app hung up on the broker", said)
        conn.close()
        if not until(p, said, ENDS, 5 * IDLE_MS / 1000):
            return fail("soon: the app stays though its broker is gone", said)
        sys.stdout.write("OK: a background app ends with a far job, and stays for a near one\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for p in apps:
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            p.wait()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
