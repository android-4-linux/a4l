# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/sms_role/Main.java; the Weston
# helpers of run_gl_surfaceview_test.py. No GPL-3.0 sources.
#
# The SMS role. On Android a text message app holds RoleManager.ROLE_SMS, asked for with
# createRequestRoleIntent, and the role brings the SMS and phone-state permissions: such an
# app never requests READ_SMS. a4l had no role, so Google Messages on a PinePhone Pro was
# neither given the permissions nor ever asked, and listed nothing.
#
# The fixture logs the role and what it brings, asks for it, and logs both again. Run three
# times: with no modem, where there is no such role; with a modem (python-dbusmock's
# ModemManager), no answer in the permission store and no desktop dialog, where the request
# must come back refused and nothing be granted; and with the role allowed
# (ACL_ALLOW_DEVICES=sms-app), where it must come back OK with READ_SMS, SEND_SMS and
# READ_PHONE_STATE. CALL_PHONE is no part of the role in any.
#
# Telephony.Sms.getDefaultSmsPackage is logged and not checked: the framework names an app
# there only when its manifest has all four components of an SMS app, which the fixture's
# does not.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, a
# render node, dbus-daemon and python-dbusmock. Exits 77 (skip) where any of these is missing.
#
# Usage: run_sms_role_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_modem_test import ICCID, Mock, locked, register
from run_notify_test import start_bus, stop
from run_video_plane_test import skip


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_sms_role_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    try:
        import dbus
        import dbusmock  # noqa: F401
    except ImportError as e:
        return skip(f"{e.name} (python-dbusmock) not found")
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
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
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-sms-role-")
    weston = app = daemon = mock = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "sms_role/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.smsrole"
        with open(os.path.join(appdir, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(
                utf8=True, package=package, launcher=f"{package}.Main",
                permissions=["android.permission." + p for p in (
                    "READ_SMS", "SEND_SMS", "RECEIVE_SMS", "READ_PHONE_STATE", "CALL_PHONE")],
                receivers=[(f"{package}.Main$Deliver",
                            ["android.provider.Telephony.SMS_DELIVER"],
                            {"exported": True,
                             "permission": "android.permission.BROADCAST_SMS"})]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "smsrole.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(appdir, "AndroidManifest.xml"), os.path.join(appdir, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        # The private bus is the system bus, where ModemManager is, and nothing else.
        daemon, address = start_bus(work)
        if daemon is None:
            return skip(address)
        bus_env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=address,
                       DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        bus_env.pop("ACL_MODEM_BACKEND", None)
        PERMS = "READ_SMS={0} SEND_SMS={0} READ_PHONE_STATE={0} CALL_PHONE=false"
        for modem, allow, held in ((False, "", "false"), (True, "", "false"),
                                   (True, "sms-app", "true")):
            if modem and mock is None:
                mock = Mock(dbus, dbus.bus.BusConnection(address), bus_env)
                locked(mock)  # a modem with a SIM in it,
                register(mock)  # unlocked and on a network
            env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0", ACL_ALLOW_DEVICES=allow,
                       XDG_CACHE_HOME=os.path.join(work, f"cache{modem}{allow}"),
                       XDG_DATA_HOME=os.path.join(work, f"data{modem}{allow}"))
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--present"], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   errors="replace", start_new_session=True)
            deadline = time.monotonic() + 90
            lines = []
            for line in app.stdout:
                lines.append(line)
                if "SMSROLE: done" in line or time.monotonic() > deadline:
                    break
            out = "".join(lines)
            if app.poll() == 77:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            os.killpg(app.pid, 15)
            app.wait(timeout=10)

            def fail(why):
                own = "".join(line for line in lines if "SMSROLE:" in line)
                sys.stderr.write(f"FAIL (modem={modem}, ACL_ALLOW_DEVICES={allow!r}): {why}\n"
                                 f"The fixture's log:\n{own}\n{out[-6000:]}\n")
                return 1

            for when in ("before", "after"):
                want = (f"SMSROLE: {when} available={str(modem).lower()} dialer=false"
                        f" held={held} "
                        + PERMS.format(held) + " default=")
                if want not in out:
                    return fail(f"{when} the request, expected: {want}")
            # The SIM's ICCID is the role holder's alone, and nobody logs it.
            if ICCID in out:
                return fail("the SIM's ICCID was logged")
            iccid = "none" if not modem else str(len(ICCID)) if held == "true" else "denied"
            if f"SMSROLE: after available={str(modem).lower()}" not in out or not any(
                    "SMSROLE: after " in ln and ln.rstrip().endswith(f" iccid={iccid}")
                    for ln in lines):
                return fail(f"the subscription's ICCID; expected iccid={iccid}")
            if "SMSROLE: resolves=true" not in out:
                return fail("the request for the role resolves to no Activity")
            if f"SMSROLE: result code=7 ok={held}" not in out:
                return fail("the request for the role had the wrong result, or none")
        sys.stdout.write("OK: no SMS role with no modem; with one it is refused with no answer,"
                         " and brings the SMS and phone-state permissions when allowed\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if mock is not None:
            try:
                mock.stop()
            except Exception:  # noqa: BLE001
                pass
        stop(daemon)
        for proc in (app, weston):
            if proc is not None and proc.poll() is None:
                try:
                    os.killpg(proc.pid, 15)
                    proc.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired):
                    proc.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
