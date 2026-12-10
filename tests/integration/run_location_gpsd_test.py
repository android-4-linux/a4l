# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; the lines are in the form gpsd_json(5) documents,
# with made-up positions. No gpsd code. No GPL-3.0 sources.
#
# The gpsd location source, against a stand-in gpsd: a TCP server here that speaks the part
# of gpsd's protocol a4l uses. acl-location-probe runs with ACL_LOCATION=gpsd and ACL_GPSD
# at the stand-in, and must:
#   - send the ?WATCH command and take no position from a TPV report that has no fix;
#   - deliver a 3D fix that arrives split across two packets, with its height, speed and
#     bearing;
#   - reconnect when the daemon drops the connection, and deliver the two fixes the second
#     connection sends, a 2D one (no height) among them, past a SKY report between them;
#   - report that SKY report's satellites: two placed by PRN only, as an older gpsd sends
#     them, and one by gnssid and svid;
#   - ask for NMEA too, and pass on the two NMEA sentences of the second connection, but not
#     an AIS line or a sentence with a control character in it;
#   - with ACL_PROBE_NMEA=0, ask with "nmea":false and pass on none; with "later", ask
#     with "nmea":false, then, after the first fix, ask again with "nmea":true on the
#     same connection and pass on the sentences that follow.
# Then, with nothing listening at ACL_GPSD, the probe must say the source is gpsd, report
# no fix and end; it must not hang or crash.
#
# Usage: run_location_gpsd_test.py <acl-location-probe>
import socket
import subprocess
import sys
import threading
import time

WATCH = b'?WATCH={"enable":true,"json":true,"nmea":true};'
VERSION = b'{"class":"VERSION","release":"3.25","rev":"3.25","proto_major":3,"proto_minor":15}\r\n'
DEVICES = (b'{"class":"DEVICES","devices":[{"class":"DEVICE","path":"/dev/ttyACM0",'
           b'"driver":"u-blox","activated":"2026-11-27T20:50:00.000Z"}]}\r\n')
WATCHING = (b'{"class":"WATCH","enable":true,"json":true,"nmea":false,"raw":0,"scaled":false,'
            b'"timing":false,"split24":false,"pps":false}\r\n')
NO_FIX = b'{"class":"TPV","device":"/dev/ttyACM0","mode":1,"time":"2026-11-27T20:50:40.000Z"}\r\n'
FIX_A = (b'{"class":"TPV","device":"/dev/ttyACM0","mode":3,"time":"2026-11-27T20:50:41.000Z",'
         b'"lat":48.117300,"lon":11.516670,"altHAE":545.4,"altMSL":499.6,"epx":4.2,"epy":6.1,'
         b'"track":84.4,"speed":11.52,"eph":7.5}\r\n')
NMEA = (b'$GPRMC,205043.00,A,4807.044,N,01131.008,E,0.0,0.0,271126,,,A*6E\r\n'
        b'!AIVDM,1,1,,A,13aEOK?P00PD2wVMdLDRhgvL289?,0*26\r\n'
        b'$GPTXT,01,01,02,\x01bad*00\r\n'
        b'$GPGGA,205043.00,4807.044,N,01131.008,E,1,08,1.2,499.6,M,45.8,M,,*5C\r\n')
SKY = (b'{"class":"SKY","device":"/dev/ttyACM0","hdop":1.2,"satellites":['
       b'{"PRN":5,"el":31.0,"az":86.0,"ss":41.0,"used":true},'
       b'{"PRN":13,"el":12.0,"az":310.0,"ss":20.0,"used":false},'
       b'{"PRN":305,"gnssid":2,"svid":5,"el":55.0,"az":140.0,"ss":33.0,"used":false}]}\r\n')
FIX_B = (b'{"class":"TPV","device":"/dev/ttyACM0","mode":2,"time":"2026-11-27T20:50:43.000Z",'
         b'"lat":48.117400,"lon":11.516800,"epx":12.0,"epy":9.0}\r\n')
FIX_C = (b'{"class":"TPV","device":"/dev/ttyACM0","mode":3,"time":"2026-11-27T20:50:44.000Z",'
         b'"lat":48.117500,"lon":11.516900,"altHAE":546.0,"eph":6.0,"speed":0.0,"track":0.0}\r\n')


