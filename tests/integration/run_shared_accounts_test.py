# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/shared_accounts. No GPL-3.0 sources.
#
# AccountManager between apps. One app has the authenticator for an account type; the broker
# keeps that, and starts the app when another asks for its accounts. The harness runs it once
# in the background, to register, and then two that use its accounts, one after another:
#
#   friend     signed with the owner's key: adds an account with AccountManager.addAccount and
#              one through Settings' "Add account", each through the owner's own screen; reads
#              the password, the user data and a token; and is not made to start a screen of
#              its own that other apps may not. Later, with the owner no longer running, it
#              lists every account without starting it, still has its accounts at once, shows one to the stranger, and removes it. It
#              opens a screen of the owner's by its action, which the owner has turned on
#              (setComponentEnabledSetting) in an earlier run.
#   stranger   signed with another key: lists every account before it has asked for any, without
#              starting the owner; sees no account, then the one it is shown, and may
#              read or change nothing in either case.
# With acl-permission-stub, on a private session bus with that as the permission store and the
# desktop's dialog: two apps signed with another key are asked about, once each. The user says no
# to the stranger, which is not asked about again in a later run, and yes to the guest, which has
# asked through the owner's ContentProvider alone. A third, late, asks for an account to be added
# before the user has said yes, and gets the one there is.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain with aapt2 and framework-res.apk,
# openssl, a render node and Weston. Exits 77 (skip) where any is missing.
#
# Usage: run_shared_accounts_test.py <a4l> <android.jar> [<acl-permission-stub>]
import glob
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

from run_app_service_test import first, skip, start_weston
from run_permission_test import start_bus

SKIP = 77
PKG = "com.acl.accts."
PARTS = (("friend", "add"), ("stranger", "look"), ("stranger", "hidden"), ("friend", "all"),
         ("friend", "show"), ("stranger", "shown"), ("friend", "remove"))
ASKED = (("friend", "add"), ("stranger", "no"), ("stranger", "never"), ("guest", "yes"),
         ("guest", "kept"), ("late", "held"))
SAYS = " | Allow user to see your accounts? | Android app: "
IDLE_MS = "2000"


