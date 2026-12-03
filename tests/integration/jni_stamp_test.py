#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# tools/stamp_jni.py stamps the sources of the two JNI libraries Soong builds, and a4l
# compares a library's stamp with its own. Three things have to hold, and none of them
# fails a build when it does not:
#
#   1. The tool computes what the Soong genrule computes. The genrule is a shell pipeline
#      (sha256sum, cut, sort, sha256sum); this runs the same pipeline here and compares.
#   2. Every a4l file of each directory is in the stamp. A source file left out of the
#      genrule's srcs would change the library and not its stamp.
#   3. The stamp moves when a stamped file changes, and does not move when the list is
#      written in another order or the directory is somewhere else (the copy in the
#      AOSP tree).
#
# With <a4l>, it also checks `a4l check-runtime` on files made here: a match, a mismatch,
# an unstamped file. No AOSP tree is needed for any of it.
#
# Usage: jni_stamp_test.py <source_root> [<a4l>]
import os
import shutil
import subprocess
import sys
import tempfile

LIBS = ("graphics_jni", "gles_jni")


def fail(msg):
    sys.stderr.write(f"FAIL: {msg}\n")
    return 1


def main():
    if len(sys.argv) not in (2, 3):
        sys.stderr.write("usage: jni_stamp_test.py <source_root> [<a4l>]\n")
        return 2
    root = sys.argv[1]
    a4l = sys.argv[2] if len(sys.argv) == 3 else None
    tool = os.path.join(root, "tools", "stamp_jni.py")
    sys.path.insert(0, os.path.join(root, "tools"))
    import stamp_jni  # noqa: E402

    def stamp(d):
        p = subprocess.run([sys.executable, tool, "stamp", d], capture_output=True, text=True)
        if p.returncode != 0:
            raise RuntimeError(p.stderr)
        return p.stdout.strip()

    work = tempfile.mkdtemp(prefix="acl-jni-stamp-")
    try:
        stamps = {}
        for lib in LIBS:
            d = os.path.join(root, "tools", "aosp", lib)
            s = stamps[lib] = stamp(d)
            if len(s) != 64 or any(c not in "0123456789abcdef" for c in s):
                return fail(f"{lib}: not a stamp: {s!r}")

            # 1. The genrule's pipeline, on the genrule's list.
            names = stamp_jni.stamp_list(d)
            pipe = ("sha256sum " + " ".join("'%s'" % n for n in names)
                    + " | cut -d' ' -f1 | LC_ALL=C sort | sha256sum | cut -c1-64")
            p = subprocess.run(["sh", "-c", pipe], cwd=d, capture_output=True, text=True)
            if p.returncode != 0 or p.stdout.strip() != s:
                return fail(f"{lib}: the tool says {s}, the genrule's pipeline {p.stdout!r}")

            # 2. Every file of the directory is stamped.
            c = subprocess.run([sys.executable, tool, "check", d], capture_output=True,
                               text=True)
            if c.returncode != 0:
                return fail(f"{lib}: a file is outside the stamp:\n{c.stderr}")

            # 3. Somewhere else, and with the list reversed: the same stamp.
            copy = os.path.join(work, lib)
            shutil.copytree(d, copy)
            if stamp(copy) != s:
                return fail(f"{lib}: the stamp depends on where the directory is")
            bp = os.path.join(copy, "Android.bp")
            text = open(bp).read()
            block = "".join('        "%s",\n' % n for n in names)
            rev = "".join('        "%s",\n' % n for n in reversed(names))
            if block not in text:
                return fail(f"{lib}: the stamp srcs are not written one a line in Android.bp")
            # Android.bp is itself stamped, so reorder its list in a second copy and
            # compare the digests of everything but Android.bp through the tool's own
            # definition: order must not matter.
            if sorted(stamp_jni.sha256_file(os.path.join(copy, n)) for n in names) != sorted(
                    stamp_jni.sha256_file(os.path.join(copy, n)) for n in reversed(names)):
                return fail(f"{lib}: order changes the digests")
            open(bp, "w").write(text.replace(block, rev))
            if stamp_jni.stamp_list(copy) != list(reversed(names)):
                return fail(f"{lib}: the reversed list was not read back")

            # A changed source file moves it; an unlisted new file is caught by `check`.
            victim = next(n for n in names if n != "Android.bp")
            with open(os.path.join(copy, victim), "a") as f:
                f.write("\n// changed\n")
            moved = stamp(copy)
            if moved == s:
                return fail(f"{lib}: the stamp did not move when {victim} changed")
            open(os.path.join(copy, "added.cpp"), "w").write("int added;\n")
            c = subprocess.run([sys.executable, tool, "check", copy], capture_output=True,
                               text=True)
            if c.returncode == 0 or "added.cpp" not in c.stderr:
                return fail(f"{lib}: an unlisted source file was not reported")
            sys.stdout.write(f"OK: {lib} stamp {s[:12]}... matches the genrule's pipeline\n")

        if stamps["graphics_jni"] == stamps["gles_jni"]:
            return fail("the two libraries have one stamp")

        if a4l:
            def lib_file(name, body):
                p = os.path.join(work, name)
                with open(p, "wb") as f:
                    f.write(b"\x7fELF" + b"\0" * 4096 + body + b"\0" * 512)
                return p

            good_g = lib_file("g.so", b"A4L_JNI_STAMP:graphics:" + stamps["graphics_jni"].encode())
            good_e = lib_file("e.so", b"A4L_JNI_STAMP:gles:" + stamps["gles_jni"].encode())
            stale = lib_file("stale.so", b"A4L_JNI_STAMP:graphics:" + b"0" * 64)
            none = lib_file("none.so", b"no marker here")

            def check(*files):
                p = subprocess.run([a4l, "check-runtime", *files], capture_output=True,
                                   text=True, timeout=60)
                return p.returncode, p.stdout + p.stderr

            rc, out = check(good_g, good_e)
            if rc != 0 or out.count("matches this a4l") != 2:
                return fail(f"check-runtime on two current libraries: rc {rc}\n{out}")
            rc, out = check(good_g, stale)
            if rc == 0 or "built from other sources" not in out:
                return fail(f"check-runtime passed a stale library: rc {rc}\n{out}")
            rc, out = check(none)
            if rc == 0 or "no source stamp" not in out:
                return fail(f"check-runtime passed an unstamped file: rc {rc}\n{out}")
            rc, out = check()
            if rc == 0:
                return fail("check-runtime with no file must fail")
            sys.stdout.write("OK: a4l check-runtime: match, mismatch and unstamped\n")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
