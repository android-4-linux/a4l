# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/gpu_stats/Main.java, and the PPM format
# of a4l's own frame dump (ACL_GPU_DUMP). No GPL-3.0 sources.
#
# What ACL_FRAME_STATS reports, and the savings it measures. The fixture redraws a view every
# frame with an immutable bitmap, a mutable one repainted each frame, five mutable ones drawn
# unchanged until each is written once near the end, and a gradient, a rounded rect and text.
# The test runs it with a fresh GPU program cache, again with that cache, over a damaged
# cache, and with a cache directory that cannot be made, and checks:
#   - only the draws of the bitmap repainted each frame copy pixels (an immutable bitmap's
#     are shared, and an unchanged mutable one's copy is kept);
#   - the last frame shows the immutable bitmap green, the repainted one blue (its latest),
#     and each of the five in the color it was last written, whichever way it was written
#     (a Canvas, eraseColor, setPixels, setPixel, copyPixelsFromBuffer);
#   - the first run compiles programs and keeps them, and stops compiling and saving once
#     its frames repeat; the second loads them and compiles fewer; a damaged cache, or none,
#     costs a compile and nothing else;
#   - ACL_GPU_DUMP alone says that it dumps every frame; with ACL_GPU_DUMP_ON it dumps one
#     frame when the file it names exists, removes the file, and dumps nothing without it;
#   - how even what the frames show moves is reported, each step once;
#   - a frame late now and then does not cost a whole refresh;
#   - where each frame's end goes is reported for the dma-buf path and, in a run with
#     ACL_PRESENT_SWAPCHAIN, for the swapchain path with its acquire and present; that run
#     starts with an empty cache and saves the driver's pipeline cache, as the dma-buf
#     path does;
#   - with ACL_PRESENT_SWAPCHAIN_DIRECT as well, the frame is drawn into the swapchain's
#     images where the surface allows it, and a frame read back from one is the frame.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, and a render node. Exits 77
# (skip) where any is missing.
#
# Usage: run_gpu_stats_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
DRAWS = 7  # bitmap draws a frame
# The five unchanged bitmaps' last colors, by the way each was written.
WRITTEN = (("Canvas", (0, 255, 255)), ("eraseColor", (0, 128, 255)),
           ("setPixels", (128, 0, 255)), ("setPixel", (0, 64, 128)),
           ("copyPixelsFromBuffer", (64, 0, 128)))
BEFORE = (16, 32, 48)
# Where frames' ends went, on the dma-buf path and on the swapchain path.
FRAME_END = re.compile(r"gpu-stats: 120 frames: replay [\d.]+ms, flush\+GPU [\d.]+ms, "
                       r"copy\+wait [\d.]+ms avg")
MOTION = re.compile(r"motion-stats: 120 steps shown, [\d.]+ fps; after 1 refresh (\d+), 2 (\d+), "
                    r"more (\d+); uneven \d+, standing still \d+;")
IDLE = "a frame asked for after an idle second and a half was not drawn"
DROPPED = "a frame asked for after a dropped frame and an idle while was not drawn"
SWAPCHAIN_END = re.compile(r"gpu-stats: 120 frames \(swapchain\): replay [\d.]+ms, "
                           r"flush\+GPU [\d.]+ms, acquire [\d.]+ms, copy\+wait [\d.]+ms, "
                           r"present [\d.]+ms avg")
STATS = re.compile(r"gfx-stats: 120 frames: (\d+) bitmap images, (\d+) copied \([\d.]+ MB\); "
                   r"since start (\d+) programs compiled \([\d.]+ KB\), (\d+) of (\d+) cache "
                   r"loads found, pipeline cache saved (\d+) times")


def stats(out):
    """Each gfx-stats line as (images, copied, compiled, found, loads, pipeline saves)."""
    return [tuple(int(g) for g in m.groups()) for m in STATS.finditer(out)]


