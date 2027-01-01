// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l; Android SDK behavioral reference (android.app.Service lifecycle,
// Context.startService/bindService/stopService, Service.stopSelf/startForeground). No GPL-3.0
// sources.
package org.acl.internal;

import android.app.Notification;
import android.app.NotificationManager;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.TimeUnit;

/**
 * The app's own Services, run in its process. a4l has no ActivityManager (ADR-0003), so
 * Context.startService and bindService land here: a Service the app declares is made, started,
 * bound, unbound and destroyed on the main thread, as Android does, and a client gets the object
 * onBind returned. In one process that is the Service's own Binder, so a local Binder subclass, an
 * AIDL stub (queryLocalInterface) and a Messenger all work as they do in-process on Android.
 *
 * Another app's Service is bound over a Binder link to that app (#155): the intent goes to it,
 * it checks that the Service is exported and that this app asks for the Service's permission,
 * binds it as it would for itself, and sends what onBind returned back to this app's
 * ServiceConnection. When that app ends, onServiceDisconnected is called. An app that is not
 * running is started by the app broker, in the background, if it has run before: bindService
 * returns true at once, as on Android, and the bind is sent once the app runs; a refusal then
 * is logged, as it can no longer be thrown. Otherwise bindService returns false.
 * startService and stopService of another app's Service go the same way, with the same checks.
 *
 * As on Android, onBind runs once for each distinct intent a Service is bound with (equal as
 * Intent.filterEquals has it: action, data, type, class, package and categories; extras do
 * not count), and every binding with an equal intent gets what that onBind returned. Play
 * services binds one Service with many intents that differ only in their data, one per API,
 * and gives each its own broker. onUnbind runs for an intent once its last binding goes.
 */
final class AppServices {
    private AppServices() {}

    private static final String TAG = "acl";

    /** One client binding. */
    private static final class Connection {
        final Intent intent;
        final ServiceConnection conn;
        final Executor executor;  // null: the main thread
        final boolean autoCreate;
        boolean connected;

        Connection(Intent intent, ServiceConnection conn, Executor executor, boolean autoCreate) {
            this.intent = intent;
            this.conn = conn;
            this.executor = executor;
            this.autoCreate = autoCreate;
        }
    }

    /** One declared Service and its state. Fields are guarded by AppServices.class. */
    private static final class Record {
        final String name;
        final ComponentName component;
        final IBinder token = new Binder();
        Service service;
        boolean failed;
        boolean started;
        int lastStartId;
        // One per distinct intent the Service is bound with.
        final Map<Intent.FilterComparison, Binding> bindings = new HashMap<>();
        int foregroundId;   // the notification startForeground posted, 0 for none
        boolean foreground;  // between startForeground and stopForeground
        final Map<ServiceConnection, Connection> conns = new LinkedHashMap<>();

        Record(String name, String pkg) {
            this.name = name;
            this.component = new ComponentName(pkg, name);
        }
    }

    /** A Service's binding for one intent. Fields are guarded by AppServices.class. */
    private static final class Binding {
        final Intent intent;  // the intent onBind was given
        boolean bound;        // onBind has run
        IBinder binder;       // what onBind returned
        boolean unbound;      // onUnbind has run since the last bind
        boolean rebind;       // what onUnbind returned

        Binding(Intent intent) {
            this.intent = intent;
        }
    }

    private static Intent.FilterComparison key(Intent intent) {
        return new Intent.FilterComparison(intent);
    }

    private static final Map<String, Record> sRecords = new HashMap<>();
    private static Handler sMain;
    private static boolean sToldImplicit;

    private static synchronized Handler main() {
        if (sMain == null) sMain = new Handler(Looper.getMainLooper());
        return sMain;
    }

    private static String appPackage(Context ctx) {
        return ctx != null ? ctx.getPackageName() : null;
    }

    /**
     * The class of the app's own declared Service that `intent` names, or null: an explicit
     * component in this package, or an action with this package set. An intent with neither
     * a component nor a package is refused, as Android 5 and later refuse it.
     */
    static String resolve(Context ctx, Intent intent) {
        final String pkg = appPackage(ctx);
        if (intent == null || pkg == null) return null;
        final Map<String, List<String>> declared = HostBootstrap.sServiceActions;
        final ComponentName cn = intent.getComponent();
        if (cn != null) {
            if (!pkg.equals(cn.getPackageName())) return null;
            return declared.containsKey(cn.getClassName()) ? cn.getClassName() : null;
        }
        final String action = intent.getAction();
        final String target = intent.getPackage();
        if (target == null) {
            synchronized (AppServices.class) {
                if (!sToldImplicit)
                    android.util.Log.w(TAG, "services: an intent with no component or package "
                            + "names no service: " + intent);
                sToldImplicit = true;
            }
            return null;
        }
        if (action == null || !pkg.equals(target)) return null;
        synchronized (declared) {  // a synchronized map is iterated under its own lock
            for (Map.Entry<String, List<String>> e : declared.entrySet()) {
                if (e.getValue().contains(action)) return e.getKey();
            }
        }
        return null;
    }

    private static Record record(Context ctx, String name) {
        Record r = sRecords.get(name);
        if (r == null) {
            r = new Record(name, appPackage(ctx));
            sRecords.put(name, r);
        }
        return r;
    }

    // ── Context entry points ─────────────────────────────────────────────────────────────────

    static ComponentName start(final Context ctx, final Intent intent) {
        final String other = targetPackage(intent);
        if (other != null && !other.equals(appPackage(ctx)))
            return startOtherApp(intent, other, true);
        final String name = resolve(ctx, intent);
        if (name == null) return null;
        final String proc = HostBootstrap.otherProcess(name, appPackage(ctx));
        if (proc != null) return startRemote(ctx, intent, name, proc, true);
        final Record r;
        final int startId;
        synchronized (AppServices.class) {
            r = record(ctx, name);
            r.started = true;
            startId = ++r.lastStartId;
        }
        main().post(() -> {
            if (!ensureCreated(ctx, r)) return;
            try {
                r.service.onStartCommand(intent, 0, startId);
            } catch (Throwable t) {
                android.util.Log.e(TAG, "services: " + name + ".onStartCommand threw", t);
            }
        });
        return r.component;
    }

    /** Whether a Service was started and has not stopped: Android keeps its process. */
    static synchronized boolean anyStarted() {
        for (Record r : sRecords.values()) {
            if (r.started && !r.failed) return true;
        }
        return false;
    }

