# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# A network daemon that owns its bus name and never answers must not hold up a4l: with a
# stand-in systemd-networkd that does not reply (networkd_stub_main.cpp) on a private bus
# standing in for the system bus, acl-net-probe must pick the networkd backend and take the
# state from the kernel's routing table. The backend, made while the app starts, must give up
# waiting for the first read within a second (it waits 200 ms, and says so), and the read
# itself must end at a4l's 2 s call timeout, not sd-bus's default 25 s. Exits 77 (skip)
# without dbus-daemon.
#
# The second part gives the probe a network namespace of its own, where the test adds and
# removes a default route while it runs: offline at the start, then connected, then offline.
# It is left out, and said so, where a user may not make one.
#
# Usage: run_net_timeout_test.py <acl-net-probe> <acl-networkd-stub>
import shutil
import subprocess
import sys
import tempfile
import time

START_LIMIT_S = 1.0  # to the backend's "no answer" line: its constructor's wait
CHANGES = """
ip link add a4l0 type dummy && ip addr add 192.0.2.2/24 dev a4l0 || exit 70
"$0" --watch=6 & p=$!
sleep 3; ip link set a4l0 up && ip route add default via 192.0.2.1
sleep 1; ip link set a4l0 down
wait $p
"""
LIMIT_S = 10.0  # the whole probe, whose exit waits for the first read to end


def host_online() -> bool:
    """Whether the host has an IPv4 or IPv6 default route through a running interface."""
    for family in ("-4", "-6"):
        p = subprocess.run(["ip", family, "route", "show", "default"], capture_output=True,
                           text=True, check=False)
        for ln in p.stdout.splitlines():
            dev = ln.split(" dev ")[1].split()[0] if " dev " in ln else "lo"
            if dev != "lo" and "linkdown" not in ln:
                return True
    return False


def route_changes(probe: str, env: dict) -> list:
    """Problems found while a default route comes and goes; None where that cannot be tried."""
    cmd = ["unshare", "--map-current-user", "--net", "--keep-caps", "sh", "-c"]
    try:
        can = subprocess.run([*cmd, "ip link add a4l0 type dummy"], capture_output=True, check=False)
    except FileNotFoundError:
        return None
    if can.returncode != 0:
        return None
    p = subprocess.run([*cmd, CHANGES, probe], env=env, capture_output=True, text=True,
                       timeout=60, check=False)
    changes = [ln.split(":", 1)[1].strip() for ln in p.stdout.splitlines()
               if ln.startswith("changed")]
    want = ["connected=yes transport=ETHERNET", "connected=no transport=NONE"]
    if p.returncode == 0 and "connected : no" in p.stdout and changes == want:
        return []
    return [f"route changes: exit {p.returncode}, told {changes}, wanted {want}\n"
            + (p.stdout + p.stderr)[-2000:]]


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
            env = {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "DBUS_SYSTEM_BUS_ADDRESS": bus.stdout.readline().strip()}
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
                want = "yes" if host_online() else "no"
                if f"connected : {want}" not in out:
                    problems.append(f"the host's default route says connected={want}, "
                                    "the backend does not")
                if took > LIMIT_S:
                    problems.append(f"the probe took {took:.1f} s (limit {LIMIT_S:.0f} s)")
                if problems:
                    problems.append("output:\n" + out[-2000:])
                changed = route_changes(probe, env)
                if changed is None:
                    sys.stdout.write("not tried: a network namespace of the test's own\n")
                else:
                    problems += changed
                if not problems:
                    sys.stdout.write(f"OK: a networkd that does not answer holds the backend "
                                     f"{gave_up:.2f} s; its read ends at {took:.1f} s; "
                                     f"connected={want} by the routing table\n")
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
