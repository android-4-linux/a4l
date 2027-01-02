# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tools/desktop-entry.sh. No GPL-3.0 sources.
#
# tools/desktop-entry.sh writes and removes an APK's desktop entry. The APK here is a manifest
# alone, with a label that holds a newline and a file name that holds a space, a dollar sign
# and a percent sign. The checks: the entry's keys, with the label on one line and the launch
# command quoted as the Desktop Entry Specification asks; a second install replaces the first;
# remove deletes it, given the APK or the package alone; and a file at the entry's path that
# a4l did not write stops both install and remove and is left as it was.
#
# The icon is not covered: the fixture APK has no resources.
#
# Needs a host ART build (ACL_ART_HOME) and the AOSP toolchain. Exits 77 (skip) without them.
#
# Usage: run_desktop_entry_test.py <a4l>
import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile
import zlib

SKIP = 77
PACKAGE = "com.acl.desktop"
LABEL = "Desk\nExec=/bin/false \\ top"
NAME = "Name=Desk Exec=/bin/false \\\\ top"
APK_NAME = "de mo$1%.apk"


def first(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def first_file(pattern):
    return next(iter(sorted(glob.glob(pattern))), None)


def skip(why, out=""):
    sys.stdout.write(f"SKIP: {why}\n{out}")
    return SKIP


def split_icon(work, aapt2, framework, zipalign):
    """base.apk with an icon that is a resource of split_config.xhdpi.apk beside it alone."""
    src, out = os.path.join(work, "res"), os.path.join(work, "store")
    os.makedirs(os.path.join(src, "mipmap-xhdpi"))
    os.makedirs(out)
    rows = (b"\0" + b"\x20\x80\x40\xff" * 96) * 96

    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", zlib.crc32(kind + body)))

    with open(os.path.join(src, "mipmap-xhdpi/icon.png"), "wb") as fh:
        fh.write(b"\x89PNG\r\n\x1a\n"
                 + chunk(b"IHDR", struct.pack(">IIBBBBB", 96, 96, 8, 6, 0, 0, 0))
                 + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))
    manifest = os.path.join(work, "AndroidManifest.xml")
    with open(manifest, "w", encoding="utf-8") as fh:
        fh.write(f'''<manifest xmlns:android="http://schemas.android.com/apk/res/android"
  package="{PACKAGE}"><application android:label="Split" android:icon="@mipmap/icon"
  android:appCategory="audio">
  <activity android:name=".Main"><intent-filter>
  <action android:name="android.intent.action.MAIN"/>
  <category android:name="android.intent.category.LAUNCHER"/>
  </intent-filter></activity></application></manifest>''')
    flat, whole = os.path.join(work, "flat.zip"), os.path.join(work, "whole.apk")
    subprocess.run([aapt2, "compile", "--dir", src, "-o", flat], check=True)
    subprocess.run([aapt2, "link", "-I", framework, "--manifest", manifest, "-o", whole, flat],
                   check=True)
    for name, keep in (("base.apk", lambda n: n == "AndroidManifest.xml"),
                       ("split_config.xhdpi.apk", lambda n: True)):
        part = os.path.join(work, "part.zip")
        with zipfile.ZipFile(whole) as z, zipfile.ZipFile(part, "w") as to:
            for n in filter(keep, z.namelist()):
                to.writestr(n, z.read(n))
        subprocess.run([zipalign, "-f", "4", part, os.path.join(out, name)], check=True)
    return os.path.join(out, "base.apk")


