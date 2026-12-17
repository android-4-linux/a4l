#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l build tooling. No GPL-3.0 sources.
#
# Whether an x86_64 boot image was compiled by an ART without
# tools/aosp/patches/art-x86_64-class-root.patch. Such an image has jumps into its data, at the
# end of the read barrier of VarHandle code (AtomicIntegerArray and the like), and an app crashes
# there when it runs that code during a garbage collection.
#
# A read barrier is called through the thread (call *%gs:offset) and followed by a jump back to
# the method it is in, which is never as far as a megabyte.
#
# Usage:   tools/check-boot-image.py <boot*.oat>...
# Exits 1, with a warning, where there is such a jump.
import re
import struct
import sys

CALL = re.compile(rb"\x65\xff\x14\x25(....)\xe9(....)", re.S)
# Thread's pReadBarrierMarkReg00 to 29, in android-13.0.0_r84.
FIRST, LAST = 0x5E8, 0x6D0
FAR = 1 << 20


def main() -> int:
    if len(sys.argv) < 2:
        sys.stderr.write("usage: check-boot-image.py <boot*.oat>...\n")
        return 2
    bad = 0
    for path in sys.argv[1:]:
        with open(path, "rb") as fh:
            for m in CALL.finditer(fh.read()):
                entry, = struct.unpack("<I", m.group(1))
                jump, = struct.unpack("<i", m.group(2))
                bad += FIRST <= entry <= LAST and abs(jump) > FAR
    if bad:
        sys.stderr.write(f"warning: {bad} jumps in the boot image go astray, and apps can crash: "
                         "apply tools/aosp/patches/art-x86_64-class-root.patch to ART and "
                         "rebuild dex2oat\n")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
