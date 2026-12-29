// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l notification seam. The INotificationManager translation (see
// HostBootstrap) calls post/cancel here, backed by svc/notify → the host
// org.freedesktop.Notifications daemon. No GPL-3.0 sources.
package org.acl.internal;

import android.app.Notification;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.Icon;
import android.os.Handler;
import android.os.Looper;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

// Bridges android.app.NotificationManager (via the seeded INotificationManager) to the host
// notification daemon. A notification goes out with its title, text, large icon and actions;
// the daemon's ActionInvoked and NotificationClosed come back on the D-Bus signal thread and
// send the notification's PendingIntents on the main thread.
public final class NotifyBridge {
    private NotifyBridge() {}

    // Post or replace (replacesId != 0) a host notification; returns the server id. actions is
    // key, label, key, label. rgba is w*h*4 bytes, not premultiplied, or null.
    static native long nNotify(String app, int replacesId, String summary, String body,
            String[] actions, byte[] rgba, int w, int h, boolean resident,
            boolean quiet);
    static native void nClose(long id);

    // The longest edge of the image sent. The pixels travel in the Notify message; the native
    // side refuses more than 512.
    static final int MAX_IMAGE_EDGE = 256;
    // The key the daemon sends for a click on the notification itself.
    private static final String DEFAULT_ACTION = "default";

    private static final class Posted {
        long server;  // 0 while the notification is held back
        Notification notification;
        // What was last sent, to skip a repost that changes nothing the desktop shows.
        int signature;
        String pkg;
        int appId;
    }

    // True while the app's media session is on the desktop's media controls. A notification
    // that belongs to a media session is then held back: the controls already show the track
    // and its transport, and the desktop would show the app twice. Android does the same
    // with a media notification and its own media controls.
    private static volatile boolean sMediaControls;

    // By the app's notification id, and by the daemon's. Guarded by the class lock: post and
    // cancel come from any app thread, events from the D-Bus thread.
    private static final Map<Integer, Posted> sByAppId = new HashMap<>();
    private static final Map<Long, Posted> sByServer = new HashMap<>();
    private static final Object sPostLock = new Object();

    // What the daemon last refused, by the app's id, and how often; guarded by sPostLock.
    private static final Map<Integer, Refused> sRefused = new HashMap<>();
    private static final int MAX_RETRIES = 3;
    private static final long RETRY_MS = 1500;

    private static final class Refused {
        String pkg;
        Notification notification;
        int times;
    }

    /** NotificationManager.notify, and a Service's startForeground. */
    static void post(String pkg, int appId, Notification n) {
        if (n == null) return;
        synchronized (sPostLock) {
            show(pkg, appId, n, 0);
        }
    }

    // The daemon took none. Plasma refuses one that is like another a moment before, a
    // replacement too, and what it shows is then old: the last one is sent again.
    private static void refused(String pkg, int appId, Notification n, int times) {
        final Refused waiting = sRefused.get(appId);
        if (waiting != null) {
            // Its turn comes: an app may post many times a second.
            waiting.pkg = pkg;
            waiting.notification = n;
            return;
        }
        if (times >= MAX_RETRIES) return;
        final Refused r = new Refused();
        r.pkg = pkg;
        r.notification = n;
        r.times = times + 1;
        sRefused.put(appId, r);
        final Thread t = new Thread(() -> {
            android.os.SystemClock.sleep(RETRY_MS * r.times);
            synchronized (sPostLock) {
                // Another was shown since, or it was cancelled.
                if (sRefused.get(appId) != r) return;
                sRefused.remove(appId);
                show(r.pkg, appId, r.notification, r.times);
            }
        }, "a4l-notify-again");
        t.setDaemon(true);
        t.start();
    }