def split_launcher(work, aapt2, framework, zipalign):
    """base.apk with no Activity a launcher starts; split_feature.apk beside it has the one a launcher starts."""
    out = os.path.join(work, "feature")
    os.makedirs(out)
    alias = """<activity android:name=".Real"/><activity-alias android:name=".Main"
      android:targetActivity=".Real" android:label="Of the split"><intent-filter>
      <action android:name="android.intent.action.MAIN"/>
      <category android:name="android.intent.category.LAUNCHER"/>
      </intent-filter></activity-alias>"""
    mail = """<activity android:name=".Other"><intent-filter>
      <action android:name="android.intent.action.MAIN"/>
      <category android:name="android.intent.category.APP_EMAIL"/>
      </intent-filter></activity>"""
    for name, split, inside in (("base.apk", "", mail),
                                ("split_feature.apk", 'split="feature"', alias)):
        manifest = os.path.join(out, "AndroidManifest.xml")
        with open(manifest, "w", encoding="utf-8") as fh:
            fh.write(f'''<manifest xmlns:android="http://schemas.android.com/apk/res/android"
  package="{PACKAGE}" {split}><application android:label="Base">{inside}</application>
  </manifest>''')
        part = os.path.join(work, "part-u.apk")
        subprocess.run([aapt2, "link", "-I", framework, "--manifest", manifest, "-o", part],
                       check=True)
        subprocess.run([zipalign, "-f", "4", part, os.path.join(out, name)], check=True)
    return os.path.join(out, "base.apk")


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_desktop_entry_test.py <a4l>\n")
        return 2
    acl = sys.argv[1]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    if not zipalign:
        return skip("zipalign not found")

    script = os.path.join(src_root, "tools/desktop-entry.sh")
    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-desktop-")
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        app = os.path.join(work, "app")
        os.makedirs(app)
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                                label=LABEL))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, APK_NAME)
        subprocess.run(["zip", "-X", "-0", "-j", "-q", unaligned,
                        os.path.join(app, "AndroidManifest.xml")], check=True)
        subprocess.run([zipalign, "-f", "4", unaligned, apk], check=True)

        data = os.path.join(work, "data")
        entry = os.path.join(data, "applications", f"{PACKAGE}.desktop")
        env = dict(os.environ, ACL_BIN=acl, XDG_DATA_HOME=data, ACL_RUN_TIMEOUT="120",
                   ACL_PRESENT_GPU="1")
        env.pop("ACL_AUDIO", None)

        def step(action, *args, target=apk):
            p = subprocess.run([script, action, target, *args], env=env, capture_output=True,
                               text=True, timeout=200)
            return p.returncode, p.stdout + p.stderr

        def fail(why, out=""):
            story = "\n".join(ln for ln in out.splitlines() if "DESKTOP: " in ln)
            sys.stderr.write(f"FAIL: {why}\n{story}\n")
            return 1

        rc, out = step("install")
        if rc == SKIP:
            return skip("tools/run-apk.sh skipped", out)
        if rc != 0 or not os.path.isfile(entry):
            sys.stderr.write(out[-4000:])
            return fail(f"install exited {rc}", out)
        with open(entry, encoding="utf-8") as fh:
            lines = fh.read().splitlines()
        quoted_apk = '"' + apk.replace("$", "\\\\$").replace("%", "%%") + '"'
        want = [
            "[Desktop Entry]",
            "Type=Application",
            NAME,
            'Exec="env" "ACL_ART_HOME=' + home + '" "ACL_RUN_TIMEOUT=0" "ACL_AOT=1" '
            + '"ACL_PRESENT_GPU=1" "' + os.path.join(src_root, "tools/run-apk.sh") + '" '
            + quoted_apk + ' "--present"',
            f"StartupWMClass={PACKAGE}",
            "Categories=Utility;",  # the app does not say
            "Terminal=false",
            f"X-A4L-Package={PACKAGE}",
        ]
        if lines != want:
            return fail("the entry is not the one expected:\n  " + "\n  ".join(lines)
                        + "\nexpected\n  " + "\n  ".join(want), out)
        if os.stat(entry).st_mode & 0o777 != 0o644:
            return fail(f"the entry's mode is {oct(os.stat(entry).st_mode & 0o777)}, not 0644")
        validate = shutil.which("desktop-file-validate")
        if validate:
            p = subprocess.run([validate, entry], capture_output=True, text=True)
            if p.returncode != 0:
                return fail("desktop-file-validate: " + p.stdout + p.stderr)

        # A second install, with other launch arguments, replaces the first.
        rc, out = step("install", "--present", "--verify=require")
        with open(entry, encoding="utf-8") as fh:
            again = fh.read()
        if rc != 0 or '"--present" "--verify=require"\n' not in again:
            return fail(f"the second install (exit {rc}) did not replace the entry", out)
        if os.listdir(os.path.dirname(entry)) != [f"{PACKAGE}.desktop"]:
            return fail("a temporary file was left beside the entry")

        rc, out = step("remove")
        if rc != 0 or os.path.exists(entry):
            return fail(f"remove exited {rc} and the entry "
                        + ("is still there" if os.path.exists(entry) else "is gone"), out)
        rc, out = step("remove")
        if rc != 0:
            return fail(f"remove with nothing installed exited {rc}", out)

        # By package, under the other name, with no APK: what is left once the APK is gone.
        rc, out = step("install")
        if rc != 0 or not os.path.isfile(entry):
            return fail(f"the third install exited {rc}", out)
        rc, out = step("uninstall", target=PACKAGE)
        if rc != 0 or os.path.exists(entry):
            return fail(f"uninstall by package exited {rc} and the entry "
                        + ("is still there" if os.path.exists(entry) else "is gone"), out)

        # Somebody else's file at the entry's path.
        theirs = "[Desktop Entry]\nType=Application\nName=Mine\nExec=true\n"
        with open(entry, "w") as fh:
            fh.write(theirs)
        for action, target in (("install", apk), ("remove", apk), ("remove", PACKAGE)):
            rc, out = step(action, target=target)
            with open(entry) as fh:
                now = fh.read()
            if rc == 0 or now != theirs:
                return fail(f"{action} over a file a4l did not write exited {rc}"
                            + ("" if now == theirs else " and changed it"), out)
        os.unlink(entry)

        # An app as a store delivers it: its icon is a picture only the split of the device's
        # density has. The base alone gives an entry with no icon.
        split = "no aapt2: an icon in a split is not checked"
        aapt2 = first(os.path.join(home, "bin", "aapt2"))
        framework = first_file(os.path.join(
            root, "out/soong/.intermediates/frameworks/base/core/res/framework-res",
            "android_common*", "framework-res.apk"))
        if aapt2 and framework:
            base = split_icon(work, aapt2, framework, zipalign)
            icon = os.path.join(data, "icons/hicolor/256x256/apps", f"{PACKAGE}.png")
            # A desktop looks again for an icon it did not find once the theme has changed.
            theme = os.path.join(data, "icons/hicolor")
            os.makedirs(os.path.dirname(icon), exist_ok=True)
            os.utime(theme, (1, 1))
            rc, out = step("install", target=base)
            with open(entry, encoding="utf-8") as fh:
                lines = fh.read().splitlines()
            if "Categories=AudioVideo;Audio;" not in lines:
                return fail("an app that says it is for audio is not under it", out)
            if rc != 0 or f"Icon={PACKAGE}" not in lines or not os.path.isfile(icon):
                return fail(f"install with the icon in a split exited {rc} and made no icon", out)
            if os.stat(theme).st_mtime < 2:
                return fail("the icon theme's directory does not say that it changed", out)
            os.unlink(os.path.join(os.path.dirname(base), "split_config.xhdpi.apk"))
            rc, out = step("install", target=base)
            with open(entry, encoding="utf-8") as fh:
                if rc != 0 or "Icon=" in fh.read():
                    return fail("the base alone has an icon: the split was not what gave it", out)
            # And as Chrome is delivered: its Activities are in a feature's split.
            rc, out = step("install", target=split_launcher(work, aapt2, framework, zipalign))
            with open(entry, encoding="utf-8") as fh:
                text = fh.read()
            if rc != 0 or "\nName=Of the split\n" not in text:
                return fail("the launcher's Activity in a feature split was not found", out)
            if "\nCategories=Network;Email;\n" not in text:
                return fail("an app that can be started as the mail app is not one", out)
            split = "an icon and a launcher's Activity in a split found"
        print("PASS: desktop entry installed, replaced, removed; another's file left alone; "
              + split)
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
