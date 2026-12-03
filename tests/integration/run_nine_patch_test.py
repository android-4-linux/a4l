# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/nine_patch/Main.java, the PNG format
# (ISO/IEC 15948) and the npTc chunk layout aapt writes (Res_png_9patch, AOSP
# libs/androidfw ResourceTypes.h, Apache-2.0). No GPL-3.0 sources.
#
# Nine-patches drawn the way Android draws them: one an app builds itself, as WhatsApp builds
# its chat bubbles (a chunk with its offset fields left 0), filtered where it stretches, on a
# canvas of another density, a chunk too short to be one, and a .9.png decoded with its npTc
# chunk. The .9.png also carries optical and outline insets (npLb, npOl), and is decoded
# through BitmapFactory as well, as is and scaled for density, with a plain PNG of the same
# picture beside it. The fixture draws each into a bitmap and reads the pixels back.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, and a render node. Exits 77
# (skip) where any is missing.
#
# Usage: run_nine_patch_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

from run_app_service_test import first, skip, start_weston

SKIP = 77
CASES = ["app-chunk", "filtered", "density", "too-short", "truncated", "decoded",
         "decoded-insets", "factory-asset", "factory-stream", "factory-density",
         "factory-plain", "factory-bounds"]
SIZE, DIV0, DIV1 = 30, 10, 20


def png_chunk(kind, data):
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))


def nine_png(nine=True):
    """The fixture's source picture as a compiled .9.png: RGBA pixels and an npTc chunk as
    aapt writes it, big-endian, with padding left 3, right 4, top 5, bottom 6; optical insets
    1, 2, 3, 4 and outline insets 5, 6, 7, 8 with radius 2.5 and alpha 128, which aapt2
    writes in the host's byte order. With nine=False, the same picture as a plain PNG."""
    red, black, white = b"\xff\x00\x00\xff", b"\x00\x00\x00\xff", b"\xff\xff\xff\xff"
    rows = b""
    for y in range(SIZE):
        rows += b"\x00"  # no filter
        for x in range(SIZE):
            frame = x < DIV0 or x >= DIV1 or y < DIV0 or y >= DIV1
            rows += red if frame else (black if x < (DIV0 + DIV1) // 2 else white)
    np_tc = struct.pack(">bbbb", 0, 2, 2, 9)
    np_tc += struct.pack(">II", 0, 0)            # xDivsOffset, yDivsOffset
    np_tc += struct.pack(">iiii", 3, 4, 5, 6)    # padding left, right, top, bottom
    np_tc += struct.pack(">I", 0)                # colorsOffset
    np_tc += struct.pack(">iiii", DIV0, DIV1, DIV0, DIV1)
    np_tc += struct.pack(">9I", *([1] * 9))      # Res_png_9patch::NO_COLOR
    np_ol = struct.pack("<iiiifi", 5, 6, 7, 8, 2.5, 128)
    np_lb = struct.pack("<iiii", 1, 2, 3, 4)
    patch = (png_chunk(b"npOl", np_ol) + png_chunk(b"npLb", np_lb) + png_chunk(b"npTc", np_tc)
             if nine else b"")
    return (b"\x89PNG\r\n\x1a\n"
            + png_chunk(b"IHDR", struct.pack(">IIBBBBB", SIZE, SIZE, 8, 6, 0, 0, 0))
            + patch
            + png_chunk(b"IDAT", zlib.compress(rows))
            + png_chunk(b"IEND", b""))


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_nine_patch_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-ninepatch-")
    weston = None
    try:
        # 1. The fixture APK, with the .9.png as an asset.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, os.path.join(app, "assets")):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "nine_patch/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "assets", "nine.9.png"), "wb") as fh:
            fh.write(nine_png())
        with open(os.path.join(app, "assets", "plain.png"), "wb") as fh:
            fh.write(nine_png(nine=False))
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.ninepatch",
                                launcher="com.acl.ninepatch.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "nine-patch.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex",
             "assets/nine.9.png", "assets/plain.png"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"],
                           env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "NP: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        failed = []
        for case in CASES:
            m = re.search(rf"NP: {case} (ok|FAIL .*)", out)
            if not m:
                failed.append(f"{case}: no report")
            elif m.group(1) != "ok":
                failed.append(f"{case}: {m.group(1)[5:]}")
        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        sys.stdout.write(f"OK: {len(CASES)} nine-patch cases drawn as Android draws them\n")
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
