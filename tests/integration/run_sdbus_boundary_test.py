# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# Runs sdbus_boundary_main.cpp's program against a private dbus-daemon, and checks that a
# libsdbus-c++ built from subprojects/sdbus-c++.wrap needs no libsystemd newer than it was
# built for (its libsystemd_api): a board's libsystemd has no symbol versions past its own.
# Exits 77 (skip) without dbus-daemon.
#
# Usage: run_sdbus_boundary_test.py <program> [<libsdbus-c++.so> <libsystemd api>]
import os
import re
import shutil
import subprocess
import sys
import tempfile


def main() -> int:
    if len(sys.argv) not in (2, 4):
        sys.stderr.write("usage: run_sdbus_boundary_test.py <program> [<lib> <api>]\n")
        return 2
    problems = []
    if len(sys.argv) == 4:
        lib, api = sys.argv[2], int(sys.argv[3])
        readelf = shutil.which("readelf") or shutil.which("llvm-readelf")
        if readelf is None:
            problems.append("no readelf to read the library's symbol versions")
        else:
            out = subprocess.run([readelf, "--dyn-syms", "-W", lib], capture_output=True,
                                 text=True, check=True).stdout
            used = sorted({int(v) for v in re.findall(r"@LIBSYSTEMD_(\d+)", out)})
            if not used:
                problems.append(f"{lib} uses no libsystemd symbols: not the library expected")
            elif used[-1] > api:
                newer = [v for v in used if v > api]
                problems.append(f"{lib} is built for libsystemd {api} but needs "
                                f"LIBSYSTEMD_{newer}")

    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        if problems:
            sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
            return 1
        sys.stdout.write("SKIP: dbus-daemon not installed\n")
        return 77
    with tempfile.TemporaryDirectory(prefix="a4l-sdbus-") as d:
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={d}/bus"],
                               stdout=subprocess.PIPE, text=True)
        try:
            address = bus.stdout.readline().strip()
            env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS=address)
            p = subprocess.run([sys.argv[1]], env=env, capture_output=True, text=True,
                               timeout=60)
            sys.stdout.write(p.stdout)
            sys.stderr.write(p.stderr)
            if p.returncode != 0:
                problems.append(f"the program exited {p.returncode}")
        finally:
            bus.terminate()
            bus.wait(timeout=10)
    if problems:
        sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
