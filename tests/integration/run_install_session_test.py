# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/install_session/Main.java. No GPL-3.0
# sources.
#
# Jobs and install sessions. A fixture app schedules jobs, and a4l runs them in the app's
# process: one that is done in onStartJob, one that waits its minimum latency and calls
# jobFinished, one that is cancelled while it runs, one that is replaced before it is due, one
# with work enqueued, and one that asks to run again and does after its backoff. Then it installs
# APKs through PackageInstaller sessions: a base with its dex metadata and a split are checked
# and put in a4l's package directory, and an unsigned file, dex metadata with no APK or that is
# no zip, a file that is no APK, an APK of another package, two bases,
# a split alone, two signers in one session, an empty session, another signer than the installed
# one and a lower version are each refused with PackageInstaller's status for it. A higher
# version is installed beside the first, and the same version again replaces itself. The run
# registers with an app broker that reads the package directory: the fixture's package manager
# then has the installed package, its version, uid, signer and installer, lists it, and the
# fixture's receivers get ACTION_PACKAGE_ADDED and ACTION_PACKAGE_REPLACED. Last, a
# session one run of the app leaves is found by the next run and committed there.
#
# The APKs installed are made here and signed with the Android tree's test keys.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain with apksigner, a render node and a
# Wayland compositor. It starts a headless Weston on its own socket unless
# ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_install_session_test.py <a4l> <android.jar>
import base64
import glob
import hashlib
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

from run_permission_test import start_bus

SKIP = 77

PACKAGE = "com.acl.inst"
TARGET = "com.acl.target"
START = "main=true expedited=false"

CHECKS = [
    "INSTALL: jobs none at first=true",
    f"INSTALL: job now scheduled=1 start 1 now {START} then destroyed pending=false",
    f"INSTALL: job later scheduled=1 listed=true start 2 later {START} waited=true"
    " then destroyed pending=false",
    f"INSTALL: job held start 3 hold {START} listed while running=true cancelled stop 3"
    " then destroyed pending=false",
    f"INSTALL: job replaced start 4 now {START} then destroyed left=0",
    f"INSTALL: job work start 5 work {START} work one/1 two/1 then destroyed pending=false",
    "INSTALL: job for an undeclared service=0",
    "INSTALL: jobs cancelled all 2->0",
    "INSTALL: job periodic ran at once=false keeps the app=false one to run once in an"
    " hour keeps it=true without a broker=false in two=false none=false",
    f"INSTALL: job again start 9 again {START} kept=true start 9 again {START} backoff=true"
    " then destroyed pending=false",
    "INSTALL: sessions none at first=true unknown=true",
    f"INSTALL: session made id>0=true info={TARGET}/Target/true/4/{PACKAGE} mine=1 all=1"
    " active=false",
    "INSTALL: session bad names refused refused refused refused",
    "INSTALL: session staged names=[base.apk, base.dm, feature] commit while open=refused progress=0.8"
    " active=true",
    f"INSTALL: session committed 0/{TARGET}/true gone=true",
    "INSTALL: services rollbacks=0 profiling=false",
    "INSTALL: package before installed=false installer=null listed=1",
    f"INSTALL: package installed version=7 uid=true signers=1 installer={PACKAGE}"
    f" source={PACKAGE} listed=true apps=true own installer=null",
    "INSTALL: package checksums kinds=[2, 8] sha256 same=true unknown=not found",
    "INSTALL: session after the install refused",
    "INSTALL: package updated version=8 same uid=true",
    "INSTALL: package versions [8]",
    f"INSTALL: install a requested downgrade 0/{TARGET}/true versions=[6] version=6",
    "INSTALL: install two at once 0 0 versions=[8]",
    f"INSTALL: install by two signers 5/{TARGET}/true",
    f"INSTALL: install by a rotated key 0/{TARGET}/true versions=[9]",
    f"INSTALL: install by the key before it 5/{TARGET}/true",
    "INSTALL: session in another installer's name refused",
    "INSTALL: package broadcasts a-a+r+a+r+a+r+a+r+a+r+a+r+ first uid=true",
    f"INSTALL: install unsigned 4/{TARGET}/true",
    f"INSTALL: install not an apk 4/{TARGET}/true",
    "INSTALL: install of another package 4/com.acl.other/true",
    f"INSTALL: install two bases 4/{TARGET}/true",
    f"INSTALL: install a split alone 4/{TARGET}/true",
    f"INSTALL: install mixed signers 4/{TARGET}/true",
    f"INSTALL: install a profile of no apk 4/{TARGET}/true",
    f"INSTALL: install a profile that is none 4/{TARGET}/true",
    f"INSTALL: install nothing 4/{TARGET}/true",
    f"INSTALL: install by another signer 5/{TARGET}/true",
    f"INSTALL: install a lower version 4/{TARGET}/true",
    f"INSTALL: install a higher version 0/{TARGET}/true",
    f"INSTALL: install the same version again 0/{TARGET}/true",
    "INSTALL: session abandoned gone=true left=0",
    "INSTALL: session callbacks first=cA progress=true succeeded=7 failed=14 made=21",
    "INSTALL: PASS",
]


# The broker's wire (src/broker/broker.h), for the stand-in app that tells and is told.
BROKER_VERSION = 11
REGISTER, REGISTERED, UNINSTALL, UNINSTALLED, INSTALLED, PACKAGE_CHANGED = 1, 2, 16, 17, 21, 22
ADDED, REPLACED, REMOVED = 0, 1, 2


def wire(*fields):
    out = struct.pack("<I", 1)
    for f in fields:
        if isinstance(f, bytes):
            out += struct.pack("<I", len(f)) + f
        elif isinstance(f, tuple):
            out += struct.pack("<Q", f[1])
        else:
            out += struct.pack("<I", f)
    return out