    // Holds sPostLock.
    private static void show(String pkg, int appId, Notification n, int times) {
        if (sMediaControls && isMedia(n)) {
            sRefused.remove(appId);
            hold(pkg, appId, n);
            return;
        }
        final String title = text(n, Notification.EXTRA_TITLE);
        final String body = text(n, Notification.EXTRA_TEXT);
        final List<String> actions = new ArrayList<>();
        if (n.contentIntent != null) {
            actions.add(DEFAULT_ACTION);
            actions.add("");
        }
        if (n.actions != null) {
            for (int i = 0; i < n.actions.length; i++) {
                final Notification.Action a = n.actions[i];
                if (a == null || a.actionIntent == null) continue;
                actions.add("a" + i);
                actions.add(a.title != null ? a.title.toString() : "");
            }
        }
        final int[] size = new int[2];
        final byte[] rgba = imageOf(n, size);
        final boolean quiet = isQuiet(n);
        int signature = Arrays.hashCode(new Object[]{title, body, actions, quiet});
        signature = 31 * signature + Arrays.hashCode(rgba);
        // One post at a time, so two for the same id cannot both go out as new. The class lock
        // is not held across nNotify: that call waits for the daemon's reply, and onEvent, on
        // the D-Bus thread, takes the class lock.
        synchronized (sPostLock) {
            final long prev;
            synchronized (NotifyBridge.class) {
                final Posted p = sByAppId.get(appId);
                if (p != null && p.signature == signature) {
                    // Same on the desktop; the intents may be new.
                    sRefused.remove(appId);
                    p.notification = n;
                    return;
                }
                prev = p != null ? p.server : 0;
            }
            // Transport controls stay up after a click.
            final boolean resident = n.actions != null && n.actions.length > 0;
            final long server = nNotify(appName(pkg), (int) prev, title, body,
                    actions.toArray(new String[0]), rgba, size[0], size[1], resident,
                    quiet);
            if (server == 0) {
                refused(pkg, appId, n, times);
                return;
            }
            sRefused.remove(appId);
            closeAtExit();
            synchronized (NotifyBridge.class) {
                Posted p = sByAppId.get(appId);
                if (p == null) {
                    p = new Posted();
                    sByAppId.put(appId, p);
                } else {
                    sByServer.remove(p.server);
                }
                p.server = server;
                p.notification = n;
                p.signature = signature;
                p.pkg = pkg;
                p.appId = appId;
                sByServer.put(server, p);
            }
        }
    }

    // Whether Android would list the notification without showing it over the screen: it shows
    // only one of high importance, and of a group only the part that is to alert.
    private static boolean isQuiet(Notification n) {
        if (HostBootstrap.notificationImportance(n) < NotificationManager.IMPORTANCE_HIGH)
            return true;
        if (n.getGroup() == null) return false;
        final boolean summary = (n.flags & Notification.FLAG_GROUP_SUMMARY) != 0;
        return n.getGroupAlertBehavior() == (summary ? Notification.GROUP_ALERT_CHILDREN
                : Notification.GROUP_ALERT_SUMMARY);
    }

    // A notification of a media session: Notification.MediaStyle names its session.
    private static boolean isMedia(Notification n) {
        if (n.extras == null) return false;
        if (n.extras.containsKey(Notification.EXTRA_MEDIA_SESSION)) return true;
        final String template = n.extras.getString(Notification.EXTRA_TEMPLATE);
        return template != null && template.endsWith("MediaStyle");
    }

    // Keeps the notification without showing it, and takes it down if it is showing.
    private static void hold(String pkg, int appId, Notification n) {
        synchronized (sPostLock) {
            final long shown;
            synchronized (NotifyBridge.class) {
                Posted p = sByAppId.get(appId);
                if (p == null) {
                    p = new Posted();
                    sByAppId.put(appId, p);
                }
                shown = p.server;
                if (shown != 0) sByServer.remove(shown);
                p.server = 0;
                p.notification = n;
                p.signature = 0;
                p.pkg = pkg;
                p.appId = appId;
            }
            if (shown != 0) nClose(shown);
        }
    }

