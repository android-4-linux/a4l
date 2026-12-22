#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original test; structure after run_location_auto_test.py. No GPL-3.0 sources.
"""With GeoClue2 as the location source, the satellites, the NMEA sentences and a fix's accuracy
come from the receiver behind ModemManager, which GeoClue2 does not pass on.

A stand-in GeoClue2 states every fix at 1 m, the way GeoClue 2.7 states a satellite fix by its
dilution of precision. Beside it a stand-in ModemManager offers a receiver's sentences: twelve
satellites, five of them used, and a horizontal dilution of 1.2.

  with the modem   satellites and sentences arrive; a fix says 6 m (1.2 times 5 m), not 1 m
  no listener      with no app listening for NMEA, no sentence is delivered
  no modem         nothing arrives besides the fixes, which keep GeoClue2's 1 m

Needs dbus-daemon; SKIPs without it.
"""
import re
import shutil
import subprocess
import sys
import tempfile

FIX = re.compile(r"^fix #\d+: lat=[-\d.]+ lon=[-\d.]+ acc=([\d.]+)m")
SKY = re.compile(r"^sky: (\d+) in view, (\d+) used")
RUN = 6


def run(probe, stub, daemon, modem, nmea):
    """The probe's output with a stand-in GeoClue2, and ModemManager if `modem`."""
    with tempfile.TemporaryDirectory(prefix="a4l-gnss-") as d:
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={d}/bus"], stdout=subprocess.PIPE, text=True)
        procs = [bus]
        try:
            address = bus.stdout.readline().strip()
            env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": address,
                   "ACL_GEOCLUE_STUB_ACCURACY": "1"}
            if modem:
                env["ACL_GEOCLUE_STUB_MODEM"] = "1"
            gc = subprocess.Popen([stub], env=env, stdout=subprocess.PIPE, text=True)
            procs.append(gc)
            if gc.stdout.readline().strip() != "STUB: ready":
                return None
            p = subprocess.run([probe, "1000", str(RUN)], capture_output=True, text=True,
                               timeout=RUN + 30,
                               env=dict(env, ACL_LOCATION="geoclue", ACL_PROBE_NMEA=nmea))
            return p.stdout.splitlines() if p.returncode == 0 else None
        except subprocess.TimeoutExpired:
            return None
        finally:
            for q in reversed(procs):
                q.kill()
                q.wait()


def facts(lines):
    acc = [float(m.group(1)) for m in map(FIX.match, lines) if m]
    sky = [(int(m.group(1)), int(m.group(2))) for m in map(SKY.match, lines) if m]
    nmea = [ln[6:] for ln in lines if ln.startswith("nmea: ") and "sentence" not in ln]
    return acc, sky, nmea


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_location_geoclue_gnss_test.py <acl-location-probe> "
                         "<acl-geoclue-stub>\n")
        return 2
    probe, stub = sys.argv[1], sys.argv[2]
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        sys.stdout.write("SKIP: dbus-daemon not installed\n")
        return 77
    problems = []

    lines = run(probe, stub, daemon, modem=True, nmea="1")
    if lines is None:
        problems.append("with the modem: the run failed")
    else:
        acc, sky, nmea = facts(lines)
        sys.stdout.write(f"with the modem: {len(acc)} fixes, accuracy {sorted(set(acc))}, "
                         f"sky {sorted(set(sky))}, nmea {nmea}\n")
        # The first fix can come before the first read of the modem.
        if len(acc) < 4 or set(acc[2:]) != {6.0}:
            problems.append(f"with the modem: accuracy {acc}, wanted 6.0 from the third fix on")
        if not sky or set(sky) != {(12, 5)}:
            problems.append(f"with the modem: sky {sky}, wanted 12 in view and 5 used")
        for want in ("GPGSV", "GLGSV", "GPGSA", "GNGSA", "GPGGA", "GPRMC"):
            if want not in nmea:
                problems.append(f"with the modem: no {want} sentence among {nmea}")

    lines = run(probe, stub, daemon, modem=True, nmea="0")
    if lines is None:
        problems.append("no listener: the run failed")
    else:
        acc, sky, nmea = facts(lines)
        sys.stdout.write(f"no listener: {len(acc)} fixes, sky {sorted(set(sky))}, nmea {nmea}\n")
        if nmea:
            problems.append(f"no listener: sentences {nmea} were delivered")
        if not sky:
            problems.append("no listener: no satellites")

    lines = run(probe, stub, daemon, modem=False, nmea="1")
    if lines is None:
        problems.append("no modem: the run failed")
    else:
        acc, sky, nmea = facts(lines)
        sys.stdout.write(f"no modem: {len(acc)} fixes, accuracy {sorted(set(acc))}, sky {sky}, "
                         f"nmea {nmea}\n")
        if len(acc) < 4 or set(acc) != {1.0}:
            problems.append(f"no modem: accuracy {acc}, wanted GeoClue2's 1.0")
        if sky or nmea:
            problems.append(f"no modem: sky {sky} and nmea {nmea} from nowhere")

    for p in problems:
        sys.stdout.write(f"FAIL: {p}\n")
    if not problems:
        sys.stdout.write("OK\n")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
