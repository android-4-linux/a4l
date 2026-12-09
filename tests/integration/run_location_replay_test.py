# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; capture lines in the form gpsd_json(5) documents,
# as `gpspipe -w` records them, with made-up positions. No gpsd code. No GPL-3.0 sources.
#
# The replay source (ACL_LOCATION=file:<capture>[?fast,loop]) and the auto source, through
# acl-location-probe. The replay must:
#   - deliver the capture's position reports in order, and only those (not a TPV with no
#     fix, a SKY report, a line too long to be gpsd's);
#   - stamp them from the time the replay started, with the recorded spacing;
#   - at the recorded pace, take as long as the recording did;
#   - with loop, start again at the end, the times going on;
#   - space reports that have no time a second apart;
#   - give no source for a capture that is not there or a spec that is not one;
#   - of the two satellite reports gpsd sends a dual-band receiver each second, one without
#     signal ids and one with them, pass on only the one with them once it has come, so the
#     satellite list does not switch between the two.
# auto (ACL_LOCATION unset), with a stand-in gpsd that has a fix, must name itself and
# deliver gpsd's fixes. GeoClue2 is kept out: the system bus is pointed at nothing.
#
# Usage: run_location_replay_test.py <acl-location-probe>
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

CAPTURE = (
    '{"class":"VERSION","release":"3.25","rev":"3.25","proto_major":3,"proto_minor":15}\n'
    '{"class":"TPV","device":"/dev/ttyACM0","mode":1,"time":"2026-11-27T20:50:40.000Z"}\n'
    '{"class":"TPV","device":"/dev/ttyACM0","mode":3,"time":"2026-11-27T20:50:41.000Z",'
    '"lat":48.117300,"lon":11.516670,"altHAE":545.4,"eph":7.5,"speed":11.5,"track":84.4}\n'
    '{"class":"SKY","device":"/dev/ttyACM0","hdop":1.2}\n'
    '{"class":"TPV","device":"/dev/ttyACM0","mode":3,"time":"2026-11-27T20:50:42.000Z",'
    '"lat":48.117400,"lon":11.516800,"altHAE":545.6,"eph":7.0,"speed":11.4,"track":84.0}\n'
    + '{"class":"PAD","x":"' + "x" * 70000 + '"}\n' +
    '{"class":"TPV","device":"/dev/ttyACM0","mode":2,"time":"2026-11-27T20:50:43.500Z",'
    '"lat":48.117500,"lon":11.516900,"epx":12.0,"epy":9.0}\n')
# A second at a time as gpsd sends a dual-band receiver's: a SKY report without signal ids,
# then one with them (GPS 7 on L1 and L2), then the fix. Before the first report with signal
# ids, the one without them is all there is.
SKY_PLAIN = ('{"class":"SKY","device":"/dev/ttyACM0","satellites":['
             '{"gnssid":0,"svid":7,"ss":30.0},{"gnssid":0,"svid":8,"ss":0.0}]}\n')
SKY_BANDED = ('{"class":"SKY","device":"/dev/ttyACM0","satellites":['
              '{"gnssid":0,"svid":7,"ss":31.0},{"gnssid":0,"svid":7,"sigid":4,"ss":20.0}]}\n')
SKY_CAPTURE = ''.join(
    SKY_PLAIN + (SKY_BANDED if i else '')
    + '{"class":"TPV","device":"/dev/ttyACM0","mode":3,'
      f'"time":"2026-11-27T20:50:4{i}.000Z","lat":1.0,"lon":2.0,"eph":5.0}}\n'
    for i in range(4))
UNTIMED = (
    '{"class":"TPV","mode":2,"lat":1.0,"lon":2.0,"eph":5.0}\n'
    '{"class":"TPV","mode":2,"lat":1.1,"lon":2.1,"eph":5.0}\n'
    '{"class":"TPV","mode":2,"lat":1.2,"lon":2.2,"eph":5.0}\n')
