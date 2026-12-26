# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/app_prefs/Main.java. No GPL-3.0
# sources.
#
# An app's SharedPreferences, and the browser a4l reports. a4l kept the stores in
# $java.io.tmpdir/acl-prefs-<pkg>, in the app's cache, with one cache per context, so an
# Activity and the Application could hold two stores for one file. It had no
# deleteSharedPreferences, which Nest calls in Application.onCreate, and it answered a web link
# with no IntentFilter, which AppAuth reads, and with a package it then could not look up, so
# AppAuth dropped it. The harness puts a store where a4l used to keep
# them; the fixture checks it was moved, and checks the rest (see the fixture).
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_app_prefs_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
SAMPLES = ("moved", "shared", "written", "deleted", "separator", "browser",
           "browserpkg", "appcontext", "classifier", "storage")
PKG = "com.acl.prefs"
STORE = """<?xml version='1.0' encoding='utf-8' standalone='yes' ?>
<map>
    <string name="k">from-tmp</string>
</map>
"""


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_app_prefs_test.py <a4l> <android.jar>\n")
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

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-prefs-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "app_prefs/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PKG,
                                launcher=PKG + ".Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "prefs.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        # Where a4l used to keep the stores: java.io.tmpdir, which a4l sets to the app's cache
        # root. The fixture logs the one it sees; the test checks they agree. The roots are
        # made 0700, as a4l makes them, or the launcher refuses the cache.
        cache_root = os.path.join(work, "cache", "a4l", PKG)
        os.makedirs(cache_root, mode=0o700)
        os.chmod(os.path.dirname(cache_root), 0o700)
        old = os.path.join(cache_root, "acl-prefs-" + PKG)
        os.makedirs(old)
        with open(os.path.join(old, "moved.xml"), "w") as fh:
            fh.write(STORE)
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="20", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        seen = re.search(r"PREFS: tmpdir (\S+)", out)
        if seen and seen.group(1).rstrip("/") != cache_root:
            sys.stderr.write(f"FAIL: the app's java.io.tmpdir is {seen.group(1)}, "
                             f"not {cache_root}\n")
            return 1
        if "PREFS: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        failed = [line for line in re.findall(r"PREFS: (\S+ FAIL.*)", out)]
        missing = [n for n in SAMPLES if f"PREFS: {n} ok" not in out
                   and not any(f.startswith(n + " ") for f in failed)]
        failed += [f"{n}: not logged" for n in missing]
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        # The data directory was new, so the app has two storages.
        if "PREFS: storages 2, kept null" not in out:
            sys.stderr.write("FAIL: a new app does not have two storages\n")
            return 1

        # 3. An app whose data is from before a4l had the second storage: one directory, until
        # the script gives it two, and then both have what was there.
        def again(want):
            q = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, capture_output=True, text=True,
                               timeout=180)
            said = [ln[ln.index("PREFS: "):] for ln in (q.stdout + q.stderr).splitlines()
                    if "PREFS: storage" in ln]
            if said != [want, "PREFS: storage ok"]:
                sys.stderr.write(f"FAIL: want '{want}' and ok, got {said}\n")
                return False
            return True

        split = [os.path.join(src_root, "tools/split-app-storage.sh"), PKG]
        data = os.path.join(work, "data", "a4l", PKG)
        shutil.rmtree(data)
        os.makedirs(os.path.join(data, "files"), mode=0o700)
        with open(os.path.join(data, "files", "old"), "w") as fh:
            fh.write("old")
        if not again("PREFS: storages 1, kept null"):
            return 1
        with open(os.path.join(data, "files", "old")):
            q = subprocess.run(split, env=env, capture_output=True, text=True)
        if q.returncode == 0 or "is running" not in q.stderr:
            sys.stderr.write(f"FAIL: split while a file is open: {q}\n")
            return 1
        run(split, env=env)
        de = os.path.join(data, "user_de")
        if (not os.path.isfile(os.path.join(de, "files", "old"))
                or not os.path.isfile(os.path.join(data, "files", "old"))
                or os.path.exists(os.path.join(de, "android_id"))
                or os.stat(de).st_mode & 0o77
                or [n for n in os.listdir(data) if n.startswith("user_de.")]):
            sys.stderr.write(f"FAIL: after the split: {os.listdir(data)} {os.listdir(de)}\n")
            return 1
        if not again("PREFS: storages 2, kept yes"):
            return 1
        sys.stdout.write("OK: stores in shared_prefs, one per file, moved from the old place, "
                         "deleted; a web link resolves to a browser's filter and package; two "
                         "storages for a new app, one for an old app until it is split\n")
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
