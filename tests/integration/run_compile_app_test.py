#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/app_aot/Main.java. No GPL-3.0 sources.
#
# tools/compile-app.sh compiles an app for a machine that runs a4l from a staged runtime.
# Two halves:
#
#   1. Everywhere: it refuses a directory that is not a staged runtime, one with no boot image,
#      and a --location that is not a plain absolute path, and writes nothing.
#   2. Where a built AOSP tree is: a runtime is staged with a boot image for a path it is not
#      at. The fixture app is compiled for it and for an APK path that does not exist yet. An
#      APK with no profile exits 4. Then runtime, APK and code are moved to those paths, as
#      when they are copied to a board, and `a4l run --runtime` must run the app from that code
#      (-verbose:oat: GetBestOatFile ... executable=1). With another APK in its place ART must
#      leave the code alone, and the app must still run. SKIPs (exit 77) without a tree, or
#      where the tree's JNI libraries are not from this checkout's sources.
#
# It runs the app on this machine, so it compiles for this machine's instruction set; arm64
# differs in the --instruction-set alone.
#
# Usage: run_compile_app_test.py <a4l> <source_root> <android.jar>
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import zlib

from run_app_aot_test import BEST, make_fixture, profile_010

SKIP = 77


def fail(msg, out=""):
    sys.stderr.write(f"FAIL: {msg}\n{out[-4000:]}\n")
    return 1


