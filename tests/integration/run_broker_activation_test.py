# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# How the app broker comes to run, with no app at all:
#
#   - one broker to a socket: a second on the same path refuses, and a socket file a broker
#     that died left behind is taken over;
#   - a listening socket passed in as systemd passes one (LISTEN_FDS) is served, and its
#     file is left where it is when the broker goes;
#   - --idle-exit: with no app connected for that long the broker leaves with status 0 and
#     takes its own socket file with it;
#   - `a4l open` on the default socket starts the broker that is not there, and does not
#     where the socket was named or ACL_BROKER_START=0 is set;
#   - a broker started outside the session takes the display `a4l open` sends, and no
#     variable that is not the session's.
#
# Usage: run_broker_activation_test.py <a4l>
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

# The broker's wire (src/broker/broker.h).
BROKER_VERSION = 9
OPEN, OPENED, OPEN_UNKNOWN = 18, 19, 2
ABSENT = b"com.acl.absent"


def wire(*fields):
    out = struct.pack("<I", 1)
    for f in fields:
        out += struct.pack("<I", len(f)) + f if isinstance(f, bytes) else struct.pack("<I", f)
    return out


def ask(path, session=()):
    """Open of a package nobody has: the broker's status, or None with no answer."""
    s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    s.settimeout(5)
    try:
        s.connect(path)
        s.send(wire(OPEN, BROKER_VERSION, ABSENT, len(session), *session))
        got = s.recv(64)
    except OSError:
        return None
    finally:
        s.close()
    if len(got) != 12:
        return None
    frame, kind, status = struct.unpack("<III", got)
    return status if (frame, kind) == (1, OPENED) else None


def wait_for(what, seconds=10):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if what():
            return True
        time.sleep(0.05)
    return what()


