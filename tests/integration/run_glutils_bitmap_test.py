# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/glutils_bitmap/Main.java. No GPL-3.0
# sources.
#
# GLUtils gives GL a Bitmap's pixels as the Bitmap stores them. A fixture app uploads a
# translucent ARGB_8888, an RGB_565 and an ALPHA_8 Bitmap, draws each with blending off and reads
# it back. An app blends such a texture as premultiplied: with colors not scaled by alpha, a faint
# tint covers what is under it. Runs with no display server.
#
# Needs: a host ART build (ACL_ART_HOME) with a4l's GLES JNI library, the AOSP toolchain and a
# render node. Exits 77 (skip) where any of these is missing.
import glob
import os
import shutil
import subprocess
import sys
import tempfile

SKIP = 77


def first(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def skip(why, out=""):
    sys.stdout.write(f"SKIP: {why}\n{out}")
    return SKIP


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_glutils_bitmap_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(os.path.join(home, "lib64/libacl_gles_jni.so")):
        return skip("no libacl_gles_jni.so in ACL_ART_HOME")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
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
    work = tempfile.mkdtemp(prefix="a4l-glutils-")
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        os.makedirs(cls)
        os.makedirs(dexdir)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "glutils_bitmap/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        manifest = os.path.join(work, "AndroidManifest.xml")
        with open(manifest, "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.glutils",
                                launcher="com.acl.glutils.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "glutils-bitmap.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned, manifest,
             os.path.join(dexdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY")}
        env.update(ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"],
                           env=env, capture_output=True, text=True, timeout=120)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "EGL14 natives registered" not in out:
            return skip("this build has no EGL14 natives", out[-2000:])
        said = [line[line.index("GLUTILS: "):] for line in out.splitlines() if "GLUTILS: " in line]
        if "GLUTILS: passed" not in said:
            sys.stderr.write("FAIL:\n" + "\n".join(said) + f"\n{out[-4000:]}\n")
            return 1
        sys.stdout.write("OK:\n" + "\n".join(said) + "\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    except subprocess.TimeoutExpired:
        sys.stderr.write("FAIL: timed out\n")
        return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
