# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; FIT, TCX and GPX files made here, with made-up
# positions, after Garmin's published FIT protocol description, the Training Center
# Database v2 schema and GPX 1.1. No GPL-3.0 sources.
#
# tools/gps-track.py, which writes a track as a gpsd capture for the replay source:
#   - a FIT activity: record messages by a little-endian and a big-endian definition, one
#     with developer fields, a compressed timestamp, a record with no position and a
#     message that is not a record; positions from semicircles, altitude and speed from
#     their scaled fields;
#   - a TCX activity, its speed from the trackpoint extension;
#   - a GPX track, and a GPX route that has no times (refused without --speed, and timed
#     by distance with it);
#   - --geoid as the ellipsoid height (altHAE), and none without it; --rate; a pause that
#     is not interpolated across;
#   - the made-up scenarios: the same twice for a seed, stop standing, outage with a gap;
#   - files that are not what they say, refused.
# Then a converted FIT activity is replayed through acl-location-probe.
#
# Usage: run_gps_track_test.py <gps-track.py> <acl-location-probe>
import json
import math
import os
import struct
import subprocess
import sys
import tempfile

FIT_EPOCH = 631065600
T0 = 1767225600  # 2026-01-01T00:00:00Z
SEMI = 2**31 / 180.0
# A made-up place.
LAT, LON = 48.1173, 11.51667


def fit_file(path):
    def definition(local, glob, fields, big=False, dev=None):
        h = 0x40 | local | (0x20 if dev else 0)
        b = bytes([h, 0, 1 if big else 0]) + struct.pack(">H" if big else "<H", glob)
        b += bytes([len(fields)]) + b"".join(bytes(f) for f in fields)
        if dev:
            b += bytes([len(dev)]) + b"".join(bytes(f) for f in dev)
        return b

    rec = []
    # file_id (global 0): not a record.
    rec.append(definition(2, 0, [(0, 1, 0x00), (4, 4, 0x86)]))
    rec.append(bytes([2, 4]) + struct.pack("<I", T0 - FIT_EPOCH))
    # Records, little-endian: timestamp, lat, lon, enhanced_altitude, enhanced_speed.
    rec.append(definition(0, 20, [(253, 4, 0x86), (0, 4, 0x85), (1, 4, 0x85),
                                  (78, 4, 0x86), (73, 4, 0x86)]))
    for i in range(3):
        rec.append(bytes([0]) + struct.pack(
            "<IiiII", T0 - FIT_EPOCH + i, round((LAT + i * 1e-4) * SEMI),
            round(LON * SEMI), round((520.0 + i + 500) * 5), round(5.5 * 1000)))
    # No position (sint32's invalid value): skipped.
    rec.append(bytes([0]) + struct.pack("<IiiII", T0 - FIT_EPOCH + 3, 0x7FFFFFFF,
                                        0x7FFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF))
    # Big-endian, with a developer field, and only the old altitude and speed fields; its
    # record comes with a compressed timestamp (local type 1, 5 s on from the last).
    rec.append(definition(1, 20, [(0, 4, 0x85), (1, 4, 0x85), (2, 2, 0x84), (6, 2, 0x84)],
                          big=True, dev=[(0, 2, 0)]))
    last = T0 - FIT_EPOCH + 3
    rec.append(bytes([0x80 | (1 << 5) | ((last + 5) & 0x1F)]) + struct.pack(
        ">iiHH", round((LAT + 5e-4) * SEMI), round(LON * SEMI), round((525.0 + 500) * 5),
        round(6.25 * 1000)) + b"\xAA\xBB")
    body = b"".join(rec)
    header = bytes([14, 0x20]) + struct.pack("<HI", 2100, len(body)) + b".FIT" + b"\0\0"
    with open(path, "wb") as f:
        f.write(header + body + b"\0\0")


def tcx_file(path):
    pts = "".join(
        f"<Trackpoint><Time>2026-01-01T00:00:0{i}Z</Time><Position>"
        f"<LatitudeDegrees>{LAT + i * 1e-4}</LatitudeDegrees>"
        f"<LongitudeDegrees>{LON}</LongitudeDegrees></Position>"
        f"<AltitudeMeters>{530 + i}</AltitudeMeters><Extensions><ns3:TPX>"
        f"<ns3:Speed>4.25</ns3:Speed></ns3:TPX></Extensions></Trackpoint>" for i in range(3))
    with open(path, "w") as f:
        f.write('<?xml version="1.0"?><TrainingCenterDatabase xmlns="http://www.garmin.com/'
                'xmlschemas/TrainingCenterDatabase/v2" xmlns:ns3="http://www.garmin.com/'
                'xmlschemas/ActivityExtension/v2"><Activities><Activity Sport="Biking">'
                f'<Lap><Track>{pts}</Track></Lap></Activity></Activities>'
                '</TrainingCenterDatabase>')


