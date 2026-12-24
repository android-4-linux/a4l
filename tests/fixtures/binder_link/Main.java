// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.os.Binder, IBinder, Parcel,
// ParcelFileDescriptor). android.os.ServiceManager is reached by reflection, as it is hidden.
// No GPL-3.0 sources.
//
// Binder between two a4l processes (#155). The harness runs this app twice, joined by a
// socket: A4L_BINDER_ROLE=server publishes a service, =client calls it. The client logs
// "BLINK: <name> ok" or "BLINK: <name> FAIL <why>" for each check, then "BLINK: done".
//   lookup     the server's service is found by name
//   descriptor its interface descriptor comes across
//   echo       bytes go there and back
//   nested     the server calls back into the client during the client's call, and the
//              callback runs on the client's calling thread
//   identity   the server sees the client's uid (ACL_APP_UID), pid and package as the
//              caller's; the client's callback sees the server's uid; and the client's own
//              thread is its own caller again after the calls
//   fd         a pipe's read end goes to the server, which reads it
//   back       a binder of the client's, sent and returned, is the client's own object
//   object     a binder the server makes and returns can be called
//   exception  an exception thrown in the server is thrown in the client
//   unknown    a code the server does not take makes transact return false
//   oneway     fifty oneway calls all run, in the order sent
//   onewayback oneway calls the server makes while it answers the client's call run in the
//              order sent and not on the client's calling thread, whose lock they can need; and
//              a call the server makes while it answers a oneway call does not run on the
//              thread that sent it, which is in another call by then
//   big        a payload larger than one datagram
//   bind       (two packages only) bindService to the server app's Services: an exported one
//              connects and is called, with the client as the caller; one not exported, and
//              one whose permission the client does not ask for, throw SecurityException;
//              one guarded by a permission the client asks for connects; one the server
//              does not have returns false; one the manifest puts in the process ":apart"
//              connects there, and one there that is not exported throws too
//   start      (two packages only) startService to the server app's Services: an exported
//              one starts with the intent sent and returns its component; one not exported,
//              and one whose permission the client does not ask for, throw
//              SecurityException; one the server does not have returns null; stopService of
//              the started one returns true
//   broadcast  (two packages only) broadcasts to the server app reach the receivers it
//              declares and those it registered, in Android's order, with its permission
//              and export checks; an ordered one's result comes back (broadcastChecks)
//   activity   (two packages only) startActivity to the server app's Activities and to the
//              third app's: an exported one runs in its own app with the intent's extras, a
//              binder among them; one not exported, and one whose permission the client does
//              not ask for, do not. The third app runs on when its Activity has finished, in
//              the process it was, and shows another
//   death      the server ends: the death recipient runs, and a call then throws
//              DeadObjectException
//   unbound    (two packages only) the server ending calls onServiceDisconnected on a binding
//              to its Service
//   package    (two packages only) the server app is installed for the client: its
//              PackageInfo has the server's uid and the certificate the harness signed it
//              with (A4L_BINDER_SERVER_CERT, SHA-256), which hasSigningCertificate takes too;
//              the third app, unsigned, has none; a package that never ran is not installed
// It also logs "BLINK: rtt median <us> p99 <us>" for 2000 calls of 64 bytes.
package com.acl.blink;

import android.app.Activity;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.PackageManager;
import android.os.Binder;
import android.os.Bundle;
import android.os.DeadObjectException;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.RemoteException;
import android.util.Log;

