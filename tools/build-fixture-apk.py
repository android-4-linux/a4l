#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tool; AOSP host toolchain (javac/d8/zipalign, Apache-2.0). No
# GPL-3.0 sources.
"""Build one of the test apps under tests/fixtures into an APK.

    tools/build-fixture-apk.py <fixture> <out.apk>

<fixture> is a directory of tests/fixtures, by name or by path, that holds its Java sources and
an app.json: {"package", "launcher", "label", "permissions": [...]}. The apps for checks on a
device (docs/device-checks.md) are built this way, and so can a test build its own.

Needs ACL_AOSP_ROOT, a built AOSP tree, for javac, d8, zipalign and android.jar. The APK is not
signed: run it with --verify=off.
"""
import glob
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FIXTURES = os.path.join(ROOT, "tests", "fixtures")


def first(*patterns):
    for pattern in patterns:
        for p in sorted(glob.glob(pattern)):
            if os.access(p, os.X_OK):
                return p
    return None


def tools(aosp):
    """(javac, d8, zipalign, android.jar), or the name of the first one that is missing."""
    found = {
        "javac": first(os.path.join(aosp, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                       os.path.join(aosp, "prebuilts/jdk/jdk17/linux-x86/bin/javac")),
        "d8": first(os.path.join(aosp, "out/host/linux-x86/bin/d8")),
        "zipalign": first(os.path.join(aosp, "prebuilts/build-tools/linux*-x86/bin/zipalign")),
    }
    jar = os.path.join(aosp, "prebuilts/sdk/33/public/android.jar")
    for name, path in found.items():
        if path is None:
            return name
    if not os.path.isfile(jar):
        return "android.jar"
    return found["javac"], found["d8"], found["zipalign"], jar


def build(fixture, out, aosp):
    """Builds `fixture` into `out`. Raises RuntimeError with what went wrong."""
    src = fixture if os.path.isdir(fixture) else os.path.join(FIXTURES, fixture)
    try:
        with open(os.path.join(src, "app.json"), encoding="utf-8") as fh:
            app = json.load(fh)
    except (OSError, ValueError) as e:
        raise RuntimeError(f"{src}: no usable app.json ({e})") from e
    have = tools(aosp)
    if isinstance(have, str):
        raise RuntimeError(f"{have} not found under {aosp}")
    javac, d8, zipalign, android_jar = have
    sources = sorted(glob.glob(os.path.join(src, "*.java")))
    if not sources:
        raise RuntimeError(f"{src}: no Java sources")
    sys.path.insert(0, FIXTURES)
    from make_axml import build_axml  # noqa: E402

    work = tempfile.mkdtemp(prefix="a4l-fixture-")
    try:
        cls, dexdir, pack = (os.path.join(work, d) for d in ("cls", "dex", "app"))
        for d in (cls, dexdir, pack):
            os.makedirs(d)
        def run(cmd, cwd=None):
            p = subprocess.run(cmd, capture_output=True, text=True, check=False, cwd=cwd)
            if p.returncode != 0:
                raise RuntimeError(f"{os.path.basename(cmd[0])} failed:\n{p.stderr}")

        run([javac, "--release", "8", "-nowarn", "-cp", android_jar, "-d", cls] + sources)
        run([d8, "--min-api", "31", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        shutil.copy(os.path.join(dexdir, "classes.dex"), pack)
        with open(os.path.join(pack, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=app["package"], launcher=app["launcher"],
                                label=app.get("label", "Test"),
                                permissions=app.get("permissions", [])))
        unaligned = os.path.join(work, "u.apk")
        run(["zip", "-X", "-0", "-q", unaligned, "AndroidManifest.xml", "classes.dex"], cwd=pack)
        run([zipalign, "-f", "4", unaligned, os.path.abspath(out)])
    finally:
        shutil.rmtree(work, ignore_errors=True)


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write(__doc__)
        return 2
    aosp = os.environ.get("ACL_AOSP_ROOT", "")
    if not aosp:
        sys.stderr.write("set ACL_AOSP_ROOT to a built AOSP tree\n")
        return 2
    try:
        build(sys.argv[1], sys.argv[2], aosp)
    except RuntimeError as e:
        sys.stderr.write(f"{e}\n")
        return 1
    sys.stdout.write(f"{sys.argv[2]}\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
