# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tests; the command line tools of PipeWire and WirePlumber as a
# user runs them. No GPL-3.0 sources.
#
# A sound output with nothing to play is stopped, so that the sound server can suspend the
# device, and plays again with the next sound. A PipeWire daemon of the test's own, with an
# output that goes nowhere: no sound card and no desktop is involved.
#
# Usage: run_audio_rest_test.py <acl-audio-rest-probe>
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

SKIP = 77

CONF = """
context.properties = { core.daemon = true core.name = pipewire-0 support.dbus = false }
context.spa-libs = {
    audio.convert.* = audioconvert/libspa-audioconvert
    support.* = support/libspa-support
}
context.modules = [
    { name = libpipewire-module-protocol-native }
    { name = libpipewire-module-metadata }
    { name = libpipewire-module-spa-node-factory }
    { name = libpipewire-module-client-node }
    { name = libpipewire-module-access }
    { name = libpipewire-module-adapter }
    { name = libpipewire-module-link-factory }
    { name = libpipewire-module-session-manager }
]
context.objects = [
    { factory = adapter args = {
        factory.name = support.null-audio-sink node.name = test-out
        media.class = Audio/Sink audio.position = [ FL FR ] object.linger = true } }
]
"""


def state(env):
    """The state of a4l's stream, as the daemon has it: None while there is none."""
    p = subprocess.run(["pw-dump"], env=env, capture_output=True, text=True, timeout=10)
    try:
        objects = json.loads(p.stdout)
    except ValueError:
        return None
    for o in objects:
        info = o.get("info") or {}
        # The client that has the stream carries the name as well.
        if (o.get("type", "").endswith(":Node")
                and (info.get("props") or {}).get("node.name") == "acl-audiotrack"):
            return info.get("state")
    return None


def wait_state(env, want, seconds):
    end = time.monotonic() + seconds
    seen = None
    while time.monotonic() < end:
        seen = state(env)
        if seen in want:
            return seen, True
        time.sleep(0.05)
    return seen, False


def main():
    probe = sys.argv[1]
    for tool in ("pipewire", "wireplumber", "pw-dump"):
        if shutil.which(tool) is None:
            print(f"SKIP: no {tool}")
            return SKIP
    with tempfile.TemporaryDirectory(prefix="a4lpw") as d:
        os.chmod(d, 0o700)
        conf = os.path.join(d, "a4l-test.conf")
        with open(conf, "w") as f:
            f.write(CONF)
        env = {k: v for k, v in os.environ.items()
               if not k.startswith(("PIPEWIRE", "PULSE", "WAYLAND", "DISPLAY"))}
        env.update(HOME=d, XDG_RUNTIME_DIR=d, XDG_CONFIG_HOME=d + "/config",
                   XDG_STATE_HOME=d + "/state", XDG_CACHE_HOME=d + "/cache",
                   DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                   DBUS_SYSTEM_BUS_ADDRESS="unix:path=/nonexistent",
                   ACL_AUDIO="pipewire")
        log = open(os.path.join(d, "daemons.log"), "w+")
        procs = []
        failures = []
        try:
            procs.append(subprocess.Popen(["pipewire", "-c", conf], env=env, stdout=log,
                                          stderr=log))
            end = time.monotonic() + 10
            while not os.path.exists(d + "/pipewire-0") and time.monotonic() < end:
                time.sleep(0.05)
            # The profile that only connects streams: it looks for no hardware.
            procs.append(subprocess.Popen(["wireplumber", "-p", "policy"], env=env,
                                          stdout=log, stderr=log))
            time.sleep(1.5)
            app = subprocess.Popen([probe], env=env, stdout=subprocess.PIPE, stderr=log,
                                   text=True)
            procs.append(app)

            def line(want):
                got = app.stdout.readline().strip()
                if not got.startswith(want):
                    failures.append(f"the probe said {got!r}, not {want!r}")
                return got

            line("opened")
            seen, ok = wait_state(env, ("idle", "suspended"), 2.5)
            print(f"opened: {seen}")
            if not ok:
                failures.append(f"the stream is {seen} before its first sound")
            line("playing")
            seen, ok = wait_state(env, ("running",), 3)
            print(f"playing: {seen}")
            if not ok:
                failures.append(f"the stream is {seen} while it plays")
            line("quiet")
            seen, ok = wait_state(env, ("idle", "suspended"), 4)
            print(f"quiet: {seen}")
            if not ok:
                failures.append(f"the stream is still {seen} with nothing to play")
            line("again")
            seen, ok = wait_state(env, ("running",), 1)
            print(f"again: {seen}")
            if not ok:
                failures.append(f"the stream is {seen} when it plays again")
            left = line("pending")
            print(left)
            if left != "pending 0":
                failures.append(f"the second tone was not played out: {left}")
            app.wait(timeout=10)
        finally:
            for p in reversed(procs):
                if p.poll() is None:
                    p.terminate()
                    try:
                        p.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        p.kill()
                        p.wait()
            if failures:
                log.seek(0)
                sys.stderr.write(log.read()[-3000:])
            log.close()
    for f in failures:
        print("FAIL:", f)
    return 1 if failures else 0


sys.exit(main())
