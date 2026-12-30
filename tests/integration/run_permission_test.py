# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/permission/Main.java. No GPL-3.0 sources.
#
# The microphone permission follows the desktop's permission store. A fixture app reads
# RECORD_AUDIO through checkSelfPermission, checkPermission, PackageManager.checkPermission
# and its PackageInfo, and asks for it with requestPermissions. The test runs a private
# session bus with a stand-in store (acl-permission-stub) on it, which has no entry for the
# app until the app creates a file and says yes after that. The checks: every reading is a
# denial before and a grant after, CAMERA is granted throughout, reading SMS follows the store
# and sending, which the store never allows, stays denied. The store was asked about these
# three for this package and nothing else, under the ID of the desktop entry
# tools/desktop-entry.sh writes for it. Notifications are off while the store says no.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node, a Wayland
# compositor and dbus-daemon. It starts a headless Weston on its own socket unless
# ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# With "ask" the app is tests/fixtures/permission_ask/Main.java and the stand-in is the
# desktop's dialog too. The user closes the first one, denies SMS and allows the microphone and the
# camera, which cannot be opened before that.
# The app is tapped all along, and gets no touch while a dialog is up.
# The checks: a dialog for each question the store has no answer to and for no other, none for
# a permission the manifest does not have, the answer stored and in force at once, and the
# app's main thread running while the user is asked.
#
# "opened" is "ask" with the app started without a window and then shown, as its desktop entry
# does, under a headless Mutter, which has xdg-foreign: each dialog names the app's window, so
# that the compositor keeps it over that. Without Mutter it is skipped.
#
# With "area" and "before" it is tests/fixtures/permission_location/Main.java. "area": the app
# may ask for the approximate position only, and gets no other. "before": the app has data from
# before a4l asked about the camera and the position, so a4l asks at its next start, and only at
# that one, though the first dialog is closed without an answer.
#
# Usage: run_permission_test.py <a4l> <android.jar> <acl-permission-stub> [ask|area|before|opened]
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_notify_test import first, skip, start_bus, start_weston, stop

SKIP = 77

PACKAGE = "com.acl.permission"

# Lines the fixture logs, in order. -1 is PERMISSION_DENIED, 0 PERMISSION_GRANTED.
CHECKS = [
    "PERM: before self -1 uid -1 pm -1 camera -1 declared RECORD_AUDIO=false CAMERA=false",
    # Notifications: off where the store says no, and on where it says yes. Bluetooth is
    # refused until the store allows it; the call state is not, as there is no modem to ask
    # (run_calls_app_test.py has one).
    "PERM: before sms READ_SMS=-1 RECEIVE_SMS=-1 SEND_SMS=-1 bluetooth denied call ok "
    "notifications -1 false",
    "PERM: request 7 2 names mic -1 camera -1",
    "PERM: after self 0 uid 0 pm 0 camera 0 declared RECORD_AUDIO=true CAMERA=true",
    "PERM: after sms READ_SMS=0 RECEIVE_SMS=0 SEND_SMS=-1 bluetooth ok call ok "
    "notifications 0 true",
    "PERM: request 8 2 names mic 0 camera 0",
    "PERM: PASS",
]
ASKED = [f"STUB: get devices {device} {PACKAGE} -> {answer}"
         for device, answer in (("microphone", "unset"), ("microphone", "yes"),
                                ("camera", "unset"), ("camera", "yes"),
                                ("sms-read", "unset"), ("sms-read", "yes"),
                                ("nearby", "unset"), ("nearby", "yes"),
                                ("sms-send", "unset"))] + [
    f"STUB: get notifications notification {PACKAGE} -> {answer}" for answer in ("no", "yes")]

ASK_PACKAGE = "com.acl.permissionask"
ASK_CHECKS = [line for lines in (
    ("PERM: before camera: Fail to connect to camera service", "PERM: notifications 0 true"),
    ("PERM: request 1 RECORD_AUDIO=-1/-1 rationale false", "PERM: ticks 1 many"),
    ("PERM: request 2 READ_SMS=-1/-1 RECEIVE_SMS=-1/-1 rationale true", "PERM: ticks 2 many"),
    ("PERM: request 3 READ_SMS=-1/-1 rationale false", "PERM: ticks 3 many"),
    ("PERM: request 4 READ_SMS=-1/-1 rationale false", "PERM: paused 0 resumed 1 at 4"),
    # Paused and resumed around an answer that allows something, and only then.
    ("PERM: request 5 RECORD_AUDIO=0/0 CAMERA=0/0 rationale false",
     "PERM: paused 1 resumed 1 at 5", "PERM: ticks 5 many"),
    ("PERM: request 6 RECORD_AUDIO=0/0", "PERM: paused 1 resumed 2 at 6"),
    ("PERM: request 7 SEND_SMS=-1/-1 rationale false", "PERM: settings page true",
     # The result comes before onResume, as on Android.
     "PERM: from settings 0 READ_SMS=0 rationale false resumed 2 started 2"),
    ("PERM: after camera: Camera initialization failed", "PERM: op 0 scan listener there",
     "PERM: touches while asked 0", "PERM: touched after the questions true",
     "PERM: PASS")) for line in lines]
