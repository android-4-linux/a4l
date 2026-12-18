# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; 3GPP TS 27.007 and 27.005 (the AT commands), 23.040 (the
# PDUs); Linux's sysfs; ModemManager(8). No GPL-3.0 sources.
#
# A modem for the real ModemManager, with no hardware and no network: it answers AT commands on a
# pseudo terminal. ModemManager takes a port only if it is a device in /sys, so it runs in a
# bubblewrap sandbox whose /sys holds one made-up USB modem, and whose /dev holds that port: it
# cannot see the machine's own.
import fcntl
import os
import pty
import re
import termios
import threading
import time
import tty

NAME = "ttyACM9"
RULES = """ACTION!="add|change|move|bind", GOTO="a4l_end"
ATTRS{idVendor}=="1209", ATTRS{idProduct}=="a411", ENV{ID_MM_DEVICE_PROCESS}="1"
SUBSYSTEM=="tty", ENV{ID_MM_CANDIDATE}="1"
LABEL="a4l_end"
"""


class AtModem:
    """What ModemManager asks of a GSM modem, and no more: the rest gets ERROR.

    calls: {index: [direction, state, number]}, as +CLCC tells of them (0 outgoing, 1 incoming;
    0 active, 2 dialing, 3 ringing out, 4 ringing in). sent: the PDUs it was given to send.
    store: {index: PDU} of those that came.
    """

    def __init__(self):
        self.fd, slave = pty.openpty()
        tty.setraw(self.fd)
        tty.setraw(slave)
        self.slave, self.name = slave, os.ttyname(slave)  # held open: the port is never gone
        self.echo = True
        self.calls, self.sent, self.pdu, self.store = {}, [], None, {}
        self.lock, self.cops = threading.Lock(), "0"
        threading.Thread(target=self.run, daemon=True).start()
        threading.Thread(target=self.share, daemon=True).start()

    def share(self):
        """A real port is free again once closed; this one, held open here, stays exclusive."""
        while True:
            fcntl.ioctl(self.slave, termios.TIOCNXCL)
            time.sleep(0.01)

    def put(self, text):
        with self.lock:
            os.write(self.fd, text.encode("latin-1"))

    def say(self, line):
        self.put(f"\r\n{line}\r\n")

    def run(self):
        buf = b""
        while True:
            try:
                data = os.read(self.fd, 4096)
            except OSError:
                return
            if self.echo and self.pdu is None:
                self.put(data.decode("latin-1"))
            buf += data
            while True:
                if self.pdu is not None:
                    if b"\x1a" not in buf:
                        break
                    body, buf = buf.split(b"\x1a", 1)
                    self.pdu = None
                    self.sent.append(body.decode("latin-1").strip())
                    self.say(f"+CMGS: {len(self.sent)}")
                    self.say("OK")
                    continue
                m = re.search(rb"[\r\n]", buf)
                if not m:
                    break
                line, buf = buf[:m.start()].decode("latin-1").strip(), buf[m.end():]
                if line:
                    self.command(line)

    def command(self, line):
        if not line.upper().startswith("AT"):
            return
        c = line[2:]
        u = c.upper()
        if u.startswith("E0"):
            self.echo = False
        fixed = {
            "+CGMI": "a4l", "+GMI": "a4l", "+CGMM": "Pretend", "+GMM": "Pretend", "+CGMR": "1",
            "+GMR": "1", "+CGSN": "490154203237518", "+GSN": "490154203237518",
            "+CIMI": "001010123456789", "+GCAP": "+GCAP: +CGSM", "+CPIN?": "+CPIN: READY",
            "+CFUN?": "+CFUN: 1", "+CSQ": "+CSQ: 20,99",
            "+CREG?": "+CREG: 2,1,\"0001\",\"00000001\"",
            "+CGREG?": "+CGREG: 2,1,\"0001\",\"00000001\",7",
            "+CEREG?": "+CEREG: 2,1,\"0001\",\"00000001\",7",
            "+CREG=?": "+CREG: (0-2)", "+CGREG=?": "+CGREG: (0-2)", "+CEREG=?": "+CEREG: (0-2)",
            "+COPS=3,2;+COPS?": "+COPS: 0,2,\"00101\",7",
            "+COPS=3,0;+COPS?": "+COPS: 0,0,\"Test\",7",
            "+CLCC=?": "+CLCC: 0", "+CESQ=?": "+CESQ: 99",
            "+CNUM": "+CNUM: \"\",\"+15555550100\",145",
            "+CSCS=?": "+CSCS: (\"IRA\",\"GSM\",\"UCS2\")", "+CSCS?": "+CSCS: \"IRA\"",
            "+CMGF=?": "+CMGF: (0,1)", "+CMGF?": "+CMGF: 0", "+CNMI=?":
            "+CNMI: (0-2),(0-3),(0,2),(0-2),(0,1)", "+CSMS?": "+CSMS: 0,1,1,1",
            "+CPMS=?": "+CPMS: (\"ME\",\"SM\"),(\"ME\",\"SM\"),(\"ME\",\"SM\")",
            "+CPMS?": "+CPMS: \"ME\",0,50,\"ME\",0,50,\"ME\",0,50",
            "+CGDCONT=?": "+CGDCONT: (1-4),\"IP\",,,(0),(0)", "+WS46=?": "+WS46: (12,22,28)",
            "+CLCK=?": "+CLCK: (\"SC\",\"PN\")", "+CRSM=176,28486,0,0,17":
            "+CRSM: 144,0,\"0054657374FFFFFFFFFFFFFFFFFFFFFFFF\"",
            "+CRSM=176,12258,0,0,10": "+CRSM: 144,0,\"98101000000000000010\"",
            "+CRSM=176,28589,0,0,4": "+CRSM: 144,0,\"00000002\"", "+CIND=?":
            "+CIND: (\"signal\",(0-5))", "+CCLK?": "+CCLK: \"26/12/18,00:00:00+00\""}
        if u in fixed:
            self.say(fixed[u])
            self.say("OK")
        elif re.fullmatch(r"\+COPS=3,[02]", u):
            self.cops = u[-1]
            self.say("OK")
        elif u == "+COPS?":
            self.say('+COPS: 0,2,"00101",7' if self.cops == "2" else '+COPS: 0,0,"Pretend Net",7')
            self.say("OK")
        elif u.startswith("+CMGS="):
            self.pdu = b""
            self.put("\r\n> ")
        elif u.startswith("+CPMS="):
            self.say("+CPMS: 0,50,0,50,0,50")
            self.say("OK")
        elif u.startswith("+CMGR=") and u[6:] in self.store:
            pdu = self.store[u[6:]]
            self.say(f"+CMGR: 0,,{len(pdu) // 2 - 1}\r\n{pdu}")
            self.say("OK")
        elif u.startswith("+CMGL"):
            for i, pdu in self.store.items():
                self.say(f"+CMGL: {i},0,,{len(pdu) // 2 - 1}\r\n{pdu}")
            self.say("OK")
        elif u.startswith("+CMGD="):
            self.store.pop(u[6:].split(",")[0], None)
            self.say("OK")
        elif u == "+CLCC":
            for i, (way, stat, number) in self.calls.items():
                self.say(f"+CLCC: {i},{way},{stat},0,0,\"{number}\",145")
            self.say("OK")
        elif re.fullmatch(r"D[+0-9]+;", u):
            self.calls[1] = [0, 2, u[1:-1]]
            self.say("OK")
        elif u in ("H", "+CHUP") or u.startswith("+CHLD=1"):
            self.calls.clear()
            self.say("OK")
        elif u == "A":
            for k in self.calls.values():
                k[1] = 0
            self.say("OK")
        elif u == "" or re.match(r"(E[01]|V1|Z|&F|X4|&C1|S0=|\+CMEE=|\+CMGF=|\+CNMI=|\+CREG=|"
                                 r"\+CGREG=|"
                                 r"\+CEREG=|\+CFUN=|\+CSCS=|\+COPS=|\+CLIP=|\+CRC=|\+CSMS=|\+CCWA=|"
                                 r"\+CSSN=|\+CUSD=|\+CTZR=)", u):
            self.say("OK")
        else:
            self.say("ERROR")


