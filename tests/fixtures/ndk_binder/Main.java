// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture (#570); Android SDK docs (android.os.Binder,
// android.os.Parcel). No GPL-3.0 sources.
//
// Passes a native object to Java and a Java one to native code in one process, and calls
// each. Logs `NB: ok <part>` or what was wrong, then `NB: done`.
package com.acl.ndkbinder;

import android.app.Activity;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import android.util.Log;

public class Main extends Activity {
    static native IBinder make(int uid);
    static native int call(IBinder b);
    static native IBinder gift();
    static native int destroyed();
    static native int remote(IBinder b);

    // With A4L_BINDER_ROLE: the server publishes a native object and waits to be told to end;
    // the client's native code calls it.
    private static void twoProcesses(String role) throws Exception {
        Class<?> sm = Class.forName("android.os.ServiceManager");
        boolean server = "server".equals(role);
        IBinder mine = make(server ? 10002 : 10001);  // the uid of the other side
        if (server) {
            sm.getMethod("addService", String.class, IBinder.class).invoke(null, "nb", mine);
            Thread.sleep(60000);
            return;
        }
        IBinder b = null;
        for (int i = 0; i < 300 && b == null; i++) {
            b = (IBinder) sm.getMethod("getService", String.class).invoke(null, "nb");
            if (b == null) Thread.sleep(100);
        }
        check(b != null, "found");
        check(remote(b) == 0, "native calls to another process");
    }

    static final class JavaOne extends Binder {
        JavaOne() {
            attachInterface(null, "com.acl.IJava");
        }

        @Override
        protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                throws RemoteException {
            if (code < FIRST_CALL_TRANSACTION || code > LAST_CALL_TRANSACTION) {
                return super.onTransact(code, data, reply, flags);
            }
            data.enforceInterface("com.acl.IJava");
            if (code == 7) {
                int n = data.readInt();
                String s = data.readString();
                reply.writeNoException();
                reply.writeString(n + ":" + s + ":" + s.length());
                reply.writeString(null);
                return true;
            }
            if (code == 8) {
                reply.writeException(new IllegalStateException("not now"));
                reply.writeInt(77);
                return true;
            }
            return false;
        }
    }

    private static void check(boolean ok, String what) {
        Log.i("acl", "NB: " + (ok ? "ok " : "BAD ") + what);
    }

    private static void callNative(IBinder b) throws Exception {
        check("com.acl.INative".equals(b.getInterfaceDescriptor()), "descriptor");
        Parcel in = Parcel.obtain(), out = Parcel.obtain();
        ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1]).write(99);
        IBinder mine = new Binder();
        in.writeInterfaceToken("com.acl.INative");
        in.writeInt(1);
        in.writeString("\u00e5\ud83d\ude00");
        in.writeStrongBinder(mine);
        in.writeInt(1);
        pipe[0].writeToParcel(in, 0);
        in.writeLongArray(new long[] {1L << 40, 2});
        check(b.transact(1, in, out, 0), "transact");
        out.readException();
        check(out.readLong() == (1L << 40) + 3, "numbers");
        check("\u00e5\ud83d\ude00".equals(out.readString()), "text");
        check(out.readStrongBinder() == mine, "Java's object");
        check(out.readInt() == 99, "descriptor of a file");
        in.recycle();
        out.recycle();

        in = Parcel.obtain();
        out = Parcel.obtain();
        in.writeInterfaceToken("com.acl.INative");
        b.transact(3, in, out, 0);
        try {
            out.readException();
            check(false, "service specific error");
        } catch (RuntimeException e) {  // ServiceSpecificException is hidden
            check(e.toString().contains("42") && e.getMessage().startsWith("no gr\u00fc\u00df"),
                    "service specific error");
        }
        in.recycle();
        out.recycle();

        in = Parcel.obtain();
        out = Parcel.obtain();
        in.writeInterfaceToken("com.acl.INative");
        in.writeStrongBinder(b);
        b.transact(4, in, out, 0);
        check(out.readStrongBinder() == b, "the same object back");
        in.recycle();
        in = Parcel.obtain();
        in.writeInterfaceToken("com.acl.Wrong");
        try {
            b.transact(4, in, out, 0);
            check(false, "another interface refused");
        } catch (SecurityException e) {
            check(true, "another interface refused");
        }
        in.recycle();
        out.recycle();
    }

    // A method of its own, so no register of onCreate's still holds the object.
    private static void callBoth() throws Exception {
        callNative(make(android.os.Process.myUid()));
        check("com.acl.INative".equals(gift().getInterfaceDescriptor()), "an object given away");
        check(call(new JavaOne()) == 0, "native checks");
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            System.loadLibrary("ndkbinder");
            String role = System.getenv("A4L_BINDER_ROLE");
            if (role != null) {
                twoProcesses(role);
                Log.i("acl", "NB: done");
                System.exit(0);
            }
            callBoth();
            for (int i = 0; i < 50 && destroyed() < 2; i++) {
                Runtime.getRuntime().gc();
                Runtime.getRuntime().runFinalization();
                Thread.sleep(50);
            }
            check(destroyed() == 2, "destroyed once Java let go");
        } catch (Throwable t) {
            Log.e("acl", "NB: BAD threw", t);
        }
        Log.i("acl", "NB: done");
        System.exit(0);
    }
}