    /**
     * The app's media session came onto the desktop's media controls, or left them. Media
     * notifications are taken down when it comes and shown again when it leaves.
     */
    static void mediaControls(boolean on) {
        sMediaControls = on;
        final List<Posted> affected = new ArrayList<>();
        synchronized (NotifyBridge.class) {
            for (Posted p : sByAppId.values()) {
                if (p.notification != null && isMedia(p.notification)
                        && (on ? p.server != 0 : p.server == 0)) {
                    affected.add(p);
                }
            }
        }
        for (Posted p : affected) {
            if (on) hold(p.pkg, p.appId, p.notification);
            else post(p.pkg, p.appId, p.notification);
        }
    }

    /**
     * Presses the replay button of the app's media notification. False when it has none, or
     * shows it as disabled.
     */
    static boolean replay() {
        PendingIntent send = null;
        synchronized (NotifyBridge.class) {
            for (Posted p : sByAppId.values()) {
                if (p.notification == null || !isMedia(p.notification)
                        || p.notification.actions == null) continue;
                for (Notification.Action a : p.notification.actions) {
                    if (a != null && a.actionIntent != null && isReplay(a.getIcon()))
                        send = a.actionIntent;
                }
            }
        }
        if (send == null) return false;
        try {
            send.send();
            return true;
        } catch (PendingIntent.CanceledException e) {
            return false;
        }
    }

    // By the name of the icon: a title is in the user's language, and the button next to it
    // may be one that rates the track. "replay_30" goes back 30 seconds.
    private static boolean isReplay(Icon icon) {
        final android.content.Context ctx = HostBootstrap.sAppContext;
        if (icon == null || ctx == null || icon.getType() != Icon.TYPE_RESOURCE) return false;
        try {
            final String name = ctx.getResources().getResourceEntryName(icon.getResId());
            return name.contains("replay") && !name.contains("disabled")
                    && !name.matches(".*replay_?[0-9].*");
        } catch (android.content.res.Resources.NotFoundException e) {
            return false;
        }
    }

    /** NotificationManager.cancel, and stopForeground with removal. */
    static void cancel(int appId) {
        synchronized (sPostLock) {
            sRefused.remove(appId);
        }
        final Posted p;
        synchronized (NotifyBridge.class) {
            p = sByAppId.remove(appId);
            if (p != null) sByServer.remove(p.server);
        }
        if (p != null && p.server != 0) nClose(p.server);
    }

    private static boolean sExitHook;  // guarded by the class lock
    private static final long EXIT_WAIT_MS = 1000;

    // Android takes down what a foreground Service or a media session shows when its process
    // ends, and leaves the rest. The desktop knows no process, and the app's next run cannot
    // name the old one: each run of a player left one more in the list.
    private static void closeAtExit() {
        synchronized (NotifyBridge.class) {
            if (sExitHook) return;
            sExitHook = true;
        }
        try {
            Runtime.getRuntime().addShutdownHook(new Thread(() -> {
                final java.util.Set<Integer> services = AppServices.foregroundIds();
                final List<Long> ended = new ArrayList<>();
                synchronized (NotifyBridge.class) {
                    for (Posted p : sByAppId.values()) {
                        if (p.server != 0 && (isMedia(p.notification)
                                || services.contains(p.appId))) ended.add(p.server);
                    }
                }
                if (ended.isEmpty()) return;
                // A desktop that does not answer must not keep the process.
                final Thread t = new Thread(() -> {
                    for (long id : ended) nClose(id);
                }, "a4l-notify-close");
                t.setDaemon(true);
                t.start();
                try {
                    t.join(EXIT_WAIT_MS);
                } catch (InterruptedException e) {
                    // The process ends.
                }
            }, "a4l-notify-exit"));
        } catch (IllegalStateException e) {
            // Already ending.
        }
    }

    static void cancelAll() {
        synchronized (sPostLock) {
            sRefused.clear();
        }
        final List<Posted> all;
        synchronized (NotifyBridge.class) {
            all = new ArrayList<>(sByAppId.values());
            sByAppId.clear();
            sByServer.clear();
        }
        for (Posted p : all) {
            if (p.server != 0) nClose(p.server);
        }
    }

    // The name the desktop shows over the notification: the app's label, else its package.
    private static String appName(String pkg) {
        final String label = HostBootstrap.appLabel();
        return label != null ? label : pkg;
    }

