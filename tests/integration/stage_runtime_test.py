#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# tools/stage-runtime.sh stages what a4l needs of an AOSP tree into one directory (layout 3).
# Two halves:
#
#   1. Everywhere, with no AOSP tree: it refuses to stage without one, names everything that
#      is missing of a tree that has nothing built, writes nothing in either case, and
#      `--check` refuses a directory that is not a staged runtime.
#   2. Where a built tree is (ACL_AOSP_ROOT, else the tree ACL_ART_HOME is in): it stages for
#      this machine's architecture with a boot image; `--check` accepts the result; the
#      manifest carries the layout, the architecture and the two JNI stamps; the links under
#      art/ reach the fonts; and `--check` refuses the directory once a file of the layout,
#      or a JNI library's stamp, is gone. SKIPs (exit 77) without a tree, or where the tree's
#      JNI libraries are not from this checkout's sources (tools/sync-aosp-jni.sh).
#
# It works in the directory it is run in (meson: the build directory), where it needs a few
# hundred MB while it runs. It does not run an app from the staged directory: that needs a
# compositor.
#
# Usage: stage_runtime_test.py <source_root>
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile

SKIP = 77


def fail(msg, out=""):
    sys.stderr.write(f"FAIL: {msg}\n{out[-3000:]}\n")
    return 1


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: stage_runtime_test.py <source_root>\n")
        return 2
    root = sys.argv[1]
    tool = os.path.join(root, "tools", "stage-runtime.sh")
    arch = {"x86_64": "x86_64", "aarch64": "aarch64"}.get(platform.machine())
    if arch is None:
        sys.stdout.write(f"SKIP: no runtime is staged for {platform.machine()}\n")
        return SKIP

    def run(args, env):
        p = subprocess.run([tool] + args, env=env, capture_output=True, text=True, timeout=900)
        return p.returncode, p.stdout + p.stderr

    # In the directory meson runs the test in (the build directory), not the temporary
    # one: a staged runtime is several hundred MB, and /tmp is often a small tmpfs.
    work = tempfile.mkdtemp(prefix="acl-stage-runtime-", dir=os.getcwd())
    try:
        base = {k: v for k, v in os.environ.items() if k != "ACL_AOSP_ROOT"}

        # 1. No tree named: refused, nothing written.
        out_dir = os.path.join(work, "none")
        rc, out = run(["--arch", arch, "--out", out_dir], base)
        if rc == 0 or "ACL_AOSP_ROOT" not in out or os.path.exists(out_dir):
            return fail("staging with no ACL_AOSP_ROOT must fail, name it and write nothing", out)

        # A tree with a host directory and nothing in it: every missing input at once.
        empty = os.path.join(work, "empty-tree")
        os.makedirs(os.path.join(empty, "out", "host", "linux-x86"))
        rc, out = run(["--arch", arch, "--out", out_dir], dict(base, ACL_AOSP_ROOT=empty))
        if rc == 0 or "Missing:" not in out or os.path.exists(out_dir):
            return fail("staging from an unbuilt tree must fail, list what is missing and "
                        "write nothing", out)
        for want in ("libart.so", "framework-minus-apex", "framework-res.apk", "fonts.xml"):
            if want not in out:
                return fail(f"the list of what is missing does not name {want}", out)

        # --check on something that is not a runtime.
        rc, out = run(["--check", work], base)
        if rc == 0 or "MANIFEST" not in out:
            return fail("--check must refuse a directory with no MANIFEST", out)
        sys.stdout.write("OK: no tree, an unbuilt tree and a non-runtime are refused\n")

        # 2. A built tree.
        aosp = os.environ.get("ACL_AOSP_ROOT", "")
        if not aosp and os.environ.get("ACL_ART_HOME"):
            aosp = os.path.abspath(os.path.join(os.environ["ACL_ART_HOME"], "..", "..", ".."))
        if not aosp or not os.path.isdir(os.path.join(aosp, "out", "host", "linux-x86")):
            sys.stdout.write("SKIP: no built AOSP tree (ACL_AOSP_ROOT or ACL_ART_HOME)\n")
            return SKIP
        env = dict(base, ACL_AOSP_ROOT=aosp)
        staged = os.path.join(work, "rt")
        rc, out = run(["--arch", arch, "--out", staged, "--boot-image"], env)
        if rc != 0:
            if "Missing:" in out or "source stamp" in out or "other sources" in out:
                sys.stdout.write("SKIP: the tree cannot be staged from as it is:\n" + out[-1500:])
                return SKIP
            return fail("staging failed", out)

        manifest = dict(line.split("=", 1) for line in
                        open(os.path.join(staged, "MANIFEST")).read().splitlines() if "=" in line)
        if manifest.get("layout") != "3" or manifest.get("arch") != arch:
            return fail(f"MANIFEST layout/arch: {manifest}")
        for k in ("jni_stamp_graphics", "jni_stamp_gles"):
            if len(manifest.get(k, "")) != 64:
                return fail(f"MANIFEST has no {k}")
        if manifest.get("prefix") != staged or manifest.get("boot_image") != "1":
            return fail(f"MANIFEST prefix/boot_image: {manifest}")
        isa = "arm64" if arch == "aarch64" else "x86_64"
        for rel in ("art/lib64/libart.so", "fw/aclshims.jar", "fw/hostboot.jar",
                    f"fw/{isa}/boot.art", "bionic/linker64", "system/etc/fonts.xml",
                    "art/fonts/Roboto-Regular.ttf", "licenses/art.NOTICE"):
            if not os.path.isfile(os.path.join(staged, rel)):
                return fail(f"the staged directory has no {rel}")
        # Native engines find a font by the list and then by the name in its file.
        fonts = open(os.path.join(staged, "system/etc/fonts.xml"), encoding="utf-8").read()
        named = set(re.findall(r"[\w-]+\.(?:ttf|otf|ttc)", fonts))
        for name in ("Roboto-Regular.ttf", "NotoColorEmoji.ttf", "NotoSansCJK-Regular.ttc"):
            if name not in named:
                return fail(f"fonts.xml does not name {name}")
        for name in sorted(named):
            if not os.path.isfile(os.path.join(staged, "system/fonts", name)):
                return fail(f"fonts.xml names {name}, which is not in system/fonts")
        if not os.path.isfile(staged + ".bionic-offsets.h"):
            return fail("no bionic layout header beside the staged directory")
        if os.path.islink(os.path.join(staged, "art", "fonts")) is False:
            return fail("art/fonts is not a link into system/")
        rc, out = run(["--check", staged], base)
        if rc != 0:
            return fail("--check refused what was just staged", out)

        # --out is never written over.
        rc, out = run(["--arch", arch, "--out", staged], env)
        if rc == 0 or "not written over" not in out:
            return fail("staging into a directory that is not empty must be refused", out)

        # Damage: a file of the layout gone, then a JNI library without its stamp.
        os.remove(os.path.join(staged, "fw", "hostboot.jar"))
        rc, out = run(["--check", staged], base)
        if rc == 0 or "hostboot.jar" not in out:
            return fail("--check passed a runtime with no fw/hostboot.jar", out)
        lib = os.path.join(staged, "art", "lib64", "libacl_gles_jni.so")
        data = open(lib, "rb").read()
        open(lib, "wb").write(data.replace(b"A4L_JNI_STAMP:", b"A4L_JNI_STAMQ:"))
        rc, out = run(["--check", staged], base)
        if rc == 0 or "no source stamp" not in out:
            return fail("--check passed a JNI library with no stamp", out)
        sys.stdout.write(f"OK: staged for {arch} with a boot image; --check accepts it and "
                         "refuses it damaged\n")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
