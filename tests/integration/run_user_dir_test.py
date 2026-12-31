# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/user_dir. No GPL-3.0 sources.
#
# An app's directory is /, as on Android, and not the one a4l was started in: `user.dir`, and
# the paths File makes of relative names. Nordic's DFU library finds the files of a firmware
# zip by such paths, and found none: SRAM AXS could not update a derailleur.
#
# a4l is started in another directory, with a relative path to the APK, which has to go on
# meaning that directory.
#
# Needs a host ART build (ACL_ART_HOME) and the AOSP toolchain; SKIPs (77) otherwise.
#
# Usage: run_user_dir_test.py <a4l> <source_root>
import glob
import os
import subprocess
import sys
import tempfile

SKIP = 77

CHECKS = [
    "USERDIR: / /a/b /\n",
    "USERDIR: names manifest.json app/image.bin\n",
]


def first_executable(*pats):
    for pat in pats:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_user_dir_test.py <acl> <src_root>\n")
        return 2
    acl, src_root = sys.argv[1], sys.argv[2]

    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        sys.stdout.write("SKIP: ACL_ART_HOME not set (host ART build required)\n")
        return SKIP
    root = os.path.abspath(os.path.join(home, "..", "..", ".."))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first_executable(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first_executable(
        os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
        os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            sys.stdout.write(f"SKIP: {name} not found under {root}\n")
            return SKIP

    def run(cmd):
        subprocess.run(cmd, check=True, capture_output=True, text=True)

    work = tempfile.mkdtemp(prefix="a4l-userdir-")
    try:
        app_java = os.path.join(src_root, "tests/fixtures/user_dir/Main.java")
        app_cls = os.path.join(work, "cls")
        os.makedirs(app_cls)
        run([javac, "--release", "8", "-d", app_cls, app_java])
        app_dex = os.path.join(work, "dex")
        os.makedirs(app_dex)
        run([d8, "--min-api", "24", "--output", app_dex]
            + glob.glob(os.path.join(app_cls, "**/*.class"), recursive=True))
        unaligned = os.path.join(work, "unaligned.apk")
        apk = os.path.join(work, "userdir.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned, os.path.join(app_dex, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        env = dict(os.environ)
        # Keep this run's caches inside the sandbox: meson runs tests in parallel, and several
        # exercise `a4l run`, so a shared ~/.cache/a4l makes them race each other.
        env["XDG_CACHE_HOME"] = os.path.join(work, "cache")
        p = subprocess.run([os.path.abspath(acl), "run", "userdir.apk", "--vm=art",
                            "--main=com.acl.userdir.Main"],
                           cwd=work, env=env, capture_output=True, text=True, timeout=60)
        out = p.stdout + p.stderr
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: fixture build step failed: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        subprocess.run(["rm", "-rf", work], check=False)

    ok = p.returncode == 0
    if not ok:
        sys.stderr.write(f"FAIL: acl run --vm=art exit {p.returncode}\n")
    for c in CHECKS:
        if c not in out:
            sys.stderr.write(f"FAIL: missing '{c}'\n")
            ok = False
    if not ok:
        sys.stderr.write("--- captured output ---\n" + out + "\n")
        return 1
    sys.stdout.write("OK: an app started elsewhere has / for its directory\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
