# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/statfs_data/Main.java as the app. The
# .xapk layout (manifest.json with split_apks of file and id, the base named <package>.apk) is
# APKPure's, as its bundles carry it. No GPL-3.0 sources.
#
# tools/run-apk.sh on an .xapk whose base is not named base.apk. APKPure names it after the
# package and lists each split in manifest.json; run-apk.sh found no base.apk and gave up. The
# bundle here holds the statfs fixture as com.acl.statfs.apk, and its manifest.json also lists
# entries a downloaded file could carry that must not be used as file names: a path that
# leaves the bundle, an id with a '/', and a file that is not there. The app must run.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_xapk_bundle_test.py <a4l> <android.jar>
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_xapk_bundle_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-xapk-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "statfs_data/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.statfs",
                                launcher="com.acl.statfs.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "statfs.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. The .xapk: the APK under its package's name, and a manifest.json naming it.
        bundle_dir = os.path.join(work, "bundle")
        os.makedirs(bundle_dir)
        shutil.copy(apk, os.path.join(bundle_dir, "com.acl.statfs.apk"))
        manifest = {
            "xapk_version": 2,
            "package_name": "com.acl.statfs",
            "split_apks": [
                {"file": "../escape.apk", "id": "base"},
                {"file": "com.acl.statfs.apk", "id": "../base"},
                {"file": "config.hdpi.apk", "id": "config.hdpi"},
                {"file": "com.acl.statfs.apk", "id": "base"},
            ],
        }
        with open(os.path.join(bundle_dir, "manifest.json"), "w", encoding="utf-8") as fh:
            json.dump(manifest, fh)
        xapk = os.path.join(work, "statfs.xapk")
        run(["zip", "-X", "-q", xapk, "com.acl.statfs.apk", "manifest.json"], cwd=bundle_dir)

        # 3. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="20", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), xapk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP and "app-bundle" in out:
            # run-apk.sh skips a bundle it cannot read: here that is the fault under test.
            sys.stderr.write(f"FAIL: run-apk.sh refused the bundle\n{out[-2000:]}\n")
            return 1
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        problems = []
        if "run-apk: app-bundle -> base" not in out:
            problems.append("run-apk.sh did not take the bundle's base")
        if "STATFS: done" not in out:
            problems.append("the app did not run to its end")
        if problems:
            sys.stderr.write("FAIL: " + "; ".join(problems) + f"\n{out[-5000:]}\n")
            return 1
        sys.stdout.write("OK: an .xapk with its base named after the package runs; the "
                         "manifest entries that are not plain names are passed over\n")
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
