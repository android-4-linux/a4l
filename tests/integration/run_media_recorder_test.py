# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/media_recorder/Main.java and
# tests/fixtures/media_player/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py; ISO/IEC 14496-12 for an MP4 file's boxes. No GPL-3.0
# sources.
#
# android.media.MediaRecorder: a voice message as Conversations records one, a pause, a length
# limit, each kind of file, and the exceptions Android throws for calls in the wrong order. a4l
# had none of its natives: the app's record button failed. What is recorded is silence, as for
# any app without the microphone's permission; the sound itself is in the unit tests.
#
# With "player", android.media.MediaPlayer: such a message played, paused, sought in and played
# again. a4l had none of its natives either, and the app's play button failed.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, FFmpeg, Weston with its kiosk
# shell, and a render node. Exits 77 (skip) where any of these is missing.
#
# Usage: run_media_recorder_test.py <a4l> <android.jar> [player]

import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.recorder"
SAYS = ["amplitude 0", "closed true", "released: IllegalStateException", "info 800 of it true",
        "stop after the limit: nothing", "format first: IllegalStateException",
        "start first: IllegalStateException", "stop first: IllegalStateException",
        "video: RuntimeException", "source twice: IllegalStateException",
        "no encoder: IllegalStateException", "no file: IOException", "done"]

PLAYER_SAYS = ["length true", "before: false 0", "paused true false", "sought true 700",
               "played true", "at the end: false true", "again true", "after a stop true",
               "reset: IllegalStateException", "released: IllegalStateException",
               "prepared true", "from the app's source true, the next true", "error -38",
               "start first: nothing true", "address: IOException", "not a sound: IOException",
               "done"]


def seconds(data):
    """An MP4 or 3GPP file's rate and length, from its 'mdhd' box; None without one."""
    at = data.find(b"mdhd")
    if data[4:8] != b"ftyp" or at < 0:
        return None
    rate, length = struct.unpack(">II", data[at + 16:at + 24])
    return rate, length / rate


def main() -> int:
    player = sys.argv[3:] == ["player"]
    if len(sys.argv) != 3 and not player:
        sys.stderr.write("usage: run_media_recorder_test.py <a4l> <android.jar> [player]\n")
        return 2
    acl, android_jar = sys.argv[1:3]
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

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-recorder-")
    weston = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, app = os.path.join(work, "cls"), os.path.join(work, "app")
        os.makedirs(cls)
        os.makedirs(app)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "media_player" if player else "media_recorder",
                          "Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", app]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                                permissions=["android.permission.RECORD_AUDIO"]))
        unaligned, apk = os.path.join(work, "u.apk"), os.path.join(work, "recorder.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1",
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True,
                           errors="replace", timeout=120)
        out = p.stdout + p.stderr
        if p.returncode == 77:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        own = [line.split("RECORDER: ", 1)[1].strip() for line in out.splitlines()
               if "RECORDER: " in line]

        def fail(why):
            sys.stderr.write(f"FAIL: {why}\nThe fixture's log:\n" + "\n".join(own)
                             + f"\n{out[-6000:]}\n")
            return 1

        if "built without FFmpeg" in out or "FFmpeg could not be loaded" in out:
            return skip("no FFmpeg")
        for want in PLAYER_SAYS if player else SAYS:
            if want not in own:
                return fail(f"no \"{want}\"")
        if player:
            sys.stdout.write("OK: MediaPlayer plays a recording as Android does\n")
            return 0
        made = {}
        for path in glob.glob(os.path.join(work, "data", "**", "files", "*"), recursive=True):
            with open(path, "rb") as fh:
                made[os.path.basename(path)] = fh.read()
        # The voice message is as long as it was recorded, without the pause; the limited one
        # as its limit. An encoder's delay and last step add up to 0.15 s at these rates.
        for name, rate, low, high in (("voice.m4a", 24000, 1.0, 2.2),
                                      ("limited.m4a", 44100, 0.45, 0.65),
                                      ("phone.3gp", 8000, 0.2, 1.5)):
            got = seconds(made.get(name, b""))
            if got is None or got[0] != rate or not low <= got[1] <= high:
                return fail(f"{name}: {got}, not {rate} Hz and {low} to {high} s")
        if made.get("plain.aac", b"")[:1] != b"\xff":
            return fail("plain.aac is not ADTS")
        if "opus: nothing" in own and made.get("voice.ogg", b"")[:4] != b"OggS":
            return fail("voice.ogg is not Ogg")
        sys.stdout.write("OK: MediaRecorder records files of the right kind and length, and "
                         "throws as Android does\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None and weston.poll() is None:
            weston.terminate()
            weston.wait(timeout=10)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
