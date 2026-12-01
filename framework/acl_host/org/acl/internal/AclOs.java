// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l host-ART runtime bootstrap; libcore.io.Os/ForwardingOs is the Java syscall seam
// (AOSP core-libart, Apache-2.0). Behavioral: Android app-uid model (apps run as 10000+, never a
// privileged uid). No GPL-3.0 sources.
//
// A libcore.io.Os wrapper that reports a normal Android APP uid from getuid()/geteuid() instead of
// the host user's real uid. On a4l the app runs as the invoking host user; when that user's uid is
// a privileged Android uid — 0 (root), 1000 (SYSTEM), 1001 (PHONE), ... — framework code that gates
// on Process.myUid() (which is Os.getuid()) misbehaves. The most visible case: WebViewFactory throws
// "For security reasons, WebView is not allowed in privileged processes" when myUid()==SYSTEM_UID
// (1000), which is exactly a uid-1000 desktop user. Other framework paths compare myUid() to
// SYSTEM_UID / <FIRST_APPLICATION_UID too. Reporting a fixed application uid fixes them all.
//
// Only the Java identity is remapped: Process.myUid, getuid/geteuid, and the owner stat/lstat/fstat
// report for a file the host user owns. The REAL syscall uid used for actual file I/O (open/chown
// via bionic/glibc) is untouched, so on-disk ownership is unchanged. Everything else forwards to
// the real Os (ForwardingOs).
package org.acl.internal;

public final class AclOs extends libcore.io.ForwardingOs {
    // Android's first application uid (Process.FIRST_APPLICATION_UID). Any value >= this reads as a
    // normal, non-privileged app to the framework.
    // src/runtime/jvm_vm.cpp's kAclAppUid is this value: Binder.getCallingUid() returns it.
    private static final int ACL_APP_UID = 10000;

    // The host user's real uid: what a file it owns has as its owner.
    private final int mRealUid;

    private AclOs(libcore.io.Os delegate, int realUid) {
        super(delegate);
        mRealUid = realUid;
    }

    @Override public int getuid() { return ACL_APP_UID; }
    @Override public int geteuid() { return ACL_APP_UID; }

    // A file the host user owns is reported as the app uid's, as on Android the app's own files
    // are its uid's. Code that checks a directory is the caller's own compares its owner with
    // getuid(): DexFile refused every directory to optimize into ("not owned by the current
    // user"), the app's own cache directory too, and Netflix's start-up failed on it.
    private android.system.StructStat own(android.system.StructStat st) {
        if (st == null || st.st_uid != mRealUid) return st;
        return new android.system.StructStat(st.st_dev, st.st_ino, st.st_mode, st.st_nlink,
                ACL_APP_UID, st.st_gid, st.st_rdev, st.st_size, st.st_atim, st.st_mtim,
                st.st_ctim, st.st_blksize, st.st_blocks);
    }
    @Override public android.system.StructStat stat(String path)
            throws android.system.ErrnoException {
        return own(super.stat(path));
    }
    @Override public android.system.StructStat lstat(String path)
            throws android.system.ErrnoException {
        return own(super.lstat(path));
    }
    @Override public android.system.StructStat fstat(java.io.FileDescriptor fd)
            throws android.system.ErrnoException {
        return own(super.fstat(fd));
    }

    /** Install the app-uid wrapper over the current Libcore.os, once. Idempotent + best-effort. */
    public static void install() {
        try {
            libcore.io.Os cur = libcore.io.Libcore.os;
            if (cur instanceof AclOs) return;                 // already installed
            if (cur.getuid() >= ACL_APP_UID) return;          // host uid already a normal app uid
            libcore.io.Libcore.compareAndSetOs(cur, new AclOs(cur, cur.getuid()));
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: app-uid (Libcore.os) wrap skipped: " + t);
        }
    }
}
