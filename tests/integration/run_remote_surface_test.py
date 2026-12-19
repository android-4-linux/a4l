# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/remote_surface; the build recipe and
# Weston helpers of run_native_egl_test.py, the broker of run_process_name_test.py.
# No GPL-3.0 sources.
#
# An app's second process draws into a SurfaceView of its first (#571), as a browser's GPU
# process draws its pages. The Surface goes between them in a Binder call.
#
# The test starts a headless Weston and a broker, runs the fixture with its processes apart,
# and reads the screen at each step: the color over the whole view; the view half as high, and
# the drawing process told of it; the drawing process killed while it draws, and another one
# in its place; the view hidden, with nothing of the picture left and nobody kept waiting; the
# view shown again.
#
# Needs: what run_native_egl_test.py needs. Exits 77 (skip) where any of it is missing.
#
# Usage: run_remote_surface_test.py <a4l> <source_root> <android.jar>
import glob
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import H, W, first, shot, start_weston
from run_video_plane_test import skip

PACKAGE = "com.acl.remotesurface"
GRAY, RED = (0x60, 0x60, 0x60), (0xC0, 0x20, 0x20)
GREEN, BLUE, YELLOW = (0x20, 0xC0, 0x20), (0x20, 0x20, 0xC0), (0xC0, 0xC0, 0x20)
VIEW = H - 48  # under the title bar
BANNER, UPPER, LOWER = (W // 2, 70), (W // 2, 180), (W // 2, H * 3 // 4)


def main() -> int:
    if len(sys.argv) != 4:
        sys.stderr.write("usage: run_remote_surface_test.py <a4l> <src_root> <android.jar>\n")
        return 2
    acl, src_root, android_jar = sys.argv[1:]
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
    clang = first(os.path.join(root, "prebuilts/clang/host/linux-x86/clang-r450784d/bin/clang"))
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("clang", clang), ("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    inter = os.path.join(root, "out/soong/.intermediates")
    crt = [os.path.join(inter, "bionic/libc", p) for p in
           ("crtbegin_so/android_x86_64/crtbegin_so.o",
            "crtend_so/android_x86_64/obj/bionic/libc/arch-common/bionic/crtend_so.o")]
    for f in crt:
        if not os.path.exists(f):
            return skip(f"no built bionic ({os.path.basename(f)})")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    tools = os.path.join(src_root, "tools")
    work = tempfile.mkdtemp(prefix="a4l-remotesurface-")
    procs, files, children = [], {}, []

    def log(name):
        files[name].flush()
        with open(files[name].name, errors="replace") as fh:
            return fh.read()

    def logs():
        out = ""
        for n in files:
            said = [line for line in log(n).splitlines()
                    if re.search(r"REMOTE: |acl\.surface|broker|binder|Surface", line)]
            out += f"--- {n}\n" + "\n".join(said[-80:]) + f"\n--- its end\n{log(n)[-2500:]}\n"
        return out

    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        stage = os.path.join(work, "bionic-runtime")
        try:
            run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                env=dict(os.environ, ACL_AOSP_ROOT=root))
        except subprocess.CalledProcessError as e:
            return skip("stage-bionic-runtime failed", e.stderr[-600:])
        app = os.path.join(work, "app")
        libdir, cls, dexdir = (os.path.join(work, d) for d in ("app/lib/x86_64", "cls", "dex"))
        for d in (libdir, cls, dexdir):
            os.makedirs(d)
        run([clang, "--target=x86_64-linux-android31", "-fPIC", "-shared", "-nostdlib",
             "-fno-emulated-tls", "-O1", "-Wall", "-Werror", "-Wl,-soname,libremotesurface.so",
             "-I", os.path.join(root, "libnativehelper/include_jni"),
             "-I", os.path.join(root, "system/logging/liblog/include"),
             "-o", os.path.join(libdir, "libremotesurface.so"), crt[0],
             os.path.join(fixtures, "remote_surface/remote_surface.c"), crt[1]]
            + [os.path.join(stage, "bionic", n) for n in
               ("libc.so", "liblog.so", "libandroid.so", "libEGL.so", "libGLESv2.so")]
            + ["-fuse-ld=lld"])
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "remote_surface/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                                services=[(f"{PACKAGE}.Main$Gpu", [], {"process": ":gpu"}),
                                          (f"{PACKAGE}.Main$Page", [], {"process": ":page"})]))
        unaligned, apk = os.path.join(work, "u.apk"), os.path.join(work, "remote.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex",
             "lib/x86_64/libremotesurface.so"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        procs.append(weston)
        steps = os.path.join(work, "steps")
        os.mkdir(steps)
        sock = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(sock), 0o700)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="120", ACL_BIN=acl,
                   A4L_STEPS=steps, ACL_PRESENT_GPU="1",
                   ACL_FRAME_STATS="1",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        for name in ("ACL_PROCESS", "ACL_BROKER", "ACL_BROKER_FD", "ACL_APP_UID"):
            env.pop(name, None)

        def start(name, cmd, **more):
            files[name] = open(os.path.join(work, name + ".log"), "w")
            procs.append(subprocess.Popen(cmd, env=dict(env, **more), stdout=files[name],
                                          stderr=subprocess.STDOUT, start_new_session=True))
            return procs[-1]

        start("broker", [acl, "broker", "--socket=" + sock,
                         "--uids=" + os.path.join(work, "uids")])
        for _ in range(100):
            if os.path.exists(sock):
                break
            time.sleep(0.05)
        main_run = start("main", [os.path.join(tools, "run-apk.sh"), apk, "--verify=off",
                                  "--present"], ACL_BROKER=sock, ACL_PROCESSES="split")

        def fail(why):
            sys.stderr.write(f"FAIL: {why}\n{logs()}")
            return 1

        # The broker's log has the drawing processes' words, which it starts.
        def wait_for(name, pattern, seconds, count=1):
            until = time.monotonic() + seconds
            while time.monotonic() < until:
                if len(re.findall(pattern, log(name))) >= count:
                    return True
                if main_run.poll() is not None:
                    return False
                time.sleep(0.1)
            return False

        def wrong(want, seconds=5):
            """What differs on the screen from `want`, once it has had time to settle."""
            until = time.monotonic() + seconds
            while True:
                image = shot(display, work)
                if image is None:
                    return "no screenshot"
                w, _, px = image
                bad = []
                for (x, y), color in want.items():
                    got = tuple(px[(y * w + x) * 3:(y * w + x) * 3 + 3])
                    if any(abs(a - b) > 12 for a, b in zip(got, color)):
                        bad.append(f"{x},{y} is {got}, not {color}")
                if not bad or time.monotonic() > until:
                    return "; ".join(bad)

        def step(n):
            open(os.path.join(steps, str(n)), "w").close()

        if not wait_for("main", r"REMOTE: sent, drawing=1", 100):
            return fail("the second process was not given the Surface")
        if not wait_for("broker", r"REMOTE: config for windows and pbuffers=1", 5):
            return fail("no config that says it does both windows and pbuffers")
        if not wait_for("broker", r"REMOTE: window \d+x\d+", 5):
            return fail("no window surface for the Surface, with EGL's functions got by name")
        if not wait_for("broker", r"REMOTE: debug message: thread value=1 user=1", 5):
            return fail("a GL debug callback did not run on its own thread pointer")
        if not wait_for("broker", r"REMOTE: shader store: (ok|not offered|not used)", 5):
            return fail("the app's shader store was not called on its own thread pointer")
        if not wait_for("broker", r"REMOTE: surface control offered=0", 5):
            return fail("a process without a window was offered ASurfaceControl")
        # A Binder object of a third process, handed to the drawing one.
        for name, line in (
                ("broker", "answered=true by its process=true unknown code=false ping=true"),
                ("main", "same object back=true another process=true"),
                ("broker", "gone, alive=false call=DeadObjectException")):
            if not wait_for(name, "REMOTE: passed on: " + line, 20):
                got = re.findall(r"REMOTE: (passed on: .*)", log("main") + log("broker"))
                return fail(f"a third process's Binder object, '{line}': {got}")
        drew = wait_for("broker", r"60 frames of ff20c020", 20)
        if main_run.poll() == 77:
            return skip("run-apk.sh (vendored framework not built)", log("main")[-2000:])
        if not drew:
            return fail("the second process did not draw 60 frames")
        if "REMOTE: surface frame true" not in log("main"):
            return fail("the holder's surface frame is not the surface's size")
        if "REMOTE: ImageReader Surface valid=false" not in log("main"):
            return fail("an ImageReader's Surface did not read as not valid")
        if "REMOTE: SurfaceTexture Surface valid=true" not in log("main"):
            return fail("a SurfaceTexture's Surface did not read as valid")
        if not wait_for("broker", r"REMOTE: native tasks ran=2", 5):
            return fail("native tasks on threads with a Java Looper did not run")
        if not wait_for("main", r"REMOTE: bound by handler=true while main waited=true", 8):
            return fail("a bind with a Handler was not answered on the Handler's thread")
        if "REMOTE: told on launcher" not in log("main"):
            return fail("a bind with a Handler was answered on another thread")
        if not wait_for("broker", r"REMOTE: thread under the filter=true ran", 5):
            return fail("a thread did not start under a filter that does not allow rseq")
        if not re.search(r"REMOTE: core limit=[01]\n", log("broker")):
            return fail("a process the broker started writes a core file when it crashes")
        took = int(re.search(r"60 frames of ff20c020 in (\d+) ms", log("broker")).group(1))
        if took < 700 or took > 4000:
            return fail(f"60 frames took {took} ms: not at the screen's rate")
        if "GL window on acl's toplevel" in log("broker"):
            return fail("the drawing process opened a window of its own")
        if bad := wrong({BANNER: RED, UPPER: GREEN, LOWER: GREEN}):
            return fail("drawn: " + bad)

        step(1)
        if not wait_for("broker", rf"REMOTE: window {W}x{VIEW // 2}\b", 10):
            return fail("the drawing process was not told of the view's new size")
        if "REMOTE: surface frame false" in log("main"):
            return fail("the holder's surface frame kept the old size")
        if bad := wrong({BANNER: RED, UPPER: GREEN, LOWER: GRAY}):
            return fail("half as high: " + bad)

        step(2)
        if not wait_for("broker", r"60 frames of ff2020c0", 25):
            return fail("no second drawing process after the first was killed")
        pids = set(re.findall(r"REMOTE: pid (\d+) got true", log("broker")))
        if len(pids) != 2:
            return fail(f"{len(pids)} drawing processes, not 2")
        if bad := wrong({BANNER: RED, UPPER: BLUE, LOWER: GRAY}):
            return fail("after the crash: " + bad)

        step(3)
        if not wait_for("main", r"REMOTE: surfaceDestroyed, stopped in \d+ ms", 10):
            return fail("the view was hidden and its Surface did not go")
        waited = int(re.search(r"stopped in (\d+) ms", log("main")).group(1))
        if waited > 1000:
            return fail(f"the main thread waited {waited} ms for the drawing process")
        if bad := wrong({BANNER: RED, UPPER: GRAY, LOWER: GRAY}):
            return fail("hidden: " + bad)

        step(4)
        if not wait_for("broker", r"60 frames of ffc0c020", 20):
            return fail("nothing was drawn when the view was shown again")
        if bad := wrong({BANNER: RED, UPPER: YELLOW, LOWER: GRAY}):
            return fail("shown again: " + bad)
        stats = [float(v) for v in re.findall(r"remote-stats: 120 frames at ([0-9.]+)/s",
                                              "" if not wait_for("broker", "remote-stats: ", 5)
                                              else log("broker"))]
        if not stats or not all(30 < v < 75 for v in stats):
            return fail(f"ACL_FRAME_STATS of the drawing process: {stats}")
        if "REMOTE: FAILED" in log("broker"):
            return fail("a drawing process reported an error")
        longest = max(map(int, re.findall(r"longest swap (\d+) ms", log("broker"))), default=0)
        sys.stdout.write(f"OK: another process draws into the view: 60 frames in {took} ms, "
                         f"through a resize, a crash and a hidden view; hidden in {waited} ms, "
                         f"longest swap {longest} ms\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if "broker" in files:
            children = [int(p) for p in re.findall(r": started it, pid (\d+)", log("broker"))]
        for proc in reversed(procs):
            if proc.poll() is None:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        for pid in children:  # each in a session of its own
            try:
                with open(f"/proc/{pid}/environ", "rb") as fh:
                    if work.encode() in fh.read():
                        os.killpg(pid, signal.SIGKILL)
            except OSError:
                pass
        for fh in files.values():
            fh.close()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
