#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tool; gpsd's TPV report as gpsd_json(5) documents it; the GPX 1.1
# schema (topografix.com); Garmin's Training Center Database v2 schema; the FIT file
# structure, record message and field scaling as Garmin's published FIT protocol
# description gives them (no FIT SDK code); the straight, turn and stationary scenarios of
# toyota-connected/ivi-homescreen's location track generator (shared/tests/location/
# track_gen, Apache-2.0), re-implemented. No GPL-3.0 sources.
#
# A track as a capture of gpsd's stream, the form `gpspipe -w` records and a4l's replay
# source plays (ACL_LOCATION=file:<capture>): from a Garmin FIT activity, a TCX or GPX file,
# or a made-up scenario.
#
#   gps-track.py ride.fit -o ride.jsonl
#   gps-track.py trip.gpx -o trip.jsonl --rate 1 --geoid 47.5
#   gps-track.py route.gpx -o route.jsonl --speed 13.9      # a route: points, no times
#   gps-track.py --synth turn -o turn.jsonl
#
# The files hold height above sea level, and a fix's altitude (altHAE) is height above the
# WGS84 ellipsoid: the two differ by the geoid height where the track is. --geoid gives it,
# in meters (as a map of geoid heights gives it for the place); without it the height is
# written as altMSL only, which a4l does not take, and the fixes have no altitude.
import argparse
import datetime as dt
import json
import math
import random
import struct
import sys
import xml.etree.ElementTree as ET

EARTH_R = 6371008.8  # mean radius, m
FIT_EPOCH = 631065600  # 1989-12-31T00:00:00Z as a Unix time
MAX_GAP_S = 60.0  # a longer gap is a pause, not interpolated across


class Point:
    __slots__ = ("t", "lat", "lon", "alt", "speed")

    def __init__(self, t, lat, lon, alt=None, speed=None):
        self.t, self.lat, self.lon, self.alt, self.speed = t, lat, lon, alt, speed


def fail(msg):
    sys.stderr.write(f"gps-track: {msg}\n")
    raise SystemExit(1)


# ── FIT ─────────────────────────────────────────────────────────────────────────────────
# A FIT file: a header (its size in the first byte, the data size at 4, ".FIT" at 8), then
# records, then a CRC; files may follow one another. A record starts with a byte that says
# what it is: a definition (bit 6) of a local message type (bits 0-3), with developer fields
# when bit 5 is set; a data message of a defined local type; or (bit 7) a data message with a
# compressed timestamp, its local type in bits 5-6 and 5 bits of time. Only record messages
# (global 20) are read: timestamp (253), position_lat (0) and position_long (1) in
# semicircles, altitude (2) and enhanced_altitude (78) scaled 5 and offset 500, speed (6)
# and enhanced_speed (73) scaled 1000.
FIT_RECORD = 20
FIT_INVALID = {1: 0xFF, 2: 0xFFFF, 4: 0xFFFFFFFF}


def fit_int(raw, little, signed):
    n = len(raw)
    if n not in (1, 2, 4, 8):
        return None
    v = int.from_bytes(raw, "little" if little else "big", signed=False)
    if signed:
        if v == (1 << (8 * n - 1)) - 1:  # the signed types' invalid value
            return None
        if v >= 1 << (8 * n - 1):
            v -= 1 << (8 * n)
        return v
    if v == FIT_INVALID.get(n, -1) or (n == 8 and v == 0xFFFFFFFFFFFFFFFF):
        return None
    return v


def read_fit(path):
    data = open(path, "rb").read()
    points = []
    pos = 0
    while pos + 12 <= len(data):
        hsize = data[pos]
        if hsize < 12 or pos + hsize > len(data) or data[pos + 8:pos + 12] != b".FIT":
            if not points:
                fail(f"{path}: not a FIT file")
            break
        size = struct.unpack_from("<I", data, pos + 4)[0]
        end = pos + hsize + size
        if end > len(data):
            fail(f"{path}: the file is cut short")
        points += fit_records(data, pos + hsize, end, path)
        pos = end + 2  # the CRC
    return points