    static boolean stop(Context ctx, Intent intent) {
        final String other = targetPackage(intent);
        if (other != null && !other.equals(appPackage(ctx)))
            return startOtherApp(intent, other, false) != null;
        final String name = resolve(ctx, intent);
        if (name == null) return false;
        final String proc = HostBootstrap.otherProcess(name, appPackage(ctx));
        if (proc != null) return startRemote(ctx, intent, name, proc, false) != null;
        final Record r;
        synchronized (AppServices.class) {
            r = sRecords.get(name);
            if (r == null || !r.started) return false;
            r.started = false;
        }
        main().post(() -> maybeDestroy(r));
        return true;
    }

    static boolean bind(final Context ctx, Intent intent, final ServiceConnection conn, int flags,
            Executor executor) {
        if (conn == null) throw new IllegalArgumentException("connection is null");
        final String other = targetPackage(intent);
        if (other != null && !other.equals(appPackage(ctx)))
            return bindRemote(intent, other, conn, flags, executor);
        final String name = resolve(ctx, intent);
        if (name == null) return false;
        // A Service of this app in another of its processes: bound there, as another app's is.
        final String proc = HostBootstrap.otherProcess(name, appPackage(ctx));
        if (proc != null)
            return bindRemote(explicit(ctx, intent, name), proc, conn, flags, executor);
        final Record r;
        final Connection c = new Connection(intent, conn, executor,
                (flags & Context.BIND_AUTO_CREATE) != 0);
        synchronized (AppServices.class) {
            r = record(ctx, name);
            r.conns.put(conn, c);
        }
        main().post(() -> connect(ctx, r, c));
        return true;
    }

    static void unbind(ServiceConnection conn) {
        if (unbindRemote(conn)) return;
        Record found = null;
        Connection gone = null;
        synchronized (AppServices.class) {
            for (Record r : sRecords.values()) {
                gone = r.conns.remove(conn);
                if (gone != null) {
                    found = r;
                    break;
                }
            }
        }
        if (found == null) {
            android.util.Log.w(TAG, "services: unbindService for a connection that is not bound");
            return;
        }
        final Record r = found;
        final Intent.FilterComparison k = key(gone.intent);
        main().post(() -> {
            boolean callUnbind;
            final Binding bd;
            synchronized (AppServices.class) {
                bd = r.bindings.get(k);
                callUnbind = r.service != null && bd != null && bd.bound && !bd.unbound;
                // Only once no binding with an equal intent is left.
                for (Connection c : r.conns.values()) {
                    if (callUnbind && k.equals(key(c.intent))) callUnbind = false;
                }
            }
            if (callUnbind) {
                boolean rebind = false;
                try {
                    rebind = r.service.onUnbind(bd.intent);
                } catch (Throwable t) {
                    android.util.Log.e(TAG, "services: " + r.name + ".onUnbind threw", t);
                }
                synchronized (AppServices.class) {
                    bd.unbound = true;
                    bd.rebind = rebind;
                }
            }
            maybeDestroy(r);
        });
    }

    // ── This app's Services in its other processes ───────────────────────────────────────────

    // ROOT_START_SERVICE's and ROOT_STOP_SERVICE's answer. START_OK is followed by the
    // Service's component, START_NOT_ASKED by the permission the caller does not ask for.
    private static final int START_OK = 0, START_NONE = 1, START_NOT_EXPORTED = 2,
            START_NOT_ASKED = 3;

    /** {@code intent} naming the Service {@code name} of this app. */
    private static Intent explicit(Context ctx, Intent intent, String name) {
        return new Intent(intent).setComponent(new ComponentName(appPackage(ctx), name));
    }

    /**
     * startService ({@code start}) or stopService to {@code name}, which runs in the app's
     * process {@code proc}: sent there over a link, the process started by the broker when it
     * is not running. Answers as Android does, at once: the component for a start, and for a
     * stop, the component when it is sent.
     */
    private static ComponentName startRemote(Context ctx, Intent intent, String name,
            String proc, boolean start) {
        final Intent sent = explicit(ctx, intent, name);
        return sendTo(proc, sent, start ? BinderLink.ROOT_START_SERVICE
                : BinderLink.ROOT_STOP_SERVICE, start ? "starting" : "stopping")
                ? sent.getComponent() : null;
    }

    /**
     * startActivity to {@code name}, an Activity of this app that runs in its process
     * {@code proc}: sent there, the process started by the broker when it is not running.
     * False when the process cannot be reached.
     */
    static boolean startActivityIn(Context ctx, Intent intent, String name, String proc,
            Caller caller) {
        return sendTo(proc, explicit(ctx, intent, name), BinderLink.ROOT_START_ACTIVITY,
                "starting the Activity", caller);
    }

    /**
     * startActivity to another app, whose Activity or only whose package {@code intent} names:
     * sent to that app, which finds the Activity by its filters where there is none named. The
     * broker starts the app when it is not running, and it opens its own window.
     * False when there is no such app; whether the Activity may be started is the other app's
     * to say ({@link #serveStartActivity}), and is logged here, as this has returned by then.
     */
    static boolean startActivityOf(Context ctx, Intent intent) {
        return startActivityOf(ctx, intent, null);
    }

    /** The same, for a result where {@code caller} is not null. */
    static boolean startActivityOf(Context ctx, Intent intent, Caller caller) {
        final String to = intent == null ? null : targetPackage(intent);
        if (to == null || appPackage(ctx).equals(to)) return false;
        return sendTo(to, new Intent(intent), BinderLink.ROOT_START_ACTIVITY,
                "starting the Activity", caller);
    }

    /**
     * The Activity in another process that waits for a result: where the result is sent, the
     * Activity's package, and its class.
     */
    static final class Caller {
        final IBinder resultTo;
        final String pkg, cls;
        boolean taken;  // an Activity here has it, and gives the result; main thread

        Caller(IBinder resultTo, String pkg, String cls) {
            this.resultTo = resultTo;
            this.pkg = pkg;
            this.cls = cls;
        }

        /** Sends the result. One that cannot be sent is RESULT_CANCELED. */
        void result(int code, Intent data) {
            if (send(code, data) || data == null) return;
            send(android.app.Activity.RESULT_CANCELED, null);
        }

        private boolean send(int code, Intent data) {
            final android.os.Parcel d = android.os.Parcel.obtain();
            try {
                d.writeInt(code);
                d.writeTypedObject(data, 0);
                return resultTo.transact(ResultTo.RESULT, d, null, IBinder.FLAG_ONEWAY);
            } catch (android.os.DeadObjectException e) {
                return true;  // the app that asked has ended
            } catch (android.os.RemoteException | RuntimeException e) {
                android.util.Log.w(TAG, "the result for " + pkg + " was not sent: " + e);
                return false;
            } finally {
                d.recycle();
            }
        }
    }

