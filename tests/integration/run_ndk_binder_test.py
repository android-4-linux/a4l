# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/ndk_binder. No GPL-3.0 sources.
#
# libbinder_ndk in one process (#570): an object native code made with AIBinder_new, called
# from Java, and one Java made, called from native code on a thread Java does not know.
# Then the same between two processes, native code to native code, which also is told when the
# other side ends.
# Numbers, text, arrays, objects, files and errors cross both ways, the same object stays the
# same one, and it is destroyed once nobody holds it.
#
# Needs: a host ART build (ACL_ART_HOME), a built bionic and the AOSP toolchain
# (ACL_AOSP_ROOT), and a render node. Exits 77 (skip) where any is missing.
#
# Usage: run_ndk_binder_test.py <a4l> <android.jar>
import glob
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
CHECKS = 12  # the parts Main.java reports


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_ndk_binder_test.py <a4l> <android.jar>\n")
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
    clang = os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang")
    inter = os.path.join(root, "out/soong/.intermediates/bionic/libc")
    crtbegin = os.path.join(inter, "crtbegin_so/android_x86_64/crtbegin_so.o")
    crtend = os.path.join(inter, "crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/"
                                 "crtend_so.o")
    for name, path in (("clang", clang), ("crtbegin_so.o", crtbegin), ("crtend_so.o", crtend)):
        if not os.path.exists(path):
            return skip(f"{name} not found under {root}")
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-ndkbinder-")
    weston = None
    try:
        # 1. A bionic runtime to link the library against, and the library.
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(src_root, "tools/stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError:
            return skip(f"no built bionic in {root}")
        sysroot = os.path.join(stage, "bionic")
        libdir = os.path.join(work, "app/lib/x86_64")
        os.makedirs(libdir)
        run([clang, "--target=x86_64-linux-android33", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-nostdlibinc", "-O1", "-Wall", "-Werror",
             "-Wl,-soname,libndkbinder.so",
             "-I" + os.path.join(root, "bionic/libc/include"),
             "-I" + os.path.join(root, "bionic/libc/kernel/uapi"),
             "-I" + os.path.join(root, "bionic/libc/kernel/uapi/asm-x86"),
             "-I" + os.path.join(root, "bionic/libc/kernel/android/uapi"),
             "-I" + os.path.join(root, "system/logging/liblog/include"),
             "-I" + os.path.join(root, "out/soong/ndk/sysroot/usr/include"),
             "-o", os.path.join(libdir, "libndkbinder.so"), crtbegin,
             os.path.join(fixtures, "ndk_binder/ndkbinder.c"), crtend]
            + [os.path.join(sysroot, lib) for lib in
               ("libc.so", "liblog.so", "libandroid.so", 
                "libbinder_ndk.so")]
            + ["-fuse-ld=lld"])

        # 2. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d, exist_ok=True)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "ndk_binder/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.ndkbinder",
                                launcher="com.acl.ndkbinder.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "ndk-binder.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex",
             "lib/x86_64/libndkbinder.so"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 3. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"],
                           env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "NB: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        bad = [l for l in out.splitlines() if "NB: BAD" in l]
        good = out.count("NB: ok ")
        if bad or good != CHECKS:
            sys.stderr.write("FAIL: %d of %d parts\n%s\n" % (good, CHECKS, "\n".join(bad) or out[-5000:]))
            return 1

        # 4. Two processes, joined by a socket pair as run_binder_link_test.py joins them.
        ends = dict(zip(("server", "client"),
                        socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)))
        apps, said = {}, {}
        try:
            for role, uid in (("server", "10001"), ("client", "10002")):
                said[role] = open(os.path.join(work, role + ".log"), "w+", errors="replace")
                apps[role] = subprocess.Popen(
                    [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"],
                    env=dict(env, A4L_BINDER_ROLE=role, ACL_APP_UID=uid,
                             ACL_BINDER_LINK_FD=str(ends[role].fileno()),
                             XDG_CACHE_HOME=os.path.join(work, role, "cache"),
                             XDG_DATA_HOME=os.path.join(work, role, "data")),
                    stdout=said[role], stderr=subprocess.STDOUT,
                    pass_fds=(ends[role].fileno(),), start_new_session=True)
            for end in ends.values():  # only the two hold the link, so one ending closes it
                end.close()
            apps["client"].wait(timeout=90)
            apps["server"].wait(timeout=20)
        except subprocess.TimeoutExpired:
            pass  # what is missing from the logs says so
        finally:
            for app in apps.values():
                if app.poll() is None:
                    os.killpg(app.pid, signal.SIGKILL)
                    app.wait()
            text = {}
            for role, fh in said.items():
                fh.seek(0)
                text[role] = fh.read()
                fh.close()
        bad = [l for log in text.values() for l in log.splitlines() if "NB: BAD" in l]
        if bad or text["client"].count("NB: ok ") != 2:
            sys.stderr.write("FAIL: two processes\n%s\n" % ("\n".join(bad) or "\n".join(
                f"--- {role}\n{log[-3000:]}" for role, log in text.items())))
            return 1
        sys.stdout.write(f"OK: {good} parts of native Binder in one process, and between two\n")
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
