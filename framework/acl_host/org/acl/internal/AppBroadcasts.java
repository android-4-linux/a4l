// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code (#155); Context.sendBroadcast/sendOrderedBroadcast and
// BroadcastReceiver.PendingResult as the Android SDK documents them, and
// IActivityManager.finishReceiver as AOSP's frameworks/base declares it (Apache-2.0).
// No GPL-3.0 sources.
package org.acl.internal;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/**
 * Broadcasts between apps. A broadcast an app sends to another app's package (by the
 * intent's package or component) goes to that app over a Binder link, which the broker makes,
 * starting the app if it is not running. There the receivers that take it run, those its
 * manifest declares and those it registered at run time, as ActivityManager runs them:
 *
 * <ul>
 *   <li>only a receiver that is exported to other apps: a manifest receiver that is enabled
 *       and exported, or one registered without RECEIVER_NOT_EXPORTED; and, where it names a
 *       permission, only for a sender that asks for that permission;
 *   <li>where the sender names a permission, only if this app asks for it;
 *   <li>none for a protected broadcast (framework-res's {@code <protected-broadcast>}), which
 *       only the system may send;
 *   <li>a registered receiver on the Handler it was registered with, a manifest one on the
 *       main thread;
 *   <li>an ordered broadcast one receiver at a time, highest priority first and registered
 *       receivers before manifest ones of the same priority, each getting the result the one
 *       before left, and stopping where one aborts; the result goes back to the sender, whose
 *       own final receiver, if it named one, gets it.
 * </ul>
 *
 * <p>A receiver may go on with goAsync: the next one waits for its finish, for up to ten
 * seconds, ActivityManager's limit for a foreground broadcast.
 */
final class AppBroadcasts {
    private AppBroadcasts() {}

    private static final String TAG = "acl.broadcast";
    private static final long RECEIVER_TIMEOUT_MS = 10_000;

    /** The package another app's broadcast is for, or null for one to this app or to none. */
    static String otherApp(Intent intent) {
        final Context c = HostBootstrap.sAppContext;
        if (intent == null || c == null) return null;
        final String target = intent.getComponent() != null
                ? intent.getComponent().getPackageName() : intent.getPackage();
        return target != null && !target.equals(c.getPackageName()) ? target : null;
    }

    /**
     * Sends {@code intent} to the app it names, from a thread of its own; the sender does not
     * wait, as on Android. For an ordered one, {@code last} (if any) then gets the result on
     * {@code scheduler}, or on the main thread.
     */
    static void send(final Context ctx, Intent intent, final boolean ordered, final String perm,
            final BroadcastReceiver last, final Handler scheduler, final int code,
            final String data, final Bundle extras) {
        final String pkg = otherApp(intent);
        if (pkg == null) return;
        final Intent sent = new Intent(intent);
        final Thread t = new Thread(() -> {
            int resultCode = code;
            String resultData = data;
            Bundle resultExtras = extras;
            int count = 0;
            final BinderLink.AppLink app = BinderLink.appLink(pkg);
            final BinderLink link = app == null ? null : app.starting() ? app.await() : app.link;
            if (link == null) {
                android.util.Log.w(TAG, sent.getAction() + ": " + pkg
                        + " is not running and cannot be started");
            } else {
                final Parcel d = Parcel.obtain();
                final Parcel r = Parcel.obtain();
                try {
                    sent.writeToParcel(d, 0);
                    d.writeInt(ordered ? 1 : 0);
                    d.writeString(perm);
                    d.writeInt(code);
                    d.writeString(data);
                    d.writeBundle(extras);
                    if (link.rootCall(BinderLink.ROOT_APP_BROADCAST, d, r)) {
                        count = r.readInt();
                        if (ordered) {
                            resultCode = r.readInt();
                            resultData = r.readString();
                            resultExtras = r.readBundle(ctx.getClassLoader());
                        }
                    }
                } catch (android.os.RemoteException | RuntimeException e) {
                    android.util.Log.w(TAG, sent.getAction() + " to " + pkg + ": " + e);
                } finally {
                    d.recycle();
                    r.recycle();
                }
            }
            android.util.Log.i(TAG, (ordered ? "ordered " : "") + sent.getAction() + " to "
                    + pkg + " -> " + count + " receiver(s)");
            if (ordered && last != null) {
                final int c = resultCode;
                final String s = resultData;
                final Bundle b = resultExtras;
                final Handler h = scheduler != null ? scheduler
                        : new Handler(Looper.getMainLooper());
                h.post(() -> finalReceiver(ctx, last, sent, c, s, b));
            }
        }, "a4l-broadcast-" + pkg);
        t.setDaemon(true);
        t.start();
    }