def make_sys(root):
    """A /sys with one USB modem, of one port, in it."""
    usb = f"{root}/devices/pci0000:00/0000:00:14.0/usb1/1-1"
    intf = f"{usb}/1-1:1.0"
    tty = f"{intf}/tty/{NAME}"
    os.makedirs(tty)
    def put(d, **files):
        for k, v in files.items():
            with open(f"{d}/{k}", "w") as f:
                f.write(v + "\n")
    def link(path, to):
        os.makedirs(to, exist_ok=True)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        os.symlink(os.path.relpath(to, os.path.dirname(path)), path)
    put(usb, idVendor="1209", idProduct="a411", bcdDevice="0100", manufacturer="a4l",
        product="Pretend", bConfigurationValue="1")
    put(intf, bInterfaceClass="02", bInterfaceSubClass="02", bInterfaceProtocol="01",
        bInterfaceNumber="00")
    put(tty, dev="166:9")
    link(f"{usb}/subsystem", f"{root}/bus/usb")
    link(f"{usb}/driver", f"{root}/bus/usb/drivers/usb")
    link(f"{intf}/subsystem", f"{root}/bus/usb")
    link(f"{intf}/driver", f"{root}/bus/usb/drivers/cdc_acm")
    link(f"{tty}/subsystem", f"{root}/class/tty")
    link(f"{tty}/device", intf)
    link(f"{root}/class/tty/{NAME}", tty)


