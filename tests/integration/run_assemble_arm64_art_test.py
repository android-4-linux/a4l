# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; the ICU and tzdata module layouts of an AOSP host
# build (out/host/linux-x86/com.android.{i18n,tzdata}/etc). No GPL-3.0 sources.
#
# tools/assemble-arm64-art.sh copies the data ART reads at run time into the arm64 tree: ICU's
# data, the tzdata module's zone file, and the tzdata module's ICU zone rules. Without the last,
# ICU lists no zones, and java.time has none: ZoneId.systemDefault() throws "No time-zone data
# files registered" once the app's zone is a real one, not GMT (Waze's inbox, on a Pi).
#
# The test gives the script a stand-in AOSP tree that holds only those data files, and checks
# each arrives in the tree it makes, as it was. No AOSP build is needed.
#
# Usage: run_assemble_arm64_art_test.py <source root>
import os
import shutil
import subprocess
import sys
import tempfile

# What the script copies, as it lies in out/host/linux-x86 and in the tree it makes.
DATA = [
    "com.android.i18n/etc/icu/icudt70l.dat",
    "com.android.tzdata/etc/tz/tzdata",
    "com.android.tzdata/etc/tz/tzlookup.xml",
    "com.android.tzdata/etc/icu/icu_tzdata.dat",
]


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_assemble_arm64_art_test.py <source root>\n")
        return 2
    script = os.path.join(sys.argv[1], "tools", "assemble-arm64-art.sh")
    if not shutil.which("bash"):
        sys.stdout.write("SKIP: no bash\n")
        return 77
    work = tempfile.mkdtemp(prefix="a4l-assemble-")
    try:
        aosp = os.path.join(work, "aosp")
        host = os.path.join(aosp, "out", "host", "linux-x86")
        os.makedirs(os.path.join(aosp, "out", "soong", ".intermediates"))
        for rel in DATA:
            path = os.path.join(host, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="ascii") as fh:
                fh.write(f"stand-in for {rel}\n")
        dest = os.path.join(work, "art")
        run = subprocess.run(["bash", script, dest, aosp], capture_output=True, text=True,
                             env=dict(os.environ, ACL_ART_LIBC="glibc"), timeout=120)
        if run.returncode != 0:
            sys.stderr.write(f"FAIL: the script exited {run.returncode}\n{run.stdout}{run.stderr}")
            return 1
        missing = []
        for rel in DATA:
            got = os.path.join(dest, rel)
            if not os.path.isfile(got):
                missing.append(f"{rel} is not in the tree")
                continue
            with open(got, encoding="ascii") as fh:
                if fh.read() != f"stand-in for {rel}\n":
                    missing.append(f"{rel} is not the file it was copied from")
        if missing:
            sys.stderr.write("FAIL: " + "; ".join(missing) + "\n" + run.stdout)
            return 1
        sys.stdout.write(f"OK: the {len(DATA)} ICU and tzdata files are in the arm64 tree\n")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