def main():
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_compile_app_test.py <a4l> <source_root> <android.jar>\n")
        return 2
    acl, root, android_jar = (os.path.abspath(a) for a in sys.argv[1:])
    tool = os.path.join(root, "tools", "compile-app.sh")
    base = {k: v for k, v in os.environ.items() if k not in ("ACL_AOSP_ROOT", "ACL_ART_HOME")}
    base["ACL_BIN"] = acl

    def run(cmd, env=base):
        p = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=600)
        return p.returncode, p.stdout + p.stderr

    # Beside the build, not in /tmp: a staged runtime is several hundred MB.
    work = tempfile.mkdtemp(prefix="acl-compile-app-", dir=os.getcwd())
    try:
        # 1. Refusals.
        apk = os.path.join(work, "none.apk")
        open(apk, "wb").close()
        bare = os.path.join(work, "bare-rt")
        os.makedirs(bare)
        for manifest, loc, want in (
                (None, "/a/app.apk", "not a staged runtime"),
                ("arch=aarch64\nprefix=/x\n", "/a/app.apk", "boot.art"),
                ("arch=mips\nprefix=/x\n", "/a/app.apk", "unknown arch"),
                ("arch=aarch64\nprefix=/x\n", "a/app.apk", "must be absolute"),
                ("arch=aarch64\nprefix=/x\n", "/a/../app.apk", "plain path"),
                ("arch=aarch64\nprefix=/x\n", "/a/b:c/app.apk", "plain path"),
                ("arch=aarch64\nprefix=/x\n", "/a/app", "no extension")):
            if manifest is not None:
                with open(os.path.join(bare, "MANIFEST"), "w") as fh:
                    fh.write(manifest)
            rc, out = run([tool, apk, "--runtime", bare, "--location", loc])
            if rc == 0 or want not in out or os.path.exists(os.path.join(work, "oat")):
                return fail(f"--location {loc} with the manifest {manifest!r} must be refused "
                            f"with '{want}' and write nothing", out)
        sys.stdout.write("OK: what is not a runtime, has no boot image or is no plain path is "
                         "refused\n")

        # 2. A built tree.
        home = os.environ.get("ACL_ART_HOME", "")
        aosp = os.environ.get("ACL_AOSP_ROOT", "")
        if not aosp and home:
            aosp = os.path.join(home, "..", "..", "..")
        aosp = os.path.abspath(aosp) if aosp else ""
        home = home or os.path.join(aosp, "out", "host", "linux-x86")
        arch = platform.machine()
        if not aosp or arch != "x86_64" or not os.path.isfile(android_jar) \
                or not os.access(os.path.join(home, "bin", "dex2oat64"), os.X_OK):
            sys.stdout.write("SKIP: no built AOSP tree (ACL_AOSP_ROOT or ACL_ART_HOME)\n")
            return SKIP
        env = dict(base, ACL_AOSP_ROOT=aosp, ACL_ART_HOME=home)
        made = make_fixture(work, home, aosp, android_jar)
        if isinstance(made, str):
            if made.startswith("FAIL"):
                return fail("the fixture app did not build", made)
            sys.stdout.write(f"SKIP: {made}\n")
            return SKIP
        dex, make_apk = made
        good = make_apk("good.apk", profile_010(dex, zlib.crc32(dex)))
        plain = make_apk("plain.apk", None)

        target = os.path.join(work, "target")
        rt_at, app_at = os.path.join(target, "rt"), os.path.join(target, "app", "base.apk")
        staged = os.path.join(work, "staged")
        rc, out = run([os.path.join(root, "tools", "stage-runtime.sh"), "--arch", arch, "--out",
                       staged, "--prefix", rt_at, "--boot-image"], env)
        if rc != 0:
            if "Missing:" in out or "source stamp" in out or "other sources" in out:
                sys.stdout.write("SKIP: the tree cannot be staged from as it is:\n" + out[-1500:])
                return SKIP
            return fail("staging failed", out)

        out_dir = os.path.join(work, "out")
        cmd = [tool, good, "--runtime", staged, "--location", app_at, "--out", out_dir]
        rc, out = run([tool, plain] + cmd[2:], env)
        if rc != 4 or "no baseline profile" not in out:
            return fail(f"an APK with no profile exited {rc}, not 4", out)
        rc, out = run(cmd, env)
        made_files = sorted(os.listdir(os.path.join(out_dir, "oat", arch))) if rc == 0 else []
        if made_files != ["base.odex", "base.vdex"]:
            return fail(f"compile-app.sh exited {rc} and left {made_files}", out)

        # To where they were compiled for.
        os.makedirs(os.path.dirname(app_at))
        os.rename(staged, rt_at)
        shutil.copy(good, app_at)
        os.rename(os.path.join(out_dir, "oat"), os.path.join(target, "app", "oat"))
        odex = os.path.join(target, "app", "oat", arch, "base.odex")
        run_env = {k: v for k, v in base.items() if not k.startswith("ACL_")}
        run_env.update(ACL_RUN_TIMEOUT="60", ACL_ART_OPTS="-verbose:oat", ACL_KEYRING_PROMPT="0",
                       XDG_DATA_HOME=os.path.join(work, "data"),
                       XDG_CACHE_HOME=os.path.join(work, "cache"))

        def start():
            return run([acl, "run", app_at, f"--runtime={rt_at}", "--vm=art", "--verify=off",
                        "--main=com.acl.aot.Main"], run_env)

        rc, out = start()
        if "AOT: fib 6765" not in out or (odex, "1") not in BEST.findall(out):
            return fail(f"the app did not run from {odex}; ART chose {BEST.findall(out)}", out)

        # Whose zlib ART's libraries get. They name inflate and crc32 bare, and the system's
        # libz is in the process before them; ACL_ZLIB=runtime has a4l load the runtime's in
        # front (the default on arm64, not on x86_64). The loader's own record says which.
        ZLIB_LINE = "zlib is the runtime's"

        def zlib_of(mode):
            trace = os.path.join(work, "bind-" + (mode or "default"))
            os.makedirs(trace)
            env = dict(run_env, LD_DEBUG="bindings", LD_DEBUG_OUTPUT=os.path.join(trace, "b"))
            if mode:
                env["ACL_ZLIB"] = mode
            rc, out = run([acl, "run", app_at, f"--runtime={rt_at}", "--vm=art", "--verify=off",
                           "--main=com.acl.aot.Main"], env)
            to = set()
            for name in os.listdir(trace):
                with open(os.path.join(trace, name), errors="replace") as fh:
                    for line in fh:
                        m = re.search(r"binding file \S*/libopenjdk\.so \[0\] to (\S+) \[0\]: "
                                      r"normal symbol `inflate'", line)
                        if m:
                            to.add(os.path.basename(m.group(1)))
            shutil.rmtree(trace, ignore_errors=True)
            return out, to

        out, to = zlib_of("runtime")
        if "AOT: fib 6765" not in out or ZLIB_LINE not in out or to != {"libz-host.so"}:
            return fail(f"ACL_ZLIB=runtime: libopenjdk's inflate is from {sorted(to)}", out)
        out, to = zlib_of("system")
        if "AOT: fib 6765" not in out or ZLIB_LINE in out or "libz-host.so" in to or not to:
            return fail(f"ACL_ZLIB=system: libopenjdk's inflate is from {sorted(to)}", out)
        out, to = zlib_of("")
        want = {"libz-host.so"} if arch == "aarch64" else to - {"libz-host.so"}
        if "AOT: fib 6765" not in out or to != want or not to:
            return fail(f"with ACL_ZLIB unset on {arch}: libopenjdk's inflate is from "
                        f"{sorted(to)}", out)

        # Another APK at the same path: the dex file's checksum is another.
        with open(os.path.join(root, "tests/fixtures/app_aot/Main.java")) as fh:
            text = fh.read()
        changed = os.path.join(work, "changed")
        os.makedirs(changed)
        other = make_fixture(changed, home, aosp, android_jar, text.replace("AOT: fib", "AOT: new"))
        if isinstance(other, str):
            return fail("the changed fixture did not build", other)
        shutil.copy(other[1]("other.apk", None), app_at)
        rc, out = start()
        if "AOT: new 6765" not in out or (odex, "1") in BEST.findall(out):
            return fail(f"with another APK in place ART chose {BEST.findall(out)}", out)

        sys.stdout.write("OK: compiled for a runtime and an APK at other paths; moved there, the "
                         "app ran from that code; another APK in its place ran without it; "
                         "zlib from the runtime or the system as asked\n")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
