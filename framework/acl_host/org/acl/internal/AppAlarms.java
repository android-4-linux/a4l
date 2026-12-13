// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.app.IAlarmManager, IAlarmListener and
// IAlarmCompleteListener as AOSP's frameworks/base declares them (Apache-2.0), and
// AlarmManager's set/setRepeating/cancel as the Android SDK documents them. No GPL-3.0
// sources.
package org.acl.internal;

import android.app.AlarmManager;
import android.app.PendingIntent;
import android.os.IBinder;
import android.os.SystemClock;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;

/**
 * The app's alarms. a4l answered AlarmManager with a service that did nothing, so an alarm
 * never went off: Play services wakes its own task scheduler with one, and nothing it
 * scheduled ran. Here an alarm goes off while the app runs: its PendingIntent is sent, or its
 * listener called, at the time asked for, and a repeating one goes off again each interval.
 *
 * <p>As on Android, setting an alarm with a PendingIntent (equal as PendingIntent.equals has
 * it) or a listener that already has one replaces it, and remove takes it away. Exact and
 * inexact alarms are both kept to the time given: a4l does not batch them. An alarm due while
 * the host sleeps goes off after it wakes; one due after the app has ended does not go off
 * (Android would start the app for it).
 */
final class AppAlarms {
    private AppAlarms() {}

    private static final String TAG = "acl.alarm";

    /** One alarm. Fields are guarded by AppAlarms.class. */
    private static final class Alarm {
        final PendingIntent operation;  // or null, with a listener
        final IBinder listener;         // the IAlarmListener's binder, or null
        final Object listenerIface;     // the IAlarmListener
        final String tag;
        final long interval;            // ms; 0 for once
        ScheduledFuture<?> future;

        Alarm(PendingIntent operation, Object listenerIface, String tag, long interval) {
            this.operation = operation;
            this.listenerIface = listenerIface;
            this.listener = listenerIface instanceof android.os.IInterface
                    ? ((android.os.IInterface) listenerIface).asBinder() : null;
            this.tag = tag;
            this.interval = interval;
        }

        boolean same(PendingIntent op, IBinder l) {
            return op != null ? op.equals(operation) : l != null && l == listener;
        }
    }

    private static final List<Alarm> sAlarms = new ArrayList<>();
    private static ScheduledThreadPoolExecutor sTimer;

    private static synchronized ScheduledThreadPoolExecutor timer() {
        if (sTimer == null) {
            sTimer = new ScheduledThreadPoolExecutor(1, r -> {
                final Thread t = new Thread(r, "a4l-alarms");
                t.setDaemon(true);
                return t;
            });
            sTimer.setRemoveOnCancelPolicy(true);
        }
        return sTimer;
    }

    /** How long from now {@code triggerAt}, in the clock {@code type} names, is. */
    private static long delayMs(int type, long triggerAt) {
        final boolean wall = type == AlarmManager.RTC || type == AlarmManager.RTC_WAKEUP;
        final long now = wall ? System.currentTimeMillis() : SystemClock.elapsedRealtime();
        return Math.max(0, triggerAt - now);
    }

    /** IAlarmManager.set. */
    static void set(int type, long triggerAt, long interval, PendingIntent operation,
            Object listener, String tag) {
        if (operation == null && listener == null) return;
        final Alarm a = new Alarm(operation, listener, tag, Math.max(0, interval));
        final long delay = delayMs(type, triggerAt);
        synchronized (AppAlarms.class) {
            removeLocked(operation, a.listener);
            sAlarms.add(a);
            a.future = interval > 0
                    ? timer().scheduleAtFixedRate(() -> fire(a), delay, interval,
                            TimeUnit.MILLISECONDS)
                    : timer().schedule(() -> fire(a), delay, TimeUnit.MILLISECONDS);
        }
        android.util.Log.i(TAG, "set " + describe(a) + " in " + delay + " ms"
                + (interval > 0 ? ", every " + interval + " ms" : ""));
    }

    /** IAlarmManager.remove. */
    static void remove(PendingIntent operation, Object listener) {
        final IBinder l = listener instanceof android.os.IInterface
                ? ((android.os.IInterface) listener).asBinder() : null;
        synchronized (AppAlarms.class) {
            removeLocked(operation, l);
        }
    }

    private static void removeLocked(PendingIntent operation, IBinder listener) {
        for (int i = sAlarms.size() - 1; i >= 0; i--) {
            final Alarm a = sAlarms.get(i);
            if (a.same(operation, listener)) {
                a.future.cancel(false);
                sAlarms.remove(i);
            }
        }
    }

    private static void fire(Alarm a) {
        synchronized (AppAlarms.class) {
            if (!sAlarms.contains(a)) return;  // removed as it came due
            if (a.interval == 0) sAlarms.remove(a);
        }
        android.util.Log.i(TAG, "fire " + describe(a));
        try {
            if (a.operation != null) {
                a.operation.send();
            } else {
                // IAlarmListener.doAlarm(IAlarmCompleteListener): AlarmManager's wrapper runs
                // the app's listener on its handler and then says it is done, which needs no
                // answer here.
                final Class<?> done = Class.forName("android.app.IAlarmCompleteListener");
                final Object callback = java.lang.reflect.Proxy.newProxyInstance(
                        done.getClassLoader(), new Class<?>[] {done}, (p, m, args) -> {
                            if ("asBinder".equals(m.getName())) return null;
                            return HostBootstrap.defaultValue(m.getReturnType());
                        });
                a.listenerIface.getClass().getMethod("doAlarm", done)
                        .invoke(a.listenerIface, callback);
            }
        } catch (PendingIntent.CanceledException e) {
            remove(a.operation, null);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "alarm " + describe(a) + " failed: " + t);
        }
    }

    private static String describe(Alarm a) {
        return a.operation != null ? String.valueOf(a.operation)
                : "listener " + (a.tag != null ? a.tag : "");
    }
}