    private static String text(Notification n, String key) {
        final CharSequence cs = n.extras != null ? n.extras.getCharSequence(key) : null;
        return cs != null ? cs.toString() : "";
    }

    // An icon naming one of the app's own resources is read from the app's Resources: Icon
    // itself asks the package manager for them, which has none to give here.
    private static Drawable drawableOf(Icon icon, android.content.Context ctx) {
        if (icon.getType() == Icon.TYPE_RESOURCE) {
            final String pkg = icon.getResPackage();
            if (pkg == null || pkg.isEmpty() || pkg.equals(ctx.getPackageName())) {
                return ctx.getResources().getDrawable(icon.getResId(), ctx.getTheme());
            }
        }
        return icon.loadDrawable(ctx);
    }

    // The large icon, or the small one, as RGBA bytes no larger than MAX_IMAGE_EDGE on a side.
    // size receives the width and height. Null when there is no icon or it cannot be drawn.
    private static byte[] imageOf(Notification n, int[] size) {
        try {
            final android.content.Context ctx = HostBootstrap.sAppContext;
            Icon icon = n.getLargeIcon();
            if (icon == null) icon = n.getSmallIcon();
            if (icon == null || ctx == null) return null;
            final Drawable d = drawableOf(icon, ctx);
            if (d == null) return null;
            int w = d.getIntrinsicWidth(), h = d.getIntrinsicHeight();
            if (w <= 0 || h <= 0) w = h = 64;  // a drawable with no size of its own
            final float scale = Math.min(1f, (float) MAX_IMAGE_EDGE / Math.max(w, h));
            w = Math.max(1, Math.round(w * scale));
            h = Math.max(1, Math.round(h * scale));
            final Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            d.setBounds(0, 0, w, h);
            d.draw(new Canvas(bmp));
            final int[] argb = new int[w * h];
            bmp.getPixels(argb, 0, w, 0, 0, w, h);
            bmp.recycle();
            final byte[] out = new byte[argb.length * 4];
            for (int i = 0, o = 0; i < argb.length; i++) {
                final int c = argb[i];
                out[o++] = (byte) (c >> 16);
                out[o++] = (byte) (c >> 8);
                out[o++] = (byte) c;
                out[o++] = (byte) (c >>> 24);
            }
            size[0] = w;
            size[1] = h;
            return out;
        } catch (RuntimeException e) {
            // A notification without its picture is better than none.
            System.err.println("acl notify: icon not sent: " + e);
            return null;
        }
    }

    // Called from svc/notify (D-Bus signal thread). kind 0 = action invoked,
    // 1 = closed (reason: 1 expired, 2 dismissed, 3 closed-by-call, 4 undefined).
    static void onEvent(final long id, final int kind, final String actionKey, final int reason) {
        PendingIntent send = null;
        synchronized (NotifyBridge.class) {
            final Posted p = sByServer.get(id);
            if (p == null) return;  // another program's: the daemon tells everyone
            System.out.println("acl notify event: id=" + id
                    + (kind == 0 ? " action=" + actionKey : " closed reason=" + reason));
            final Notification n = p.notification;
            if (kind == 0) {
                if (DEFAULT_ACTION.equals(actionKey)) {
                    send = n.contentIntent;
                } else if (actionKey != null && actionKey.startsWith("a") && n.actions != null) {
                    try {
                        final int i = Integer.parseInt(actionKey.substring(1));
                        if (i >= 0 && i < n.actions.length && n.actions[i] != null) {
                            send = n.actions[i].actionIntent;
                        }
                    } catch (NumberFormatException e) {
                        // Not a key this bridge made.
                    }
                }
            } else {
                // Gone from the desktop. A later post with this app id is a new notification.
                sByServer.remove(id);
                sByAppId.values().remove(p);
                if (reason == 2) send = n.deleteIntent;
            }
        }
        if (send == null) return;
        final PendingIntent target = send;
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                try {
                    target.send();
                } catch (PendingIntent.CanceledException e) {
                    System.err.println("acl notify: intent cancelled: " + e);
                }
            }
        });
    }
}
