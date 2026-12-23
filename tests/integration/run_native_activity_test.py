# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/native_activity/nativeact.c; the
# Weston helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# An app whose launcher is android.app.NativeActivity, with no Java of its own: the activity
# loads the library its android.app.lib_name meta-data names and calls its
# ANativeActivity_onCreate, and from then on the library is told of the lifecycle, of its
# window and of its input queue. a4l had none of NativeActivity's natives, so every such app
# (the NDK samples, games on android_native_app_glue) failed in onCreate.
#
# The fixture draws its window red with EGL when the window is made, and green when a touch
# comes up its input queue. The test runs it on a headless Weston with a timed tap
# (ACL_TEST_TAP) and checks the log for each step and the screen for the green. The window has
# alpha 0 all over, which must not let what is behind it through.
#
# Needs: a host ART build (ACL_ART_HOME), a built bionic and the AOSP clang (ACL_AOSP_ROOT),
# Weston with its kiosk shell and weston-screenshooter, and a render node. Exits 77 (skip)
# where any of these is missing.
#
# Usage: run_native_activity_test.py <a4l>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading

from run_gl_surfaceview_test import H, W, shot, start_weston
from run_video_plane_test import skip

TOLERANCE = 12
STEPS = ("create sdk=", "looper at create yes", "start", "resume", "input queue", "window ",
         "motion action=0", "motion action=1", "green")


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_native_activity_test.py <a4l>\n")
        return 2
    acl = sys.argv[1]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    zipalign = sorted(glob.glob(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign")))
    clang = os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang")
    inter = os.path.join(root, "out/soong/.intermediates/bionic/libc")
    crtbegin = os.path.join(inter, "crtbegin_so/android_x86_64/crtbegin_so.o")
    crtend = os.path.join(inter, "crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/"
                                 "crtend_so.o")
    for name, path in (("zipalign", zipalign[0] if zipalign else ""), ("clang", clang),
                       ("crtbegin_so.o", crtbegin), ("crtend_so.o", crtend)):
        if not path or not os.path.exists(path):
            return skip(f"{name} not found under {root}")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-nativeact-")
    weston = app = None
    try:
        # 1. a bionic runtime to link the library against, and the library.
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(src_root, "tools/stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError:
            return skip(f"no built bionic in {root}")
        sysroot = os.path.join(stage, "bionic")
        appdir = os.path.join(work, "app")
        libdir = os.path.join(appdir, "lib", "x86_64")
        os.makedirs(libdir)
        run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-nostdlibinc", "-O1", "-Wall", "-Werror",
             "-Wl,-soname,libnativeact.so",
             "-I" + os.path.join(root, "bionic/libc/include"),
             "-I" + os.path.join(root, "bionic/libc/kernel/uapi"),
             "-I" + os.path.join(root, "bionic/libc/kernel/uapi/asm-x86"),
             "-I" + os.path.join(root, "bionic/libc/kernel/android/uapi"),
             "-I" + os.path.join(root, "system/logging/liblog/include"),
             "-I" + os.path.join(root, "out/soong/ndk/sysroot/usr/include"),
             "-o", os.path.join(libdir, "libnativeact.so"), crtbegin,
             os.path.join(fixtures, "native_activity/nativeact.c"), crtend]
            + [os.path.join(sysroot, lib) for lib in
               ("libc.so", "liblog.so", "libandroid.so", "libEGL.so", "libGLESv2.so")]
            + ["-fuse-ld=lld"])

        # 2. the APK: a manifest whose launcher is NativeActivity, and the library.
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.nativeact",
                                launcher="android.app.NativeActivity",
                                launcher_meta=[("android.app.lib_name", "nativeact")]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "nativeact.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml",
             "lib/x86_64/libnativeact.so"], cwd=appdir)
        run([zipalign[0], "-f", "4", unaligned, apk])

        # 3. run it, with a tap in the middle of the window once it is up.
        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_TEST_MS="1", ACL_TEST_TAP=f"{W // 2},{H // 2},8000",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors="replace",
                               start_new_session=True)
        lines = []
        done = threading.Event()

        def read():
            for line in app.stdout:
                lines.append(line)
                if "NATIVEACT: green" in line or "NATIVEACT: FAILED" in line:
                    done.set()
            done.set()

        threading.Thread(target=read, daemon=True).start()
        done.wait(50)
        out = "".join(lines)
        if app.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        failed = re.search(r"NATIVEACT: (FAILED .*)", out)
        missing = [s for s in STEPS if "NATIVEACT: " + s not in out]
        if failed or missing:
            why = failed.group(1) if failed else "never logged: " + ", ".join(missing)
            sys.stderr.write(f"FAIL: {why}\n{out[-6000:]}\n")
            return 1
        image = shot(display, work)
        if image is None:
            sys.stderr.write("FAIL: no screenshot\n")
            return 1
        w, h, px = image
        x, y = w // 4, h // 4
        got = tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3])
        if any(abs(g - c) > TOLERANCE for g, c in zip(got, (0, 0xFF, 0))):
            sys.stderr.write(f"FAIL: the window at {x},{y} is {got}, not green\n{out[-3000:]}\n")
            return 1
        sys.stdout.write("OK: NativeActivity ran the library's lifecycle, drew its window with "
                         "EGL, and its input queue took a touch\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (app, weston):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
