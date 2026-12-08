# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/early_egl; the build recipe of
# run_native_egl_test.py and the ivi-shell helpers of run_ivi_shell_test.py. No GPL-3.0
# sources.
#
# An app of views whose native code gets the default EGL display during onCreate, under
# ivi-shell. a4l makes a GL session in place for it, with a window of its own, and then
# opens the window the view tree is drawn to. Both asked the compositor for the configured
# ivi surface id; ivi-shell refuses an id that is taken ("surface_id is already assigned"),
# and the app exited at once. OpenMaps did this on an ivi-shell head unit: WebView's GL
# setup gets the display while the app makes its WebView in onCreate.
#
# The test starts a headless Weston with ivi-shell and the controller module of
# run_ivi_shell_test.py, runs the fixture with --present, and asserts that the display was
# got in onCreate, that no id was refused, and that the view tree's window was placed under
# the id and drawn.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and a built bionic, Weston with
# ivi-shell and its development files, a C compiler and a render node. Exits 77 (skip) where
# any of these is missing, which includes CI.
#
# Usage: run_ivi_early_egl_test.py <a4l> <source_root> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first
from run_ivi_shell_test import build_controller, start_weston
from run_video_plane_test import skip

IVI_ID = 9301


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_ivi_early_egl_test.py <a4l> <src_root> <android.jar>\n")
        return 2
    acl, src_root, android_jar = sys.argv[1:]
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
    weston = next((w for w in ("/usr/bin/weston", shutil.which("weston"))
                   if w and os.access(w, os.X_OK)), None)
    if not weston:
        return skip("weston is not installed")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    clang = first(os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang"))
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("clang", clang), ("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    inter = os.path.join(root, "out/soong/.intermediates")
    libc = os.path.join(inter, "bionic/libc/libc/android_x86_64_shared/libc.so")
    libdl = os.path.join(inter, "bionic/libdl/libdl/android_x86_64_shared/libdl.so")
    crtbegin = os.path.join(inter, "bionic/libc/crtbegin_so/android_x86_64/crtbegin_so.o")
    crtend = os.path.join(
        inter, "bionic/libc/crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/crtend_so.o")
    inc_jni = os.path.join(root, "libnativehelper/include_jni")
    for f in (libc, libdl, crtbegin, crtend):
        if not os.path.exists(f):
            return skip(f"no built bionic ({os.path.basename(f)})")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    tools = os.path.join(src_root, "tools")
    work = tempfile.mkdtemp(prefix="a4l-ivi-egl-")
    runtime_dir = os.path.join(work, "run")
    os.makedirs(runtime_dir, mode=0o700)
    proc = None
    try:
        module, why = build_controller(weston, work)
        if module is None:
            return skip(why)
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError as e:
            return skip("stage-bionic-runtime failed", e.stderr[-600:])
        egl = os.path.join(stage, "bionic", "libEGL.so")
        if not os.path.isfile(egl):
            return skip("staged libEGL.so absent")
        so = os.path.join(work, "libearlyegl.so")
        run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-O1", "-Wl,-soname,libearlyegl.so", "-I", inc_jni,
             "-o", so, crtbegin, os.path.join(fixtures, "early_egl/early_egl.c"), crtend,
             libc, libdl, egl, "-fuse-ld=lld"])
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, os.path.join(appdir, "lib/x86_64"), dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "early_egl/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        run(["cp", so, os.path.join(appdir, "lib/x86_64/")])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.earlyegl",
                                launcher="com.acl.earlyegl.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "earlyegl.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run(["zip", "-X", "-0", "-q", unaligned, "lib/x86_64/libearlyegl.so"], cwd=appdir)
        run([zipalign, "-f", "4", unaligned, apk])

        proc, sock = start_weston(weston, module, runtime_dir, work, "640x400")
        if proc is None:
            if "ivi-shell" in sock and "Failed to load" in sock:
                return skip("this Weston has no ivi-shell", sock)
            return skip("weston did not start with ivi-shell", sock)
        env = {k: v for k, v in os.environ.items() if k != "DISPLAY"}
        env.update(XDG_RUNTIME_DIR=runtime_dir, WAYLAND_DISPLAY=sock, ACL_RUN_TIMEOUT="30",
                   ACL_BIN=acl, ACL_PRESENT_GPU="1", ACL_WL_SHELL="ivi",
                   ACL_IVI_SURFACE_ID=str(IVI_ID), XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        app = subprocess.Popen([os.path.join(tools, "run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors="replace",
                               start_new_session=True)
        out = []
        deadline = time.monotonic() + 60
        for line in app.stdout:
            out.append(line)
            if "drawn 3" in line or time.monotonic() > deadline:
                break
        if app.poll() is None:
            os.killpg(app.pid, 15)
        try:
            rest, _ = app.communicate(timeout=10)
            out.append(rest or "")
        except subprocess.TimeoutExpired:
            os.killpg(app.pid, 9)
            app.communicate()
        out = "".join(out)
    except subprocess.CalledProcessError as e:
        return skip(f"build step failed: {' '.join(e.cmd[:2])}", (e.stderr or "")[-1500:])
    finally:
        if proc is not None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
    if "vendored framework" in out and "not built" in out:
        shutil.rmtree(work, ignore_errors=True)
        return skip("run-apk.sh (vendored framework not built)", out[-2000:])
    wlog = open(os.path.join(work, "weston.log"), errors="replace").read()
    failures = []

    def check(ok, what):
        if not ok:
            failures.append(what)

    check("display ok" in out, "the app's native code did not get the EGL display")
    check("creating GL session in place" in out,
          "a4l made no GL session in onCreate (the case this test is for)")
    check("already assigned" not in out, "the compositor refused the ivi surface id")
    check(f"a4l-ctl: surface {IVI_ID} created" in wlog,
          "the controller saw no surface under the id")
    check("drawn 3" in out, "the view tree was not drawn")
    if failures:
        sys.stdout.write("FAIL:\n  " + "\n  ".join(failures) + "\n"
                         f"--- a4l ---\n{out[-4000:]}\n--- weston ---\n{wlog[-1500:]}\n")
        return 1
    shutil.rmtree(work, ignore_errors=True)
    sys.stdout.write(f"PASS: early EGL display, view tree on ivi surface {IVI_ID}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