def package_changes(sock, seconds):
    """The PackageChanged messages that come within `seconds`: (change, package, has uid)."""
    got = []
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        sock.settimeout(max(0.05, end - time.monotonic()))
        try:
            m = sock.recv(4096)
        except OSError:
            break
        if len(m) >= 16 and struct.unpack_from("<II", m) == (1, PACKAGE_CHANGED):
            change, n = struct.unpack_from("<II", m, 8)
            got.append((change, m[16:16 + n].decode(), struct.unpack_from("<I", m, 16 + n)[0] > 0))
            if change == REMOVED:
                break
    return got


def first(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK) or p.endswith(".jar"):
                return p
    return None


def skip(why, out=""):
    sys.stdout.write(f"SKIP: {why}\n{out}")
    return SKIP


def start_weston(runtime_dir, log_path):
    """A headless Weston on a private socket. Returns (process, socket name) or (None, reason)."""
    name = f"a4l-install-test-{os.getpid()}"
    for exe in ("/usr/bin/weston", shutil.which("weston")):
        if not exe or not os.access(exe, os.X_OK):
            continue
        env = {k: v for k, v in os.environ.items() if k != "WAYLAND_DISPLAY"}
        with open(log_path, "wb") as log:
            proc = subprocess.Popen(
                [exe, "--backend=headless", "--renderer=gl", f"--socket={name}",
                 "--idle-time=0"],
                env=env, stdout=log, stderr=log, start_new_session=True)
        for _ in range(50):
            if os.path.exists(os.path.join(runtime_dir, name)):
                return proc, name
            if proc.poll() is not None:
                break
            time.sleep(0.1)
        proc.kill()
    return None, "no headless Weston could be started"


def signer_of(pem_path):
    """SHA-256 of the certificate in a PEM file, as a4l records an APK's signer."""
    with open(pem_path) as fh:
        body = "".join(ln.strip() for ln in fh if "-----" not in ln)
    return hashlib.sha256(base64.b64decode(body)).hexdigest()


def properties(path):
    out = {}
    with open(path) as fh:
        for ln in fh:
            if "=" in ln and not ln.startswith("#"):
                k, v = ln.rstrip("\n").split("=", 1)
                out[k] = v
    return out