def fit_records(data, pos, end, path):
    defs = {}
    last_ts = None
    out = []
    while pos < end:
        h = data[pos]
        pos += 1
        if h & 0x80:  # compressed timestamp
            local = (h >> 5) & 0x3
            offset = h & 0x1F
            if last_ts is None:
                fail(f"{path}: a compressed timestamp with no time before it")
            ts = (last_ts & ~0x1F) + offset
            if offset < (last_ts & 0x1F):
                ts += 0x20
            last_ts = ts
        elif h & 0x40:  # definition
            local = h & 0x0F
            if pos + 5 > end:
                fail(f"{path}: a definition is cut short")
            little = data[pos + 1] == 0
            glob = struct.unpack_from("<H" if little else ">H", data, pos + 2)[0]
            nfields = data[pos + 4]
            pos += 5
            fields = []
            for _ in range(nfields):
                if pos + 3 > end:
                    fail(f"{path}: a definition is cut short")
                num, fsize, base = data[pos], data[pos + 1], data[pos + 2]
                fields.append((num, fsize, (base & 0x1F) in (1, 3, 5, 14)))
                pos += 3
            dev = 0
            if h & 0x20:
                ndev = data[pos]
                pos += 1
                dev = sum(data[pos + 3 * i + 1] for i in range(ndev))
                pos += 3 * ndev
            defs[local] = (glob, little, fields, dev)
            continue
        else:
            local = h & 0x0F
            ts = None
        if local not in defs:
            fail(f"{path}: a message of an undefined type")
        glob, little, fields, dev = defs[local]
        vals = {}
        for num, fsize, signed in fields:
            if pos + fsize > end:
                fail(f"{path}: a message is cut short")
            vals[num] = fit_int(data[pos:pos + fsize], little, signed)
            pos += fsize
        pos += dev
        if vals.get(253) is not None:
            last_ts = vals[253]
            ts = last_ts
        if glob != FIT_RECORD or ts is None:
            continue
        lat, lon = vals.get(0), vals.get(1)
        if lat is None or lon is None:
            continue
        alt = vals.get(78) if vals.get(78) is not None else vals.get(2)
        spd = vals.get(73) if vals.get(73) is not None else vals.get(6)
        out.append(Point(ts + FIT_EPOCH, lat * 180.0 / 2**31, lon * 180.0 / 2**31,
                         alt / 5.0 - 500.0 if alt is not None else None,
                         spd / 1000.0 if spd is not None else None))
    return out


# ── TCX and GPX ─────────────────────────────────────────────────────────────────────────
def local(tag):
    return tag.rsplit("}", 1)[-1]


def child(el, name):
    for c in el:
        if local(c.tag) == name:
            return c
    return None


def text_float(el):
    try:
        return float(el.text) if el is not None and el.text else None
    except ValueError:
        return None


def parse_time(text):
    if not text:
        return None
    t = text.strip().replace("Z", "+00:00")
    try:
        d = dt.datetime.fromisoformat(t)
    except ValueError:
        return None
    if d.tzinfo is None:
        d = d.replace(tzinfo=dt.timezone.utc)
    return d.timestamp()


def find_speed(el):
    for c in el.iter():
        if local(c.tag) == "Speed" or local(c.tag) == "speed":
            return text_float(c)
    return None


def read_tcx(path):
    out = []
    for tp in ET.parse(path).getroot().iter():
        if local(tp.tag) != "Trackpoint":
            continue
        pos = child(tp, "Position")
        lat = text_float(child(pos, "LatitudeDegrees")) if pos is not None else None
        lon = text_float(child(pos, "LongitudeDegrees")) if pos is not None else None
        if lat is None or lon is None:
            continue
        tm = child(tp, "Time")
        out.append(Point(parse_time(tm.text if tm is not None else None), lat, lon,
                         text_float(child(tp, "AltitudeMeters")), find_speed(tp)))
    return out


