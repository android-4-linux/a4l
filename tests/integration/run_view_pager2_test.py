# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/view_pager2/Main.java, built against
# the androidx ViewPager2, RecyclerView, core, customview, collection and annotation
# prebuilts of the AOSP tree (Apache-2.0). No GPL-3.0 sources.
#
# A ViewPager2 page that gets its content when it is selected, as Spotify's video feed does.
# ViewPager2 reports the first page selected from RecyclerView's first layout, so the adapter
# is told the page changed while the RecyclerView is in its own layout, and the layout the
# RecyclerView asks for to bind it again comes during that pass. a4l lost such a request: the
# page was bound once, with no content, and never again. The test asserts the page was bound
# twice and shows its content 3 s in.
#
# The androidx libraries come as AARs without their R classes, which an app's build makes;
# the test makes them from each AAR's R.txt, as such a build does, with ids in the app's range.
#
# Needs: a host ART build (ACL_ART_HOME), the AOSP toolchain and its androidx prebuilts, and a
# render node. Exits 77 (skip) where any is missing.
#
# Usage: run_view_pager2_test.py <a4l> <android.jar>
import collections
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

from run_app_service_test import first, skip, start_weston

SKIP = 77
AARS = ["viewpager2/viewpager2", "recyclerview/recyclerview", "core/core",
        "customview/customview"]
JARS = ["collection/collection", "annotation/annotation"]


def newest(repo, artifact, ext):
    """The newest version's .aar or .jar of an artifact in the m2 repository, or None."""
    base = os.path.join(repo, artifact)
    if not os.path.isdir(base):
        return None
    versions = [v for v in os.listdir(base) if os.path.isdir(os.path.join(base, v))]
    if not versions:
        return None
    v = sorted(versions, key=lambda s: [int(x) if x.isdigit() else x
                                        for x in re.split(r"[.-]", s)])[-1]
    name = os.path.basename(artifact)
    path = os.path.join(base, v, f"{name}-{v}.{ext}")
    return path if os.path.isfile(path) else None


def write_r_classes(packages, r_txts, out):
    """R.java for each package, each with every entry of every R.txt, as an app build makes
    them. Ids are numbered in the app's range by type; a styleable keeps its values."""
    entries = collections.OrderedDict()
    for path in r_txts:
        with open(path) as fh:
            for line in fh:
                m = re.match(r"(int\[\]|int) (\w+) (\w+) (.*)", line.strip())
                if m:
                    entries[(m.group(2), m.group(3))] = (m.group(1), m.group(4))
    types = [t for t in dict.fromkeys(t for t, _ in entries) if t != "styleable"]
    count = collections.Counter()
    ids = {}
    for t, n in entries:
        if t != "styleable":
            ids[(t, n)] = 0x7F000000 | ((types.index(t) + 1) << 16) | count[t]
            count[t] += 1
    by_type = collections.OrderedDict()
    for (t, n), (jt, v) in entries.items():
        by_type.setdefault(t, []).append((n, jt, v))
    for pkg in packages:
        d = os.path.join(out, *pkg.split("."))
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, "R.java"), "w") as fh:
            fh.write(f"package {pkg};\npublic final class R {{\n")
            for t, items in by_type.items():
                fh.write(f"  public static final class {t} {{\n")
                for n, jt, v in items:
                    if jt == "int[]":
                        v = "new int[] " + v
                    elif t != "styleable":
                        v = hex(ids[(t, n)])
                    fh.write(f"    public static {jt} {n} = {v};\n")
                fh.write("  }\n")
            fh.write("}\n")


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_view_pager2_test.py <a4l> <android.jar>\n")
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
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")
    repo = os.path.join(root, "prebuilts/sdk/current/androidx/m2repository/androidx")
    aars = [newest(repo, a, "aar") for a in AARS]
    jars = [newest(repo, a, "jar") for a in JARS]
    if None in aars or None in jars:
        return skip("the androidx prebuilts are not in the AOSP tree")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    sys.path.insert(0, fixtures)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-viewpager2-")
    weston = None
    try:
        # 1. The libraries: each AAR's classes and R.txt, and the R classes an app build makes.
        libs, r_txts, packages = list(jars), [], []
        for aar in aars:
            name = os.path.splitext(os.path.basename(aar))[0]
            with zipfile.ZipFile(aar) as z:
                jar = os.path.join(work, name + ".jar")
                with open(jar, "wb") as fh:
                    fh.write(z.read("classes.jar"))
                libs.append(jar)
                if "R.txt" in z.namelist():
                    r_txt = os.path.join(work, name + ".R.txt")
                    with open(r_txt, "wb") as fh:
                        fh.write(z.read("R.txt"))
                    r_txts.append(r_txt)
                manifest = z.read("AndroidManifest.xml").decode("utf-8", "replace")
                m = re.search(r'package="([^"]+)"', manifest)
                if m:
                    packages.append(m.group(1))
        rsrc = os.path.join(work, "rsrc")
        write_r_classes(packages, r_txts, rsrc)

        # 2. The fixture APK, the libraries dexed in with it.
        cls, dexdir, app = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, app):
            os.makedirs(d)
        sources = [os.path.join(fixtures, "view_pager2/Main.java")] + glob.glob(
            os.path.join(rsrc, "**/*.java"), recursive=True)
        run([javac, "--release", "8", "-nowarn", "-cp", ":".join([android_jar] + libs),
             "-d", cls] + sources)
        run([d8, "--min-api", "24", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True) + libs)
        for dex in glob.glob(os.path.join(dexdir, "classes*.dex")):
            shutil.copy(dex, app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package="com.acl.viewpager2",
                                launcher="com.acl.viewpager2.Main"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "view-pager2.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned, os.path.join(app, "AndroidManifest.xml")]
            + sorted(glob.glob(os.path.join(app, "classes*.dex"))))
        run([zipalign, "-f", "4", unaligned, apk])

        # 3. Run it.
        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=180)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        m = re.search(r"VP2: page 0 binds=(\d+) content=(yes|no)", out)
        if not m:
            sys.stderr.write(f"FAIL: the fixture did not report\n{out[-5000:]}\n")
            return 1
        if "VP2: onPageSelected 0" not in out:
            sys.stderr.write(f"FAIL: the first page was not selected\n{out[-5000:]}\n")
            return 1
        if m.group(2) != "yes":
            sys.stderr.write(f"FAIL: page 0 was bound {m.group(1)} time(s) and shows no "
                             f"content: the layout the RecyclerView asked for was lost\n"
                             f"{out[-3000:]}\n")
            return 1
        sys.stdout.write(f"OK: the first page, given its content when selected, was bound "
                         f"{m.group(1)} times and shows it\n")
        return 0
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None:
            weston.terminate()
            try:
                weston.wait(timeout=5)
            except subprocess.TimeoutExpired:
                weston.kill()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
