# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; run_camera_preview_test.py's simulated camera. No GPL-3.0
# sources.
#
# A closed camera whose last picture is still shown. A view keeps the frame it shows for as long
# as it is there, and the frame kept the camera, with it libcamera's manager and every camera
# device open: after a video call a PinePhone Pro's lens motor stayed powered. acl-camera-probe
# --hold shows a preview, closes the camera with a frame held and tells what is left.
#
# Needs: a libcamera with the virtual pipeline and bubblewrap. Exits 77 (skip) without.
#
# Usage: run_camera_hold_test.py <acl-camera-probe>
import os
import shutil
import subprocess
import sys
import tempfile

from run_camera_preview_test import CAMERA, no_module, skip


def main() -> int:
    if len(sys.argv) != 2:
        sys.stderr.write("usage: run_camera_hold_test.py <acl-camera-probe>\n")
        return 2
    bwrap = shutil.which("bwrap")
    if bwrap is None or not os.path.isdir("/usr/share/libcamera"):
        return skip("no bubblewrap, or no libcamera installed in /usr")
    with tempfile.TemporaryDirectory(prefix="a4l-camera-hold-") as work:
        described = os.path.join(work, "virtual.yaml")
        with open(described, "w") as fh:
            fh.write(CAMERA)
        p = subprocess.run([bwrap, "--dev-bind", "/", "/", "--tmpfs", "/usr/share/libcamera",
                            "--ro-bind", described,
                            "/usr/share/libcamera/pipeline/virtual/virtual.yaml",
                            sys.argv[1], "--hold"],
                           env=dict(os.environ, LIBCAMERA_PIPELINES_MATCH_LIST="virtual"),
                           capture_output=True, text=True, timeout=60)
    out = p.stdout + p.stderr
    if no_module(out):
        sys.stderr.write(f"FAIL: the camera module did not load\n{out[-4000:]}\n")
        return 1
    if "hold: no camera" in out:
        return skip("no libcamera with a simulated camera", out[-2000:])
    if "bwrap:" in out and "hold:" not in out:
        return skip("bubblewrap could not start", out[-2000:])
    want = "hold: threads +0 devices +0 frame read\nhold: opens again: yes\n"
    if p.returncode != 0 or want not in p.stdout:
        sys.stderr.write(f"FAIL: rc {p.returncode}, not '{want}'\n{out[-4000:]}\n")
        return 1
    sys.stdout.write("OK: a closed camera is let go while its last picture is held\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
