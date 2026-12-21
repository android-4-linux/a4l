# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/gservices. No GPL-3.0 sources.
#
# The Gservices provider (com.google.android.gsf.gservices), which a4l has in Play services'
# process. The harness runs three apps with an app broker:
#
#   owner      has Play services' package name. Run once in the background, it writes values
#              and changes some, then ends.
#   reader     asks for the permission to read Gservices. The broker starts the owner for it,
#              which has the values from its file; it reads by key and by prefix, and its
#              write is refused.
#   stranger   does not ask for the permission, and reads nothing.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain with aapt2 and framework-res.apk,
# openssl, a render node and Weston. Exits 77 (skip) where any is missing.
#
# Usage: run_gservices_test.py <a4l> <android.jar>
import glob
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip, start_weston

SKIP = 77
OWNER = "com.google.android.gms"
PACKAGES = {"owner": OWNER, "reader": "com.acl.gsv.reader", "stranger": "com.acl.gsv.stranger"}
PARTS = (("reader", "read"), ("stranger", "none"))
IDLE_MS = "2000"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_gservices_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = os.path.abspath(sys.argv[1]), sys.argv[2]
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
    aapt2 = os.path.join(home, "bin", "aapt2")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("aapt2", aapt2), ("zipalign", zipalign), ("javac", javac),
                       ("openssl", shutil.which("openssl"))):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    fres = sorted(glob.glob(os.path.join(
        root, "out/target/product/*/system/framework/framework-res.apk")))
    if not fres:
        return skip("framework-res.apk not built")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    sys.path.insert(0, os.path.join(src_root, "tests/fixtures"))
    import make_signed_apks as signer  # noqa: E402

    fixture = os.path.join(src_root, "tests/fixtures/gservices")
    work = tempfile.mkdtemp(prefix="a4l-gsv-")
    weston = broker = None
    try:
        cls, dexdir = (os.path.join(work, d) for d in ("cls", "dex"))
        for d in (cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls]
            + glob.glob(os.path.join(fixture, "*.java")))
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        keys = {name: signer.Key(work, name, ["-algorithm", "EC", "-pkeyopt",
                                              "ec_paramgen_curve:P-256"])
                for name in ("ours", "theirs")}
        apks = {}
        for app in PACKAGES:
            linked = os.path.join(work, app + "-u.apk")
            apks[app] = os.path.join(work, app + ".apk")
            run([aapt2, "link", "-o", linked, "--manifest",
                 os.path.join(fixture, app + ".xml"), "-I", fres[0]])
            run(["zip", "-X", "-0", "-j", "-q", linked, os.path.join(dexdir, "classes.dex")])
            run([zipalign, "-f", "4", linked, apks[app]])
            key = keys["theirs" if app == "stranger" else "ours"]
            with open(apks[app], "rb") as fh:
                z = fh.read()
            with open(apks[app], "wb") as fh:
                fh.write(signer.with_block(
                    z, [(signer.V2, signer.block_value(signer.signer(z, key, [0x0201])))]))

        weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
        if weston is None:
            return skip(display)
        sock = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(sock), 0o700)
        state = os.path.join(work, "state")
        broker_log = open(os.path.join(work, "broker.log"), "w+")
        broker = subprocess.Popen([acl, "broker", "--socket=" + sock,
                                   "--uids=" + os.path.join(state, "uids")],
                                  stdout=broker_log, stderr=subprocess.STDOUT)
        for _ in range(100):
            if os.path.exists(sock) or broker.poll() is not None:
                break
            time.sleep(0.05)

        def start(app, part, *args):
            env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="100", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_AUDIO="null", ACL_BROKER=sock,
                       ACL_BACKGROUND_IDLE_MS=IDLE_MS,
                       XDG_CACHE_HOME=os.path.join(work, app, "cache"),
                       XDG_DATA_HOME=os.path.join(work, app, "data"))
            env.pop("ACL_APP_UID", None)
            env.pop("GSV_PART", None)
            if part:
                env["GSV_PART"] = part
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apks[app],
                                "--verify=off", *args], env=env, capture_output=True, text=True,
                               errors="replace", timeout=150)
            return p.returncode, p.stdout + p.stderr

        def fail(why, out):
            out = "\n".join(ln for ln in out.splitlines() if "nTraverse" not in ln)
            broker_log.flush()
            broker_log.seek(0)
            sys.stderr.write(f"FAIL: {why}\n--- the app\n{out[-5000:]}\n--- the broker and the "
                             f"apps it started\n{broker_log.read()[-7000:]}\n")
            return 1

        code, out = start("owner", "write", "--background")
        if code == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "GSV: write ok" not in out or "GSV: FAIL" in out:
            return fail("the owner's writes", out)
        files = glob.glob(os.path.join(work, "owner", "data", "**", "a4l-gservices"),
                          recursive=True)
        if len(files) != 1 or stat.S_IMODE(os.stat(files[0]).st_mode) & 0o077:
            return fail(f"the values file: {files}", out)
        time.sleep(int(IDLE_MS) / 1000 + 2)  # the owner ends by itself
        for app, part in PARTS:
            _, out = start(app, part, "--present")
            said = [line.split("GSV: ", 1)[1].strip() for line in out.splitlines()
                    if "GSV: " in line]
            if said != [part + " ok"]:
                return fail(f"{app}: {said}", out)
        broker_log.flush()
        broker_log.seek(0)
        blog = broker_log.read()
        if "GSV: " in blog:
            return fail("the owner wrote again", "")
        if f"asked for {OWNER}: started it" not in blog:
            return fail("the owner was not started for the reader", "")
        sys.stdout.write("OK: Gservices values written by Play services' package are read by an "
                         "app that asks for the permission, and by no other\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for p in (broker, weston):
            if p is not None and p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    p.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
