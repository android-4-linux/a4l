# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/two_videos/Main.java; FFmpeg CLI for the
# clips; the Weston helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# Two videos in one window, of which one is shown. Each has a SurfaceView and a decoder, and both
# decoders go on rendering while the other's view is shown, as an app's do that keeps the next
# item's player ready. A window has one video plane, and it took the frames of any decoder: the
# pictures of both were shown in turn.
#
# The first video is red, the second green. The test starts a headless Weston with its kiosk
# shell, runs the fixture with --present and reads a run of screenshots while the first view is
# shown, then the second, then the first again. Every one must have that view's color.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, ffmpeg, a decoder for H.264,
# Weston with its kiosk shell and weston-screenshooter, and a render node. Exits 77 (skip) where
# any of these is missing.
#
# Usage: run_two_videos_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

from run_gl_surfaceview_test import H, W, first, shot, start_weston
from run_video_plane_test import skip

THEME_NO_TITLE_BAR = 0x01030006  # android.R.style.Theme_NoTitleBar
SHOTS = 12
COLORS = {"red": "0xC02020", "green": "0x20C020"}


def color(image):
    """The color in the middle of the video: by its strongest channel, since how exactly the
    compositor turns YUV into RGB is another test's matter (run_video_plane_test.py)."""
    if image is None:
        return "no screenshot"
    w, h, px = image
    if (w, h) != (W, H):
        return f"a screenshot of {w}x{h}"
    r, g, b = px[(H // 2 * w + W // 2) * 3:][:3]
    if r > 120 and g < 90 and b < 90:
        return "red"
    if g > 120 and r < 90 and b < 90:
        return "green"
    return f"{(r, g, b)}"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_two_videos_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg is None:
        return skip("ffmpeg CLI not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-twovideos-")
    weston = app = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        assets = os.path.join(appdir, "assets")
        os.makedirs(assets)
        for name, rgb in (("first", COLORS["red"]), ("second", COLORS["green"])):
            g = subprocess.run(
                [ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi",
                 "-i", f"color=c={rgb}:s=640x360:r=30:d=1", "-c:v", "libx264", "-pix_fmt",
                 "yuv420p", "-profile:v", "main", "-bf", "0", "-x264-params", "aud=1",
                 "-f", "h264", os.path.join(assets, f"{name}.h264")],
                capture_output=True, text=True)
            if g.returncode != 0:
                return skip("ffmpeg could not encode the clips", g.stderr)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "two_videos/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package="com.acl.twovideos", launcher="com.acl.twovideos.Main",
                activities=[("com.acl.twovideos.Main", THEME_NO_TITLE_BAR)]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "twovideos.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run(["zip", "-X", "-0", "-q", unaligned, "assets/first.h264", "assets/second.h264"],
            cwd=appdir)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"), EGL_PLATFORM="x11")
        env.pop("DISPLAY", None)
        app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                               errors="replace", start_new_session=True)
        lines = []

        def read():
            for line in app.stdout:
                lines.append(line)

        reader = threading.Thread(target=read, daemon=True)
        reader.start()

        def said(what, seconds):
            deadline = time.monotonic() + seconds
            while time.monotonic() < deadline:
                out = "".join(lines)
                if f"TWOVIDEOS: {what}" in out:
                    return True
                if "TWOVIDEOS: FAILED" in out or not reader.is_alive():
                    return False
                time.sleep(0.05)
            return False

        for what, seconds, want in (("first shown;", 50, "red"), ("second shown;", 15, "green"),
                                    ("first shown again;", 15, "red")):
            if not said(what, seconds):
                out = "".join(lines)
                if app.poll() == 77:
                    return skip("run-apk.sh (vendored framework not built)", out[-2000:])
                if "SKIP: no VAAPI" in out or "CodecDecoder::configure failed" in out:
                    return skip("no H.264 decoder", out[-2000:])
                sys.stderr.write(f"FAIL: the app did not say '{what}'\n{out[-6000:]}\n")
                return 1
            # The plane keeps the other view's last picture until the first of this one's.
            deadline = time.monotonic() + 3
            while color(shot(display, work)) != want and time.monotonic() < deadline:
                time.sleep(0.1)
            seen = []
            for _ in range(SHOTS):
                seen.append(color(shot(display, work)))
                time.sleep(0.05)
            if seen != [want] * SHOTS:
                sys.stderr.write(f"FAIL ({what.rstrip(';')}): the video is {want}, and the "
                                 f"screen showed {', '.join(seen)}\n"
                                 + "".join(lines)[-5000:] + "\n")
                return 1
        sys.stdout.write("OK: the video plane shows the decoder of the view that is shown, and "
                         "no other's frames\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for proc in (app, weston):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
