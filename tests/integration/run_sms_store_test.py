# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test; Android SDK docs (android.provider.Telephony.Sms, Threads,
# MmsSms). No GPL-3.0 sources.
#
# Android's SMS store under a4l (SmsStore): content://sms and content://mms-sms, which a
# messaging app lists and, as the default SMS app, writes. a4l had neither: Google Messages on
# a PinePhone Pro became the default SMS app and still listed nothing.
#
# A modem (python-dbusmock's ModemManager) holds three received messages from two senders, a
# part of one, a report and one made on the host. The fixture runs the steps of a messaging
# app four times over one store:
#  - as the default SMS app (ACL_ALLOW_DEVICES=sms-app): it is given the three messages as
#    SMS_DELIVER, oldest first, and writes them: they are in the inbox, unread, in two
#    threads; it writes a sent message, finds its thread again by the number
#    written another way, marks the inbox read, deletes its message, and an observer hears;
#  - as the same again: the modem still holds the messages, and none is given twice;
#  - as an app that may only read (sms-read): it reads the same, and its writes are answered
#    as Android answers an app that is not the default SMS app;
#  - with nothing allowed: no read.
# The store's file must be the user's alone, and a4l must log no text or sender.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, Weston with its kiosk shell, a
# render node, dbus-daemon and python-dbusmock. Exits 77 (skip) where any of these is missing.
#
# Usage: run_sms_store_test.py <a4l> <android.jar>
import glob
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

from run_gl_surfaceview_test import first, start_weston
from run_modem_test import Mock, locked
from run_notify_test import start_bus, stop
from run_video_plane_test import skip

