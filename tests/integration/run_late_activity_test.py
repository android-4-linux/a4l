# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/late_activity. No GPL-3.0 sources.
#
# The first Activity is not in the APK's classes.dex: the app's Application adds the dex file
# it is in, and its AppComponentFactory makes it. Facebook is built this way. a4l looked the
# class up before either had run, and ended with "class not found".
#
# And an Activity that nothing adds still ends the run, with its name in the error.
#
# Needs: a host ART build (ACL_ART_HOME) and the AOSP toolchain. Exits 77 (skip) where either
# is missing.
#
# Usage: run_late_activity_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
PACKAGE = "com.acl.late"
WANT = ["LATE: application",
        f"LATE: factory {PACKAGE}.Main action=android.intent.action.MAIN"
        f" component={PACKAGE}/.Main",
        "LATE: created in App",
        "LATE: resumed"]


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_late_activity_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-late-")
    weston = None
    try:
        # 1. The APK: the Application in classes.dex, the Activity in an asset.
        cls, app = os.path.join(work, "cls"), os.path.join(work, "app")
        os.makedirs(cls)
        os.makedirs(os.path.join(app, "assets"))
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls]
            + glob.glob(os.path.join(fixtures, "late_activity/*.java")))
        classes = glob.glob(os.path.join(cls, "**/*.class"), recursive=True)
        late = [c for c in classes if os.path.basename(c) == "Main.class"]
        for part, dex in ((late, "assets/late.dex"),
                          ([c for c in classes if c not in late], "classes.dex")):
            out = tempfile.mkdtemp(dir=work)
            run([d8, "--min-api", "28", "--lib", android_jar, "--classpath", cls, "--output",
                 out] + part)
            shutil.copy(os.path.join(out, "classes.dex"), os.path.join(app, dex))

        def make_apk(name, launcher):
            with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package=PACKAGE, launcher=launcher,
                                    application=f"{PACKAGE}.App",
                                    component_factory=f"{PACKAGE}.App$Factory"))
            unaligned, apk = os.path.join(work, "u-" + name), os.path.join(work, name)
            run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex",
                 "assets/late.dex"], cwd=app)
            run([zipalign, "-f", "4", unaligned, apk])
            return apk

        # 2. Run it, and one whose Activity is in neither dex file.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))

        def launch(apk):
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=env, capture_output=True, text=True,
                               timeout=120)
            return p.returncode, p.stdout + p.stderr

        rc, out = launch(make_apk("late.apk", f"{PACKAGE}.Main"))
        if rc == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        at = -1
        for want in WANT:
            found = out.find(want, at + 1)
            if found < 0:
                sys.stderr.write(f"FAIL: '{want}' missing or out of order\n{out[-4000:]}\n")
                return 1
            at = found
        if rc != 0:
            sys.stderr.write(f"FAIL: exit {rc}\n{out[-4000:]}\n")
            return 1

        rc, out = launch(make_apk("none.apk", f"{PACKAGE}.Nowhere"))
        if rc == 0 or f"{PACKAGE}.Nowhere" not in out or "LATE: resumed" in out:
            sys.stderr.write(f"FAIL: an Activity that is not there: exit {rc}\n{out[-4000:]}\n")
            return 1
        sys.stdout.write("OK: the first Activity is one the app itself adds\n")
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
    sys.exit(main())
