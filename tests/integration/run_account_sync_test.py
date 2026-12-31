# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/account_sync. No GPL-3.0 sources.
#
# An app's sync adapter, run when the app asks (ContentResolver.requestSync). The app is started
# twice on one data directory: it syncs an account of its own, by hand and automatically, has a
# sync wait and cancels it, and in the second run finds the settings it left.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain with aapt2 and framework-res.apk,
# a render node and Weston. Exits 77 (skip) where any is missing.
#
# Usage: run_account_sync_test.py <a4l> <android.jar>
import glob
import os
import shutil
import stat
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_account_sync_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = os.path.abspath(sys.argv[1]), sys.argv[2]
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
    aapt2 = os.path.join(home, "bin", "aapt2")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("aapt2", aapt2), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    fres = sorted(glob.glob(os.path.join(
        root, "out/target/product/*/system/framework/framework-res.apk")))
    if not fres:
        return skip("framework-res.apk not built")

    def run(cmd):
        subprocess.run(cmd, check=True, capture_output=True, text=True)

    fixture = os.path.join(src_root, "tests/fixtures/account_sync")
    work = tempfile.mkdtemp(prefix="a4l-sync-")
    weston = None
    try:
        cls, dexdir = (os.path.join(work, d) for d in ("cls", "dex"))
        for d in (cls, dexdir):
            os.makedirs(d)
        res, linked, apk = (os.path.join(work, n) for n in ("res.zip", "u.apk", "sync.apk"))
        run([aapt2, "compile", "--dir", os.path.join(fixture, "res"), "-o", res])
        run([aapt2, "link", "-o", linked, "--manifest",
             os.path.join(fixture, "AndroidManifest.xml"), "-I", fres[0], res])
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixture, "Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["zip", "-X", "-0", "-j", "-q", linked, os.path.join(dexdir, "classes.dex")])
        run([zipalign, "-f", "4", linked, apk])

        weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
        if weston is None:
            return skip(display)
        data = os.path.join(work, "data")
        env = {k: v for k, v in os.environ.items() if k != "ACL_APP_UID"}
        env.update(DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent", WAYLAND_DISPLAY=display,
                   ACL_RUN_TIMEOUT="90", ACL_BIN=acl, ACL_PRESENT_GPU="1", ACL_AUDIO="null",
                   XDG_CACHE_HOME=os.path.join(work, "cache"), XDG_DATA_HOME=data)
        for part in ("first", "again"):
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=dict(env, SYNC_PART=part), capture_output=True,
                               text=True, errors="replace", timeout=150)
            if p.returncode == SKIP:
                return skip("run-apk.sh (vendored framework not built)")
            out = "\n".join(ln for ln in (p.stdout + p.stderr).splitlines()
                            if "nTraverse" not in ln)
            said = [ln.split("SYNC: ", 1)[1].strip() for ln in out.splitlines() if "SYNC: " in ln]
            if said != [part + " ok"]:
                sys.stderr.write(f"FAIL: {part}: {said}\n{out[-6000:]}\n")
                return 1
        # It names accounts: for the app's user alone.
        files = glob.glob(os.path.join(data, "**", "a4l_sync.json"), recursive=True)
        if len(files) != 1 or stat.S_IMODE(os.stat(files[0]).st_mode) != 0o600:
            sys.stderr.write(f"FAIL: the settings file: {files}\n")
            return 1
        sys.stdout.write("OK: an app's sync adapter runs when the app asks, and its settings "
                         "are kept\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None and weston.poll() is None:
            weston.terminate()
            try:
                weston.wait(timeout=10)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
