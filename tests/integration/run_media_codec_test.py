# SPDX-License-Identifier: Apache-2.0
# Provenance: original test harness; FFmpeg CLI (fixture clip + Annex-B extraction); the MediaCodec
# decode fixture (tests/fixtures/media_codec/Main.java). Runs through tools/run-apk.sh (the real
# vendored framework is needed for MediaCodec/ImageReader). No GPL-3.0 sources.
#
# End-to-end proof of a4l's android.media.MediaCodec native underside ([[flutter-texture-bridge]] M5):
# a real MediaCodec (createDecoderByType -> configure(Surface) -> queueInputBuffer -> dequeueOutput ->
# releaseOutputBuffer(render)) decodes H.264 via a4l's zero-copy VAAPI CodecDecoder straight into an
# ImageReader Surface, and the frame is acquired back. This is the decode path video_player_android
# drives (media3/ExoPlayer -> MediaCodec). SKIPs (exit 77) without ffmpeg, VAAPI/GL, the AOSP
# toolchain, or the vendored framework.
import glob
import os
import shutil
import subprocess
import sys
import tempfile

SKIP = 77

# Two run modes off the same classes.dex: synchronous (Main) and asynchronous setCallback (MainAsync).
SYNC_CHECKS = [
    # MediaMetadataRetriever on a file path, then on an asset inside the APK (an offset and a
    # length into a larger file) whose track is rotated, then on a file that is not there.
    "MC retriever: file 320x240 duration=1000 rotation=0 mime=video/mp4 codec=video/avc"
    " video=yes audio=null frames=10 picture=null",
    "MC retriever: asset 320x240 duration=1000 rotation=270",
    "MC retriever: missing file refused=true",
    "MC decode: findDecoderForFormat=acl.h264.decoder",  # MediaCodecList discovery (ExoPlayer's gate)
    "native_start: decoder up",              # MediaCodec.start -> CodecDecoder configured
    "MC decode: output format 320x240",      # INFO_OUTPUT_FORMAT_CHANGED -> getOutputFormat (ExoPlayer path)
    "MC decode: frame in ImageReader 320x240",  # a decoded frame reached the consumer via queue_imported
    # Every picture comes back from a client that fills each buffer before it reads a frame. The
    # ones the decoder had no room for were dropped: YouTube's video stopped at its second frame.
    # Then the stream's end: without it a player waits at the last picture.
    "MC decode: fed ahead, pictures=10 frames=10 times=10 ended=true",
    "MC decode: PASS",
]
ASYNC_CHECKS = [
    "native_start: decoder up (ASYNC)",      # setCallback -> async driver thread
    "ASYNC: onOutputFormatChanged 320x240",  # the driver delivered CB_OUTPUT_FORMAT_CHANGE
    "ASYNC: frame in ImageReader 320x240",   # onOutputBufferAvailable -> releaseOutputBuffer(render)
    "ASYNC: played twice, frames 10/10 10/10\n",  # every picture, then the end, across a flush
    "ASYNC test: PASS",
]
# The same app on a stream cropped on every side: a 352x272 picture coded,
# cropped 16 from each edge, so the picture is 320x240 at 16,16. The output
# format announces the buffer a4l hands out, which reaches the picture's
# bottom right corner (336x256), and the picture as the crop keys; the image
# is the picture's size.
CROPPED_SYNC_CHECKS = [
    "MC decode: output format 336x256 crop 16,16,335,255",
    "MC decode: frame in ImageReader 320x240",
    "MC decode: PASS",
]
CROPPED_ASYNC_CHECKS = [
    "ASYNC: onOutputFormatChanged 336x256 crop 16,16,335,255",
    "ASYNC: frame in ImageReader 320x240",
    "ASYNC test: PASS",
]


