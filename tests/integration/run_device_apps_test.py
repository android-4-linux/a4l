#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original test; structure after run_location_nmea_test.py. No GPL-3.0 sources.
"""The apps for checks on a device (docs/device-checks.md) build, and the GPS walk app counts.

  build      tools/build-fixture-apk.py makes an APK of each of tests/fixtures/device_*
  GPS walk   run on a recorded receiver that moves 2.2 m a second with seven satellites in view,
             five of them used: the app's summary line has the satellites, the sentences, the
             fixes, a 5 m accuracy and a distance moved

The call, text and modem apps wait for a person and a modem; what they call is covered against
the stand-in ModemManager by call-make-app, sms-app, sms-send-app and modem-app.

Needs host ART and a built AOSP tree; SKIPs otherwise, which includes CI.
"""
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile

from run_app_service_test import skip, start_weston

SKIP = 77
APPS = ("device_gps_walk", "device_call", "device_text", "device_modem")
FIXES = 16
LINE = re.compile(r"GPSWALK: run=\d+s nmea=(\d+) view=(\d+) used=(\d+) signal=(\d+) fixes=(\d+) "
                  r"ttff=(-?\d+)s acc=(-?\d+)m src=(\S+) moved=(\d+)m far=(\d+)m")


def sentence(body: str) -> str:
    check = 0
    for c in body:
        check ^= ord(c)
    return f"${body}*{check:02X}"


def capture() -> bytes:
    """A gpsd stream: satellites, then a fix a second going north, with two sentences each."""
    sats = ",".join(f'{{"gnssid":0,"svid":{i},"el":40.0,"az":{i * 30}.0,"ss":{ss}.0,'
                    f'"used":{"true" if used else "false"}}}'
                    for i, ss, used in ((2, 41, True), (5, 38, True), (7, 44, True),
                                        (9, 35, True), (13, 30, True), (20, 0, False),
                                        (30, 18, False)))
    lines = ['{"class":"VERSION","release":"3.25","rev":"3.25","proto_major":3,'
             '"proto_minor":15}']
    for i in range(FIXES):
        t = f"1200{i:02d}.00"
        lines.append(f'{{"class":"SKY","device":"/dev/ttyACM0","satellites":[{sats}]}}')
        lines.append(sentence(f"GPRMC,{t},A,1000.000,N,02000.000,E,4.3,0.0,091226,,,A") + "\r")
        lines.append(sentence(f"GPGGA,{t},1000.000,N,02000.000,E,1,05,1.0,10.0,M,0.0,M,,") + "\r")
        lines.append('{"class":"TPV","device":"/dev/ttyACM0","mode":3,'
                     f'"time":"2026-12-09T12:00:{i:02d}.000Z",'
                     f'"lat":{10.0 + i * 2e-5:.7f},"lon":20.0000000,"eph":5.0,"speed":2.2}}')
    return ("\n".join(lines) + "\n").encode()


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_device_apps_test.py <a4l> <android.jar>\n")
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
    aosp = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))

    spec = importlib.util.spec_from_file_location(
        "build_fixture_apk", os.path.join(src_root, "tools/build-fixture-apk.py"))
    tool = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(tool)
    missing = tool.tools(aosp)
    if isinstance(missing, str):
        return skip(f"{missing} not found")

    work = tempfile.mkdtemp(prefix="a4l-device-apps-")
    weston = None
    try:
        for app in APPS:
            try:
                tool.build(app, os.path.join(work, f"{app}.apk"), aosp)
            except RuntimeError as e:
                sys.stderr.write(f"FAIL: {app} does not build\n{e}\n")
                return 1
        cap = os.path.join(work, "walk.jsonl")
        with open(cap, "wb") as fh:
            fh.write(capture())
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ)
        env.pop("ACL_LOCATION_LATLON", None)
        env.pop("ACL_LOCATION_FILTER", None)
        env.update(WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="25", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_ALLOW_DEVICES="location",
                   ACL_LOCATION=f"file:{cap}",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"),
                            os.path.join(work, "device_gps_walk.apk"), "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=240)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        got = [tuple(m.groups()) for m in LINE.finditer(out) if int(m.group(5)) > 0]
        if not got:
            sys.stderr.write(f"FAIL: no summary line with a fix\n{out[-5000:]}\n")
            return 1
        nmea, view, used, signal, fixes, ttff, acc, src, moved, far = got[-1]
        problems = []
        if (int(view), int(used), int(signal)) != (7, 5, 44):
            problems.append(f"satellites: view={view} used={used} signal={signal}, "
                            "wanted 7, 5 and 44")
        if int(nmea) < 8:
            problems.append(f"{nmea} sentences, wanted two a fix")
        if int(fixes) < 5 or int(ttff) < 0:
            problems.append(f"fixes={fixes} ttff={ttff}")
        if (int(acc), src) != (5, "gps"):
            problems.append(f"accuracy {acc} m from {src}, wanted 5 m from gps")
        if not 8 <= int(moved) <= 40 or int(far) < int(moved):
            problems.append(f"moved={moved} m far={far} m at 2.2 m a second")
        if re.search(r"GPSWALK: .*\b(10\.0|20\.0)", out):
            problems.append("a coordinate is in the app's log")
        for why in problems:
            sys.stderr.write(f"FAIL: {why}\n")
        if problems:
            sys.stderr.write(out[-3000:])
            return 1
        sys.stdout.write(f"OK: four apps build; the GPS walk app counted {view} satellites "
                         f"({used} used), {nmea} sentences, {fixes} fixes, {moved} m moved\n")
        return 0
    finally:
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
