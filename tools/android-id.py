#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling. No GPL-3.0 sources.
#
# Print the Android ID that Google gave this device when Play services checked in, for
# https://www.google.com/android/uncertified. It is tied to the Google account that is
# signed in: do not publish it.
#
# Usage: tools/android-id.py [--check] [FILE]
#   --check  only say whether there is one
#   FILE     default: $XDG_DATA_HOME/a4l/com.google.android.gms/files/a4l-gservices

import os
import struct
import sys

MAGIC = 0x41344753


def read_values(data):
    magic, count = struct.unpack_from(">ii", data, 0)
    if magic != MAGIC:
        raise ValueError("not a values file")
    at = 8
    values = {}
    for _ in range(count):
        pair = []
        for _ in range(2):
            (size,) = struct.unpack_from(">i", data, at)
            at += 4
            if size < 0 or at + size > len(data):
                raise ValueError("the values file is cut short")
            pair.append(data[at:at + size].decode())
            at += size
        values[pair[0]] = pair[1]
    return values


def main():
    args = sys.argv[1:]
    check = "--check" in args
    args = [a for a in args if a != "--check"]
    home = os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share")
    path = args[0] if args else os.path.join(
        home, "a4l", "com.google.android.gms", "files", "a4l-gservices")
    try:
        with open(path, "rb") as f:
            value = read_values(f.read()).get("android_id", "0")
    except (OSError, ValueError, struct.error) as e:
        sys.exit("android-id: %s" % e)
    if not value.isdigit() or value == "0":
        sys.exit("android-id: none yet; Play services has not checked in")
    print("there is one" if check else value)


if __name__ == "__main__":
    main()
