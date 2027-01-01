# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/feature_split; the runner of
# run_service_holds_app_test.py. No GPL-3.0 sources.
#
# An app bundle whose base APK has no launcher: its Activities, Service, receiver and provider
# are in a feature split, in code and in manifest. Android takes what a split has as the app's.
# a4l read the base APK's manifest and code only, and Chrome stopped with "no launcher
# activity".
#
# The split's launcher starts, reaches the base's class, its own asset and each component, and
# gets the Context of its split, but not of one that is not installed. The base asks for
# isolated splits: each component's class loader is the split's own, and its context's too.
# Chrome ended where they differed.
#
# Needs: what run_service_holds_app_test.py needs. Exits 77 (skip) where that is missing.
#
# Usage: run_feature_split_test.py <a4l> <android.jar>

import sys

from run_service_holds_app_test import logged, run_fixture

PACKAGE = "com.acl.feature"
WANT = ["launcher onCreate", "asset of the split",
        "loader true over the base's true in the context true", "splits [feature]",
        "context loads Data true",
        "own class loader used", "absent split refused", "provider feature/type true",
        "service started true", "receiver heard true",
        "second onResume"]


def check(lines, rc):
    why = logged(lines, "FEATURE: ", WANT)
    if why:
        return why
    if rc != 0:
        return f"the app did not exit by itself with 0 (rc {rc})"
    sys.stdout.write("OK: a feature split's launcher, components, code and asset were the "
                     "app's\n")
    return None


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_feature_split_test.py <a4l> <android.jar>\n")
        return 2
    name = f"{PACKAGE}.Feature"
    return run_fixture(sys.argv[1], sys.argv[2], "feature_split", PACKAGE, [], [], check, {
        "launcher": name,
        "activities": [(name + "$Second", None)],
        "services": [(name + "$Work", [])],
        "receivers": [(name + "$Heard", [PACKAGE + ".HEARD"])],
        "providers": [(name + "$Data", PACKAGE + ".data")],
    })


if __name__ == "__main__":
    raise SystemExit(main())