MIC = f"STUB: dialog {ASK_PACKAGE} | Allow Ask Test to use the microphone? | " \
      f"Android app: {ASK_PACKAGE} |  -> "
SMS = f"STUB: dialog {ASK_PACKAGE} | Allow Ask Test to read your text messages? | " \
      f"Android app: {ASK_PACKAGE} | This includes messages with sign-in codes. -> "
ASK_SEEN = [
    MIC + "2",
    # The first no is not final, and the second is.
    SMS + "1",
    f"STUB: set a4l-refused sms-read {ASK_PACKAGE} once create=1",
    SMS + "1",
    f"STUB: set devices sms-read {ASK_PACKAGE} no create=1",
    f"STUB: delete a4l-refused sms-read {ASK_PACKAGE}",
    MIC + "0",
    f"STUB: set devices microphone {ASK_PACKAGE} yes create=1",
    f"STUB: dialog {ASK_PACKAGE} | Allow Ask Test to use the camera? | "
    f"Android app: {ASK_PACKAGE} |  -> 0",
    f"STUB: set devices camera {ASK_PACKAGE} yes create=1",
    # The app's settings page.
    SMS + "0",
    f"STUB: set devices sms-read {ASK_PACKAGE} yes create=1",
]


LOCATION_PACKAGE = "com.acl.permissionlocation"
PERMISSION = "android.permission."
COMMON = {"permissions": ["RECORD_AUDIO", "CAMERA"], "answers": None, "seen": None,
          "label": "Example", "before": False, "data": False, "target": 33}
# answers: the user's, as acl-permission-stub takes them. seen: the dialogs and the changes to
# the store, in order.
CASES = {
    "store": {"package": PACKAGE, "fixture": "permission", "checks": CHECKS},
    "ask": {"package": ASK_PACKAGE, "fixture": "permission_ask", "label": "Ask Test",
            "permissions": ["RECORD_AUDIO", "CAMERA", "READ_SMS", "RECEIVE_SMS"],
            "answers": "211000", "data": True, "checks": ASK_CHECKS, "seen": ASK_SEEN},
    "opened": {"package": ASK_PACKAGE, "fixture": "permission_ask", "label": "Ask Test",
               "permissions": ["RECORD_AUDIO", "CAMERA", "READ_SMS", "RECEIVE_SMS"],
               "answers": "211000", "data": True, "checks": ASK_CHECKS, "seen": ASK_SEEN},
    "area": {"package": LOCATION_PACKAGE, "fixture": "permission_location",
             "permissions": ["ACCESS_COARSE_LOCATION"], "answers": "0",
             "checks": ["PERM: before fine -1 coarse -1 last refused satellites refused",
                        "PERM: request 0",
                        "PERM: after fine -1 coarse 0 last answered satellites refused",
                        "PERM: fix exact false within its accuracy true accuracy 2000",
                        "PERM: PASS"],
             "seen": [f"STUB: dialog {LOCATION_PACKAGE} | Allow Example to use your approximate "
                      f"location? | Android app: {LOCATION_PACKAGE} | It is told the area you are "
                      "in, about 2 km wide. -> 0",
                      f"STUB: set location location {LOCATION_PACKAGE} NEIGHBORHOOD create=1"]},
    "before": {"package": LOCATION_PACKAGE, "fixture": "permission_location", "before": True,
               "target": 22, "data": True,
               "permissions": ["CAMERA", "ACCESS_FINE_LOCATION", "ACCESS_COARSE_LOCATION"],
               "answers": "10",
               "checks": ["PERM: after fine 0 coarse 0 last answered satellites answered",
                          "PERM: fix exact true within its accuracy true accuracy 5",
                          "PERM: PASS"],
               "seen": [f"STUB: dialog {LOCATION_PACKAGE} | Allow Example to use the camera? | "
                        f"Android app: {LOCATION_PACKAGE} |  -> 1",
                        f"STUB: set a4l-refused camera {LOCATION_PACKAGE} once create=1",
                        f"STUB: dialog {LOCATION_PACKAGE} | Allow Example to use your location? | "
                        f"Android app: {LOCATION_PACKAGE} |  -> 0",
                        f"STUB: set location location {LOCATION_PACKAGE} EXACT create=1"]},
}


