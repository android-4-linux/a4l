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
 * starting the app if it is not running. There the receivers its manifest declares that take
 * it run, as ActivityManager runs them:
 *
 * <ul>
 *   <li>only a receiver that is enabled and exported to other apps, and, where it names a
 *       permission, only for a sender that asks for that permission;
 *   <li>where the sender names a permission, only if this app asks for it;
 *   <li>an ordered broadcast one receiver at a time, highest priority first, each getting the
 *       result the one before left, and stopping where one aborts; the result goes back to
 *       the sender, whose own final receiver, if it named one, gets it.
 * </ul>
 *
 * <p>A receiver may go on with goAsync: the next one waits for its finish, for up to ten
 * seconds, ActivityManager's limit for a foreground broadcast. Receivers another app
 * registered at run time are not reached this way.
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
        final List<String> names = new ArrayList<>();
        if (ctx != null) {
            intent.setExtrasClassLoader(ctx.getClassLoader());
            if (perm != null && !asks(perm)) {
                android.util.Log.w(TAG, intent.getAction() + " from uid " + link.peerUid()
                        + " needs " + perm + ", which this app does not ask for");
            } else {
                for (String name : ManifestReceivers.receiversFor(intent)) {
                    final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
                    if (d == null || !d.exportedToOthers()) continue;
                    if (d.permission != null && !AppServices.requests(link, d.permission)) {
                        android.util.Log.w(TAG, "uid " + link.peerUid() + " does not ask for "
                                + d.permission + "; " + name + " does not get "
                                + intent.getAction());
                        continue;
                    }
                    names.add(name);
                }
            }
        }
        android.util.Log.i(TAG, "from uid " + link.peerUid() + ": " + (ordered ? "ordered " : "")
                + intent.getAction() + " -> " + names.size() + " manifest receiver(s)");
        final Handler main = new Handler(Looper.getMainLooper());
        if (!ordered) {
            for (String name : names) {
                main.post(() -> run(name, intent, 0, null, null, false));
            }
            reply.writeInt(names.size());
            return;
        }
        for (String name : names) {
            final Run run = new Run();
            final IBinder token = new android.os.Binder();
            sRuns.put(token, run);
            final int c = code;
            final String s = rdata;
            final Bundle b = extras;
            main.post(() -> {
                if (!run(name, intent, c, s, b, true, token)) finished(token, c, s, b, false);
            });
            boolean finished = false;
            try {
                finished = run.done.await(RECEIVER_TIMEOUT_MS, TimeUnit.MILLISECONDS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            sRuns.remove(token);
            if (!finished) {
                android.util.Log.w(TAG, name + " did not finish " + intent.getAction() + " in "
                        + RECEIVER_TIMEOUT_MS + " ms; going on");
                continue;
            }
            code = run.code;
            rdata = run.data;
            extras = run.extras;
            if (run.abort) break;
        }
        reply.writeInt(names.size());
        reply.writeInt(code);
        reply.writeString(rdata);
        reply.writeBundle(extras);
    }

    private static void run(String name, Intent intent, int code, String data, Bundle extras,
            boolean ordered) {
        run(name, intent, code, data, extras, ordered, new android.os.Binder());
    }

    /**
     * Runs one receiver on this (the main) thread with a PendingResult for {@code token},
     * finishing it when the receiver did not take it with goAsync. False when the receiver
     * could not be made.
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
