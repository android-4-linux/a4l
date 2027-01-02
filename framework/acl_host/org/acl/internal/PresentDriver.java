// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l P2.4 display pipeline; Android Looper/Choreographer/MessageQueue/
// DisplayEventReceiver behavior (AOSP docs). ivi-homescreen reactor discipline (Apache-2.0,
// behavioral). No GPL-3.0 sources. See docs/looper-driven-present.md.
package org.acl.internal;

import android.graphics.Canvas;
import android.os.Handler;
import android.os.Looper;
import android.os.MessageQueue;
import android.view.Choreographer;
import android.view.View;

import java.io.FileDescriptor;
import java.lang.reflect.Field;
import java.lang.reflect.Method;

/**
 * The Looper-driven present (approach A). Instead of a native poll() loop that only services
 * Wayland — starving the Android main {@link Looper}, so Jetpack Compose's Handler-posted
 * recomposition never runs — this makes the <em>Android Looper own dispatch</em>: the Wayland
 * connection fd is registered with the {@link MessageQueue}, the real {@link Choreographer}
 * drives frames (vsync clocked by wp_presentation on the native side), and the traversal +
 * dma-buf submit run as a {@code CALLBACK_TRAVERSAL} callback — ordered after Compose
 * recomposition (which schedules in the ANIMATION phase), exactly like
 * {@code ViewRootImpl.performTraversals}. Every async framework subsystem is serviced for free.
 *
 * <p>All work runs on the app main thread; {@link #run} blocks in {@link Looper#loop()} until
 * the compositor closes the toplevel.
 */
public final class PresentDriver {
    private PresentDriver() {}

    // Native seam (registered by jvm_vm). The opaque `s` is a native PresentSession* holding
    // the wm presenter, the GPU begin/end-frame entry points, and the input plumbing.
    private static native long nOpen(View decor, int w, int h, String title, String appId);
    private static native int nFd(long s);              // Wayland connection fd
    // DIAG: runs the ACL_TEST_TAP taps that are due by the clock (ACL_TEST_MS); the
    // milliseconds to the next, or -1 when there is none.
    private static native long nTestTaps(long s);
    private static native void nAskImeAgain(long s, boolean noAnswer);
    private static native void nSetImeVisible(long s, boolean visible); // show/hide compositor text-input
    private static native void nSetImeType(long s, int inputType); // what the focused field takes
    private static native void nSetClipboard(long s, String text);       // put UTF-8 text on the host clipboard

    // The turn the Activity in front asks to be shown at: a wl_output.transform value, 0 none.
    private static native void nSetOrientation(long s, int transform);
    private static int sOrientation;

    /**
     * Present the window turned ({@code transform} 1: landscape, 3: reverse landscape, 0: as
     * it is). Kept until a session is open; the first size the app is told is then the
     * turned one. Main thread.
     */
    static void setOrientation(int transform) {
        if (transform == sOrientation) return;
        sOrientation = transform;
        try {
            nSetOrientation(sSession, transform);
        } catch (Throwable t) {
            System.err.println("acl PresentDriver: orientation not set: " + t);
        }
    }

    private static native void nSetFullscreen(long s, boolean wanted);
    private static native boolean nHideWindow(long s);    // off the screen, the session kept
    private static native boolean nShowWindow(long s);    // back, at the size the shell says
    private static boolean sFullscreen;

    /**
     * Whether the Activity in front hides its system bars. The window is made fullscreen
     * where it may be (a phone's shell; anywhere with ACL_FULLSCREEN=app). Main thread.
     */
    static void setFullscreen(boolean wanted) {
        if (wanted == sFullscreen) return;
        sFullscreen = wanted;
        try {
            nSetFullscreen(sSession, wanted);
        } catch (Throwable t) {
            System.err.println("acl PresentDriver: fullscreen not set: " + t);
        }
    }

    /** Whether the app has a window and it is not hidden. Main thread. */
    static boolean onScreen() {
        return sWindow != 0 && !sHidden;
    }

    private static native void nSetKeepScreenOn(long s, boolean wanted);
    private static boolean sKeepScreenOn;

    /** Whether a window of the app asks for the screen to stay on. Main thread. */
    static void setKeepScreenOn(boolean wanted) {
        if (wanted == sKeepScreenOn) return;
        sKeepScreenOn = wanted;
        try {
            nSetKeepScreenOn(sWindow, wanted);
        } catch (Throwable t) {
            System.err.println("acl PresentDriver: keep-screen-on not set: " + t);
        }
    }

    /** Put UTF-8 {@code text} on the host (Wayland) clipboard, so a Share/copy can be pasted elsewhere. */
    public static void setClipboard(String text) {
        final long s = sSession;
        if (s != 0L && text != null) nSetClipboard(s, text);
    }
    // Swap the presented decor (activity transition). keepPlane: the video plane is still in use.
    private static native void nSetContentView(long s, View decor, boolean keepPlane);

    /** Swap the presented decor to a newly-launched Activity's (internal splash -> main transition). */
    public static boolean setContentView(View decor) {
        final long s = sSession;
        if (s == 0L || decor == null) return false;
        // The old screen's SurfaceView is gone, and the next one is given its own surface:
        // unless its Activity is still on screen, under a translucent one or after it.
        nSetContentView(s, decor, HostBootstrap.dropHiddenPlanes());
        HostBootstrap.giveWindowFocus(decor);
        return true;
    }