def start_mutter(bus_env, runtime_dir, log_path):
    """A headless Mutter on a private socket. (process, socket name) or (None, reason)."""
    exe = shutil.which("mutter")
    if not exe:
        return None, "no mutter"
    name = f"a4l-permission-mutter-{os.getpid()}"
    env = {k: v for k, v in bus_env.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY")}
    with open(log_path, "wb") as log:
        proc = subprocess.Popen(
            [exe, "--headless", "--no-x11", f"--wayland-display={name}",
             "--virtual-monitor=1024x640"],
            env=env, stdout=log, stderr=log, start_new_session=True)
    for _ in range(100):
        if os.path.exists(os.path.join(runtime_dir, name)):
            return proc, name
        if proc.poll() is not None:
            break
        time.sleep(0.1)
    stop(proc)
    return None, "no headless Mutter could be started"


def run_opened(acl, cmd, env, work, package):
    """The app started without a window, then shown. (exit status, output)."""
    sock = os.path.join(work, "broker", "s")
    os.mkdir(os.path.dirname(sock), 0o700)
    log = os.path.join(work, "app.log")
    broker = app = None
    try:
        with open(os.path.join(work, "broker.log"), "wb") as fh:
            broker = subprocess.Popen(
                [acl, "broker", "--socket=" + sock, "--uids=" + os.path.join(work, "uids")],
                env=env, stdout=fh, stderr=subprocess.STDOUT, start_new_session=True)
        for _ in range(100):
            if os.path.exists(sock) or broker.poll() is not None:
                break
            time.sleep(0.05)
        with open(log, "wb") as fh:
            app = subprocess.Popen(cmd + ["--background"], env=dict(env, ACL_BROKER=sock),
                                   stdout=fh, stderr=subprocess.STDOUT, start_new_session=True)

        def said(what):
            with open(log, errors="replace") as fh:
                return what in fh.read()
        end = time.monotonic() + 60
        while time.monotonic() < end and app.poll() is None \
                and not said("running in the background"):
            time.sleep(0.1)
        while time.monotonic() < end and app.poll() is None and not said("asked to show"):
            subprocess.run([acl, "open", "--socket=" + sock, package], env=env,
                           capture_output=True, timeout=20)
            time.sleep(0.5)
        while time.monotonic() < end and app.poll() is None and not said("PERM: PASS"):
            time.sleep(0.1)
    finally:
        stop(app)
        stop(broker)
    with open(log, errors="replace") as fh:
        return app.returncode, fh.read()


def main():
    name = sys.argv[4] if len(sys.argv) == 5 else "store"
    if len(sys.argv) not in (4, 5) or name not in CASES:
        sys.stderr.write("usage: run_permission_test.py <a4l> <android.jar> "
                         "<acl-permission-stub> [ask|area|before|opened]\n")
        return 2
    case = dict(COMMON, **CASES[name])
    package = case["package"]
    acl, android_jar, stub_exe = sys.argv[1], sys.argv[2], sys.argv[3]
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
    for what, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{what} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-permission-")
    weston = bus = stub = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, case["fixture"], "Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=package, launcher=f"{package}.Main",
                                label=case["label"], target_sdk=case["target"],
                                permissions=[PERMISSION + p for p in case["permissions"]]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "permission.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        bus, address = start_bus(work)
        if bus is None:
            return skip(address)
        # ACL_ALLOW_DEVICES would grant the microphone whatever the store says.
        bus_env = {k: v for k, v in os.environ.items() if k != "ACL_ALLOW_DEVICES"}
        bus_env["DBUS_SESSION_BUS_ADDRESS"] = address
        data = os.path.join(work, "data")
        grant = os.path.join(data, "a4l", package, "files", "grant")
        stub_log = os.path.join(work, "stub.log")
        if case["answers"]:
            # A desktop of the test's own, so that no dialog of the real one is found.
            conf = os.path.join(work, "config", "xdg-desktop-portal")
            portals = os.path.join(work, "share", "xdg-desktop-portal", "portals")
            os.makedirs(conf)
            os.makedirs(portals)
            with open(os.path.join(conf, "portals.conf"), "w") as fh:
                fh.write("[preferred]\ndefault=a4ltest\n")
            with open(os.path.join(portals, "a4ltest.portal"), "w") as fh:
                fh.write("[portal]\nDBusName=a4l.test.Dialog\n"
                         "Interfaces=org.freedesktop.impl.portal.Access;\n")
            bus_env["XDG_CONFIG_HOME"] = os.path.join(work, "config")
            bus_env["XDG_DATA_DIRS"] = os.path.join(work, "share") + ":" + (
                os.environ.get("XDG_DATA_DIRS") or "/usr/local/share:/usr/share")
        with open(stub_log, "wb") as log:
            answers = [case["answers"]] if case["answers"] else []
            stub = subprocess.Popen([stub_exe, grant] + answers,
                                    env=bus_env, stdout=log,
                                    stderr=subprocess.STDOUT, start_new_session=True)
        for _ in range(50):
            with open(stub_log) as fh:
                if "STUB: ready" in fh.read():
                    break
            if stub.poll() is not None:
                with open(stub_log) as fh:
                    sys.stderr.write(f"FAIL: the stand-in store exited\n{fh.read()}\n")
                return 1
            time.sleep(0.1)

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if name == "opened":
            weston, display = start_mutter(bus_env, runtime_dir, os.path.join(work, "mutter.log"))
            if weston is None:
                return skip(display)
        elif not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_LOCATION_LATLON="10.004,20.004,5",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=data)
        # A tap every few frames, the questions among them.
        if name in ("ask", "opened"):
            env["ACL_TEST_TAP"] = ";".join(f"300,300,{at}" for at in range(10, 1500, 6))
        # Data the app has had for a while does not make a4l ask in its place.
        if case["data"]:
            os.makedirs(os.path.join(data, "a4l", package, "files"), mode=0o700)
        for start in range(2 if case["before"] else 1):
            cmd = [os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off"]
            if name == "opened":
                status, out = run_opened(acl, cmd, env, work, package)
            else:
                p = subprocess.run(cmd + ["--present"], env=env, capture_output=True, text=True,
                                   timeout=120)
                status, out = p.returncode, p.stdout + p.stderr
            if status == SKIP:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            story = "\n".join(ln for ln in out.splitlines()
                              if "PERM: " in ln or "permission" in ln.lower())
            pos = 0
            # The question comes when the window is up, and so after the first onResume.
            early = [f"PERM: allowed in the first onResume {'true' if start else 'false'}"]
            for c in (early if case["before"] else []) + case["checks"]:
                at = out.find(c, pos)
                if at < 0:
                    sys.stderr.write(f"FAIL: missing '{c}'\n{story}\n{out[-4000:]}\n")
                    return 1
                pos = at + len(c)
            # Told when the store's answer changed, at whatever point that reached the app.
            told = "PERM: told of a change true main thread true"
            if name in ("ask", "opened") and told not in out:
                sys.stderr.write(f"FAIL: missing '{told}'\n{story}\n")
                return 1
        with open(stub_log) as fh:
            seen = [ln.strip() for ln in fh if ln.startswith("STUB: ") and "ready" not in ln]
        if case["seen"]:
            changed = [ln for ln in seen
                       if not ln.startswith(("STUB: get ", "STUB: parent "))]
            # ACL_TEST_WAYLAND_DISPLAY's compositor may have xdg-foreign. Weston has not.
            parents = name == "opened" or os.environ.get("ACL_TEST_DIALOG_PARENT")
            if parents and not all(
                    ln.startswith('STUB: parent "wayland:') for ln in seen
                    if ln.startswith("STUB: parent ")):
                sys.stderr.write("FAIL: a dialog without the window\n  "
                                 + "\n  ".join(seen) + "\n")
                return 1
            if changed != case["seen"]:
                sys.stderr.write("FAIL: the desktop saw\n  " + "\n  ".join(seen)
                                 + f"\n{story}\n")
                return 1
            sys.stdout.write("OK: the user was asked once for each question, and the answers "
                             "were stored\n")
            return 0
        if set(seen) != set(ASKED):
            sys.stderr.write("FAIL: the store saw\n  " + "\n  ".join(seen) + f"\n{story}\n")
            return 1
        # The store's key is the ID of the app's desktop entry, the name desktop settings list
        # its permissions under (#608): the entry tools/desktop-entry.sh writes for this APK.
        desk = os.path.join(work, "desk")
        p = subprocess.run([os.path.join(src_root, "tools/desktop-entry.sh"), "install", apk],
                           env=dict(env, XDG_DATA_HOME=desk), capture_output=True, text=True,
                           timeout=120)
        entries = os.listdir(os.path.join(desk, "applications")) if p.returncode == 0 else []
        keys = {ln.split()[4] for ln in seen if ln.startswith("STUB: get ")}
        if [e[:-len(".desktop")] for e in entries if e.endswith(".desktop")] != list(keys):
            sys.stderr.write(f"FAIL: the store's key {sorted(keys)} is not the desktop "
                             f"entry's ID {entries}\n{p.stdout}{p.stderr}\n")
            return 1
        # An answer is kept for a second, so the readings above are a few calls, not one each:
        # about three for each entry.
        if len(seen) > 24:
            sys.stderr.write(f"FAIL: the store was asked {len(seen)} times\n  "
                             + "\n  ".join(seen) + "\n")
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

    sys.stdout.write("OK: the microphone and SMS were denied until the store allowed them, "
                     "under the desktop entry's ID\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