GPSD_FIX = (b'{"class":"TPV","device":"/dev/ttyACM0","mode":3,"time":"2026-11-27T20:50:41.000Z",'
            b'"lat":35.000000,"lon":139.000000,"altHAE":10.0,"eph":5.0}\r\n')
FIX = re.compile(r"^fix #(\d+): lat=([-\d.]+) lon=([-\d.]+) acc=[\d.]+m.* t=(\d+)ms$")
DONE = re.compile(r"^done \((\d+) fix\(es\)\), the last at (-?\d+)ms$")


def probe(exe, env_extra, want, seconds):
    env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent"}
    env.update(env_extra)
    started = time.time() * 1000
    p = subprocess.run([exe, str(want), str(seconds)], env=env, capture_output=True,
                       text=True, timeout=seconds + 20)
    out = p.stdout + p.stderr
    fixes = []
    last_ms = None
    for ln in p.stdout.splitlines():
        m = FIX.match(ln)
        if m:
            fixes.append((float(m.group(2)), float(m.group(3)), int(m.group(4))))
        d = DONE.match(ln)
        if d:
            last_ms = int(d.group(2))
    return out, fixes, last_ms, started


class Gpsd:
    """A stand-in gpsd that has a fix and gives it once a second."""

    def __init__(self):
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(15)
        self.port = self.listener.getsockname()[1]
        self.done = threading.Event()
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        try:
            conn, _ = self.listener.accept()
            conn.settimeout(10)
            conn.recv(256)  # ?WATCH
            while not self.done.is_set():
                conn.sendall(GPSD_FIX)
                self.done.wait(1)
            conn.close()
        except OSError:
            pass


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_location_replay_test.py <acl-location-probe>\n")
        return 2
    exe = sys.argv[1]
    problems = []
    with tempfile.TemporaryDirectory(prefix="a4l-replay-") as d:
        cap = os.path.join(d, "drive.jsonl")
        with open(cap, "w") as f:
            f.write(CAPTURE)
        sky = os.path.join(d, "sky.jsonl")
        with open(sky, "w") as f:
            f.write(SKY_CAPTURE)
        untimed = os.path.join(d, "untimed.jsonl")
        with open(untimed, "w") as f:
            f.write(UNTIMED)
        want = [(48.1173, 11.51667), (48.1174, 11.5168), (48.1175, 11.5169)]

        # Fast: the three positions, the recorded spacing, stamped from now.
        out, fixes, last, started = probe(exe, {"ACL_LOCATION": f"file:{cap}?fast"}, 3, 5)
        if "source=file" not in out:
            problems.append("fast: the source is not the replay")
        elif [(a, b) for a, b, _ in fixes] != want:
            problems.append(f"fast: positions {fixes}")
        else:
            t = [x[2] for x in fixes]
            if [t[1] - t[0], t[2] - t[1]] != [1000, 1500]:
                problems.append(f"fast: spacing {t}")
            if abs(t[0] - started) > 5000:
                problems.append(f"fast: first time {t[0]} is not now ({started:.0f})")
            if last is None or last > 1000:
                problems.append(f"fast: the last fix came at {last} ms")
        if "a line of over" not in out:
            problems.append("fast: the long line was not reported skipped")

        # gpsd's two satellite reports a second: the list settles on the one with bands.
        out, fixes, last, _ = probe(exe, {"ACL_LOCATION": f"file:{sky}?fast"}, 4, 5)
        skies = [ln for ln in out.splitlines() if ln.startswith("sky: ")]
        if skies != ["sky: 2 in view, 0 used: 1/7 1/8",
                     "sky: 2 in view, 0 used: 1/7@1575.42 1/7@1227.60"]:
            problems.append(f"sky: the satellite list went {skies}")

        # Filtered (ACL_LOCATION_FILTER=kalman.cv): the first fix as it is, the others moved
        # toward the filter's estimate but near their own, and the same three times.
        out, fixes, last, _ = probe(exe, {"ACL_LOCATION": f"file:{cap}?fast",
                                          "ACL_LOCATION_FILTER": "kalman.cv?q=2"}, 3, 5)
        if "location filter: kalman.cv (q=2)" not in out:
            problems.append("filtered: the filter was not named in the log")
        elif len(fixes) != 3:
            problems.append(f"filtered: {len(fixes)} fixes")
        else:
            if (fixes[0][0], fixes[0][1]) != want[0]:
                problems.append(f"filtered: the first fix {fixes[0][:2]} is not the capture's")
            for (a, b, _), (wa, wb) in zip(fixes[1:], want[1:]):
                # Within 20 m of the reported position (1e-4 degree is about 11 m).
                if abs(a - wa) > 2e-4 or abs(b - wb) > 3e-4:
                    problems.append(f"filtered: {a},{b} is far from {wa},{wb}")
        # Not a filter a4l has: a warning, and the fixes as they are.
        out, fixes, last, _ = probe(exe, {"ACL_LOCATION": f"file:{cap}?fast",
                                          "ACL_LOCATION_FILTER": "kalman.ctrv"}, 3, 5)
        if "is not kalman.cv" not in out or [(a, b) for a, b, _ in fixes] != want:
            problems.append(f"unknown filter: {fixes}")

        # The recorded pace: 2.5 s from the first fix to the last.
        out, fixes, last, _ = probe(exe, {"ACL_LOCATION": f"file:{cap}"}, 3, 8)
        if len(fixes) != 3 or last is None or not 2300 <= last <= 4000:
            problems.append(f"recorded pace: {len(fixes)} fixes, the last at {last} ms")

        # Loop: past the end, the positions again and the times going on.
        out, fixes, last, _ = probe(exe, {"ACL_LOCATION": f"file:{cap}?loop,fast"}, 7, 5)
        if len(fixes) < 7:
            problems.append(f"loop: {len(fixes)} fixes")
        else:
            if [(a, b) for a, b, _ in fixes[3:6]] != want:
                problems.append(f"loop: second pass {fixes[3:6]}")
            t = [x[2] for x in fixes[:7]]
            if any(b <= a for a, b in zip(t, t[1:])):
                problems.append(f"loop: times do not go on {t}")

        # Reports with no time: a second apart.
        out, fixes, last, _ = probe(exe, {"ACL_LOCATION": f"file:{untimed}?fast"}, 3, 5)
        t = [x[2] for x in fixes]
        if len(t) != 3 or [t[1] - t[0], t[2] - t[1]] != [1000, 1000]:
            problems.append(f"untimed: {fixes}")

        # No capture, and no spec: no source.
        for spec in (f"file:{d}/missing.jsonl", "file:", f"file:{cap}?slow"):
            out, fixes, _, _ = probe(exe, {"ACL_LOCATION": spec}, 1, 1)
            if "source=none available=0" not in out or fixes:
                problems.append(f"{spec}: not no source")

    # auto, the default, with a gpsd that has a fix.
    gpsd = Gpsd()
    try:
        out, fixes, _, _ = probe(exe, {"ACL_GPSD": f"127.0.0.1:{gpsd.port}"}, 2, 10)
    finally:
        gpsd.done.set()
    if "source=auto available=1 delivering=1" not in out:
        problems.append("auto: not the default, or not delivering")
    elif len(fixes) < 2 or any((a, b) != (35.0, 139.0) for a, b, _ in fixes):
        problems.append(f"auto: gpsd's fixes not delivered {fixes}")

    if problems:
        sys.stderr.write("FAIL: " + "; ".join(problems) + f"\n--- last probe ---\n{out}\n")
        return 1
    sys.stdout.write("OK: a capture replayed fast, at its pace, looping and untimed; no "
                     "capture is no source; auto delivers gpsd's fixes\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