    // Force the whole view tree to re-record (not replay from cache) for the next `frames` present
    // traversals. Used on an activity restore (pop / clear-top): the restored decor is fully laid
    // out but its content RenderNodes hold display lists from before it was backgrounded, which the
    // default cache path never re-traverses -> stale/blank content. A short pulse refreshes it.
    private static native void nPulseForceRecord(long s, int frames);

    /** Re-record the whole tree for the next {@code frames} frames (activity transition refresh). */
    public static void pulseForceRecord(int frames) {
        final long s = sSession;
        if (s != 0L) nPulseForceRecord(s, frames);
    }
    private static native int nRepeatFd(long s);         // wl_keyboard repeat timerfd (-1 if none)
    private static native boolean nDispatch(long s);      // drain wl events; false once closed
    private static native void nInputFrame(long s);       // the finger's moves for this frame
    private static native void nDispatchRepeat(long s);   // service one key-repeat tick
    private static native void nSetVsyncDelivered(long s);// switch vsync to compositor-clocked
    // If ready + a frame was requested, clock a vsync. Returns 0, or the nanoseconds after which
    // to ask again when the rate cap held the vsync back (see clockVsync).
    private static native long nMaybeDeliverVsync(long s);
    private static native void nTraverse(long s);         // beginFrame -> measure/layout/draw -> submit
    private static native void nViewInvalidated();         // a view asked to be drawn again
    private static native void nClose(long s);            // tear down presenter + release refs

    // Video HW-plane: create a MediaCodec-decodable producer Surface handle (ReaderCtx) for an app's
    // on-screen video SurfaceView, and position the wl_subsurface plane at that view's on-screen rect.
    private static native long nMakeVideoSurface(long s, int w, int h, long again);
    private static native void nSetVideoBounds(long s, int x, int y, int w, int h);
    private static native void nPlaneSurfaceGone(long handle);
    /** The view whose Surface held {@code handle} has none now: who draws into it is told. */
    public static void planeSurfaceGone(long handle) { nPlaneSurfaceGone(handle); }
    private static native int nFrameDoneFd(long s);   // readable when a late frame is drawn (-1: none)
    private static native boolean nFrameDone(long s);  // ... whether its tick's traversal is owed
    private static native int nVideoWakeFd(long s);   // decode-thread -> present-loop wake eventfd (-1 if none)
    private static native boolean nPumpVideo(long s);  // drain the wake fd + commit the pending video frame; false once closed
    private static native void nSetVideoPunchHole(long s, long renderNode, boolean on);  // clear SurfaceView rect

    /** Mark a video SurfaceView's RenderNode as a transparent hole so the video plane shows behind the UI. */
    public static void setVideoPunchHole(long renderNode, boolean on) {
        final long s = sSession;
        if (s != 0L && renderNode != 0L) nSetVideoPunchHole(s, renderNode, on);
    }

    /**
     * Make a real producer Surface handle (Surface.mNativeObject) for a video SurfaceView; 0 on
     * fail. With {@code again} not 0 it is that one, made before for the same view.
     */
    public static long makeVideoSurface(int w, int h, long again) {
        final long s = sSession;
        return s != 0L ? nMakeVideoSurface(s, w, h, again) : 0L;
    }

    /** Position the video HW-plane at the video View's on-screen rect (app-surface coords). */
    public static void setVideoBounds(int x, int y, int w, int h) {
        final long s = sSession;
        if (s != 0L) nSetVideoBounds(s, x, y, w, h);
    }

    // Where a SurfaceView that an engine draws GL into sits in the window, and its size: the
    // size of the surface eglCreateWindowSurface makes for it, and the place of the plane its
    // frames are shown on. The plane is under the view tree, or over it (onTop) for a view
    // that asks to be over its window; over it, a view that asked for a format with alpha
    // (alpha) shows the views where its picture is clear. 0 x 0: there is no such view any
    // more.
    private static native void nSetGlPlane(long s, int x, int y, int w, int h, boolean onTop,
            boolean alpha);

    /** See {@link #nSetGlPlane}. */
    public static void setGlPlane(int x, int y, int w, int h, boolean onTop, boolean alpha) {
        final long s = sSession;
        if (s != 0L) nSetGlPlane(s, x, y, w, h, onTop, alpha);
    }

    // GL present (Flutter / SurfaceView): Mesa renders + commits the toplevel; a4l owns the Looper
    // and clocks the real Choreographer's vsync from a timerfd (armed with wp_presentation feedback).
    private static native long nGlOpen(View decor, int w, int h, String title, String appId);
    private static native void nWindowComing(boolean coming);
    private static native boolean nViewsWithEngine();
    private static native int nGlVsyncFd(long s);         // vsync timerfd (~60Hz), or -1
    private static native void nGlVsync(long s);          // drain timer, arm feedback, tick Choreographer
    private static native void nGlClose(long s);          // tear down GL device + presenter + refs
    // NDK ALooper <-> Java Looper bridge (this thread): Flutter's merged platform+UI task runner
    // registers its frame/microtask timerfd on this thread's NDK ALooper, which a4l's Java
    // Looper.loop() does not otherwise service. nGlAloopFd returns that ALooper's epoll fd (readable
    // when a UI task is due); nGlAloopPump drains it. -1 fd if unavailable.
    private static native int nGlAloopFd();
    private static native void nGlAloopPump();

    // Whether the main thread's NDK ALooper is watched by the main MessageQueue, and whether
    // the present loop has reached the point of asking for that.
    private static volatile boolean sAloopBridged;
    private static volatile boolean sLoopStarted;