def colored(ppm, rgb):
    """How many pixels of a P6 dump are exactly `rgb`."""
    with open(ppm, "rb") as fh:
        data = fh.read()
    parts = data.split(b"\n", 3)
    if len(parts) < 4 or parts[0] != b"P6":
        return -1
    px = parts[3]
    target = bytes(rgb)
    return sum(1 for i in range(0, len(px) - 2, 3) if px[i:i + 3] == target)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_gpu_stats_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-gpustats-")
    weston = None
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "gpu_stats/Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.gpustats",
                                launcher="com.acl.gpustats.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "gpu-stats.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        cache = os.path.join(work, "gpu-cache")

        def launch(tag, cache_dir, dump_on=None, extra=None):
            dump = os.path.join(work, f"{tag}.ppm")
            env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_FRAME_STATS="1", ACL_GPU_CACHE_DIR=cache_dir,
                       ACL_GPU_DUMP=dump, XDG_CACHE_HOME=os.path.join(work, "cache"),
                       XDG_DATA_HOME=os.path.join(work, "data"))
            env.pop("ACL_GPU_DUMP_ON", None)
            if dump_on is not None:
                env["ACL_GPU_DUMP_ON"] = dump_on
            env.update(extra or {})
            env = {k: v for k, v in env.items() if v is not None}
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                "--verify=off", "--present"],
                               env=env, capture_output=True, text=True, timeout=180)
            return p, p.stdout + p.stderr, dump

        failed = []
        runs = {}
        for tag, cache_dir in (("first", cache), ("again", cache)):
            p, out, dump = launch(tag, cache_dir)
            if p.returncode == SKIP:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            if "GS: done" not in out:
                sys.stderr.write(f"FAIL: the {tag} run did not finish\n{out[-5000:]}\n")
                return 1
            runs[tag] = (stats(out), dump)
            if "GS: woke" not in out:
                failed.append(f"{tag}: {IDLE}")
            elif "GS: woke after a dropped frame" not in out:
                failed.append(f"{tag}: {DROPPED}")
            if tag == "first" and "every frame is read back" not in out:
                failed.append("ACL_GPU_DUMP without ACL_GPU_DUMP_ON did not say that it dumps "
                              "every frame")
            moved = MOTION.search(out)
            if tag == "first" and (not moved or sum(map(int, moved.groups())) != 120):
                failed.append("how even the motion is was not reported")
            if tag == "first" and not FRAME_END.search(out):
                failed.append("the dma-buf run did not say where its frames' ends went")
        # A frame that is late now and then, in an app that is fast enough on average, costs
        # no refresh: the next is drawn when the late one is done, not at the tick after.
        p, out, _ = launch("late", cache, extra={"ACL_TEST_RENDER_MS": "2,20",
                                                 "ACL_GPU_DUMP": None})
        steps = [tuple(int(g) for g in m.groups()) for m in MOTION.finditer(out)]
        if not steps:
            failed.append("late frames: no motion-stats")
        elif max(one for one, _, _ in steps) < 100:
            failed.append("every second frame takes 20 ms, and refreshes are missed: of 120 "
                          f"steps shown, after one refresh, two and more: {steps}")
        else:
            print(f"late frames: after one refresh, two and more: {steps}")
        run1, dump = runs["first"]
        run2, _ = runs["again"]
        if len(run1) < 2 or len(run2) < 1:
            sys.stderr.write(f"FAIL: too few gfx-stats lines: {run1} / {run2}\n")
            return 1

        # Bitmaps, over a window of steady frames (not the first, and before the five are
        # written): of the draws a frame, only the repainted bitmap's copies its pixels.
        images, copied = run1[1][0], run1[1][1]
        if images < 100 * DRAWS or copied > images // DRAWS + 4:
            failed.append(f"{copied} of {images} bitmap draws copied pixels; only the "
                          f"repainted bitmap's ({images // DRAWS}) should")
        green = colored(dump, (0, 255, 0))
        blue = colored(dump, (0, 0, 255))
        if green < 100 * 100 or blue < 100 * 100:
            failed.append(f"the last frame shows {green} green and {blue} blue pixels; each "
                          f"bitmap is drawn 128x128")
        stale = colored(dump, BEFORE)
        for how, rgb in WRITTEN:
            got = colored(dump, rgb)
            if got < 60 * 60:
                failed.append(f"the bitmap written with {how} shows {got} pixels of its new "
                              f"color in the last frame; it is drawn 64x64 ({stale} pixels "
                              f"show the color before)")

        # The GPU program cache.
        compiled1 = run1[-1][2]
        compiled2, found2 = run2[-1][2], run2[-1][3]
        # Once nothing new is drawn, nothing more is compiled, and the driver's pipeline cache
        # is saved after compiles only, not on and on.
        if run1[-1][2] != run1[-2][2] or run1[-1][5] > 2:
            failed.append(f"the first run went on compiling or saving after its frames stopped "
                          f"changing: compiled {run1[-2][2]} then {run1[-1][2]}, pipeline "
                          f"cache saved {run1[-1][5]} times")
        # Kept in a directory of their own for this GPU and driver, under the one given.
        kept = [os.path.join(d, f) for d, _, files in os.walk(cache) for f in files]
        if compiled1 < 1 or not kept:
            failed.append(f"the first run compiled {compiled1} programs and kept {len(kept)}")
        elif found2 < 1 or compiled2 >= compiled1:
            failed.append(f"the second run found {found2} programs in the cache and compiled "
                          f"{compiled2} (the first compiled {compiled1})")

        # A damaged cache and one that cannot be made: compiled again, nothing worse.
        for path in kept:
            with open(path, "r+b") as fh:
                fh.seek(16)
                fh.write(b"not a program at all")
        blocked = os.path.join(work, "a-file")
        with open(blocked, "w") as fh:
            fh.write("x")
        # The two runs also dump on request: one asked before it starts, one never asked.
        asked = os.path.join(work, "dump-now")
        with open(asked, "w") as fh:
            fh.write("")
        for tag, cache_dir, dump_on in (("damaged", cache, asked),
                                        ("no-dir", os.path.join(blocked, "gpu"),
                                         os.path.join(work, "never-asked"))):
            p, out, dumped = launch(tag, cache_dir, dump_on)
            got = stats(out)
            if "GS: done" not in out or not got:
                failed.append(f"{tag}: the run did not finish ({p.returncode})")
            elif got[-1][2] < 1 or got[-1][3] != 0:
                failed.append(f"{tag}: compiled {got[-1][2]}, found {got[-1][3]} in the cache")
            if "every frame is read back" in out:
                failed.append(f"{tag}: said it dumps every frame with ACL_GPU_DUMP_ON set")
            written = os.path.exists(dumped) and colored(dumped, (0, 0, 0)) >= 0
            if dump_on == asked and (os.path.exists(asked) or not written):
                failed.append(f"{tag}: asked for a frame, the request was "
                              f"{'left' if os.path.exists(asked) else 'taken'} and a frame "
                              f"{'dumped' if written else 'not dumped'}")
            if dump_on != asked and os.path.exists(dumped):
                failed.append(f"{tag}: dumped a frame nobody asked for")

        # The swapchain path, where the host makes one (it falls back to dma-bufs where not).
        p, out, _ = launch("swapchain", os.path.join(work, "gpu-cache-swapchain"),
                           extra={"ACL_PRESENT_SWAPCHAIN": "1"})
        swapchain = "acl-gpu: swapchain present mode" in out
        got = stats(out)
        if "GS: done" not in out or not got:
            failed.append(f"swapchain: the run did not finish ({p.returncode})")
        elif swapchain and not SWAPCHAIN_END.search(out):
            failed.append("swapchain: did not say where its frames' ends went")
        elif "GS: woke" not in out:
            failed.append(f"swapchain: {IDLE}")
        elif "GS: woke after a dropped frame" not in out:
            failed.append(f"swapchain: {DROPPED}")
        elif swapchain and (got[-1][2] < 1 or got[-1][5] < 1):
            failed.append(f"swapchain: compiled {got[-1][2]} programs and saved the pipeline "
                          f"cache {got[-1][5]} times")

        # The same with ACL_PRESENT_SWAPCHAIN_DIRECT: where the surface takes its images as
        # color attachments the frame is drawn into them, and a dump read back from one
        # shows the frame.
        direct = False
        if swapchain:
            p, out, dump = launch("direct", os.path.join(work, "gpu-cache-direct"),
                                  extra={"ACL_PRESENT_SWAPCHAIN": "1",
                                         "ACL_PRESENT_SWAPCHAIN_DIRECT": "1"})
            direct = ", rendered into" in out and "copying into it" not in out
            if "GS: done" not in out or not stats(out):
                failed.append(f"direct: the run did not finish ({p.returncode})")
            elif not direct and "copying into" not in out:
                failed.append("direct: neither drew into the swapchain's images nor said "
                              "why not")
            elif direct and not SWAPCHAIN_END.search(out):
                failed.append("direct: did not say where its frames' ends went")
            elif "GS: woke" not in out:
                failed.append(f"direct: {IDLE}")
            elif "GS: woke after a dropped frame" not in out:
                failed.append(f"direct: {DROPPED}")
            elif direct and os.path.exists(dump):
                green, blue = colored(dump, (0, 255, 0)), colored(dump, (0, 0, 255))
                if green < 100 * 100 or blue < 100 * 100:
                    failed.append(f"direct: the frame read back from the swapchain image "
                                  f"shows {green} green and {blue} blue pixels")

        if failed:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(failed) + "\n")
            return 1
        sys.stdout.write(f"OK: {copied} of {images} bitmap draws copied (the repainted one's); "
                         f"programs compiled {compiled1} then {compiled2} with {found2} found "
                         f"in the cache; {'swapchain' if swapchain else 'no swapchain'} run "
                         f"reported{', and one drawn into its images' if direct else ''}\n")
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