    /**
     * Takes the result of an Activity another process runs to the Activity here that asked for
     * it, once. It is RESULT_CANCELED when that process ends with none sent.
     */
    static final class ResultTo extends android.os.Binder implements IBinder.DeathRecipient {
        static final int RESULT = IBinder.FIRST_CALL_TRANSACTION;

        private final IBinder mActivity;
        private final int mRequest;
        private IBinder mFrom;
        private boolean mDone;

        ResultTo(IBinder activity, int request) {
            mActivity = activity;
            mRequest = request;
        }

        @Override
        protected boolean onTransact(int code, android.os.Parcel data, android.os.Parcel reply,
                int flags) throws android.os.RemoteException {
            if (code != RESULT) return super.onTransact(code, data, reply, flags);
            final int result = data.readInt();
            done(result, data.readTypedObject(Intent.CREATOR));
            return true;
        }

        /** {@code from}: an object of the process that runs the Activity. */
        void waitFor(IBinder from) {
            if (from == null) return;
            synchronized (this) {
                if (mDone) return;
                mFrom = from;
            }
            try {
                from.linkToDeath(this, 0);
            } catch (android.os.RemoteException e) {
                binderDied();
            }
        }

        @Override
        public void binderDied() {
            done(android.app.Activity.RESULT_CANCELED, null);
        }

        private void done(int result, Intent data) {
            final IBinder from;
            synchronized (this) {
                if (mDone) return;
                mDone = true;
                from = mFrom;
            }
            if (from != null) from.unlinkToDeath(this, 0);
            new android.os.Handler(android.os.Looper.getMainLooper()).post(
                    () -> HostBootstrap.resultFromElsewhere(mActivity, mRequest, result, data));
        }
    }

    // Given to a process that waits for a result from this one, which learns by it when this
    // one ends.
    private static final IBinder sAlive = new android.os.Binder();

    /**
     * Sends {@code sent} to the process {@code proc}, one of this app's or another app's main
     * one (its package), with the root call {@code code},
     * off this thread, as Android answers a start at once. False when the process cannot be
     * reached at all.
     */
    private static boolean sendTo(String proc, Intent sent, int code, String what) {
        return sendTo(proc, sent, code, what, null);
    }

    private static boolean sendTo(String proc, Intent sent, int code, String what,
            Caller caller) {
        final String name = sent.getComponent() != null ? sent.getComponent().getClassName()
                : String.valueOf(sent.getAction());
        final BinderLink.AppLink app = BinderLink.appLink(proc);
        if (app == null) {
            android.util.Log.w(TAG, "services: " + name + " runs in " + proc
                    + ", which cannot be reached");
            return false;
        }
        final Thread t = new Thread(() -> {
            final BinderLink link = app.starting() ? app.await() : app.link;
            if (link == null) {
                android.util.Log.w(TAG, "services: " + proc + " did not start; not " + what
                        + " " + name);
                if (caller != null) caller.result(android.app.Activity.RESULT_CANCELED, null);
                return;
            }
            android.os.Parcel d = android.os.Parcel.obtain();
            android.os.Parcel r = android.os.Parcel.obtain();
            int status = START_NONE;
            try {
                sent.writeToParcel(d, 0);
                if (caller != null) {
                    d.writeStrongBinder(caller.resultTo);
                    d.writeString(caller.pkg);
                    d.writeString(caller.cls);
                }
                if (link.rootCall(code, d, r)) status = r.readInt();
                if (status == START_OK && caller != null && caller.resultTo instanceof ResultTo)
                    ((ResultTo) caller.resultTo).waitFor(r.readStrongBinder());
                if (status != START_OK) android.util.Log.w(TAG, "services: " + proc
                        + " did not take " + what + " " + name
                        + (status == START_NOT_EXPORTED ? ": not exported to other apps"
                        : status == START_NOT_ASKED ? ": this app does not ask for "
                                + r.readString() : ""));
            } catch (android.os.RemoteException | RuntimeException e) {
                android.util.Log.w(TAG, "services: " + what + " " + name + " in " + proc
                        + " failed: " + e);
            } finally {
                d.recycle();
                r.recycle();
            }
            if (status != START_OK && caller != null)
                caller.result(android.app.Activity.RESULT_CANCELED, null);
        }, "a4l-start-" + proc);
        t.setDaemon(true);
        t.start();
        android.util.Log.i(TAG, "services: " + what + " " + name + " in " + proc);
        return true;
    }

    /**
     * ROOT_START_ACTIVITY: startActivity from another process of this app, or from another
     * app, for an Activity of this one. Another app may start only one that is exported and
     * whose permission, if it has one, it asks for, as ActivityManager checks. Launched on the
     * main thread; a run in the background opens a window for it. An Activity that waits for
     * the result comes after the Intent (Caller), and the reply then has an object of this
     * process's.
     */
    static void serveStartActivity(BinderLink link, android.os.Parcel data,
            android.os.Parcel reply) {
        final Intent intent = Intent.CREATOR.createFromParcel(data);
        final IBinder resultTo = data.dataAvail() > 0 ? data.readStrongBinder() : null;
        final String callerPkg = resultTo == null ? null : data.readString();
        final String callerCls = resultTo == null ? null : data.readString();
        final Context ctx = awaitApplication() ? HostBootstrap.sAppContext : null;
        // The extras are read with the app's classes, which hold its Parcelables.
        if (ctx != null) intent.setExtrasClassLoader(ctx.getClassLoader());
        final boolean sameApp = link.peerUid() == android.os.Process.myUid();
        HostBootstrap.DeclaredActivity d = null;
        ComponentName cmp = intent.getComponent();
        if (ctx != null && cmp == null && !sameApp
                && appPackage(ctx).equals(intent.getPackage())) {
            d = HostBootstrap.ownActivityForOthers(intent);
            if (d != null) {
                cmp = new ComponentName(appPackage(ctx), d.target != null ? d.target : d.name);
                intent.setComponent(cmp);
            }
        }
        if (ctx == null || cmp == null || !appPackage(ctx).equals(cmp.getPackageName())) {
            reply.writeInt(START_NONE);
            return;
        }
        final String name = cmp.getClassName();
        if (!sameApp) {
            if (d == null) d = HostBootstrap.sActivities.get(name);
            if (d == null || !d.enabled()) {
                reply.writeInt(START_NONE);
                return;
            }
            if (!d.exported) {
                android.util.Log.w(TAG, "services: " + name + " is not exported; uid "
                        + link.peerUid() + " may not start it");
                reply.writeInt(START_NOT_EXPORTED);
                return;
            }
            if (d.permission != null && !requests(link, d.permission)) {
                android.util.Log.w(TAG, "services: uid " + link.peerUid() + " does not ask for "
                        + d.permission + "; it may not start " + name);
                reply.writeInt(START_NOT_ASKED);
                reply.writeString(d.permission);
                return;
            }
        }
        // Another app is the one the broker says it is. This app's main process says which app
        // it passes one on for.
        final String peer = sameApp ? appPackage(ctx) : BinderLink.packageForUid(link.peerUid());
        final Caller caller = resultTo == null ? null
                : new Caller(resultTo, sameApp ? callerPkg : peer, callerCls);
        final String proc = HostBootstrap.otherProcess(name, appPackage(ctx));
        if (proc != null) {
            // One for another process of this app: another app's is passed on there. This
            // app's own processes know where it runs, and one sent on would go round.
            final boolean sent = !sameApp && startActivityIn(ctx, intent, name, proc, caller);
            reply.writeInt(sent ? START_OK : START_NONE);
            if (sent && caller != null) reply.writeStrongBinder(sAlive);
            return;
        }
        final String from = caller != null && caller.pkg != null ? caller.pkg : peer;
        new android.os.Handler(android.os.Looper.getMainLooper())
                .post(() -> HostBootstrap.startRoutedActivity(intent, !sameApp, from, caller));
        reply.writeInt(START_OK);
        if (caller != null) reply.writeStrongBinder(sAlive);
    }

