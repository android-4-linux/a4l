# SPDX-License-Identifier: Apache-2.0
# Provenance: original test harness; plan.md §5 (Tier B), docs/ndk-scope.md (attach-as-bionic).
# No GPL-3.0 sources.
#
# a4l's own libandroid.so (src/ndk/bionic/acl_libandroid.c), staged into the bionic sysroot: an
# app's native code links libandroid.so, so without it a real engine's library cannot even load.
#
# This drives the ALooper family the way a real engine does — Flutter's engine threads each run an
# ALooper over real fds — from inside a bionic .so that has DT_NEEDED on libandroid.so:
#   - ALooper_prepare is idempotent per thread (forThread returns the same looper)
#   - a poll with nothing readable reports TIMEOUT rather than inventing an event
#   - ALooper_wake breaks a poll and reports WAKE, distinctly from a registered fd
#   - a write to a registered pipe reports back OUR ident, fd, events and data pointer
# i.e. a real epoll round trip, not merely a symbol that links.
#
# It also makes the NDK sensor calls a Unity engine makes when it loads (--sensor): the sensor
# list, each sensor's name, vendor, type and resolution, and a queue's events. a4l has no sensors
# on this path, and libunity.so did not load for want of getSensorList and the rest.
#
# And the performance hint calls a renderer makes on the API level alone (--perfhint): Google Maps
# crashed on the first of them, as a4l had none. --window: the function pointers in the window
# itself, which the same renderer calls.
#
# --libstdcxx: a library that takes operator new and the guards of static objects from
# libstdc++.so, as Prime Video's do. The NDK's copy, once staged, has empty functions.
#
# Needs a staged bionic runtime + the repro .so ($AOSP). SKIPs (exit 77) when absent.
#
# Usage: run_ndk_libandroid_test.py <acl-ndk-probe> <source_root>
import os
import subprocess
import sys
import tempfile

from ndk_probe_arch import probe_arch

SKIP = 77


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_ndk_libandroid_test.py <acl-ndk-probe> <source_root>\n")
        return 2
    probe, src_root = sys.argv[1], sys.argv[2]
    aosp = os.environ.get("ACL_AOSP_ROOT", "")
    if not aosp and os.environ.get("ACL_ART_HOME"):
        # The tree the host ART build is in: three levels above out/host/linux-x86.
        aosp = os.path.abspath(os.path.join(os.environ["ACL_ART_HOME"], "..", "..", ".."))
    if not aosp:
        sys.stdout.write("SKIP: neither ACL_AOSP_ROOT nor ACL_ART_HOME is set\n")
        return SKIP
    arch, wrapper, why = probe_arch(probe, aosp)
    if arch is None:
        sys.stdout.write(f"SKIP: {why}\n")
        return SKIP

    work = tempfile.mkdtemp(prefix="acl-ndk-libandroid-")
    try:
        tools = os.path.join(src_root, "tools")
        env = dict(os.environ, ACL_AOSP_ROOT=aosp, ACL_BIONIC_ARCH=arch)
        stage = os.path.join(work, "bionic-runtime")
        so_dir = os.path.join(work, "repro")
        try:
            subprocess.run([os.path.join(tools, "stage-bionic-runtime.sh"), stage],
                           check=True, capture_output=True, text=True, env=env)
            # Build the fixture against the runtime just staged: it links a4l's libandroid.so.
            subprocess.run([os.path.join(tools, "build-ndk-repro.sh"), so_dir], check=True,
                           capture_output=True, text=True,
                           env=dict(env, ACL_BIONIC_SYSROOT=os.path.join(stage, "bionic")))
        except subprocess.CalledProcessError as e:
            sys.stdout.write(f"SKIP: cannot stage bionic ({os.path.basename(e.cmd[0])})\n")
            return SKIP

        env.update({
            "ACL_BIONIC_LINKER": os.path.join(stage, "linker64"),
            "ACL_BIONIC_SYSROOT": os.path.join(stage, "bionic"),
            "ACL_BIONIC_STUB": os.path.join(stage, "stub"),
        })
        runs = {}
        for mode in ("--looper", "--sensor", "--perfhint", "--window", "--libstdcxx", "--config"):
            # --config: the host locale, as glibc reads it, is what AConfiguration carries.
            menv = dict(env, LANG="de_AT.UTF-8") if mode == "--config" else env
            if mode == "--config":
                menv.pop("LC_ALL", None)
                menv.pop("LC_MESSAGES", None)
            lib = "libcxxtest.so" if mode == "--libstdcxx" else "libndktest.so"
            p = subprocess.run(wrapper + [probe, os.path.join(so_dir, lib), mode],
                               env=menv, capture_output=True, text=True, timeout=120)
            runs[mode] = (p.returncode, p.stdout + p.stderr)
    finally:
        subprocess.run(["rm", "-rf", work], check=False)

    if "AConfiguration locale de-AT (PASS)" not in runs["--config"][1]:
        sys.stderr.write(f"FAIL: --config did not carry LANG=de_AT.UTF-8 as de-AT\n"
                         f"--- output ---\n{runs['--config'][1]}\n")
        return 1
    # 1200x720 px at 240 dpi is 800x480 dp: landscape (2), large (3), not long (1), night
    # yes (2) for a dark desktop, left to right (1) for German. The probe has no system
    # properties, so the SDK version is -1 there. The input fields, mcc and mnc are 0, and
    # so is every getter on a configuration that was never filled.
    want = ("AConfiguration 800x480dp smallest 480 density 240 orientation 2 size 3 long 1 "
            "night 2 layoutdir 1 sdk -1 rest 0 unfilled 0")
    if want not in runs["--config"][1]:
        sys.stderr.write(f"FAIL: --config did not print: {want}\n"
                         f"--- output ---\n{runs['--config'][1]}\n")
        return 1
    for mode, (rc, out) in runs.items():
        if rc != 0 or "(PASS)" not in out:
            sys.stderr.write(f"FAIL: {mode} exit {rc}\n--- output ---\n{out}\n")
            return 1
    sys.stdout.write("OK: acl's libandroid.so ALooper drives a real epoll round trip "
                     "(prepare/addFd/wake/pollOnce) from a bionic .so, and its NDK sensor calls "
                     "(the list, each sensor, a queue's events) answer as having no sensors, its "
                     "performance hint calls answer as having no manager, the GL "
                     "window's own calls answer, and its "
                     "AConfiguration carries the host locale (LANG=de_AT.UTF-8 is de-AT) and works out "
                     "the screen in dp, its size class and orientation from the display\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
