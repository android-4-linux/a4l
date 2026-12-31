# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; libcamera's virtual pipeline handler (its virtual.yaml);
# tests/fixtures/camera_preview/Main.java. No GPL-3.0 sources.
#
# android.hardware.Camera's live picture. The camera is libcamera's simulated one, eight color bars
# that move left by a column a frame, on the front of the device: an app's bytes show them in
# order, and what is on screen is mirrored, as Android mirrors a front camera's preview. No real
# camera is opened: libcamera is told to look for no other kind.
#
#   view    640x480 on a TextureView, the bytes to a PreviewCallback. Its rows are not aligned for
#           an AMD GPU, so there each frame is copied into a buffer of the GPU's.
#   turned  1280x720 on a TextureView turned by 90 degrees, the bytes in the app's own buffers.
#   gl      a SurfaceTexture drawn in the app's GL through its matrix, as WebRTC does.
#   surface 640x480 on a SurfaceView. Its picture is a plane beside the window, not in the frame
#           read back: the presenter's count of the frames it put there is checked.
#   camera2 the same camera through android.hardware.camera2: preview, images, a photo.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a libcamera with the virtual
# pipeline, bubblewrap (libcamera reads that camera's description from /usr/share only), a render
# node, and /dev/udmabuf or /dev/dma_heap for the camera's buffers. It starts a headless Weston on
# its own socket unless ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any is missing.
#
# ACL_TEST_CAMERA_KEEP=<dir> keeps the run's log and last frame there.
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_texture_view_test import first, near, read_ppm, skip, start_weston

SKIP = 77
BARS = "WYCGMRBK"
COLORS = {"W": (255, 255, 255), "Y": (255, 255, 0), "C": (0, 255, 255), "G": (0, 255, 0),
          "M": (255, 0, 255), "R": (255, 0, 0), "B": (0, 0, 255), "K": (0, 0, 0)}
CAMERA = """"Virtual0":
  supported_formats:
  - width: 1280
    height: 720
    frame_rates:
    - 30
  - width: 640
    height: 480
    frame_rates:
    - 30
  test_pattern: "bars"
  model: "a4l test camera"
"""


def in_order(seen, mirrored):
    """Whether `seen` is the bars in order (or mirrored), starting anywhere and all there."""
    bars = BARS[::-1] if mirrored else BARS
    return len(seen) >= 8 and seen in bars * 3