def main():
    if len(sys.argv) not in (3, 4):
        sys.stderr.write("usage: run_install_session_test.py <a4l> <android.jar> "
                         "[<acl-permission-stub>]\n")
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
    java = first(os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/java"),
                 os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/java"))
    apksigner = first(os.path.join(root, "prebuilts/sdk/tools/linux/lib/apksigner.jar"))
    keys = os.path.join(root, "build/make/target/product/security")
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac), ("java", java)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    if not apksigner:
        return skip("apksigner.jar not found")
    for key in ("testkey", "platform"):
        if not os.path.isfile(os.path.join(keys, key + ".pk8")):
            return skip(f"test key {key} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-install-")
    # The a4l on PATH is a link to the one under test, as an update leaves it: the entry
    # an install writes names the link.
    os.mkdir(os.path.join(work, "bin"))
    a4l_link = os.path.join(work, "bin", "a4l")
    os.symlink(os.path.realpath(sys.argv[1]), a4l_link)
    os.environ["PATH"] = os.path.dirname(a4l_link) + ":" + os.environ["PATH"]
    weston = None
    broker = None
    stores = []  # the permission store and its bus
    broker_logs = []  # they name what a broker started, each in a session of its own
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402

        def package(name, manifest, dex=None, key=None, also=None, lineage=None):
            """An aligned APK of the manifest (and dex), signed with the key if one is given:
            by a second key too (also), which a lineage file makes the key the first rotated to."""
            d = os.path.join(work, "pkg-" + name)
            os.makedirs(d)
            with open(os.path.join(d, "AndroidManifest.xml"), "wb") as fh:
                fh.write(manifest)
            entries = [os.path.join(d, "AndroidManifest.xml")]
            if dex:
                shutil.copy(dex, os.path.join(d, "classes.dex"))
                entries.append(os.path.join(d, "classes.dex"))
            unaligned = os.path.join(d, "u.apk")
            aligned = os.path.join(d, "a.apk")
            run(["zip", "-X", "-0", "-j", "-q", unaligned] + entries)
            run([zipalign, "-f", "4", unaligned, aligned])
            if key is None:
                return aligned
            signed = os.path.join(d, "s.apk")
            def signer(k):
                return ["--key", os.path.join(keys, k + ".pk8"),
                        "--cert", os.path.join(keys, k + ".x509.pem")]

            # Two keys with no lineage between them sign with the schemes before v3. With
            # one, the second is the key the first rotated to: v3 is its, with the proof.
            more = ["--next-signer"] + signer(also) if also else []
            more += ["--lineage", lineage] if lineage else ["--v3-signing-enabled", "false"] \
                if also else []
            run([java, "-jar", apksigner, "sign"] + signer(key) + more
                + ["--min-sdk-version", "24", "--out", signed, aligned])
            return signed

        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        apks = os.path.join(work, "apks")
        for d in (cls, dexdir, apks):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "install_session/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        # The app that gets installed: its launcher Activity says it runs.
        tcls = os.path.join(work, "tcls")
        tdex = os.path.join(work, "tdex")
        for d in (tcls, tdex):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", tcls,
             os.path.join(fixtures, "install_session/target/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", tdex]
            + glob.glob(os.path.join(tcls, "**/*.class"), recursive=True))
        app = package("app", build_axml(
            utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
            services=[(f"{PACKAGE}.Main$Jobs", [],
                       {"permission": "android.permission.BIND_JOB_SERVICE"}),
                      (f"{PACKAGE}.Main$Watcher", [], {"process": ":watch"})]),
            dex=os.path.join(dexdir, "classes.dex"))

        def target(version=7, split=None):
            # Services for the lookup from another app: one found by its action, one named
            # by class, one not exported, and one with neither a filter nor a word on it.
            return build_axml(utf8=True, package=TARGET, launcher=f"{TARGET}.Main",
                              version_code=version, split=split,
                              activities=[(f"{TARGET}.Main$Link", None,
                                           {"exported": True, "view": "a4ltarget https"})],
                              services=[(f"{TARGET}.Svc", [f"{TARGET}.BIND"]),
                                        (f"{TARGET}.Named", [], {"exported": True}),
                                        (f"{TARGET}.Hidden", [f"{TARGET}.HIDDEN"],
                                         {"exported": False}),
                                        (f"{TARGET}.Plain", [])])

        for name, manifest, key in (
                ("base", target(), "testkey"),
                ("split", target(split="feat"), "testkey"),
                ("split-other-signer", target(split="feat"), "platform"),
                ("other-signer", target(), "platform"),
                ("older", target(version=6), "testkey"),
                ("newer", target(version=8), "testkey"),
                ("update", target(version=8), "testkey"),
                ("unsigned", target(), None)):
            dex = os.path.join(tdex, "classes.dex") if name in ("base", "update") else None
            shutil.copy(package(name, manifest, dex=dex, key=key),
                        os.path.join(apks, name + ".apk"))
        # Version 9 by the two keys together, and by the second as the first's successor;
        # version 10 by the first key again, which the rotation left behind.
        lineage = os.path.join(work, "lineage")

        def key_args(k):
            return ["--key", os.path.join(keys, k + ".pk8"),
                    "--cert", os.path.join(keys, k + ".x509.pem")]

        run([java, "-jar", apksigner, "rotate", "--out", lineage, "--old-signer"]
            + key_args("testkey") + ["--new-signer"] + key_args("platform"))
        shutil.copy(package("two-signers", target(version=9), key="testkey", also="platform"),
                    os.path.join(apks, "two-signers.apk"))
        shutil.copy(package("rotated", target(version=9), key="testkey", also="platform",
                            lineage=lineage),
                    os.path.join(apks, "rotated.apk"))
        shutil.copy(package("newest", target(version=10), key="testkey"),
                    os.path.join(apks, "newest.apk"))
        # The base's dex metadata: a zip with a profile in it, which names the target's
        # Activity and its onCreate, as a store's profile names what an app runs first.
        listed = os.path.join(work, "profile.txt")
        with open(listed, "w") as fh:
            fh.write(f"L{TARGET.replace('.', '/')}/Main;\n"
                     f"HSPL{TARGET.replace('.', '/')}/Main;->onCreate(Landroid/os/Bundle;)V\n")
        prof = os.path.join(work, "primary.prof")
        made = subprocess.run(
            [os.path.join(home, "bin", "profman"), "--create-profile-from=" + listed,
             "--apk=" + os.path.join(apks, "base.apk"), "--dex-location=base.apk",
             "--reference-profile-file=" + prof], capture_output=True, text=True)
        if made.returncode != 0 or not os.path.getsize(prof):
            return skip("profman made no profile", made.stdout + made.stderr)
        with zipfile.ZipFile(os.path.join(apks, "base.dm"), "w") as z:
            z.write(prof, "primary.prof")
        with open(os.path.join(apks, "junk.apk"), "wb") as fh:
            fh.write(b"not an apk " * 400)

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        data = os.path.join(work, "data")

        def launch(packages, phase=None, broker=None, split=False, may_install=True,
                   bus=None):
            env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="90", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_TEST_APKS=apks, ACL_PACKAGES_DIR=packages,
                       XDG_CACHE_HOME=os.path.join(work, "cache"), XDG_DATA_HOME=data)
            # The fixture is no app store: it installs by the user's leave, which the
            # permission store has for it here, or has not.
            env.pop("ACL_ALLOW_DEVICES", None)
            if may_install:
                env["ACL_ALLOW_DEVICES"] = "install-apps"
            env.pop("ACL_TEST_PHASE", None)
            env.pop("ACL_BROKER", None)
            env.pop("ACL_PROCESSES", None)
            if split:
                env["ACL_PROCESSES"] = "split"
            if phase:
                env["ACL_TEST_PHASE"] = phase
            if broker:
                env["ACL_BROKER"] = broker
            if bus:
                env["DBUS_SESSION_BUS_ADDRESS"] = bus
            p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), app, "--verify=off",
                                "--present"], env=env, capture_output=True, text=True,
                               timeout=240)
            return p.returncode, p.stdout + p.stderr

        def said(out):
            return "\n".join(ln[ln.index("INSTALL: "):][:400] for ln in out.splitlines()
                             if "INSTALL: " in ln)

        # The broker the first run registers with: it reads the package directory, and
        # through it the fixture's package manager has what its sessions install.
        packages = os.path.join(work, "packages")
        broker_sock = os.path.join(work, "run", "broker.sock")
        os.mkdir(os.path.dirname(broker_sock), 0o700)
        broker_log = open(os.path.join(work, "broker.log"), "w+")
        broker_logs.append(broker_log)
        broker = subprocess.Popen(
            [acl, "broker", "--socket=" + broker_sock, "--uids=" + os.path.join(work, "uids"),
             "--packages=" + packages],
            stdout=broker_log, stderr=subprocess.STDOUT,
            env=dict(os.environ, WAYLAND_DISPLAY=display))
        for _ in range(100):
            if os.path.exists(broker_sock) or broker.poll() is not None:
                break
            time.sleep(0.05)
        if not os.path.exists(broker_sock):
            broker_log.seek(0)
            sys.stderr.write("FAIL: the broker did not start\n" + broker_log.read())
            return 1
        code, out = launch(packages, broker=broker_sock)
        if code == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        for c in CHECKS:
            if c not in out:
                sys.stderr.write(f"FAIL: missing '{c}'\n{said(out)}\n{out[-4000:]}\n")
                return 1
        if code != 0:
            sys.stderr.write(f"FAIL: exit {code}\n{out[-3000:]}\n")
            return 1

        isa = "arm64" if os.uname().machine == "aarch64" else "x86_64"

        def holds(directory, want, signer):
            """Whether a package's directory has just these versions, each described, the
            APKs byte for byte, and nothing half done beside them. Says what is wrong."""
            home_dir = os.path.join(directory, TARGET)
            if sorted(os.listdir(home_dir)) != sorted(want):
                return f"versions {sorted(os.listdir(home_dir))}"
            for version, files in want.items():
                d = os.path.join(home_dir, version)
                if sorted(n for n in os.listdir(d) if n != "oat") \
                        != sorted(list(files) + ["package.properties"]):
                    return f"version {version} holds {sorted(os.listdir(d))}"
                for stored, source in files.items():
                    with open(os.path.join(d, stored), "rb") as a, \
                            open(os.path.join(apks, source), "rb") as b:
                        if a.read() != b.read():
                            return f"{version}/{stored} is not {source}"
                p = properties(os.path.join(d, "package.properties"))
                told = (p.get("package"), p.get("versionCode"), p.get("signer"),
                        p.get("installer"), sorted(p.get("files", "").split()))
                if told != (TARGET, version, signer, PACKAGE, sorted(files)):
                    return f"version {version} is described as {told}"
            return None

        # What is in the package directory: the last version installed and no other, signed
        # by the key the first rotated to.
        wrong = holds(packages, {"9": {"base.apk": "rotated.apk"}},
                      signer_of(os.path.join(keys, "platform.x509.pem")))
        if wrong:
            sys.stderr.write(f"FAIL: {wrong}\n")
            return 1
        if os.stat(packages).st_mode & 0o077:
            sys.stderr.write("FAIL: the package directory is open to other users\n")
            return 1
        staged = os.path.join(data, "a4l", PACKAGE, "install_sessions")
        if os.listdir(staged):
            sys.stderr.write(f"FAIL: sessions left staged: {os.listdir(staged)}\n")
            return 1

        # A session outlives the run that made it.
        second = os.path.join(work, "packages2")
        code, out = launch(second, "leave")
        left = [ln for ln in out.splitlines() if "INSTALL: left session " in ln]
        if code != 0 or not left or len(os.listdir(staged)) != 1:
            sys.stderr.write(f"FAIL: leaving a session: exit {code}\n{said(out)}\n"
                             f"{out[-3000:]}\n")
            return 1
        sid = left[0].rsplit(" ", 1)[1]
        code, out = launch(second, "find")
        found = (f"INSTALL: found session {sid} {TARGET}/Left names=[base.apk]"
                 f" committed 0/{TARGET}/true")
        if code != 0 or found not in out:
            sys.stderr.write(f"FAIL: missing '{found}': exit {code}\n{said(out)}\n"
                             f"{out[-3000:]}\n")
            return 1
        if not os.path.isfile(os.path.join(second, TARGET, "7", "base.apk")) \
                or os.listdir(staged):
            sys.stderr.write("FAIL: the session found was not installed and cleared\n")
            return 1

        # The app's processes apart: one installs, and the session callback of another,
        # which the broker starts, is told of it.
        third = os.path.join(data, "a4l", "packages")
        code, out = launch(third, "watch", broker=broker_sock, split=True)
        watched = (f"INSTALL: watch 0/{TARGET}/true in {PACKAGE}:watch created=true"
                   f" progress=true finished=f+ here={PACKAGE}")
        if code != 0 or not any(ln.endswith(watched) for ln in out.splitlines()):
            broker_log.seek(0)
            sys.stderr.write(f"FAIL: missing '{watched}': exit {code}\n{said(out)}\n"
                             f"{out[-3000:]}\n{broker_log.read()[-3000:]}\n")
            return 1

        # The install under a broker left the desktop its entry for the target, which has
        # an Activity a launcher starts: the command asks that broker to show the app.
        entry = os.path.join(data, "applications", TARGET + ".desktop")
        try:
            with open(entry) as fh:
                entry_text = fh.read()
        except OSError:
            entry_text = ""
        command = (f'Exec="{a4l_link}" "open" "{TARGET}" "--notify" '
                   f'"--socket={broker_sock}"\n')
        # A build with -Ddesktop_entry=disabled writes none.
        if os.environ.get("ACL_TEST_DESKTOP_ENTRY") == "0":
            if entry_text or os.path.exists(os.path.join(data, "icons")):
                sys.stderr.write(f"FAIL: a build without desktop entries wrote {entry}\n")
                return 1
        elif command not in entry_text or f"X-A4L-Package={TARGET}\n" not in entry_text \
                or "[Desktop Entry]\nType=Application\nName=" not in entry_text:
            sys.stderr.write(f"FAIL: the install wrote no desktop entry with {command}"
                             f"{entry}:\n{entry_text}\n")
            return 1


        # Open: the installer asks for the launch intent of what that run installed and
        # starts it. A broker that reads that run's directory starts the app, which has
        # never run, from there.
        broker.terminate()
        broker.wait(timeout=10)
        sock2 = os.path.join(work, "run2", "broker.sock")
        os.mkdir(os.path.dirname(sock2), 0o700)
        log2 = open(os.path.join(work, "broker2.log"), "w+", errors="replace")
        broker_logs.append(log2)
        # Two packages that ran once and cannot now: the APK of one is gone, and that of the
        # other is not an APK any more.
        launch2 = os.path.join(work, "launch2")
        os.mkdir(launch2, 0o700)
        with open(os.path.join(launch2, "com.acl.gone"), "w") as fh:
            fh.write("apk " + os.path.join(work, "gone.apk") + "\n")
        with open(os.path.join(launch2, "com.acl.junk"), "w") as fh:
            fh.write("apk " + os.path.join(apks, "junk.apk") + "\n")
        broker = subprocess.Popen(
            [acl, "broker", "--socket=" + sock2, "--uids=" + os.path.join(work, "uids"),
             "--packages=" + third, "--launch=" + launch2],
            stdout=log2, stderr=subprocess.STDOUT,
            env=dict(os.environ, WAYLAND_DISPLAY=display, XDG_DATA_HOME=data,
                     XDG_CACHE_HOME=os.path.join(work, "cache")))
        for _ in range(100):
            if os.path.exists(sock2) or broker.poll() is not None:
                break
            time.sleep(0.05)
        # What the run before installed is compiled by now, or soon: with the profile that
        # came with it, beside the APK where ART looks, by a process the installer does
        # not wait for, which leaves nothing else there.
        oat3 = os.path.join(third, TARGET, "7", "oat", isa, "base.odex")
        for _ in range(300):
            # The note of the runtime it was compiled for comes last.
            if os.path.isfile(oat3[:-4] + "key"):
                break
            time.sleep(0.2)
        if sorted(os.listdir(os.path.dirname(oat3))) != ["base.key", "base.odex", "base.vdex"]:
            sys.stderr.write(f"FAIL: beside the compiled code: "
                             f"{os.listdir(os.path.dirname(oat3))}\n")
            return 1
        wrong = holds(third, {"7": {"base.apk": "base.apk", "base.dm": "base.dm"}},
                      signer_of(os.path.join(keys, "testkey.x509.pem")))
        if wrong:
            sys.stderr.write(f"FAIL: {wrong}\n")
            return 1
        code, out = launch(third, "open", broker=sock2)
        opened = f"INSTALL: open intent {TARGET}/{TARGET}.Main none for another=true"
        resolved = (f"INSTALL: open resolves {TARGET}/{TARGET}.Main exported=true listed=1"
                    " by package=true another class=false")
        looked = (f"INSTALL: open services [{TARGET}/{TARGET}.Svc] by class="
                  f"[{TARGET}/{TARGET}.Named] resolved=true hidden=[] unfiltered=[]"
                  " no action=[] not installed=[]")
        # A bind to the one whose APK is gone is refused at once; a bind to the one that
        # cannot start says yes, and the connection is told when the start has failed.
        bound = "INSTALL: open bind gone=false junk=true/died"
        if code != 0 or opened not in out or resolved not in out or looked not in out \
                or bound not in out or "INSTALL: open started=true" not in out:
            sys.stderr.write(f"FAIL: missing '{opened}': exit {code}\n{said(out)}\n"
                             f"{out[-3000:]}\n")
            return 1
        ran = (f"INSTALL: target created version=7 from "
               f"{os.path.join(third, TARGET, '7', 'base.apk')}")
        text = ""
        for _ in range(240):
            log2.seek(0)
            text = log2.read()
            if ran in text:
                break
            time.sleep(0.25)
        # The target ran its compiled code: ART mapped the odex file beside its APK.
        for _ in range(40):
            if "INSTALL: target compiled=" in text:
                break
            time.sleep(0.25)
            log2.seek(0)
            text = log2.read()
        if "INSTALL: target compiled=true" not in text:
            sys.stderr.write(f"FAIL: the target did not run its compiled code "
                             f"(odex there: {os.path.isfile(oat3)})\n{text[-4000:]}\n")
            return 1
        if ran not in text or f"{TARGET} is installed and has not run" not in text:
            sys.stderr.write(f"FAIL: missing '{ran}'\n{text[-4000:]}\n")
            return 1

        # By name: `a4l run <package>` starts what is installed, with no broker and no
        # path given. A package that is not installed is refused.
        named = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="20", ACL_BIN=acl,
                     ACL_PRESENT_GPU="1", ACL_PACKAGES_DIR=third, ACL_RUN_NAME=TARGET,
                     XDG_CACHE_HOME=os.path.join(work, "cache"), XDG_DATA_HOME=data)
        for k in ("ACL_BROKER", "ACL_PROCESSES", "ACL_TEST_PHASE"):
            named.pop(k, None)
        installed_base = os.path.join(third, TARGET, "7", "base.apk")
        runner = [os.path.join(src_root, "tools/run-apk.sh"), installed_base, "--verify=off",
                  "--present"]
        p = subprocess.run(runner, env=named, capture_output=True, text=True, timeout=120)
        by_name = p.stdout + p.stderr
        if ran not in by_name or f"{TARGET} is installed: running {installed_base}" \
                not in by_name:
            sys.stderr.write(f"FAIL: `a4l run {TARGET}` did not start the installed app\n"
                             f"{by_name[-3000:]}\n")
            return 1
        p = subprocess.run(runner, env=dict(named, ACL_RUN_NAME="com.acl.absent"),
                           capture_output=True, text=True, timeout=120)
        if p.returncode == 0 or "com.acl.absent is not installed in " + third \
                not in p.stdout + p.stderr:
            sys.stderr.write(f"FAIL: a package that is not installed: exit {p.returncode}\n"
                             f"{(p.stdout + p.stderr)[-1500:]}\n")
            return 1

        # Uninstall, with the target still running from the Open above: the installer may,
        # the broker stops the target and its data goes with it. A package whose
        # description names another installer stays.
        target_data = os.path.join(data, "a4l", TARGET)
        other = os.path.join(third, "com.acl.byother", "3")
        os.makedirs(other)
        shutil.copy(os.path.join(apks, "base.apk"), os.path.join(other, "base.apk"))
        with open(os.path.join(other, "package.properties"), "w") as fh:
            fh.write("package=com.acl.byother\nversionCode=3\ninstaller=com.acl.other\n")
        if not os.path.isdir(target_data):
            sys.stderr.write(f"FAIL: the target that ran left no data at {target_data}\n")
            return 1
        running = re.search(rf"app \d+: {re.escape(TARGET)} pid (\d+)", text)
        # What an uninstall that was cut short left in the data home goes with this one.
        os.makedirs(os.path.join(data, "a4l", ".gone.com.acl.cut.1.1", "files"))
        # Receivers in other apps. A stand-in for the app that installed com.acl.byother
        # tells the broker of it, of an update of a second package, and uninstalls that one:
        # the target, which runs, drops what it kept and hears what Android would send. A
        # package the stand-in did not install is not announced for it.
        gone_pkg = os.path.join(third, "com.acl.gone", "1")
        os.makedirs(gone_pkg)
        shutil.copy(os.path.join(apks, "base.apk"), os.path.join(gone_pkg, "base.apk"))
        with open(os.path.join(gone_pkg, "package.properties"), "w") as fh:
            fh.write("package=com.acl.gone\nversionCode=1\ninstaller=com.acl.other\n")
        # Its data, with no launch record that says where: in the broker's own data home.
        gone_data = os.path.join(data, "a4l", "com.acl.gone")
        os.makedirs(os.path.join(gone_data, "files"))
        other_app = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        other_app.settimeout(10)
        other_app.connect(sock2)
        other_app.send(wire(REGISTER, BROKER_VERSION, b"com.acl.other", b"", b"", 0, 0))
        if struct.unpack_from("<II", other_app.recv(4096)) != (1, REGISTERED):
            sys.stderr.write("FAIL: the stand-in app was not registered\n")
            return 1
        other_app.send(wire(INSTALLED, TARGET.encode(), 1))  # not its to tell
        other_app.send(wire(INSTALLED, b"com.acl.byother", 0))
        other_app.send(wire(INSTALLED, b"com.acl.gone", 1))
        other_app.send(wire(UNINSTALL, ("q", 7), b"com.acl.gone"))
        heard = [
            "INSTALL: target heard PACKAGE_ADDED com.acl.byother replacing=false"
            " data_removed=false uid=false async=true",
            "INSTALL: target heard PACKAGE_ADDED com.acl.gone replacing=true"
            " data_removed=false uid=false async=true",
            "INSTALL: target heard PACKAGE_REPLACED com.acl.gone replacing=true"
            " data_removed=false uid=false async=true",
            "INSTALL: target heard PACKAGE_REMOVED com.acl.gone replacing=false"
            " data_removed=true uid=false async=true",
            "INSTALL: target heard PACKAGE_FULLY_REMOVED com.acl.gone replacing=false"
            " data_removed=false uid=false async=true",
        ]
        for _ in range(80):
            log2.seek(0)
            text = log2.read()
            if all(h in text for h in heard):
                break
            time.sleep(0.25)
        missing = [h for h in heard if h not in text]
        if missing or text.count("INSTALL: target heard ") != len(heard) \
                or f"com.acl.other is not heard on {TARGET}" not in text:
            sys.stderr.write(f"FAIL: package broadcasts to another app: missing {missing}\n"
                             + "\n".join(ln for ln in text.splitlines()
                                         if "target heard" in ln or "told that" in ln
                                         or "not heard" in ln) + "\n")
            return 1
        if os.path.exists(gone_data):
            sys.stderr.write(f"FAIL: the uninstall left {gone_data}\n")
            return 1
        # What the user said about the target goes with it, from a store that stands in for
        # the desktop's.
        address = None
        if len(sys.argv) == 4:
            bus, address = start_bus(work)
            if bus is None:
                return skip(address)
            stores.append(bus)
            stub_log = os.path.join(work, "stub.log")
            with open(stub_log, "wb") as log:
                stores.append(subprocess.Popen(
                    [sys.argv[3], os.path.join(work, "grant"), "0"], stdout=log,
                    stderr=subprocess.STDOUT,
                    env=dict(os.environ, DBUS_SESSION_BUS_ADDRESS=address)))
            for _ in range(50):
                if "STUB: ready" in open(stub_log).read():
                    break
                time.sleep(0.1)
        code, out = launch(third, "uninstall", broker=sock2, bus=address)
        if address:
            with open(stub_log) as fh:
                cleared = [ln.split()[2:] for ln in fh if ln.startswith("STUB: delete ")]
            want = [["a4l-refused", "location", TARGET], ["devices", "accounts", TARGET],
                    ["devices", "camera", TARGET], ["location", "location", TARGET],
                    ["notifications", "notification", TARGET]]
            if any(w not in cleared for w in want) or any(c[2] != TARGET for c in cleared):
                sys.stderr.write(f"FAIL: of the user's answers the uninstall cleared {cleared}\n")
                return 1
        # The stand-in, another app, is told that the fixture removed the target, with
        # the uid it had; the answer to its own uninstall came first.
        told = package_changes(other_app, 5)
        other_app.close()
        if told != [(REMOVED, TARGET, True)]:
            sys.stderr.write(f"FAIL: another app was told {told} of the uninstall\n")
            return 1
        for want in ("INSTALL: uninstall of another's 2/com.acl.byother",
                     f"INSTALL: uninstall 0/{TARGET} before=true after=false known=false intent=false"
                     f" removed=true again 1/{TARGET}"):
            if code != 0 or want not in out:
                log2.seek(0)
                sys.stderr.write(f"FAIL: missing '{want}': exit {code}\n{said(out)}\n"
                                 f"{out[-3000:]}\n{log2.read()[-3000:]}\n")
                return 1
        if os.path.exists(entry):
            sys.stderr.write(f"FAIL: the uninstall left the desktop entry {entry}\n")
            return 1
        log2.seek(0)
        text = log2.read()
        # The package and its data are out of sight when the answer is; what was set
        # aside is deleted by a child of the broker's, soon after.
        if os.path.exists(os.path.join(third, TARGET)) or os.path.exists(target_data):
            sys.stderr.write("FAIL: the uninstall answered with the package still there\n")
            return 1
        for _ in range(100):
            left = sorted(os.listdir(third))
            aside = [n for n in os.listdir(os.path.dirname(target_data))
                     if n.startswith(".gone.")]
            if left == [".lock", "com.acl.byother"] and not aside:
                break
            time.sleep(0.1)
        if left != [".lock", "com.acl.byother"] or aside or os.path.exists(target_data):
            sys.stderr.write(f"FAIL: after the uninstall the directory holds {left}, data "
                             f"{os.path.exists(target_data)}\n")
            return 1
        if f"uninstalled {TARGET}: 1 process(es) stopped" not in text or not running \
                or os.path.exists(f"/proc/{running.group(1)}"):
            sys.stderr.write(f"FAIL: the running target was not stopped\n{text[-3000:]}\n")
            return 1

        # The hidden PackageManager.deletePackage, which the Play Store uninstalls with:
        # installed again, then removed, the result to its observer.
        code, out = launch(third, "delete", broker=sock2)
        deleted = (f"INSTALL: delete after install 0/{TARGET}/true: {TARGET}/1 before=true"
                   f" after=false again {TARGET}/-1")
        if code != 0 or deleted not in out or os.path.exists(os.path.join(third, TARGET)):
            sys.stderr.write(f"FAIL: missing '{deleted}': exit {code}\n{said(out)}\n"
                             f"{out[-3000:]}\n")
            return 1
        if os.path.exists(entry):
            sys.stderr.write(f"FAIL: deletePackage left the desktop entry {entry}\n")
            return 1

        # `a4l open`, the desktop entry's command. The target is put in the package
        # directory again, by the fixture as its description has it, and has no launch
        # record: the broker starts it as its installer was started, and it shows the
        # Activity a launcher starts. Asked again, the app that runs is told, and keeps
        # the screen it has open.
        again = os.path.join(third, TARGET, "7")
        os.makedirs(again)
        shutil.copy(os.path.join(apks, "base.apk"), os.path.join(again, "base.apk"))
        with open(os.path.join(again, "package.properties"), "w") as fh:
            fh.write(f"package={TARGET}\nversionCode=7\ninstaller={PACKAGE}\n"
                     f"signer={signer_of(os.path.join(keys, 'testkey.x509.pem'))}\n")

        def ask(package, sock, *more):
            p = subprocess.run([acl, "open", package, "--socket=" + sock, *more],
                               capture_output=True, text=True, timeout=30)
            return p.returncode, p.stdout + p.stderr

        def broker_says(want, more_than):
            seen = ""
            for _ in range(240):
                log2.seek(0)
                seen = log2.read()
                if seen.count(want) > more_than:
                    break
                time.sleep(0.25)
            return seen.count(want) > more_than, seen

        log2.seek(0)
        before = log2.read()
        shows = f"services: asked to show: {TARGET}.Main"
        code, out = ask(TARGET, sock2)
        for want in (f"{TARGET} is installed and has not run: started as {PACKAGE} was",
                     f"asked for {TARGET}: started it, pid", ran, shows):
            ok, text = broker_says(want, before.count(want))
            if code != 0 or not ok:
                sys.stderr.write(f"FAIL: `a4l open {TARGET}`: exit {code}, missing "
                                 f"'{want}'\n{out}\n{text[-4000:]}\n")
                return 1
        code, out = ask(TARGET, sock2)
        for want in (f"asked for {TARGET}: it runs, and is asked to show",
                     "services: asked to show: a screen is open"):
            ok, text = broker_says(want, before.count(want))
            if code != 0 or not ok:
                sys.stderr.write(f"FAIL: `a4l open {TARGET}` of the app that runs: exit "
                                 f"{code}, missing '{want}'\n{out}\n{text[-4000:]}\n")
                return 1
        # With a link, the Activity of the app that takes it is started with it, over the
        # screen that is open. The broker does not log the link. A link the app has no
        # Activity for shows the app, as none would; one that is no link is refused by
        # the command.
        link = "a4ltarget://page?id=42"
        code, out = ask(TARGET, sock2, "--view=" + link)
        for want in (f"asked for {TARGET}: it runs, and is asked to open a link",
                     f"services: asked to open a a4ltarget link: {TARGET}.Main$Link",
                     f"INSTALL: target link android.intent.action.VIEW {link} "
                     "browsable=true"):
            ok, text = broker_says(want, before.count(want))
            if code != 0 or not ok:
                sys.stderr.write(f"FAIL: `a4l open {TARGET} --view=`: exit {code}, missing "
                                 f"'{want}'\n{out}\n{text[-4000:]}\n")
                return 1
        if "page?id=42" in text.replace(f"VIEW {link}", ""):
            sys.stderr.write(f"FAIL: the link was logged\n{text[-4000:]}\n")
            return 1
        # A web link too, where the app is named and takes them, as a browser does. The same
        # link with no app named is for the desktop's browser, whatever the app takes.
        code, out = ask(TARGET, sock2, "--view=https://example.com/a")
        for want in (f"services: asked to open a https link: {TARGET}.Main$Link",
                     "INSTALL: target link android.intent.action.VIEW https://example.com/a "
                     "browsable=true own=true unnamed=org.acl.browser"):
            ok, text = broker_says(want, before.count(want))
            if code != 0 or not ok:
                sys.stderr.write(f"FAIL: a web link for the app: exit {code}, missing "
                                 f"'{want}'\n{out}\n{text[-4000:]}\n")
                return 1
        code, out = ask(TARGET, sock2, "--view=other://x")
        want = "asked to open a other link, and the app has no Activity for it"
        ok, text = broker_says(want, before.count(want))
        if code != 0 or not ok:
            sys.stderr.write(f"FAIL: a link the app does not take: exit {code}\n{out}\n"
                             f"{text[-4000:]}\n")
            return 1
        code, out = ask(TARGET, sock2, "--view=no link")
        if code == 0 or "usage: a4l open" not in out:
            sys.stderr.write(f"FAIL: `--view=no link` was taken: exit {code}\n{out}\n")
            return 1
        # Without the user's leave, which with no permission store and no dialog it
        # cannot get: nothing is installed and nothing removed, and each says why.
        log2.seek(0)
        before = log2.read()
        code, out = launch(third, "refused", broker=sock2, may_install=False)
        want = (f"INSTALL: install not allowed 3/{TARGET}/true uninstall not allowed "
                f"3/{TARGET}")
        if code != 0 or want not in out:
            sys.stderr.write(f"FAIL: missing '{want}': exit {code}\n{said(out)}\n"
                             f"{out[-3000:]}\n")
            return 1
        if os.listdir(os.path.join(third, TARGET)) != ["7"]:
            sys.stderr.write(f"FAIL: versions {os.listdir(os.path.join(third, TARGET))}\n")
            return 1

        # An update of the target while it runs: its process runs code that is no longer
        # the package's. The broker stops it, as Android stops a package it updates, and
        # starts it again from the version installed.
        log2.seek(0)
        before = log2.read()
        was = re.findall(rf"app \d+: {re.escape(TARGET)} pid (\d+)", before)[-1]
        code, out = launch(third, "update", broker=sock2)
        if code != 0 or f"INSTALL: update 0/{TARGET}/true" not in out:
            sys.stderr.write(f"FAIL: the update: exit {code}\n{said(out)}\n{out[-3000:]}\n")
            return 1
        # It is started as any app the broker starts is, with no screen: asked to show
        # one, it is the new version that does.
        registered = f": {TARGET} pid "
        for want in (f"{PACKAGE} replaced {TARGET}: 1 process(es) stopped, started again",
                     registered):
            ok, text = broker_says(want, before.count(want))
            if not ok:
                sys.stderr.write(f"FAIL: after the update, missing '{want}'\n"
                                 f"{text[-4000:]}\n")
                return 1
        code, out = ask(TARGET, sock2)
        want = (f"INSTALL: target created version=8 from "
                f"{os.path.join(third, TARGET, '8', 'base.apk')}")
        ok, text = broker_says(want, 0)
        if code != 0 or not ok:
            sys.stderr.write(f"FAIL: the target after the update: exit {code}, missing "
                             f"'{want}'\n{out}\n{text[-4000:]}\n")
            return 1
        if os.path.exists(f"/proc/{was}"):
            sys.stderr.write(f"FAIL: the target of the version before still runs ({was})\n")
            return 1
        if os.listdir(os.path.join(third, TARGET)) != ["8"]:
            sys.stderr.write(f"FAIL: versions {os.listdir(os.path.join(third, TARGET))}\n")
            return 1

        # A package the broker does not know, and a socket no broker listens on (the first
        # broker's, which the entry above named): each is said, and nothing is started.
        code, out = ask("com.acl.absent", sock2)
        if code != 1 or "open: com.acl.absent is not installed" not in out:
            sys.stderr.write(f"FAIL: `a4l open` of a package not installed: exit {code}\n"
                             f"{out}\n")
            return 1
        code, out = ask(TARGET, broker_sock)
        if code != 1 or "open: no broker runs on " + broker_sock not in out:
            sys.stderr.write(f"FAIL: `a4l open` with no broker: exit {code}\n{out}\n")
            return 1
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for p in reversed(stores):
            p.terminate()
            p.wait(timeout=10)
        if broker is not None and broker.poll() is None:
            broker.terminate()
            try:
                broker.wait(timeout=10)
            except subprocess.TimeoutExpired:
                broker.kill()
                broker.wait()
        for log in broker_logs:
            log.seek(0)
            for pid in re.findall(r"started it, pid (\d+)", log.read()):
                try:
                    os.killpg(int(pid), signal.SIGKILL)
                except OSError:
                    pass
            log.close()
        if weston is not None:
            # SIGTERM, so Weston removes its socket and lock file.
            weston.terminate()
            try:
                weston.wait(timeout=10)
            except subprocess.TimeoutExpired:
                weston.kill()
                weston.wait()
        shutil.rmtree(work, ignore_errors=True)

    sys.stdout.write("OK: jobs ran in the app's process, and install sessions were staged, "
                     "checked, installed or refused, and found again by a later run\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