def read_gpx(path):
    root = ET.parse(path).getroot()
    for kind in ("trkpt", "rtept"):  # a track, else a route
        out = []
        for p in root.iter():
            if local(p.tag) != kind:
                continue
            try:
                lat, lon = float(p.get("lat")), float(p.get("lon"))
            except (TypeError, ValueError):
                continue
            tm = child(p, "time")
            out.append(Point(parse_time(tm.text if tm is not None else None), lat, lon,
                             text_float(child(p, "ele")), find_speed(p)))
        if out:
            return out
    return []


# ── Made-up tracks ──────────────────────────────────────────────────────────────────────
# Positions on a local east/north plane around a made-up origin, with seeded noise:
# straight (constant speed and heading), turn (a constant-rate turn), stop (standing),
# outage (straight, with 15 s of nothing in the middle).
def synth(kind, seconds, speed, noise, seed, origin):
    rng = random.Random(seed)
    lat0, lon0 = origin
    t0 = dt.datetime(2026, 1, 1, tzinfo=dt.timezone.utc).timestamp()
    out = []
    e = n = 0.0
    heading = math.radians(30.0)
    for i in range(seconds + 1):
        if kind == "outage" and seconds // 2 - 7 <= i <= seconds // 2 + 7:
            e += speed * math.sin(heading)
            n += speed * math.cos(heading)
            continue
        if kind == "stop":
            v = 0.0
        else:
            v = speed
            if kind == "turn":
                heading += math.radians(6.0)  # a full circle a minute
            e += v * math.sin(heading) if i else 0.0
            n += v * math.cos(heading) if i else 0.0
        ne, nn = e + rng.gauss(0, noise), n + rng.gauss(0, noise)
        lat = lat0 + math.degrees(nn / EARTH_R)
        lon = lon0 + math.degrees(ne / (EARTH_R * math.cos(math.radians(lat0))))
        out.append(Point(t0 + i, lat, lon, 520.0, v))
    return out


# ── Shaping ─────────────────────────────────────────────────────────────────────────────
def distance(a, b):
    p1, p2 = math.radians(a.lat), math.radians(b.lat)
    dp, dl = p2 - p1, math.radians(b.lon - a.lon)
    h = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    return 2 * EARTH_R * math.asin(min(1.0, math.sqrt(h)))


def bearing(a, b):
    p1, p2 = math.radians(a.lat), math.radians(b.lat)
    dl = math.radians(b.lon - a.lon)
    y = math.sin(dl) * math.cos(p2)
    x = math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl)
    return (math.degrees(math.atan2(y, x)) + 360.0) % 360.0


def timed(points, speed):
    """Times for points that have none (a route): `speed` m/s along them, from 2026-01-01."""
    if all(p.t is not None for p in points):
        return points
    if any(p.t is not None for p in points):
        fail("some points have times and some do not")
    if not speed:
        fail("the points have no times: give --speed")
    t = dt.datetime(2026, 1, 1, tzinfo=dt.timezone.utc).timestamp()
    for i, p in enumerate(points):
        if i:
            t += distance(points[i - 1], p) / speed
        p.t, p.speed = t, speed
    return points


def resample(points, rate):
    """One point every `rate` seconds, interpolated between neighbours; not across a pause."""
    out = [points[0]]
    t = points[0].t + rate
    for a, b in zip(points, points[1:]):
        if b.t - a.t > MAX_GAP_S:
            out.append(b)
            t = b.t + rate
            continue
        while t < b.t:
            f = (t - a.t) / (b.t - a.t)
            mix = (lambda x, y: None if x is None or y is None else x + (y - x) * f)
            out.append(Point(t, a.lat + (b.lat - a.lat) * f, a.lon + (b.lon - a.lon) * f,
                             mix(a.alt, b.alt), mix(a.speed, b.speed)))
            t += rate
        out.append(b)
        t = max(t, b.t + rate)
    return out