def first(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_media_codec_test.py <acl> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        sys.stdout.write("SKIP: ACL_ART_HOME not set\n"); return SKIP
    if not android_jar or not os.path.isfile(android_jar):
        sys.stdout.write("SKIP: no staged android.jar\n"); return SKIP
    ffmpeg = shutil.which("ffmpeg")
    if ffmpeg is None:
        sys.stdout.write("SKIP: ffmpeg CLI not found\n"); return SKIP
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            sys.stdout.write(f"SKIP: {name} not found\n"); return SKIP

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="acl-mc-")
    try:
        # 1. a solid clip -> raw Annex-B H.264 elementary stream (the fixture asset). No B-frames:
        # the fixture times its pictures in the order it sends them.
        clip = os.path.join(work, "solid.mp4")
        g = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi",
                            "-i", "color=c=0x40A060:s=320x240:d=1:r=10", "-c:v", "libx264", "-bf", "0",
                            "-pix_fmt", "yuv420p", "-profile:v", "main", clip], capture_output=True, text=True)
        if g.returncode != 0:
            sys.stdout.write("SKIP: ffmpeg could not encode the fixture\n"); return SKIP
        app = os.path.join(work, "app")
        os.makedirs(os.path.join(app, "assets"))
        run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", clip, "-c:v", "copy",
             "-bsf:v", "h264_mp4toannexb", "-f", "h264", os.path.join(app, "assets/raw.h264")])
        # The clip itself, and a copy whose track header asks for a rotation, for
        # MediaMetadataRetriever. FFmpeg's display_rotation is counterclockwise: 90 there is
        # 270 as Android counts it.
        shutil.copyfile(clip, os.path.join(app, "assets/clip.mp4"))
        run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-display_rotation", "90",
             "-i", clip, "-c", "copy", os.path.join(app, "assets/turned.mp4")])
        cropped = os.path.join(work, "cropped.h264")
        run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi",
             "-i", "color=c=0x40A060:s=352x272:d=1:r=10", "-c:v", "libx264",
             "-pix_fmt", "yuv420p", "-profile:v", "main",
             "-bsf:v", "h264_metadata=crop_left=16:crop_right=16:crop_top=16:crop_bottom=16",
             "-f", "h264", cropped])

        # 2. Main.java + MainAsync.java -> one classes.dex (same package).
        cls = os.path.join(work, "cls"); os.makedirs(cls)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "media_codec/Main.java"),
             os.path.join(fixtures, "media_codec/MainAsync.java")])
        dexdir = os.path.join(work, "dex"); os.makedirs(dexdir)
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])

        # 3. assemble + run one APK per launcher (sync Main, async MainAsync) off the same dex+asset.
        def build_and_run(launcher, tag):
            with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
                fh.write(build_axml(utf8=True, package="com.acl.mctest", launcher=launcher))
            unaligned = os.path.join(work, f"u-{tag}.apk"); apk = os.path.join(work, f"mc-{tag}.apk")
            run(["zip", "-X", "-0", "-j", "-q", unaligned,
                 os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
            run(["zip", "-X", "-0", "-q", unaligned, "assets/raw.h264", "assets/clip.mp4",
                 "assets/turned.mp4"], cwd=app)
            run([zipalign, "-f", "4", unaligned, apk])
            # ACL_BIN: the a4l this test was given, not whatever is under <repo>/build.
            env = dict(os.environ, ACL_BIN=acl,
                       XDG_CACHE_HOME=os.path.join(work, f"cache-{tag}"))
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk],
                               env=env, capture_output=True, text=True, timeout=300)
            return p.returncode, p.stdout + p.stderr

        asset = os.path.join(app, "assets/raw.h264")
        runs = [("com.acl.mctest.Main", "sync", SYNC_CHECKS, None),
                ("com.acl.mctest.MainAsync", "async", ASYNC_CHECKS, None),
                ("com.acl.mctest.Main", "sync-cropped", CROPPED_SYNC_CHECKS, cropped),
                ("com.acl.mctest.MainAsync", "async-cropped", CROPPED_ASYNC_CHECKS, cropped)]
        out = ""
        for launcher, tag, checks, clip_for_run in runs:
            if clip_for_run is not None:
                shutil.copyfile(clip_for_run, asset)
            rc, o = build_and_run(launcher, tag)
            out += f"=== {tag} ===\n" + o
            if rc == SKIP:
                sys.stdout.write("SKIP: run-apk.sh (vendored framework not built)\n" + out); return SKIP
            if "SKIP: no VAAPI" in o or "CodecDecoder::configure failed" in o:
                sys.stdout.write("SKIP: no VAAPI for zero-copy decode\n" + out); return SKIP
            if rc != 0:
                sys.stderr.write(f"FAIL: {tag} run exit {rc}\n" + out); return 1
            for c in checks:
                if c not in o:
                    sys.stderr.write(f"FAIL: {tag} missing '{c}'\n" + out); return 1
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n"); return 1
    finally:
        shutil.rmtree(work, ignore_errors=True)

    sys.stdout.write("OK: MediaCodecList discovered acl.h264.decoder; MediaCodec decoded H.264 into an "
                     "ImageReader Surface zero-copy in BOTH synchronous and asynchronous (setCallback) "
                     "modes — the ExoPlayer path\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
