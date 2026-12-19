// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l (#155); the methods are android.os.IBinder's (AOSP, Apache-2.0).
// No GPL-3.0 sources.
package org.acl.internal;

import android.os.IBinder;
import android.os.IInterface;
import android.os.Parcel;
import android.os.RemoteException;

import java.io.FileDescriptor;
import java.util.ArrayList;
import java.util.List;

/**
 * An object in the other a4l process, as an app holds it: what readStrongBinder gives for a
 * binder that came over a {@link BinderLink}. An AIDL proxy wraps it and calls
 * {@link #transact}; queryLocalInterface is null, as for any remote binder.
 */
final class RemoteBinder implements IBinder {
    final BinderLink link;
    final long id;
    private final List<DeathRecipient> mRecipients = new ArrayList<>();
    // The object's process is gone, while the link it came over is not: that of a process
    // that passed it on.
    private volatile boolean mGone;

    RemoteBinder(BinderLink link, long id) {
        this.link = link;
        this.id = id;
    }

    @Override
    public boolean transact(int code, Parcel data, Parcel reply, int flags)
            throws RemoteException {
        if (mGone) throw new android.os.DeadObjectException();
        return link.call(id, code, data, reply, flags);
    }

    @Override
    public String getInterfaceDescriptor() throws RemoteException {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            return transact(INTERFACE_TRANSACTION, data, reply, 0) ? reply.readString() : null;
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    @Override
    public boolean pingBinder() {
        Parcel data = Parcel.obtain();
        try {
            return transact(PING_TRANSACTION, data, null, 0);
        } catch (RemoteException e) {
            return false;
        } finally {
            data.recycle();
        }
    }

    @Override
    public boolean isBinderAlive() {
        return !dead();
    }

    private boolean dead() {
        return mGone || link.dead();
    }

    @Override
    public IInterface queryLocalInterface(String descriptor) {
        return null;
    }

    @Override
    public void dump(FileDescriptor fd, String[] args) {}

    @Override
    public void dumpAsync(FileDescriptor fd, String[] args) {}

    @Override
    public void shellCommand(FileDescriptor in, FileDescriptor out, FileDescriptor err,
            String[] args, android.os.ShellCallback shellCallback,
            android.os.ResultReceiver resultReceiver) {}

    @Override
    public void linkToDeath(DeathRecipient recipient, int flags) throws RemoteException {
        synchronized (mRecipients) {
            // As Binder: linking to an object already gone fails.
            if (dead()) throw new android.os.DeadObjectException();
            mRecipients.add(recipient);
        }
    }

    @Override
    public boolean unlinkToDeath(DeathRecipient recipient, int flags) {
        synchronized (mRecipients) {
            return mRecipients.remove(recipient) && !dead();
        }
    }

    /** The object is gone, or its link closed: each recipient once, then none. */
    void died() {
        List<DeathRecipient> run;
        synchronized (mRecipients) {
            mGone = true;
            run = new ArrayList<>(mRecipients);
            mRecipients.clear();
        }
        for (DeathRecipient r : run) {
            try {
                r.binderDied(this);
            } catch (RuntimeException e) {
                android.util.Log.w(BinderLink.TAG, "a death recipient threw", e);
            }
        }
    }
}
