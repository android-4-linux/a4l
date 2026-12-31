# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/app_link/Main.java. No GPL-3.0 sources.
#
# A page in a browser tab goes to an https address the app claims as its own (an App Link),
# which is how many sign-ins end. The address goes to the app where the site lists the app and
# its certificate in /.well-known/assetlinks.json, and stays in the tab elsewhere:
#
#   0. a form posted to the site, answered with a redirect to the address ("Sign in with
#      Apple" returns so): to the app
#   1. a redirect straight to it: to the app, and the site is not asked again
#   2. an address the manifest claims without android:autoVerify: stays
#   3. an address on a site whose file lists the package with another certificate: stays
#   4. an address of the first site's that the manifest does not claim: stays
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a WebView APK (ACL_WEBVIEW_APK, or
# the AOSP prebuilt), openssl, a render node and Weston. Exits 77 (skip) where any is missing.
#
# Usage: run_app_link_test.py <a4l> <android.jar>
import glob
import hashlib
import http.server
import json
import os
import shutil
import ssl
import subprocess
import sys
import tempfile
import threading
import zipfile

from run_gl_surfaceview_test import first, start_weston
from run_video_plane_test import skip

SKIP = 77
PACKAGE = "com.acl.applink"


def serve(answer, tls=None):
    """A site on 127.0.0.1. answer(path) gives (status, type or location, body)."""
    asked = []

    class Site(http.server.BaseHTTPRequestHandler):
        def do_GET(self):  # noqa: N802
            asked.append(self.path.split("?")[0])
            status, what, body = answer(self.path)
            self.send_response(status)
            self.send_header("Location" if status == 302 else "Content-Type", what)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):  # noqa: N802
            self.rfile.read(int(self.headers.get("Content-Length", 0)))
            self.do_GET()

        def log_message(self, *args):
            pass

    class Server(http.server.ThreadingHTTPServer):
        daemon_threads = True

        def handle_error(self, request, client_address):
            pass  # the WebView does not trust the test's certificate, and hangs up

    server = Server(("127.0.0.1", 0), Site)
    if tls is not None:
        # The handshake is the connection's own thread's, not the accept loop's.
        server.socket = tls.wrap_socket(server.socket, server_side=True,
                                        do_handshake_on_connect=False)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, server.server_address[1], asked


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_app_link_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    if not glob.glob("/dev/dri/renderD*"):
        return skip("no render node")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    webview = os.environ.get("ACL_WEBVIEW_APK", "") or os.path.join(
        root, "external/chromium-webview/prebuilt/x86_64/webview.apk")
    if not os.path.isfile(webview):
        return skip("no WebView APK")
    d8 = os.path.join(home, "bin", "d8")
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("javac", javac), ("openssl", shutil.which("openssl"))):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd):
        subprocess.run(cmd, check=True, capture_output=True, text=True)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    import make_signed_apks as signer  # noqa: E402
    from make_axml import build_axml  # noqa: E402
    work = tempfile.mkdtemp(prefix="a4l-applink-")
    weston = None
    servers = []
    try:
        cls, dexdir = os.path.join(work, "cls"), os.path.join(work, "dex")
        for d in (cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "app_link/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))

        key = signer.Key(work, "app", ["-algorithm", "EC", "-pkeyopt",
                                       "ec_paramgen_curve:P-256"])
        digest = hashlib.sha256(key.cert).hexdigest().upper()
        fingerprint = ":".join(digest[i:i + 2] for i in range(0, 64, 2))

        # The sites' certificate, for the name both have.
        cert, cert_key = os.path.join(work, "site.pem"), os.path.join(work, "site.key")
        run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", cert_key,
             "-out", cert, "-days", "30", "-subj", "/CN=localhost",
             "-addext", "subjectAltName=DNS:localhost"])
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.minimum_version = ssl.TLSVersion.TLSv1_2
        tls.load_cert_chain(cert, cert_key)

        def statements(print_):
            listed = json.dumps([{
                "relation": ["delegate_permission/common.handle_all_urls"],
                "target": {"namespace": "android_app", "package_name": PACKAGE,
                           "sha256_cert_fingerprints": [print_]}}]).encode()
            return lambda path: (
                (200, "application/json", listed)
                if path == "/.well-known/assetlinks.json" else (404, "text/plain", b"Not Found."))

        ours, port, asked = serve(statements(fingerprint), tls)
        servers.append(ours)
        other, other_port, other_asked = serve(statements("00:" * 31 + "00"), tls)
        servers.append(other)
        back = f"https://localhost:{port}"

        def pages(path):
            path = path.split("?")[0]
            if path == "/start":
                return (200, "text/html", b"<body onload='document.forms[0].submit()'>"
                        b"<form method='post' action='/answer'><input name='a' value='b'></form>")
            to = {"/answer": f"{back}/app/posted?code=one",
                  "/direct": f"{back}/app/direct?code=two",
                  "/unverified": f"{back}/plain/x?code=three",
                  "/other": f"https://localhost:{other_port}/app/x?code=four",
                  "/unclaimed": f"{back}/elsewhere?code=five"}.get(path)
            return (302, to, b"") if to else (404, "text/plain", b"")

        web, web_port, _ = serve(pages)
        servers.append(web)

        apk = os.path.join(work, "app-link.apk")
        with zipfile.ZipFile(apk, "w", zipfile.ZIP_STORED) as z:
            z.writestr("AndroidManifest.xml", build_axml(
                utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                permissions=["android.permission.INTERNET"],
                activities=[(f"{PACKAGE}.Main$Link", None, {"exported": True, "link": [
                    ("localhost", port, "/app/", True),
                    ("localhost", port, "/plain/", False),
                    ("localhost", other_port, "/app/", True)]})]))
            with open(os.path.join(dexdir, "classes.dex"), "rb") as fh:
                z.writestr("classes.dex", fh.read())
        with open(apk, "rb") as fh:
            unsigned = fh.read()
        with open(apk, "wb") as fh:
            fh.write(signer.with_block(unsigned, [
                (signer.V2, signer.block_value(signer.signer(unsigned, key, [0x0201])))]))

        weston, display = start_weston(runtime_dir, work)
        if weston is None:
            return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="100", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_WEBVIEW_APK=webview, A4L_TEST_CERT=cert,
                   A4L_TEST_PAGES=" ".join(
                       f"http://127.0.0.1:{web_port}{p}" for p in (
                           "/start", "/direct", "/unverified", "/other", "/unclaimed")),
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        for name in ("ACL_GL_FORWARD", "ACL_WEBVIEW_VULKAN", "ACL_WEBVIEW_ARGS", "ACL_BROWSER"):
            env.pop(name, None)
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--present"],
                           env=env, capture_output=True, text=True, errors="replace",
                           timeout=300)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        story = "\n".join(ln for ln in out.splitlines()
                          if "APPLINK:" in ln or "browser: " in ln or "app link: " in ln
                          or "FATAL" in ln or "Fatal signal" in ln)

        def fail(why):
            sys.stderr.write(f"FAIL: {why}\n{story}\nthe site was asked for {asked}, the other "
                             f"for {other_asked}\n{out[-3000:]}\n")
            return 1

        for want in ("page 0 came back: path=/app/posted code=one browsable=true",
                     "page 1 came back: path=/app/direct code=two browsable=true",
                     "page 2 stayed in the tab", "page 3 stayed in the tab",
                     "page 4 stayed in the tab", "done"):
            if f"APPLINK: {want}" not in out:
                return fail(f"missing '{want}'")
        file = "/.well-known/assetlinks.json"
        if asked.count(file) != 1 or other_asked.count(file) != 1:
            return fail("each site is to be asked once")
        if "code=" in "\n".join(ln for ln in out.splitlines() if "APPLINK:" not in ln):
            return fail("the answer of a sign-in is in a4l's log")
        sys.stdout.write(f"{story}\nOK\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        for s in servers:
            s.shutdown()
        if weston is not None and weston.poll() is None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