    /**
     * Watches the main thread's NDK ALooper from the main MessageQueue, once. False while the
     * app has no native runtime, which is until its first native library is loaded. Called on
     * the main thread.
     */
    private static boolean bridgeNativeLooper() {
        sLoopStarted = true;
        if (sAloopBridged) return true;
        final int fd = nGlAloopFd();
        if (fd < 0) return false;
        sAloopBridged = true;
        Looper.getMainLooper().getQueue().addOnFileDescriptorEventListener(makeFd(fd),
            0x1 /*EVENT_INPUT*/ | 0x4 /*EVENT_ERROR*/,
            new MessageQueue.OnFileDescriptorEventListener() {
                @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                    nGlAloopPump();
                    return EVENT_INPUT;
                }
            });
        nGlAloopPump();  // what was queued before anything watched
        return true;
    }

    /**
     * {@code a4l run --background}: no present loop runs, but the app's native code still
     * expects the main thread to have an NDK ALooper (Zoom's meeting process ends on a null
     * one). Watched as the present loop would, now or when the first native library loads.
     * Called on the main thread.
     */
    static void bridgeForBackground() {
        bridgeNativeLooper();
    }

    // Whether a window is open (run or runGl has opened one).
    private static volatile boolean sPresenting;

    static boolean presenting() {
        return sPresenting || sSession != 0L;
    }

    /**
     * {@code a4l run --background}, asked by another process of the app, or by another app, to
     * start one of its Activities: opens the window the run did not have, showing the task's
     * top, at the display's size. Called on the main thread from a message; the present loop
     * runs inside it, until {@link #closeWindow}. A window the user closes ends the app
     * (quitLooper: the main Looper cannot quit). When no window opens, the run goes on in the
     * background for its other callers, the Activity unseen.
     */
    static void presentFromBackground(String pkg) {
        final View decor = HostBootstrap.currentTopDecorView();
        if (decor == null || sPresenting) {
            if (!sPresenting) windowComing(false);
            return;
        }
        sPresenting = true;
        final android.util.DisplayMetrics dm = decor.getResources().getDisplayMetrics();
        android.util.Log.i("acl.present", "opening a window for " + pkg + " ("
                + dm.widthPixels + "x" + dm.heightPixels + "), started from another process");
        sWindowDone = false;
        // An app whose window is all GL, a game, has the window for that: on the View-tree
        // present its GL is on the plane under the views, where a game on GameActivity
        // stayed on its first screen. One with views beside its GL view, a browser, keeps
        // the View-tree present, which draws them.
        if (HostBootstrap.glViewIsWholeWindow(decor) && HostBootstrap.hasGlSurfaceView(decor))
            runGl(decor, dm.widthPixels, dm.heightPixels, pkg, pkg);
        else
            run(decor, dm.widthPixels, dm.heightPixels, pkg, pkg);
        // Back here when closeWindow closed it, or when none opened.
        sPresenting = false;
        if (sWindowDone)
            android.util.Log.i("acl.present", "the window of " + pkg
                    + " is closed; it runs on in the background");
        else {
            windowComing(false);
            android.util.Log.w("acl.present", "no window for " + pkg
                    + "; it runs on in the background, the Activity unseen");
        }
    }

    /** Ends the present loop presentFromBackground runs (closeWindow). Never leaves loop(). */
    private static final class WindowDone extends RuntimeException {
        WindowDone() {
            super("the window is done", null, false, false);
        }
    }

    /**
     * A run in the background is about to start an Activity it opens a window for, or did not
     * come to it: native code that asks for its display meanwhile gets the window's.
     */
    static void windowComing(boolean coming) {
        try {
            nWindowComing(coming);
        } catch (UnsatisfiedLinkError older) {
            // a runtime from before it
        }
    }

    /** Whether the app's engine is one whose window the app's other views are drawn in too. */
    static boolean viewsWithEngine() {
        try {
            return nViewsWithEngine();
        } catch (UnsatisfiedLinkError older) {
            return false;
        }
    }

    // Set by the message that ends the loop. Main thread.
    private static boolean sWindowDone;

    /**
     * Closes the window presentFromBackground opened, the app running on: its last Activity
     * has finished and other apps still use it. On a later turn of the main loop, and not if
     * an Activity has been started by then. Main thread.
     */
    static void closeWindow() {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (!sPresenting || HostBootstrap.currentTopDecorView() != null) return;
            sWindowDone = true;
            throw new WindowDone();
        });
    }

    /**
     * Called by the runtime after it loads a native library. The first one may be loaded long
     * after the present loop started (a WebView made when a screen opens), and the loop found
     * no ALooper to watch then: Chromium's main-thread tasks would never run, and a page would
     * stay at 10 percent.
     */
    public static void onNativeLibraryLoaded() {
        if (sAloopBridged) return;
        final Looper main = Looper.getMainLooper();
        if (main == null) return;
        if (!sLoopStarted) {
            // On Android the main thread has its ALooper before any app code runs. An
            // Activity that asks for it in onCreate, which runs before the loop here, must
            // find one: GameActivity ends on a null one. Made now, watched when the loop
            // starts.
            if (Looper.myLooper() == main) nGlAloopFd();
            return;
        }
        if (Looper.myLooper() == main) {
            bridgeNativeLooper();
        } else {
            new Handler(main).post(new Runnable() {
                @Override public void run() { bridgeNativeLooper(); }
            });
        }
    }

    /**
     * Called by the runtime on a thread whose NDK ALooper was just given its first fd, with
     * the ALooper's epoll fd. A thread that runs a Java Looper never polls its ALooper, so
     * its MessageQueue watches the fd and pumps it. Chromium's JavaHandlerThread is such a
     * thread: the one that answers a page's calls into an addJavascriptInterface object runs
     * its native tasks this way, and without the watch such a call never returned.
     */
    public static void watchThreadLooper(int fd) {
        final Looper looper = Looper.myLooper();
        if (looper == null) return;  // the thread polls its ALooper itself
        if (looper == Looper.getMainLooper()) {
            if (sLoopStarted) bridgeNativeLooper();  // else the loop does it when it starts
            return;
        }
        looper.getQueue().addOnFileDescriptorEventListener(makeFd(fd),
            0x1 /*EVENT_INPUT*/ | 0x4 /*EVENT_ERROR*/,
            new MessageQueue.OnFileDescriptorEventListener() {
                @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                    nGlAloopPump();
                    return EVENT_INPUT;
                }
            });
    }

    private static final int CALLBACK_INSETS_ANIMATION = 2;  // after ANIMATION, before TRAVERSAL (@hide)
    private static final int CALLBACK_INPUT = 0;      // Choreographer.CALLBACK_INPUT (@hide)
    private static final int CALLBACK_TRAVERSAL = 3;  // Choreographer.CALLBACK_TRAVERSAL (@hide)

    // The current window's native session, for HostBootstrap's InputMethodManager show/hide
    // interception (a focused text field). Set once the presenter opens, cleared on close. The
    // present loop runs on the app's main looper, and InputMethodManager.showSoftInput is called on
    // that same thread, so nSetImeVisible reaches the presenter's text-input on the present thread.
    static volatile long sSession = 0L;

    /**
     * A view of the window asked to be drawn again (WindowParent): the next frame is drawn even
     * though nothing it records has changed yet. Without a window open there is no frame.
     */
    static void viewInvalidated() {
        if (sSession != 0L) nViewInvalidated();
    }

    // The window of either present, 0 with none open; whether it is the GL one; whether it
    // is off the screen (hideWindow); and what starts frames again when it is back. Main
    // thread.
    private static long sWindow;
    private static boolean sWindowGl;
    private static boolean sHidden;
    private static Runnable sShown;

    /** Whether the window is off the screen, the app running on. Main thread. */
    static boolean hidden() {
        return sHidden;
    }

    /** Whether a window is on the screen that hideWindow could take off it. Main thread. */
    static boolean canHide() {
        return sWindow != 0L && !sHidden;
    }

    /** Whether the open window is the GL present's. Main thread. */
    static boolean glWindow() {
        return sWindow != 0L && sWindowGl;
    }

    /**
     * Takes the window off the screen and keeps its session: for an app that asked to be
     * moved to the back. Nothing draws until showWindow. False with no window, or where
     * the shell has no way to do it. Main thread.
     */
    static boolean hideWindow() {
        if (sHidden) return true;
        if (sWindow == 0L || !nHideWindow(sWindow)) return false;
        sHidden = true;
        return true;
    }

    /** Puts the hidden window back; frames start again. Main thread. */
    static boolean showWindow() {
        if (!sHidden || sWindow == 0L) return false;
        sHidden = false;
        final boolean ok = nShowWindow(sWindow);
        if (sShown != null) sShown.run();
        return ok;
    }

    private static volatile boolean sImeWanted;
    private static boolean sImeSyncPosted;  // main thread

    /**
     * Looks again, once the main thread is free, at whether the focused view of the window
     * that takes keys is one that takes text, and shows or hides the keyboard to match: what
     * a4l does after each touch, for a focus that moved with no touch. Main thread. One look
     * for any number of requests.
     */
    static void syncImeFocusSoon() {
        if (sImeSyncPosted || sSession == 0L) return;
        sImeSyncPosted = true;
        new android.os.Handler(Looper.getMainLooper()).post(() -> {
            sImeSyncPosted = false;
            try {
                final View root = HostBootstrap.textWindow();
                final View focus = root == null ? null : root.findFocus();
                setImeVisible(HostBootstrap.wantsKeyboard(focus));
            } catch (Throwable t) {
                android.util.Log.w("acl.present", "keyboard after a focus change: " + t);
            }
        });
    }

    /**
     * The app asked for the keyboard, as a text field does on every tap. One that is wanted
     * already is asked for again: the user may have put it away. Main thread.
     */
    static void askKeyboard() {
        final boolean again = sImeWanted && sSession != 0L;
        setImeVisible(true);
        if (again) nAskImeAgain(sSession, false);
    }

    // Long enough for a compositor to have shown its keyboard and sized the window.
    private static final long IME_ANSWER_MS = 800;

    private static final Runnable sImeNoAnswer = () -> {
        if (sImeWanted && sSession != 0L) nAskImeAgain(sSession, true);
    };
    private static Handler sImeHandler;  // main thread

    // Once for each time the keyboard is shown, and not again: the native side knows
    // whether anything came of the first request.
    private static void expectKeyboard(boolean shown) {
        if (sImeHandler == null) sImeHandler = new Handler(Looper.getMainLooper());
        sImeHandler.removeCallbacks(sImeNoAnswer);
        if (shown) sImeHandler.postDelayed(sImeNoAnswer, IME_ANSWER_MS);
    }

    /** Show/hide the compositor's on-screen keyboard for the current window (no-op if none open). */
    public static void setImeVisible(boolean visible) {
        final long s = sSession;
        if (sImeWanted != visible) {
            sImeWanted = visible;
            android.util.Log.i("acl.present", "keyboard: " + (visible ? "show" : "hide"));
            expectKeyboard(visible);
            // The hide may be held until the window has the size asked for; one the app
            // never draws at must not keep the keyboard up. Asked once more, it goes.
            if (!visible && s != 0L) {
                new Handler(Looper.getMainLooper()).postDelayed(() -> {
                    if (!sImeWanted && sSession != 0L) nSetImeVisible(sSession, false);
                }, 500);
            }
        }
        if (s == 0L) return;
        if (visible) nSetImeType(s, sImeType);
        nSetImeVisible(s, visible);
    }

    private static int sImeType;  // main thread

    /**
     * What the field that takes text takes, as its {@code EditorInfo.inputType}: the
     * keyboard shown for it is a number pad for a phone number. Main thread.
     */
    static void setImeType(int inputType) {
        if (sImeType == inputType) return;
        sImeType = inputType;
        // The type only, never what the field holds.
        android.util.Log.i("acl.present", "keyboard: for input type 0x"
                + Integer.toHexString(inputType));
        final long s = sSession;
        if (s != 0L) nSetImeType(s, inputType);
    }

    /**
     * Present {@code decor} on the current (main) thread. Blocks until the window closes.
     */
    public static void run(View decor, int w, int h, String title, String appId) {
        SlowMain.install();
        final long s = nOpen(decor, w, h, title, appId);
        if (s == 0L) {
            android.util.Log.w("acl.present", "PresentDriver: nOpen failed (no compositor?)");
            return;
        }
        sSession = s;  // expose to setImeVisible (InputMethodManager show/hide)
        final Looper looper = Looper.myLooper();
        if (looper == null) { sSession = 0L; nClose(s); return; }
        sWindow = s;
        sWindowGl = false;
        sHidden = false;
        HostBootstrap.giveWindowFocus(decor);
        HostBootstrap.followKeepScreenOn();
        final MessageQueue mq = looper.getQueue();
        final Choreographer choreo = Choreographer.getInstance();
        nSetVsyncDelivered(s);  // frames are paced by the compositor's wp_presentation from here

        // Re-posting traversal: runs in the TRAVERSAL phase, after Compose recomposes (ANIMATION).
        final Method postCallback = resolvePostCallback();
        // Asynchronous, as Android's vsync is: it must not wait behind a sync barrier. A
        // ViewRootImpl of an added window posts one when a view of it invalidates, and it stays
        // until the next frame; a retry queued behind it would be the frame that never comes.
        final Handler handler = Handler.createAsync(looper);
        final Runnable[] vsyncRetry = new Runnable[1];
        final Runnable[] traversal = new Runnable[1];
        final long[] frameMs = new long[1];  // the time of the last tick's frame
        traversal[0] = new Runnable() {
            @Override public void run() {
                if (sSession != s) return;  // the window is closed
                frameMs[0] = android.view.animation.AnimationUtils.currentAnimationTimeMillis();
                // Back a lazily-created video SurfaceView (media3 PlayerView) with a real Surface so
                // ExoPlayer stops rendering to a PlaceholderSurface (which skips every frame) — before
                // the traversal, so the surfaceCreated it fires is reflected this frame.
                // The Activity on top now, which is not the one this loop was started
                // with once the app has started another: its SurfaceView is the one to back,
                // or that of an Activity on screen under it.
                if (!HostBootstrap.keepsLastPicture()) {
                    final View shown = HostBootstrap.currentTopDecorView();
                    final View top = shown != null ? shown : decor;
                    HostBootstrap.prepareWindows(top);
                    nTraverse(s);
                }
                postTraversal(choreo, postCallback, traversal[0]);
                // Clocked here too, where no compositor event may come to clock the next
                // traversal: nothing was committed (the idle gate found nothing changed, or a
                // pre-draw listener cancelled the draw, as a splash screen holding its first
                // frame does), or the frame was dropped and its frame callback rides a commit
                // with no buffer, which the presenter takes after a while without the callback.
                // At most once a refresh (the cap in clockVsync); after a frame committed as
                // usual nothing is ready yet, and this returns at once.
                clockVsync(s, handler, vsyncRetry[0]);
            }
        };

        final long[] lastCancel = new long[1];
        // Where no frame comes (the compositor asks for none), the same from the events and
        // the retry below: the sync barrier of a scheduled traversal would hold back every
        // message posted since, a click or the home gesture among them.
        final Runnable cancelWithoutFrame = () -> {
            final long now = android.os.SystemClock.uptimeMillis();
            if (now - lastCancel[0] < 100L) return;
            lastCancel[0] = now;
            HostBootstrap.cancelOverlayTraversals();
        };

        // Added windows keep a real ViewRootImpl, which must not traverse: a4l lays them out and
        // draws them. Its scheduled traversal is cancelled in the phase before traversals, on
        // every frame, whether or not this loop's own traversal draws.
        if (postCallback != null) {
            final Runnable[] cancel = new Runnable[1];
            cancel[0] = new Runnable() {
                @Override public void run() {
                    if (sSession != s) return;
                    lastCancel[0] = android.os.SystemClock.uptimeMillis();
                    HostBootstrap.cancelOverlayTraversals();
                    try { postCallback.invoke(choreo, CALLBACK_INSETS_ANIMATION, cancel[0], null); }
                    catch (Throwable ignored) { /* the pass in presentOverlays is what is left */ }
                }
            };
            cancel[0].run();

            // A finger's moves are handed on in the phase for input, before animations, as
            // Android does: a scroll then goes one step a frame.
            final Runnable[] input = new Runnable[1];
            input[0] = new Runnable() {
                @Override public void run() {
                    if (sSession != s) return;
                    try { postCallback.invoke(choreo, CALLBACK_INPUT, input[0], null); }
                    catch (Throwable t) { return; }
                    nInputFrame(s);
                }
            };
            input[0].run();
        }

        // Retry for a vsync the rate cap held back (clockVsync).
        // It also takes the events another thread read off the connection for this
        // queue (a driver's swapchain reads it too): those wake no one, and the frame
        // callback among them would not be seen until something else woke the loop. While
        // nothing comes it asks less and less often, down to four times a second.
        final int[] quiet = new int[1];
        vsyncRetry[0] = new Runnable() {
            @Override public void run() {
                if (sSession != s) return;
                if (!nDispatch(s)) { quitLooper(looper, s); return; }
                cancelWithoutFrame.run();
                final long waitNs = nMaybeDeliverVsync(s);
                if (waitNs <= 0L) { quiet[0] = 0; return; }
                final long ms = (waitNs + 999_999L) / 1_000_000L;
                final int shift = Math.min(quiet[0]++, 3);
                handler.removeCallbacks(this);
                handler.postDelayed(this, Math.min(ms << shift, 250L));
            }
        };

        // The Wayland fd on the Looper: drain events, then clock a vsync if the compositor is
        // ready and a frame was requested (by Compose's clock or the traversal re-post).
        final MessageQueue.OnFileDescriptorEventListener wlListener =
            new MessageQueue.OnFileDescriptorEventListener() {
                @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                    quiet[0] = 0;
                    if (!nDispatch(s)) { quitLooper(looper, s); return 0; }
                    cancelWithoutFrame.run();
                    clockVsync(s, handler, vsyncRetry[0]);
                    return EVENT_INPUT;
                }
            };
        // DIAG: test taps by the clock (ACL_TEST_TAP with ACL_TEST_MS), on a timer of their
        // own, so a tap does not wait for a traversal it may be the one to cause. Without
        // the two variables nTestTaps returns -1 and nothing is posted.
        final long firstTap = nTestTaps(s);
        if (firstTap >= 0L) {
            final Runnable[] taps = new Runnable[1];
            taps[0] = new Runnable() {
                @Override public void run() {
                    if (sSession != s) return;
                    final long next = nTestTaps(s);
                    clockVsync(s, handler, vsyncRetry[0]);
                    if (next >= 0L) handler.postDelayed(this, Math.max(next, 10L));
                }
            };
            handler.postDelayed(taps[0], Math.max(firstTap, 10L));
        }
        // Back on the screen (showWindow): the whole window is drawn again, and the first
        // vsync clocked, as no event of the compositor's will now.
        sShown = () -> {
            nViewInvalidated();
            clockVsync(s, handler, vsyncRetry[0]);
        };
        final java.util.List<FileDescriptor> watched = new java.util.ArrayList<>();
        watched.add(makeFd(nFd(s)));
        mq.addOnFileDescriptorEventListener(watched.get(0), 0x1 /*EVENT_INPUT*/ | 0x4 /*EVENT_ERROR*/,
                                            wlListener);

        final int repeatFd = nRepeatFd(s);
        if (repeatFd >= 0) {
            final FileDescriptor fd0 = makeFd(repeatFd);
            watched.add(fd0);
            mq.addOnFileDescriptorEventListener(fd0, 0x1 /*EVENT_INPUT*/,
                new MessageQueue.OnFileDescriptorEventListener() {
                    @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                        nDispatchRepeat(s);
                        clockVsync(s, handler, vsyncRetry[0]);
                        return EVENT_INPUT;
                    }
                });
        }

        // Bridge the NDK ALooper into this Java Looper (same as runGl). A bionic library on the main
        // thread — notably Chromium WebView's MessagePumpForUI — schedules its tasks by writing an
        // eventfd on the NDK ALooper, which a4l reimplements SEPARATELY from the Java MessageQueue's
        // native looper, so Looper.loop() never wakes for those tasks. Without this, WebView main-
        // thread async completions (the ServiceWorker registration lookup, navigation URLLoader
        // callbacks) never run and every navigation hangs at progress=10. Watch the ALooper's epoll
        // fd and drain it when it signals; pump once now to flush anything queued during WebView init.
        bridgeNativeLooper();

        // Video HW-plane wake fd: the decode thread signals it after a frame is ready, so we commit
        // video frames as they arrive instead of only on UI frames / input events (idle-UI video
        // would otherwise freeze until the next mouse move). Present-thread only touches Wayland here.
        final int videoFd = nVideoWakeFd(s);
        if (videoFd >= 0) {
            final FileDescriptor fd0 = makeFd(videoFd);
            watched.add(fd0);
            mq.addOnFileDescriptorEventListener(fd0, 0x1 /*EVENT_INPUT*/,
                new MessageQueue.OnFileDescriptorEventListener() {
                    @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                        if (!nPumpVideo(s)) { quitLooper(looper, s); return 0; }
                        clockVsync(s, handler, vsyncRetry[0]);  // a frame callback may have come
                        return EVENT_INPUT;
                    }
                });
        }

        // A tick that came while the last frame was still being drawn left its traversal
        // undone. It runs as soon as that frame is drawn, with the animation clock of its
        // tick: the animations of the frame ran then. Nothing is signalled for a frame in time.
        final int doneFd = nFrameDoneFd(s);
        if (doneFd >= 0) {
            final FileDescriptor fd0 = makeFd(doneFd);
            watched.add(fd0);
            mq.addOnFileDescriptorEventListener(fd0, 0x1 /*EVENT_INPUT*/,
                new MessageQueue.OnFileDescriptorEventListener() {
                    @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                        if (sSession != s) return 0;
                        if (!nFrameDone(s) || HostBootstrap.keepsLastPicture()) return EVENT_INPUT;
                        final boolean locked = lockAnimationClock(frameMs[0]);
                        try {
                            final View shown = HostBootstrap.currentTopDecorView();
                            HostBootstrap.prepareWindows(shown != null ? shown : decor);
                            nTraverse(s);
                        } finally {
                            if (locked) unlockAnimationClock();
                        }
                        clockVsync(s, handler, vsyncRetry[0]);
                        return EVENT_INPUT;
                    }
                });
        }

        // Kick: schedule frame 0 (which requests a vsync) and deliver the first vsync so
        // doFrame — and thus the first composition + traversal — starts.
        postTraversal(choreo, postCallback, traversal[0]);
        clockVsync(s, handler, vsyncRetry[0]);

        try {
            loop();
        } finally {
            sSession = 0L;  // stop routing IME show/hide to a session about to be freed
            sWindow = 0L;
            sHidden = false;
            sShown = null;
            handler.removeCallbacks(vsyncRetry[0]);
            for (FileDescriptor fd : watched) mq.removeOnFileDescriptorEventListener(fd);
            nClose(s);
        }
    }

    // How many exceptions the main loop takes within LOOP_WINDOW_MS before it gives up.
    private static final int LOOP_MAX_FAILURES = 20;
    private static final long LOOP_WINDOW_MS = 10_000;

    /**
     * Runs the main looper, and runs it again after a message throws. The exception is logged
     * as Android's runtime logs it, "FATAL EXCEPTION: main", and the message that threw is
     * gone; the next one is taken up.
     *
     * <p>Android ends the app there. a4l goes on, for the reason its uncaught-exception
     * handler does: the exception is often a4l's own gap, a missing native or an unanswered
     * service, and an app that keeps its window, and what it had got as far as saving, is
     * worth more than one that is gone. Telegram's sign-in ended this way on a missing
     * native in the screen after it, before the session was written.
     *
     * <p>A loop that fails again and again is ended: more than LOOP_MAX_FAILURES within
     * LOOP_WINDOW_MS rethrows.
     */
    private static void loop() {
        int failures = 0;
        long windowStart = android.os.SystemClock.uptimeMillis();
        for (;;) {
            try {
                Looper.loop();
                return;  // the looper was quit
            } catch (WindowDone done) {
                return;
            } catch (RuntimeException | Error t) {
                android.util.Log.e("AndroidRuntime", "FATAL EXCEPTION: main", t);
                final long now = android.os.SystemClock.uptimeMillis();
                if (now - windowStart > LOOP_WINDOW_MS) {
                    windowStart = now;
                    failures = 0;
                }
                if (++failures > LOOP_MAX_FAILURES) {
                    android.util.Log.e("AndroidRuntime", "the main loop failed " + failures
                            + " times in " + (now - windowStart) + " ms; ending");
                    throw t;
                }
            }
        }
    }

    /**
     * GL present (Flutter / SurfaceView): the app renders GL to the toplevel surface itself (Mesa
     * commits), so there is no View-tree traversal here. a4l still owns the main {@link Looper} —
     * Wayland dispatch and the real {@link Choreographer} run on it — and clocks vsync from a
     * timerfd (wp_presentation-aligned on the native side). Ticking the Choreographer is what makes
     * Flutter's VsyncWaiter schedule a frame; Mesa's eglSwapBuffers throttles the actual rendering.
     * Blocks in {@link Looper#loop()} until the compositor closes the toplevel.
     */
    public static void runGl(View decor, int w, int h, String title, String appId) {
        SlowMain.install();
        final long s = nGlOpen(decor, w, h, title, appId);
        if (s == 0L) {
            android.util.Log.w("acl.present", "PresentDriver.runGl: nGlOpen failed (no compositor?)");
            return;
        }
        final Looper looper = Looper.myLooper();
        if (looper == null) { nGlClose(s); return; }
        sWindow = s;
        sWindowGl = true;
        sHidden = false;
        sShown = null;  // the app draws again when it is given its surface back
        HostBootstrap.giveWindowFocus(decor);
        HostBootstrap.followKeepScreenOn();
        final MessageQueue mq = looper.getQueue();
        // What the queue watches for this window: taken off it when the window is closed
        // and the app runs on (presentFromBackground), their session freed by then.
        final java.util.ArrayList<FileDescriptor> watched = new java.util.ArrayList<>();

        // Wayland fd: drain input / xdg / wp_presentation events (false once the toplevel closes).
        final FileDescriptor wlFd = makeFd(nFd(s));
        watched.add(wlFd);
        mq.addOnFileDescriptorEventListener(wlFd, 0x1 /*EVENT_INPUT*/ | 0x4 /*EVENT_ERROR*/,
            new MessageQueue.OnFileDescriptorEventListener() {
                @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                    if (!nDispatch(s)) { quitLooperGl(looper, s); return 0; }
                    return EVENT_INPUT;
                }
            });

        // Vsync timerfd: each tick delivers a vsync to the real Choreographer.
        final int vfd = nGlVsyncFd(s);
        if (vfd >= 0) {
            final FileDescriptor vsyncFd = makeFd(vfd);
            watched.add(vsyncFd);
            mq.addOnFileDescriptorEventListener(vsyncFd, 0x1 /*EVENT_INPUT*/,
                new MessageQueue.OnFileDescriptorEventListener() {
                    @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                        nGlVsync(s);
                        return EVENT_INPUT;
                    }
                });
        }

        // Held-key repeat (if a keyboard is present).
        final int repeatFd = nRepeatFd(s);
        if (repeatFd >= 0) {
            final FileDescriptor keyFd = makeFd(repeatFd);
            watched.add(keyFd);
            mq.addOnFileDescriptorEventListener(keyFd, 0x1 /*EVENT_INPUT*/,
                new MessageQueue.OnFileDescriptorEventListener() {
                    @Override public int onFileDescriptorEvents(FileDescriptor fd, int events) {
                        nDispatchRepeat(s);
                        return EVENT_INPUT;
                    }
                });
        }

        // Bridge this thread's NDK ALooper into the Java Looper. Flutter's merged platform+UI task
        // runner posts its frame/microtask timerfd onto this (app main) thread's NDK ALooper, which
        // Looper.loop() below does not otherwise service — so Dart's warm-up frame never runs. Watch
        // the ALooper's epoll fd and drain it when it signals, then pump once now to flush the tasks
        // (warm-up frame, binding microtasks) already queued during engine startup before we park.
        if (!bridgeNativeLooper()) {
            android.util.Log.w("acl.present", "PresentDriver.runGl: NDK ALooper bridge unavailable "
                    + "(fd=-1); Flutter UI tasks will not pump");
        }

        try {
            loop();
        } finally {
            sWindow = 0L;
            sHidden = false;
            for (FileDescriptor fd : watched) mq.removeOnFileDescriptorEventListener(fd);
            nGlClose(s);
        }
    }

    private static void postTraversal(Choreographer c, Method postCallback, Runnable r) {
        if (postCallback != null) {
            try { postCallback.invoke(c, CALLBACK_TRAVERSAL, r, null); return; }
            catch (Throwable ignored) { /* fall through to the public API */ }
        }
        // Fallback (no hidden postCallback): a frame callback runs in the ANIMATION phase —
        // same-phase as Compose, so ordering is by post time rather than strictly after.
        c.postFrameCallback(new Choreographer.FrameCallback() {
            @Override public void doFrame(long frameTimeNanos) { r.run(); }
        });
    }

    // AnimationUtils' clock, held as the Choreographer holds it for a frame: what a view reads
    // in its draw (OverScroller, an Animation) is then the frame's time, not the clock's.
    private static boolean lockAnimationClock(long ms) {
        try {
            android.view.animation.AnimationUtils.class
                    .getMethod("lockAnimationClock", long.class).invoke(null, ms);
            return true;
        } catch (Throwable t) {
            return false;
        }
    }

    private static void unlockAnimationClock() {
        try {
            android.view.animation.AnimationUtils.class
                    .getMethod("unlockAnimationClock").invoke(null);
        } catch (Throwable ignored) { /* it was locked, so it is there */ }
    }

    private static Method resolvePostCallback() {
        try {
            Method m = Choreographer.class.getMethod("postCallback", int.class, Runnable.class,
                                                     Object.class);
            m.setAccessible(true);
            return m;
        } catch (Throwable t) {
            return null;
        }
    }

    // The main looper cannot be quit (it throws); in that case tear down and exit the process,
    // mirroring the old present loop returning and ending the run. A quittable looper unblocks
    // Looper.loop() so the caller's finally runs nClose.
    /**
     * Clock a vsync if one is due. The rate cap may hold it back for part of a refresh period;
     * the compositor has by then sent its frame callback and will send nothing more, so the wait
     * is a timed retry on this looper. At most one retry is queued.
     */
    private static void clockVsync(long s, Handler handler, Runnable retry) {
        final long waitNs = nMaybeDeliverVsync(s);
        if (waitNs <= 0L) return;
        handler.removeCallbacks(retry);
        handler.postDelayed(retry, (waitNs + 999_999L) / 1_000_000L);
    }

    private static void quitLooper(Looper looper, long s) {
        try {
            looper.quitSafely();
        } catch (Throwable t) {
            nClose(s);
            System.exit(0);
        }
    }

    // The same for the GL present, whose session nGlClose ends.
    private static void quitLooperGl(Looper looper, long s) {
        try {
            looper.quitSafely();
        } catch (Throwable t) {
            nGlClose(s);
            System.exit(0);
        }
    }

    // MessageQueue.addOnFileDescriptorEventListener takes a java.io.FileDescriptor; wrap the raw
    // integer fd. Android exposes FileDescriptor.setInt$(int); fall back to the private field.
    private static FileDescriptor makeFd(int fd) {
        FileDescriptor jfd = new FileDescriptor();
        try {
            Method setInt = FileDescriptor.class.getDeclaredMethod("setInt$", int.class);
            setInt.setAccessible(true);
            setInt.invoke(jfd, fd);
            return jfd;
        } catch (Throwable ignored) { /* try the field */ }
        for (String name : new String[] { "descriptor", "fd" }) {
            try {
                Field f = FileDescriptor.class.getDeclaredField(name);
                f.setAccessible(true);
                f.setInt(jfd, fd);
                return jfd;
            } catch (Throwable ignored) { /* next candidate */ }
        }
        return jfd;
    }
}
