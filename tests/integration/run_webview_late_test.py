# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/webview_late/Main.java. No GPL-3.0
# sources.
#
# A WebView made after the app is up. The fixture has no native code of its own and makes its
# first WebView 500 ms after its window is shown, so everything Chromium needs from a4l's
# native side comes up late: the bionic runtime, GL, the NDK looper the main thread's tasks
# are posted to, and native system properties. It loads a page from a string and expects
# onPageFinished and a console message from the page's script; then it looks up, through the
# Activity's Resources, the drawable Chromium decodes for a video with no poster. The fixture
# logs "WEBVIEW:" lines and "WEBVIEW: PASS" at the end.
#
# The page is not checked for what it draws, only for how: the app sets no layer on its
# WebView, and a4l must draw it through a software layer. Through a4l's hardware path the AOSP
# prebuilt WebView loads and runs a page but draws nothing.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a WebView APK (ACL_WEBVIEW_APK, or
# the AOSP prebuilt under external/chromium-webview), a render node and a Wayland compositor.
# It starts a headless Weston on its own socket unless ACL_TEST_WAYLAND_DISPLAY names one.
# Exits 77 (skip) where any of these is missing.
#
# Usage: run_webview_late_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

SKIP = 77

PACKAGE = "com.acl.wvlate"

CHECKS = [
    "WEBVIEW: page finished",
    "WEBVIEW: script ran",
    "WEBVIEW: app's webview drawn in software=true",
    "WEBVIEW: webview package's code is the one that runs=true",
    "WEBVIEW: toolbar arrow=true",
    "WEBVIEW: activity resources hold the WebView's=true",
    "WEBVIEW: default poster decoded=true",
    "WEBVIEW: PASS",
]


def first(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def skip(why, out=""):
    sys.stdout.write(f"SKIP: {why}\n{out}")
    return SKIP


def start_weston(runtime_dir, log_path):
    """A headless Weston on a private socket. Returns (process, socket name) or (None, reason)."""
    name = f"a4l-webview-test-{os.getpid()}"
    for exe in ("/usr/bin/weston", shutil.which("weston")):
        if not exe or not os.access(exe, os.X_OK):
            continue
        env = {k: v for k, v in os.environ.items() if k != "WAYLAND_DISPLAY"}
        with open(log_path, "wb") as log:
            proc = subprocess.Popen(
                [exe, "--backend=headless", "--renderer=gl", f"--socket={name}",
                 "--idle-time=0"],
                env=env, stdout=log, stderr=log, start_new_session=True)
        for _ in range(50):
            if os.path.exists(os.path.join(runtime_dir, name)):
                return proc, name
            if proc.poll() is not None:
                break
            time.sleep(0.1)
        proc.kill()
    return None, "no headless Weston could be started"


def installed_webview(webview, home_dir, engine, work, zipalign, run):
    """`webview` as an install puts it in `home_dir`, signed by Google, its engine stored."""
    os.makedirs(home_dir)
    loose = os.path.join(work, "loose.apk")
    with zipfile.ZipFile(webview) as src, zipfile.ZipFile(loose, "w") as dst:
        for i in src.infolist():
            if i.filename.startswith("lib/") and i.filename != engine:
                continue
            data = src.read(i.filename)
            dst.writestr(i.filename, data, zipfile.ZIP_STORED if i.filename == engine
                         else i.compress_type)
    base = os.path.join(home_dir, "base.apk")
    run([zipalign, "-p", "4", loose, base])
    os.remove(loose)
    with open(os.path.join(home_dir, "package.properties"), "w", encoding="ascii") as fh:
        fh.write("signer=6faf3c4140407473400934d117815a21af1cfefc5c0bee61c858bc3d72ba6fe5\n")
    return base


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_webview_late_test.py <a4l> <android.jar>\n")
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
    webview = os.environ.get("ACL_WEBVIEW_APK", "") or os.path.join(
        root, "external/chromium-webview/prebuilt/x86_64/webview.apk")
    if not os.path.isfile(webview):
        return skip("no WebView APK")
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    aapt2 = os.path.join(root, "prebuilts/sdk/tools/linux/bin/aapt2")
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac), ("aapt2", aapt2)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def badging(path):
        said = subprocess.run([aapt2, "dump", "badging", path], check=True,
                              capture_output=True, text=True).stdout
        return re.match(r"package: name='([^']*)' versionCode='([^']*)' versionName='([^']*)'",
                        said).groups()

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-webview-")
    weston = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "webview_late/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "webview-late.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        # Google's WebView as the Play Store installs it, here AOSP's own under that name:
        # its engine is stored, on a page. The one a4l is given is an older one.
        package, code, version = badging(webview)
        packages = os.path.join(work, "packages")
        home_dir = os.path.join(packages, "com.google.android.webview", code)
        older = os.path.join(work, "older.apk")
        engine = "lib/x86_64/libwebviewchromium.so"
        installed = installed_webview(webview, home_dir, engine, work, zipalign, run)
        with zipfile.ZipFile(older, "w") as z:
            z.writestr("AndroidManifest.xml", build_axml(utf8=True, package="com.android.webview",
                                                         launcher="none.Main"))
            z.writestr(engine, b"")

        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_WEBVIEW_APK=webview,
                   ACL_PACKAGES_DIR=os.path.join(work, "none"),
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        # What would change which path the WebView takes.
        for name in ("ACL_GL_FORWARD", "ACL_WEBVIEW_VULKAN", "ACL_WEBVIEW_ARGS"):
            env.pop(name, None)
        said = f"webview package {package} {version} {code} asked {version}\n"
        inside = f"acl WebView: loading {installed}!/{engine}\n"
        # The one given; the installed one, which is newer than the older one given.
        for case, extra, checks, absent in (
                # Signed; the installed one was packed again, which leaves it without.
                ("given", {}, [said, "WEBVIEW: webview package has signers=true"],
                 "WebView: the installed one"),
                ("installed", {"ACL_WEBVIEW_APK": older, "ACL_PACKAGES_DIR": packages},
                 [said, inside], "\0"),
                # Updated once the app runs: the engine is the new version's.
                ("updated", {"ACL_WEBVIEW_APK": older, "ACL_PACKAGES_DIR": packages,
                             "ACL_WVLATE_UPDATE": f"{home_dir}:{home_dir}0"},
                 [said, "WEBVIEW: updated=true", inside.replace(home_dir, home_dir + "0")],
                 inside)):
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                                "--present"], env=dict(env, **extra), capture_output=True,
                               text=True, timeout=240)
            out = p.stdout + p.stderr
            if p.returncode == SKIP:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            story = "\n".join(ln for ln in out.splitlines()
                              if "WEBVIEW: " in ln or "WebView" in ln or "Fatal signal" in ln)
            wrong = [c for c in [*CHECKS, *checks] if c not in out]
            if "WEBVIEW: FAIL" in out or wrong or absent in out:
                sys.stderr.write(f"FAIL: {case}: missing {wrong}\n{story}\n{out[-4000:]}\n")
                return 1
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None:
            # SIGTERM, so Weston removes its socket and lock file.
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)
    sys.stdout.write("PASS\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
