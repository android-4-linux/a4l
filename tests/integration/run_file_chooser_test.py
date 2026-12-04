# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/file_chooser/Main.java. No GPL-3.0
# sources.
#
# An app's request for a file goes to the desktop's file chooser portal, and the file the user
# chooses reaches the app. A fixture app asks four times: a file to open, a place to save one,
# several files from a chooser, and once more, which the user cancels. What answers is the
# build's file chooser: for portal, a stand-in portal (acl-file-chooser-stub) on a private
# session bus; for zenity, a stand-in zenity first on PATH, with a small MIME table of the
# test's own for the filters. The checks: the app reads the chosen file by its name, size and
# type and keeps it; what it writes lands in the file chosen to save; it reads both of several;
# a cancel is a cancel; an address it was not given is refused; and the chooser was asked with
# the app's types and name.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor, and for portal dbus-daemon. It starts a headless Weston on its own socket unless
# ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_file_chooser_test.py <a4l> <android.jar> portal <acl-file-chooser-stub>
#        run_file_chooser_test.py <a4l> <android.jar> zenity
import json
import re
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_notify_test import first, skip, start_bus, start_weston, stop

SKIP = 77

PACKAGE = "com.acl.files"

# Lines the fixture logs, in order.
CHECKS = [
    "FILES: resolves true",
    "FILES: open true hello world.txt 6 type text/plain says 'hello' persisted 1",
    "FILES: save true notes.txt 19",
    "FILES: several true 2 say first,second",
    "FILES: folder true has [old.txt, readme.txt]",
    "FILES: folder made made.txt 19 reads 'made in the folder' renamed kept.txt 0 deleted true"
    " sub []",
    "FILES: folder now has [kept.txt, made.txt, readme.txt, sub/] persisted 2",
    "FILES: folder outside refused true",
    "FILES: cancelled true data false",
    "FILES: other refused true",
    "FILES: files screen resolves true",
    "files: org.acl.folders, depth 1: 4 entries",
    "files: org.acl.folders, added 1 of 1",
    "FILES: folder after adding has [a.txt, kept.txt, made.txt, readme.txt, sub/]",
    "FILES: PASS",
]
# What the stand-in portal was asked, in order.
ASKED = [
    "STUB: OpenFile 1 title=Open multiple=0 directory=0 modal=1 filters=1:text/plain current_name=-",
    "STUB: SaveFile 2 title=Save multiple=0 directory=0 modal=1 filters=1:text/plain "
    "current_name=notes.txt",
    "STUB: OpenFile 3 title=Pick multiple=1 directory=0 modal=1 filters=- current_name=-",
    "STUB: OpenFile 4 title=Choose a folder multiple=0 directory=1 modal=1 filters=- "
    "current_name=-",
    "STUB: OpenFile 5 title=Open multiple=0 directory=0 modal=1 filters=1:image/* "
    "current_name=-",
    "STUB: OpenFile 6 title=Add files multiple=1 directory=0 modal=1 filters=- current_name=-",
]
# What the stand-in zenity was run with, in order, and the MIME table it is given.
ZENITY_ASKED = [
    ["--file-selection", "--title=Open", "--file-filter=text/plain | *.txt"],
    ["--file-selection", "--title=Save", "--save", "--confirm-overwrite",
     "--filename=notes.txt", "--file-filter=text/plain | *.txt"],
    ["--file-selection", "--title=Pick", "--multiple", "--separator=\n"],
    ["--file-selection", "--title=Choose a folder", "--directory"],
    ["--file-selection", "--title=Open", "--file-filter=image/* | *.jpg *.png"],
    ["--file-selection", "--title=Add files", "--multiple", "--separator=\n"],
]
# The Files screen's "Add files", tapped where it sits at the right of the top bar of the
# test's 1024x640 screen. It is tapped every second and a half, from before the screen is up
# until well after: one tap that lands is what is needed. A tap after the file is added asks
# again and is cancelled, which the check of the chooser's calls allows.
ADD_TAPS = ";".join(f"985,28,{ms}" for ms in range(3000, 40000, 1500))
GLOBS2 = "50:text/plain:*.txt\n50:image/png:*.png\n50:image/jpeg:*.jpg\n50:audio/ogg:*.ogg\n"
# The stand-in zenity: it writes down its arguments, one call a line, and answers as the
# portal stand-in does: a file, the proposed name, two files, a folder, a cancel (exit 1),
# then a file to add to the folder; it cancels after that.
FAKE_ZENITY = """#!/usr/bin/env python3
import json, os, sys
d = os.environ["A4L_TEST_CHOSEN"]
log = os.environ["A4L_TEST_ZENITY_LOG"]
with open(log, "a", encoding="utf-8") as fh:
    fh.write(json.dumps(sys.argv[1:]) + "\\n")
with open(log, encoding="utf-8") as fh:
    n = len(fh.readlines())
args = sys.argv[1:]
if n == 1:
    print(os.path.join(d, "hello world.txt"))
elif n == 2:
    name = [a for a in args if a.startswith("--filename=")][0].split("=", 1)[1]
    print(os.path.join(d, name))
elif n == 3:
    print(os.path.join(d, "a.txt") + "\\n" + os.path.join(d, "b.txt"))
elif n == 4:
    print(os.path.join(d, "folder"))
elif n == 6:
    print(os.path.join(d, "a.txt"))
else:
    sys.exit(1)
"""


