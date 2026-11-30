# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# A locked keyring on a board with nobody at its screen. a4l asks for the default keyring to be
# unlocked when an app starts, and the app's start waits for the answer; with nobody there it
# never comes. stub_secret_service.py is a Secret Service whose default keyring is locked and
# whose prompt is never answered. With ACL_KEYRING_PROMPT=0 the keystore probe must not ask:
# keys in memory at once, and no Unlock call reaches the service.
#
# Runs a private session bus. Needs dbus-daemon and PyGObject; exits 77 (skip) without them.
#
# Usage: run_keystore_prompt_test.py <acl-keystore-probe>
import os
import shutil
import subprocess
import sys
import tempfile
import time

from run_notify_test import skip, start_bus, stop


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_keystore_prompt_test.py <acl-keystore-probe>\n")
        return 2
    probe_exe = sys.argv[1]
    try:
        import gi  # noqa: F401
    except ImportError:
        return skip("PyGObject not found")
    work = tempfile.mkdtemp(prefix="a4l-prompt-")
    bus = service = None
    try:
        bus, address = start_bus(work)
        if bus is None:
            return skip(address)
        env = {k: v for k, v in os.environ.items()
               if k not in ("ACL_KEYSTORE_BACKEND", "ACL_KEYRING_PROMPT")}
        env.update(DBUS_SESSION_BUS_ADDRESS=address, ACL_KEYRING_PROMPT="0")
        service = subprocess.Popen(
            [sys.executable, os.path.join(os.path.dirname(__file__), "stub_secret_service.py")],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True,
            start_new_session=True)
        if service.stdout.readline().strip() != "ready":
            return skip("the stand-in Secret Service did not come up")
        start = time.monotonic()
        try:
            p = subprocess.run([probe_exe, "unasked-key"], env=env, capture_output=True,
                               text=True, timeout=40)
            rc, out = p.returncode, p.stdout + p.stderr
        except subprocess.TimeoutExpired:
            rc, out = None, "(still waiting on the prompt after 40 s)"
        took = time.monotonic() - start
        stop(service)
        calls = service.stdout.read().split()
        service = None
        if rc != 0 or "backend    : memory" not in out or "not asking" not in out \
                or took > 10:
            sys.stderr.write(f"FAIL: ACL_KEYRING_PROMPT=0 (exit {rc}, {took:.1f} s)\n{out}\n")
            return 1
        if "Unlock" in calls or "Prompt" in calls:
            sys.stderr.write(f"FAIL: asked to unlock anyway: {calls}\n")
            return 1
    finally:
        stop(service)
        stop(bus)
        shutil.rmtree(work, ignore_errors=True)
    sys.stdout.write(f"OK: a locked keyring with ACL_KEYRING_PROMPT=0: keys in memory in "
                     f"{took:.1f} s, not asked\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