class StandIn:
    """Two connections' worth of gpsd, then nothing more."""

    def __init__(self):
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(2)
        self.listener.settimeout(20)
        self.port = self.listener.getsockname()[1]
        self.watched = []      # what each connection sent before it was answered
        self.error = None
        self.done = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def greet(self, conn):
        conn.settimeout(10)
        conn.sendall(VERSION)
        got = b""
        while WATCH not in got:
            chunk = conn.recv(256)
            if not chunk:
                raise RuntimeError(f"closed before ?WATCH; got {got!r}")
            got += chunk
        self.watched.append(got)
        conn.sendall(DEVICES + WATCHING)

    def run(self):
        try:
            conn, _ = self.listener.accept()
            with conn:
                self.greet(conn)
                conn.sendall(NO_FIX)
                half = len(FIX_A) // 2
                conn.sendall(FIX_A[:half])   # one report in two packets
                time.sleep(0.2)
                conn.sendall(FIX_A[half:])
                time.sleep(0.3)
            conn, _ = self.listener.accept()  # the reconnection
            with conn:
                self.greet(conn)
                conn.sendall(FIX_B + NMEA + SKY + FIX_C)
                self.done.wait(15)            # held open until the probe is finished
        except Exception as e:  # noqa: BLE001 - reported by the test
            self.error = e
        finally:
            self.listener.close()


class NmeaStandIn:
    """One connection: answers the first ?WATCH with a fix, then waits for the rest
    (each a line of its own) and sends NMEA and a second fix after the last."""

    def __init__(self, watches):
        self.want = watches
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(2)
        self.listener.settimeout(20)
        self.port = self.listener.getsockname()[1]
        self.watches = []
        self.connections = 0
        self.error = None
        self.done = threading.Event()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def next_watch(self, conn, buf):
        while b"\n" not in buf:
            chunk = conn.recv(256)
            if not chunk:
                raise RuntimeError(f"closed before a ?WATCH; got {buf!r}")
            buf += chunk
        line, _, rest = buf.partition(b"\n")
        if not line.startswith(b"?WATCH="):
            raise RuntimeError(f"not a ?WATCH: {line!r}")
        self.watches.append(line)
        return rest

    def run(self):
        try:
            conn, _ = self.listener.accept()
            self.connections += 1
            self.listener.settimeout(0.5)
            with conn:
                conn.settimeout(10)
                conn.sendall(VERSION)
                buf = self.next_watch(conn, b"")
                conn.sendall(DEVICES + WATCHING + FIX_B)
                for _ in range(self.want - 1):
                    buf = self.next_watch(conn, buf)
                conn.sendall(NMEA + FIX_C)
                self.done.wait(15)
            try:  # a second connection would be a fault
                extra, _ = self.listener.accept()
                self.connections += 1
                extra.close()
            except socket.timeout:
                pass
        except Exception as e:  # noqa: BLE001 - reported by the test
            self.error = e
        finally:
            self.listener.close()


