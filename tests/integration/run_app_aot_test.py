# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/app_aot/Main.java. The 010 profile
# layout written here is read from androidx profileinstaller (Apache-2.0) as a reference. No
# GPL-3.0 sources.
#
# An app's code compiled ahead of time with the baseline profile its APK carries (`a4l profile`,
# run-apk.sh ACL_AOT). The fixture APK holds a 010 profile, the version APKs ship, listing
# com.acl.aot.Main and its methods. The checks:
#   - `a4l profile` rewrites it as an app profile that ART's profman reads, with Main.fib hot;
#   - it exits 4 for an APK with no profile, and fails for a profile made for other dex files
#     or cut short;
#   - ACL_AOT=1 compiles the app into $ANDROID_DATA/dalvik-cache, and ART runs the app from
#     that code (-verbose:oat: GetBestOatFile ... executable=1);
#   - a second start finds it current and does not compile again;
#   - ACL_AOT=remove deletes it.
#
# Needs a host ART build (ACL_ART_HOME) and the AOSP toolchain. Exits 77 (skip) without them.
#
# Usage: run_app_aot_test.py <a4l> <android.jar>
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

from run_app_service_test import first, skip

SKIP = 77
MAIN = "Lcom/acl/aot/Main;"
BEST = re.compile(r"GetBestOatFile\(\)=(\S*) \(executable=(\d)\)")


def mutf8_at(dex, off):
    """The string data item at `off`: a ULEB128 length, then the bytes up to a NUL."""
    while dex[off] & 0x80:
        off += 1
    off += 1
    return dex[off:dex.index(b"\0", off)].decode("utf-8", "replace")


