# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# a4l refresh: the installed apps are compiled again after the runtime changed, and only then;
# one the compiler refuses is not tried again on the same runtime; what a stopped compiler left
# is swept; a filter chosen by hand is kept; and on battery it compiles nothing until the kernel
# says that the charger is there. The compiler is a script that writes what it was asked for, so
# no ART is needed. The charger's message is sent by this test, which a network namespace of its
# own allows: where the machine refuses one that step is left out, and said so.
#
# Usage: run_refresh_test.py <a4l>
import os
import platform
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import zipfile

ISA = "arm64" if platform.machine() == "aarch64" else "x86_64"
DEX2OAT = """#!/bin/sh
for a; do case "$a" in
  --oat-file=*) out=${a#--oat-file=} ;;
  --dex-file=*) apk=${a#--dex-file=} ;;
  --compiler-filter=*) filter=${a#--compiler-filter=} ;;
esac; done
echo "$filter $apk" >> "$CALLS"
case "$apk" in */com.a.bad/*) exit 1 ;; esac
[ -z "$SLOW" ] || exec sleep 30
echo odex > "$out"
echo vdex > "${out%.odex}.vdex"
"""


def plug_in(power):
    """In the namespace: the charger comes, and the kernel's message of it."""
    with open(os.path.join(power, "battery/status"), "w") as fh:
        fh.write("Charging\n")
    s = socket.socket(socket.AF_NETLINK, socket.SOCK_DGRAM, 15)  # NETLINK_KOBJECT_UEVENT
    s.bind((0, 0))
    body = b"change@/devices/x\0ACTION=change\0DEVPATH=/devices/x\0SUBSYSTEM=power_supply\0"
    header = (len(body) + 16).to_bytes(4, sys.byteorder) + bytes(4) + bytes(8)
    s.sendto(header + body, (0, 1))