def main() -> int:
    if len(sys.argv) not in (3, 4):
        sys.stderr.write("usage: run_shared_accounts_test.py <a4l> <android.jar> "
                         "[<acl-permission-stub>]\n")
        return 2
    acl, android_jar = os.path.abspath(sys.argv[1]), sys.argv[2]
    stub_exe = os.path.abspath(sys.argv[3]) if len(sys.argv) == 4 else ""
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

    fixture = os.path.join(src_root, "tests/fixtures/shared_accounts")
    work = tempfile.mkdtemp(prefix="a4l-accts-")
    weston = broker = bus = stub = None
    # Nobody is asked: no store, and no bus of the user's.
    base = {k: v for k, v in os.environ.items() if k != "ACL_ALLOW_DEVICES"}
    base["DBUS_SESSION_BUS_ADDRESS"] = "unix:path=/nonexistent"
    try:
        cls, dexdir = (os.path.join(work, d) for d in ("cls", "dex"))
        for d in (cls, dexdir):
            os.makedirs(d)
        compiled = os.path.join(work, "res.zip")
        run([aapt2, "compile", "--dir", os.path.join(fixture, "res"), "-o", compiled])
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls]
            + glob.glob(os.path.join(fixture, "*.java")))
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        keys = {name: signer.Key(work, name, ["-algorithm", "EC", "-pkeyopt",
                                              "ec_paramgen_curve:P-256"])
                for name in ("ours", "theirs")}
        apks = {}
        for app in ("owner", "friend", "stranger", "guest", "late"):
            linked = os.path.join(work, app + "-u.apk")
            apks[app] = os.path.join(work, app + ".apk")
            run([aapt2, "link", "-o", linked, "--manifest",
                 os.path.join(fixture, "owner.xml" if app == "owner" else "user.xml"),
                 "--rename-manifest-package", PKG + app, "-I", fres[0], compiled])
            run(["zip", "-X", "-0", "-j", "-q", linked, os.path.join(dexdir, "classes.dex")])
            run([zipalign, "-f", "4", linked, apks[app]])
            key = keys["theirs" if app in ("stranger", "guest", "late") else "ours"]
            with open(apks[app], "rb") as fh:
                z = fh.read()
            with open(apks[app], "wb") as fh:
                fh.write(signer.with_block(
                    z, [(signer.V2, signer.block_value(signer.signer(z, key, [0x0201])))]))

        weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
        if weston is None:
            return skip(display)
        if stub_exe:
            bus, address = start_bus(work)
            if bus is None:
                return skip(address)
            conf = os.path.join(work, "config", "xdg-desktop-portal")
            portals = os.path.join(work, "share", "xdg-desktop-portal", "portals")
            os.makedirs(conf)
            os.makedirs(portals)
            with open(os.path.join(conf, "portals.conf"), "w") as fh:
                fh.write("[preferred]\ndefault=a4ltest\n")
            with open(os.path.join(portals, "a4ltest.portal"), "w") as fh:
                fh.write("[portal]\nDBusName=a4l.test.Dialog\n"
                         "Interfaces=org.freedesktop.impl.portal.Access;\n")
            base.update(DBUS_SESSION_BUS_ADDRESS=address,
                        XDG_CONFIG_HOME=os.path.join(work, "config"),
                        XDG_DATA_DIRS=os.path.join(work, "share") + ":" + (
                            os.environ.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share"))
            stub_log = os.path.join(work, "stub.log")
            with open(stub_log, "wb") as log:
                stub = subprocess.Popen([stub_exe, os.path.join(work, "grant"), "100"], env=base,
                                        stdout=log, stderr=subprocess.STDOUT)
            for _ in range(50):
                if "STUB: ready" in open(stub_log).read():
                    break
                time.sleep(0.1)
        sock = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(sock), 0o700)
        state = os.path.join(work, "state")
        broker_log = open(os.path.join(work, "broker.log"), "w+")
        broker = subprocess.Popen([acl, "broker", "--socket=" + sock,
                                   "--uids=" + os.path.join(state, "uids")],
                                  env=base, stdout=broker_log, stderr=subprocess.STDOUT)
        for _ in range(100):
            if os.path.exists(sock) or broker.poll() is not None:
                break
            time.sleep(0.05)

        def start(app, part, *args):
            env = dict(base, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="100", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_AUDIO="null", ACL_BROKER=sock,
                       ACL_BACKGROUND_IDLE_MS=IDLE_MS,
                       XDG_CACHE_HOME=os.path.join(work, app, "cache"),
                       XDG_DATA_HOME=os.path.join(work, app, "data"))
            env.pop("ACL_APP_UID", None)
            env.pop("ACCTS_PART", None)
            if part:
                env["ACCTS_PART"] = part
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

        def owner_starts():
            broker_log.flush()
            with open(broker_log.name) as fh:
                return fh.read().count(f"asked for {PKG}owner: started it")

        code, out = start("owner", "", "--background")
        if code == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        kept = os.path.join(state, "accounts")
        want = [f"{PKG}tokens {PKG}owner", f"{PKG}type {PKG}owner"]
        if not os.path.isfile(kept) or sorted(open(kept).read().splitlines()) != want:
            return fail("the broker does not have the account types' owner", out)
        for app, part in ASKED if stub_exe else PARTS:
            if part in ("all", "look"):
                time.sleep(int(IDLE_MS) / 1000 + 2)  # the owner ends by itself
                before = owner_starts()
            _, out = start(app, part, "--present")
            if part in ("all", "look") and owner_starts() != before:
                return fail("a look at every account started the owner", out)
            said = [line.split("ACCTS: ", 1)[1].strip() for line in out.splitlines()
                    if "ACCTS: " in line]
            if said != [part + " ok"]:
                return fail(f"{app}: {said}", out)
        if stub_exe:
            asked = [ln.split("STUB: dialog ", 1)[1].split(" | It is told")[0]
                     + ln[ln.rindex(" -> "):] for ln in open(stub_log).read().splitlines()
                     if ln.startswith("STUB: dialog ")]
            want = [PKG + app + SAYS + PKG + app + answer
                    for app, answer in (("stranger", " -> 1"), ("guest", " -> 0"),
                                        ("late", " -> 0"))]
            if asked != want:
                return fail(f"asked {asked}", "")
            sys.stdout.write("OK: an app that looks for accounts is asked about once\n")
            return 0
        broker_log.flush()
        broker_log.seek(0)
        blog = broker_log.read()
        if "ACCTS: FAIL" in blog:
            return fail("the owner", "")
        if blog.count(f"asked for {PKG}owner: started it") < 2:
            return fail("the owner was not started again", "")
        # The passwords are for the owner's user alone.
        files = glob.glob(os.path.join(work, "owner", "data", "**", "a4l_accounts.json"),
                          recursive=True)
        if len(files) != 1 or stat.S_IMODE(os.stat(files[0]).st_mode) != 0o600:
            return fail(f"the accounts file: {files}", "")
        for app in ("friend", "stranger"):
            for path in glob.glob(os.path.join(work, app, "data", "**", "a4l_accounts*"),
                                  recursive=True):
                if "secret" in open(path).read():
                    return fail(f"{path} has the password", "")
        sys.stdout.write("OK: accounts added and used through another app's authenticator; an "
                         "app signed with another key sees only what it is shown\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for p in (broker, weston, stub, bus):
            if p is not None and p.poll() is None:
                p.terminate()
                try:
                    p.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    p.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
