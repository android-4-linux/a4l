# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness. No GPL-3.0 sources.
#
# tools/run-apk.sh builds the host jars (aclshims.jar, hostboot.jar) from framework/acl_host
# when a source is newer than them. When that build failed, the script deleted the old jars,
# went on, and started the app with none: the app then died in its first call into them
# (a NullPointerException in ContextWrapper.getPackageName), far from the compiler error.
#
# A copy of the script runs against a copy of framework/acl_host with a source that does not
# compile, and with stale jars in place. It must stop with exit 1 and the compiler's error,
# leave the old jars as they were and no half-made ones, and not start the app.
#
# Needs a host ART build (ACL_ART_HOME) and the AOSP javac and framework classes run-apk.sh
# builds against; exits 77 (skip) where run-apk.sh does.
#
# Usage: run_host_jars_test.py <a4l> <source_root>
import os
import shutil
import subprocess
import sys
import tempfile

SKIP = 77
OLD = b"jar from before the change\n"


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_host_jars_test.py <a4l> <src_root>\n")
        return 2
    acl, src_root = sys.argv[1:]
    if not os.environ.get("ACL_ART_HOME"):
        sys.stdout.write("SKIP: ACL_ART_HOME not set\n")
        return SKIP
    work = tempfile.mkdtemp(prefix="a4l-hostjars-")
    try:
        root = os.path.join(work, "root")
        os.makedirs(os.path.join(root, "tools"))
        # run-apk.sh and the script it builds the jars with.
        for tool in ("run-apk.sh", "build-host-jars.sh"):
            shutil.copy2(os.path.join(src_root, "tools", tool), os.path.join(root, "tools"))
        host = os.path.join(root, "framework", "acl_host")
        shutil.copytree(os.path.join(src_root, "framework", "acl_host"), host)
        with open(os.path.join(host, "org", "acl", "internal", "Broken.java"), "w") as fh:
            fh.write("package org.acl.internal;\nclass Broken { int x = ; }\n")
        jardir = os.path.join(root, "build", "framework", "artjars")
        os.makedirs(jardir)
        jars = [os.path.join(jardir, n) for n in ("aclshims.jar", "hostboot.jar")]
        for j in jars:
            with open(j, "wb") as fh:
                fh.write(OLD)
            os.utime(j, (946684800, 946684800))  # 2000-01-01: older than every source
        apk = os.path.join(work, "app.apk")
        with open(apk, "wb") as fh:
            fh.write(b"not reached\n")

        p = subprocess.run(["bash", os.path.join(root, "tools", "run-apk.sh"), apk],
                           env=dict(os.environ, ACL_BIN=os.path.abspath(acl)),
                           capture_output=True, text=True, errors="replace", timeout=300)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            sys.stdout.write(f"SKIP: run-apk.sh skipped\n{out[-1000:]}")
            return SKIP
        wrong = []
        if p.returncode != 1:
            wrong.append(f"exit {p.returncode}, not 1")
        if "run-apk: the host jars (framework/acl_host) did not build" not in out:
            wrong.append("no message that the jars did not build")
        if "Broken.java" not in out:
            wrong.append("the compiler's error is not shown")
        for j in jars:
            if not os.path.exists(j):
                wrong.append(f"{os.path.basename(j)} was deleted")
                continue
            with open(j, "rb") as fh:
                if fh.read() != OLD:
                    wrong.append(f"{os.path.basename(j)} was changed")
            if os.path.exists(j + ".new"):
                wrong.append(f"{os.path.basename(j)}.new left behind")
        if "I/acl" in out or "launch activity" in out:
            wrong.append("the app was started")
        if wrong:
            sys.stderr.write("FAIL: " + "; ".join(wrong) + f"\n{out[-4000:]}\n")
            return 1
        sys.stdout.write("OK: a host jar build that fails stops the run with the compiler's "
                         "error and leaves the jars as they were\n")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
