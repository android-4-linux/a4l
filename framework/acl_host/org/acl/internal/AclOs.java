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
//
// It also answers statvfs("/data") on a machine that has no /data (see statvfs).
package org.acl.internal;

public final class AclOs extends libcore.io.ForwardingOs {
    // Android's first application uid (Process.FIRST_APPLICATION_UID). Any value >= this reads as a
    // normal, non-privileged app to the framework.
    // src/runtime/jvm_vm.cpp's kAclAppUid is this value: Binder.getCallingUid() returns it.
    private static final int ACL_APP_UID = 10000;

    // The host user's real uid: what a file it owns has as its owner.
    private final int mRealUid;
    // Whether that uid is reported as ACL_APP_UID. A host uid that is already an application
    // uid is reported as it is.
    private final boolean mMapUid;

    private AclOs(libcore.io.Os delegate, int realUid) {
        super(delegate);
        mRealUid = realUid;
        mMapUid = realUid < ACL_APP_UID;
    }

    @Override public int getuid() { return mMapUid ? ACL_APP_UID : mRealUid; }
    @Override public int geteuid() { return mMapUid ? ACL_APP_UID : mRealUid; }

    // Code that wants the data partition's block size or free space asks about "/data" by
    // name, not through Environment.getDataDirectory(): android.database.sqlite.SQLiteGlobal
    // does (new StatFs("/data").getBlockSize()), and so does the copy of it in requery's
    // SQLite, which Trailforks opens every database with. A Linux machine has no /data, StatFs
    // threw "Invalid path: /data", and no database opened. Where /data does not exist, the
    // answer is that of the directory a4l keeps app data in (ANDROID_DATA).
    @Override public android.system.StructStatVfs statvfs(String path)
            throws android.system.ErrnoException {
        try {
            return super.statvfs(path);
        } catch (android.system.ErrnoException e) {
            if (e.errno != android.system.OsConstants.ENOENT || !"/data".equals(path)) throw e;
            final String data = System.getenv("ANDROID_DATA");
            if (data == null || data.isEmpty() || "/data".equals(data)) throw e;
            return super.statvfs(data);
        }
    }

    // A file the host user owns is reported as the app uid's, as on Android the app's own files
    // are its uid's. Code that checks a directory is the caller's own compares its owner with
    // getuid(): DexFile refused every directory to optimize into ("not owned by the current
    // user"), the app's own cache directory too, and Netflix's start-up failed on it.
    private android.system.StructStat own(android.system.StructStat st) {
        if (!mMapUid || st == null || st.st_uid != mRealUid) return st;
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

    /** Install the wrapper over the current Libcore.os, once. Idempotent + best-effort. */
    public static void install() {
        try {
            libcore.io.Os cur = libcore.io.Libcore.os;
            if (cur instanceof AclOs) return;                 // already installed
            libcore.io.Libcore.compareAndSetOs(cur, new AclOs(cur, cur.getuid()));
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: Libcore.os wrap skipped: " + t);
        }
    }
}
