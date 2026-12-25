# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/local_socket/Main.java. No GPL-3.0
# sources.
#
# android.net.LocalSocket and LocalServerSocket. Their native methods were missing, and a
# thread that opened one ended with UnsatisfiedLinkError (#683). The fixture is server and
# client at once: data, a name in use and freed, a file with a long path, a descriptor
# passed, and who the peer is.
#
# An abstract name must not be one in the host's abstract namespace, where any user of the
# machine could connect: the test looks for the sockets' files, in a directory closed to
# others.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_local_socket_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
SAMPLES = ("echo", "taken", "free", "absent", "name", "file", "reserved", "descriptor",
           "peer", "bounds")


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_local_socket_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-lsock-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "local_socket/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.localsocket",
                                launcher="com.acl.localsocket.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "local.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        local = os.path.join(runtime_dir, "a4l", "local")
        before = set(os.listdir(local)) if os.path.isdir(local) else set()
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="20", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "LOCAL: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        failed = [line for line in re.findall(r"LOCAL: (\S+ FAIL.*)", out)]
        missing = [n for n in SAMPLES if f"LOCAL: {n} ok" not in out
                   and not any(f.startswith(n + " ") for f in failed)]
        failed += [f"{n}: not logged" for n in missing]
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        # Where the abstract names were: files of this run's profile, closed to others.
        dirs = set(os.listdir(local)) - before if os.path.isdir(local) else set()
        if len(dirs) != 1:
            sys.stderr.write(f"FAIL: {len(dirs)} new directories in {local}, not one\n")
            return 1
        made = os.path.join(local, dirs.pop())
        mode = os.stat(made).st_mode & 0o777
        socks = [n for n in os.listdir(made) if not n.endswith(".lock")]
        shutil.rmtree(made)
        if mode != 0o700 or not socks:
            sys.stderr.write(f"FAIL: {made}: mode {mode:o}, {len(socks)} sockets\n")
            return 1
        sys.stdout.write("OK: LocalSocket carries data and descriptors, names are taken and"
                         " freed, and are the user's alone\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