def main():
    if len(sys.argv) < 4 or sys.argv[3] not in ("portal", "zenity") \
            or len(sys.argv) != (5 if sys.argv[3] == "portal" else 4):
        sys.stderr.write("usage: run_file_chooser_test.py <a4l> <android.jar> "
                         "portal <acl-file-chooser-stub> | zenity\n")
        return 2
    acl, android_jar, mode = sys.argv[1], sys.argv[2], sys.argv[3]
    stub_exe = sys.argv[4] if mode == "portal" else None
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
    work = tempfile.mkdtemp(prefix="a4l-files-")
    weston = bus = stub = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        chosen = os.path.join(work, "chosen")
        for d in (app, cls, dexdir, chosen):
            os.makedirs(d)
        os.makedirs(os.path.join(chosen, "folder"))
        for name, body in (("hello world.txt", "hello\n"), ("a.txt", "first\n"),
                           ("b.txt", "second\n"), ("folder/readme.txt", "inside\n"),
                           ("folder/old.txt", "to go\n"), ("outside.txt", "not for the app\n")):
            with open(os.path.join(chosen, name), "w", encoding="utf-8") as fh:
                fh.write(body)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "file_chooser/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "files.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        stub_log = os.path.join(work, "stub.log")
        zenity_log = os.path.join(work, "zenity.log")
        if mode == "portal":
            bus, address = start_bus(work)
            if bus is None:
                return skip(address)
            bus_env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS=address)
            with open(stub_log, "wb") as log:
                stub = subprocess.Popen([stub_exe, chosen], env=bus_env, stdout=log,
                                        stderr=subprocess.STDOUT, start_new_session=True)
            for _ in range(50):
                with open(stub_log) as fh:
                    if "STUB: ready" in fh.read():
                        break
                if stub.poll() is not None:
                    with open(stub_log) as fh:
                        sys.stderr.write(f"FAIL: the stand-in portal exited\n{fh.read()}\n")
                    return 1
                time.sleep(0.1)
        else:
            bindir = os.path.join(work, "bin")
            mimedir = os.path.join(work, "share", "mime")
            os.makedirs(bindir)
            os.makedirs(mimedir)
            with open(os.path.join(bindir, "zenity"), "w", encoding="utf-8") as fh:
                fh.write(FAKE_ZENITY)
            os.chmod(os.path.join(bindir, "zenity"), 0o755)
            with open(os.path.join(mimedir, "globs2"), "w", encoding="utf-8") as fh:
                fh.write(GLOBS2)
            # XDG_DATA_DIRS names only this MIME table, and the Vulkan loader finds its
            # drivers there too: without them a4l has no GPU, presents nothing, and the
            # Files screen is never drawn to be tapped.
            for d in ("/usr/share/vulkan", "/usr/local/share/vulkan"):
                if os.path.isdir(d):
                    os.symlink(d, os.path.join(work, "share", "vulkan"))
                    break
            bus_env = dict(os.environ, PATH=bindir + os.pathsep + os.environ.get("PATH", ""),
                           XDG_DATA_DIRS=os.path.join(work, "share"),
                           A4L_TEST_CHOSEN=chosen, A4L_TEST_ZENITY_LOG=zenity_log)

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        data = os.path.join(work, "data")
        env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_TEST_MS="1", ACL_TEST_TAP=ADD_TAPS,
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=data)
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=240)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        story = "\n".join(ln for ln in out.splitlines()
                          if "FILES: " in ln or "HostFiles" in ln or "svc.files" in ln
                          or "files: " in ln)
        pos = 0
        for c in CHECKS:
            at = out.find(c, pos)
            if at < 0:
                sys.stderr.write(f"FAIL: missing '{c}'\n{story}\n{out[-4000:]}\n")
                return 1
            pos = at + len(c)
        with open(os.path.join(chosen, "folder", "made.txt"), encoding="utf-8") as fh:
            made = fh.read()
        if made != "made in the folder\n" or os.path.exists(os.path.join(chosen, "folder",
                                                                          "old.txt")):
            sys.stderr.write(f"FAIL: the folder holds {sorted(os.listdir(os.path.join(chosen, 'folder')))}"
                             f", made.txt {made!r}\n")
            return 1
        with open(os.path.join(chosen, "folder", "a.txt"), encoding="utf-8") as fh:
            added = fh.read()
        if added != "first\n":
            sys.stderr.write(f"FAIL: the added file holds {added!r}\n")
            return 1
        with open(os.path.join(chosen, "notes.txt"), encoding="utf-8") as fh:
            saved = fh.read()
        if saved != "written by the app\n":
            sys.stderr.write(f"FAIL: the saved file holds {saved!r}\n")
            return 1
        if mode == "portal":
            with open(stub_log) as fh:
                seen = [ln.strip() for ln in fh
                        if ln.startswith("STUB: ") and "ready" not in ln]
            expected = ASKED
        else:
            with open(zenity_log, encoding="utf-8") as fh:
                seen = [json.loads(ln) for ln in fh]
            expected = ZENITY_ASKED
        # Taps that land after the file was added ask again; each is the same call, which
        # the stand-in portal numbers on.
        def same_call(s):
            return re.sub(r"^STUB: OpenFile \d+ ", "STUB: OpenFile 6 ", s) \
                if isinstance(s, str) else s
        if seen[:len(expected)] != expected or any(same_call(s) != expected[-1]
                                                   for s in seen[len(expected):]):
            sys.stderr.write(f"FAIL: the {mode} chooser saw\n  "
                             + "\n  ".join(map(str, seen))
                             + "\nnot\n  " + "\n  ".join(map(str, expected)) + f"\n{story}\n")
            return 1
        kept = glob.glob(os.path.join(data, "a4l", PACKAGE, "a4l-chosen-files"))
        if not kept:
            sys.stderr.write("FAIL: the chosen files were not kept in the app's data\n")
            return 1
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        stop(stub)
        stop(bus)
        # SIGTERM, so Weston removes its socket and lock file.
        stop(weston)
        shutil.rmtree(work, ignore_errors=True)

    sys.stdout.write(f"OK: the app opened, saved and cancelled through the {mode} file chooser\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