def sandboxed(work, port, modem_manager):
    """The command that runs ModemManager with the modem at `port` as its only device."""
    make_sys(os.path.join(work, "sys"))
    rules = os.path.join(work, "rules")
    os.makedirs(rules)
    with open(os.path.join(rules, "80-mm-a4l.rules"), "w") as fh:
        fh.write(RULES)
    with open(os.path.join(work, "events"), "w") as fh:
        fh.write(f"action=add,subsystem=tty,name={NAME},uid=a4l\n")
    return ["bwrap", "--unshare-net", "--unshare-pid", "--die-with-parent",
            "--ro-bind", "/usr", "/usr", "--ro-bind", rules, "/usr/lib/udev/rules.d",
            "--symlink", "usr/lib64", "/lib64", "--symlink", "usr/lib", "/lib",
            "--ro-bind", "/etc", "/etc", "--proc", "/proc", "--dev", "/dev",
            "--dev-bind", port, f"/dev/{NAME}", "--ro-bind", os.path.join(work, "sys"), "/sys",
            "--bind", work, work, modem_manager, "--test-session", "--test-no-udev",
            "--no-auto-scan", "--test-no-qrtr", "--test-no-suspend-resume",
            f"--initial-kernel-events={work}/events"]


def semi(digits):
    digits += "F" * (len(digits) % 2)
    return "".join(digits[i + 1] + digits[i] for i in range(0, len(digits), 2))


def deliver(number, text):
    """An SMS from a number, in UCS-2."""
    body = text.encode("utf-16-be")
    return (f"0004{len(number):02X}91{semi(number)}0008{semi('261218093000')}00"
            f"{len(body):02X}{body.hex().upper()}")


def report(reference, number, status):
    """The network's report on an SMS that was sent."""
    return (f"0006{reference:02X}{len(number):02X}91{semi(number)}{semi('261218093000')}00"
            f"{semi('261218093005')}00{status:02X}")