    private static void finalReceiver(Context ctx, BroadcastReceiver last, Intent intent,
            int code, String data, Bundle extras) {
        final BroadcastReceiver.PendingResult pr = new BroadcastReceiver.PendingResult(code,
                data, extras, BroadcastReceiver.PendingResult.TYPE_REGISTERED,
                true /*ordered*/, false /*sticky*/, null, 0, intent.getFlags());
        last.setPendingResult(pr);
        try {
            last.onReceive(ctx, intent);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "the final receiver of " + intent.getAction() + " threw: "
                    + t);
        } finally {
            if (last.getPendingResult() == pr) last.setPendingResult(null);
        }
    }

    /** One receiver's run, done when its PendingResult is finished. */
    private static final class Run {
        final CountDownLatch done = new CountDownLatch(1);
        volatile int code;
        volatile String data;
        volatile Bundle extras;
        volatile boolean abort;
    }

    // By the token of each receiver's PendingResult, while it runs.
    private static final Map<IBinder, Run> sRuns = new ConcurrentHashMap<>();

    /**
     * IActivityManager.finishReceiver, which PendingResult.finish calls: a receiver's result.
     * Returns false for a token that is not one of these runs.
     */
    static boolean finished(Object who, Object code, Object data, Object extras, Object abort) {
        final Run run = who instanceof IBinder ? sRuns.get(who) : null;
        if (run == null) return false;
        run.code = code instanceof Integer ? (Integer) code : 0;
        run.data = (String) data;
        run.extras = (Bundle) extras;
        run.abort = Boolean.TRUE.equals(abort);
        run.done.countDown();
        return true;
    }

    /** ROOT_APP_BROADCAST: another app's broadcast to this one, run here. */
    static void serve(BinderLink link, Parcel data, Parcel reply) {
        final Intent intent = Intent.CREATOR.createFromParcel(data);
        final boolean ordered = data.readInt() != 0;
        final String perm = data.readString();
        int code = data.readInt();
        String rdata = data.readString();
        final Context ctx = AppServices.awaitApplication() ? HostBootstrap.sAppContext : null;
        Bundle extras = data.readBundle(ctx != null ? ctx.getClassLoader() : null);
        final List<Object> targets = new ArrayList<>();
        if (ctx != null) {
            intent.setExtrasClassLoader(ctx.getClassLoader());
            if (Permissions.isProtectedBroadcast(intent.getAction())) {
                android.util.Log.w(TAG, "uid " + link.peerUid() + " sent " + intent.getAction()
                        + ", which only the system may send; refused");
            } else if (perm != null && !asks(perm)) {
                android.util.Log.w(TAG, intent.getAction() + " from uid " + link.peerUid()
                        + " needs " + perm + ", which this app does not ask for");
            } else {
                targets.addAll(receivers(link, intent));
            }
        }
        android.util.Log.i(TAG, "from uid " + link.peerUid() + ": " + (ordered ? "ordered " : "")
                + intent.getAction() + " -> " + targets.size() + " receiver(s)");
        if (!ordered) {
            for (Object target : targets) post(target, intent, code, null, null, false, null);
            reply.writeInt(targets.size());
            return;
        }
        for (Object target : targets) {
            final Run run = new Run();
            final IBinder token = new android.os.Binder();
            sRuns.put(token, run);
            post(target, intent, code, rdata, extras, true, token);
            boolean finished = false;
            try {
                finished = run.done.await(RECEIVER_TIMEOUT_MS, TimeUnit.MILLISECONDS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            sRuns.remove(token);
            if (!finished) {
                android.util.Log.w(TAG, name(target) + " did not finish " + intent.getAction()
                        + " in " + RECEIVER_TIMEOUT_MS + " ms; going on");
                continue;
            }
            code = run.code;
            rdata = run.data;
            extras = run.extras;
            if (run.abort) break;
        }
        reply.writeInt(targets.size());
        reply.writeInt(code);
        reply.writeString(rdata);
        reply.writeBundle(extras);
    }

    /**
     * The receivers here that take {@code intent} from the app at the other end of
     * {@code link}, in the order Android runs an ordered broadcast: highest priority first,
     * and at the same priority those registered at run time before those of the manifest.
     * Each is a manifest receiver's class name, or a registry entry of AppContext's.
     */
    private static List<Object> receivers(BinderLink link, Intent intent) {
        final List<Integer> mp = new ArrayList<>();
        final List<String> declared = ManifestReceivers.receiversFor(intent, mp);
        final List<String> manifest = new ArrayList<>();
        final List<Integer> manifestPrio = new ArrayList<>();
        for (int k = 0; k < declared.size(); k++) {
            final String name = declared.get(k);
            final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
            if (d == null || !d.exportedToOthers()) continue;
            if (d.permission != null && !AppServices.requests(link, d.permission)) {
                android.util.Log.w(TAG, "uid " + link.peerUid() + " does not ask for "
                        + d.permission + "; " + name + " does not get " + intent.getAction());
                continue;
            }
            manifest.add(name);
            manifestPrio.add(mp.get(k));
        }
        final List<Object[]> registered = new ArrayList<>();
        for (Object[] e : HostBootstrap.AppContext.registeredForOtherApp(intent)) {
            final String need = (String) e[3];
            if (need != null && !AppServices.requests(link, need)) {
                android.util.Log.w(TAG, "uid " + link.peerUid() + " does not ask for " + need
                        + "; a receiver registered for it does not get " + intent.getAction());
                continue;
            }
            // Stable: equal priorities keep the order they were registered in.
            int at = registered.size();
            while (at > 0 && priority(registered.get(at - 1)) < priority(e)) at--;
            registered.add(at, e);
        }
        final List<Object> out = new ArrayList<>();
        int m = 0;
        for (Object[] e : registered) {
            while (m < manifest.size() && manifestPrio.get(m) > priority(e)) {
                out.add(manifest.get(m++));
            }
            out.add(e);
        }
        while (m < manifest.size()) out.add(manifest.get(m++));
        return out;
    }

    private static int priority(Object[] registered) {
        return ((android.content.IntentFilter) registered[1]).getPriority();
    }

    private static String name(Object target) {
        return target instanceof String ? (String) target
                : ((Object[]) target)[0].getClass().getName();
    }

    /**
     * Runs one receiver: a manifest receiver on the main thread, a registered one on the
     * Handler it was registered with, or the main thread. For an ordered broadcast its result
     * then comes to {@code token}'s run, at once where the receiver could not be run.
     */
    private static void post(Object target, Intent intent, int code, String data,
            Bundle extras, boolean ordered, IBinder token) {
        final IBinder t = token != null ? token : new android.os.Binder();
        if (target instanceof String) {
            new Handler(Looper.getMainLooper()).post(() -> {
                if (!run((String) target, intent, code, data, extras, ordered, t) && ordered)
                    finished(t, code, data, extras, false);
            });
            return;
        }
        final Object[] e = (Object[]) target;
        final Handler h = e[4] != null ? (Handler) e[4] : new Handler(Looper.getMainLooper());
        final boolean posted = h.post(() -> {
            final BroadcastReceiver r = (BroadcastReceiver) e[0];
            final BroadcastReceiver.PendingResult pr = new BroadcastReceiver.PendingResult(code,
                    data, extras, BroadcastReceiver.PendingResult.TYPE_REGISTERED, ordered,
                    false /*sticky*/, t, 0, intent.getFlags());
            final Intent sent = new Intent(intent);
            r.setPendingResult(pr);
            try {
                r.onReceive((Context) e[2], sent);
            } catch (Throwable x) {
                android.util.Log.e(TAG, r.getClass().getName() + ".onReceive threw", x);
            }
            // Not taken with goAsync: finished now, as Android's receiver dispatcher does.
            if (r.getPendingResult() == pr) {
                r.setPendingResult(null);
                if (ordered) pr.finish();
            }
        });
        // Its Handler's thread has ended: the receiver cannot run, and the next one need not
        // wait for it.
        if (!posted && ordered) finished(t, code, data, extras, false);
    }

    /**
     * Runs one manifest receiver on this (the main) thread with a PendingResult for
     * {@code token}, finishing it when the receiver did not take it with goAsync. False when
     * the receiver could not be made.
     */
    private static boolean run(String name, Intent intent, int code, String data,
            Bundle extras, boolean ordered, IBinder token) {
        final BroadcastReceiver.PendingResult pr = new BroadcastReceiver.PendingResult(code,
                data, extras, BroadcastReceiver.PendingResult.TYPE_COMPONENT, ordered,
                false /*sticky*/, token, 0, intent.getFlags());
        final Boolean taken = ManifestReceivers.run(name, intent, pr);
        if (taken == null) return false;
        if (!taken) pr.finish();
        return true;
    }

    private static boolean asks(String permission) {
        for (String p : HostBootstrap.AppPackageManager.requestedPermissions())
            if (permission.equals(p)) return true;
        return false;
    }
}