FROM, OTHER = "+15550123", "+15550199"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_sms_store_test.py <a4l> <android.jar>\n")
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
    work = tempfile.mkdtemp(prefix="a4l-sms-store-")
    weston = app = daemon = mock = None
    out = ""
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        cls, appdir, dexdir = (os.path.join(work, d) for d in ("cls", "app", "dex"))
        for d in (cls, appdir, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "sms_store/Main.java")])
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), appdir])
        package = "com.acl.smsstore"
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
        apk = os.path.join(work, "smsstore.apk")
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
        mock = Mock(dbus, dbus.bus.BusConnection(address), bus_env)
        locked(mock)  # a modem with a SIM in it
        mock.holds()
        number = iter(range(1, 100))
        mock.sms(next(number), FROM, "held one", "2026-03-04T05:06:07+00:00")
        mock.sms(next(number), FROM, "held two", "2026-03-04T05:06:09+00")
        mock.sms(next(number), OTHER, "from another", "2026-03-04T05:06:08Z")
        mock.sms(next(number), FROM, "only a part", "2026-03-04T05:07:00Z", state=2)
        mock.sms(next(number), FROM, "", "2026-03-04T05:08:00Z", kind=3)  # a report
        mock.sms(next(number), FROM, "made here", "2026-03-04T05:09:00Z", state=1,
                 received=False)
        data = os.path.join(work, "data")
        # 1772600767000 is 2026-03-04T05:06:07Z.
        INBOX = ("n=3 [address={0}|body=held one|date=1772600767000|read={2}|seen=0|type=1]"
                 " [address={1}|body=from another|date=1772600768000|read={2}|seen=0|type=1]"
                 " [address={0}|body=held two|date=1772600769000|read={2}|seen=0|type=1]")
        for allow, again in (("sms-app", False), ("sms-app", True), ("sms-read", False),
                             ("", False)):
            env = dict(bus_env, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                       ACL_PRESENT_GPU="1", ACL_IDLE_GATE="0", ACL_ALLOW_DEVICES=allow,
                       XDG_CACHE_HOME=os.path.join(work, "cache"), XDG_DATA_HOME=data)
            app = subprocess.Popen([os.path.join(src_root, "tools/run-apk.sh"), apk,
                                    "--verify=off", "--present"], env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   errors="replace", start_new_session=True)
            deadline = time.monotonic() + 90
            lines = []
            for line in app.stdout:
                lines.append(line)
                if "SMSSTORE: done" in line or time.monotonic() > deadline:
                    break
            out = "".join(lines)
            if app.poll() == 77:
                return skip("run-apk.sh (vendored framework not built)", out[-2000:])
            os.killpg(app.pid, 15)
            app.wait(timeout=10)
            own = [line.split("SMSSTORE: ", 1)[1].rstrip("\n") for line in lines
                   if "SMSSTORE: " in line]

            def fail(why):
                sys.stderr.write(f"FAIL (ACL_ALLOW_DEVICES={allow!r}, again={again}): {why}\n"
                                 "The fixture's log:\n" + "\n".join(own)
                                 + f"\n{out[-6000:]}\n")
                return 1

            def has(line, why):
                return None if line in own else fail(f"{why}; expected: {line}")

            for line in lines:
                if "SMSSTORE: " not in line and any(
                        t in line for t in ("held one", "held two", "from another", FROM[1:],
                                            OTHER[1:])):
                    return fail("a4l logged a message's text or its sender: " + line)
            if allow == "":
                # No READ_SMS: every read is refused, as Android refuses it, and no write is
                # taken. The fixture stops at the read it does not guard.
                if (has("inbox denied", "an app that may not read SMS read the inbox")
                        or has("threads denied", "an app that may not read SMS read the threads")
                        or has("insert content://sms/sent/0",
                               "an app that may not read SMS wrote to the store")):
                    return 1
                if not any(o.startswith("FAIL java.lang.SecurityException") for o in own):
                    return fail("a read without READ_SMS was not refused")
                continue
            if "done" not in own or any(o.startswith("FAIL") for o in own):
                return fail("the fixture did not finish")
            role = allow == "sms-app"
            # The whole received messages the modem holds, given to the default SMS app once
            # and written by it, unread until it marked them; not the part, the report or
            # the one made here.
            read = "1" if again or not role else "0"
            checks = [("inbox " + INBOX.format(FROM, OTHER, read),
                       "the modem's received SMS are not in the inbox as expected")]
            if role:
                checks += [
                    ("insert row", "the default SMS app's insert was refused"),
                    ("made n=1 [type=2|read=1|body=out one|creator=com.acl.smsstore]",
                     "the sent message is not as written"),
                    ("thread same=true other=true",
                     "a number written another way got another thread, or two numbers one"),
                    ("conversation n=1 [body=out one|transport_type=sms|m_type=null]",
                     "the thread's messages are not as expected"),
                    ("update " + ("0" if again else "3"), "marking the inbox read"),
                    ("delete 1", "deleting the sent message"),
                    ("obsolete 1", "the thread nothing was written to was not removed"),
                    ("changes=true", "no observer of content://sms heard of the changes"),
                ]
                listed = [o for o in own if o.startswith("threads ")]
                before, after = listed[0], listed[-1]
                unread = "0" if not again else "1"
                want = (f"threads n=2 [message_count=1|snippet=from another|read={unread}]"
                        f" [message_count=2|snippet=held two|read={unread}]")
                if before != want:
                    return fail(f"the threads of the modem's SMS; expected: {want}")
                want = ("threads n=2 [message_count=1|snippet=from another|read=1]"
                        " [message_count=2|snippet=held two|read=1]")
                if after != want:
                    return fail("the threads after marking read and deleting the sent"
                                f" message; expected: {want}")
            else:
                checks += [
                    ("insert content://sms/sent/0",
                     "an app without the SMS role wrote to the store"),
                    ("made n=0", "an app without the SMS role wrote to the store"),
                    ("update 0", "an app without the SMS role updated the store"),
                    ("delete 0", "an app without the SMS role deleted from the store"),
                ]
            checks.append(("mms n=0", "the MMS provider did not answer with no rows"))
            for line, why in checks:
                if has(line, why):
                    return 1
        store = os.path.join(data, "a4l/telephony")
        if stat.S_IMODE(os.stat(store).st_mode) != 0o700:
            return fail("the store's directory can be entered by others")
        if stat.S_IMODE(os.stat(os.path.join(store, "mmssms.db")).st_mode) != 0o600:
            return fail("the store's file can be read by others")
        sys.stdout.write("OK: the modem's received SMS are given to the default SMS app"
                         " once; it writes the store, another app reads it, one without"
                         " READ_SMS does neither\n")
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