def iso(t):
    return dt.datetime.fromtimestamp(t, dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def write(points, out, eph, geoid):
    out.write(json.dumps({"class": "VERSION", "release": "gps-track", "proto_major": 3,
                          "proto_minor": 15}) + "\n")
    for i, p in enumerate(points):
        tpv = {"class": "TPV", "device": "gps-track", "mode": 3 if p.alt is not None else 2,
               "time": iso(p.t), "lat": round(p.lat, 9), "lon": round(p.lon, 9)}
        if p.alt is not None:
            tpv["altMSL"] = round(p.alt, 3)
            if geoid is not None:
                tpv["altHAE"] = round(p.alt + geoid, 3)
        nxt = points[i + 1] if i + 1 < len(points) else None
        prv = points[i - 1] if i else None
        spd = p.speed
        if spd is None:
            # Across the point, from the one before to the one after: a position that
            # jumps once does not make two speeds that do.
            a, b = prv or p, nxt or p
            if a is not b and b.t > a.t:
                spd = distance(a, b) / (b.t - a.t)
        if spd is not None:
            tpv["speed"] = round(spd, 3)
        a, b = (prv, p) if prv is not None else (p, nxt)
        if a is not None and b is not None and distance(a, b) > 0.5:
            tpv["track"] = round(bearing(a, b), 2)
        tpv["eph"] = eph
        out.write(json.dumps(tpv, separators=(",", ":")) + "\n")


def main():
    ap = argparse.ArgumentParser(description="A FIT, TCX or GPX track, or a made-up one, as "
                                 "a gpsd capture for a4l's replay source.")
    ap.add_argument("input", nargs="?", help="a .fit, .tcx or .gpx file")
    ap.add_argument("-o", "--output", required=True, help="the capture to write, - for stdout")
    ap.add_argument("--format", choices=("fit", "tcx", "gpx"),
                    help="the input's format, if its name does not say")
    ap.add_argument("--synth", choices=("straight", "turn", "stop", "outage"),
                    help="a made-up track instead of a file")
    ap.add_argument("--seconds", type=int, default=120, help="--synth: its length (120)")
    ap.add_argument("--noise", type=float, default=3.0,
                    help="--synth: position noise, 1-sigma m (3)")
    ap.add_argument("--seed", type=int, default=1, help="--synth: the noise seed (1)")
    ap.add_argument("--origin", default="48.1173,11.51667",
                    help="--synth: lat,lon to start at (a made-up place)")
    ap.add_argument("--speed", type=float,
                    help="m/s: for --synth (13.9), and for points with no times")
    ap.add_argument("--rate", type=float, help="resample to one fix every RATE seconds")
    ap.add_argument("--eph", type=float, default=5.0, help="each fix's accuracy, m (5)")
    ap.add_argument("--geoid", type=float,
                    help="the geoid height where the track is, m: altitude + this is altHAE")
    a = ap.parse_args()

    if a.synth:
        if a.input:
            fail("give a file or --synth, not both")
        try:
            origin = tuple(float(x) for x in a.origin.split(","))
            assert len(origin) == 2
        except (ValueError, AssertionError):
            fail("--origin is lat,lon")
        points = synth(a.synth, max(1, a.seconds), a.speed if a.speed is not None else 13.9,
                       max(0.0, a.noise), a.seed, origin)
    else:
        if not a.input:
            fail("give a file, or --synth")
        fmt = a.format or a.input.rsplit(".", 1)[-1].lower()
        readers = {"fit": read_fit, "tcx": read_tcx, "gpx": read_gpx}
        if fmt not in readers:
            fail(f"{a.input}: not .fit, .tcx or .gpx (give --format)")
        try:
            points = readers[fmt](a.input)
        except ET.ParseError as e:
            fail(f"{a.input}: {e}")
        except OSError as e:
            fail(f"{a.input}: {e.strerror}")
        if not points:
            fail(f"{a.input}: no positions")
        points = timed(points, a.speed)
        points.sort(key=lambda p: p.t)
    if a.rate:
        if a.rate <= 0:
            fail("--rate must be more than 0")
        points = resample(points, a.rate)
    out = sys.stdout if a.output == "-" else open(a.output, "w")
    try:
        write(points, out, a.eph, a.geoid)
    finally:
        if out is not sys.stdout:
            out.close()
    sys.stderr.write(f"gps-track: {len(points)} fixes, "
                     f"{points[-1].t - points[0].t:.0f} s\n")


if __name__ == "__main__":
    main()