def main():
    acl = os.path.abspath(sys.argv[1])
    work = tempfile.mkdtemp(prefix="a4l-activation-")
    started = []
    try:
        run_dir = os.path.join(work, "run")
        os.mkdir(run_dir, 0o700)
        env = dict(os.environ, XDG_RUNTIME_DIR=run_dir, HOME=work,
                   XDG_DATA_HOME=os.path.join(work, "data"))
        for k in ("ACL_BROKER", "ACL_BROKER_START", "LISTEN_FDS", "LISTEN_PID",
                  "WAYLAND_DISPLAY", "DISPLAY"):
            env.pop(k, None)
        os.makedirs(os.path.join(work, "data", "a4l"))

        def broker(*args, **kw):
            p = subprocess.Popen([acl, "broker", *args], env=kw.pop("env", env),
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
                                 **kw)
            started.append(p)
            return p

        # One broker to a socket.
        named = os.path.join(run_dir, "named", "broker.sock")
        first = broker("--socket=" + named)
        if not wait_for(lambda: ask(named) == OPEN_UNKNOWN):
            sys.stderr.write("FAIL: the broker does not answer\n")
            return 1
        second = broker("--socket=" + named)
        try:
            code = second.wait(timeout=10)
        except subprocess.TimeoutExpired:
            sys.stderr.write("FAIL: a second broker on the socket stayed\n")
            return 1
        said = second.stderr.read()
        if code != 1 or "a broker already runs on " + named not in said:
            sys.stderr.write(f"FAIL: a second broker: exit {code}\n{said}\n")
            return 1
        if ask(named) != OPEN_UNKNOWN:
            sys.stderr.write("FAIL: the first broker stopped answering\n")
            return 1
        # It dies, and leaves its socket file and its lock file: the next takes both.
        first.kill()
        first.wait()
        if not os.path.exists(named) or ask(named) is not None:
            sys.stderr.write("FAIL: a killed broker left no dead socket to test with\n")
            return 1
        third = broker("--socket=" + named, "--idle-exit=1")
        if not wait_for(lambda: ask(named) == OPEN_UNKNOWN):
            sys.stderr.write("FAIL: the socket of a broker that died was not taken over\n"
                             f"{third.stderr.read() if third.poll() is not None else ''}\n")
            return 1
        # Idle for a second, it goes, with its socket file.
        try:
            code = third.wait(timeout=10)
        except subprocess.TimeoutExpired:
            sys.stderr.write("FAIL: an idle broker stayed\n")
            return 1
        said = third.stderr.read()
        if code != 0 or "no app for 1 s: leaving" not in said or os.path.exists(named):
            sys.stderr.write(f"FAIL: idle exit: status {code}, socket there: "
                             f"{os.path.exists(named)}\n{said}\n")
            return 1

        # A socket passed in, as systemd passes one: descriptor 3, LISTEN_PID the broker's.
        passed = os.path.join(run_dir, "passed.sock")
        listening = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        listening.bind(passed)
        listening.listen(8)
        # A client that comes before the broker waits in the queue, which is the point.
        early = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        early.settimeout(10)
        early.connect(passed)
        early.send(wire(OPEN, BROKER_VERSION, ABSENT, 0))

        def activate(sock):
            """The broker with `sock` as descriptor 3 and LISTEN_PID its own pid: the
            shell names itself and becomes the broker."""
            def third():
                os.dup2(sock.fileno(), 3)
                os.set_inheritable(3, True)
            p = subprocess.Popen(
                ["/bin/sh", "-c", 'LISTEN_PID=$$ LISTEN_FDS=1 exec "$0" broker --idle-exit=1',
                 acl], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
                preexec_fn=third, close_fds=False)
            started.append(p)
            return p

        activated = activate(listening)
        try:
            got = early.recv(64)
        except OSError:
            got = b""
        early.close()
        if len(got) != 12 or struct.unpack("<III", got) != (1, OPENED, OPEN_UNKNOWN):
            activated.kill()
            sys.stderr.write(f"FAIL: the client that waited on the passed socket got {got!r}\n"
                             f"{activated.stderr.read()}\n")
            return 1
        try:
            code = activated.wait(timeout=10)
        except subprocess.TimeoutExpired:
            sys.stderr.write("FAIL: the activated broker did not leave when idle\n")
            return 1
        said = activated.stderr.read()
        if code != 0 or f"listening on {passed}, a socket passed in" not in said \
                or not os.path.exists(passed):
            sys.stderr.write(f"FAIL: the activated broker: status {code}, socket file there: "
                             f"{os.path.exists(passed)}\n{said}\n")
            return 1
        listening.close()
        # What is passed must be a listening socket of the broker's kind.
        wrong = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        wrong.bind(os.path.join(run_dir, "stream.sock"))
        wrong.listen(1)

        default = os.path.join(run_dir, "a4l", "broker.sock")
        refused = activate(wrong)
        refused.wait(timeout=15)
        said = refused.stderr.read()
        wrong.close()
        if "is not a listening SOCK_SEQPACKET socket" not in said \
                or f"listening on {default} " not in said:
            sys.stderr.write(f"FAIL: a stream socket passed in was not set aside\n{said}\n")
            return 1

        # A broker started with no display takes the asker's, for the apps it starts, and
        # the session's other variables it lacks; nothing else, and nothing twice.
        bare = {k: v for k, v in env.items()
                if k not in ("XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "LANG",
                             "XDG_SESSION_DESKTOP", "DBUS_SESSION_BUS_ADDRESS")}
        outside = broker("--socket=" + named, env=bare)
        if not wait_for(lambda: ask(named) == OPEN_UNKNOWN):
            sys.stderr.write("FAIL: the broker with a bare environment does not answer\n")
            return 1
        for _ in range(2):
            subprocess.run([acl, "open", ABSENT.decode(), "--socket=" + named],
                           env=dict(bare, WAYLAND_DISPLAY="wayland-test", ACL_SECRET="no",
                                    XDG_CURRENT_DESKTOP="KDE", LD_PRELOAD=""),
                           capture_output=True, text=True, timeout=30)
        outside.terminate()
        said = outside.communicate(timeout=10)[1]
        if said.count("took WAYLAND_DISPLAY, XDG_CURRENT_DESKTOP from the session of pid ") \
                != 1 or said.count("took ") != 1:
            sys.stderr.write(f"FAIL: what the broker took of the asker's session\n{said}\n")
            return 1
        os.unlink(named)

        # `a4l open` on the default socket starts the broker that is not there.
        if os.path.exists(default):
            sys.stderr.write("FAIL: the default socket is still there\n")
            return 1

        def open_absent(*args, **more):
            p = subprocess.run([acl, "open", ABSENT.decode(), *args], env=dict(env, **more),
                               capture_output=True, text=True, timeout=30)
            return p.returncode, p.stdout + p.stderr

        code, out = open_absent(ACL_BROKER_START="0")
        if code != 1 or "open: no broker runs on " + default not in out \
                or os.path.exists(default):
            sys.stderr.write(f"FAIL: ACL_BROKER_START=0: exit {code}\n{out}\n")
            return 1
        code, out = open_absent("--socket=" + named)
        if code != 1 or "open: no broker runs on " + named not in out \
                or os.path.exists(named):
            sys.stderr.write(f"FAIL: a named socket with no broker: exit {code}\n{out}\n")
            return 1
        code, out = open_absent(WAYLAND_DISPLAY="wayland-test", ACL_SECRET="no")
        if code != 1 or "com.acl.absent is not installed" not in out:
            sys.stderr.write(f"FAIL: `a4l open` with no broker running: exit {code}\n{out}\n")
            return 1
        if ask(default) != OPEN_UNKNOWN:
            sys.stderr.write("FAIL: `a4l open` left no broker on the default socket\n")
            return 1
        # It is no child of the test's: found by the lock it holds.
        pids = subprocess.run(["pgrep", "-f", f"broker --socket={default} --idle-exit=30"],
                              capture_output=True, text=True).stdout.split()
        if len(pids) != 1:
            sys.stderr.write(f"FAIL: brokers started by `a4l open`: {pids}\n")
            return 1
        os.kill(int(pids[0]), 15)
        if not wait_for(lambda: not os.path.exists(f"/proc/{pids[0]}")):
            sys.stderr.write("FAIL: the started broker did not end\n")
            return 1
        # Two at once start one broker between them.
        both = [subprocess.Popen([acl, "open", ABSENT.decode()], env=env,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
                for _ in range(2)]
        outs = [p.communicate(timeout=30)[1] for p in both]
        pids = subprocess.run(["pgrep", "-f", f"broker --socket={default} --idle-exit=30"],
                              capture_output=True, text=True).stdout.split()
        for pid in pids:
            os.kill(int(pid), 15)
        if len(pids) != 1 or any("com.acl.absent is not installed" not in o for o in outs):
            sys.stderr.write(f"FAIL: two `a4l open` at once: brokers {pids}\n{outs}\n")
            return 1
        print("OK: one broker to a socket; a passed socket is served; idle exit; "
              "`a4l open` starts the broker")
        return 0
    finally:
        for p in started:
            if p.poll() is None:
                p.kill()
                p.wait()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