def profile_010(dex, crc):
    """A 010 baseline profile for classes.dex that lists MAIN, with each of its methods hot
    and startup."""
    u32 = lambda o: struct.unpack_from("<I", dex, o)[0]  # noqa: E731
    string_off, type_n, type_off = u32(0x3C), u32(0x40), u32(0x44)
    method_n, method_off = u32(0x58), u32(0x5C)
    string = lambda i: mutf8_at(dex, u32(string_off + 4 * i))  # noqa: E731
    types = [string(u32(type_off + 4 * i)) for i in range(type_n)]
    main_type = types.index(MAIN)
    methods = [m for m in range(method_n)
               if struct.unpack_from("<H", dex, method_off + 8 * m)[0] == main_type]
    hot, last = b"", 0
    for m in methods:
        hot += struct.pack("<HH", m - last, 0)  # no inline caches
        last = m
    bitmap = bytearray((2 * method_n + 7) // 8)
    for m in methods:  # startup bits; the post-startup half stays clear
        bitmap[m // 8] |= 1 << (m % 8)
    name = b"classes.dex"
    body = (struct.pack("<HHIII", len(name), 1, len(hot), crc, method_n) + name
            + hot + struct.pack("<H", main_type) + bytes(bitmap))
    packed = zlib.compress(body)
    return (b"pro\x00" + b"010\x00" + struct.pack("<BII", 1, len(body), len(packed))
            + packed)


def make_fixture(work, home, root, android_jar, source=None):
    """The fixture app in `work`: its dex file, and make_apk(name, profile) which packs an APK
    of it. `source` takes the place of Main.java. A string instead says what is missing, or
    (with "FAIL") what did not build."""
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return f"{name} not found"
    fixtures = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "fixtures"))
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
    for d in (cls, dexdir, app):
        os.makedirs(d)
    java = os.path.join(fixtures, "app_aot/Main.java")
    if source is not None:
        java = os.path.join(work, "Main.java")
        with open(java, "w") as fh:
            fh.write(source)
    p = subprocess.run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls, java],
                       capture_output=True, text=True)
    if p.returncode == 0:
        p = subprocess.run([d8, "--min-api", "28", "--lib", android_jar, "--output", dexdir]
                           + glob.glob(os.path.join(cls, "**/*.class"), recursive=True),
                           capture_output=True, text=True)
    if p.returncode != 0:
        return f"FAIL: build step: {p.args[0]}\n{p.stderr}"
    shutil.copy(os.path.join(dexdir, "classes.dex"), app)
    with open(os.path.join(app, "classes.dex"), "rb") as fh:
        dex = fh.read()
    with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
        fh.write(build_axml(utf8=True, package="com.acl.aot", launcher="com.acl.aot.Main"))
    os.makedirs(os.path.join(app, "assets/dexopt"))
    prof_path = os.path.join(app, "assets/dexopt/baseline.prof")

    def make_apk(name, prof):
        if os.path.exists(prof_path):
            os.remove(prof_path)
        files = ["AndroidManifest.xml", "classes.dex"]
        if prof is not None:
            with open(prof_path, "wb") as fh:
                fh.write(prof)
            files.append("assets/dexopt/baseline.prof")
        unaligned = os.path.join(work, "u.apk")
        if os.path.exists(unaligned):
            os.remove(unaligned)
        subprocess.run(["zip", "-X", "-0", "-q", unaligned] + files, cwd=app, check=True)
        out = os.path.join(work, name)
        subprocess.run([zipalign, "-f", "4", unaligned, out], check=True)
        return out

    return dex, make_apk


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_app_aot_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    profman = os.path.join(home, "bin", "profman")
    if not os.access(profman, os.X_OK):
        return skip("profman not found")

    def run(cmd, **kw):
        return subprocess.run(cmd, capture_output=True, text=True, **kw)

    work = tempfile.mkdtemp(prefix="a4l-aot-")
    try:
        # 1. The fixture APK, and copies with no profile and with broken ones.
        made = make_fixture(work, home, root, android_jar)
        if isinstance(made, str):
            if made.startswith("FAIL"):
                sys.stderr.write(made + "\n")
                return 1
            return skip(made)
        dex, make_apk = made
        good = profile_010(dex, zlib.crc32(dex))
        apk = make_apk("app-aot.apk", good)
        bare = make_apk("bare.apk", None)
        other = make_apk("other.apk", profile_010(dex, zlib.crc32(dex) ^ 1))
        cut = make_apk("cut.apk", good[:-7])

        # 2. a4l profile, read back by ART's profman.
        out_prof = os.path.join(work, "app.prof")
        p = run([acl, "profile", apk, out_prof])
        if p.returncode != 0:
            sys.stderr.write(f"FAIL: a4l profile exited {p.returncode}\n{p.stderr}\n")
            return 1
        p = run([profman, "--dump-only", f"--profile-file={out_prof}", f"--apk={apk}",
                 f"--dex-location={apk}"])
        dump = p.stdout + p.stderr
        hot = dump.split("hot methods:", 1)[1].split("startup methods:", 1)[0] \
            if "hot methods:" in dump else ""
        if p.returncode != 0 or "com.acl.aot.Main.fib(int)" not in hot:
            sys.stderr.write(f"FAIL: profman does not list Main.fib as hot\n{dump[-3000:]}\n")
            return 1
        for path, want_rc, why in ((bare, 4, "no profile"),
                                   (other, 3, "a profile for other dex files"),
                                   (cut, 3, "a profile cut short")):
            p = run([acl, "profile", path, os.path.join(work, "x.prof")])
            if p.returncode != want_rc:
                sys.stderr.write(f"FAIL: a4l profile exited {p.returncode} for {why}, not "
                                 f"{want_rc}\n{p.stderr}\n")
                return 1

        # 3. Compiled at the first start, beside the APK as its directory is writable; ART
        #    runs that code.
        data = os.path.join(work, "data")
        env = dict(os.environ, ACL_BIN=acl, ACL_RUN_TIMEOUT="60", ACL_AOT="1",
                   ACL_ART_OPTS="-verbose:oat", XDG_DATA_HOME=data,
                   XDG_CACHE_HOME=os.path.join(work, "cache"))
        cache = os.path.join(data, "a4l/android-data/dalvik-cache/x86_64")
        odex = os.path.join(work, "oat/x86_64/app-aot.odex")

        def start(path):
            q = run([os.path.join(src_root, "tools/run-apk.sh"), path, "--verify=off",
                     "--main=com.acl.aot.Main"], env=env, timeout=300)
            return q.returncode, q.stdout + q.stderr

        def ran_from(out, path, compiled):
            best = BEST.findall(out)
            if (("run-apk: compiling the app (speed-profile)" in out) != compiled
                    or "AOT: fib 6765" not in out or (path, "1") not in best):
                state = "compiled" if compiled else "did not compile"
                sys.stderr.write(f"FAIL: expected a start that {state} and ran the app from "
                                 f"{path}\nART chose: {best}\n{out[-4000:]}\n")
                return False
            return True

        rc, out = start(apk)
        if rc == SKIP:
            return skip("run-apk.sh skipped", out[-2000:])
        if not ran_from(out, odex, True):
            return 1

        # 4. A second start finds it current.
        rc, out = start(apk)
        if not ran_from(out, odex, False):
            return 1

        # 5. An APK in a directory it cannot write: compiled into the dalvik-cache.
        ro = os.path.join(work, "ro")
        os.makedirs(ro)
        ro_apk = os.path.join(ro, "app-aot.apk")
        shutil.copy(apk, ro_apk)
        os.chmod(ro, 0o555)
        rc, out = start(ro_apk)
        os.chmod(ro, 0o755)
        cached = os.path.join(cache, ro_apk[1:].replace("/", "@") + "@classes.dex")
        if not ran_from(out, cached, True):
            return 1

        # 6. Removed.
        env["ACL_AOT"] = "remove"
        rc, out = start(apk)
        left = [f for f in os.listdir(cache) if f.startswith(work[1:].replace("/", "@") + "@app")]
        if rc != 0 or os.path.exists(os.path.join(work, "oat")) or left:
            sys.stderr.write(f"FAIL: ACL_AOT=remove exited {rc}, left {left}, or left "
                             f"{os.path.join(work, 'oat')}\n{out[-2000:]}\n")
            return 1

        sys.stdout.write("OK: profman lists Main.fib hot; compiled at the first start, beside "
                         "the APK, and run from there; current at the second; an APK in a "
                         "read-only directory run from the dalvik-cache; removed\n")
        return 0
    finally:
        if os.path.isdir(os.path.join(work, "ro")):
            os.chmod(os.path.join(work, "ro"), 0o755)
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