import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    static final String PKG = "com.acl.blink";

    static final String NAME = "com.acl.blink.echo";
    static final String DESCRIPTOR = "com.acl.blink.IEcho";
    static final int ECHO = 1, CALLBACK = 2, FD = 3, ONEWAY = 4, ORDER = 5, BACK = 6,
            OBJECT = 7, THROW = 8, EXIT = 9, WHO = 10, PENDING = 11, SEND = 12,
            ONEWAYS_BACK = 13, SLOW = 14, UNKNOWN = 500;

    private static void report(String name, String failure) {
        Log.i("acl", "BLINK: " + name + (failure == null ? " ok" : " FAIL " + failure));
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        String role = System.getenv("A4L_BINDER_ROLE");
        try {
            if ("server".equals(role)) {
                serve();
            } else {
                Thread t = new Thread(() -> {
                    try {
                        check();
                    } catch (Throwable e) {
                        report("all", String.valueOf(e));
                    }
                    Log.i("acl", "BLINK: done");
                    runOnUiThread(this::finish);
                }, "blink-client");
                t.start();
            }
        } catch (Throwable e) {
            Log.i("acl", "BLINK: server FAIL " + e);
        }
    }

    // ── Server ─────────────────────────────────────────────────────────────────────────────

    // Services for the bind check. The manifest (the harness's) exports Open, Guarded and
    // Locked, not Closed; Guarded needs a permission the client asks for, Locked one it does not.
    // Open also records the "n" of the last intent it was started with, which code 2 returns.
    public static class Open extends Service {
        static volatile int lastStart;

        @Override
        public int onStartCommand(Intent intent, int flags, int startId) {
            if (intent != null) lastStart = intent.getIntExtra("n", -1);
            return START_NOT_STICKY;
        }

        @Override
        public IBinder onBind(Intent intent) {
            return new Binder() {
                @Override
                protected boolean onTransact(int c, Parcel d, Parcel r, int f)
                        throws RemoteException {
                    if (c == 2) {
                        r.writeInt(lastStart);
                        return true;
                    }
                    if (c == 3) {
                        r.writeString(android.app.Application.getProcessName());
                        return true;
                    }
                    if (c != 1) return super.onTransact(c, d, r, f);
                    r.writeInt(d.readInt() * 3);
                    r.writeInt(Binder.getCallingUid());
                    return true;
                }
            };
        }
    }

    public static class Closed extends Open {}

    public static class Guarded extends Open {}

    public static class Locked extends Open {}

    // In the app's process ":apart"; ApartClosed is not exported.
    public static class Apart extends Open {}

    public static class ApartClosed extends Open {}

    private static final String CAMERA = "android.permission.CAMERA";

    static final class Echo extends Binder {
        final List<Integer> order = new ArrayList<>();
        final Context ctx;
        final PackageManager pm;

        Echo(Context ctx) {
            this.ctx = ctx;
            this.pm = ctx.getPackageManager();
            attachInterface(null, DESCRIPTOR);
        }

        @Override
        protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                throws RemoteException {
            switch (code) {
                case ECHO:
                    reply.writeByteArray(data.createByteArray());
                    return true;
                case CALLBACK: {
                    IBinder cb = data.readStrongBinder();
                    int x = data.readInt();
                    Parcel d = Parcel.obtain();
                    Parcel r = Parcel.obtain();
                    try {
                        d.writeInt(x);
                        cb.transact(1, d, r, 0);
                        reply.writeInt(r.readInt() + 1);
                    } finally {
                        d.recycle();
                        r.recycle();
                    }
                    return true;
                }
                case FD: {
                    ParcelFileDescriptor pfd = data.readFileDescriptor();
                    StringBuilder sb = new StringBuilder();
                    try (FileInputStream in = new FileInputStream(pfd.getFileDescriptor())) {
                        byte[] buf = new byte[256];
                        int n;
                        while ((n = in.read(buf)) > 0) sb.append(new String(buf, 0, n));
                        pfd.close();
                    } catch (IOException e) {
                        sb.append("io: ").append(e);
                    }
                    reply.writeString(sb.toString());
                    return true;
                }
                case ONEWAY:
                    synchronized (order) {
                        order.add(data.readInt());
                    }
                    return true;
                case ORDER:
                    synchronized (order) {
                        int[] a = new int[order.size()];
                        for (int i = 0; i < a.length; i++) a[i] = order.get(i);
                        reply.writeIntArray(a);
                    }
                    return true;
                case BACK:
                    reply.writeStrongBinder(data.readStrongBinder());
                    return true;
                case OBJECT:
                    reply.writeStrongBinder(new Binder() {
                        @Override
                        protected boolean onTransact(int c, Parcel d, Parcel r, int f) {
                            r.writeInt(d.readInt() * 2);
                            return true;
                        }
                    });
                    return true;
                case WHO: {
                    int uid = Binder.getCallingUid();
                    String[] pkgs = pm.getPackagesForUid(uid);
                    reply.writeInt(Process.myUid());
                    reply.writeInt(uid);
                    reply.writeInt(Binder.getCallingPid());
                    reply.writeString(pkgs == null || pkgs.length == 0 ? null : pkgs[0]);
                    reply.writeInt(ctx.checkSelfPermission(CAMERA));
                    reply.writeInt(ctx.checkCallingPermission(CAMERA));
                    reply.writeInt(ctx.checkPermission(CAMERA, Binder.getCallingPid(), uid));
                    // A call is being answered, with the identity cleared too.
                    long id = Binder.clearCallingIdentity();
                    int orThrow;
                    try {
                        orThrow = Binder.getCallingUidOrThrow();
                    } catch (IllegalStateException e) {
                        orThrow = -2;
                    } finally {
                        Binder.restoreCallingIdentity(id);
                    }
                    reply.writeInt(orThrow == Process.myUid() ? Binder.getCallingUidOrThrow() : -3);
                    return true;
                }
                case PENDING: {
                    // For an Activity of this app's that other apps may not start.
                    Intent i = shown(ctx.getPackageName(), "Hidden", -1, data.readStrongBinder());
                    i.removeExtra("n");
                    int flag = data.readInt() != 0 ? PendingIntent.FLAG_IMMUTABLE
                            : PendingIntent.FLAG_MUTABLE;
                    reply.writeParcelable(PendingIntent.getActivity(ctx, flag, i, flag), 0);
                    return true;
                }
                case SEND: {
                    PendingIntent p = data.readParcelable(null);
                    reply.writeString(p.getCreatorPackage());
                    try {
                        p.send();
                        reply.writeString(null);
                    } catch (PendingIntent.CanceledException e) {
                        reply.writeString(String.valueOf(e));
                    }
                    return true;
                }
                case ONEWAYS_BACK: {
                    // The first from another thread, the rest inside the caller's call. With
                    // the call itself oneway: one plain call back.
                    IBinder cb = data.readStrongBinder();
                    if ((flags & FLAG_ONEWAY) != 0) {
                        callBack(cb, 0, 0);
                        return true;
                    }
                    Thread t = new Thread(() -> callBack(cb, 0, FLAG_ONEWAY));
                    t.start();
                    try {
                        t.join();
                    } catch (InterruptedException e) {
                        return false;
                    }
                    for (int i = 1; i < 10; i++) callBack(cb, i, FLAG_ONEWAY);
                    return true;
                }
                case SLOW:
                    android.os.SystemClock.sleep(data.readInt());
                    return true;
                case THROW:
                    throw new IllegalStateException("thrown in the server");
                case EXIT:
                    Log.i("acl", "BLINK: server exits");
                    Process.killProcess(Process.myPid());
                    return true;
                default:
                    return super.onTransact(code, data, reply, flags);
            }
        }
    }

    private static void callBack(IBinder cb, int i, int flags) {
        Parcel d = Parcel.obtain();
        Parcel r = flags == 0 ? Parcel.obtain() : null;
        try {
            d.writeInt(i);
            cb.transact(1, d, r, flags);
        } catch (RemoteException e) {
            Log.i("acl", "BLINK: server FAIL callback " + i + ": " + e);
        } finally {
            d.recycle();
            if (r != null) r.recycle();
        }
    }

    private void serve() throws Exception {
        registerReceivers();
        Method add = Class.forName("android.os.ServiceManager")
                .getMethod("addService", String.class, IBinder.class);
        add.invoke(null, NAME, new Echo(this));
        Log.i("acl", "BLINK: published");
    }

    // ── Client ─────────────────────────────────────────────────────────────────────────────

    private static boolean call(IBinder s, int code, Parcel d, Parcel r) throws RemoteException {
        return s.transact(code, d, r, 0);
    }

    /** Null when calls the server makes back run where and when Binder runs them. */
    private static String onewayBackCheck(IBinder s) throws Exception {
        final Thread caller = Thread.currentThread();
        final List<Integer> ran = new ArrayList<>();
        final String[] wrong = {null};
        final CountDownLatch all = new CountDownLatch(10), one = new CountDownLatch(1);
        Binder cb = new Binder() {
            @Override
            protected boolean onTransact(int c, Parcel cd, Parcel cr, int f) {
                int i = cd.readInt();
                // Slow enough for the ones after it to overtake it, were they run elsewhere.
                if (i == 0) android.os.SystemClock.sleep(100);
                synchronized (ran) {
                    ran.add(i);
                    if (Thread.currentThread() == caller)
                        wrong[0] = "call " + i + " ran on the waiting thread";
                }
                ((f & FLAG_ONEWAY) != 0 ? all : one).countDown();
                return true;
            }
        };
        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        try {
            d.writeStrongBinder(cb);
            call(s, ONEWAYS_BACK, d, r);
            if (!all.await(5, TimeUnit.SECONDS)) return "not all ran in 5 s: " + ran;
            synchronized (ran) {
                if (wrong[0] != null) return wrong[0] + ", order " + ran;
                for (int i = 0; i < 10; i++) if (ran.get(i) != i) return "order " + ran;
            }
            // The call back comes while this thread waits in the slow call.
            d = fresh(d);
            r = fresh(r);
            d.writeStrongBinder(cb);
            s.transact(ONEWAYS_BACK, d, null, IBinder.FLAG_ONEWAY);
            d = fresh(d);
            d.writeInt(500);
            call(s, SLOW, d, r);
            if (!one.await(5, TimeUnit.SECONDS)) return "the call back did not run in 5 s";
            synchronized (ran) {
                return wrong[0] == null ? null : "from a oneway call: " + wrong[0];
            }
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    private void check() throws Exception {
        Method get = Class.forName("android.os.ServiceManager")
                .getMethod("getService", String.class);
        IBinder s = null;
        for (int i = 0; i < 300 && s == null; i++) {
            s = (IBinder) get.invoke(null, NAME);
            if (s == null) Thread.sleep(100);
        }
        report("lookup", s == null ? "not found after 30 s" : null);
        if (s == null) return;

        report("descriptor", DESCRIPTOR.equals(s.getInterfaceDescriptor()) ? null
                : "got " + s.getInterfaceDescriptor());

        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        byte[] bytes = new byte[64];
        for (int i = 0; i < bytes.length; i++) bytes[i] = (byte) (i * 7);
        d.writeByteArray(bytes);
        call(s, ECHO, d, r);
        report("echo", Arrays.equals(bytes, r.createByteArray()) ? null : "bytes differ");

        // nested
        final Thread caller = Thread.currentThread();
        final Thread[] ranOn = {null};
        final int[] callbackCaller = {-1};
        Binder cb = new Binder() {
            @Override
            protected boolean onTransact(int c, Parcel cd, Parcel cr, int f) {
                ranOn[0] = Thread.currentThread();
                callbackCaller[0] = Binder.getCallingUid();
                cr.writeInt(cd.readInt() * 10);
                return true;
            }
        };
        d = fresh(d);
        r = fresh(r);
        d.writeStrongBinder(cb);
        d.writeInt(4);
        call(s, CALLBACK, d, r);
        int got = r.readInt();
        report("nested", got != 41 ? "got " + got
                : ranOn[0] != caller ? "callback ran on " + ranOn[0] : null);

        // identity
        d = fresh(d);
        r = fresh(r);
        call(s, WHO, d, r);
        int serverUid = r.readInt(), seenUid = r.readInt(), seenPid = r.readInt();
        String seenPkg = r.readString();
        // The store has a yes for the server and nothing for this app.
        int its = r.readInt(), calling = r.readInt(), byUid = r.readInt();
        int orThrow = r.readInt();
        boolean threwOutside = false;
        try {
            Binder.getCallingUidOrThrow();
        } catch (IllegalStateException e) {
            threwOutside = true;
        }
        if (System.getenv("A4L_BINDER_STORE") != null)
            report("caller", its == 0 && calling == -1 && byUid == -1 ? null
                    : "camera: the server " + its + ", its caller " + calling + ", by uid " + byUid);
        String want = System.getenv("ACL_APP_UID");
        String idFail = null;
        if (want != null && Process.myUid() != Integer.parseInt(want))
            idFail = "myUid " + Process.myUid() + ", ACL_APP_UID " + want;
        else if (serverUid == Process.myUid())
            idFail = "both sides have uid " + serverUid;
        else if (seenUid != Process.myUid())
            idFail = "server saw uid " + seenUid + ", mine is " + Process.myUid();
        else if (orThrow != Process.myUid())
            idFail = "getCallingUidOrThrow in the call gave " + orThrow;
        else if (!threwOutside)
            idFail = "getCallingUidOrThrow did not throw outside a call";
        else if (seenPid != Process.myPid())
            idFail = "server saw pid " + seenPid + ", mine is " + Process.myPid();
        else if (!getPackageName().equals(seenPkg))
            idFail = "server named the caller " + seenPkg;
        else if (callbackCaller[0] != serverUid)
            idFail = "callback saw uid " + callbackCaller[0] + ", server's is " + serverUid;
        else if (Binder.getCallingUid() != Process.myUid()
                || Binder.getCallingPid() != Process.myPid())
            idFail = "after the calls this thread's caller is " + Binder.getCallingUid();
        report("identity", idFail);

        // fd
        ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        try (FileOutputStream out = new FileOutputStream(pipe[1].getFileDescriptor())) {
            out.write("through a pipe".getBytes());
        }
        pipe[1].close();
        d = fresh(d);
        r = fresh(r);
        d.writeFileDescriptor(pipe[0].getFileDescriptor());
        pipe[0].close();
        call(s, FD, d, r);
        String text = r.readString();
        report("fd", "through a pipe".equals(text) ? null : "read " + text);

        // back
        Binder mine = new Binder();
        d = fresh(d);
        r = fresh(r);
        d.writeStrongBinder(mine);
        call(s, BACK, d, r);
        IBinder returned = r.readStrongBinder();
        report("back", returned == mine ? null : "got " + returned);

        // object
        d = fresh(d);
        r = fresh(r);
        call(s, OBJECT, d, r);
        IBinder obj = r.readStrongBinder();
        String objFail = null;
        if (obj == null) {
            objFail = "no binder returned";
        } else {
            Parcel od = Parcel.obtain();
            Parcel or = Parcel.obtain();
            od.writeInt(21);
            obj.transact(1, od, or, 0);
            int v = or.readInt();
            if (v != 42) objFail = "got " + v;
            od.recycle();
            or.recycle();
        }
        report("object", objFail);

        // exception
        d = fresh(d);
        r = fresh(r);
        call(s, THROW, d, r);
        String exFail = "nothing thrown";
        try {
            r.readException();
        } catch (IllegalStateException e) {
            exFail = "thrown in the server".equals(e.getMessage()) ? null
                    : "message " + e.getMessage();
        }
        report("exception", exFail);

        // unknown
        d = fresh(d);
        r = fresh(r);
        report("unknown", call(s, UNKNOWN, d, r) ? "transact returned true" : null);

        // oneway
        for (int i = 0; i < 50; i++) {
            Parcel od = Parcel.obtain();
            od.writeInt(i);
            s.transact(ONEWAY, od, null, IBinder.FLAG_ONEWAY);
            od.recycle();
        }
        // A synchronous call is not held behind oneway calls still queued, on Binder or here,
        // so ask until all fifty have run (or 5 s pass).
        int[] order = null;
        for (int i = 0; i < 100 && (order == null || order.length < 50); i++) {
            if (order != null) Thread.sleep(50);
            d = fresh(d);
            r = fresh(r);
            call(s, ORDER, d, r);
            order = r.createIntArray();
        }
        boolean inOrder = order != null && order.length == 50;
        for (int i = 0; inOrder && i < 50; i++) inOrder = order[i] == i;
        report("oneway", inOrder ? null : "got " + Arrays.toString(order));

        report("onewayback", onewayBackCheck(s));

        // big
        byte[] big = new byte[300 * 1024];
        for (int i = 0; i < big.length; i++) big[i] = (byte) (i * 13 + 1);
        d = fresh(d);
        r = fresh(r);
        d.writeByteArray(big);
        call(s, ECHO, d, r);
        report("big", Arrays.equals(big, r.createByteArray()) ? null : "bytes differ");

        // rtt
        long[] t = new long[2000];
        for (int i = 0; i < 2200; i++) {
            d = fresh(d);
            r = fresh(r);
            d.writeByteArray(bytes);
            long t0 = System.nanoTime();
            call(s, ECHO, d, r);
            long dt = System.nanoTime() - t0;
            if (i >= 200) t[i - 200] = dt;
        }
        Arrays.sort(t);
        Log.i("acl", "BLINK: rtt median " + t[1000] / 1000 + " us p99 " + t[1980] / 1000 + " us");

        // bind: only where the server is another package, so its Services are another app's
        final String serverPkg = getPackageName().endsWith(".client")
                ? getPackageName().substring(0, getPackageName().length() - 7) + ".server"
                : null;
        final CountDownLatch disconnected = new CountDownLatch(1);
        if (serverPkg != null) report("bind", bindChecks(serverPkg, disconnected));
        if (serverPkg != null) report("start", startChecks(serverPkg));
        if (serverPkg != null) report("broadcast", broadcastChecks(serverPkg));
        if (serverPkg != null) report("package", packageChecks(serverPkg, serverUid));
        if (serverPkg != null) report("context", contextChecks(serverPkg));
        // started: an app that is not running, which the broker starts to bind it
        if (serverPkg != null) {
            String base = serverPkg.substring(0, serverPkg.length() - 7);
            report("started", startedChecks(base + ".idle", base + ".nobody"));
            report("pending", pendingChecks(s, serverPkg));
            report("activity", activityChecks(serverPkg, base + ".idle", base + ".nobody"));
        }

        // death
        final CountDownLatch died = new CountDownLatch(1);
        s.linkToDeath(() -> died.countDown(), 0);
        d = fresh(d);
        s.transact(EXIT, d, null, IBinder.FLAG_ONEWAY);
        boolean ran = died.await(10, TimeUnit.SECONDS);
        String deathFail = ran ? null : "no death notice in 10 s";
        if (ran) {
            try {
                d = fresh(d);
                r = fresh(r);
                call(s, ECHO, d, r);
                deathFail = "a call after death returned";
            } catch (DeadObjectException e) {
                deathFail = s.isBinderAlive() ? "isBinderAlive true" : null;
            }
        }
        report("death", deathFail);
        if (serverPkg != null) {
            report("unbound", disconnected.await(10, TimeUnit.SECONDS) ? null
                    : "no onServiceDisconnected in 10 s");
        }
        d.recycle();
        r.recycle();
    }

    /** A binding that records what it is told. */
    static final class Conn implements ServiceConnection {
        final CountDownLatch connected = new CountDownLatch(1);
        final CountDownLatch disconnected;
        volatile IBinder service;

        Conn(CountDownLatch disconnected) {
            this.disconnected = disconnected;
        }

        @Override public void onServiceConnected(ComponentName n, IBinder s) {
            service = s;
            connected.countDown();
        }

        @Override public void onServiceDisconnected(ComponentName n) {
            if (disconnected != null) disconnected.countDown();
        }
    }

    private Intent service(String pkg, String cls) {
        return new Intent().setComponent(new ComponentName(pkg, "com.acl.blink.Main$" + cls));
    }

    /** Null when {@code conn}, a binding of Apart, connects to pkg's process ":apart". */
    private static String inApart(Conn conn, String pkg) throws Exception {
        if (!conn.connected.await(60, TimeUnit.SECONDS)) return "Apart: not connected in 60 s";
        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        try {
            conn.service.transact(3, d, r, 0);
            String process = r.readString();
            return (pkg + ":apart").equals(process) ? null : "Apart: runs in " + process;
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    /** Null when every bind case does what Android does, else what went wrong. */
    private String bindChecks(String pkg, CountDownLatch disconnected) throws Exception {
        Conn open = new Conn(null);
        if (!bindService(service(pkg, "Open"), open, BIND_AUTO_CREATE))
            return "Open: bindService returned false";
        if (!open.connected.await(10, TimeUnit.SECONDS)) return "Open: not connected in 10 s";
        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        try {
            d.writeInt(7);
            open.service.transact(1, d, r, 0);
            int got = r.readInt(), caller = r.readInt();
            if (got != 21) return "Open: got " + got;
            if (caller != Process.myUid()) return "Open: the service saw uid " + caller;
        } finally {
            d.recycle();
            r.recycle();
        }
        for (String cls : new String[] {"Closed", "Locked", "ApartClosed"}) {
            try {
                bindService(service(pkg, cls), new Conn(null), BIND_AUTO_CREATE);
                return cls + ": no SecurityException";
            } catch (SecurityException expected) {
                // as Android refuses it
            }
        }
        Conn guarded = new Conn(disconnected);
        if (!bindService(service(pkg, "Guarded"), guarded, BIND_AUTO_CREATE))
            return "Guarded: bindService returned false";
        if (!guarded.connected.await(10, TimeUnit.SECONDS))
            return "Guarded: not connected in 10 s";
        if (bindService(service(pkg, "Missing"), new Conn(null), BIND_AUTO_CREATE))
            return "Missing: bindService returned true";
        unbindService(open);
        Conn apart = new Conn(null);
        if (!bindService(service(pkg, "Apart"), apart, BIND_AUTO_CREATE))
            return "Apart: bindService returned false";
        String fail = inApart(apart, pkg);
        if (fail != null) return fail;
        unbindService(apart);
        return null;  // guarded stays bound, for the unbound check
    }

    /**
     * Null when broadcasts to the server app reach the receivers its manifest declares and
     * those it registered (registerReceivers) as Android delivers them. An ordered ORDER,
     * code 1 and data "", runs the registered "r" (priority 10, before the manifest's receiver
     * of the same priority), First (10, goAsync: +1, "a"), Guard (3, a permission the client
     * asks for: "g"), the registered "q" (1, on its Handler) and Second (0: x10, "b"), and not
     * Shut (20, not exported), Lock (5, a permission the client does not ask for) or the
     * registered "x" ones; the client's final receiver gets 20 and "ragqb". The same sent with a permission
     * the server does not ask for reaches none, and the final receiver gets what was sent, as
     * does a BOOT_COMPLETED to the server, which only the system may send.
     * A plain PING makes the server send a plain PONG back, which the client's receiver gets.
     * Both are sent by a PendingIntent, the PONG with the result code that came plus one.
     */
    private String broadcastChecks(String pkg) throws Exception {
        final String[] got = ordered(pkg, null, 1, "");
        if (got == null) return "ordered: no result in 15 s";
        if (!"20 ragqb".equals(got[0] + " " + got[1]))
            return "ordered: code " + got[0] + " data " + got[1];
        final String[] none = ordered(pkg, PKG + ".NOT_ASKED", 1, "init");
        if (none == null) return "permission: no result in 15 s";
        if (!"1 init".equals(none[0] + " " + none[1]))
            return "permission: code " + none[0] + " data " + none[1];
        final String[] boot = ordered(new Intent(Intent.ACTION_BOOT_COMPLETED).setPackage(pkg),
                null, 1, "init");
        if (boot == null) return "protected: no result in 15 s";
        if (!"1 init".equals(boot[0] + " " + boot[1]))
            return "protected: code " + boot[0] + " data " + boot[1];
        PendingIntent.getBroadcast(this, 0, new Intent(PKG + ".PING").setPackage(pkg)
                .putExtra("reply", getPackageName()), PendingIntent.FLAG_IMMUTABLE).send(7);
        if (!Pong.got.await(15, TimeUnit.SECONDS)) return "plain: no PONG back in 15 s";
        if (Pong.code != 8) return "plain: result code " + Pong.code;
        return null;
    }

    private String[] ordered(String pkg, String permission, int code, String data)
            throws InterruptedException {
        return ordered(new Intent(PKG + ".ORDER").setPackage(pkg), permission, code, data);
    }

    private String[] ordered(Intent intent, String permission, int code, String data)
            throws InterruptedException {
        final CountDownLatch done = new CountDownLatch(1);
        final String[] got = new String[2];
        sendOrderedBroadcast(intent, permission,
                new android.content.BroadcastReceiver() {
                    @Override public void onReceive(Context c, Intent i) {
                        got[0] = String.valueOf(getResultCode());
                        got[1] = getResultData();
                        done.countDown();
                    }
                }, null, code, data, null);
        return done.await(15, TimeUnit.SECONDS) ? got : null;
    }

    /**
     * The broadcast check's receivers registered at run time, in the server app (see
     * broadcastChecks): for ORDER, one exported at priority 10 ("r"), one at 1 with a
     * permission the client asks for, on a Handler thread of its own ("q" there, "Q"
     * elsewhere), and two that must not run: one not exported at 30 and one with a
     * permission the client does not ask for at 4 ("x"); and one exported for BOOT_COMPLETED
     * ("x"), which another app may not send.
     */
    private void registerReceivers() {
        android.content.IntentFilter at10 = new android.content.IntentFilter(PKG + ".ORDER");
        at10.setPriority(10);
        registerReceiver(new Append("r"), at10, RECEIVER_EXPORTED);
        android.content.IntentFilter at30 = new android.content.IntentFilter(PKG + ".ORDER");
        at30.setPriority(30);
        registerReceiver(new Append("x"), at30, RECEIVER_NOT_EXPORTED);
        android.content.IntentFilter at4 = new android.content.IntentFilter(PKG + ".ORDER");
        at4.setPriority(4);
        registerReceiver(new Append("x"), at4, PKG + ".NOT_ASKED", null, RECEIVER_EXPORTED);
        registerReceiver(new Append("x"),
                new android.content.IntentFilter(Intent.ACTION_BOOT_COMPLETED), RECEIVER_EXPORTED);
        final android.os.HandlerThread ht = new android.os.HandlerThread("blink-receiver");
        ht.start();
        android.content.IntentFilter at1 = new android.content.IntentFilter(PKG + ".ORDER");
        at1.setPriority(1);
        registerReceiver(new android.content.BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                setResultData(getResultData()
                        + (android.os.Looper.myLooper() == ht.getLooper() ? "q" : "Q"));
            }
        }, at1, PKG + ".ASKED", new android.os.Handler(ht.getLooper()), RECEIVER_EXPORTED);
    }

    static final class Append extends android.content.BroadcastReceiver {
        private final String s;

        Append(String s) {
            this.s = s;
        }

        @Override public void onReceive(Context c, Intent i) {
            setResultData(getResultData() + s);
        }
    }

    // The broadcast check's receivers, in the server app (see broadcastChecks).
    public static class First extends android.content.BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            final PendingResult pr = goAsync();
            new Thread(() -> {
                try {
                    Thread.sleep(200);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                }
                pr.setResultCode(pr.getResultCode() + 1);
                pr.setResultData(pr.getResultData() + "a");
                pr.finish();
            }).start();
        }
    }

    public static class Second extends android.content.BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            setResultCode(getResultCode() * 10);
            setResultData(getResultData() + "b");
        }
    }

    public static class Guard extends android.content.BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            setResultData(getResultData() + "g");
        }
    }

    public static class Lock extends android.content.BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            setResultData(getResultData() + "l");
        }
    }

    public static class Shut extends android.content.BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            setResultData(getResultData() + "x");
        }
    }

    public static class Ping extends android.content.BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            try {
                PendingIntent.getBroadcast(c, 0,
                        new Intent(PKG + ".PONG").setPackage(i.getStringExtra("reply")),
                        PendingIntent.FLAG_IMMUTABLE).send(getResultCode() + 1);
            } catch (PendingIntent.CanceledException e) {
                Log.i("acl", "BLINK: no PONG: " + e);
            }
        }
    }

    public static class Pong extends android.content.BroadcastReceiver {
        static final CountDownLatch got = new CountDownLatch(1);
        static volatile int code;

        @Override public void onReceive(Context c, Intent i) {
            code = getResultCode();
            got.countDown();
        }
    }

    /**
     * Null when startService and stopService of the server app's Services do what Android
     * does: Open starts with the intent sent and its component is returned, Closed and Locked
     * throw SecurityException, Missing returns null, and stopService of Open returns true.
     */
    private String startChecks(String pkg) throws Exception {
        final ComponentName cn = startService(service(pkg, "Open").putExtra("n", 42));
        if (cn == null || !cn.equals(service(pkg, "Open").getComponent()))
            return "Open: startService returned " + cn;
        Conn open = new Conn(null);
        if (!bindService(service(pkg, "Open"), open, BIND_AUTO_CREATE))
            return "Open: bindService returned false";
        if (!open.connected.await(10, TimeUnit.SECONDS)) return "Open: not connected in 10 s";
        int last = -1;
        for (int i = 0; i < 100 && last != 42; i++) {
            Parcel d = Parcel.obtain();
            Parcel r = Parcel.obtain();
            try {
                open.service.transact(2, d, r, 0);
                last = r.readInt();
            } finally {
                d.recycle();
                r.recycle();
            }
            if (last != 42) Thread.sleep(100);
        }
        unbindService(open);
        if (last != 42) return "Open: onStartCommand saw n=" + last;
        for (String cls : new String[] {"Closed", "Locked"}) {
            try {
                startService(service(pkg, cls));
                return cls + ": no SecurityException";
            } catch (SecurityException expected) {
                // as Android refuses it
            }
        }
        if (startService(service(pkg, "Missing")) != null)
            return "Missing: startService returned a component";
        if (!stopService(service(pkg, "Open"))) return "Open: stopService returned false";
        return null;
    }

    /**
     * Null when binding a Service of {@code idle}, which ran once and ended, starts it again and
     * connects, as one in its process ":apart" does, asked for before the app runs; and binding
     * one of {@code nobody}, which never ran, returns false. bindService
     * returns while the app starts, as on Android, not once it runs.
     */
    private String packageChecks(String pkg, int serverUid) throws Exception {
        PackageManager pm = getPackageManager();
        String base = pkg.substring(0, pkg.length() - 7);
        android.content.pm.PackageInfo pi = pm.getPackageInfo(pkg,
                PackageManager.GET_SIGNATURES | PackageManager.GET_SIGNING_CERTIFICATES);
        if (pi.applicationInfo == null || pi.applicationInfo.uid != serverUid)
            return "uid " + (pi.applicationInfo == null ? "none" : pi.applicationInfo.uid)
                    + ", the server's is " + serverUid;
        if (pm.getApplicationInfo(pkg, 0).uid != serverUid)
            return "getApplicationInfo has another uid";
        // Its <application>'s <meta-data>, as Play services reads a game's Play Games id: the
        // other app's, not this one's, and not what one of its Activities carries.
        android.os.Bundle meta =
                pm.getApplicationInfo(pkg, PackageManager.GET_META_DATA).metaData;
        if (meta == null) return "the other app has no metaData";
        if (!"server".equals(meta.getString("com.acl.binder.ROLE")))
            return "the other app's meta-data ROLE is " + meta.get("com.acl.binder.ROLE");
        if (meta.getInt("com.acl.binder.NUMBER") != 12451000)
            return "the other app's meta-data NUMBER is " + meta.get("com.acl.binder.NUMBER");
        if (meta.containsKey("com.acl.binder.LAUNCHER"))
            return "an Activity's meta-data is in the application's";
        // Its APK can be read, as Play services does to check who signed an app that calls it.
        String apk = pm.getApplicationInfo(pkg, 0).sourceDir;
        if (apk == null || !apk.equals(pi.applicationInfo.publicSourceDir))
            return "sourceDir " + apk + ", publicSourceDir " + pi.applicationInfo.publicSourceDir;
        try (java.util.zip.ZipFile zip = new java.util.zip.ZipFile(apk)) {
            if (zip.getEntry("AndroidManifest.xml") == null) return "sourceDir is not an APK";
        }
        if (pi.signatures == null || pi.signatures.length != 1)
            return "signatures " + (pi.signatures == null ? "null" : pi.signatures.length);
        byte[] digest = java.security.MessageDigest.getInstance("SHA-256")
                .digest(pi.signatures[0].toByteArray());
        StringBuilder hex = new StringBuilder();
        for (byte b : digest) hex.append(String.format("%02x", b & 0xff));
        if (!hex.toString().equals(System.getenv("A4L_BINDER_SERVER_CERT")))
            return "certificate " + hex;
        if (pi.signingInfo == null || pi.signingInfo.getApkContentsSigners().length != 1)
            return "no signingInfo";
        if (!pm.hasSigningCertificate(pkg, digest, PackageManager.CERT_INPUT_SHA256))
            return "hasSigningCertificate says no";
        android.content.pm.PackageInfo idle =
                pm.getPackageInfo(base + ".idle", PackageManager.GET_SIGNATURES);
        if (idle.signatures != null && idle.signatures.length > 0)
            return "the unsigned app has signatures";
        try {
            pm.getPackageInfo(base + ".nobody", 0);
            return "a package that never ran is installed";
        } catch (PackageManager.NameNotFoundException expected) {
            return null;
        }
    }

    /** Reached by its name, in this app and as another package's code. */
    public static final class Code {
        static native Class<?> atLoad();
        static native boolean only();

        /** Null when the library's JNI_OnLoad found this class, not another app's. */
        public static String load() {
            System.loadLibrary("blink");
            return atLoad() == Code.class ? null : "JNI_OnLoad found " + atLoad();
        }
    }

    private static String asset(android.content.Context c) throws Exception {
        try (java.io.InputStream in = c.getAssets().open("role.txt")) {
            byte[] b = new byte[16];
            return new String(b, 0, in.read(b), "UTF-8");
        }
    }

    /**
     * Null when createPackageContext gives {@code pkg}'s name, assets and, for one that asks
     * for it by both flags, code; and refuses the rest.
     */
    private String contextChecks(String pkg) throws Exception {
        final String base = pkg.substring(0, pkg.length() - 7);
        final int code = CONTEXT_INCLUDE_CODE | CONTEXT_IGNORE_SECURITY;
        android.content.Context c = createPackageContext(pkg, 0);
        if (!pkg.equals(c.getPackageName())) return "package name " + c.getPackageName();
        if (!"server".equals(asset(c))) return "assets of " + asset(c);
        if (!"client".equals(asset(this))) return "own assets are of " + asset(this);
        try {
            c.getClassLoader().loadClass("com.acl.blink.Main$Code");
            return "code without CONTEXT_INCLUDE_CODE";
        } catch (ClassNotFoundException expected) {
            // only the platform's classes
        }
        try {
            createPackageContext(pkg, CONTEXT_INCLUDE_CODE);
            return "code without CONTEXT_IGNORE_SECURITY";
        } catch (SecurityException expected) {
            // as Android refuses it
        }
        if (System.getenv("A4L_BINDER_NATIVE") != null) {
            String own = Code.load();
            if (own != null) return "own library: " + own;
        }
        Class<?> other = createPackageContext(pkg, code).getClassLoader()
                .loadClass("com.acl.blink.Main$Code");
        if (other == Code.class) return "the class is this app's";
        if (createPackageContext(pkg, code).getClassLoader() != other.getClassLoader())
            return "a second class loader";
        if (System.getenv("A4L_BINDER_NATIVE") != null) {
            Object s = other.getMethod("load").invoke(null);
            if (s != null) return "the package's library: " + s;
            if (Code.only()) return "own library finds a class of the package's";
        }
        createPackageContext(base + ".idle", 0);
        try {
            createPackageContext(base + ".idle", code);
            return "code of an unsigned package";
        } catch (SecurityException expected) {
            // nothing says whose it is
        }
        try {
            createPackageContext(base + ".nobody", 0);
            return "a context of a package that never ran";
        } catch (PackageManager.NameNotFoundException expected) {
            return null;
        }
    }

    // Once drawn, tells the binder in its intent which app and process it runs in, and
    // finishes.
    public static class Shown extends Activity {
        @Override
        protected void onCreate(Bundle b) {
            super.onCreate(b);
            // What the app's last window left behind is collected before the next one opens,
            // which must not draw with any of it.
            System.gc();
            System.runFinalization();
            android.os.SystemClock.sleep(200);
            final android.view.View v = new android.view.View(this);
            v.setBackgroundColor(0xFF204060);
            setContentView(v);
            // Told once it draws, so that its window is known to be on screen. The server's is
            // behind the client's, where a compositor need not ask for a frame.
            if (!getPackageName().endsWith(".server"))
                v.getViewTreeObserver().addOnDrawListener(() -> v.post(this::tell));
        }

        @Override
        protected void onResume() {
            super.onResume();
            if (getPackageName().endsWith(".server"))
                getWindow().getDecorView().post(this::tell);
        }

        private void tell() {
            if (isFinishing()) return;
            Parcel d = Parcel.obtain();
            try {
                d.writeString(getPackageName());
                d.writeInt(Process.myPid());
                d.writeInt(getIntent().getIntExtra("n", -1));
                getIntent().getExtras().getBinder("to").transact(1, d, null,
                        IBinder.FLAG_ONEWAY);
            } catch (RemoteException e) {
                Log.i("acl", "BLINK: Shown: " + e);
            } finally {
                d.recycle();
            }
            finish();
        }
    }

    public static class Hidden extends Shown { }

    public static class Barred extends Shown { }

    // A PendingIntent the server made, sent from here and from the server it came from: it
    // starts an Activity of the server's that is not exported, as the server may.
    private String pendingChecks(IBinder s, String server) throws Exception {
        final java.util.concurrent.LinkedBlockingQueue<Object[]> told =
                new java.util.concurrent.LinkedBlockingQueue<>();
        final Binder to = new Binder() {
            @Override
            protected boolean onTransact(int c, Parcel d, Parcel r, int f)
                    throws RemoteException {
                if (c != 1) return super.onTransact(c, d, r, f);
                told.add(new Object[] {d.readString(), d.readInt(), d.readInt()});
                return true;
            }
        };
        for (int way = 0; way < 3; way++) {
            final String what = new String[] {"mutable", "immutable", "sent back"}[way];
            Parcel d = Parcel.obtain();
            Parcel r = Parcel.obtain();
            d.writeStrongBinder(to);
            d.writeInt(way == 1 ? 1 : 0);
            call(s, PENDING, d, r);
            PendingIntent p = r.readParcelable(null);
            if (p == null) return what + ": no PendingIntent";
            if (!server.equals(p.getCreatorPackage()))
                return what + ": made by " + p.getCreatorPackage();
            if (way == 2) {
                d = fresh(d);
                r = fresh(r);
                d.writeParcelable(p, 0);
                call(s, SEND, d, r);
                String by = r.readString();
                String failed = r.readString();
                if (failed != null || !server.equals(by))
                    return what + ": made by " + by + ", " + failed;
            } else {
                p.send(this, 0, new Intent().putExtra("n", 7));
            }
            d.recycle();
            r.recycle();
            Object[] got = told.poll(20, TimeUnit.SECONDS);
            if (got == null) return what + ": Hidden did not run in 20 s";
            // What is sent along fills in a mutable one only.
            if (!server.equals(got[0]) || (Integer) got[2] != (way == 0 ? 7 : -1))
                return what + ": " + Arrays.toString(got);
            Thread.sleep(500);
        }
        return null;
    }

    private String activityChecks(String server, String idle, String nobody) throws Exception {
        final java.util.concurrent.LinkedBlockingQueue<Object[]> told =
                new java.util.concurrent.LinkedBlockingQueue<>();
        final Binder to = new Binder() {
            @Override
            protected boolean onTransact(int c, Parcel d, Parcel r, int f)
                    throws RemoteException {
                if (c != 1) return super.onTransact(c, d, r, f);
                told.add(new Object[] {d.readString(), d.readInt(), d.readInt(),
                        Binder.getCallingUid()});
                return true;
            }
        };
        // Refused, or of no app: nothing is told. Asked first, so that a late one would be
        // taken for the next.
        for (String[] no : new String[][] {{server, "Hidden"}, {server, "Barred"},
                {server, "Absent"}, {idle, "Hidden"}, {nobody, "Shown"}})
            startActivity(shown(no[0], no[1], -2, to));
        Object[] early = told.poll(2, TimeUnit.SECONDS);
        if (early != null) return Arrays.toString(early) + " was started";
        int idlePid = 0;
        for (int n = 1; n <= 4; n++) {
            final String pkg = n == 1 ? server : idle;
            final Context from = n == 3 ? getApplicationContext() : this;
            from.startActivity(shown(pkg, "Shown", n, to).addFlags(
                    Intent.FLAG_ACTIVITY_NEW_TASK));
            Object[] got = told.poll(20, TimeUnit.SECONDS);
            if (got == null) return pkg + ": Shown " + n + " did not run in 20 s";
            if (!pkg.equals(got[0]) || (Integer) got[2] != n)
                return pkg + ": Shown " + n + ": " + Arrays.toString(got);
            if ((Integer) got[3] == Process.myUid()) return pkg + ": ran with this app's uid";
            if (n == 2) idlePid = (Integer) got[1];
            if (n > 2 && (Integer) got[1] != idlePid)
                return idle + ": ran in process " + idlePid + ", then " + got[1];
            Thread.sleep(500);  // its window closes
        }
        return null;
    }

    private static Intent shown(String pkg, String name, int n, IBinder to) {
        Bundle b = new Bundle();
        b.putBinder("to", to);
        return new Intent().setComponent(new ComponentName(pkg, PKG + ".Main$" + name))
                .putExtra("n", n).putExtras(b);
    }

    private String startedChecks(String idle, String nobody) throws Exception {
        Conn conn = new Conn(null);
        long t0 = System.nanoTime();
        if (!bindService(service(idle, "Open"), conn, BIND_AUTO_CREATE))
            return idle + ": bindService returned false";
        long bindMs = (System.nanoTime() - t0) / 1_000_000;
        Conn apart = new Conn(null);  // asked for while the app starts
        if (!bindService(service(idle, "Apart"), apart, BIND_AUTO_CREATE))
            return idle + ": Apart: bindService returned false";
        if (!conn.connected.await(30, TimeUnit.SECONDS)) return idle + ": not connected in 30 s";
        long connectMs = (System.nanoTime() - t0) / 1_000_000;
        Log.i("acl", "BLINK: started: bindService " + bindMs + " ms, connected " + connectMs
                + " ms");
        if (bindMs * 2 > connectMs)
            return idle + ": bindService took " + bindMs + " of " + connectMs + " ms";
        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        try {
            d.writeInt(5);
            conn.service.transact(1, d, r, 0);
            int got = r.readInt(), caller = r.readInt();
            if (got != 15) return idle + ": got " + got;
            if (caller != Process.myUid()) return idle + ": the service saw uid " + caller;
        } finally {
            d.recycle();
            r.recycle();
        }
        unbindService(conn);
        String fail = inApart(apart, idle);
        if (fail != null) return idle + ": " + fail;
        unbindService(apart);
        if (bindService(service(nobody, "Open"), new Conn(null), BIND_AUTO_CREATE))
            return nobody + ": bindService returned true";
        return null;
    }

    private static Parcel fresh(Parcel p) {
        p.recycle();
        return Parcel.obtain();
    }
}