def on_screen(path, turned):
    """The bars across the middle of the window, or down it when turned: the longest run of them,
    as the window's own bar may be one of their colors."""
    w, h, px = read_ppm(path)

    def at(i):
        o = (i * w + w // 2 if turned else h // 2 * w + i) * 3
        return tuple(px[o:o + 3])

    out, last, run = "", None, 0
    for i in range(h if turned else w):
        c = next((k for k, v in COLORS.items() if near(at(i), v, 45)), None)
        run = run + 1 if c == last else 1
        last = c
        if run == 6 and out[-1:] != (c or " "):
            out += c or " "
    return max(out.split(), key=len, default="")


def no_module(out: str) -> bool:
    """The build made a camera module, and a4l did not find or load it."""
    return " camera(s) from no module" in out and os.environ.get("ACL_TEST_CAMERA_MODULE") == "1"


def main() -> int:
    if len(sys.argv) != 4 or sys.argv[3] not in ("view", "turned", "gl", "surface", "photo",
                                                "camera2"):
        sys.stderr.write("usage: run_camera_preview_test.py <a4l> <android.jar> "
                         "view|turned|gl|surface|photo|camera2\n")
        return 2
    acl, android_jar, mode = sys.argv[1:]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    bwrap = shutil.which("bwrap")
    if bwrap is None or not os.path.isdir("/usr/share/libcamera"):
        return skip("no bubblewrap, or no libcamera installed in /usr")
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
    keep = os.environ.get("ACL_TEST_CAMERA_KEEP", "")
    work = tempfile.mkdtemp(prefix="a4l-camera-")
    weston = None
    try:
        # 1. The fixture APK.
        app = os.path.join(work, "app")
        os.makedirs(os.path.join(app, "assets"))
        with open(os.path.join(app, "assets/mode"), "w") as fh:
            fh.write(mode)
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls = os.path.join(work, "cls")
        os.makedirs(cls)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "camera2/Main.java" if mode == "camera2"
                          else "camera_preview/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", app]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.camerapreview",
                                launcher="com.acl.camerapreview.Main",
                                permissions=["android.permission.CAMERA"]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "camera-preview.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex",
             "assets/mode"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. The simulated camera's description, where libcamera looks for it.
        described = os.path.join(work, "virtual.yaml")
        with open(described, "w") as fh:
            fh.write(CAMERA)

        # 3. A compositor.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        frame = os.path.join(work, "frame.ppm")
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_GPU_DUMP=frame, ACL_VIDEO_DIAG="1",
                   ACL_ALLOW_DEVICES="camera",
                   LIBCAMERA_PIPELINES_MATCH_LIST="virtual",
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([bwrap, "--dev-bind", "/", "/", "--tmpfs", "/usr/share/libcamera",
                            "--ro-bind", described,
                            "/usr/share/libcamera/pipeline/virtual/virtual.yaml",
                            os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"],
                           env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if keep:
            os.makedirs(keep, exist_ok=True)
            with open(os.path.join(keep, f"camera-{mode}.log"), "w") as fh:
                fh.write(out)
            if os.path.exists(frame):
                shutil.copy(frame, os.path.join(keep, f"camera-{mode}.ppm"))

        def fail(why):
            sys.stderr.write(f"FAIL ({mode}): {why}\n{out[-6000:]}\n")
            return 1

        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "bwrap:" in out and "CAMERA" not in out:
            return skip("bubblewrap could not start", out[-2000:])
        if no_module(out):
            sys.stderr.write(f"FAIL: the camera module did not load\n{out[-4000:]}\n")
            return 1
        if " 0 camera(s) from" in out:
            return skip("no libcamera with a simulated camera", out[-2000:])
        if "no capture buffers" in out:
            return skip("no device to take the simulated camera's buffers from", out[-2000:])
        if "UnsatisfiedLinkError" in out:
            return fail("a native method is missing")
        if mode == "camera2":
            if ("CAMERA2: cameras 1 facing 0 level 2 orientation 0 texture true yuv true jpeg true"
                    not in out):
                return fail("the camera is not described as it is")
            if "CAMERA2: texture asks for 640x480 of 640x480\n" not in out:
                return fail("the size the app gave its texture is not found")
            notes = []
            for part in ("first", "again"):
                m = re.search(rf"CAMERA2: {part} completed (\d+) images (\d+) matched (\d+) "
                              r"updates (\d+) failed (\d+) 640x480 (\w*)", out)
                if not m:
                    return fail(f"no result for the {part} preview")
                done, images, matched, updates, failed = (int(m[i]) for i in range(1, 6))
                # 2.5 s at 30 frames a second; half is enough beside other tests.
                if min(done, updates) < 35 or images < 20 or matched != images or failed:
                    return fail(f"the {part} preview: {m[0]}")
                if not in_order(m[6], False):
                    return fail(f"the images show {m[6]}")
                notes.append(f"{done} captures, {images} images, {updates} pictures")
            m = re.search(r"CAMERA2: photo 1 plane 1280x720 exif 6 (\w*)", out)
            if not m or not in_order(m[1], False):
                return fail("no photo, or not of the bars")
            for line in ("ready true", "focused true", "session closed", "closed", "opened again",
                         "closed again"):
                if f"CAMERA2: {line}\n" not in out:
                    return fail(f"not seen: {line}")
            sys.stdout.write("OK (camera2): " + "; ".join(notes) + "; a photo\n")
            return 0
        if "CAMERA: open facing 1 preview false" not in out:
            return fail("the front camera was not opened")
        if mode == "photo":
            for turn, orientation in ((90, 6), (0, 1)):
                m = re.search(rf"CAMERA: photo {turn} (\S+) exif (\S+ \S+) after (.*)preview "
                              r"(\w+) bars (\w*) ms (\d+)", out)
                if not m:
                    return fail(f"no photo turned by {turn}")
                got = m.groups()[:4]
                if got != ("1280x720", f"{orientation} 1280", "shutter raw ", "false"):
                    return fail(f"the photo turned by {turn} is {got}")
                if not in_order(m[5], False):
                    return fail(f"the photo shows {m[5]}")
                notes_ms = m[6]
            if "CAMERA: photo refused" not in out:
                return fail("takePicture without a preview was not refused")
            sys.stdout.write(f"OK (photo): two JPEGs of 1280x720, the second in {notes_ms} ms\n")
            return 0
        notes = []
        for part in ("first", "again"):
            m = re.search(rf"CAMERA: {mode} {part} frames (\d+) wrong (\d+) updates (\d+) "
                          r"enabled (\w+) then (\w+) bars (\w*)", out)
            if not m:
                return fail(f"no result for the {part} preview")
            frames, wrong, updates = (int(m.group(i)) for i in (1, 2, 3))
            if (m.group(4), m.group(5)) != ("true", "false"):
                return fail("previewEnabled does not follow startPreview and stopPreview")
            # 2.5 s at 30 frames a second; half is enough beside other tests.
            if mode != "surface" and updates < 35:
                return fail(f"the picture changed {updates} times in the {part} preview")
            if mode != "gl" and (frames < 35 or wrong):
                return fail(f"{frames} frames of bytes, {wrong} of a wrong size, in the {part} "
                            "preview")
            if not in_order(m.group(6), mode == "gl"):
                return fail(f"the {'GL picture' if mode == 'gl' else 'bytes'} show {m.group(6)}")
            notes.append(f"{updates} pictures, {frames} frames of bytes")
        if "CAMERA: focus true" not in out or "CAMERA: released" not in out:
            return fail("autoFocus or release did not answer as Android's does")
        if mode == "surface":
            shown = [int(n) for n in re.findall(r"video plane: presented (\d+) frames", out)]
            if not shown or "video: a frame was not converted" in out:
                return fail("the frames did not reach the video plane")
            notes.append(f"at least {max(shown)} on the plane")
        elif mode != "gl":
            if not os.path.exists(frame):
                return skip("this build does not read rendered frames back (ACL_GPU_DUMP)",
                            out[-2000:])
            seen = on_screen(frame, mode == "turned")
            if not in_order(seen, True):
                return fail(f"the window shows {seen or 'none of the bars'}")
            notes.append(f"on screen {seen}")
        sys.stdout.write(f"OK ({mode}): " + "; ".join(notes) + "\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    except subprocess.TimeoutExpired as e:
        out = e.stdout or b""
        out = out.decode(errors="replace") if isinstance(out, bytes) else out
        sys.stderr.write(f"FAIL: timed out\n{out[-4000:]}\n")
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
