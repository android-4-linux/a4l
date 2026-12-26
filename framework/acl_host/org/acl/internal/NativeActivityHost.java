// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.app.NativeActivity, android.view.InputQueue and
// android.view.Window's takeSurface/takeInputQueue as the Android SDK documents them, and what
// android.view.ViewRootImpl does for a window that takes them (AOSP, Apache-2.0). No GPL-3.0
// sources.
package org.acl.internal;

/**
 * A window that takes its own surface and input queue: android.app.NativeActivity's, whose
 * native code draws the whole window and reads its input from an AInputQueue.
 *
 * <p>On Android, ViewRootImpl gives such a window's SurfaceHolder.Callback2 the window's surface,
 * and its InputQueue.Callback an InputQueue that the window's input goes to instead of its views.
 * a4l has no ViewRootImpl doing that. HostBootstrap puts the window on the GL present, as for a
 * GLSurfaceView, and hands the surface here; the Surface is a plain one, which a4l's
 * ANativeWindow_fromSurface answers with the GL session's window. The input queue is a4l's
 * (runtime/native_activity_jni.cpp, ndk/bionic/acl_native_activity.c); the window's callback is
 * wrapped so that touches, keys and other motion go into the queue.
 */
public final class NativeActivityHost {
    private NativeActivityHost() {}

    /** The window's SurfaceHolder.Callback2 if it took its surface, else null. */
    public static android.view.SurfaceHolder.Callback2 takenSurface(android.view.View decor) {
        Object cb = call(decor, "willYouTakeTheSurface");
        return cb instanceof android.view.SurfaceHolder.Callback2
                ? (android.view.SurfaceHolder.Callback2) cb : null;
    }

    private static Object call(Object o, String method) {
        if (o == null) return null;
        try {
            java.lang.reflect.Method m = o.getClass().getMethod(method);
            return m.invoke(o);
        } catch (Throwable t) {
            return null;  // not a DecorView
        }
    }

    // The taker the surface was last given to, and its holder. A new taker (the next
    // NativeActivity) is given a surface of its own.
    private static Object sTaker;
    private static Holder sHolder;

    /** The window's surface exists, at w x h: tell the taker. Main thread. */
    public static void surfaceReady(android.view.View decor,
            android.view.SurfaceHolder.Callback2 cb, int w, int h) {
        final boolean newTaker = sTaker != cb;
        final boolean first = newTaker || sHolder == null;
        if (first) {
            sTaker = cb;
            sHolder = new Holder();
        }
        sHolder.setSize(w, h);
        if (first) cb.surfaceCreated(sHolder);
        cb.surfaceChanged(sHolder, sHolder.format, w, h);
        cb.surfaceRedrawNeeded(sHolder);
        android.util.Log.i("acl", "NativeActivity: the window's surface (" + w + "x" + h + ")");
        if (newTaker) takeInput(decor, cb);
    }

    /**
     * The window is off the screen: the taker's surface is gone. It is given a new one by
     * the next surfaceReady, and keeps its input queue. Main thread.
     */
    public static void surfaceGone(android.view.SurfaceHolder.Callback2 cb) {
        if (sHolder == null || sTaker != cb) return;
        cb.surfaceDestroyed(sHolder);
        sHolder = null;
    }

    private static void takeInput(android.view.View decor, Object surfaceTaker) {
        Object taker = call(decor, "willYouTakeTheInputQueue");
        if (!(taker instanceof android.view.InputQueue.Callback)) return;
        try {
            java.lang.reflect.Constructor<android.view.InputQueue> c =
                    android.view.InputQueue.class.getDeclaredConstructor();
            c.setAccessible(true);
            android.view.InputQueue q = c.newInstance();
            if (q.getNativePtr() == 0) {
                android.util.Log.w("acl", "NativeActivity: no input queue");
                return;
            }
            ((android.view.InputQueue.Callback) taker).onInputQueueCreated(q);
            if (surfaceTaker instanceof android.app.Activity) {
                android.view.Window w = ((android.app.Activity) surfaceTaker).getWindow();
                w.setCallback(routeInput(w.getCallback(), q));
            }
            android.util.Log.i("acl", "NativeActivity: input goes to its InputQueue");
        } catch (Throwable t) {
            android.util.Log.w("acl", "NativeActivity: input queue: " + t);
        }
    }

    private static java.lang.reflect.Method sSendMotion, sSendKey;

