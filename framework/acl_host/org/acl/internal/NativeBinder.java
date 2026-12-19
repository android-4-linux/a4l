// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l (#570). The behavior kept is the one the NDK headers document for
// AIBinder (frameworks/native/libs/binder/ndk, AOSP, Apache-2.0). No GPL-3.0 sources.
package org.acl.internal;

import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;

import java.io.FileDescriptor;

/**
 * An object an app's native code made with AIBinder_new, as Java and the other processes see
 * it: an ordinary Binder, whose calls go to the class's onTransact in native code. The rest is
 * what libbinder_ndk.so (src/ndk/bionic/acl_libbinder_ndk.c) asks of Java's Binder and Parcel.
 *
 * <p>This object holds one strong reference on the native one, given back when it is collected:
 * while Java or another process can still call the object, it is there.
 */
public final class NativeBinder extends Binder {
    // binder_status.h.
    private static final int OK = 0;
    private static final int UNKNOWN_ERROR = -2147483647 - 1;
    private static final int BAD_TYPE = UNKNOWN_ERROR + 1;
    private static final int UNKNOWN_TRANSACTION = -74;  // -EBADMSG
    private static final int DEAD_OBJECT = -32;          // -EPIPE
    private static final int FAILED_TRANSACTION = UNKNOWN_ERROR + 2;

    private static final int EXTENSION_TRANSACTION = 0x5f455854;  // '_EXT'

    /** What native onTransact answered, for a caller in this process. */
    private static final class Status extends RemoteException {
        final int status;

        Status(int status) {
            super("native onTransact: status " + status);
            this.status = status;
        }
    }

    /** Tells an AIBinder_DeathRecipient, by the link's number: native code may have ended it. */
    private static final class Death implements IBinder.DeathRecipient {
        private final long id;

        Death(long id) {
            this.id = id;
        }

        @Override
        public void binderDied() {
            nDied(id);
        }
    }

    private final long mPtr;        // the AIBinder
    private final boolean mHeader;  // whether a call starts with the interface's name

    private NativeBinder(long ptr, String descriptor, boolean header) {
        mPtr = ptr;
        mHeader = header;
        attachInterface(null, descriptor);
    }

    @Override
    protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
            throws RemoteException {
        if (code == EXTENSION_TRANSACTION && reply != null) {
            reply.writeStrongBinder(nExtension(mPtr));
            return true;
        }
        if (code < FIRST_CALL_TRANSACTION || code > LAST_CALL_TRANSACTION) {
            return super.onTransact(code, data, reply, flags);
        }
        if (mHeader) data.enforceInterface(getInterfaceDescriptor());
        // A oneway call has no reply to write to, and native code is always given one.
        Parcel out = reply != null ? reply : Parcel.obtain();
        try {
            int status = nTransact(mPtr, code, data, out);
            if (status == UNKNOWN_TRANSACTION) return false;
            if (status != OK) throw new Status(status);
            return true;
        } finally {
            if (reply == null) out.recycle();
        }
    }

    @Override
    protected void dump(FileDescriptor fd, java.io.PrintWriter out, String[] args) {
        out.flush();
        try (ParcelFileDescriptor copy = ParcelFileDescriptor.dup(fd)) {
            nDump(mPtr, copy.getFd(), args != null ? args : new String[0]);
        } catch (java.io.IOException e) {
            android.util.Log.w(BinderLink.TAG, "nothing dumped", e);
        }
    }

    @Override
    protected void finalize() throws Throwable {
        try {
            nRelease(mPtr);
        } finally {
            super.finalize();
        }
    }

    // Called by the library.

    static IBinder make(long ptr, String descriptor, boolean header) {
        return new NativeBinder(ptr, descriptor, header);
    }

    static int hashOf(IBinder b) {
        return System.identityHashCode(b);
    }

    static Object link(IBinder b, long id) throws RemoteException {
        Death d = new Death(id);
        b.linkToDeath(d, 0);
        return d;
    }

    static void unlink(IBinder b, Object death) {
        b.unlinkToDeath((Death) death, 0);
    }

    static void dump(IBinder b, int fd, String[] args) throws Exception {
        try (ParcelFileDescriptor copy = ParcelFileDescriptor.fromFd(fd)) {
            b.dump(copy.getFileDescriptor(), args);
        }
    }

    static long nativeOf(IBinder b) {
        return b instanceof NativeBinder ? ((NativeBinder) b).mPtr : 0;
    }

    static boolean isRemote(IBinder b) {
        return !(b instanceof Binder);
    }

    static int transact(IBinder b, int code, Parcel in, Parcel out, int flags) {
        try {
            return b.transact(code, in, (flags & IBinder.FLAG_ONEWAY) != 0 ? null : out, flags)
                    ? OK : UNKNOWN_TRANSACTION;
        } catch (Status e) {
            return e.status;
        } catch (android.os.DeadObjectException e) {
            return DEAD_OBJECT;
        } catch (RemoteException e) {
            return FAILED_TRANSACTION;
        } catch (SecurityException e) {  // the interface's name was another
            return BAD_TYPE;
        } catch (RuntimeException e) {
            android.util.Log.w(BinderLink.TAG, "a native call's target threw", e);
            return UNKNOWN_ERROR;
        } finally {
            if (out != null) out.setDataPosition(0);
        }
    }

    static int readFd(Parcel p) {
        ParcelFileDescriptor fd = p.readInt() != 0
                ? ParcelFileDescriptor.CREATOR.createFromParcel(p) : null;
        return fd != null ? fd.detachFd() : -1;
    }

    static void writeFd(Parcel p, int fd) throws java.io.IOException {
        try (ParcelFileDescriptor copy = ParcelFileDescriptor.fromFd(fd)) {  // dups
            p.writeInt(1);
            copy.writeToParcel(p, 0);
        }
    }

    // Not static: the call keeps this object, and with it mPtr's reference, until it returns.
    private native int nTransact(long ptr, int code, Parcel data, Parcel reply);
    private native void nDump(long ptr, int fd, String[] args);
    private static native void nRelease(long ptr);
    private static native IBinder nExtension(long ptr);
    private static native void nDied(long link);
}