def run_probe(probe, port, timeout, nmea=None, fixes=None):
    env = {"PATH": "/usr/bin:/bin", "ACL_LOCATION": "gpsd", "ACL_GPSD": f"127.0.0.1:{port}"}
    if nmea is not None:
        env["ACL_PROBE_NMEA"] = nmea
    cmd = [probe] if fixes is None else [probe, str(fixes), "20"]
    p = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=timeout)
    return p.returncode, p.stdout + p.stderr


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_location_gpsd_test.py <acl-location-probe>\n")
        return 2
    probe = sys.argv[1]

    gpsd = StandIn()
    try:
        rc, out = run_probe(probe, gpsd.port, 40)
    except subprocess.TimeoutExpired:
        sys.stderr.write("FAIL: the probe did not end\n")
        return 1
    finally:
        gpsd.done.set()
    gpsd.thread.join(5)
    if gpsd.error is not None:
        sys.stderr.write(f"FAIL: stand-in gpsd: {gpsd.error}\n{out}\n")
        return 1
    fixes = [ln for ln in out.splitlines() if ln.startswith("fix #")]
    want = [
        ("fix #1: lat=48.117300 lon=11.516670 acc=7.5m t=1795812641000ms", "the split 3D fix"),
        ("fix #2: lat=48.117400 lon=11.516800 acc=12.0m (no-alt) (no-speed) (no-bearing) "
         "t=1795812643000ms", "the 2D fix after the reconnection"),
        ("fix #3: lat=48.117500 lon=11.516900 acc=6.0m t=1795812644000ms", "the last fix"),
    ]
    problems = []
    if "source=gpsd available=1 delivering=1" not in out:
        problems.append("the source is not gpsd")
    if rc != 0:
        problems.append(f"exit {rc}")
    if len(gpsd.watched) != 2:
        problems.append(f"{len(gpsd.watched)} connection(s) sent ?WATCH, not 2")
    if fixes != [w for w, _ in want]:
        problems.append("fixes are not the three sent, in order")
    sky = [ln for ln in out.splitlines() if ln.startswith("sky: ")]
    if sky != ["sky: 3 in view, 1 used: 1/5* 1/13 6/5"]:
        problems.append(f"the satellites reported are {sky}, not GPS 5 (used), GPS 13 and "
                        "Galileo 5")
    nmea = [ln for ln in out.splitlines() if ln.startswith("nmea: ")]
    if nmea != ["nmea: GPRMC", "nmea: GPGGA", "nmea: 2 sentence(s)"]:
        problems.append(f"the NMEA passed on is {nmea}, not the RMC and GGA sentences")
    if problems:
        sys.stderr.write("FAIL: " + "; ".join(problems) + f"\n--- probe ---\n{out}\n")
        return 1

    # NMEA asked for only while wanted: never (ACL_PROBE_NMEA=0), and from the first fix
    # on (later), which asks again on the open connection. The stand-in sends its NMEA
    # either way: with 0, a4l must drop sentences it did not ask for.
    for mode, watches, want_nmea in (
            ("0", [b'"nmea":false'], []),
            ("later", [b'"nmea":false', b'"nmea":true'],
             ["nmea: GPRMC", "nmea: GPGGA", "nmea: 2 sentence(s)"])):
        stand_in = NmeaStandIn(len(watches))
        try:
            rc, out = run_probe(probe, stand_in.port, 40, nmea=mode, fixes=2)
        except subprocess.TimeoutExpired:
            sys.stderr.write(f"FAIL: ACL_PROBE_NMEA={mode}: the probe did not end\n")
            return 1
        finally:
            stand_in.done.set()
        stand_in.thread.join(5)
        got = [ln for ln in out.splitlines() if ln.startswith("nmea: ")]
        bad = []
        if stand_in.error is not None:
            bad.append(f"stand-in gpsd: {stand_in.error}")
        if len(stand_in.watches) != len(watches) or not all(
                w in got_w for w, got_w in zip(watches, stand_in.watches)):
            bad.append(f"?WATCH sent {stand_in.watches}, not {watches}")
        if stand_in.connections != 1:
            bad.append(f"{stand_in.connections} connections, not 1")
        if got != want_nmea:
            bad.append(f"the NMEA passed on is {got}, not {want_nmea}")
        if bad:
            sys.stderr.write(f"FAIL: ACL_PROBE_NMEA={mode}: " + "; ".join(bad)
                             + f"\n--- probe ---\n{out}\n")
            return 1

    # Nothing listening where ACL_GPSD points: no fix, and the probe ends.
    free = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    free.bind(("127.0.0.1", 0))
    port = free.getsockname()[1]
    free.close()
    try:
        rc, out = run_probe(probe, port, 40)
    except subprocess.TimeoutExpired:
        sys.stderr.write("FAIL: with no gpsd the probe did not end\n")
        return 1
    if (rc != 1 or "source=gpsd" not in out or "done (0 fix(es))" not in out
            or "is not reachable" not in out):
        sys.stderr.write(f"FAIL: with no gpsd: exit {rc}\n{out}\n")
        return 1

    sys.stdout.write("OK: three fixes from a stand-in gpsd, one split across packets and two "
                     "after it dropped the connection, with its NMEA; NMEA asked for only while "
                     "wanted; no gpsd is no fix\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
