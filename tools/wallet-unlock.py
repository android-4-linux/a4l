#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l tooling; libsecret's public API. No GPL-3.0 sources.
#
# wallet-unlock.py: unlocks the desktop's default wallet (Secret Service) once, before a4l's
# broker starts, so that no Android app has to ask for it. It never reads what is in it.
# Run before the broker (docs/danctnix.md); whatever happens here, a4l can start after it.
import ctypes as C, subprocess, sys, time
P = C.c_void_p
def bus(*a):
    r = subprocess.run(["busctl", "--user", "--timeout=5", *a], capture_output=True, text=True)
    return r.returncode == 0 and r.stdout
def owned():
    return "true" in (bus("call", "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                          "NameHasOwner", "s", "org.freedesktop.secrets") or "")
for n in range(45):                     # the desktop starts it a while after login
    if owned(): break
    time.sleep(1)
else:
    sys.exit("no wallet service after 45 s; a4l keeps keys in memory")
class E(C.Structure): _fields_ = [("d", C.c_uint32), ("c", C.c_int), ("m", C.c_char_p)]
s, g = C.CDLL("libsecret-1.so.0"), C.CDLL("libglib-2.0.so.0")
s.secret_service_get_sync.restype = P; s.secret_service_get_sync.argtypes = [C.c_int, P, P]
s.secret_collection_for_alias_sync.restype = P
s.secret_collection_for_alias_sync.argtypes = [P, C.c_char_p, C.c_int, P, P]
s.secret_collection_get_locked.argtypes = [P]
g.g_list_append.restype = P; g.g_list_append.argtypes = [P, P]
s.secret_service_unlock_sync.argtypes = [P, P, P, P, P]
e = C.POINTER(E)()
sv = s.secret_service_get_sync(0, None, C.byref(e))
c = sv and s.secret_collection_for_alias_sync(sv, b"default", 0, None, C.byref(e))
if not c: sys.exit("no default wallet")
if not s.secret_collection_get_locked(c):
    print("the wallet is unlocked already"); sys.exit(0)
o = P(); n = s.secret_service_unlock_sync(sv, g.g_list_append(None, c), None, C.byref(o), C.byref(e))
print("the wallet was unlocked" if n > 0 else "the wallet stays locked")
