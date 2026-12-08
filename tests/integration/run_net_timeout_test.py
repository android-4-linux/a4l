# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# A network daemon that owns its bus name and never answers must not hold up a4l: with a
# stand-in systemd-networkd that does not reply (networkd_stub_main.cpp) on a private bus
# standing in for the system bus, acl-net-probe must pick the networkd backend and read it as
# offline. The backend, made while the app starts, must give up waiting for the first read
# within a second (it waits 200 ms, and says so), and the read itself must end at a4l's 2 s
# call timeout, not sd-bus's default 25 s. Exits 77 (skip) without dbus-daemon.
#
# Usage: run_net_timeout_test.py <acl-net-probe> <acl-networkd-stub>
import shutil
import subprocess
import sys
import tempfile
import time

START_LIMIT_S = 1.0  # to the backend's "no answer" line: its constructor's wait
LIMIT_S = 10.0  # the whole probe, whose exit waits for the first read to end


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_net_timeout_test.py <acl-net-probe> <acl-networkd-stub>\n")
        return 2
    probe, stub = sys.argv[1], sys.argv[2]
    daemon = shutil.which("dbus-daemon")
    if daemon is None:
        sys.stdout.write("SKIP: dbus-daemon not installed\n")
        return 77
    problems = []
    with tempfile.TemporaryDirectory(prefix="a4l-net-") as d:
        bus = subprocess.Popen([daemon, "--session", "--nofork", "--print-address=1",
                                f"--address=unix:path={d}/bus"], stdout=subprocess.PIPE, text=True)
        procs = [bus]
        try:
            env = {"PATH": "/usr/bin:/bin", "DBUS_SYSTEM_BUS_ADDRESS": bus.stdout.readline().strip()}
            nd = subprocess.Popen([stub], env=env, stdout=subprocess.PIPE, text=True)
            procs.append(nd)
            if nd.stdout.readline().strip() != "STUB: ready":
                problems.append("the stand-in networkd did not start")
            else:
                start = time.monotonic()
                p = subprocess.Popen([probe], env=env, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True)
                gave_up = None
                err = []
                for ln in p.stderr:
                    err.append(ln)
                    if gave_up is None and "networkd: no answer in" in ln:
                        gave_up = time.monotonic() - start
                out = p.stdout.read() + "".join(err)
                p.wait(timeout=120)
                took = time.monotonic() - start
                if p.returncode != 0:
                    problems.append(f"the probe exited {p.returncode}")
                if gave_up is None:
                    problems.append("the backend did not say it stopped waiting for its first read")
                elif gave_up > START_LIMIT_S:
                    problems.append(f"the backend waited {gave_up:.1f} s for its first read "
                                    f"(limit {START_LIMIT_S:.0f} s)")
                if "backend   : networkd" not in out:
                    problems.append("the networkd backend was not chosen")
                if "connected : no" not in out:
                    problems.append("a daemon that does not answer was not read as offline")
                if took > LIMIT_S:
                    problems.append(f"the probe took {took:.1f} s (limit {LIMIT_S:.0f} s)")
                if problems:
                    problems.append("output:\n" + out[-2000:])
                else:
                    sys.stdout.write(f"OK: a networkd that does not answer holds the backend "
                                     f"{gave_up:.2f} s; its read ends at {took:.1f} s\n")
        finally:
            for q in reversed(procs):
                q.terminate()
                q.wait(timeout=10)
    if problems:
        sys.stderr.write("FAIL:\n  " + "\n  ".join(problems) + "\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
