# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/location_app/Main.java, and a stand-in
# gpsd speaking the reports gpsd_json(5) documents, with made-up positions and satellites. No
# gpsd code. No GPL-3.0 sources.
#
# What an app sees of location when the fix is slow to come, through LocationManager as an app
# uses it: the paths of getCurrentLocation and GNSS status that the app-service test, whose
# source answers at once, cannot reach. The stand-in gpsd gives satellites and no fix for the
# first 4 s of each connection, then fixes. The fixture must see:
#   - a getCurrentLocation with a 1 s duration answer null when the duration ends;
#   - a cancelled getCurrentLocation dropped: the source stops, which only happens when a4l
#     lets the request go (LocationManager itself keeps a cancelled one from answering);
#   - a getCurrentLocation answered with the first fix;
#   - the satellites of the stand-in's report in its GNSS status callback, in GnssStatus's
#     numbering, a satellite sent on two bands as two signals with their carriers, and the source start and stop around each request: started, stopped when the
#     first times out, started, stopped when the second is cancelled, started, first fix. So
#     the stand-in sees three connections.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_location_app_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

from run_app_service_test import first, skip, start_weston

SKIP = 77
NO_FIX_S = 4.0
VERSION = b'{"class":"VERSION","release":"3.25","rev":"3.25","proto_major":3,"proto_minor":15}\r\n'
DEVICES = (b'{"class":"DEVICES","devices":[{"class":"DEVICE","path":"/dev/ttyACM0",'
           b'"driver":"u-blox"}]}\r\n')
WATCHING = b'{"class":"WATCH","enable":true,"json":true}\r\n'
# GPS 5 on L1 and L2 (sigid 4), Galileo 5 and QZSS 3 (195 in GnssStatus), tracked, none used
# yet. With a sigid in the report, the entries without one are L1.
SKY = (b'{"class":"SKY","device":"/dev/ttyACM0","satellites":['
       b'{"PRN":5,"gnssid":0,"svid":5,"el":40.0,"az":100.0,"ss":41.0,"used":false},'
       b'{"PRN":5,"gnssid":0,"svid":5,"sigid":4,"el":40.0,"az":100.0,"ss":30.0,"used":false},'
       b'{"PRN":305,"gnssid":2,"svid":5,"el":25.0,"az":200.0,"ss":33.0,"used":false},'
       b'{"PRN":195,"gnssid":5,"svid":3,"el":60.0,"az":300.0,"ss":38.0,"used":false}]}\r\n')
NO_FIX = b'{"class":"TPV","device":"/dev/ttyACM0","mode":1}\r\n'
FIX = (b'{"class":"TPV","device":"/dev/ttyACM0","mode":3,"lat":1.25,"lon":2.5,'
       b'"altHAE":10.0,"eph":5.0}\r\n')
WANT = {
    "timeout": "LOC: timeout ok",
    "cancel": "LOC: cancel ok",
    "fix": "LOC: fix 1.25,2.5",
    "sats": "LOC: sats 1/5@1575.42 1/5@1227.60 6/5@1575.42 4/195@1575.42 cn0=41.0",
}


class StandInGpsd:
    """Each connection: the handshake, then a report every 250 ms; satellites throughout, and a
    fix only after NO_FIX_S."""

    def __init__(self):
        self.srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.srv.bind(("127.0.0.1", 0))
        self.srv.listen(4)
        self.port = self.srv.getsockname()[1]
        self.connections = 0
        self.stop = threading.Event()
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        self.srv.settimeout(0.2)
        while not self.stop.is_set():
            try:
                conn, _ = self.srv.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            self.connections += 1
            threading.Thread(target=self.serve, args=(conn,), daemon=True).start()

    def serve(self, conn):
        try:
            conn.sendall(VERSION)
            conn.settimeout(5)
            asked = b""
            while b"?WATCH" not in asked:
                chunk = conn.recv(256)
                if not chunk:
                    return
                asked += chunk
            conn.sendall(DEVICES + WATCHING)
            start = time.monotonic()
            while not self.stop.is_set():
                fixed = time.monotonic() - start >= NO_FIX_S
                conn.sendall(SKY + (FIX if fixed else NO_FIX))
                time.sleep(0.25)
        except OSError:
            pass  # the source let the connection go
        finally:
            conn.close()

    def close(self):
        self.stop.set()
        self.srv.close()


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_location_app_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-locapp-")
    weston = None
    gpsd = StandInGpsd()
    try:
        # 1. The fixture APK.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "location_app/Main.java")])
        run([d8, "--min-api", "31", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.locapp",
                                launcher="com.acl.locapp.Main",
                                permissions=["android.permission.ACCESS_FINE_LOCATION"]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "locapp.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"],
            cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])

        # 2. Run it against the stand-in.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ)
        env.pop("ACL_LOCATION_LATLON", None)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="30", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_ALLOW_DEVICES="location",
                   ACL_LOCATION="gpsd",
                   ACL_GPSD=f"127.0.0.1:{gpsd.port}",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=240)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "LOC: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        said = "\n".join(re.findall(r"LOC: .*", out))
        problems = [f"{name}: wanted '{line}'" for name, line in WANT.items()
                    if line not in out]
        events = re.search(r"LOC: events (.*)", out)
        order = "started stopped started stopped started first-fix"
        if events is None or not events.group(1).startswith(order):
            problems.append(f"events: wanted '{order}' first, got "
                            f"'{events.group(1) if events else None}'")
        if gpsd.connections != 3:
            problems.append(f"the source connected {gpsd.connections} time(s), not 3: once per "
                            "request, stopping when the timed-out and the cancelled ones went")
        if problems:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + f"\n--- fixture ---\n{said}\n")
            return 1
        sys.stdout.write("OK: getCurrentLocation timed out, was cancelled and answered; GNSS "
                         "status heard the satellites, the stop and the first fix\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        gpsd.close()
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
