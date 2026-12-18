# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/view_resize/Main.java. No GPL-3.0
# sources.
#
# On a machine with neither a Vulkan driver nor OpenGL ES a4l cannot draw an app. It is to say
# so and stop, with the exit code of an app that could not be launched. It used to run on with
# no window. The Vulkan loader is told of a driver that does not exist and OpenGL ES is given a
# render node that does not exist, in each way a frame is begun: on the render thread, and on
# the app's own with ACL_PRESENT_IMMEDIATE.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain and a Wayland compositor: it
# starts a headless Weston on its own socket. Exits 77 (skip) where any is missing.
#
# Usage: run_no_vulkan_app_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile

from run_notify_test import first, skip, start_weston, stop

PACKAGE = "com.acl.viewresize"
SAID = "cannot draw: neither Vulkan nor OpenGL ES started"


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_no_vulkan_app_test.py <a4l> <android.jar>\n")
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

    def run(cmd):
        subprocess.run(cmd, check=True, capture_output=True, text=True)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-no-vulkan-")
    weston = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, dexdir = os.path.join(work, "cls"), os.path.join(work, "dex")
        os.makedirs(cls)
        os.makedirs(dexdir)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "view_resize/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        manifest = os.path.join(work, "AndroidManifest.xml")
        with open(manifest, "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main"))
        unaligned, apk = os.path.join(work, "u.apk"), os.path.join(work, "app.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned, manifest,
             os.path.join(dexdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
        if weston is None:
            return skip(display)
        none = os.path.join(work, "no-such-driver.json")
        for tag, extra in (("render thread", {}), ("app thread", {"ACL_PRESENT_IMMEDIATE": "1"})):
            # The loader reads VK_DRIVER_FILES, and before 1.3.207 VK_ICD_FILENAMES.
            env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_AUDIO="null", VK_DRIVER_FILES=none,
                       VK_ICD_FILENAMES=none, ACL_DRM_RENDER_NODE=none, XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, "data"), **extra)
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, timeout=120)
            if p.returncode == 77:
                return skip("run-apk.sh could not run the app here")
            if p.returncode != 3 or p.stdout.count(SAID) != 1:
                sys.stderr.write(f"FAIL: {tag}: exit code {p.returncode}, not 3, or the reason "
                                 f"not said once\n{p.stdout[-5000:]}\n")
                return 1
        sys.stdout.write("OK: with neither Vulkan nor OpenGL ES a4l says so and stops\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        stop(weston)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