def gpx_file(path, timed=True, pause=False):
    pts = []
    for i in range(3):
        t = i + (100 if pause and i == 2 else 0)
        when = f"<time>2026-01-01T00:{t // 60:02d}:{t % 60:02d}Z</time>" if timed else ""
        tag = "trkpt" if timed else "rtept"
        pts.append(f'<{tag} lat="{LAT + i * 1e-4}" lon="{LON}"><ele>{540 + i}</ele>{when}'
                   f'</{tag}>')
    body = (f"<trk><trkseg>{''.join(pts)}</trkseg></trk>" if timed
            else f"<rte>{''.join(pts)}</rte>")
    with open(path, "w") as f:
        f.write('<?xml version="1.0"?><gpx version="1.1" creator="a4l test" '
                f'xmlns="http://www.topografix.com/GPX/1/1">{body}</gpx>')


def run(tool, *args):
    p = subprocess.run([sys.executable, "-I", tool, *args], capture_output=True, text=True,
                       timeout=60)
    return p.returncode, p.stderr


def tpvs(path):
    with open(path) as f:
        return [r for r in (json.loads(ln) for ln in f) if r.get("class") == "TPV"]


def near(a, b, tol=1e-6):
    return abs(a - b) <= tol


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_gps_track_test.py <gps-track.py> <acl-location-probe>\n")
        return 2
    tool, probe = sys.argv[1], sys.argv[2]
    problems = []

    def check(ok, what):
        if not ok:
            problems.append(what)

    with tempfile.TemporaryDirectory(prefix="a4l-gpstrack-") as d:
        p = lambda n: os.path.join(d, n)

        # FIT.
        fit_file(p("ride.fit"))
        rc, err = run(tool, p("ride.fit"), "-o", p("fit.jsonl"), "--geoid", "47.5")
        check(rc == 0, f"fit: exit {rc} {err}")
        r = tpvs(p("fit.jsonl")) if rc == 0 else []
        check(len(r) == 4, f"fit: {len(r)} fixes, not 4")
        if len(r) == 4:
            check([x["time"] for x in r] == ["2026-01-01T00:00:00.000Z",
                                             "2026-01-01T00:00:01.000Z",
                                             "2026-01-01T00:00:02.000Z",
                                             "2026-01-01T00:00:08.000Z"],
                  f"fit: times {[x['time'] for x in r]}")
            check(all(near(x["lat"], LAT + k * 1e-4, 1e-6) for x, k in zip(r, (0, 1, 2, 5))),
                  "fit: latitudes")
            check(all(near(x["lon"], LON, 1e-6) for x in r), "fit: longitudes")
            check([x["altMSL"] for x in r] == [520.0, 521.0, 522.0, 525.0],
                  f"fit: altitudes {[x.get('altMSL') for x in r]}")
            check([x["altHAE"] for x in r] == [567.5, 568.5, 569.5, 572.5], "fit: --geoid")
            check([x["speed"] for x in r] == [5.5, 5.5, 5.5, 6.25], "fit: speeds")
            check(all(x["mode"] == 3 and x["eph"] == 5.0 for x in r), "fit: mode or eph")
            check(all(near(x["track"], 0.0, 0.01) for x in r), "fit: bearing (due north)")

        # TCX.
        tcx_file(p("run.tcx"))
        rc, err = run(tool, p("run.tcx"), "-o", p("tcx.jsonl"))
        r = tpvs(p("tcx.jsonl")) if rc == 0 else []
        check(len(r) == 3 and [x["speed"] for x in r] == [4.25] * 3
              and [x["altMSL"] for x in r] == [530.0, 531.0, 532.0]
              and all("altHAE" not in x for x in r), f"tcx: {r} {err}")

        # GPX track, with a pause, resampled.
        gpx_file(p("trip.gpx"), pause=True)
        rc, err = run(tool, p("trip.gpx"), "-o", p("gpx.jsonl"), "--rate", "0.5")
        r = tpvs(p("gpx.jsonl")) if rc == 0 else []
        # 0, 0.5, 1 s, then the pause (1 s to 102 s) is not filled.
        check([x["time"][14:23] for x in r] == ["00:00.000", "00:00.500", "00:01.000",
                                                "01:42.000"],
              f"gpx: resampled times {[x['time'] for x in r]} {err}")
        if r:
            # Computed: 1e-4 degree of latitude in a second, about 11.1 m/s.
            check(near(r[0]["speed"], 11.12, 0.05), f"gpx: computed speed {r[0]['speed']}")

        # GPX route: no times.
        gpx_file(p("route.gpx"), timed=False)
        rc, err = run(tool, p("route.gpx"), "-o", p("route.jsonl"))
        check(rc == 1 and "--speed" in err, f"route without --speed: exit {rc} {err}")
        rc, err = run(tool, p("route.gpx"), "-o", p("route.jsonl"), "--speed", "11.1195")
        r = tpvs(p("route.jsonl")) if rc == 0 else []
        check(len(r) == 3 and r[1]["time"].startswith("2026-01-01T00:00:01.0")
              and r[2]["time"].startswith("2026-01-01T00:00:02.0"),
              f"route: times {[x['time'] for x in r]} {err}")

        # Made-up tracks.
        for kind in ("straight", "turn", "stop", "outage"):
            rc, err = run(tool, "--synth", kind, "--seconds", "60", "-o", p(f"{kind}.jsonl"))
            rc2, _ = run(tool, "--synth", kind, "--seconds", "60", "-o", p(f"{kind}2.jsonl"))
            check(rc == 0 and rc2 == 0, f"synth {kind}: exit {rc} {err}")
            if rc == 0 and rc2 == 0:
                check(open(p(f"{kind}.jsonl")).read() == open(p(f"{kind}2.jsonl")).read(),
                      f"synth {kind}: not the same for one seed")
        if os.path.exists(p("stop.jsonl")):
            check(all(x["speed"] == 0.0 for x in tpvs(p("stop.jsonl"))), "synth stop: speed")
        if os.path.exists(p("outage.jsonl")):
            r = tpvs(p("outage.jsonl"))
            check(len(r) == 46, f"synth outage: {len(r)} fixes, not 46")
        # The turn's shape, without noise: 6 degrees a second.
        rc, err = run(tool, "--synth", "turn", "--noise", "0", "--seconds", "20", "-o",
                      p("turn0.jsonl"))
        if rc == 0:
            tr = [x["track"] for x in tpvs(p("turn0.jsonl"))[1:12]]
            steps = [(b - a) % 360 for a, b in zip(tr, tr[1:])]
            check(all(5.5 < s < 6.5 for s in steps), f"synth turn: bearing steps {steps}")

        # Not what they say.
        with open(p("bad.fit"), "wb") as f:
            f.write(b"\x0e\x20" + b"\0" * 20)
        rc, err = run(tool, p("bad.fit"), "-o", p("x.jsonl"))
        check(rc == 1 and "not a FIT file" in err, f"bad fit: exit {rc} {err}")
        with open(p("cut.fit"), "wb") as f:
            f.write(open(p("ride.fit"), "rb").read()[:40])
        rc, err = run(tool, p("cut.fit"), "-o", p("x.jsonl"))
        check(rc == 1 and "cut short" in err, f"cut fit: exit {rc} {err}")
        with open(p("bad.gpx"), "w") as f:
            f.write("<gpx><trk>")
        rc, err = run(tool, p("bad.gpx"), "-o", p("x.jsonl"))
        check(rc == 1 and "bad.gpx" in err, f"bad gpx: exit {rc} {err}")
        rc, err = run(tool, p("ride.kml"), "-o", p("x.jsonl"))
        check(rc == 1 and "not .fit, .tcx or .gpx" in err, f"kml: exit {rc} {err}")

        # The FIT activity, replayed.
        if os.path.exists(p("fit.jsonl")):
            env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent",
                   "ACL_LOCATION": f"file:{p('fit.jsonl')}?fast"}
            out = subprocess.run([probe, "4", "5"], env=env, capture_output=True, text=True,
                                 timeout=30).stdout
            fixes = [ln for ln in out.splitlines() if ln.startswith("fix #")]
            check(len(fixes) == 4 and "lat=48.117800" in fixes[3]
                  and "(no-alt)" not in fixes[0], f"replay: {out}")

    if problems:
        sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
        return 1
    sys.stdout.write("OK: FIT, TCX and GPX tracks and made-up ones as gpsd captures, a FIT "
                     "activity replayed\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