    private static volatile long sLastAsked;

    /** When the app was last asked to show, by SystemClock.uptimeMillis; 0 if never. */
    static long lastAsked() {
        return sLastAsked;
    }

    /**
     * Show, from the broker ({@code a4l open}, the desktop entry an install wrote): an app
     * with no screen open starts the Activity a launcher starts, as when another app asks for
     * it, and a run in the background opens a window for it. With a link
     * ({@code a4l open --view=}) the Activity of this app that takes it is started with it,
     * whatever is open, as a browser hands a link to the app that claims it; a link the app
     * has no Activity for shows the app as none would. Logged by its scheme only: the rest
     * of a link can carry an id or a key. Not on the broker's reader thread, which the wait
     * for the Application would hold.
     */
    static void show(String link) {
        sLastAsked = android.os.SystemClock.uptimeMillis();
        final Thread t = new Thread(() -> {
            final Context ctx = awaitApplication() ? HostBootstrap.sAppContext : null;
            final String pkg = appPackage(ctx);
            final String name = ctx == null ? null : HostBootstrap.launcherActivityName();
            if (name == null) {
                android.util.Log.w(TAG, "services: asked to show, and the app has no"
                        + " Activity a launcher starts");
                return;
            }
            final Intent view = ctx == null || link == null || link.isEmpty()
                    ? null : viewIntent(ctx, pkg, link);
            if (view != null) {
                new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                    android.util.Log.i(TAG, "services: asked to open a "
                            + view.getData().getScheme() + " link: "
                            + view.getComponent().getClassName());
                    HostBootstrap.startRoutedActivity(view, true, null, null);
                });
                return;
            }
            final Intent intent = new Intent(Intent.ACTION_MAIN)
                    .addCategory(Intent.CATEGORY_LAUNCHER)
                    .setComponent(new ComponentName(pkg, name))
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            // As a launcher does it: an app with a screen open keeps the one it has.
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                final boolean open = !HostBootstrap.sTask.isEmpty();
                final boolean back = HostBootstrap.bringToFront();
                android.util.Log.i(TAG, "services: asked to show: "
                        + (back ? "it was in the back" : open ? "a screen is open" : name));
                if (!open) HostBootstrap.startRoutedActivity(intent, true, null, null);
            });
        }, "a4l-show");
        t.setDaemon(true);
        t.start();
    }

    // The VIEW Intent for a link, to the Activity of this app that claims it; null when
    // none does.
    private static Intent viewIntent(Context ctx, String pkg, String link) {
        try {
            final Intent i = new Intent(Intent.ACTION_VIEW, android.net.Uri.parse(link))
                    .addCategory(Intent.CATEGORY_DEFAULT)
                    .addCategory(Intent.CATEGORY_BROWSABLE)
                    .setPackage(pkg)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            final android.content.pm.ResolveInfo r =
                    ctx.getPackageManager().resolveActivity(i, 0);
            if (r == null || r.activityInfo == null || !pkg.equals(r.activityInfo.packageName)) {
                android.util.Log.w(TAG, "services: asked to open a " + i.getData().getScheme()
                        + " link, and the app has no Activity for it");
                return null;
            }
            return i.setComponent(new ComponentName(pkg, r.activityInfo.name));
        } catch (Throwable t) {
            android.util.Log.w(TAG, "services: asked to open a link: " + t);
            return null;
        }
    }

    /** ROOT_START_SERVICE: startService from another process of this app. */
    static void serveStart(BinderLink link, android.os.Parcel data, android.os.Parcel reply) {
        serveStartStop(link, data, reply, true);
    }

    /** ROOT_STOP_SERVICE: stopService from another process of this app. */
    static void serveStop(BinderLink link, android.os.Parcel data, android.os.Parcel reply) {
        serveStartStop(link, data, reply, false);
    }

    /**
     * startService or stopService from another process of this app, or from another app,
     * which may use only a Service exported to it whose permission, if it has one, it asks
     * for, as ActivityManager checks.
     */
    private static void serveStartStop(BinderLink link, android.os.Parcel data,
            android.os.Parcel reply, boolean start) {
        final Intent intent = Intent.CREATOR.createFromParcel(data);
        final Context ctx = awaitApplication() ? HostBootstrap.sAppContext : null;
        if (ctx != null) intent.setExtrasClassLoader(ctx.getClassLoader());
        final String name = ctx == null ? null : resolve(ctx, intent);
        // Only a Service of this process: one sent on would go round between processes.
        if (name == null || HostBootstrap.otherProcess(name, appPackage(ctx)) != null) {
            reply.writeInt(START_NONE);
            return;
        }
        // Another process of this app has its uid, and may use what is not exported.
        if (link.peerUid() != android.os.Process.myUid()) {
            final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
            if (d == null || !d.enabled() || !d.exportedToOthers()) {
                android.util.Log.w(TAG, "services: " + name + " is not exported; uid "
                        + link.peerUid() + " may not " + (start ? "start" : "stop") + " it");
                reply.writeInt(START_NOT_EXPORTED);
                return;
            }
            if (d.permission != null && !requests(link, d.permission)) {
                android.util.Log.w(TAG, "services: uid " + link.peerUid() + " does not ask for "
                        + d.permission + "; it may not " + (start ? "start " : "stop ") + name);
                reply.writeInt(START_NOT_ASKED);
                reply.writeString(d.permission);
                return;
            }
        }
        final Intent named = explicit(ctx, intent, name);
        final boolean ok = start ? start(ctx, named) != null : stop(ctx, named);
        reply.writeInt(ok ? START_OK : START_NONE);
        if (ok) reply.writeString(named.getComponent().flattenToString());
    }

    /**
     * startService ({@code start}) or stopService of another app's Service, sent to that app
     * over a link. With the app running, answers as ActivityManager does: the Service's
     * component, null when the app has no such Service, and SecurityException when this app
     * may not use it. An app that is not running is started by the broker and the intent sent
     * once it runs; the answer is then given at once, the intent's component, or the package
     * with no class where the intent names none, as the Service is known only once the app
     * runs, and a refusal is logged.
     */
    private static ComponentName startOtherApp(Intent intent, String pkg, boolean start) {
        final String what = start ? "start" : "stop";
        final BinderLink.AppLink app = BinderLink.appLink(pkg);
        if (app == null) {
            android.util.Log.w(TAG, "services: " + pkg + " is not running and cannot be started;"
                    + " cannot " + what + " " + intent);
            return null;
        }
        final Intent sent = new Intent(intent);
        if (!app.starting()) {
            final String[] answer = new String[1];
            final int status = sendStart(app.link, sent, start, answer);
            if (status == START_OK) {
                final ComponentName cn = ComponentName.unflattenFromString(
                        String.valueOf(answer[0]));
                return cn != null ? cn : new ComponentName(pkg, "");
            }
            if (status == START_NOT_EXPORTED)
                throw new SecurityException("Not allowed to " + what + " service " + intent
                        + ": not exported");
            if (status == START_NOT_ASKED)
                throw new SecurityException("Not allowed to " + what + " service " + intent
                        + " without permission " + answer[0]);
            return null;
        }
        android.util.Log.i(TAG, "services: " + pkg + " is starting; " + what + " " + intent
                + " when it runs");
        final Thread t = new Thread(() -> {
            final BinderLink link = app.await();
            final String[] answer = new String[1];
            final int status = link == null ? START_NONE : sendStart(link, sent, start, answer);
            if (status == START_OK) return;
            android.util.Log.w(TAG, "services: cannot " + what + " " + sent + ": "
                    + (link == null ? pkg + " did not start"
                            : status == START_NOT_EXPORTED ? "not exported to other apps"
                            : status == START_NOT_ASKED ? "this app does not ask for " + answer[0]
                            : "no such Service"));
        }, "a4l-start-" + pkg);
        t.setDaemon(true);
        t.start();
        return intent.getComponent() != null ? intent.getComponent() : new ComponentName(pkg, "");
    }

    /**
     * Sends a start or stop over {@code link}: the status, with the component when it is
     * START_OK and the permission when it is START_NOT_ASKED in {@code answer}.
     */
    private static int sendStart(BinderLink link, Intent intent, boolean start,
            String[] answer) {
        android.os.Parcel d = android.os.Parcel.obtain();
        android.os.Parcel r = android.os.Parcel.obtain();
        int status = START_NONE;
        try {
            intent.writeToParcel(d, 0);
            if (link.rootCall(start ? BinderLink.ROOT_START_SERVICE
                    : BinderLink.ROOT_STOP_SERVICE, d, r)) {
                status = r.readInt();
                if (status == START_OK || status == START_NOT_ASKED) answer[0] = r.readString();
            }
        } catch (android.os.RemoteException | RuntimeException e) {
            android.util.Log.w(TAG, "services: " + (start ? "starting " : "stopping ") + intent
                    + " failed: " + e);
        } finally {
            d.recycle();
            r.recycle();
        }
        return status;
    }

    // ── Another app's Services, over a Binder link ───────────────────────────────────────────

    // ROOT_BIND's answer.
    private static final int BIND_OK = 0, BIND_NONE = 1, BIND_NOT_EXPORTED = 2, BIND_DENIED = 3;
    // The Service is in another of the app's processes, whose name follows.
    private static final int BIND_ELSEWHERE = 4;
    // The call a serving app makes on a client's connection: string component, binder or null.
    private static final int CONNECTED = IBinder.FIRST_CALL_TRANSACTION;

    /** The package an intent is for: its component's, else the one it is set to, else null. */
    private static String targetPackage(Intent intent) {
        if (intent == null) return null;
        final ComponentName cn = intent.getComponent();
        return cn != null ? cn.getPackageName() : intent.getPackage();
    }

    /**
     * A client's binding to another app's Service: the object that app calls with what onBind
     * returned, as Android's ActivityManager calls an IServiceConnection.
     */
    private static final class RemoteConnection extends Binder {
        final ServiceConnection conn;
        final Executor executor;  // null: the main thread
        volatile BinderLink link;  // set as the bind is sent
        volatile boolean unbound;

        RemoteConnection(ServiceConnection conn, Executor executor) {
            this.conn = conn;
            this.executor = executor;
        }

        @Override
        protected boolean onTransact(int code, android.os.Parcel data, android.os.Parcel reply,
                int flags) {
            if (code != CONNECTED) return false;
            final ComponentName cn = ComponentName.unflattenFromString(
                    String.valueOf(data.readString()));
            final IBinder service = data.readStrongBinder();
            if (cn == null) return true;
            if (service != null) {
                try {
                    // That app ending ends the binding, as on Android.
                    service.linkToDeath(() -> deliver(() -> conn.onServiceDisconnected(cn)), 0);
                } catch (android.os.RemoteException e) {
                    deliver(() -> conn.onServiceDisconnected(cn));
                    return true;
                }
            }
            deliver(() -> {
                if (service != null) conn.onServiceConnected(cn, service);
                else conn.onNullBinding(cn);
            });
            return true;
        }

        private void deliver(Runnable r) {
            post(() -> {
                if (!unbound) r.run();
            });
        }

        // Where the connection's callbacks run, whether or not it is still bound.
        void post(Runnable r) {
            if (executor != null) executor.execute(r);
            else main().post(r);
        }
    }

    // Counted down once the app's Application has run onCreate. Another app's bind that comes
    // sooner, as one does when the app broker starts this app for it, waits for that, as
    // ActivityManager holds a bind until the process it starts has attached.
    private static final CountDownLatch sApplicationCreated = new CountDownLatch(1);

    static void applicationCreated() {
        sApplicationCreated.countDown();
    }

    static boolean awaitApplication() {
        try {
            return sApplicationCreated.await(30, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            return false;
        }
    }

    // The client's bindings to other apps' Services, by its ServiceConnection.
    private static final Map<ServiceConnection, RemoteConnection> sRemote = new HashMap<>();

    private static boolean bindRemote(Intent intent, String pkg, ServiceConnection conn,
            int flags, Executor executor) {
        final BinderLink.AppLink app = BinderLink.appLink(pkg);
        if (app == null) {
            android.util.Log.w(TAG, "services: " + pkg
                    + " is not running and cannot be started; cannot bind " + intent);
            return false;
        }
        final RemoteConnection rc = new RemoteConnection(conn, executor);
        synchronized (AppServices.class) {
            final RemoteConnection old = sRemote.put(conn, rc);
            if (old != null) old.unbound = true;
        }
        if (!app.starting()) {
            final String[] permission = new String[1];
            final int status = sendBind(rc, app.link, intent, flags, permission);
            if (status == BIND_OK) return true;
            if (status == BIND_ELSEWHERE) {
                // That process may have to start, so the rest is done as for an app that is.
                bindLater(rc, intent, pkg, conn, flags, () -> elsewhere(pkg, permission[0]));
                return true;
            }
            forgetRemote(conn, rc);
            // As ActivityManager answers: a Service another app may not use is a
            // SecurityException.
            if (status == BIND_NOT_EXPORTED)
                throw new SecurityException("Not allowed to bind to service " + intent);
            if (status == BIND_DENIED)
                throw new SecurityException("Not allowed to bind to service " + intent
                        + " without permission " + permission[0]);
            return false;
        }
        // The app broker starts the app. bindService returns at once, as on Android, and the
        // bind is sent when the app runs. What would have been refused at once is logged:
        // whether the app's Service exists and may be used is known only once it runs.
        android.util.Log.i(TAG, "services: " + pkg + " is starting; binding " + intent
                + " when it runs");
        bindLater(rc, intent, pkg, conn, flags, app::await);
        return true;
    }

    /**
     * The link to {@code process}, which {@code pkg} says has the Service, started if it is not
     * running; null if it cannot be, or is not a process of that app.
     */
    private static BinderLink elsewhere(String pkg, String process) {
        if (process == null || !process.startsWith(pkg + ":")) return null;
        final BinderLink.AppLink app = BinderLink.appLink(process);
        return app == null ? null : app.await();
    }

    /** Sends the bind from a thread of its own, over the link {@code to} waits for. */
    private static void bindLater(RemoteConnection rc, Intent intent, String pkg,
            ServiceConnection conn, int flags, java.util.function.Supplier<BinderLink> to) {
        final Thread t = new Thread(() -> {
            BinderLink link = to.get();
            final String[] permission = new String[1];
            int status = link == null ? BIND_NONE
                    : sendBind(rc, link, intent, flags, permission);
            if (status == BIND_ELSEWHERE) {
                link = elsewhere(pkg, permission[0]);
                status = link == null ? BIND_NONE
                        : sendBind(rc, link, intent, flags, permission);
            }
            if (status == BIND_OK) {
                if (rc.unbound) sendUnbind(rc);  // unbindService came while it started
                return;
            }
            // bindService said yes while the app was starting. A client that waits for the
            // connection is told it will not come, as Android tells one whose target ended:
            // a gRPC channel over the binding otherwise waits out its deadline.
            final ComponentName named = intent.getComponent() != null ? intent.getComponent()
                    : new ComponentName(pkg, "");
            final boolean waiting = !rc.unbound;  // not unbound meanwhile
            forgetRemote(conn, rc);
            if (waiting) rc.post(() -> conn.onBindingDied(named));
            android.util.Log.w(TAG, "services: cannot bind " + intent + ": "
                    + (link == null ? pkg + " did not start"
                            : status == BIND_NOT_EXPORTED ? "not exported to other apps"
                            : status == BIND_DENIED ? "this app does not ask for " + permission[0]
                            : "no such Service"));
        }, "a4l-bind-" + pkg);
        t.setDaemon(true);
        t.start();
    }

    /** Sends the bind over {@code link}; the status, and the permission or process with it. */
    private static int sendBind(RemoteConnection rc, BinderLink link, Intent intent, int flags,
            String[] permission) {
        rc.link = link;
        android.os.Parcel d = android.os.Parcel.obtain();
        android.os.Parcel r = android.os.Parcel.obtain();
        int status = BIND_NONE;
        try {
            intent.writeToParcel(d, 0);
            d.writeInt(flags);
            d.writeStrongBinder(rc);
            if (link.rootCall(BinderLink.ROOT_BIND, d, r)) {
                status = r.readInt();
                if (status == BIND_DENIED || status == BIND_ELSEWHERE)
                    permission[0] = r.readString();
            }
        } catch (android.os.RemoteException | RuntimeException e) {
            android.util.Log.w(TAG, "services: binding " + intent + " failed: " + e);
        } finally {
            d.recycle();
            r.recycle();
        }
        return status;
    }

    private static void forgetRemote(ServiceConnection conn, RemoteConnection rc) {
        synchronized (AppServices.class) {
            sRemote.remove(conn, rc);
        }
        rc.unbound = true;
    }

    /** False when {@code conn} is not bound to another app's Service. */
    private static boolean unbindRemote(ServiceConnection conn) {
        final RemoteConnection rc;
        synchronized (AppServices.class) {
            rc = sRemote.remove(conn);
        }
        if (rc == null) return false;
        rc.unbound = true;
        // While the app starts there is no link yet: the bind, once sent, is undone then.
        if (rc.link != null) sendUnbind(rc);
        return true;
    }

    private static void sendUnbind(RemoteConnection rc) {
        android.os.Parcel d = android.os.Parcel.obtain();
        android.os.Parcel r = android.os.Parcel.obtain();
        try {
            d.writeStrongBinder(rc);
            rc.link.rootCall(BinderLink.ROOT_UNBIND, d, r);
        } catch (android.os.RemoteException e) {
            // that app has ended; its bindings with it
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    /** A binding another app made to one of this app's Services, as this app's own. */
    private static final class ServedConnection implements ServiceConnection {
        final IBinder client;  // the client's RemoteConnection

        ServedConnection(IBinder client) {
            this.client = client;
        }

        @Override public void onServiceConnected(ComponentName cn, IBinder service) {
            send(cn, service);
        }

        @Override public void onNullBinding(ComponentName cn) {
            send(cn, null);
        }

        @Override public void onServiceDisconnected(ComponentName cn) {}

        private void send(ComponentName cn, IBinder service) {
            android.os.Parcel d = android.os.Parcel.obtain();
            try {
                d.writeString(cn.flattenToString());
                d.writeStrongBinder(service);
                client.transact(CONNECTED, d, null, IBinder.FLAG_ONEWAY);
            } catch (android.os.RemoteException | RuntimeException e) {
                android.util.Log.w(TAG, "services: cannot answer a binding to " + cn + ": " + e);
            } finally {
                d.recycle();
            }
        }
    }

    /**
     * The Service that keeps a background app from ending, or null: one in the foreground, or
     * one another process has bound. A started one alone does not, as on Android, where it is
     * stopped about a minute after its app went to the back.
     */
    static synchronized String keeping() {
        for (Record r : sRecords.values()) {
            if (r.service == null) continue;
            if (r.foreground) return r.name + " is in the foreground";
            for (ServedConnection sc : sServed.values()) {
                if (r.conns.containsKey(sc)) return r.name + " is bound";
            }
        }
        return null;
    }

    // Other apps' bindings to this app's Services, by the client's connection object.
    private static final Map<IBinder, ServedConnection> sServed = new HashMap<>();

    /**
     * ROOT_BIND, on a link thread with the client as the calling identity: binds one of this
     * app's Services for the app on the other side. False when the call did not parse.
     */
    static boolean serveBind(BinderLink link, android.os.Parcel data, android.os.Parcel reply) {
        final Intent intent = Intent.CREATOR.createFromParcel(data);
        final int flags = data.readInt();
        final IBinder client = data.readStrongBinder();
        if (client == null) return false;
        if (!awaitApplication()) {
            android.util.Log.w(TAG, "services: the Application was not made in 30 s; cannot bind "
                    + intent);
            reply.writeInt(BIND_NONE);
            return true;
        }
        final Context ctx = HostBootstrap.sAppContext;
        // The extras are read with the app's classes, which hold its Parcelables.
        if (ctx != null) intent.setExtrasClassLoader(ctx.getClassLoader());
        final String name = ctx == null ? null : resolve(ctx, intent);
        if (name == null) {
            reply.writeInt(BIND_NONE);
            return true;
        }
        final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
        // Another process of this app has its uid, and may bind what is not exported.
        final boolean sameApp = link.peerUid() == android.os.Process.myUid();
        if (d == null || !d.enabled() || (!sameApp && !d.exportedToOthers())) {
            android.util.Log.w(TAG, "services: " + name + " is not exported; uid "
                    + Binder.getCallingUid() + " may not bind it");
            reply.writeInt(BIND_NOT_EXPORTED);
            return true;
        }
        if (!sameApp && d.permission != null && !requests(link, d.permission)) {
            android.util.Log.w(TAG, "services: uid " + Binder.getCallingUid() + " does not ask for "
                    + d.permission + "; it may not bind " + name);
            reply.writeInt(BIND_DENIED);
            reply.writeString(d.permission);
            return true;
        }
        // Not a Service of this process. Another app is told where it is, by the main process
        // only, so a bind does not go round; this app's own processes know.
        final String pkg = appPackage(ctx);
        final String proc = HostBootstrap.otherProcess(name, pkg);
        if (proc != null) {
            final boolean tell = !sameApp && pkg.equals(HostBootstrap.processName(pkg));
            reply.writeInt(tell ? BIND_ELSEWHERE : BIND_NONE);
            if (tell) reply.writeString(proc);
            return true;
        }
        final ServedConnection sc = new ServedConnection(client);
        synchronized (AppServices.class) {
            sServed.put(client, sc);
        }
        try {
            // The client ending ends its binding.
            client.linkToDeath(() -> serveUnbind(client), 0);
        } catch (android.os.RemoteException e) {
            synchronized (AppServices.class) {
                sServed.remove(client);
            }
            reply.writeInt(BIND_NONE);
            return true;
        }
        bind(ctx, intent, sc, flags, null);
        reply.writeInt(BIND_OK);
        return true;
    }

    /** ROOT_UNBIND, or a client that ended: unbinds what serveBind bound for it. */
    static void serveUnbind(IBinder client) {
        final ServedConnection sc;
        synchronized (AppServices.class) {
            sc = client == null ? null : sServed.remove(client);
        }
        if (sc != null) unbind(sc);
    }

    /**
     * Whether the app on the other side of {@code link} asks for {@code permission} in its
     * manifest. Android grants a normal permission so; a4l grants every permission an app asks
     * for (ADR-0003) and does not tell protection levels apart, so a signature permission is
     * granted the same way. Which of these to hold back is for later.
     */
    static boolean requests(BinderLink link, String permission) {
        android.os.Parcel d = android.os.Parcel.obtain();
        android.os.Parcel r = android.os.Parcel.obtain();
        try {
            d.writeString(permission);
            return link.rootCall(BinderLink.ROOT_REQUESTS, d, r) && r.readInt() == 1;
        } catch (android.os.RemoteException e) {
            return false;
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    // ── Lifecycle, on the main thread ────────────────────────────────────────────────────────

    private static boolean ensureCreated(Context ctx, Record r) {
        synchronized (AppServices.class) {
            if (r.service != null) return true;
            if (r.failed) return false;
        }
        Service s;
        try {
            ctx = SplitLoaders.context(HostBootstrap.sAppContext, r.name, ctx);
            s = (Service) ctx.getClassLoader().loadClass(r.name).getDeclaredConstructor()
                    .newInstance();
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object thread = at.getMethod("currentActivityThread").invoke(null);
            java.lang.reflect.Method attach = Service.class.getDeclaredMethod("attach",
                    Context.class, at, String.class, IBinder.class, android.app.Application.class,
                    Object.class);
            attach.setAccessible(true);
            attach.invoke(s, ctx, thread, r.name, r.token, HostBootstrap.sApplication,
                    activityManager(ctx));
            s.onCreate();
        } catch (Throwable t) {
            if (t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null)
                t = t.getCause();
            android.util.Log.e(TAG, "services: cannot create " + r.name, t);
            synchronized (AppServices.class) {
                r.failed = true;
            }
            return false;
        }
        android.util.Log.i(TAG, "services: " + r.name + " created");
        List<Connection> waiting = new ArrayList<>();
        synchronized (AppServices.class) {
            r.service = s;
            for (Connection c : r.conns.values()) {
                if (!c.connected) waiting.add(c);
            }
        }
        // Bindings made without BIND_AUTO_CREATE connect once the Service exists.
        for (Connection c : waiting) connect(ctx, r, c);
        return true;
    }

    private static void connect(Context ctx, Record r, Connection c) {
        boolean create;
        synchronized (AppServices.class) {
            if (r.conns.get(c.conn) != c || c.connected) return;  // unbound or replaced
            create = r.service == null && (c.autoCreate || r.started);
        }
        if (create && !ensureCreated(ctx, r)) return;
        IBinder binder;
        boolean callBind;
        boolean callRebind;
        final Binding bd;
        synchronized (AppServices.class) {
            if (r.service == null || r.conns.get(c.conn) != c || c.connected) return;
            final Intent.FilterComparison k = key(c.intent);
            Binding b = r.bindings.get(k);
            if (b == null) {
                b = new Binding(c.intent);
                r.bindings.put(k, b);
            }
            bd = b;
            callBind = !bd.bound;
            callRebind = bd.bound && bd.unbound && bd.rebind;
            bd.unbound = false;
        }
        try {
            if (callBind) {
                binder = r.service.onBind(bd.intent);
                synchronized (AppServices.class) {
                    bd.binder = binder;
                    bd.bound = true;
                }
            } else if (callRebind) {
                r.service.onRebind(c.intent);
            }
        } catch (Throwable t) {
            android.util.Log.e(TAG, "services: " + r.name + ".onBind threw", t);
            return;
        }
        synchronized (AppServices.class) {
            c.connected = true;
            binder = bd.binder;
        }
        final IBinder b = binder;
        final ComponentName cn = r.component;
        final Runnable deliver = () -> {
            if (b != null) c.conn.onServiceConnected(cn, b);
            else c.conn.onNullBinding(cn);
        };
        if (c.executor != null) c.executor.execute(deliver);
        else deliver.run();
    }

    private static void maybeDestroy(Record r) {
        Service s;
        int fg;
        final List<Binding> unbindFirst = new ArrayList<>();
        synchronized (AppServices.class) {
            if (r.started || r.service == null) return;
            for (Connection c : r.conns.values()) {
                if (c.autoCreate) return;
            }
            s = r.service;
            fg = r.foregroundId;
            // A binding whose connections have all gone but whose onUnbind has not run yet
            // (an unbind queued behind this one) gets it now, before onDestroy, as on Android.
            for (Binding bd : r.bindings.values()) {
                if (!bd.bound || bd.unbound) continue;
                boolean held = false;
                for (Connection c : r.conns.values()) {
                    if (key(bd.intent).equals(key(c.intent))) held = true;
                }
                if (!held) unbindFirst.add(bd);
            }
            // Cleared at once: a second check queued behind this one (an unbind and a stop
            // together) finds nothing to destroy.
            r.service = null;
            if (r.conns.isEmpty()) {
                sRecords.remove(r.name);
            } else {
                // Bindings made without BIND_AUTO_CREATE stay, and connect again if the
                // Service is started again.
                r.bindings.clear();
                r.foregroundId = 0;
                r.foreground = false;
                for (Connection c : r.conns.values()) c.connected = false;
            }
        }
        for (Binding bd : unbindFirst) {
            try {
                s.onUnbind(bd.intent);
            } catch (Throwable t) {
                android.util.Log.e(TAG, "services: " + r.name + ".onUnbind threw", t);
            }
        }
        android.util.Log.i(TAG, "services: " + r.name + " destroyed");
        try {
            s.onDestroy();
        } catch (Throwable t) {
            android.util.Log.e(TAG, "services: " + r.name + ".onDestroy threw", t);
        }
        if (fg != 0) cancelNotification(s, fg);
        HostBootstrap.serviceStopped();
    }

    // ── The Service's ActivityManager: stopSelf and startForeground ──────────────────────────

    private static Object activityManager(final Context ctx) throws Exception {
        final Class<?> iam = Class.forName("android.app.IActivityManager");
        return java.lang.reflect.Proxy.newProxyInstance(iam.getClassLoader(), new Class<?>[]{iam},
                (p, m, a) -> {
                    final String mn = m.getName();
                    if ("stopServiceToken".equals(mn) && a != null && a.length >= 3)
                        return stopByToken((IBinder) a[1], (Integer) a[2]);
                    if ("setServiceForeground".equals(mn) && a != null)
                        setForeground(ctx, (IBinder) a[1], a);
                    final Class<?> rt = m.getReturnType();
                    if (rt == boolean.class) return false;
                    if (rt == int.class) return 0;
                    if (rt == long.class) return 0L;
                    return null;
                });
    }

    private static Record byToken(IBinder token) {
        for (Record r : sRecords.values()) {
            if (r.token == token) return r;
        }
        return null;
    }

    /** Service.stopSelf(startId): stops unless a later start has come in; -1 stops anyway. */
    private static boolean stopByToken(IBinder token, int startId) {
        final Record r;
        synchronized (AppServices.class) {
            r = byToken(token);
            if (r == null || !r.started) return false;
            if (startId >= 0 && startId != r.lastStartId) return false;
            r.started = false;
        }
        main().post(() -> maybeDestroy(r));
        return true;
    }

    /**
     * setServiceForeground(component, token, id, notification, flags, type): shows the
     * notification, as Android does for a foreground Service, through a4l's notification bridge.
     * stopForeground(REMOVE) takes it down.
     */
    private static void setForeground(Context ctx, IBinder token, Object[] a) {
        int id = 0;
        Notification n = null;
        int flags = 0;
        if (a.length >= 5) {
            if (a[2] instanceof Integer) id = (Integer) a[2];
            if (a[3] instanceof Notification) n = (Notification) a[3];
            if (a[4] instanceof Integer) flags = (Integer) a[4];
        }
        int cancel = 0;
        synchronized (AppServices.class) {
            Record r = byToken(token);
            if (r == null) return;
            if (n != null && id != 0) {
                r.foregroundId = id;
            } else if ((flags & Service.STOP_FOREGROUND_REMOVE) != 0) {
                cancel = r.foregroundId;
                r.foregroundId = 0;
            }
            r.foreground = n != null && id != 0;
        }
        NotificationManager nm = ctx.getSystemService(NotificationManager.class);
        if (nm == null) return;
        try {
            if (n != null && id != 0) nm.notify(id, n);
            else if (cancel != 0) nm.cancel(cancel);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "services: foreground notification: " + t);
        }
    }

    /** The notification ids of the Services that are in the foreground. */
    static java.util.Set<Integer> foregroundIds() {
        final java.util.Set<Integer> ids = new java.util.HashSet<>();
        synchronized (AppServices.class) {
            for (Record r : sRecords.values()) if (r.foreground) ids.add(r.foregroundId);
        }
        return ids;
    }

    private static void cancelNotification(Context ctx, int id) {
        try {
            NotificationManager nm = ctx.getSystemService(NotificationManager.class);
            if (nm != null) nm.cancel(id);
        } catch (Throwable ignored) {
        }
    }
}