    // The window's callback, with the input that DecorView hands it sent to the queue instead.
    // Everything else goes to the callback as before.
    private static android.view.Window.Callback routeInput(
            final android.view.Window.Callback inner, final android.view.InputQueue q)
            throws ReflectiveOperationException {
        sSendMotion = android.view.InputQueue.class.getDeclaredMethod(
                "nativeSendMotionEvent", long.class, android.view.MotionEvent.class);
        sSendMotion.setAccessible(true);
        sSendKey = android.view.InputQueue.class.getDeclaredMethod(
                "nativeSendKeyEvent", long.class, android.view.KeyEvent.class, boolean.class);
        sSendKey.setAccessible(true);
        return (android.view.Window.Callback) java.lang.reflect.Proxy.newProxyInstance(
                android.view.Window.Callback.class.getClassLoader(),
                new Class<?>[] {android.view.Window.Callback.class},
                (proxy, m, args) -> {
                    final String n = m.getName();
                    if (args != null && args.length == 1 && q.getNativePtr() != 0) {
                        if (args[0] instanceof android.view.MotionEvent
                                && (n.equals("dispatchTouchEvent")
                                        || n.equals("dispatchGenericMotionEvent")
                                        || n.equals("dispatchTrackballEvent"))) {
                            sSendMotion.invoke(null, q.getNativePtr(), args[0]);
                            return true;
                        }
                        if (args[0] instanceof android.view.KeyEvent
                                && n.equals("dispatchKeyEvent")) {
                            sSendKey.invoke(null, q.getNativePtr(), args[0], false);
                            return true;
                        }
                    }
                    try {
                        return m.invoke(inner, args);
                    } catch (java.lang.reflect.InvocationTargetException e) {
                        throw e.getCause();
                    }
                });
    }

    /** The window was resized: the taker gets surfaceChanged on the same surface. */
    public static void surfaceResized(android.view.SurfaceHolder.Callback2 cb, int w, int h) {
        if (sHolder == null || sTaker != cb) return;
        sHolder.setSize(w, h);
        cb.surfaceChanged(sHolder, sHolder.format, w, h);
        cb.surfaceRedrawNeeded(sHolder);
    }

    // ── ANativeActivity_* (a4l's libandroid.so calls these, from any thread) ──────────────

    private static void onMain(Runnable r) {
        new android.os.Handler(android.os.Looper.getMainLooper()).post(r);
    }

    private static void invoke(android.app.Activity a, String method, Class<?>[] types,
            Object... args) {
        try {
            java.lang.reflect.Method m = android.app.NativeActivity.class
                    .getDeclaredMethod(method, types);
            m.setAccessible(true);
            m.invoke(a, args);
        } catch (Throwable t) {
            android.util.Log.w("acl", "NativeActivity." + method + ": " + t);
        }
    }

    public static void finish(final android.app.Activity a, int unused0, int unused1) {
        onMain(a::finish);
    }

    public static void setWindowFormat(final android.app.Activity a, final int format, int unused) {
        onMain(() -> invoke(a, "setWindowFormat", new Class<?>[] {int.class}, format));
    }

    public static void setWindowFlags(final android.app.Activity a, final int add,
            final int remove) {
        onMain(() -> invoke(a, "setWindowFlags", new Class<?>[] {int.class, int.class},
                add, add | remove));
    }

    public static void showSoftInput(final android.app.Activity a, final int flags, int unused) {
        onMain(() -> invoke(a, "showIme", new Class<?>[] {int.class}, flags));
    }

    public static void hideSoftInput(final android.app.Activity a, final int flags, int unused) {
        onMain(() -> invoke(a, "hideIme", new Class<?>[] {int.class}, flags));
    }

    // The SurfaceHolder a taker is given: the window's size, and a plain Surface (see above).
    private static final class Holder implements android.view.SurfaceHolder {
        private final android.view.Surface surface = new android.view.Surface();
        private final android.graphics.Rect frame = new android.graphics.Rect();
        int format = android.graphics.PixelFormat.RGBX_8888;

        void setSize(int w, int h) { frame.set(0, 0, w, h); }

        @Override public void addCallback(Callback callback) {}
        @Override public void removeCallback(Callback callback) {}
        @Override public boolean isCreating() { return false; }
        @Override public void setType(int type) {}
        @Override public void setFixedSize(int width, int height) {}
        @Override public void setSizeFromLayout() {}
        @Override public void setFormat(int f) { format = f; }
        // As Android's holder of a window's own surface does: the window's flag.
        @Override public void setKeepScreenOn(boolean screenOn) {
            final int keep = android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
            if (sTaker instanceof android.app.Activity)
                setWindowFlags((android.app.Activity) sTaker, screenOn ? keep : 0,
                        screenOn ? 0 : keep);
        }
        @Override public android.graphics.Canvas lockCanvas() { return null; }
        @Override public android.graphics.Canvas lockCanvas(android.graphics.Rect dirty) {
            return null;
        }
        @Override public void unlockCanvasAndPost(android.graphics.Canvas canvas) {}
        @Override public android.graphics.Rect getSurfaceFrame() { return frame; }
        @Override public android.view.Surface getSurface() { return surface; }
    }
}