def main() -> int:
    if len(sys.argv) == 4 and sys.argv[1] == "--in-namespace":
        # a4l in this namespace, then the message.
        a4l, power = sys.argv[2:]
        p = subprocess.Popen([a4l, "refresh"])
        time.sleep(1.5)
        if os.path.exists(os.environ["CALLS"]) or p.poll() is not None:
            p.kill()
            print("FAIL: it did not wait for the charger")
            return 1
        plug_in(power)
        try:
            return p.wait(timeout=20)
        except subprocess.TimeoutExpired:
            p.kill()
            print("FAIL: the charger's message did not wake it")
            return 1
    a4l = os.path.abspath(sys.argv[1])
    work = tempfile.mkdtemp(prefix="a4l-refresh-")
    calls = os.path.join(work, "calls")
    packages = os.path.join(work, "packages")
    power = os.path.join(work, "power")
    art = os.path.join(work, "art")

    def put(path, text, mode=0o644):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as fh:
            fh.write(text)
        os.chmod(path, mode)

    def battery(status):
        put(os.path.join(power, "battery/status"), status + "\n")

    def oat(pkg):
        return os.path.join(packages, pkg, "7/oat", ISA)

    def called():
        """The compiler's calls since the last look."""
        if not os.path.exists(calls):
            return []
        with open(calls) as fh:
            got = [line.split()[0] + " " + line.split("/")[-3] for line in fh]
        os.remove(calls)
        return sorted(got)

    env = {k: v for k, v in os.environ.items() if not k.startswith("ACL_")}
    env.update(ACL_ART_HOME=art, ACL_ART_BOOT_IMAGE=os.path.join(work, "fw/boot.art"),
               ACL_ART_HOST_BOOTSTRAP=os.path.join(work, "hostboot.jar"),
               ACL_PACKAGES_DIR=packages, ACL_TEST_POWER_SUPPLY=power, CALLS=calls,
               XDG_DATA_HOME=os.path.join(work, "data"))

    def refresh():
        return subprocess.run([a4l, "refresh"], env=env, capture_output=True, text=True,
                              timeout=60)

    try:
        put(os.path.join(art, "bin/dex2oat64"), DEX2OAT, 0o755)
        put(os.path.join(work, "hostboot.jar"), "one")
        put(os.path.join(work, "fw", ISA, "boot.art"), "image")
        put(os.path.join(work, "fw", ISA, "boot.bcp"), "/x/core.jar\n")
        put(os.path.join(power, "battery/type"), "Battery\n")
        battery("Full")
        for pkg in ("com.a.good", "com.a.bad"):
            d = os.path.join(packages, pkg, "7")
            put(os.path.join(d, "base.apk"), "apk")
            put(os.path.join(d, "package.properties"), "versionCode=7\n")
            with zipfile.ZipFile(os.path.join(d, "base.dm"), "w") as z:
                z.writestr("primary.prof", b"pro\x00015\x00rest")
        both = ["speed-profile com.a.bad", "speed-profile com.a.good"]
        gone = subprocess.Popen(["true"])
        gone.wait()
        put(os.path.join(oat("com.a.good"), f".base.{gone.pid}.odex"), "half")
        put(os.path.join(oat("com.a.good"), f".base.{os.getpid()}.odex"), "in use")

        steps = [("the first time", lambda: None, both),
                 ("with nothing changed", lambda: None, []),
                 ("with the same runtime copied",
                  lambda: put(os.path.join(work, "hostboot.jar"), "one"), []),
                 ("with another runtime",
                  lambda: put(os.path.join(work, "hostboot.jar"), "two"), both)]
        for what, change, want in steps:
            change()
            p = refresh()
            got = called()
            if p.returncode != 0 or got != want:
                print(f"FAIL: {what}: compiled {got}, not {want}\n{p.stderr[-3000:]}")
                return 1
        files = sorted(os.listdir(oat("com.a.good")))
        if files != [f".base.{os.getpid()}.odex", "base.key", "base.odex", "base.vdex"]:
            print(f"FAIL: beside the compiled code: {files}")
            return 1

        # Compiled by hand with another filter, which the next runtime's keeps.
        good = os.path.join(packages, "com.a.good/7/base.apk")
        subprocess.run([a4l, "dexopt", good, "--filter=speed"], env=env, capture_output=True,
                       check=True)
        called()
        put(os.path.join(work, "hostboot.jar"), "three")
        refresh()
        got = called()
        if got != ["speed com.a.good", "speed-profile com.a.bad"]:
            print(f"FAIL: a chosen filter: compiled {got}")
            return 1

        # Stopped while it compiles, as at a logout: the compiler ends by the same signal to
        # the group, and the app is compiled the next time.
        put(os.path.join(work, "hostboot.jar"), "stopped")
        p = subprocess.Popen([a4l, "refresh"], env=dict(env, SLOW="1"),
                             stderr=subprocess.DEVNULL, start_new_session=True)
        for _ in range(100):
            if os.path.exists(calls) and "com.a.good" in open(calls).read():
                break
            time.sleep(0.05)
        time.sleep(0.2)
        os.killpg(p.pid, signal.SIGTERM)
        p.wait(timeout=20)
        time.sleep(0.3)
        try:
            os.killpg(p.pid, 0)
            os.killpg(p.pid, signal.SIGKILL)
            print("FAIL: the compiler outlived SIGTERM")
            return 1
        except ProcessLookupError:
            pass
        called()
        refresh()
        got = called()
        if got != ["speed com.a.good"]:
            print(f"FAIL: after being stopped: compiled {got}")
            return 1

        # On battery.
        put(os.path.join(work, "hostboot.jar"), "four")
        battery("Discharging")
        unshare = shutil.which("unshare")
        cmd = [unshare or "", "--user", "--map-root-user", "--net"]
        if unshare and subprocess.run(cmd + ["true"], capture_output=True).returncode == 0:
            p = subprocess.run(cmd + [sys.executable, os.path.abspath(__file__),
                                      "--in-namespace", a4l, power],
                               env=env, capture_output=True, text=True, timeout=60)
            got = called()
            if p.returncode != 0 or len(got) != 2:
                print(f"FAIL: on battery: compiled {got}\n{p.stdout}{p.stderr[-3000:]}")
                return 1
            waited = "compiled when the charger came"
        else:
            p = subprocess.Popen([a4l, "refresh"], env=env, stderr=subprocess.DEVNULL)
            time.sleep(1.5)
            p.send_signal(signal.SIGTERM)
            p.wait(timeout=20)
            if called():
                print("FAIL: it compiled on battery")
                return 1
            waited = "nothing compiled on battery (no namespace: the charger was not tried)"
        print(f"OK: compiled once for each runtime, a refused app too; a chosen filter kept; "
              f"leftovers swept; stopped by SIGTERM and "
              f"resumed; {waited}")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
