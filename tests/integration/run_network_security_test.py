# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/network_security.
# No GPL-3.0 sources.
#
# An app's networkSecurityConfig. The app trusts a CA of its own for one host, where the test's
# server is, and allows plain HTTP there alone. a4l read none of it: Apple Music, which brings
# Apple's CA for the server it signs in with, could not sign in.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain with aapt2 and framework-res.apk,
# openssl, a render node and Weston. Exits 77 (skip) where any is missing.
#
# Usage: run_network_security_test.py <a4l> <android.jar>
import glob
import http.server
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading

from run_app_service_test import first, skip, start_weston

SKIP = 77
WANT = ["declared 200", "other not trusted", "cleartext true false"]


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def log_message(self, *args):
        pass


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        pass  # the connection the app refuses


def serve(work, run):
    """An HTTPS server with a certificate that a new CA signed; (server, the CA's file)."""
    ca, key, csr, crt, ext = (os.path.join(work, n) for n in
                              ("ca.pem", "k.pem", "s.csr", "s.pem", "ext"))
    cakey = os.path.join(work, "cak.pem")
    new = ["openssl", "req", "-newkey", "rsa:2048", "-nodes"]
    run(new + ["-x509", "-days", "2", "-subj", "/CN=a4l test CA", "-keyout", cakey, "-out", ca])
    run(new + ["-subj", "/CN=localhost", "-keyout", key, "-out", csr])
    with open(ext, "w") as fh:
        fh.write("subjectAltName=DNS:localhost,IP:127.0.0.1\n")
    run(["openssl", "x509", "-req", "-days", "2", "-in", csr, "-CA", ca, "-CAkey", cakey,
         "-set_serial", "1", "-extfile", ext, "-out", crt])
    server = Server(("127.0.0.1", 0), Handler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(crt, key)
    server.socket = context.wrap_socket(server.socket, server_side=True,
                                        do_handshake_on_connect=False)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, ca


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_network_security_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = os.path.abspath(sys.argv[1]), sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    aapt2 = os.path.join(home, "bin", "aapt2")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("aapt2", aapt2), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    if not shutil.which("openssl"):
        return skip("openssl not found")
    fres = sorted(glob.glob(os.path.join(
        root, "out/target/product/*/system/framework/framework-res.apk")))
    if not fres:
        return skip("framework-res.apk not built")

    def run(cmd):
        subprocess.run(cmd, check=True, capture_output=True, text=True)

    fixture = os.path.join(src_root, "tests/fixtures/network_security")
    work = tempfile.mkdtemp(prefix="a4l-netsec-")
    weston = server = None
    try:
        server, ca = serve(work, run)
        resdir = os.path.join(work, "res")
        shutil.copytree(os.path.join(fixture, "res"), resdir)
        os.makedirs(os.path.join(resdir, "raw"))
        shutil.copy(ca, os.path.join(resdir, "raw/test_ca.pem"))
        cls, dexdir = (os.path.join(work, d) for d in ("cls", "dex"))
        for d in (cls, dexdir):
            os.makedirs(d)
        res, linked, apk = (os.path.join(work, n) for n in ("res.zip", "u.apk", "netsec.apk"))
        run([aapt2, "compile", "--dir", resdir, "-o", res])
        run([aapt2, "link", "-o", linked, "--manifest",
             os.path.join(fixture, "AndroidManifest.xml"), "-I", fres[0], res])
        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls,
             os.path.join(fixture, "Main.java")])
        run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["zip", "-X", "-0", "-j", "-q", linked, os.path.join(dexdir, "classes.dex")])
        run([zipalign, "-f", "4", linked, apk])

        weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
        if weston is None:
            return skip(display)
        env = {k: v for k, v in os.environ.items() if k != "ACL_APP_UID"}
        env.update(DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent", WAYLAND_DISPLAY=display,
                   ACL_RUN_TIMEOUT="60", ACL_BIN=acl, ACL_PRESENT_GPU="1", ACL_AUDIO="null",
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"),
                   NETSEC_PORT=str(server.server_port))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True,
                           errors="replace", timeout=120)
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)")
        out = "\n".join(ln for ln in (p.stdout + p.stderr).splitlines()
                        if "nTraverse" not in ln and "svc.net" not in ln)
        said = [ln.split("NETSEC: ", 1)[1].strip() for ln in out.splitlines()
                if "NETSEC: " in ln]
        if said != WANT:
            sys.stderr.write(f"FAIL: {said}, not {WANT}\n{out[-6000:]}\n")
            return 1
        sys.stdout.write("OK: an app's own CA is trusted for the host it names, and there "
                         "alone\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if server is not None:
            server.shutdown()
            server.server_close()
        if weston is not None and weston.poll() is None:
            weston.terminate()
            try:
                weston.wait(timeout=10)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
