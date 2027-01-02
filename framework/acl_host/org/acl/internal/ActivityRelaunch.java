// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l host layer; the message and its fields are AOSP's (ActivityThread).
// No GPL-3.0 sources.
package org.acl.internal;

import android.app.Activity;
import android.os.Handler;
import android.os.IBinder;
import android.os.Message;
import android.util.ArrayMap;
import android.util.Log;

import java.lang.reflect.Constructor;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Proxy;
import java.util.Map;

/**
 * What Activity.recreate() needs of the ActivityThread. recreate() has it look the Activity up in
 * mActivities by its token and post RELAUNCH_ACTIVITY to mH. a4l's ActivityThread is a hollow one,
 * so each Activity has an entry here, and the message comes to HostBootstrap.relaunch. Main thread.
 */
final class ActivityRelaunch {
    private static final int RELAUNCH_ACTIVITY = 160;  // ActivityThread.H

    private static Map<Object, Object> sActivities;  // ActivityThread.mActivities

    private ActivityRelaunch() {}

    /** Gives the hollow ActivityThread the map and the handler. */
    static void seed(Object activityThread) throws Exception {
        final Class<?> at = activityThread.getClass();
        final ArrayMap<Object, Object> activities = new ArrayMap<>();
        HostBootstrap.setField(at, activityThread, "mActivities", activities);
        final Constructor<?> make = Class.forName("android.app.ActivityThread$H")
                .getDeclaredConstructor(at);
        make.setAccessible(true);
        final Object h = make.newInstance(activityThread);
        // Nothing else comes this way: H's own handling is for a whole ActivityThread.
        HostBootstrap.setField(Handler.class, h, "mCallback", (Handler.Callback) m -> {
            handle(m);
            return true;
        });
        HostBootstrap.setField(at, activityThread, "mH", h);
        sActivities = activities;
    }

    private static void handle(Message m) {
        if (m.what != RELAUNCH_ACTIVITY || m.obj == null || !Proxy.isProxyClass(m.obj.getClass()))
            return;
        final InvocationHandler t = Proxy.getInvocationHandler(m.obj);
        if (t instanceof Token) HostBootstrap.relaunch(((Token) t).real);
    }

    // The ActivityThread relaunches no Activity whose token is a Binder of this process, which
    // all of a4l's are: its record names the token by this.
    private static final class Token implements InvocationHandler {
        final IBinder real;
        Token(IBinder t) { real = t; }

        @Override public Object invoke(Object proxy, java.lang.reflect.Method m, Object[] args)
                throws Throwable {
            switch (m.getName()) {
                case "equals": return proxy == args[0];
                case "hashCode": return System.identityHashCode(proxy);
                default:
                    try {
                        return m.invoke(real, args);
                    } catch (java.lang.reflect.InvocationTargetException e) {
                        throw e.getCause();
                    }
            }
        }
    }

    /** An Activity has come, or has taken the place of the one with this token. */
    static void add(IBinder token, Activity a) {
        if (sActivities == null) return;
        try {
            final Class<?> c = Class.forName("android.app.ActivityThread$ActivityClientRecord");
            final Object r = HostBootstrap.allocateHollow(c);
            HostBootstrap.setField(c, r, "token", Proxy.newProxyInstance(
                    ActivityRelaunch.class.getClassLoader(), new Class<?>[] {IBinder.class},
                    new Token(token)));
            HostBootstrap.setField(c, r, "activity", a);
            HostBootstrap.setField(c, r, "activityInfo",
                    HostBootstrap.getField(Activity.class, a, "mActivityInfo"));
            HostBootstrap.setField(c, r, "intent", a.getIntent());
            sActivities.put(token, r);
        } catch (Exception e) {
            Log.w("acl", "recreate() will do nothing for " + a.getClass().getName() + ": " + e);
        }
    }

    static void remove(IBinder token) {
        if (sActivities != null) sActivities.remove(token);
    }
}
