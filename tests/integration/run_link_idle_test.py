# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/link_idle/Main.java. No GPL-3.0
# sources.
#
# When background apps end that have a Binder link between them. The link stays until one of
# them ends. It used to keep both: on a phone nine apps that had each talked to another once,
# as one was installed, ran on for good.
#
#   once    one binds the other's Service and lets it go: both end
#   hold    one binds it for a time: the other stays as long, then ends. The one that binds has
#           ACL_BACKGROUND_KEEP, and stays until the broker is gone
#   late    an app asked to show after it was found unused, and before it has ended, stays
#   front   an app with a Service in the foreground stays as long as that is there
#
# Needs: a host ART build (ACL_ART_HOME) and the AOSP toolchain. Exits 77 (skip) otherwise.
#
# Usage: run_link_idle_test.py <a4l> <android.jar>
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
HOLD_MS = 4 * IDLE_MS
ENDS = "not used for"
PKG = "com.acl.linkidle"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_link_idle_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-linkidle-")
    apps = []
    try:
        cls, dexdir = (os.path.join(work, d) for d in ("cls", "dex"))
        os.makedirs(cls)
        os.makedirs(dexdir)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "link_idle/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        for name in ("serve", "other"):
            pkg = os.path.join(work, "app-" + name)
            os.makedirs(pkg)
            shutil.copy(os.path.join(dexdir, "classes.dex"), pkg)
            with open(os.path.join(pkg, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package=f"{PKG}.{name}", launcher=None,
                                    application=PKG + ".Main",
                                    services=[(PKG + ".Main$Served", [], {"exported": True})]))
            unaligned = os.path.join(work, "u.apk")
            if os.path.exists(unaligned):
                os.unlink(unaligned)
            run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=pkg)
            run([zipalign, "-f", "4", unaligned, os.path.join(work, name + ".apk")])

        sock = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(sock), 0o700)
        broker_log = open(os.path.join(work, "broker.log"), "wb")
        broker = subprocess.Popen(
            [acl, "broker", "--socket=" + sock, "--uids=" + os.path.join(work, "uids")],
            stdout=broker_log, stderr=subprocess.STDOUT, start_new_session=True)
        apps.append(broker)
        for _ in range(100):
            if os.path.exists(sock) or broker.poll() is not None:
                break
            time.sleep(0.05)
        if not os.path.exists(sock):
            sys.stderr.write("FAIL: the broker did not start\n")
            return 1

        def start(name, apk, role, **more):
            env = dict(os.environ)
            for k in ("ACL_PROCESS", "ACL_BROKER_FD", "ACL_APP_UID", "ACL_BACKGROUND_KEEP"):
                env.pop(k, None)
            env.update(ACL_BIN=acl, ACL_RUN_TIMEOUT="120", ACL_BACKGROUND_IDLE_MS=str(IDLE_MS),
                       ACL_BROKER=sock, LINK_ROLE=role, HOLD_MS=str(HOLD_MS),
                       WAYLAND_DISPLAY="a4l-linkidle-test-none",
                       XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, "data-" + apk), **more)
            log = os.path.join(work, name + ".log")
            with open(log, "wb") as fh:
                p = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"),
                                      os.path.join(work, apk + ".apk"),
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

        ends_in = 6 * IDLE_MS / 1000  # it looks once in IDLE_MS; the rest is for a loaded host

        # serve must be up first, and not end before the other has bound it.
        def pair(name, role, **more):
            s, s_said = start(name + "-serve", "serve", "serve")
            if not until(s, s_said, "LINKIDLE: up as serve", 90):
                if s.poll() == SKIP:
                    return None, skip("run-apk.sh (vendored framework not built)",
                                      s_said()[-2000:])
                return None, fail(f"{name}: serve did not come up", s_said)
            o, o_said = start(name + "-other", "other", role, **more)
            if not until(o, o_said, "LINKIDLE: bound", 90):
                return None, fail(f"{name}: the Service was not bound", o_said)
            return (s_said, o, o_said), 0

        again = "asked for " + PKG + ".serve: started"
        got, rc = pair("once", "once")
        if got is None:
            return rc
        s_said, o, o_said = got
        broker_said = os.path.join(work, "broker.log")

        def gone(package, times):
            """Whether the broker has seen that package's process go that many times."""
            deadline = time.monotonic() + ends_in
            while time.monotonic() < deadline:
                with open(broker_said, errors="replace") as fh:
                    if fh.read().count(f"{package} gone") >= times:
                        return True
                time.sleep(0.1)
            return False

        def served_said():
            # serve may have ended before it was bound; the broker then started it again, and
            # that one writes to the broker's log.
            with open(broker_said, errors="replace") as fh:
                return s_said() + fh.read()

        if not until(o, o_said, ENDS, ends_in):
            return fail("once: a link not used keeps the app that made it", o_said)
        if not gone(PKG + ".serve", 1 + served_said().count(again)):
            return fail("once: a link not used keeps the app it was made to", served_said)

        got, rc = pair("hold", "hold", ACL_BACKGROUND_KEEP="1")
        if got is None:
            return rc
        s_said, o, o_said = got
        if not until(o, o_said, "LINKIDLE: let go", 3 * HOLD_MS / 1000):
            return fail("hold: the Service was not let go", o_said)
        if "LINKIDLE: disconnected" in o_said():
            return fail("hold: the app ended with its Service bound", served_said)
        if "stays: com.acl.linkidle.Main$Served is bound" not in served_said():
            return fail("hold: a bound Service is not said to keep the app", served_said)
        if not gone(PKG + ".serve", 2 + served_said().count(again)):
            return fail("hold: the app stays though its Service was let go", served_said)
        if o.poll() is not None or ENDS in o_said():
            return fail("hold: ACL_BACKGROUND_KEEP did not keep the app", o_said)

        p, said = start("late", "serve", "late")
        if not until(p, said, "LINKIDLE: busy", 90) or not until(p, said, ENDS, ends_in):
            return fail("late: the app was not found unused", said)
        subprocess.run([acl, "open", "--socket=" + sock, PKG + ".serve"], capture_output=True,
                       timeout=20)
        if not until(p, said, "LINKIDLE: free", 3 * HOLD_MS / 1000):
            return fail("late: the app ended while its main thread was busy", said)
        if not until(p, said, "used again; stays", 5) or p.poll() is not None:
            return fail("late: the app ended though it was asked to show", said)
        os.killpg(p.pid, signal.SIGKILL)

        p, said = start("front", "serve", "front")
        if not until(p, said, "LINKIDLE: in front", 90):
            return fail("front: the Service did not start", said)
        if not until(p, said, "LINKIDLE: let go", 3 * HOLD_MS / 1000):
            return fail("front: the app ended with a Service in the foreground", said)
        if not until(p, said, ENDS, ends_in):
            return fail("front: a started Service keeps the app", said)

        if o.poll() is not None or ENDS in o_said():
            return fail("keep: ACL_BACKGROUND_KEEP did not keep the app", o_said)
        os.killpg(broker.pid, signal.SIGKILL)
        if not until(o, o_said, ENDS, ends_in):
            return fail("keep: the app stays though its broker is gone", o_said)
        sys.stdout.write("OK: a link not used keeps no background app; a bound Service, one in "
                         "the foreground and ACL_BACKGROUND_KEEP do, and being asked to show\n")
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
