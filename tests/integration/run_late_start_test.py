# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/late_start/Main.java; the runner of
# run_service_holds_app_test.py. No GPL-3.0 sources.
#
# An app whose last Activity finishes a moment before it starts the next one, twice over.
# Android keeps the process meanwhile. a4l ended the app when the last Activity finished:
# Microsoft Teams closed on its welcome screen, depending on which came first.
#
# Both late Activities must be shown, the second after a wait of its own, and the app must
# still end by itself once no more come.
#
# Needs: what run_service_holds_app_test.py needs. Exits 77 (skip) where that is missing.
#
# Usage: run_late_start_test.py <a4l> <android.jar>

import sys

from run_service_holds_app_test import logged, run_fixture


def check(lines, rc):
    why = logged(lines, "LATE: ", ["main onDestroy", "next onResume", "next onDestroy",
                                   "last onResume", "last onDestroy"])
    if why:
        return why
    ends = [line for line in lines if "task empty (root finished) -> exit" in line]
    if len(ends) != 1 or rc != 0:
        return f"the app did not end by itself with 0 (rc {rc}, {len(ends)} exit lines)"
    sys.stdout.write("OK: two Activities started after the last one had finished were shown, "
                     "and the app ended once no more came\n")
    return None


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_late_start_test.py <a4l> <android.jar>\n")
        return 2
    return run_fixture(sys.argv[1], sys.argv[2], "late_start", "com.acl.late",
                       ["Next", "Last"], [], check)


if __name__ == "__main__":
    raise SystemExit(main())
