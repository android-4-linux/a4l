# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness, after run_location_app_test.py; capture lines in the
# form gpsd_json(5) documents, with a made-up track. No gpsd code. No GPL-3.0 sources.
#
# Proximity alerts (LocationManager.addProximityAlert, requestGeofence underneath) as an app
# sees them. The source is a replay (ACL_LOCATION=file:) of a made-up track, a fix a second:
# 300 m north of (10, 20), in to it, and out to 300 m north again. tests/fixtures/
# geofence_app sets three alerts 50 m around (10, 20) and must see:
#   - fence1 (never expires): one enter, then one exit, in that order;
#   - fence2 (expires at once) and fence3 (removed at once): nothing.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor. Exits 77 (skip) where any is missing.
#
# Usage: run_location_geofence_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
M_PER_DEG_LAT = 111320.0
# Metres north of the centre, a fix a second.
TRACK = [300, 300, 200, 100, 20, 0, 0, 0, 20, 100, 200, 300, 300, 300]


def capture() -> str:
    lines = ['{"class":"VERSION","release":"3.25","rev":"3.25","proto_major":3,"proto_minor":15}']
    for i, north in enumerate(TRACK):
        lines.append('{"class":"TPV","device":"/dev/ttyACM0","mode":3,'
                     f'"time":"2026-12-09T12:00:{i:02d}.000Z",'
                     f'"lat":{10.0 + north / M_PER_DEG_LAT:.7f},"lon":20.0000000,"eph":5.0}}')
    return "\n".join(lines) + "\n"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_location_geofence_test.py <a4l> <android.jar>\n")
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

    work = tempfile.mkdtemp(prefix="a4l-fence-")
    weston = None
    try:
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "geofence_app/Main.java")])
        run([d8, "--min-api", "31", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.fenceapp",
                                launcher="com.acl.fenceapp.Main",
                                permissions=["android.permission.ACCESS_FINE_LOCATION"]))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "fenceapp.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=app)
        run([zipalign, "-f", "4", unaligned, apk])
        cap = os.path.join(work, "track.jsonl")
        with open(cap, "w") as fh:
            fh.write(capture())

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ)
        env.pop("ACL_LOCATION_LATLON", None)
        env.pop("ACL_LOCATION_FILTER", None)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_ALLOW_DEVICES="location",
                   ACL_LOCATION=f"file:{cap}",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=240)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        if "FENCE: done" not in out:
            sys.stderr.write(f"FAIL: the fixture did not finish\n{out[-5000:]}\n")
            return 1
        said = re.findall(r"FENCE: (.*)", out)
        heard = [s for s in said if s != "done"]
        if heard != ["fence1 enter", "fence1 exit"]:
            sys.stderr.write(f"FAIL: wanted fence1 enter, fence1 exit and nothing else; got "
                             f"{heard}\n")
            return 1
        sys.stdout.write("OK: fence1 heard enter then exit; the expired and the removed fence "
                         "heard nothing\n")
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
