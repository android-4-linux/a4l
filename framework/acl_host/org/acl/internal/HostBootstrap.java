// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l host-ART runtime bootstrap; Android SDK behavioral (ServiceManager/Binder
// degradation for a no-Binder single-process host, ADR-3; minimal Context for View
// construction). No GPL-3.0 sources.
//
// The framework environment an unmodified app expects the runtime/ActivityThread to have set
// up before its code runs, provided by a4l for the host-ART app path (ADR-1). a4l injects
// this class onto the classpath and calls init() at boot; the view host builds Views with
// newContext(). Keeps apps pure (they provide only a View), unlike the earlier fixture that
// did this setup itself.
//
// The ServiceManager/Binder seed needs java.lang.reflect.Proxy + an InvocationHandler, which
// is impractical to build from pure JNI — hence this Java helper.
package org.acl.internal;

import android.content.ContextWrapper;
import android.content.res.Resources;

public final class HostBootstrap {
    private HostBootstrap() {}

    private static boolean sInited = false;
    // The app's manifest theme (style resId), applied to every app Context's theme.
    private static int appThemeResId = 0;

    /** Set the app's manifest theme resId; applied when a Context resolves its theme. */
    public static void setAppTheme(int resId) { appThemeResId = resId; }
    // The theme to apply to the app Context + Activity + window decor: the manifest's app theme,
    // or a full framework default (DeviceDefault has the complete android:attr set) when the app
    // declares none. Used consistently so the Activity, its window, and inflated views agree.
    static int defaultAppTheme() {
        return appThemeResId != 0 ? appThemeResId
                                  : android.R.style.Theme_DeviceDefault_Light_DarkActionBar;
    }

    // Drain the main Looper's currently-pending messages (non-blocking). The GPU present loop
    // is a native frame loop, not Looper.loop(), so Handler-posted work never runs on its own —
    // but Jetpack Compose's recomposer (and other async framework work) posts its continuations
    // to the main Handler. Pump them each frame (after Choreographer.doFrame) so the composition
    // completes before measure/layout, which would otherwise block. Bounded; stops when idle.
    /**
     * The root's ViewTreeObserver for one traversal, in ViewRootImpl.performTraversals' order:
     * global layout when the tree was laid out, pre-draw, then draw. Returns true when a
     * pre-draw listener cancelled the draw.
     */
    public static boolean dispatchTreeObserver(android.view.View root, boolean didLayout) {
        final android.view.ViewTreeObserver observer = root.getViewTreeObserver();
        if (didLayout) {
            // A view added to the tree asks for a layout, so this is when a new SurfaceView
            // can have appeared.
            dropSurfaceViewPreDraw(root, observer);
            observer.dispatchOnGlobalLayout();
        } else {
            // One put in by a container that lays its children out itself asks for none.
            keepSurfaces();
        }
        if (observer.dispatchOnPreDraw()) return true;
        startLayoutTransitions(root);
        stampDrawingTime(root);
        observer.dispatchOnDraw();
        return false;
    }

    // A ViewGroup with a LayoutTransition (android:animateLayoutChanges) sets its animations up
    // during layout and leaves them with the window's ViewRootImpl, which starts them when the
    // frame is about to be drawn. Until they have run the group takes no layout at all. Nothing
    // started them here: the group stayed as it was at its first change, such as a list that
    // opens at a tap and showed nothing.
    private static java.lang.reflect.Field sPendingTransitions;
    private static java.lang.reflect.Method sStartTransition;
    private static int sTransitionFailures;
    private static void startLayoutTransitions(android.view.View root) {
        try {
            final Object vri = hollowRootOf(root);
            if (vri == null) return;
            if (sStartTransition == null) {
                final java.lang.reflect.Field f = Class.forName("android.view.ViewRootImpl")
                        .getDeclaredField("mPendingTransitions");
                f.setAccessible(true);
                sPendingTransitions = f;
                sStartTransition = android.animation.LayoutTransition.class
                        .getMethod("startChangingAnimations");
            }
            final java.util.List<?> pending = (java.util.List<?>) sPendingTransitions.get(vri);
            if (pending == null || pending.isEmpty()) return;
            final Object[] start = pending.toArray();
            pending.clear();
            for (Object t : start) sStartTransition.invoke(t);
        } catch (Throwable t) {
            if (sTransitionFailures++ < 3)
                System.err.println("acl HostBootstrap: layout transitions: " + t);
        }
    }

    // ViewRootImpl.draw sets AttachInfo.mDrawingTime for the frame, and a4l draws without it.
    // View.getDrawingTime() reads it, and a view Animation (android.view.animation) takes its
    // start time and its progress from it. Left at 0, such an animation starts at 0 and stays
    // on its first frame: a fade-in holds its view at alpha 0.
    private static java.lang.reflect.Field sViewAttachInfo;
    private static java.lang.reflect.Field sAttachDrawingTime;
    private static void stampDrawingTime(android.view.View root) {
        try {
            if (sViewAttachInfo == null) {
                java.lang.reflect.Field v = android.view.View.class.getDeclaredField("mAttachInfo");
                v.setAccessible(true);
                java.lang.reflect.Field t = Class.forName("android.view.View$AttachInfo")
                        .getDeclaredField("mDrawingTime");
                t.setAccessible(true);
                sAttachDrawingTime = t;
                sViewAttachInfo = v;
            }
            Object info = sViewAttachInfo.get(root);
            if (info != null) sAttachDrawingTime.setLong(info, android.os.SystemClock.uptimeMillis());
        } catch (ReflectiveOperationException e) {
            // The fields are the platform's; without them animations keep the old behavior.
        }
    }

    // SurfaceView registers a pre-draw listener of its own that runs updateSurface(). a4l gives
    // a SurfaceView its surface itself (injectSurface, maybeInjectVideoSurface); updateSurface()
    // finds no window surface behind a4l's stand-in ViewRootImpl and tells the app its surface
    // was destroyed. Take that listener off the observer.
    private static java.lang.reflect.Field sSurfaceViewDrawListener;
    private static java.lang.reflect.Field sSurfaceViewHaveFrame;
    private static void dropSurfaceViewPreDraw(android.view.View v,
            android.view.ViewTreeObserver observer) {
        if (v instanceof android.view.SurfaceView) {
            keepSurface((android.view.SurfaceView) v, observer);
        } else if (v instanceof android.view.ViewGroup) {
            final android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++)
                dropSurfaceViewPreDraw(g.getChildAt(i), observer);
        }
    }

    // Takes the listener of one view off, and mHaveFrame back, which the listener sets when it
    // has run: with it set, every later layout of the view runs updateSurface() as well.
    private static void keepSurface(android.view.SurfaceView sv,
            android.view.ViewTreeObserver observer) {
        try {
            if (sSurfaceViewDrawListener == null) {
                java.lang.reflect.Field f =
                        android.view.SurfaceView.class.getDeclaredField("mDrawListener");
                f.setAccessible(true);
                sSurfaceViewHaveFrame =
                        android.view.SurfaceView.class.getDeclaredField("mHaveFrame");
                sSurfaceViewHaveFrame.setAccessible(true);
                sSurfaceViewDrawListener = f;
            }
            observer.removeOnPreDrawListener((android.view.ViewTreeObserver.OnPreDrawListener)
                    sSurfaceViewDrawListener.get(sv));
            sSurfaceViewHaveFrame.setBoolean(sv, false);
        } catch (Throwable t) {
            android.util.Log.w("acl", "SurfaceView pre-draw listener: " + t);
        }
    }

    // The same for the views that have a surface from a4l. Jetpack Compose lays the views it
    // hosts out itself, while it draws, and the window is not laid out for them: their
    // listener was still there at the next frame, and the surface went at the next resize.
    private static void keepSurfaces() {
        final android.view.SurfaceView video = sVideoSv != null ? sVideoSv.get() : null;
        if (video != null) keepSurface(video, video.getViewTreeObserver());
        final android.view.SurfaceView gl = sGlPlaneSv != null ? sGlPlaneSv.get() : null;
        if (gl != null) keepSurface(gl, gl.getViewTreeObserver());
        for (android.view.SurfaceView sv : sInTree.keySet()) {
            keepSurface(sv, sv.getViewTreeObserver());
        }
    }

    public static void pumpMainLooper(int maxIters) {
        try {
            android.os.Looper looper = android.os.Looper.getMainLooper();
            if (looper == null) return;
            android.os.MessageQueue q = looper.getQueue();
            java.lang.reflect.Method isIdle = android.os.MessageQueue.class.getMethod("isIdle");
            java.lang.reflect.Method loopOnce = android.os.Looper.class.getDeclaredMethod(
                    "loopOnce", android.os.Looper.class, long.class, int.class);
            loopOnce.setAccessible(true);
            for (int i = 0; i < maxIters; i++) {
                if (Boolean.TRUE.equals(isIdle.invoke(q))) break;  // nothing due
                Object cont = loopOnce.invoke(null, looper, 0L, -1);
                if (Boolean.FALSE.equals(cont)) break;  // looper asked to quit
            }
        } catch (Throwable ignored) {
        }
    }

    // Seed the default typefaces from a4l's bundled font. The system font map is normally
    // pushed to the process by the framework at boot (SharedMemory); a standalone run has
    // none, leaving Typeface.DEFAULT/sDefaults null, so create()/text rendering would NPE.
    // Build one Typeface (via the a4l graphics Font/Typeface natives) and install it as the
    // default + the common family names. Runs once, after the graphics natives are registered.
    public static void seedTypefaces() {
        try {
            Class<?> tfc = Class.forName("android.graphics.Typeface");
            // Build the default Typeface directly from a4l's bundled native SkTypeface:
            // nativeCreateFromArray(empty) returns default_typeface(), then wrap it with the
            // private Typeface(long) ctor. Avoids Typeface.createFromFile's Java font-loading
            // path (Font.Builder mmap), which fails silently on this host and returns DEFAULT.
            java.lang.reflect.Method createArr = tfc.getDeclaredMethod(
                    "nativeCreateFromArray", long[].class, long.class, int.class, int.class);
            createArr.setAccessible(true);
            long ni = (Long) createArr.invoke(null, new long[0], 0L, 400, 0);
            java.lang.reflect.Constructor<?> ctor = tfc.getDeclaredConstructor(long.class);
            ctor.setAccessible(true);
            Object tf = ctor.newInstance(ni);
            if (tf == null) return;
            java.lang.reflect.Method setDefault = tfc.getDeclaredMethod("setDefault", tfc);
            setDefault.setAccessible(true);
            setDefault.invoke(null, tf);
            // Public static final Typeface fields — set via the native (bypasses final).
            java.lang.reflect.Method force =
                    tfc.getDeclaredMethod("nativeForceSetStaticFinalField", String.class, tfc);
            force.setAccessible(true);
            for (String f : new String[]{"DEFAULT", "DEFAULT_BOLD", "SANS_SERIF", "SERIF", "MONOSPACE"})
                force.invoke(null, f, tf);
            Object arr = java.lang.reflect.Array.newInstance(tfc, 4);
            for (int i = 0; i < 4; i++) java.lang.reflect.Array.set(arr, i, tf);
            java.lang.reflect.Field sDefaults = tfc.getDeclaredField("sDefaults");
            sDefaults.setAccessible(true);
            sDefaults.set(null, arr);
            // Distinct serif + monospace families so Typeface.create("serif"/"monospace") and
            // styled text (e.g. <tt>, code views) don't all render as the sans default. Probe real
            // font files on the host / AOSP tree (no in-tree font vendoring — mirrors the native
            // default_typeface() candidate list); fall back to the sans default if none is found.
            // Each is loaded via the graphics native nTypefaceFromPath (SkTypeface::MakeFromFile).
            // Per-script glyph fallback (CJK, emoji) needs a fonts.xml -> SkFontMgr collection in
            // graphics_jni; still future. See docs/font-scope.md.
            Object serif = firstTypeface(new String[]{
                    System.getenv("ACL_FONT_SERIF"),
                    "/usr/share/fonts/google-noto-vf/NotoSerif[wght].ttf",
                    "/usr/share/fonts/liberation-serif/LiberationSerif-Regular.ttf",
                    "/usr/share/fonts/liberation-serif-fonts/LiberationSerif-Regular.ttf",
                    "/usr/share/fonts/dejavu-serif-fonts/DejaVuSerif.ttf",
                    "/usr/share/fonts/truetype/dejavu/DejaVuSerif.ttf",
            });
            if (serif == null) serif = tf;
            Object mono = firstTypeface(new String[]{
                    System.getenv("ACL_FONT_MONO"),
                    "/usr/share/fonts/adwaita-mono-fonts/AdwaitaMono-Regular.ttf",
                    "/usr/share/fonts/google-noto-vf/NotoSansMono[wght].ttf",
                    "/usr/share/fonts/liberation-mono-fonts/LiberationMono-Regular.ttf",
                    "/usr/share/fonts/dejavu-sans-mono-fonts/DejaVuSansMono.ttf",
                    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
            });
            if (mono == null) mono = tf;

            java.lang.reflect.Field smf = tfc.getDeclaredField("sSystemFontMap");
            smf.setAccessible(true);
            Object mapObj = smf.get(null);
            if (mapObj instanceof java.util.Map) {
                @SuppressWarnings("unchecked")
                java.util.Map<String, Object> m = (java.util.Map<String, Object>) mapObj;
                // sans-serif and its weight/name aliases (fonts.xml sans family).
                for (String n : new String[]{"sans-serif", "default", "arial", "helvetica",
                        "sans-serif-medium", "sans-serif-light", "sans-serif-condensed",
                        "sans-serif-condensed-light", "sans-serif-condensed-medium",
                        "sans-serif-black", "sans-serif-thin", "cursive", "casual"})
                    m.put(n, tf);
                // serif family + serif-like aliases.
                for (String n : new String[]{"serif", "georgia", "baskerville", "palatino",
                        "goudy", "fantasy", "times", "times new roman"})
                    m.put(n, serif);
                // monospace family + mono aliases.
                for (String n : new String[]{"monospace", "sans-serif-monospace", "serif-monospace",
                        "courier", "courier new", "monaco"})
                    m.put(n, mono);
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: seedTypefaces failed: " + t);
        }
    }

    // Build a Typeface from the first existing font file in `candidates`, via the graphics
    // Font/FontFamily/Typeface natives (path route -> SkTypeface::MakeFromFile), bypassing the
    // framework's Font.Builder(File) mmap/validation path (which fails silently on this host and
    // yields DEFAULT). Returns null if no candidate loads. See seedTypefaces()'s NOTE.
    // a4l graphics native: SkTypeface::MakeFromFile(path) -> Typeface native handle (an
    // SkTypeface*). Bound by the runtime from libacl_graphics_jni (acl_typeface_from_path). This
    // is the dedicated, non-@CriticalNative entry the framework's own font-loading path lacks on
    // this host (Typeface.createFromFile returns DEFAULT; the Font$Builder natives segfault when
    // driven reflectively). Returns 0 if unbound or the file can't be loaded. See docs/font-scope.md.
    static native long nTypefaceFromPath(String path);

    private static Object firstTypeface(String[] candidates) {
        Class<?> tfc;
        java.lang.reflect.Constructor<?> ctor;
        try {
            tfc = Class.forName("android.graphics.Typeface");
            ctor = tfc.getDeclaredConstructor(long.class);
            ctor.setAccessible(true);
        } catch (Throwable t) {
            return null;
        }
        for (String path : candidates) {
            if (path == null || path.isEmpty()) continue;
            if (!new java.io.File(path).exists()) continue;
            try {
                long handle = nTypefaceFromPath(path);
                if (handle != 0) {
                    Object tf = ctor.newInstance(handle);
                    if (tf != null) {
                        System.err.println("acl HostBootstrap: loaded typeface " + path);
                        return tf;
                    }
                }
            } catch (Throwable t) {
                // try the next candidate
            }
        }
        return null;
    }

    /** Idempotent: prepare the main Looper and seed a no-Binder ServiceManager. */
    public static synchronized void init() {
        if (sInited) return;
        sInited = true;
        // Report a normal app uid from Process.myUid() (= Os.getuid()) before any framework code
        // runs. On a4l the app runs as the host user; a uid-1000 user collides with SYSTEM_UID, so
        // WebViewFactory and other myUid()==SYSTEM_UID gates misfire. See AclOs.
        AclOs.install();
        // Asks for the working directory once. On Android the zygote has done it; a process
        // that shut itself in a sandbox first (Chrome's, for pages) is refused, for good.
        java.nio.file.FileSystems.getDefault();
        BluetoothBridge.setBroadcaster(HostBootstrap::deliverBroadcast);
        BluetoothBridge.setPermissions(HostPermissions::mayBluetooth);
        // Reflective: this file compiles against the framework's ConnectivityManager.
        try {
            final java.util.function.Consumer<android.content.Intent> b =
                    HostBootstrap::deliverBroadcast;
            Class.forName("android.net.ConnectivityManager")
                    .getMethod("setBroadcaster", java.util.function.Consumer.class)
                    .invoke(null, b);
        } catch (ReflectiveOperationException e) {
            android.util.Log.w("acl.net", "no CONNECTIVITY_ACTION broadcasts: " + e);
        }
        BluetoothBridge.setPairingUi(new BluetoothPairingUi());
        // An exception no thread caught is logged as Android's runtime logs it ("FATAL
        // EXCEPTION: <thread>"), from a pre-handler and again from the default handler for a
        // caller that goes to the handler directly, as kotlinx.coroutines does.
        //
        // Android then ends the process. This default handler does not: the thread ends and
        // the app goes on, as it did before there was a handler here. An exception on a
        // worker is often a4l's own gap, and an app that would have shown its screen is worth
        // more than one that is gone. An app's own handler still does what it does; a crash
        // reporter chains to this one and, finding one, does not end the process itself.
        try {
            final Throwable[] logged = {null};
            final Thread.UncaughtExceptionHandler log = (thread, error) -> {
                synchronized (logged) {
                    if (logged[0] == error) return;
                    logged[0] = error;
                }
                android.util.Log.e("AndroidRuntime",
                        "FATAL EXCEPTION: " + thread.getName(), error);
            };
            // Hidden in libcore, so it is not in the jar this compiles against.
            Thread.class.getMethod("setUncaughtExceptionPreHandler",
                    Thread.UncaughtExceptionHandler.class).invoke(null, log);
            Thread.setDefaultUncaughtExceptionHandler(log);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: uncaught-exception logging not set: " + t);
        }
        // ACL_EXIT_STACKS=1: when the process exits, print the stack of the thread that is in
        // Runtime.exit, to name who ended it. A shutdown hook runs while that thread waits.
        if ("1".equals(System.getenv("ACL_EXIT_STACKS"))) {
            Runtime.getRuntime().addShutdownHook(new Thread(() -> {
                for (java.util.Map.Entry<Thread, StackTraceElement[]> e
                        : Thread.getAllStackTraces().entrySet()) {
                    boolean exiting = false;
                    for (StackTraceElement f : e.getValue()) {
                        exiting |= "java.lang.Runtime".equals(f.getClassName())
                                && "exit".equals(f.getMethodName());
                    }
                    if (!exiting) continue;
                    System.err.println("acl exit: called on thread " + e.getKey().getName());
                    for (StackTraceElement f : e.getValue()) {
                        System.err.println("acl exit:   at " + f);
                    }
                }
            }, "acl-exit-stacks"));
        }
        try {
            if (android.os.Looper.myLooper() == null) android.os.Looper.prepareMainLooper();
        } catch (Throwable ignored) {
        }
        try {
            seedNoBinderServiceManager();
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: ServiceManager seed failed: " + t);
        }
        // Binder to one other a4l process over a socket it inherited (#155). Set by whatever
        // started both; nothing sets it for an ordinary run.
        String linkFd = System.getenv("ACL_BINDER_LINK_FD");
        if (linkFd != null) {
            try {
                int fd = Integer.parseInt(linkFd.trim());
                if (fd > 2) BinderLink.start(fd);
            } catch (NumberFormatException | UnsatisfiedLinkError e) {
                System.err.println("acl HostBootstrap: no binder link: " + e);
            }
        }
        // The app broker's connection, which a4l made when it registered the app
        // (src/broker/broker.h): links to other apps are made through it.
        String brokerFd = System.getenv("ACL_BROKER_FD");
        if (brokerFd != null) {
            try {
                int fd = Integer.parseInt(brokerFd.trim());
                if (fd > 2) BinderLink.startBroker(fd);
            } catch (NumberFormatException | UnsatisfiedLinkError e) {
                System.err.println("acl HostBootstrap: no broker: " + e);
            }
        }
        seedHeapProperties();
        seedTimeZone();
        seedTelephonyFrameworkInitializer();
        seedMediaFrameworkInitializer();
        seedMimeMap();
        seedSqliteDefaults();
        // Register the AndroidKeyStore JCE provider before app code runs: apps do
        // KeyStore.getInstance("AndroidKeyStore") / KeyGenerator.getInstance(_, "AndroidKeyStore")
        // during startup (Telegram's FingerprintController), which NPE/throw with no provider.
        AclKeyStoreProvider.install();
        seedContentService();
        seedVirtualInputDevice();
    }

    // ── WebView (Stage 1): install a vendored Chromium WebView provider ───────────────────────────
    // a4l has no WebViewUpdateService/Binder, so the normal WebViewFactory.getProvider() path (ask the
    // update service which package to use -> ClassLoader over its APK -> load native -> Class.forName
    // the factory -> create) cannot run. Instead, when ACL_WEBVIEW_APK points at a Chromium WebView APK
    // (e.g. AOSP external/chromium-webview/prebuilt/x86_64/webview.apk), build the provider here and set
    // WebViewFactory.sProviderInstance directly — getProvider() then returns it and never touches the
    // update service. The 96MB libwebviewchromium.so loads through a4l's bionic linker (ACL_BIONIC_LINKER).
    // Opt-in (unset -> no-op), and eager: an app that wants WebView pays the load; others are untouched.
    private static boolean sWebViewInstalled;
    static android.content.pm.PackageInfo sWebViewPackageInfo;  // the vendored WebView pkg (AppPackageManager)
    static synchronized void installWebViewProvider() {
        if (sWebViewInstalled) return;
        final String apkPath = System.getenv("ACL_WEBVIEW_APK");
        if (apkPath == null || apkPath.isEmpty()) return;  // not configured
        if (!new java.io.File(apkPath).exists()) {
            System.err.println("acl WebView: ACL_WEBVIEW_APK not found: " + apkPath);
            return;
        }
        sWebViewInstalled = true;
        // LAZY arm: publish a Proxy over WebViewFactoryProvider as sProviderInstance now, but defer the
        // heavy work (extract + load the ~96MB libwebviewchromium.so, spin up chromium's browser process)
        // until the app actually TOUCHES WebView — the first provider method call (WebView.<init> ->
        // createWebView, or WebSettings/CookieManager/WebStorage). Non-WebView apps that merely reference
        // android.webkit.* (many do, via bundled libraries) never call a provider method, so they pay
        // nothing. That makes it safe for run-apk to auto-set ACL_WEBVIEW_APK for EVERY app — no manual
        // env, no cost to non-WebView apps. On the first call, loadWebViewProviderReal() builds the real
        // provider. With ACL_WEBVIEW_VULKAN it replaces sProviderInstance, so getProvider() bypasses
        // this proxy for good; without, the proxy stays to set each new WebView to draw in software.
        try {
            Class<?> ifaceCls = Class.forName("android.webkit.WebViewFactoryProvider");
            Object proxy = java.lang.reflect.Proxy.newProxyInstance(
                    ifaceCls.getClassLoader(), new Class<?>[]{ifaceCls},
                    new LazyWebViewProvider(apkPath));
            setStaticField(Class.forName("android.webkit.WebViewFactory"), "sProviderInstance", proxy);
            // The installed WebView package, before the engine loads: WebView.getCurrentWebViewPackage
            // reads WebViewFactory's loaded package, and with no update service to ask after it,
            // said null until a WebView was first made. An app asks before it makes one: Microsoft's
            // OneAuth (Teams' sign-in) took null for "WebView is not installed" and gave up. The
            // full PackageInfo replaces this one when the engine loads.
            setStaticField(Class.forName("android.webkit.WebViewFactory"), "sPackageInfo",
                    WebViewApk.read(apkPath, null));
            System.err.println("acl WebView: lazy provider armed (chromium loads on first WebView use)");
        } catch (Throwable t) {
            System.err.println("acl WebView: lazy provider arm failed: " + t);
            t.printStackTrace();
        }
    }

    // The InvocationHandler behind the lazy WebView provider proxy: on the first method call it loads the
    // real chromium provider (serialized so the ~96MB engine loads exactly once), then delegates to it.
    private static final class LazyWebViewProvider implements java.lang.reflect.InvocationHandler {
        private final String apkPath;
        private Object real;
        private boolean tried;
        LazyWebViewProvider(String apkPath) { this.apkPath = apkPath; }
        @Override public Object invoke(Object proxy, java.lang.reflect.Method m, Object[] args)
                throws Throwable {
            synchronized (this) {
                if (!tried) { tried = true; real = loadWebViewProviderReal(apkPath); }
            }
            if (real == null)
                throw new UnsupportedOperationException("acl: WebView provider failed to load");
            final Object r;
            try {
                r = m.invoke(real, args);
            } catch (java.lang.reflect.InvocationTargetException e) {
                throw e.getCause();
            }
            if ("createWebView".equals(m.getName()) && args != null
                    && args.length > 0 && args[0] instanceof android.webkit.WebView) {
                if (!WEBVIEW_VULKAN) drawInSoftware((android.webkit.WebView) args[0]);
                if (WEBVIEW_DIAG) logPages((android.webkit.WebView) args[0]);
            }
            return r;
        }
    }

    // Set: the WebView is one built to draw through a4l's Vulkan functor, and draws as it chooses.
    static final boolean WEBVIEW_VULKAN = System.getenv("ACL_WEBVIEW_VULKAN") != null;

    // DIAG (ACL_WEBVIEW_DIAG=1): each page an app's WebView comes to, by site and path. What is
    // after them can sign a user in, and a long part of a path can be a key: neither is logged.
    // Looked for four times a second, so one that is left sooner may be missed.
    private static final boolean WEBVIEW_DIAG = "1".equals(System.getenv("ACL_WEBVIEW_DIAG"));

    private static void logPages(android.webkit.WebView view) {
        final java.lang.ref.WeakReference<android.webkit.WebView> ref =
                new java.lang.ref.WeakReference<>(view);
        final android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        h.postDelayed(new Runnable() {
            private boolean attached;
            private String last = "";
            @Override public void run() {
                final android.webkit.WebView wv = ref.get();
                if (wv == null || (attached && !wv.isAttachedToWindow())) return;
                attached |= wv.isAttachedToWindow();
                final String at = pageOf(wv.getUrl());
                if (!at.equals(last)) {
                    last = at;
                    android.util.Log.i("acl", "WebView page: " + at);
                }
                h.postDelayed(this, 250);
            }
        }, 250);
    }

    static String pageOf(String url) {
        if (url == null) return "none";
        final android.net.Uri u = android.net.Uri.parse(url);
        if (u.getHost() == null) return u.getScheme() + ":";
        final StringBuilder to = new StringBuilder(u.getScheme() + "://" + u.getHost());
        for (String part : u.getPathSegments())
            to.append('/').append(part.length() > 40 || part.indexOf('@') >= 0
                    ? "(" + part.length() + " characters)" : part);
        return to.toString();
    }

    // An app's WebView draws through a software layer, as a4l's own tab does (BrowserActivity):
    // the AOSP prebuilt WebView draws nothing through a4l's hardware path, and Teams' sign-in
    // page was a white screen. Set once the view is attached, since the WebView has no provider
    // to take a layer while it is being made; an app's own later setLayerType still wins.
    static void drawInSoftware(final android.webkit.WebView wv) {
        wv.post(new Runnable() {
            @Override public void run() {
                if (wv.getLayerType() != android.view.View.LAYER_TYPE_SOFTWARE) {
                    wv.setLayerType(android.view.View.LAYER_TYPE_SOFTWARE, null);
                }
            }
        });
    }

    // The Android ABI directory for a JVM os.arch value, or null for a host no WebView APK has an
    // engine for.
    static String webViewAbi(String osArch) {
        if (osArch == null) return null;
        switch (osArch) {
            case "x86_64": case "amd64": return "x86_64";
            case "aarch64": case "arm64": return "arm64-v8a";
            default: return null;
        }
    }

    // Heavy body (run lazily by LazyWebViewProvider): extract the engine, load it under the WebView
    // classloader, build the chromium provider, and RETURN it (null on failure). It is published as
    // sProviderInstance only with ACL_WEBVIEW_VULKAN (see LazyWebViewProvider).
    private static Object loadWebViewProviderReal(final String apkPath) {
        try {
            java.io.File apk = new java.io.File(apkPath);
            if (!apk.exists()) {
                // An app that ran while the Store updated the WebView: the new version is in
                // another directory, and the one this app was started with is gone.
                final java.io.File now = AppInstaller.newestBase("com.google.android.webview");
                if (now != null && apkPath.startsWith(AppInstaller.packagesDir() + "/")) {
                    return loadWebViewProviderReal(now.getAbsolutePath());
                }
                System.err.println("acl WebView: ACL_WEBVIEW_APK not found: " + apkPath);
                return null;
            }
            // The APK's lib/<abi>/ for this host: the engine is native code.
            final String abi = webViewAbi(System.getProperty("os.arch"));
            if (abi == null) {
                System.err.println("acl WebView: no engine for host architecture "
                        + System.getProperty("os.arch"));
                return null;
            }
            java.io.File libDir = new java.io.File(System.getProperty("java.io.tmpdir"), "acl-webview-lib");
            libDir.mkdirs();
            android.content.pm.PackageInfo pi = WebViewApk.read(apkPath, libDir);
            final String engine = WebViewApk.library(pi.applicationInfo);
            // Extract the native engine (+ chromium linker/crashpad, best-effort) next to it.
            // An engine that is stored in the APK, not compressed, is loaded from where it lies:
            // Google's is 165 MB, and each app had a copy.
            java.io.File soFile = null;
            String inApk = null;
            try (java.util.zip.ZipFile zf = new java.util.zip.ZipFile(apk)) {
                for (String so : new String[]{engine, "libchromium_android_linker.so",
                                              "libcrashpad_handler_trampoline.so"}) {
                    java.util.zip.ZipEntry e = zf.getEntry("lib/" + abi + "/" + so);
                    if (e == null) continue;
                    java.io.File out = new java.io.File(libDir, so);
                    if (so.equals(engine) && System.getenv("ACL_BIONIC_LINKER") != null
                            && WebViewApk.mappable(apkPath, e.getName())) {
                        inApk = apkPath + "!/" + e.getName();
                        soFile = out;
                        out.delete();  // a copy from before
                        continue;
                    }
                    // Extracted again when the APK is newer as well: a rebuilt engine can be
                    // the same size to the byte.
                    if (!out.exists() || out.length() != e.getSize()
                            || out.lastModified() < apk.lastModified()) {
                        try (java.io.InputStream in = zf.getInputStream(e);
                             java.io.OutputStream os = new java.io.FileOutputStream(out)) {
                            byte[] buf = new byte[1 << 16]; int n;
                            while ((n = in.read(buf)) > 0) os.write(buf, 0, n);
                        }
                    }
                    if (so.equals(engine)) soFile = out;
                }
            }
            if (soFile == null) {
                System.err.println("acl WebView: lib/" + abi + "/" + engine + " not in APK");
                return null;
            }
            // ClassLoader over the WebView APK's classes.dex; parent = the framework (boot) loader so
            // android.webkit.* resolves. Native search path = the extracted lib dir.
            ClassLoader parent = android.webkit.WebView.class.getClassLoader();
            // Native search path: the extracted engine dir + a4l's bionic sysroot (where
            // stage-bionic-runtime.sh builds libwebviewchromium_plat_support.so, the draw-functor glue
            // the provider loads via System.loadLibrary).
            String sysroot = System.getenv("ACL_BIONIC_SYSROOT");
            // And the APK's own libraries: Chromium asks for its engine again, by name.
            String libPath = (inApk != null ? apkPath + "!/lib/" + abi + ":" : "")
                    + libDir.getAbsolutePath() + (sysroot != null ? ":" + sysroot : "");
            dalvik.system.DexClassLoader cl = new dalvik.system.DexClassLoader(
                    apkPath, libPath, libPath, parent);
            // Resolve the factory class WITHOUT running its <clinit> (loadClass, not Class.forName), so
            // we can load the native engine first.
            Class<?> factoryCls = cl.loadClass("com.android.webview.chromium.WebViewChromiumFactoryProviderForT");
            // Chromium flags come via ACL_WEBVIEW_ARGS: HostBootstrap marks the app debuggable (see
            // getApplicationInfo) so WebView's CommandLineUtil reads /data/local/tmp/webview-command-line,
            // which run-apk binds with those flags. (Initing org.chromium.base.CommandLine directly is not
            // possible — it is obfuscated in the release APK.)
            // Load the native engine ASSOCIATED WITH the WebView classloader. Runtime.load0(fromClass,
            // path) -> nativeLoad(path, fromClass.getClassLoader(), null), so a4l's bionic-load hook sets
            // the FindClass loader to the WebView loader — Chromium's JNI_OnLoad resolves org.chromium.*
            // (a plain System.load would bind the lib to HostBootstrap's loader and JNI_OnLoad CHECK-fails).
            final String enginePath = inApk != null ? inApk : soFile.getAbsolutePath();
            System.err.println("acl WebView: loading " + enginePath);
            java.lang.reflect.Method load0 = Runtime.class.getDeclaredMethod("load0", Class.class, String.class);
            load0.setAccessible(true);
            load0.invoke(Runtime.getRuntime(), factoryCls, enginePath);
            // The provider ctor reads WebViewFactory.getLoadedPackageInfo() (= sPackageInfo), which the
            // bypassed getWebViewContextAndSetProvider() would have set.
            PackageContext.webViewLoaded(pi, cl);
            sWebViewPackageInfo = pi;  // so AppPackageManager can resolve it
            Class<?> wvf0 = Class.forName("android.webkit.WebViewFactory");
            setStaticField(wvf0, "sPackageInfo", pi);
            // Add the WebView APK to the app's AssetManager as a shared library so it gets a resource
            // package id — WebViewDelegate.getPackageId("com.android.webview") reads that (chromium needs
            // its own resources). getProviderClass() normally does this; we bypassed it.
            //
            // Every Context of the app gets it, not the Application's alone. Chromium loads its
            // resources through the Context a WebView was made with, an Activity as a rule, and
            // each of a4l's has an AssetManager of its own. (WebViewDelegate.addWebViewAssetPath,
            // which Chromium calls for this, goes through ResourcesManager and reaches none of
            // them.) Without it an Activity's Resources do not know Chromium's ids:
            // BitmapFactory.decodeResource returns null for the default video poster, and
            // Chromium ends the process on the NullPointerException that follows.
            addWebViewAssets(apkPath);
            if (sApplication != null) addSharedLibraryAssets(sApplication.getAssets(), apkPath);
            // WebViewDelegate has a package-private no-arg ctor.
            java.lang.reflect.Constructor<?> dctor =
                    Class.forName("android.webkit.WebViewDelegate").getDeclaredConstructor();
            dctor.setAccessible(true);
            Object delegate = dctor.newInstance();
            // WebViewChromiumFactoryProviderForT.create(WebViewDelegate) -> the provider instance.
            java.lang.reflect.Method create = factoryCls.getMethod(
                    "create", Class.forName("android.webkit.WebViewDelegate"));
            Object provider = create.invoke(null, delegate);
            // Publish it so WebViewFactory.getProvider() returns it (skips the update-service path).
            // Published so WebViewFactory.getProvider() returns it (skips the update-service
            // path), except where each WebView made must be set to draw in software: the lazy
            // proxy stays in front for that. Only factory calls go through it, not the
            // WebView's own.
            if (WEBVIEW_VULKAN) {
                setStaticField(Class.forName("android.webkit.WebViewFactory"),
                        "sProviderInstance", provider);
            }
            System.err.println("acl WebView: provider installed (" + factoryCls.getName() + ")");
            return provider;
        } catch (Throwable t) {
            System.err.println("acl WebView: provider install failed: " + t);
            t.printStackTrace();
            return null;
        }
    }

    // KeyCharacterMap.load(VIRTUAL_KEYBOARD) → InputManager.getInputDevice(-1) → null (no input
    // service) → UnavailableException, which takes down PhoneWindow.preparePanel (menu setup) and
    // any KeyEvent character mapping. Seed InputManager's device cache with a virtual keyboard
    // whose KeyCharacterMap is an empty one built via the native parcel format — no native helper:
    // android::KeyCharacterMap::readFromParcel reads {cString name, int type, bool overlay, and
    // three int counts}; writeCString("") is four zero bytes == writeInt(0), and writeBool ==
    // writeInt32, so the whole record is a run of ints.
    private static void seedVirtualInputDevice() {
        try {
            android.os.Parcel p = android.os.Parcel.obtain();
            p.writeInt(0);  // loadFileName "" (writeCString)
            p.writeInt(4);  // KeyboardType::FULL
            p.writeInt(0);  // mLayoutOverlayApplied = false
            p.writeInt(0);  // numKeys
            p.writeInt(0);  // numKeysByScanCode
            p.writeInt(0);  // numKeysByUsageCode
            p.setDataPosition(0);
            android.view.KeyCharacterMap kcm = android.view.KeyCharacterMap.CREATOR.createFromParcel(p);
            p.recycle();
            android.view.InputDevice dev = new android.view.InputDevice(
                    android.view.KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, "acl Virtual", 0, 0,
                    "acl-virtual", false, android.view.InputDevice.SOURCE_KEYBOARD,
                    android.view.InputDevice.KEYBOARD_TYPE_ALPHABETIC, kcm,
                    false, false, false, false, false);
            Object im = Class.forName("android.hardware.input.InputManager")
                    .getMethod("getInstance").invoke(null);
            android.util.SparseArray<android.view.InputDevice> devices = new android.util.SparseArray<>();
            devices.put(android.view.KeyCharacterMap.VIRTUAL_KEYBOARD, dev);
            // A non-null mInputDevices makes populateInputDevicesLocked skip the input service.
            setField(im.getClass(), im, "mInputDevices", devices);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: virtual input device seed skipped: " + t);
        }
    }

    // The id of the touchscreen, which every touch a4l makes names. 0 would say that no device
    // made it.
    private static final int TOUCHSCREEN_ID = 1;

    // The touchscreen beside the virtual keyboard, as large as the display. An engine may make
    // its touch input from the list of devices, and has no use for a touch that names none of
    // them.
    private static void seedTouchscreen() {
        try {
            final int source = android.view.InputDevice.SOURCE_TOUCHSCREEN;
            final android.view.InputDevice dev = new android.view.InputDevice(
                    TOUCHSCREEN_ID, 0, 0, "a4l touchscreen", 0, 0, "a4l-touchscreen", false,
                    source, android.view.InputDevice.KEYBOARD_TYPE_NONE,
                    android.view.KeyCharacterMap.load(
                            android.view.KeyCharacterMap.VIRTUAL_KEYBOARD),
                    false, false, false, false, false);
            final java.lang.reflect.Method range = android.view.InputDevice.class
                    .getDeclaredMethod("addMotionRange", int.class, int.class, float.class,
                            float.class, float.class, float.class, float.class);
            range.setAccessible(true);
            range.invoke(dev, android.view.MotionEvent.AXIS_X, source, 0f, DISPLAY_W - 1f,
                    0f, 0f, 0f);
            range.invoke(dev, android.view.MotionEvent.AXIS_Y, source, 0f, DISPLAY_H - 1f,
                    0f, 0f, 0f);
            range.invoke(dev, android.view.MotionEvent.AXIS_PRESSURE, source, 0f, 1f,
                    0f, 0f, 0f);
            range.invoke(dev, android.view.MotionEvent.AXIS_SIZE, source, 0f, 1f, 0f, 0f, 0f);
            final Object im = Class.forName("android.hardware.input.InputManager")
                    .getMethod("getInstance").invoke(null);
            @SuppressWarnings("unchecked")
            final android.util.SparseArray<android.view.InputDevice> devices =
                    (android.util.SparseArray<android.view.InputDevice>)
                            getField(im.getClass(), im, "mInputDevices");
            synchronized (getField(im.getClass(), im, "mInputDevicesLock")) {
                devices.put(TOUCHSCREEN_ID, dev);
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: no touchscreen in the input devices: " + t);
        }
    }

    // ContentResolver.getContentService() reads ServiceManager.getService("content") → null (no
    // Binder), so registerContentObserver/notifyChange NPE — and many views (ListView, TextView's
    // font-scale observer, …) register observers during inflation. Seed an in-process content
    // service (ContentObservers) that keeps the observers and tells them of changes.
    private static void seedContentService() {
        try {
            Class<?> cr = Class.forName("android.content.ContentResolver");
            java.lang.reflect.Field f = cr.getDeclaredField("sContentService");
            f.setAccessible(true);
            if (f.get(null) == null) f.set(null, ContentObservers.service());
            PowerBridge.watchBrightnessWhenObserved();
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: content service seed skipped: " + t);
        }
    }

    // SQLiteGlobal.getDefaultPageSize() does `new StatFs("/data")` unconditionally the first time
    // (before its debug.sqlite.pagesize SystemProperties fallback), which throws on the host (no
    // /data sandbox) and takes down any Room/SQLite open. Pre-seed the cached sDefaultPageSize so
    // that branch is skipped — the value then comes from the property fallback (default 4096).
    private static void seedSqliteDefaults() {
        try {
            Class<?> g = Class.forName("android.database.sqlite.SQLiteGlobal");
            java.lang.reflect.Field f = g.getDeclaredField("sDefaultPageSize");
            f.setAccessible(true);
            if (f.getInt(null) == 0) f.setInt(null, 4096);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: SQLite default-page-size seed skipped: " + t);
        }
    }

    /** A minimal Context sufficient to construct a View (getResources/getMainLooper/…). */
    public static android.content.Context newContext() {
        return new ViewContext();
    }

    /**
     * An app-bound Context: the app's own package + resources (its resources.arsc via an
     * AssetManager over the APK, plus framework-res for android.R.*), so a real Activity's
     * onCreate/setContentView/resource lookups resolve. Managers are minimal stubs. This is
     * the minimal-ContextImpl stand-in (no ActivityThread/LoadedApk).
     */
    public static android.content.Context newAppContext(String apkPath, String frameworkResPath,
                                                        String packageName) {
        sFrameworkResPath = frameworkResPath;
        AppContext c = new AppContext(appResources(apkPath, frameworkResPath), packageName, apkPath);
        sAppContext = c;  // the current app context, for acl-sourced broadcasts (battery/bluetooth)
        return c;
    }

    static AppContext sAppContext;  // NotifyBridge loads a notification's icon with it
    static volatile String sFrameworkResPath;  // framework-res.apk, the platform's manifest

    /** Deliver an acl-sourced Intent to the app context's registered receivers (main thread). */
    public static void deliverBroadcast(android.content.Intent intent) {
        deliverBroadcast(intent, 0);
    }

    private static void deliverBroadcast(final android.content.Intent intent, final int code) {
        final AppContext c = sAppContext;
        if (c == null || intent == null) return;
        if (android.os.Looper.myLooper() == android.os.Looper.getMainLooper()) {
            c.deliverBroadcast(intent, code);
        } else {
            new android.os.Handler(android.os.Looper.getMainLooper())
                    .post(new Runnable() { @Override public void run() { c.deliverBroadcast(intent, code); } });
        }
    }

    // a4l's advertised display — the single source of truth. jvm_vm pushes it from svc::window()
    // (the wl_output mode + density) via setDisplay() before any Context/Resources is built, so
    // android.view.Display (buildDisplayInfo), the Resources Configuration (appConfiguration), and the
    // content-view measure all agree on one size. Defaults cover headless/test runs (no compositor).
    static volatile int DISPLAY_W = 1920, DISPLAY_H = 1080, DISPLAY_DPI = 160;
    public static void setDisplay(int w, int h, int densityDpi) {
        if (w > 0) DISPLAY_W = w;
        if (h > 0) {
            DISPLAY_H = h;
            sKeyboardWindowH = 0;
        }
        if (densityDpi > 0) DISPLAY_DPI = densityDpi;
        if (!sDeviceDensitySet) {
            // The device's own density, which DisplayMetrics reads once, as its class loads.
            // Play reports it as the screen's: with none it was 160, and the Play Store sent
            // every app the pictures for that (mdpi) on a screen of 320.
            sDeviceDensitySet = true;
            android.os.SystemProperties.set("ro.sf.lcd_density", Integer.toString(DISPLAY_DPI));
            if (android.util.DisplayMetrics.DENSITY_DEVICE_STABLE != DISPLAY_DPI) {
                android.util.Log.w("acl", "device density "
                        + android.util.DisplayMetrics.DENSITY_DEVICE_STABLE + ", not " + DISPLAY_DPI);
            }
        }
    }
    private static boolean sDeviceDensitySet;
    // The window's height while the on-screen keyboard has made it lower than the display, 0
    // otherwise. The display and the configuration keep their size then, as on Android.
    private static volatile int sKeyboardWindowH;
    private static int windowHeight() {
        final int h = sKeyboardWindowH;
        return h != 0 ? h : DISPLAY_H;
    }
    // The density the app's Resources were last given: DISPLAY_DPI as it was when they were
    // built, or at the last resizeWindow. 0: none yet. resizeWindow gives them the density
    // again when the two differ (the window's output has another scale now).
    private static int sResourcesDpi;

    // Configuration.uiMode night bits, from the desktop's color-scheme preference (jvm_vm pushes the
    // XDG Settings-portal value via setColorScheme before any Resources is built). 0 = leave unset
    // (portal unavailable → keep the light default); AppCompat FOLLOW_SYSTEM / apps read this to pick
    // the day/night theme.
    static volatile int sNightMode = 0;  // 0 unset, else UI_MODE_NIGHT_YES / _NO
    public static void setColorScheme(int scheme) {
        // XDG color-scheme: 1 = prefer dark, 2 = prefer light. Only an explicit desktop preference
        // overrides uiMode; 0 (no preference) / -1 (portal unavailable) leave it unset so the app's
        // own theme default applies (which is light, as before).
        if (scheme == 1) sNightMode = android.content.res.Configuration.UI_MODE_NIGHT_YES;
        else if (scheme == 2) sNightMode = android.content.res.Configuration.UI_MODE_NIGHT_NO;
    }

    // Config-split APK paths for the running app (ACL_SPLIT_APKS, ':'-separated). An app-bundle
    // install is base.apk + split_config.{density,lang,abi}.apk; a4l runs the base directly and takes
    // the splits here: those `a4l run` admitted (admit_splits in src/shell/main.cpp), which it
    // lists there.
    static String[] splitApkPaths() {
        return listed("ACL_SPLIT_APKS");
    }

    /** The names of splitApkPaths()' splits, in its order ("config.xhdpi"). */
    static String[] splitNames() {
        return listed("ACL_SPLIT_NAMES");
    }

    private static String[] listed(String variable) {
        final String v = System.getenv(variable);
        return v == null || v.isEmpty() ? new String[0] : v.split(":");
    }

    // Build the app's Resources through the framework's ResourcesManager so base.apk + its config
    // splits are stacked into ONE split-aware AssetManager — the same path ActivityThread/LoadedApk
    // use on a real device (splitResDirs). This is how a density drawable / language string that
    // lives only in a split resolves. Doing it via ResourcesManager (not a hand-rolled AssetManager +
    // addAssetPath) is essential: RM owns the process-wide ApkAssets cache, so it merges the tables
    // cleanly instead of a second AssetManager polluting shared state (which broke Firebase init).
    // Reflection-only: getResources / getInstance / CompatibilityInfo.DEFAULT_COMPATIBILITY_INFO are
    // @hide. Returns null on any failure so appResources falls back to the base-only path.
    // Open the BASE apk's AndroidManifest.xml. openXmlResourceParser("AndroidManifest.xml") with no
    // cookie returns the manifest of the FIRST apk in the AssetManager — which, with framework-res, a
    // vendored WebView apk, or config SPLITS loaded, is often NOT the app's base.apk. A config split's
    // manifest declares no <provider>/<application>/<activity>, so those parses silently came back
    // empty: for a bundle app that dropped EVERY ContentProvider, incl. FirebaseInitProvider, and the
    // app then died "Default FirebaseApp is not initialized". Pin the base apk via findCookieForPath.
    static android.content.res.XmlResourceParser openBaseManifest(
            android.content.res.AssetManager am, String baseApkPath) throws java.io.IOException {
        int cookie = 0;
        if (baseApkPath != null) {
            try {
                java.lang.reflect.Method m = am.getClass().getMethod("findCookieForPath", String.class);
                Object c = m.invoke(am, baseApkPath);
                if (c instanceof Integer) cookie = ((Integer) c).intValue();
            } catch (Throwable ignored) { }
        }
        return MergedManifest.of(am, cookie > 0
                ? am.openXmlResourceParser(cookie, "AndroidManifest.xml")
                : am.openXmlResourceParser("AndroidManifest.xml"));
    }

    private static Resources appResourcesViaSplits(String apkPath, String[] splits) {
        try {
            Class<?> rmCls = Class.forName("android.app.ResourcesManager");
            Object rm = rmCls.getMethod("getInstance").invoke(null);
            Class<?> ciCls = Class.forName("android.content.res.CompatibilityInfo");
            Object compat = ciCls.getField("DEFAULT_COMPATIBILITY_INFO").get(null);
            java.lang.reflect.Method m = rmCls.getMethod("getResources",
                    android.os.IBinder.class, String.class, String[].class, String[].class,
                    String[].class, String[].class, Integer.class,
                    android.content.res.Configuration.class, ciCls, ClassLoader.class,
                    java.util.List.class);
            Resources r = (Resources) m.invoke(rm,
                    null,                 // activityToken
                    apkPath,              // resDir (base.apk)
                    splits,               // splitResDirs (the config splits)
                    null, null, null,     // legacyOverlayDirs, overlayPaths, libDirs
                    null,                 // overrideDisplayId -> default display
                    appConfiguration(),   // overrideConfig -> a4l's advertised display config
                    compat,               // CompatibilityInfo.DEFAULT
                    null,                 // classLoader -> system
                    null);                // ResourcesLoaders
            if (r != null) {
                System.out.println("acl HostBootstrap: split-aware resources via ResourcesManager (base + "
                        + splits.length + " config split(s))");
            }
            return r;
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: ResourcesManager split load failed: " + t);
            return null;
        }
    }

    // The AssetManagers made for the app's Contexts, and the WebView APK once Chromium is
    // loaded: it is added to each as a shared library, those there and those made later.
    private static final java.util.Set<android.content.res.AssetManager> sAppAssets =
            java.util.Collections.newSetFromMap(new java.util.WeakHashMap<>());
    private static String sWebViewAssetPath;

    private static void addWebViewAssets(String apkPath) {
        synchronized (sAppAssets) {
            sWebViewAssetPath = apkPath;
            for (android.content.res.AssetManager am : sAppAssets) addSharedLibraryAssets(am, apkPath);
        }
    }

    private static void addSharedLibraryAssets(android.content.res.AssetManager am, String apkPath) {
        try {
            Object cookie = android.content.res.AssetManager.class
                    .getMethod("addAssetPathAsSharedLibrary", String.class).invoke(am, apkPath);
            if (!(cookie instanceof Integer) || ((Integer) cookie).intValue() == 0) {
                System.err.println("acl WebView: " + apkPath + " not added to an AssetManager");
            }
        } catch (Throwable t) {
            System.err.println("acl WebView: addAssetPathAsSharedLibrary failed: " + t);
        }
    }

    private static Resources appResources(String apkPath, String frameworkResPath) {
        sResourcesDpi = DISPLAY_DPI;  // what these Resources are built with
        final Resources r = buildAppResources(apkPath, frameworkResPath);
        if (r != Resources.getSystem()) {
            synchronized (sAppAssets) {
                if (sAppAssets.add(r.getAssets()) && sWebViewAssetPath != null) {
                    addSharedLibraryAssets(r.getAssets(), sWebViewAssetPath);
                }
            }
        }
        return r;
    }

    /** The Resources of another app's APK at {@code apk}, or null where they cannot be read. */
    static Resources otherPackageResources(String apk) {
        try {
            final android.content.res.AssetManager am = new android.content.res.AssetManager();
            if (sFrameworkResPath != null) am.addAssetPath(sFrameworkResPath);  // android.R.*
            return am.addAssetPath(apk) == 0 ? null
                    : new Resources(am, appMetrics(), appConfiguration());
        } catch (RuntimeException e) {
            android.util.Log.w("acl", "resources of " + apk + ": " + e);
            return null;
        }
    }

    private static Resources buildAppResources(String apkPath, String frameworkResPath) {
        // App-bundle install (base + config splits): route through the framework's split-aware
        // ResourcesManager so split-only resources resolve. Single-APK apps (no ACL_SPLIT_APKS) keep
        // the proven hand-rolled path below unchanged.
        String[] splits = splitApkPaths();
        sizeSystemResources();
        if (splits.length > 0) {
            Resources r = appResourcesViaSplits(apkPath, splits);
            if (r != null) return r;
        }
        try {
            android.content.res.AssetManager am =
                    android.content.res.AssetManager.class.getDeclaredConstructor().newInstance();
            java.lang.reflect.Method add =
                    android.content.res.AssetManager.class.getMethod("addAssetPath", String.class);
            if (frameworkResPath != null) add.invoke(am, frameworkResPath);  // android.R.*
            if (apkPath != null) add.invoke(am, apkPath);                    // the app's arsc
            // A Configuration consistent with the advertised display, NOT the bare
            // Resources.getSystem() one (orientation=UNDEFINED, screen dims 0). A config-qualified
            // resource with no default variant — e.g. a layout that exists only as -port/-land/-sw600dp
            // (foss4g2024.schedule's main_layout) — matches nothing under an undefined config, so
            // getLayout() throws Resources$NotFoundException. A real orientation + screen size + density
            // lets the selector pick a variant.
            // Notification.Builder and NotificationManager shrink a notification's large icon
            // to notification_right_icon_size, 48dp: the size of the icon in Android's shade.
            // The desktop draws it larger, so that one dimension answers with NotifyBridge's
            // limit. An app installed as splits takes the other path above and keeps 48dp.
            final int iconSize = Resources.getSystem()
                    .getIdentifier("notification_right_icon_size", "dimen", "android");
            return new Resources(am, appMetrics(), appConfiguration()) {
                @Override public int getDimensionPixelSize(int id) {
                    return id == iconSize && id != 0 ? NotifyBridge.MAX_IMAGE_EDGE
                            : super.getDimensionPixelSize(id);
                }
            };
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: app resources failed: " + t);
            return Resources.getSystem();
        }
    }

    // Give a Resources the display's size. Keeps what the Resources has that a4l does not set
    // (locale, font scale, an activity's own override) and changes only what the size decides.
    private static void applyDisplaySize(Resources r, android.content.res.Configuration cfg,
            android.util.DisplayMetrics dm) {
        applyDisplaySize(r, cfg, dm, false);
    }

    // The same, with the display's density when it has changed (`density`): the window is on
    // an output of another scale now. Not otherwise: an app may have set a density of its
    // own on a Resources, and a resize is not to take it away.
    private static void applyDisplaySize(Resources r, android.content.res.Configuration cfg,
            android.util.DisplayMetrics dm, boolean density) {
        android.content.res.Configuration c = new android.content.res.Configuration(r.getConfiguration());
        if (density) c.densityDpi = cfg.densityDpi;
        c.screenWidthDp = cfg.screenWidthDp;
        c.screenHeightDp = cfg.screenHeightDp;
        c.smallestScreenWidthDp = cfg.smallestScreenWidthDp;
        c.orientation = cfg.orientation;
        c.screenLayout = cfg.screenLayout;
        c.windowConfiguration.setMaxBounds(cfg.windowConfiguration.getMaxBounds());
        c.windowConfiguration.setBounds(cfg.windowConfiguration.getBounds());
        c.windowConfiguration.setAppBounds(cfg.windowConfiguration.getAppBounds());
        android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        m.setTo(r.getDisplayMetrics());
        m.widthPixels = m.noncompatWidthPixels = dm.widthPixels;
        m.heightPixels = m.noncompatHeightPixels = dm.heightPixels;
        if (density) {
            m.densityDpi = m.noncompatDensityDpi = dm.densityDpi;
            m.density = m.noncompatDensity = dm.density;
            // The user's font scale is the Resources' own.
            m.scaledDensity = m.noncompatScaledDensity = dm.density * c.fontScale;
            m.xdpi = m.noncompatXdpi = dm.xdpi;
            m.ydpi = m.noncompatYdpi = dm.ydpi;
        }
        r.updateConfiguration(c, m);
    }

    // Resources.getSystem() starts with a 0x0 display. On Android it has the display's size like
    // any other Resources, and apps read Resources.getSystem().getDisplayMetrics().widthPixels
    // to size views. Called when the app's own Resources is built, after setDisplay.
    private static void sizeSystemResources() {
        try {
            applyDisplaySize(Resources.getSystem(), appConfiguration(), appMetrics());
        } catch (RuntimeException e) {
            System.err.println("acl HostBootstrap: system resources keep no display size: " + e);
        }
        seedTouchscreen();
    }

    private static android.util.DisplayMetrics appMetrics() {
        android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
        dm.setToDefaults();
        dm.widthPixels = DISPLAY_W;   dm.heightPixels = DISPLAY_H;
        // ResourcesImpl.updateConfiguration runs CompatibilityInfo.applyToDisplayMetrics over
        // these, which for an app that supports its screen copies the noncompat sizes onto the
        // plain ones. Left at 0 they made getResources().getDisplayMetrics() say 0x0.
        dm.noncompatWidthPixels = DISPLAY_W;  dm.noncompatHeightPixels = DISPLAY_H;
        dm.densityDpi = DISPLAY_DPI;  dm.density = DISPLAY_DPI / 160f;
        dm.scaledDensity = dm.density;
        dm.xdpi = DISPLAY_DPI;        dm.ydpi = DISPLAY_DPI;
        return dm;
    }

    private static android.content.res.Configuration appConfiguration() {
        android.content.res.Configuration cfg = new android.content.res.Configuration();
        cfg.setToDefaults();
        cfg.densityDpi = DISPLAY_DPI;
        float density = DISPLAY_DPI / 160f;
        int wdp = Math.round(DISPLAY_W / density), hdp = Math.round(DISPLAY_H / density);
        cfg.screenWidthDp = wdp;
        cfg.screenHeightDp = hdp;
        cfg.smallestScreenWidthDp = Math.min(wdp, hdp);
        cfg.orientation = DISPLAY_W >= DISPLAY_H
                ? android.content.res.Configuration.ORIENTATION_LANDSCAPE
                : android.content.res.Configuration.ORIENTATION_PORTRAIT;
        // The input a4l gives an app: touches as a touchscreen's, text from the desktop's
        // input method as a soft keyboard's, no trackball or d-pad. Left undefined, the
        // device description an app store sends (getDeviceConfigurationInfo) named no
        // touchscreen at all.
        cfg.touchscreen = android.content.res.Configuration.TOUCHSCREEN_FINGER;
        cfg.keyboard = android.content.res.Configuration.KEYBOARD_NOKEYS;
        cfg.keyboardHidden = android.content.res.Configuration.KEYBOARDHIDDEN_NO;
        cfg.hardKeyboardHidden = android.content.res.Configuration.HARDKEYBOARDHIDDEN_YES;
        cfg.navigation = android.content.res.Configuration.NAVIGATION_NONAV;
        cfg.navigationHidden = android.content.res.Configuration.NAVIGATIONHIDDEN_YES;
        int sw = cfg.smallestScreenWidthDp;
        int size = sw >= 720 ? android.content.res.Configuration.SCREENLAYOUT_SIZE_XLARGE
                 : sw >= 480 ? android.content.res.Configuration.SCREENLAYOUT_SIZE_LARGE
                 : sw >= 320 ? android.content.res.Configuration.SCREENLAYOUT_SIZE_NORMAL
                 : android.content.res.Configuration.SCREENLAYOUT_SIZE_SMALL;
        cfg.screenLayout = (cfg.screenLayout & ~android.content.res.Configuration.SCREENLAYOUT_SIZE_MASK)
                | size | android.content.res.Configuration.SCREENLAYOUT_LONG_NO;
        // Day/night from the desktop color-scheme (setColorScheme); left unset → light default.
        if (sNightMode != 0) {
            cfg.uiMode = (cfg.uiMode & ~android.content.res.Configuration.UI_MODE_NIGHT_MASK) | sNightMode;
        }
        // The display's bounds. ViewConfiguration takes the largest software layer a View
        // may have from them (four bytes a pixel of the display): left empty the limit was
        // 0, and a View with LAYER_TYPE_SOFTWARE was not drawn at all.
        cfg.windowConfiguration.setMaxBounds(0, 0, DISPLAY_W, DISPLAY_H);
        // The window's own bounds: it fills what a4l calls the display.
        // WindowManager.getCurrentWindowMetrics reads them here, and androidx.window takes a
        // window's size class from that. Left empty the window was 0 wide ("Width must be
        // positive, received 0.0", thrown out of Spotify's first Activity).
        cfg.windowConfiguration.setBounds(new android.graphics.Rect(0, 0, DISPLAY_W, DISPLAY_H));
        cfg.windowConfiguration.setAppBounds(0, 0, DISPLAY_W, DISPLAY_H);
        return cfg;
    }

    // The process Application, set once createApplication builds it. AppContext.getApplicationContext()
    // falls back to this when its own instance wasn't wired (the Activity's separate AppContext).
    static volatile android.app.Application sApplication;

    // android.os.VibratorManager for getSystemService("vibrator_manager"), made on first use.
    private static NoVibratorManager sVibratorManager;

    /**
     * A context under an attribution tag (Context.createAttributionContext): the app context,
     * which it hands every call, reporting the tag. a4l keeps no per-tag app-op records.
     */
    static final class Tagged extends ContextWrapper {
        private final String tag;

        Tagged(android.content.Context base, String tag) {
            super(base);
            this.tag = tag;
        }

        @Override public String getAttributionTag() {
            return tag;
        }

        @Override public android.content.Context createAttributionContext(String t) {
            return new Tagged(getBaseContext(), t);
        }
    }

    static final class AppContext extends ContextWrapper {
        private static AclSensorManager sSensorManager;  // one per app (native events dispatch to it)
        private final Resources res;
        private final String pkg;
        private final String apkPath;   // the app's APK (ApplicationInfo.sourceDir); may be null
        private Resources.Theme theme;
        private android.app.Application application;  // set once createApplication wraps this base
        AppContext(Resources res, String pkg, String apkPath) {
            super(null); this.res = res; this.pkg = pkg; this.apkPath = apkPath;
        }
        void setApplication(android.app.Application a) { this.application = a; }
        @Override public Resources getResources() { return res; }
        // A null-base ContextWrapper's getAutofillClient() delegates to mBase -> NPE. a4l has no
        // autofill; AutofillManager.getClient() tolerates a null client (tryAddServiceClientIfNeeded
        // returns false). A Compose focus-exit (AutofillManager.notifyViewExited) hits this and, with
        // the composition aborted, blanks the content — seen as app.sterna's white screen.
        @Override public android.view.autofill.AutofillManager.AutofillClient getAutofillClient() {
            return null;
        }
        // Activity.attachBaseContext hands its base the autofill client. There is no autofill
        // to give it to, and no base under this context to pass it on to.
        @Override public void setAutofillClient(
                android.view.autofill.AutofillManager.AutofillClient client) {}
        // What Context answers where no one overrides these; ContextWrapper would ask the base.
        @Override public android.content.AutofillOptions getAutofillOptions() { return null; }
        @Override public void setAutofillOptions(android.content.AutofillOptions options) {}
        @Override public android.content.ContentCaptureOptions getContentCaptureOptions() {
            return null;
        }
        @Override public void setContentCaptureOptions(
                android.content.ContentCaptureOptions options) {}
        @Override public boolean canStartActivityForResult() { return false; }
        @Override public android.os.IBinder getWindowContextToken() { return null; }
        // The app's own package, as audio_service (agersant.polaris) asks for to make its
        // notification, and the two that are part of the runtime: this Context. Another app's:
        // PackageContext.
        @Override public android.content.Context createPackageContext(String packageName, int flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            if (pkg.equals(packageName) || "android".equals(packageName)
                    || ("com.android.webview".equals(packageName) && sWebViewPackageInfo == null))
                return this;
            return PackageContext.create(this, packageName, flags);
        }
        // A null-base ContextWrapper's getActivityToken() NPEs on mBase. Flutter's WindowManagerImpl.
        // getMaximumWindowMetrics -> computeWindowInsets -> Context.getToken -> getActivityToken hits
        // this in the FlutterEngine ctor. a4l has no activity token (no WindowManagerService); the
        // insets path tolerates a null token.
        @Override public android.os.IBinder getActivityToken() {
            return null;
        }
        // A null-base ContextWrapper throws from register/unregisterComponentCallbacks. Compose's OWN
        // obtainImageVectorCache DisposableEffect calls registerComponentCallbacks during the initial
        // composition (via the activity's ContextThemeWrapper, which delegates here) — that throw
        // aborted the whole composition, so no later effect ran (DisposableEffect/LaunchedEffect/
        // rememberLauncherForActivityResult), the attach was interrupted, and the WindowRecomposer
        // never activated. a4l has no config-change/low-memory callback bus, so accept + drop them.
        @Override public void registerComponentCallbacks(android.content.ComponentCallbacks callback) {}
        @Override public void unregisterComponentCallbacks(android.content.ComponentCallbacks callback) {}
        // Null-base ContextWrapper -> getAssets() NPEs; return the app Resources' AssetManager
        // (APK assets + framework-res). Apps read assets in Application.onCreate (e.g. pdfinspector
        // InspectorApp.getAssets()), which otherwise leaves the app uninitialized -> blank window.
        @Override public android.content.res.AssetManager getAssets() { return res.getAssets(); }
        @Override public String getPackageName() { return pkg; }
        // The APK the app's code and resources are read from; one file holds both.
        @Override public String getPackageCodePath() { return apkPath; }
        @Override public String getPackageResourcePath() { return apkPath; }
        @Override public String getOpPackageName() { return pkg; }  // ContentResolver.<init> reads it
        @Override public int getUserId() { return 0; }              // single-user (system user)
        @Override public String getAttributionTag() { return null; }
        // The app's uid: a provider in another of its processes checks it against the
        // link's calling uid (AttributionSource.enforceCallingUid), which is the app's.
        @Override public android.content.AttributionSource getAttributionSource() {
            return new android.content.AttributionSource.Builder(android.os.Process.myUid())
                    .setPackageName(pkg).build();
        }
        // Return the Application (not the base) per Android semantics: framework code keys off
        // it — e.g. WorkManager's on-demand init does getApplicationContext() instanceof
        // Configuration.Provider, which only holds if the Application flows back here. The Activity
        // gets a SEPARATE AppContext (jvm_vm's second newAppContext) that never had setApplication,
        // so fall back to the process Application (Hilt's EntryPointAccessors calls
        // getApplicationContext() then walks the result for an Application — a bare AppContext throws
        // "Could not find an Application in the given context").
        @Override public android.content.Context getApplicationContext() {
            if (application != null) return application;
            if (sApplication != null) return sApplication;
            return this;
        }
        // The base context is a RootContext: not a ContextWrapper, and handing every call
        // back to this context. mBase itself stays null (super(null)).
        //
        // A library that unwraps a context needs both halves. Glide's
        // RequestManagerRetriever.get() does
        // ((ContextWrapper) ctx).getBaseContext().getApplicationContext(), so a null base is a
        // NullPointerException in a RecyclerView's layout. Coil looks for a LifecycleOwner
        // with "while it is a ContextWrapper, take its base", so a base that is the
        // Application, whose own base is this context, never ends: that loop held Spotify's
        // main thread at full load. On Android the chain ends at a ContextImpl.
        private RootContext root;
        @Override public synchronized android.content.Context getBaseContext() {
            if (root == null) root = new RootContext(this);
            return root;
        }
        public int getDisplayId() { return 0; }
        // ContextWrapper does not forward this one, and Context's own throws "Not implemented.
        // Must override in a subclass." KeyguardManager.isDeviceLocked() asks for it.
        public int getAssociatedDisplayId() { return 0; }
        // A null-base ContextWrapper NPEs on getDisplay()/getDisplayNoVerify() (mBase == null);
        // WindowManagerImpl.addView calls mContext.getDisplayNoVerify(), so a Dialog/PopupWindow on
        // this context needs a real Display (Wayland output metrics).
        @Override public android.view.Display getDisplay() { return buildDisplay(); }
        public android.view.Display getDisplayNoVerify() { return buildDisplay(); }
        // Chromium's DisplayAndroidManager creates a window context for display metrics; a null-base
        // ContextWrapper NPEs. a4l has one display, so return self (own resources/display).
        @Override public android.content.Context createWindowContext(int type, android.os.Bundle options) {
            return this;
        }
        @Override public android.content.Context createWindowContext(android.view.Display display,
                int type, android.os.Bundle options) {
            return this;
        }
        // The same for a context on a given display: there is one display.
        @Override public android.content.Context createDisplayContext(android.view.Display display) {
            return this;
        }
        // A null-base ContextWrapper NPEs on createConfigurationContext (delegates to mBase). androidx
        // AppCompat's ContextThemeWrapper.getResourcesInternal calls it to build config-specific
        // Resources for drawable loading; Glide's AppCompatResources.getDrawable (F-Droid's app-list
        // icons) hit this, and the uncaught NPE on a4l's main Looper CRASHED the app ~1s after its
        // first frame (window "flashed and was gone"). a4l has one display/config, so return self —
        // getResources() yields the app Resources, enough to resolve the drawable.
        @Override public android.content.Context createConfigurationContext(
                android.content.res.Configuration cfg) {
            return this;
        }
        // ContextWrapper delegates this to a null base on this context; ViewRootImpl.<init>
        // (Dialog/PopupWindow add path) reads getBasePackageName(), so a null-base delegation
        // would NPE. Return the app package (getOpPackageName is already overridden below).
        public String getBasePackageName() { return pkg; }
        @Override public android.os.Looper getMainLooper() {
            return android.os.Looper.getMainLooper();
        }
        // Built once and shared, like ContextImpl's (which returns LoadedApk's single instance).
        // This MUST be cached: View.getLayoutDirection() reads
        // getContext().getApplicationInfo().targetSdkVersion on every call, View.isLayoutRtl()
        // calls that, and TextView.onDraw() calls isLayoutRtl() -- so an uncached build ran a full
        // AndroidManifest.xml parse (plus File/dataDir work) once per text view per frame. Measured
        // on castlab (React Native): the UI thread spent its time in parseManifestMetaData under
        // ReactTextView.onDraw and managed 44 traversals in 70s.
        private android.content.pm.ApplicationInfo appInfo;

        @Override public synchronized android.content.pm.ApplicationInfo getApplicationInfo() {
            if (appInfo != null) return appInfo;
            android.content.pm.ApplicationInfo ai = new android.content.pm.ApplicationInfo();
            ai.packageName = pkg;
            ai.processName = processName(pkg);  // WorkManager compares against this
            // The uid a caller of the app's own services has. A media browser service checks
            // a connecting package's uid against Binder.getCallingUid().
            ai.uid = android.os.Process.myUid();
            // Native-lib loaders (Flutter/ReLinker, System.loadLibrary internals) read these:
            // sourceDir = the APK to scan for lib/<abi>/*.so; nativeLibraryDir = where a4l
            // extracted them (matches the run-time java.library.path). Absent -> new File(null) NPE.
            ai.sourceDir = apkPath;
            ai.publicSourceDir = apkPath;
            // An app bundle's splits, as PackageManager lists them for an installed one: the
            // paths, and each split's name. A loader looks for the libraries in the ABI
            // split there.
            final String[] splits = splitApkPaths();
            if (splits.length > 0) {
                final String[] names = splitNames();
                ai.splitSourceDirs = splits;
                ai.splitPublicSourceDirs = splits;
                ai.splitNames = names;
            }
            ai.dataDir = ensure(dataRoot()).getAbsolutePath();
            // Play services fixes the modes under the device-protected directory after a boot
            // and reads the field unguarded.
            final java.io.File device = deviceRoot();
            ai.deviceProtectedDataDir = device != null ? device.getAbsolutePath() : ai.dataDir;
            ai.credentialProtectedDataDir = ai.dataDir;
            ai.nativeLibraryDir = new java.io.File(cacheRoot(), "lib").getAbsolutePath();
            // FLAG_EXTRACT_NATIVE_LIBS: the app's libraries are files in nativeLibraryDir, not
            // pages of the APK. A loader that finds the flag clear takes them to be loadable
            // from the APK by the system and skips nativeLibraryDir (Meta's SoLoader does).
            ai.flags = android.content.pm.ApplicationInfo.FLAG_HAS_CODE
                    | android.content.pm.ApplicationInfo.FLAG_EXTRACT_NATIVE_LIBS;
            // With ACL_WEBVIEW_ARGS, mark the app debuggable so WebView's CommandLineUtil reads
            // /data/local/tmp/webview-command-line (run-apk binds it) — the only way to pass Chromium
            // flags (--disable-gpu / --enable-logging) on the obfuscated release APK.
            if (System.getenv("ACL_WEBVIEW_ARGS") != null)
                ai.flags |= android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE;
            // The manifest's <application> <meta-data> as a Bundle (PackageManager.GET_META_DATA).
            // Libraries read config from here — Expo Updates, Firebase, WorkManager — and call
            // metaData.containsKey/getBoolean on it, so a NULL metaData is an NPE before the app's
            // own code runs. Populate from AndroidManifest.xml; never leave it null.
            ai.metaData = parseManifestMetaData();
            // <uses-sdk>, read by the same pass. The framework branches on targetSdkVersion in
            // many places (a Notification built by an app that targets less than 24 gets its
            // views made in build()); left at 0, every app took the oldest path.
            ai.minSdkVersion = manifestMinSdk;
            ai.targetSdkVersion = manifestTargetSdk > 0 ? manifestTargetSdk : manifestMinSdk;
            // The app's name, as a resource or as text. An app reads the two fields itself:
            // Google Maps does in a background task, which failed with neither there.
            ai.labelRes = manifestLabelRes;
            ai.icon = manifestIcon;
            // Which certificates the app trusts for which hosts, and where it uses plain HTTP:
            // useNetworkSecurityConfig. Plain HTTP is allowed by default below API level 28.
            ai.networkSecurityConfigRes = manifestNetworkSecurity;
            if (manifestCleartext != null ? manifestCleartext : ai.targetSdkVersion < 28)
                ai.flags |= android.content.pm.ApplicationInfo.FLAG_USES_CLEARTEXT_TRAFFIC;
            // android:enableOnBackInvokedCallback. The framework takes an app's
            // OnBackInvokedCallback only with it, and logs and drops one otherwise; with it
            // an Activity registers its own, which finishes it (dispatchBack).
            ai.setEnableOnBackInvokedCallback(manifestBackCallbacks);
            ai.nonLocalizedLabel = manifestLabel;
            appInfo = ai;
            return ai;
        }

        // Parse the <application> <meta-data name=.. value|resource=..> entries into a Bundle. A
        // meta-data value is typed (string/bool/int/float) or a resource id; put each under its
        // real type so getBoolean/getInt/getString return what the app expects. Best-effort: on any
        // parse failure return an empty (non-null) Bundle rather than null.
        // From <uses-sdk>; set by parseManifestMetaData. Android's defaults: minSdkVersion 1, and
        // a targetSdkVersion that is not given equals minSdkVersion.
        private int manifestMinSdk = 1;
        private int manifestTargetSdk;
        // android:label of <application>: one of the two at most.
        private int manifestLabelRes;
        private int manifestIcon;
        private String manifestLabel;
        private boolean manifestBackCallbacks;
        private int manifestNetworkSecurity;
        private Boolean manifestCleartext;  // null: not given

        private android.os.Bundle parseManifestMetaData() {
            android.os.Bundle b = new android.os.Bundle();
            android.content.res.XmlResourceParser xml = null;
            try {
                xml = openBaseManifest(getResources().getAssets(), apkPath);  // apkPath: this AppContext's base
                boolean inApp = false;
                for (int ev = xml.getEventType();
                     ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                    if (ev == android.content.res.XmlResourceParser.START_TAG) {
                        String tag = xml.getName();
                        if ("application".equals(tag)) {
                            inApp = true;
                            final String NS = "http://schemas.android.com/apk/res/android";
                            manifestLabelRes = xml.getAttributeResourceValue(NS, "label", 0);
                            manifestIcon = xml.getAttributeResourceValue(NS, "icon", 0);
                            if (manifestLabelRes == 0)
                                manifestLabel = xml.getAttributeValue(NS, "label");
                            manifestBackCallbacks = xml.getAttributeBooleanValue(NS,
                                    "enableOnBackInvokedCallback", false);
                            manifestNetworkSecurity = xml.getAttributeResourceValue(NS,
                                    "networkSecurityConfig", 0);
                            if (xml.getAttributeValue(NS, "usesCleartextTraffic") != null)
                                manifestCleartext = xml.getAttributeBooleanValue(NS,
                                        "usesCleartextTraffic", true);
                        } else if ("uses-sdk".equals(tag)) {
                            final String NS = "http://schemas.android.com/apk/res/android";
                            manifestMinSdk = Math.max(1,
                                    xml.getAttributeIntValue(NS, "minSdkVersion", 1));
                            manifestTargetSdk = xml.getAttributeIntValue(NS, "targetSdkVersion", 0);
                        } else if (inApp && "meta-data".equals(tag)) {
                            putMetaData(b, xml, getResources());
                        }
                    } else if (ev == android.content.res.XmlResourceParser.END_TAG
                            && "application".equals(xml.getName())) {
                        inApp = false;
                    }
                }
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: meta-data parse failed (" + t + "); "
                        + "using empty metaData");
            } finally {
                if (xml != null) xml.close();
            }
            return b;
        }

        private static void putMetaData(android.os.Bundle b, android.content.res.XmlResourceParser x,
                                        android.content.res.Resources res) {
            final String NS = "http://schemas.android.com/apk/res/android";
            String name = x.getAttributeValue(NS, "name");
            if (name == null) return;
            // android:resource wins over android:value (the framework treats it as an int res id).
            int resId = x.getAttributeResourceValue(NS, "resource", 0);
            if (resId != 0) { b.putInt(name, resId); return; }
            // A reference-valued android:value (android:value="@integer/google_play_services_version")
            // comes back from getAttributeValue as null/"@id", not the resolved value, so a4l used to
            // drop it -- and a missing com.google.android.gms.version makes GoogleApiAvailability throw
            // GooglePlayServicesMissingManifestValueException (a hard config error, not the graceful
            // SERVICE_MISSING), which crashed Pandora's Cast module in Main.onCreate. Resolve the
            // reference to its real typed value.
            int valResId = res != null ? x.getAttributeResourceValue(NS, "value", 0) : 0;
            if (valResId != 0) {
                try { b.putInt(name, res.getInteger(valResId)); return; } catch (Throwable ignore) {}
                try { b.putBoolean(name, res.getBoolean(valResId)); return; } catch (Throwable ignore) {}
                try { b.putString(name, res.getString(valResId)); return; } catch (Throwable ignore) {}
            }
            // XmlResourceParser exposes no typed-value kind, so find the android:value attribute and
            // recover the type from its resolved string (binary XML already resolved any ref), with
            // a boolean/int probe for a pure-typed value that has no string form.
            int vi = -1;
            for (int i = 0; i < x.getAttributeCount(); i++) {
                if ("value".equals(x.getAttributeName(i))) { vi = i; break; }
            }
            if (vi < 0) return;
            String s = x.getAttributeValue(vi);
            if (s != null && !s.isEmpty()) {
                if ("true".equalsIgnoreCase(s) || "false".equalsIgnoreCase(s)) {
                    b.putBoolean(name, Boolean.parseBoolean(s));
                    return;
                }
                try { b.putInt(name, Integer.parseInt(s.trim())); return; }
                catch (NumberFormatException ignore) {}
                try { b.putFloat(name, Float.parseFloat(s.trim())); return; }
                catch (NumberFormatException ignore) {}
                b.putString(name, s);
                return;
            }
            // No string form: getAttributeBooleanValue returns the real value for a boolean type and
            // the default otherwise, so two calls with opposite defaults agreeing means it IS a
            // boolean; otherwise treat it as an int.
            boolean t = x.getAttributeBooleanValue(vi, false);
            boolean f = x.getAttributeBooleanValue(vi, true);
            if (t == f) b.putBoolean(name, t);
            else b.putInt(name, x.getAttributeIntValue(vi, 0));
        }
        // AppContext has a null base (super(null)), so Context methods not overridden here
        // would NPE. This is the app's ordinary storage, which Android calls credential
        // protected; the device-protected one is StorageContext's. Where an app has one
        // directory for both (deviceRoot), both are this context.
        @Override public boolean isDeviceProtectedStorage() { return false; }
        @Override public android.content.Context createDeviceProtectedStorageContext() {
            final java.io.File device = deviceRoot();
            return device == null ? this : StorageContext.device(this, device,
                    new java.io.File(cacheRoot(), DEVICE_DIR));
        }
        @Override public boolean moveSharedPreferencesFrom(android.content.Context src, String name) {
            return StorageContext.movePreferences(src, this, name);
        }
        @Override public boolean moveDatabaseFrom(android.content.Context src, String name) {
            return StorageContext.moveDatabase(src, this, name);
        }
        @Override public boolean isRestricted() { return false; }  // TextView.readTextAppearance
        // Cross-app URI grants are meaningless on a4l (one app, no other package to grant to) — and
        // the default ContextWrapper would NPE on the null base. No-op: an email/share intent carrying
        // a content:// attachment is serviced by the host portal, which reads the fd directly. ACRA's
        // EmailIntentSender.grantPermission calls this before startActivity for each attachment.
        @Override public void grantUriPermission(String toPackage, android.net.Uri uri, int modeFlags) {}
        @Override public void revokeUriPermission(android.net.Uri uri, int modeFlags) {}
        @Override public void revokeUriPermission(String toPackage, android.net.Uri uri, int modeFlags) {}
        // Single app, single uid: every content:// URI is this app's own, so all access is permitted.
        // The default ContextWrapper would NPE on the null base — ContentResolver.openFileDescriptor
        // checks this on its own provider's URI (ACRA opening its report attachment to email it).
        @Override public int checkUriPermission(android.net.Uri uri, int pid, int uid, int modeFlags) {
            return android.content.pm.PackageManager.PERMISSION_GRANTED;
        }
        @Override public int checkUriPermission(android.net.Uri uri, String readPermission,
                String writePermission, int pid, int uid, int modeFlags) {
            return android.content.pm.PackageManager.PERMISSION_GRANTED;
        }
        @Override public int checkCallingUriPermission(android.net.Uri uri, int modeFlags) {
            return android.content.pm.PackageManager.PERMISSION_GRANTED;
        }
        // The rest of what ContextWrapper hands to its base, which this context has none of:
        // each would be a NullPointerException. Play services' Application calls
        // createAttributionContext first thing in attachBaseContext.
        @Override public android.content.Context createAttributionContext(String tag) {
            return new Tagged(this, tag);
        }
        @Override public android.content.Context createContext(android.content.ContextParams p) {
            return new Tagged(this, p == null ? null : p.getAttributionTag());
        }
        @Override public android.content.ContextParams getParams() { return null; }
        // One user: a context for another user, or for a package as another user, is the same.
        @Override public android.content.Context createContextAsUser(android.os.UserHandle user,
                int flags) {
            return this;
        }
        @Override public android.content.Context createPackageContextAsUser(String packageName,
                int flags, android.os.UserHandle user)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return createPackageContext(packageName, flags);
        }
        // Every split's code is on the app's class path and its resources are in the app's
        // Resources, so this context is every split's too. Android makes one for the split
        // where the app asks for isolated splits, and fails there for one not installed, which
        // is how such an app finds out (Chrome).
        @Override public android.content.Context createContextForSplit(String splitName)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return SplitLoaders.isolated() ? SplitLoaders.forSplit(this, splitName) : this;
        }
        @Override public android.content.Context createCredentialProtectedStorageContext() {
            return deviceRoot() == null ? this
                    : StorageContext.credential(this, dataRoot(), cacheRoot());
        }
        // As Android, true only of a context made by the call above.
        @Override public boolean isCredentialProtectedStorage() { return false; }
        // An Application's context is not a UI context on Android either.
        @Override public boolean isUiContext() { return false; }
        @Override public boolean isConfigurationContext() { return false; }
        @Override public android.os.Handler getMainThreadHandler() {
            return new android.os.Handler(android.os.Looper.getMainLooper());
        }
        @Override public int getThemeResId() { return 0; }
        @Override public java.io.File getCrateDir(String crateId) {
            if (crateId == null || crateId.isEmpty() || crateId.contains("/")
                    || crateId.equals(".") || crateId.equals(".."))
                throw new IllegalArgumentException("bad crate id " + crateId);
            return ensure(new java.io.File(getDataDir(), "crates/" + crateId));
        }
        @Override public void startActivities(android.content.Intent[] intents) {
            startActivities(intents, null);
        }
        @Override public void startActivities(android.content.Intent[] intents,
                android.os.Bundle options) {
            for (android.content.Intent i : intents) startActivity(i, options);
        }
        @Override public void startActivityAsUser(android.content.Intent intent,
                android.os.UserHandle user) {
            startActivity(intent, null);
        }
        @Override public void startIntentSender(android.content.IntentSender sender,
                android.content.Intent fillIn, int flagsMask, int flagsValues, int extraFlags)
                throws android.content.IntentSender.SendIntentException {
            startIntentSender(sender, fillIn, flagsMask, flagsValues, extraFlags, null);
        }
        @Override public void startIntentSender(android.content.IntentSender sender,
                android.content.Intent fillIn, int flagsMask, int flagsValues, int extraFlags,
                android.os.Bundle options) throws android.content.IntentSender.SendIntentException {
            sender.sendIntent(this, 0, fillIn, null, null);
        }
        @Override public android.content.ComponentName startServiceAsUser(
                android.content.Intent service, android.os.UserHandle user) {
            return startService(service);
        }
        @Override public android.content.ComponentName startForegroundServiceAsUser(
                android.content.Intent service, android.os.UserHandle user) {
            return startForegroundService(service);
        }
        @Override public boolean stopServiceAsUser(android.content.Intent service,
                android.os.UserHandle user) {
            return stopService(service);
        }
        @Override public android.content.Intent registerReceiverForAllUsers(
                android.content.BroadcastReceiver r, android.content.IntentFilter f,
                String permission, android.os.Handler h) {
            return registerReceiver(r, f, permission, h);
        }
        @Override public android.content.Intent registerReceiverAsUser(
                android.content.BroadcastReceiver r, android.os.UserHandle user,
                android.content.IntentFilter f, String permission, android.os.Handler h) {
            return registerReceiver(r, f, permission, h);
        }
        // As checkUriPermission above: every URI is granted, so none is refused.
        @Override public int[] checkUriPermissions(java.util.List<android.net.Uri> uris, int pid,
                int uid, int modeFlags) {
            return granted(uris);
        }
        @Override public int[] checkCallingUriPermissions(java.util.List<android.net.Uri> uris,
                int modeFlags) {
            return granted(uris);
        }
        @Override public int[] checkCallingOrSelfUriPermissions(
                java.util.List<android.net.Uri> uris, int modeFlags) {
            return granted(uris);
        }
        private static int[] granted(java.util.List<android.net.Uri> uris) {
            int[] r = new int[uris.size()];
            java.util.Arrays.fill(r, android.content.pm.PackageManager.PERMISSION_GRANTED);
            return r;
        }
        @Override public void enforceUriPermission(android.net.Uri uri, int pid, int uid,
                int modeFlags, String message) {}
        @Override public void enforceCallingUriPermission(android.net.Uri uri, int modeFlags,
                String message) {}
        @Override public void enforceCallingOrSelfUriPermission(android.net.Uri uri,
                int modeFlags, String message) {}
        @Override public void revokeSelfPermissionsOnKill(java.util.Collection<String> p) {}
        // No wallpaper: a4l draws none behind the app.
        @Override public android.graphics.drawable.Drawable getWallpaper() { return null; }
        @Override public android.graphics.drawable.Drawable peekWallpaper() { return null; }
        @Override public int getWallpaperDesiredMinimumWidth() { return 0; }
        @Override public int getWallpaperDesiredMinimumHeight() { return 0; }
        @Override public void setWallpaper(android.graphics.Bitmap bitmap) {}
        @Override public void setWallpaper(java.io.InputStream data) {}
        @Override public void clearWallpaper() {}
        // Context.startActivity (as opposed to Activity.startActivity) does NOT route through
        // Instrumentation, so the NoopInstrumentation suppression/routing never sees it — and the
        // default ContextWrapper.startActivity would NPE on AppContext's null base (ACRA sends its
        // crash-report email via the Application context). Route the external intents a4l can host
        // (email -> Email portal, http(s) VIEW -> OpenURI portal) and swallow the rest instead of
        // crashing — there is no ActivityManager to launch an arbitrary component.
        //
        // One of the app's own Activities is launched, as it is when an Activity starts it: a
        // plugin brings its screen up from the Application's context with
        // FLAG_ACTIVITY_NEW_TASK (Sonos's setup screen, a Flutter Activity, is started so).
        @Override public void startActivity(android.content.Intent intent) { startActivity(intent, null); }
        @Override public void startActivity(android.content.Intent intent, android.os.Bundle options) {
            if (intent == null) return;
            final android.content.ComponentName own = intent.getComponent();
            if (own != null && getPackageName() != null
                    && getPackageName().equals(own.getPackageName())) {
                startOwnActivity(intent);
                return;
            }
            if (own != null && AppServices.startActivityOf(this, intent)) return;
            // An address in a scheme of the app's own, or an action of its own, goes to the
            // Activity that takes it.
            final android.content.ComponentName takes = ownActivityFor(intent, false);
            if (takes != null) {
                startOwnActivity(new android.content.Intent(intent).setComponent(takes));
                return;
            }
            if (composeEmailFromIntent(intent)) return;
            if (HostCalls.call(intent)) return;
            if (FilesActivity.wants(intent)) {
                startOwnActivity(new android.content.Intent(intent)
                        .setClassName(getPackageName(), FilesActivity.CLASS));
                return;
            }
            if (BrowserActivity.isWeb(intent.getData())
                    && android.content.Intent.ACTION_VIEW.equals(intent.getAction())) {
                openWebLink(intent);
                return;
            }
            if (HostPermissions.isSettingsPage(intent, getPackageName())) {
                HostPermissions.openSettingsPage(this, getPackageName(), () -> { });
                return;
            }
            if (BluetoothSwitch.isRequest(intent)) {
                BluetoothSwitch.request(this, on -> { });
                return;
            }
            // For another app, whichever of its Activities takes it.
            if (AppServices.startActivityOf(this, intent)) return;
            System.out.println("acl HostBootstrap: Context.startActivity suppressed (no external host): " + intent);
        }
        @Override public boolean canLoadUnsafeResources() { return true; }  // same, @hide
        // The single a4l user (ADR-3). WorkManager's PendingIntent.getBroadcast path calls
        // Context.getUser() on a background thread; without this it delegates to the null base.
        @Override public android.os.UserHandle getUser() { return android.os.Process.myUserHandle(); }
        // A single-app host with no permission enforcement (ADR-3): everything is granted, except
        // a device the desktop keeps a decision for (HostPermissions).
        // The app the uid is: Play services asks so about the app it answers, and an app the
        // user has denied the position would have had it from there.
        @Override public int checkPermission(String perm, int pid, int uid) {
            if (uid == android.os.Process.myUid() || !android.os.Process.isApplicationUid(uid)
                    || HostPermissions.device(perm) == null)
                return HostPermissions.check(perm, pkg);
            // Null for an app that is gone: check() denies that.
            return HostPermissions.check(perm, BinderLink.packageForUid(uid));
        }
        @Override public int checkSelfPermission(String perm) { return HostPermissions.check(perm, pkg); }
        @Override public int checkCallingPermission(String perm) {
            return checkPermission(perm, android.os.Binder.getCallingPid(),
                    android.os.Binder.getCallingUid());
        }
        @Override public int checkCallingOrSelfPermission(String perm) {
            return checkCallingPermission(perm);
        }
        // The enforce forms of the same checks. ContextWrapper's forward to a base this context
        // does not have (a NullPointerException); LocationManager.getProvider() calls one.
        @Override public void enforcePermission(String perm, int pid, int uid, String message) {
            if (checkPermission(perm, pid, uid)
                    != android.content.pm.PackageManager.PERMISSION_GRANTED) {
                throw new SecurityException((message != null ? message + ": " : "")
                        + "uid " + uid + " does not have " + perm);
            }
        }
        @Override public void enforceCallingPermission(String perm, String message) {
            enforcePermission(perm, android.os.Binder.getCallingPid(),
                    android.os.Binder.getCallingUid(), message);
        }
        @Override public void enforceCallingOrSelfPermission(String perm, String message) {
            enforceCallingPermission(perm, message);
        }
        private android.content.ContentResolver resolver;  // one per context (PhoneWindow, apps)
        @Override public android.content.ContentResolver getContentResolver() {
            if (resolver == null) resolver = new AppContentResolver(this);
            return resolver;
        }
        @Override public Resources.Theme getTheme() {
            if (theme == null) {
                theme = res.newTheme();
                // Apply the app's manifest theme (or a framework default when the app declares
                // none) so decor/layout inflation resolves theme attributes. A bare newTheme()
                // has no styles → InflateException. PhoneWindow.generateLayout inflates the window
                // decor (screen_title/…) off THIS context theme, so it must be populated too.
                try { theme.applyStyle(defaultAppTheme(), true); } catch (Throwable ignored) {}
            }
            return theme;
        }
        @Override public void setTheme(int resId) {
            if (resId != 0) { appThemeResId = resId; theme = null; }  // re-resolve on next getTheme
        }
        private static Object sUsbManager;
        private android.view.textclassifier.TextClassificationManager textClassification;
        @Override public Object getSystemService(String name) {
            if ("permission_checker".equals(name)) return permissionChecker(this);
            if ("sensor".equals(name)) {
                // android.hardware.SensorManager over a4l's native sensor hub (Linux IIO /
                // synthetic). Cached: one instance per app (native events dispatch to it).
                if (sSensorManager == null) sSensorManager = new AclSensorManager(this);
                return sSensorManager;
            }
            if ("input".equals(name)) {
                // InputManager.getInstance() (the process singleton; a4l seeded its device cache in
                // seedVirtualInputDevice). Chromium's WebView registers an InputDeviceListener; a null
                // service NPEs. registerInputDeviceListener no-ops on a4l (no hotplug bus).
                try {
                    return Class.forName("android.hardware.input.InputManager")
                            .getMethod("getInstance").invoke(null);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("layout_inflater".equals(name)) {
                try {
                    return Class.forName("com.android.internal.policy.PhoneLayoutInflater")
                            .getConstructor(android.content.Context.class).newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("activity".equals(name)) {
                // ActivityManager's ctor is package-private; construct via reflection. Its
                // methods route through the seeded ServiceManager("activity") IActivityManager
                // proxy, so getRunningAppProcesses() etc. return defaults instead of NPEing.
                try {
                    java.lang.reflect.Constructor<?> c = android.app.ActivityManager.class
                            .getDeclaredConstructor(android.content.Context.class,
                                    android.os.Handler.class);
                    c.setAccessible(true);
                    return c.newInstance(this, null);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("jobscheduler".equals(name)) {
                return new AppJobScheduler(this);  // androidx WorkManager's SystemJobScheduler
            }
            if ("rollback".equals(name)) {
                // No install here keeps a rollback, so there is none to list or commit. The
                // Play Store takes a null manager as a broken device and throws.
                return new android.content.rollback.RollbackManager(this, new NoRollbacks());
            }
            if ("display".equals(name)) {
                // DisplayManager(Context); its calls route via DisplayManagerGlobal →
                // ServiceManager("display") IDisplayManager proxy (registerDisplayListener etc.
                // become no-ops). Material's NavigationBarItemView registers a DisplayListener.
                try {
                    java.lang.reflect.Constructor<?> c =
                            Class.forName("android.hardware.display.DisplayManager")
                                    .getDeclaredConstructor(android.content.Context.class);
                    c.setAccessible(true);
                    return c.newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("notification".equals(name)) {
                // NotificationManager(Context, Handler); its calls route through the seeded
                // ServiceManager("notification") → INotificationManager proxy (no-op), so
                // createNotificationChannels etc. are accepted and dropped (no notif host yet).
                try {
                    java.lang.reflect.Constructor<?> c = android.app.NotificationManager.class
                            .getDeclaredConstructor(android.content.Context.class,
                                    android.os.Handler.class);
                    c.setAccessible(true);
                    return c.newInstance(this, null);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("keyguard".equals(name)) {
                // KeyguardManager(Context) (package-private, throws ServiceNotFoundException). Its
                // ctor resolves window/activity/trust/notification binders — all seeded — so it
                // builds; its queries (isKeyguardLocked/isDeviceLocked) route through the no-op
                // proxies and return false, which is correct (no lockscreen on the host).
                try {
                    java.lang.reflect.Constructor<?> c = android.app.KeyguardManager.class
                            .getDeclaredConstructor(android.content.Context.class);
                    c.setAccessible(true);
                    return c.newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("statusbar".equals(name)) {
                // StatusBarManager(Context) (package-private), over a service that has no bar
                // (makeStatusBarHandler). Google Keep takes it before its first screen, to
                // offer its Quick Settings tile, and did not start on a null.
                try {
                    java.lang.reflect.Constructor<?> c = android.app.StatusBarManager.class
                            .getDeclaredConstructor(android.content.Context.class);
                    c.setAccessible(true);
                    return c.newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("media_projection".equals(name)) {
                // Never null: an app calls createScreenCaptureIntent unguarded, as Google Meet
                // does for "Share screen". What that Intent asks for is declined (isScreenCapture).
                try {
                    return new android.media.projection.MediaProjectionManager(this);
                } catch (RuntimeException e) {
                    android.util.Log.w("acl", "MediaProjectionManager: " + e, e);
                    return null;
                }
            }
            if ("blob_store".equals(name)) {
                // Over a store with nothing in it (makeBlobStoreHandler). Google Messages lists
                // its leases when it starts, and failed on a null each time it tried.
                return new android.app.blob.BlobStoreManager(this,
                        android.app.blob.IBlobStoreManager.Stub.asInterface(
                                android.os.ServiceManager.getService(name)));
            }
            if ("alarm".equals(name)) {
                // AlarmManager(IAlarmManager, Context), over the app's own alarms (AppAlarms),
                // which go off while it runs. An app may schedule exact alarms.
                try {
                    Class<?> iam = Class.forName("android.app.IAlarmManager");
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(iam.getClassLoader(),
                            new Class<?>[]{iam}, (p, m, a) -> {
                                switch (m.getName()) {
                                    case "set":  // (pkg, type, triggerAt, window, interval,
                                                 //  flags, operation, listener, tag, ...)
                                        AppAlarms.set((Integer) a[1], (Long) a[2], (Long) a[4],
                                                (android.app.PendingIntent) a[6], a[7],
                                                (String) a[8]);
                                        return null;
                                    case "remove":  // (operation, listener)
                                        AppAlarms.remove((android.app.PendingIntent) a[0], a[1]);
                                        return null;
                                    case "canScheduleExactAlarms":
                                    case "hasScheduleExactAlarm":
                                        return Boolean.TRUE;
                                    case "currentNetworkTimeMillis":
                                        return System.currentTimeMillis();
                                    default:
                                        return defaultValue(m.getReturnType());
                                }
                            });
                    java.lang.reflect.Constructor<?> c = android.app.AlarmManager.class
                            .getDeclaredConstructor(iam, android.content.Context.class);
                    c.setAccessible(true);
                    return c.newInstance(svc, this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("device_policy".equals(name)) {
                // An unmanaged device: no device or profile owner, no admins (an empty list), nothing
                // restricted. Every IDevicePolicyManager call answers its type's default
                // (null, false, 0). Play services' check-in asks for the device owner.
                try {
                    Class<?> idpm = Class.forName("android.app.admin.IDevicePolicyManager");
                    return new android.app.admin.DevicePolicyManager(this,
                            (android.app.admin.IDevicePolicyManager) noop(idpm));
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("clipboard".equals(name)) {
                // ClipboardManager(Context, Handler) → ServiceManager("clipboard") IClipboard
                // (seeded no-op). Compose's AndroidComposeView reads it.
                try {
                    java.lang.reflect.Constructor<?> c = android.content.ClipboardManager.class
                            .getDeclaredConstructor(android.content.Context.class,
                                    android.os.Handler.class);
                    c.setAccessible(true);
                    return c.newInstance(this, null);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("wallpaper".equals(name)) {
                // WallpaperManager(IWallpaperManager, Context, Handler). Apps read getWallpaperColors()
                // during Application.onCreate for dynamic (Material-You-style) theming; a null service
                // NPEs and aborts onCreate, which cascades (e.g. a later getDatabasePath on a
                // half-initialized Context). Back it with a no-op IWallpaperManager: the ctor's
                // initGlobals() stores it in the static Globals, so getWallpaperColors() → null (a
                // valid "no colors" response) instead of NPEing. No wallpaper host — set/clear drop.
                try {
                    Class<?> iwm = Class.forName("android.app.IWallpaperManager");
                    java.lang.reflect.Constructor<?> c = android.app.WallpaperManager.class
                            .getDeclaredConstructor(iwm, android.content.Context.class,
                                    android.os.Handler.class);
                    c.setAccessible(true);
                    return c.newInstance(noop(iwm), this, null);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("media_session".equals(name)) {
                // The real android.media.session.MediaSessionManager(Context) — public ctor. Its
                // ISessionManager is the seeded makeSessionManagerHandler, so MediaSession /
                // MediaSessionCompat construct successfully (the media-app entry point, and the
                // automotive media path).
                try {
                    return new android.media.session.MediaSessionManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("power".equals(name)) {
                // PowerManager(Context, IPowerManager, IThermalService, Handler) — public ctor. Its
                // IPowerManager is the seeded makePowerHandler (screen on, no battery saver, wake
                // locks no-op). Kotlin apps do getSystemService(POWER_SERVICE) as PowerManager, so a
                // null service crashes them ("null cannot be cast to non-null type
                // android.os.PowerManager" — Pandora's PandoraApp.onCreate).
                try {
                    Class<?> ipm = Class.forName("android.os.IPowerManager");
                    Class<?> its = Class.forName("android.os.IThermalService");
                    java.lang.reflect.Constructor<?> c = android.os.PowerManager.class
                            .getDeclaredConstructor(android.content.Context.class, ipm, its,
                                    android.os.Handler.class);
                    c.setAccessible(true);
                    // The 4th arg (Handler) MUST be non-null: PowerManager.WakeLock.acquire() uses
                    // the outer PowerManager's mHandler unconditionally (removeCallbacks/postDelayed
                    // for its auto-release timer). A null there NPE'd every wake-lock acquire --
                    // WorkManager acquires one for foreground work, so F-Droid's RepoUpdateWorker
                    // died and its repo list never populated. Give it the main-looper Handler.
                    android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
                    return c.newInstance(this, makePowerHandler(ipm), makeThermalHandler(its), h);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("uimode".equals(name)) {
                // UiModeManager(Context) — its ctor resolves ServiceManager.getServiceOrThrow("uimode")
                // (seeded → makeUiModeHandler). Kotlin/React Native apps do getSystemService(
                // UI_MODE_SERVICE) then a non-null cast to UiModeManager; a null service crashes them
                // (RN HostFunction: "null cannot be cast to non-null type android.app.UiModeManager").
                // getCurrentModeType reports NORMAL; night mode follows the Configuration a4l sets.
                try {
                    java.lang.reflect.Constructor<?> c = android.app.UiModeManager.class
                            .getDeclaredConstructor(android.content.Context.class);
                    c.setAccessible(true);
                    return c.newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("autofill".equals(name)) {
                // AutofillManager(Context, IAutoFillManager) — no-Binder proxy (Compose's
                // AndroidComposeView constructs an AndroidAutofill that requires a non-null one).
                try {
                    Class<?> iafm = Class.forName("android.view.autofill.IAutoFillManager");
                    java.lang.reflect.Constructor<?> c =
                            Class.forName("android.view.autofill.AutofillManager")
                                    .getDeclaredConstructor(android.content.Context.class, iafm);
                    c.setAccessible(true);
                    return c.newInstance(this, noAutofill(iafm));
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("accessibility".equals(name)) {
                // AccessibilityManager.getInstance(ctx) routes via ServiceManager("accessibility")
                // → IAccessibilityManager (seeded no-op). Compose reads it during view setup.
                try {
                    return Class.forName("android.view.accessibility.AccessibilityManager")
                            .getMethod("getInstance", android.content.Context.class)
                            .invoke(null, this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("connectivity".equals(name)) {
                // a4l's clean-room android.net.ConnectivityManager (on the boot classpath via
                // this bootstrap jar, backed by svc/net) has a public no-arg ctor. Reflective
                // so HostBootstrap need not compile against the shim's signature (it compiles
                // against the framework classes.jar, whose ConnectivityManager differs).
                try {
                    return Class.forName("android.net.ConnectivityManager")
                            .getConstructor().newInstance();
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("servicediscovery".equals(name)) {
                // a4l's clean-room android.net.nsd.NsdManager (boot classpath, backed by svc/nsd →
                // the host mDNS/DNS-SD daemon). Reflective for the same reason as connectivity/wifi.
                try {
                    return Class.forName("android.net.nsd.NsdManager").getConstructor().newInstance();
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("wifi".equals(name)) {
                // a4l's clean-room android.net.wifi.WifiManager (boot classpath, backed by svc/net →
                // the host network daemon's wireless device). Reflective for the same reason as
                // connectivity: HostBootstrap compiles against the framework classes.jar, whose
                // android.net.wifi differs from a4l's shim.
                try {
                    return Class.forName("android.net.wifi.WifiManager").getConstructor().newInstance();
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("vibrator".equals(name)) {
                // a4l has no haptics. The framework's own android.os.NullVibrator is the canonical
                // no-vibrator instance (a complete Vibrator whose methods no-op / report unsupported),
                // returned on devices without a vibrator. Hand it back rather than null: Jetpack
                // Compose's ProvideAndroidCompositionLocals does
                // getSystemService(Vibrator.class).areAllPrimitivesSupported(...) on SDK>=31 with NO
                // null guard, so a null service NPEs inside setContent — crashing composition (the app
                // renders blank). NullVibrator is @hide, so reflect getInstance().
                try {
                    return Class.forName("android.os.NullVibrator").getMethod("getInstance").invoke(null);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("textclassification".equals(name)) {
                // Android has this service on every device. With no classifier installed, as
                // here, its getTextClassifier() is TextClassifier.NO_OP. Apps do not check it
                // for null: Google Messages ended when a conversation was opened. One per
                // context, as on Android: an app may set a classifier of its own in it.
                synchronized (this) {
                    if (textClassification == null) {
                        textClassification =
                                new android.view.textclassifier.TextClassificationManager(this);
                    }
                    return textClassification;
                }
            }
            if ("vibrator_manager".equals(name)) {
                // The API 31 way to the same vibrator. An app that asks for the manager takes
                // its default vibrator with no check for null (Sonos's setup component does,
                // and failed to load for it).
                synchronized (AppContext.class) {
                    if (sVibratorManager == null) {
                        final Object none = getSystemService("vibrator");
                        if (none instanceof android.os.Vibrator)
                            sVibratorManager = new NoVibratorManager((android.os.Vibrator) none);
                    }
                    return sVibratorManager;
                }
            }
            if ("netstats".equals(name)) {
                // a4l's clean-room android.app.usage.NetworkStatsManager (boot classpath). The real
                // one lives in the connectivity apex (absent from a4l's bcp), and a4l has no per-uid
                // traffic accounting, so this is a no-data shim. Apps resolve it via getSystemService
                // (NETWORK_STATS_SERVICE) and often store it behind a Kotlin non-null assertion (Sonos
                // telemetry's NetworkWindowLogger does), which NPEs on a null service. Reflective for
                // the same reason as wifi/nsd: HostBootstrap compiles against the framework classes.jar
                // whose NetworkStatsManager ctor differs from a4l's shim.
                try {
                    return Class.forName("android.app.usage.NetworkStatsManager")
                            .getConstructor().newInstance();
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("download".equals(name)) {
                // android.app.DownloadManager. a4l has no download service/provider, but apps do
                // getSystemService(DOWNLOAD_SERVICE) then a Kotlin/DownloadManager cast — a null NPEs and
                // aborts composition (flicky's Installer.<init> does `getSystemService("download")
                // .getClass()`, blanking the app). Construct the real DownloadManager so the object
                // exists (its ctor only needs getContentResolver()/getPackageName(), which AppContext
                // provides); actual downloads need the (absent) downloads content provider. Try the
                // modern Context ctor, else the older ContentResolver+package one.
                try {
                    Class<?> dm = Class.forName("android.app.DownloadManager");
                    try {
                        java.lang.reflect.Constructor<?> c =
                                dm.getDeclaredConstructor(android.content.Context.class);
                        c.setAccessible(true);
                        return c.newInstance(this);
                    } catch (NoSuchMethodException e) {
                        java.lang.reflect.Constructor<?> c = dm.getDeclaredConstructor(
                                android.content.ContentResolver.class, String.class);
                        c.setAccessible(true);
                        return c.newInstance(getContentResolver(), getPackageName());
                    }
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("usb".equals(name)) {
                // a4l has no USB service. The framework's UsbManager built with no service is the
                // one Android code expects for that: getDeviceList() is empty, hasPermission()
                // false, getAccessoryList() null. SDL's HIDDeviceManager calls getDeviceList()
                // on it with no null guard, and SDL's activity failed in onCreate. The
                // constructor is @hide, so it is reflected.
                synchronized (AppContext.class) {
                    if (sUsbManager == null) {
                        try {
                            sUsbManager = Class.forName("android.hardware.usb.UsbManager")
                                    .getConstructor(android.content.Context.class,
                                            Class.forName("android.hardware.usb.IUsbManager"))
                                    .newInstance(this, null);
                        } catch (Throwable t) {
                            return null;
                        }
                    }
                    return sUsbManager;
                }
            }
            if ("bluetooth".equals(name)) {
                // a4l's clean-room android.bluetooth.BluetoothManager (boot classpath, backed by
                // svc/bluetooth → BlueZ). Reflective for the same reason as connectivity.
                try {
                    return Class.forName("android.bluetooth.BluetoothManager")
                            .getConstructor(android.content.Context.class).newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("audio".equals(name)) {
                // The real android.media.AudioManager (on the boot classpath); its stream-volume
                // calls route through the seeded IAudioService → svc/audio → host PipeWire.
                try {
                    java.lang.reflect.Constructor<?> c = android.media.AudioManager.class
                            .getDeclaredConstructor(android.content.Context.class);
                    c.setAccessible(true);
                    return c.newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("window".equals(name)) {
                // Dialog/PopupWindow/Toast: Window.setWindowManager casts to the final WindowManagerImpl
                // (can't subclass) + calls createLocalWindowManager, so return a real one. Its addView
                // -> WindowManagerGlobal.addView lands the decor in mViews; a4l composites from there
                // (presentOverlays) and the compat-delegate seed keeps ViewRootImpl.setView from
                // crashing on device-only compat paths.
                try {
                    seedWindowManagerGlobal();
                    seedCompatCallbacks();
                    return Class.forName("android.view.WindowManagerImpl")
                            .getConstructor(android.content.Context.class).newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("input_method".equals(name)) {
                // No IME and no Binder (ADR-3), but ViewRootImpl/ImeFocusController dereference the
                // InputMethodManager on the Dialog/PopupWindow add + remove paths. Use the framework's
                // OWN headless path: InputMethodManager.createStubInstance() (built for layoutlib) wires
                // a Proxy-stubbed IInputMethodManager (all IPCs return false/0/null) into the real ctor,
                // so getDelegate() is non-null and IME calls no-op. Reflective: createStubInstance is
                // private static.
                // a4l ALSO routes the real show/hide: wrap the stub's IInputMethodManager so
                // showSoftInput/hideSoftInput drive the compositor's text-input (text-input-v3) via
                // PresentDriver.setImeVisible, giving Compose/View text fields a real on-screen
                // keyboard. Both the direct showSoftInput(view) path and Compose's WindowInsets
                // requestImeShow → showSoftInput path funnel through mService.showSoftInput, so this
                // one hook catches both. Every other IPC still no-ops through the original stub.
                //
                // One for the app, as Android keeps one for a display. It holds which view
                // takes text (serveView); a new one for each caller knew of none.
                synchronized (IMM_LOCK) {
                if (sImm != null) return sImm;
                try {
                    java.lang.reflect.Method m = android.view.inputmethod.InputMethodManager.class
                            .getDeclaredMethod("createStubInstance", int.class, android.os.Looper.class);
                    m.setAccessible(true);
                    Object imm = m.invoke(null, 0 /* Display.DEFAULT_DISPLAY */,
                            android.os.Looper.getMainLooper());
                    try {
                        Class<?> iimm = Class.forName("com.android.internal.view.IInputMethodManager");
                        java.lang.reflect.Field svcF = android.view.inputmethod.InputMethodManager.class
                                .getDeclaredField("mService");
                        svcF.setAccessible(true);
                        final Object orig = svcF.get(imm);
                        Object wrapped = java.lang.reflect.Proxy.newProxyInstance(
                                iimm.getClassLoader(), new Class<?>[]{iimm},
                                (p, method, a) -> {
                                    final String mn = method.getName();
                                    imeDiagCall("imm", mn);
                                    // Shown or hidden, as the app is told: the stub's
                                    // answer is false, which reads as a refusal.
                                    if (mn.startsWith("showSoftInput")) {
                                        keyboardAsked(true);
                                        PresentDriver.askKeyboard();
                                        return true;
                                    }
                                    if (mn.startsWith("hideSoftInput")) {
                                        keyboardAsked(false);
                                        PresentDriver.setImeVisible(false);
                                        return true;
                                    }
                                    // No Android input method to bind: InputMethodManager
                                    // takes the answer apart, and reports a null as a bug.
                                    if (mn.equals("startInputOrWindowGainedFocus")) {
                                        // The field says what it takes; again when an app
                                        // changes that (TextView.setInputType).
                                        for (Object o : a) {
                                            if (!(o instanceof android.view.inputmethod.EditorInfo))
                                                continue;
                                            final int type = ((android.view.inputmethod
                                                    .EditorInfo) o).inputType;
                                            if (type == 0) keyboardAsked(false);
                                            PresentDriver.setImeType(type);
                                        }
                                        // Input starts or ends for the served view: a Compose
                                        // field took or lost the focus inside its one view,
                                        // which no view focus change tells of.
                                        PresentDriver.syncImeFocusSoon();
                                        return Class.forName(
                                                "com.android.internal.inputmethod.InputBindResult")
                                                .getField("NO_IME").get(null);
                                    }
                                    // Delegate to the original stub for the return value / its state.
                                    final Object r;
                                    try {
                                        r = method.invoke(orig, a);
                                    } catch (java.lang.reflect.InvocationTargetException e) {
                                        throw e.getCause();
                                    }
                                    // No Android input method is installed: the lists of them
                                    // are empty, not null. InputMethodManager hands them to the
                                    // app as they come, and apps iterate them unguarded.
                                    if (r == null && method.getReturnType() == java.util.List.class)
                                        return new java.util.ArrayList<Object>();
                                    return r;
                                });
                        svcF.set(imm, wrapped);  // final field; setAccessible bypasses (as elsewhere)
                    } catch (Throwable ignored) {}
                    sImm = imm;
                    return imm;
                } catch (Throwable t) {
                    return null;
                }
                }
            }
            if ("storage".equals(name)) {
                // The real android.os.storage.StorageManager(Context, Looper); its ctor resolves
                // ServiceManager.getServiceOrThrow("mount") — seeded above → getVolumeList works.
                try {
                    java.lang.reflect.Constructor<?> c = Class.forName("android.os.storage.StorageManager")
                            .getDeclaredConstructor(android.content.Context.class, android.os.Looper.class);
                    c.setAccessible(true);
                    return c.newInstance(this, android.os.Looper.getMainLooper());
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("media_router".equals(name)) {
                // android.media.MediaRouter over a no-op IMediaRouterService (seeded in the
                // ServiceManager): the device's own audio route and nothing to cast to. Never
                // null: androidx.mediarouter calls it unguarded, and a MediaRouteButton in a
                // layout (a Cast button) fails the whole inflate without it.
                Object made = madeManager(name);
                if (made != null) return made;
                try {
                    java.lang.reflect.Constructor<?> c = android.media.MediaRouter.class
                            .getDeclaredConstructor(android.content.Context.class);
                    c.setAccessible(true);
                    return keepManager(name, c.newInstance(this));
                } catch (Throwable t) {
                    Throwable cause = t instanceof java.lang.reflect.InvocationTargetException
                            && t.getCause() != null ? t.getCause() : t;
                    android.util.Log.w("acl", "MediaRouter: " + cause, cause);
                    return null;
                }
            }
            if ("appwidget".equals(name)) {
                // AppWidgetManager(Context, IAppWidgetService). No home screen hosts widgets:
                // the app has none placed, and updates to them are dropped. Never null, for
                // the reason given for UsageStatsManager below.
                Object made = madeManager(name);
                if (made != null) return made;
                try {
                    Class<?> iaw = Class.forName("com.android.internal.appwidget.IAppWidgetService");
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(iaw.getClassLoader(),
                            new Class<?>[]{iaw}, (p, m, a) -> {
                                final Class<?> rt = m.getReturnType();
                                if (rt == int[].class) return new int[0];
                                if (rt.getName().equals("android.content.pm.ParceledListSlice"))
                                    return rt.getConstructor(java.util.List.class)
                                            .newInstance(new java.util.ArrayList<Object>());
                                return defaultValue(rt);
                            });
                    java.lang.reflect.Constructor<?> c = android.appwidget.AppWidgetManager.class
                            .getDeclaredConstructor(android.content.Context.class, iaw);
                    c.setAccessible(true);
                    return keepManager(name, c.newInstance(this, svc));
                } catch (Throwable t) {
                    android.util.Log.w("acl", "AppWidgetManager: " + t);
                    return null;
                }
            }
            if ("telecom".equals(name)) {
                // The framework's own class. It answers for the calls of the host's modem
                // (HostTelephony), and with no modem for a device that has no telecom service:
                // no call, no account to place one with.
                Object made = madeManager(name);
                return made != null ? made
                        : keepManager(name, new android.telecom.TelecomManager(this));
            }
            if ("locale".equals(name)) {
                Object made = madeManager(name);
                return made != null ? made : keepManager(name, localeManager());
            }
            if ("camera".equals(name)) {
                Object made = madeManager(name);
                return made != null ? made : keepManager(name, cameraManager());
            }
            if ("role".equals(name)) {
                // The SMS role is the one role (HostPermissions). The framework's own SMS
                // code asks it too.
                Object made = madeManager(name);
                return made != null ? made
                        : keepManager(name, new android.app.role.RoleManager(
                                new android.app.role.RoleManager.Host() {
                                    @Override public boolean available(String role) {
                                        return HostPermissions.roleAvailable(role);
                                    }
                                    @Override public boolean held(String role) {
                                        return HostPermissions.roleHeld(role);
                                    }
                                    @Override public String holder(String role) {
                                        return HostPermissions.roleHolder(role);
                                    }
                                }));
            }
            if ("account".equals(name)) {
                // AccountManager over the app's own accounts (AppAccounts). One per process:
                // it holds the accounts. Never null: AccountManager.get() is declared
                // non-null and an app that injects it fails on null.
                Object made = madeManager(name);
                if (made != null) return made;
                final Object am = AppAccounts.manager(this, getDataDir());
                return am != null ? keepManager(name, am) : null;
            }
            if ("shortcut".equals(name)) {
                // ShortcutManager(Context, IShortcutService). There is no launcher to publish
                // shortcuts to: sets and updates are accepted and dropped, queries are empty.
                // Never null, for the reason given for UsageStatsManager below.
                Object made = madeManager(name);
                if (made != null) return made;
                try {
                    Class<?> iss = Class.forName("android.content.pm.IShortcutService");
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(iss.getClassLoader(),
                            new Class<?>[]{iss}, (p, m, a) -> {
                                final Class<?> rt = m.getReturnType();
                                // ShortcutManager calls getList() on what the service returns.
                                if (rt.getName().equals("android.content.pm.ParceledListSlice"))
                                    return rt.getConstructor(java.util.List.class)
                                            .newInstance(new java.util.ArrayList<Object>());
                                final String mn = m.getName();
                                if (mn.equals("getMaxShortcutCountPerActivity")) return 15;
                                if (rt == boolean.class && (mn.startsWith("set")
                                        || mn.startsWith("add") || mn.startsWith("update")))
                                    return Boolean.TRUE;
                                return defaultValue(rt);
                            });
                    java.lang.reflect.Constructor<?> c = android.content.pm.ShortcutManager.class
                            .getDeclaredConstructor(android.content.Context.class, iss);
                    c.setAccessible(true);
                    return keepManager(name, c.newInstance(this, svc));
                } catch (Throwable t) {
                    android.util.Log.w("acl", "ShortcutManager: " + t);
                    return null;
                }
            }
            if ("usagestats".equals(name)) {
                // UsageStatsManager(Context, IUsageStatsManager). a4l keeps no usage history:
                // queries come back empty and the app is in the active standby bucket. A null
                // manager is worse than an empty one: an app that injects it (Pandora's Dagger
                // graph, a non-null @Provides) fails to create whatever needs it.
                Object made = madeManager(name);
                if (made != null) return made;
                try {
                    Class<?> ius = Class.forName("android.app.usage.IUsageStatsManager");
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(ius.getClassLoader(),
                            new Class<?>[]{ius}, (p, m, a) -> {
                                final Class<?> rt = m.getReturnType();
                                if (m.getName().equals("getAppStandbyBucket") && rt == int.class)
                                    return android.app.usage.UsageStatsManager.STANDBY_BUCKET_ACTIVE;
                                if (rt.getName().equals("android.content.pm.ParceledListSlice"))
                                    return rt.getConstructor(java.util.List.class)
                                            .newInstance(new java.util.ArrayList<Object>());
                                return defaultValue(rt);
                            });
                    java.lang.reflect.Constructor<?> c = android.app.usage.UsageStatsManager.class
                            .getDeclaredConstructor(android.content.Context.class, ius);
                    c.setAccessible(true);
                    return keepManager(name, c.newInstance(this, svc));
                } catch (Throwable t) {
                    android.util.Log.w("acl", "UsageStatsManager: " + t);
                    return null;
                }
            }
            if ("user".equals(name)) {
                // UserManager(Context, IUserManager). Chromium's WebView reads
                // getApplicationRestrictions() (managed-config); a null service NPEs, and a default
                // (null) Bundle NPEs its caller — so back it with a proxy returning an EMPTY Bundle for
                // the *Restrictions reads and defaults otherwise. Single-user host (ADR-3).
                try {
                    Class<?> ium = Class.forName("android.os.IUserManager");
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(ium.getClassLoader(),
                            new Class<?>[]{ium}, (p, m, a) -> {
                                String mn = m.getName();
                                // getUserRestrictions, getApplicationRestrictionsForUser, ...
                                if (mn.contains("Restrictions") && m.getReturnType() == android.os.Bundle.class)
                                    return new android.os.Bundle();
                                // The host user is past first-unlock and running. Default here is false,
                                // which reads as Direct Boot Mode: FirebaseApp then POSTPONES init
                                // ("Device in Direct Boot Mode: postponing initialization"), leaving
                                // Firebase Performance's singleton null so its background gauge task NPEs
                                // -- and Pandora's StatsUncaughtExceptionHandler System.exit(0)s the
                                // process on that uncaught exception. Adobe's SDK bails the same way.
                                // Report the user unlocked/running so credential-locked-gated init runs.
                                if ((mn.equals("isUserUnlocked") || mn.equals("isUserUnlockingOrUnlocked")
                                        || mn.equals("isUserRunning") || mn.equals("isUserRunningOrStopping"))
                                        && m.getReturnType() == boolean.class)
                                    return Boolean.TRUE;
                                // One user, its own only profile. A null array is an NPE in
                                // UserManager.getUserProfiles (Play services calls it).
                                if (mn.startsWith("getProfileIds") && m.getReturnType() == int[].class
                                        && a != null && a.length > 0 && a[0] instanceof Integer)
                                    return new int[]{(Integer) a[0]};
                                return defaultValue(m.getReturnType());
                            });
                    java.lang.reflect.Constructor<?> c = android.os.UserManager.class
                            .getDeclaredConstructor(android.content.Context.class, ium);
                    c.setAccessible(true);
                    return c.newInstance(this, svc);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("stats".equals(name)) return new android.app.StatsManager(this);
            if ("crossprofileapps".equals(name)) {
                // CrossProfileApps(Context, ICrossProfileApps). One user with no work profile:
                // getTargetUserProfiles() is an empty list, and nothing can be started in
                // another profile. Play services looks for a work profile and does not expect
                // null.
                return new android.content.pm.CrossProfileApps(this,
                        (android.content.pm.ICrossProfileApps)
                                noop(android.content.pm.ICrossProfileApps.class));
            }
            if ("domain_verification".equals(name)) {
                // DomainVerificationManager: the web links an app has proven to be its own. a4l
                // checks none, so no app has any: the queries answer an empty list or null.
                return new android.content.pm.verify.domain.DomainVerificationManager(this,
                        (android.content.pm.verify.domain.IDomainVerificationManager) noop(
                                android.content.pm.verify.domain.IDomainVerificationManager.class));
            }
            if ("appops".equals(name)) {
                // AppOpsManager(Context, IAppOpsService). Settings.canDrawOverlays() ->
                // AppOpsManager.checkOpNoThrow -> IAppOpsService.checkOperation; a null service NPEs
                // (Telegram's onStart -> GroupCallPip.updateVisibility -> canDrawOverlays). Back it
                // with a proxy: checkOperation etc. return MODE_ALLOWED, which is 0 == the default int,
                // so defaultValue answers every op-mode query as allowed (a desktop app may draw
                // overlays / note ops freely). No per-op policy here.
                try {
                    Class<?> iao = Class.forName("com.android.internal.app.IAppOpsService");
                    Object svc = makeAppOpsHandler(iao);
                    java.lang.reflect.Constructor<?> c = android.app.AppOpsManager.class
                            .getDeclaredConstructor(android.content.Context.class, iao);
                    c.setAccessible(true);
                    return c.newInstance(this, svc);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("restrictions".equals(name)) {
                // RestrictionsManager: the settings an organization gives an app on a managed
                // device. Teams reads them as its sign-in screen opens, and with no manager its
                // onCreate threw, so "Get started" did nothing. A host is no managed device: no
                // restrictions (an empty Bundle, as Android gives an app with none), and no
                // restrictions provider.
                try {
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(
                            android.content.IRestrictionsManager.class.getClassLoader(),
                            new Class<?>[]{android.content.IRestrictionsManager.class},
                            (p, m, a) -> m.getReturnType() == android.os.Bundle.class
                                    ? new android.os.Bundle() : defaultValue(m.getReturnType()));
                    return new android.content.RestrictionsManager(this,
                            (android.content.IRestrictionsManager) svc);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("deviceidle".equals(name) || "power_exemption".equals(name)) {
                // DeviceIdleManager, and PowerExemptionManager over it: which apps are exempt
                // from power saving. PowerManager.isIgnoringBatteryOptimizations asks the second,
                // and with none it threw; Teams asks on each telemetry event, and each thread that
                // asked died, thousands a minute. a4l has no Doze and never holds an app's work
                // back to save power, so every app is exempt: the allowlist queries answer
                // true. An app that asked to be exempted
                // (ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS) then sees that it is, and stops
                // asking. Every other query answers its type's default.
                try {
                    Object svc = java.lang.reflect.Proxy.newProxyInstance(
                            android.os.IDeviceIdleController.class.getClassLoader(),
                            new Class<?>[]{android.os.IDeviceIdleController.class},
                            (p, m, a) -> m.getName().startsWith("isPowerSaveWhitelist")
                                    ? Boolean.TRUE : defaultValue(m.getReturnType()));
                    android.os.DeviceIdleManager idle = new android.os.DeviceIdleManager(this,
                            (android.os.IDeviceIdleController) svc);
                    return "deviceidle".equals(name) ? idle
                            : new android.os.PowerExemptionManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("telephony_registry".equals(name)) {
                // TelephonyManager.registerTelephonyCallback() takes its registry from here and
                // throws IllegalStateException("telephony service is null.") without one, which
                // ended Waze's Application.onCreate part way. The manager's ITelephonyRegistry
                // is HostTelephony's: a callback registers and is called as the host's modem
                // changes, or never, with no modem.
                try {
                    return new android.telephony.TelephonyRegistryManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("phone".equals(name)) {
                // TelephonyManager(Context): Chromium's AndroidNetworkLibrary /
                // NetworkChangeNotifierAutoDetect classify the connection via TelephonyManager
                // (getSignalStrength/getNetworkType); a null service NPEs and chromium's JNI
                // CheckException aborts the process. The real manager answers from the host's
                // modem (HostTelephony); with none it has no telephony binder and returns
                // null/defaults, which chromium handles.
                try {
                    return new android.telephony.TelephonyManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("carrier_config".equals(name)) {
                // CarrierConfigManager(Context). Its loader is HostTelephony's while the host
                // has a modem; with none it answers null, as with no phone process.
                try {
                    return new android.telephony.CarrierConfigManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("telephony_subscription_service".equals(name)) {
                // SubscriptionManager(Context). One subscription while the host's modem has a
                // SIM (HostTelephony). With no modem there is no subscription service, and it
                // answers as a device without a SIM. Play services' check-in lists them.
                try {
                    return new android.telephony.SubscriptionManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("sms".equals(name)) {
                // SmsManager, which sends by the host's modem (SmsSender). With none it throws
                // when it is used, as on a device without telephony.
                return android.telephony.SmsManager.getSmsManagerForContextAndSubscriptionId(
                        this, android.telephony.SubscriptionManager.DEFAULT_SUBSCRIPTION_ID);
            }
            if ("batterymanager".equals(name)) {
                // BatteryManager(Context, IBatteryStats, IBatteryPropertiesRegistrar), backed by the
                // host UPower daemon via svc/battery (BatteryBridge.snapshot()). Chromium's
                // AndroidBatteryMetrics calls PowerMonitor.getRemainingBatteryCapacity() ->
                // getIntProperty(BATTERY_PROPERTY_CAPACITY); a null service NPEs and chromium's JNI
                // CheckException aborts the process. getIntProperty -> queryProperty -> the properties
                // registrar's getProperty(id, BatteryProperty) — so supply a registrar that fills the
                // property from the real UPower snapshot [level,scale,temp,mV,status,health,plugged,
                // present]. Capacity/status are answered; other BATTERY_PROPERTY_* (charge/current/
                // energy counters, which UPower's DisplayDevice doesn't expose) return non-zero so
                // BatteryManager yields the "unknown" sentinel rather than a fabricated value.
                // AclBatteryManager extends BatteryManager and answers getIntProperty from the UPower
                // snapshot; allocateHollow skips BatteryManager's ctor (which resolves batterystats/
                // batteryproperties Binder services + android.os.BatteryProperty, none on a4l's boot
                // classpath — the real queryProperty path can't run here).
                try {
                    return allocateHollow(AclBatteryManager.class);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("captioning".equals(name)) {
                // CaptioningManager(Context): the WebView's onAttachedToWindow (via its media/
                // accessibility setup) registers a CaptioningChangeListener; a null service NPEs and
                // aborts dispatchAttachedToWindow — leaving the tree not-attached-to-window (which
                // forces WebView's software draw path). The real manager reads captioning Settings
                // (all defaults/off on the host) and its listener registration is inert.
                try {
                    return new android.view.accessibility.CaptioningManager(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            if ("location".equals(name)) {
                // Real android.location.LocationManager with a4l's bridging ILocationManager, which
                // drives the native acl::svc::location hub (host GeoClue2 over D-Bus) instead of
                // system_server's LocationManagerService. openmaps' onCreate → permissionsAPI →
                // requestLocationUpdates() NPE'd on a null service; a real, host-backed one fixes it.
                try {
                    return new android.location.LocationManager(this, AclLocationManager.newService());
                } catch (Throwable t) {
                    return null;
                }
            }
            return null;
        }
        // getSystemService(Class) → getSystemServiceName(Class) → getSystemService(String).
        // Map the classes we back; unknown → null name → getSystemService(Class) yields null
        // (remaining Managers are svc/-routed later, ADR-2). @hide → compiled vs classes.jar.
        @Override public String getSystemServiceName(Class<?> serviceClass) {
            if (serviceClass == android.app.ActivityManager.class) return "activity";
            if (serviceClass == android.app.usage.UsageStatsManager.class) return "usagestats";
            if (serviceClass == android.accounts.AccountManager.class) return "account";
            // Google's client library asks for it by class, unchecked, before each connection to
            // Play services.
            if (serviceClass == android.app.admin.DevicePolicyManager.class)
                return "device_policy";
            if (serviceClass == android.app.DownloadManager.class) return "download";
            if (serviceClass == android.app.role.RoleManager.class) return "role";
            if (serviceClass == android.telecom.TelecomManager.class) return "telecom";
            if (serviceClass == android.app.LocaleManager.class) return "locale";
            if (serviceClass == android.hardware.camera2.CameraManager.class) return "camera";
            if (serviceClass == android.content.pm.ShortcutManager.class) return "shortcut";
            if (serviceClass == android.appwidget.AppWidgetManager.class) return "appwidget";
            if (serviceClass == android.media.MediaRouter.class) return "media_router";
            if (serviceClass == android.app.job.JobScheduler.class) return "jobscheduler";
            if (serviceClass == android.content.rollback.RollbackManager.class) return "rollback";
            if (serviceClass == android.view.accessibility.AccessibilityManager.class) return "accessibility";
            if (serviceClass == android.view.autofill.AutofillManager.class) return "autofill";
            if (serviceClass == android.content.ClipboardManager.class) return "clipboard";
            if (serviceClass == android.app.NotificationManager.class) return "notification";
            if ("android.hardware.display.DisplayManager".equals(serviceClass.getName())) return "display";
            // ConnectivityManager compared by name (off this compile classpath, see above).
            if ("android.net.ConnectivityManager".equals(serviceClass.getName())) return "connectivity";
            if ("android.net.wifi.WifiManager".equals(serviceClass.getName())) return "wifi";
            if ("android.net.nsd.NsdManager".equals(serviceClass.getName())) return "servicediscovery";
            if ("android.app.usage.NetworkStatsManager".equals(serviceClass.getName())) return "netstats";
            if ("android.os.Vibrator".equals(serviceClass.getName())) return "vibrator";
            if ("android.os.VibratorManager".equals(serviceClass.getName())) return "vibrator_manager";
            if (serviceClass == android.view.textclassifier.TextClassificationManager.class)
                return "textclassification";
            if ("android.bluetooth.BluetoothManager".equals(serviceClass.getName())) return "bluetooth";
            if (serviceClass == android.hardware.usb.UsbManager.class) return "usb";
            if (serviceClass == android.os.storage.StorageManager.class) return "storage";
            if (serviceClass == android.os.UserManager.class) return "user";
            if (serviceClass == android.app.AppOpsManager.class) return "appops";
            if (serviceClass == android.app.StatsManager.class) return "stats";
            if (serviceClass == android.content.pm.CrossProfileApps.class) return "crossprofileapps";
            if (serviceClass == android.content.pm.verify.domain.DomainVerificationManager.class)
                return "domain_verification";
            if (serviceClass == android.hardware.SensorManager.class) return "sensor";
            if (serviceClass == android.location.LocationManager.class) return "location";
            if (serviceClass == android.view.accessibility.CaptioningManager.class) return "captioning";
            if (serviceClass == android.os.BatteryManager.class) return "batterymanager";
            // Kotlin getSystemService(UiModeManager::class.java)!! (React Native reads UI_MODE_SERVICE)
            // and getSystemService(WallpaperManager::class.java)!! (dynamic theming) — a null name NPEs.
            if (serviceClass == android.app.UiModeManager.class) return "uimode";
            if (serviceClass == android.os.PowerManager.class) return "power";
            if (serviceClass == android.media.session.MediaSessionManager.class) return "media_session";
            if (serviceClass == android.app.WallpaperManager.class) return "wallpaper";
            if (serviceClass == android.telephony.TelephonyManager.class) return "phone";
            if (serviceClass == android.telephony.SmsManager.class) return "sms";
            if (serviceClass == android.telephony.CarrierConfigManager.class)
                return "carrier_config";
            if (serviceClass == android.telephony.SubscriptionManager.class)
                return "telephony_subscription_service";
            if (serviceClass == android.content.RestrictionsManager.class) return "restrictions";
            if (serviceClass == android.os.DeviceIdleManager.class) return "deviceidle";
            if (serviceClass == android.os.PowerExemptionManager.class) return "power_exemption";
            if (serviceClass == android.telephony.TelephonyRegistryManager.class)
                return "telephony_registry";
            if (serviceClass == android.hardware.input.InputManager.class) return "input";
            // ViewRootImpl.<init> reads getSystemService(AudioManager.class) (navigation sound
            // effects); map it so the Dialog/PopupWindow add path gets a real AudioManager.
            if (serviceClass == android.media.AudioManager.class) return "audio";
            // ImeFocusController.getImmDelegate() does getSystemService(InputMethodManager.class)
            // .getDelegate(); a Dialog add/remove NPEs here if it returns null. Map it.
            if (serviceClass == android.view.inputmethod.InputMethodManager.class) return "input_method";
            // These are reached as getSystemService(SomeManager::class.java)!! (Kotlin non-null), so a
            // null name NPEs — EventFahrplan hits all three (onCreate/onAttach/onViewCreated). a4l backs
            // each by string name below. (The real SystemServiceRegistry.getSystemServiceName is not a
            // usable fallback here — its class init is unreliable on a4l's headless image and returns
            // null for these — so map them explicitly.)
            if ("android.permission.PermissionCheckerManager".equals(serviceClass.getName()))
                return "permission_checker";
            if (serviceClass == android.app.KeyguardManager.class) return "keyguard";
            if (serviceClass == android.app.StatusBarManager.class) return "statusbar";
            if (serviceClass == android.media.projection.MediaProjectionManager.class)
                return "media_projection";
            if (serviceClass == android.app.blob.BlobStoreManager.class) return "blob_store";
            if (serviceClass == android.app.AlarmManager.class) return "alarm";
            if (serviceClass == android.view.LayoutInflater.class) return "layout_inflater";
            // Flutter's FlutterEngine ctor reads getSystemService(WindowManager.class) via
            // ViewUtils.calculateMaximumDisplayMetrics; an unmapped null WindowManager NPEs the ctor
            // (half-built engine -> the raster thread then crashes). a4l backs "window" (a real
            // WindowManagerImpl, line ~735), so map the class too.
            if (serviceClass == android.view.WindowManager.class) return "window";
            return null;
        }

        // No general broadcast bus yet — accept registrations as no-ops, but return the current
        // sticky Intent so sticky reads get real values (not an NPE). ACTION_BATTERY_CHANGED is
        // served from the host UPower backend (svc/battery via BatteryBridge); other actions get
        // an empty Intent. A receiver registered for the battery action is delivered the current
        // state once (sticky semantics). General broadcasts remain an svc/ concern.
        // Registered {receiver, filter} pairs — a minimal broadcast bus for the events a4l
        // actually sources (battery, bluetooth). deliverBroadcast fans an Intent to matches.
        // One list for the process, as Android has one bus: a receiver registered through
        // one context (an Activity's, the Application's) gets what is sent through another,
        // and what another process of the app sends (HostBootstrap.serveBroadcast).
        // Each: {receiver, filter, the context it was registered with, the permission a sender
        // from another app must ask for (or null), its Handler (or null: the main thread),
        // Boolean whether other apps reach it}.
        private static final java.util.List<Object[]> receivers = new java.util.ArrayList<>();

        /**
         * The receivers registered here that take {@code intent} from another app (AppBroadcasts):
         * those exported, as Android counts a receiver registered without RECEIVER_NOT_EXPORTED,
         * whose filter matches it, in the order they were registered. Entries as in receivers.
         */
        static java.util.List<Object[]> registeredForOtherApp(android.content.Intent intent) {
            final java.util.List<Object[]> out = new java.util.ArrayList<>();
            final AppContext c = sAppContext;
            if (c == null || intent == null || intent.getComponent() != null) return out;
            final java.util.List<Object[]> all;
            synchronized (receivers) { all = new java.util.ArrayList<>(receivers); }
            for (Object[] e : all) {
                if (!Boolean.TRUE.equals(e[5])) continue;
                if (((android.content.IntentFilter) e[1]).match(c.getContentResolver(), intent,
                        false, "acl.broadcast") >= 0) {
                    out.add(e);
                }
            }
            return out;
        }

        private android.content.Intent stickyFor(android.content.BroadcastReceiver r,
                android.content.IntentFilter f) {
            return stickyFor(r, f, null, null, 0);
        }

        private android.content.Intent stickyFor(android.content.BroadcastReceiver r,
                android.content.IntentFilter f, String perm, android.os.Handler h, int flags) {
            if (r != null && f != null) {
                final boolean exported =
                        (flags & android.content.Context.RECEIVER_NOT_EXPORTED) == 0;
                synchronized (receivers) {
                    receivers.add(new Object[] { r, f, this, perm, h, exported });
                }
                if (f.hasAction(HostSms.RECEIVED)) HostSms.listen();
                if (f.hasAction(android.telephony.TelephonyManager.ACTION_PHONE_STATE_CHANGED))
                    HostTelephony.watchCalls();
            }
            android.content.Intent sticky = new android.content.Intent();
            if (f != null && f.hasAction(android.content.Intent.ACTION_BATTERY_CHANGED)) {
                try { sticky = BatteryBridge.batteryIntent(); } catch (Throwable ignored) {}
                if (r != null) {
                    try { r.onReceive(this, sticky); } catch (Throwable ignored) {}
                }
            }
            return sticky;
        }

        // Fan `intent` out to every registered receiver whose filter carries its action. Callers
        // deliver on the main thread (HostBootstrap.deliverBroadcast).
        void deliverBroadcast(android.content.Intent intent) { deliverBroadcast(intent, 0); }

        // `code`, if not 0, is the result code a PendingIntent was sent with, which a
        // receiver asks for with getResultCode.
        void deliverBroadcast(android.content.Intent intent, int code) {
            if (intent == null || intent.getAction() == null) return;
            final String action = intent.getAction();
            final java.util.List<android.content.BroadcastReceiver> targets = receiversFor(action);
            android.util.Log.i("acl.broadcast", "deliver " + action + " -> " + targets.size()
                    + " receiver(s)");
            // Each with a PendingResult, as Android gives every receiver: one that goes on
            // with goAsync is handed it, and finishes it later. Without one goAsync
            // returns null, and Play services' receiver of PACKAGE_ADDED then ended its
            // process on the null.
            for (android.content.BroadcastReceiver r : targets) {
                receive(r, new android.content.BroadcastReceiver.PendingResult(code, null,
                        null, android.content.BroadcastReceiver.PendingResult.TYPE_REGISTERED,
                        false /*ordered*/, false /*sticky*/, null, 0, intent.getFlags()),
                        intent);
            }
        }
        // The receivers registered for an action, in the order they were registered.
        private java.util.List<android.content.BroadcastReceiver> receiversFor(String action) {
            final java.util.List<android.content.BroadcastReceiver> targets = new java.util.ArrayList<>();
            if (action == null) return targets;
            synchronized (receivers) {
                for (Object[] e : receivers) {
                    if (((android.content.IntentFilter) e[1]).hasAction(action)) {
                        targets.add((android.content.BroadcastReceiver) e[0]);
                    }
                }
            }
            return targets;
        }

        /**
         * An ordered broadcast. The app's receivers for the action get it one at a time, each
         * with the result the one before it left, and each may change the result or abort
         * the broadcast. The sender's own receiver comes last, with the result as it then
         * is, whether or not the broadcast was aborted. With no receiver for the action it
         * gets back the result it sent, which is what an app that asks another app that is
         * not installed gets on Android.
         *
         * <p>Delivered from the main loop after the send has returned, as on Android, and
         * the sender's receiver on the Handler it named. A receiver that goes on with
         * goAsync is not waited for: the result is read when its onReceive returns.
         */
        private void deliverOrdered(final android.content.Intent intent, final String perm,
                final android.content.BroadcastReceiver last, final android.os.Handler scheduler,
                final int initialCode, final String initialData,
                final android.os.Bundle initialExtras) {
            if (intent == null) return;
            if (AppBroadcasts.otherApp(intent) != null) {  // another app's package: to that app
                AppBroadcasts.send(this, intent, true, perm, last, scheduler, initialCode,
                        initialData, initialExtras);
                return;
            }
            mainHandler().post(() -> {
                final java.util.List<android.content.BroadcastReceiver> targets =
                        receiversFor(intent.getAction());
                android.util.Log.i("acl.broadcast", "deliver ordered " + intent.getAction()
                        + " -> " + targets.size() + " receiver(s)"
                        + (last != null ? " and the sender's" : ""));
                int code = initialCode;
                String data = initialData;
                android.os.Bundle extras = initialExtras;
                for (android.content.BroadcastReceiver r : targets) {
                    final android.content.BroadcastReceiver.PendingResult pr = orderedResult(
                            code, data, extras, intent);
                    receive(r, pr, intent);
                    code = pr.getResultCode();
                    data = pr.getResultData();
                    extras = pr.getResultExtras(false);
                    if (pr.getAbortBroadcast()) break;
                }
                if (last == null) return;
                final android.content.BroadcastReceiver.PendingResult pr =
                        orderedResult(code, data, extras, intent);
                if (scheduler != null && scheduler.getLooper() != android.os.Looper.myLooper()) {
                    scheduler.post(() -> receive(last, pr, intent));
                } else {
                    receive(last, pr, intent);
                }
            });
        }
        private static android.content.BroadcastReceiver.PendingResult orderedResult(int code,
                String data, android.os.Bundle extras, android.content.Intent intent) {
            return new android.content.BroadcastReceiver.PendingResult(code, data, extras,
                    android.content.BroadcastReceiver.PendingResult.TYPE_REGISTERED,
                    true /*ordered*/, false /*sticky*/, null, 0, intent.getFlags());
        }
        private void receive(android.content.BroadcastReceiver r,
                android.content.BroadcastReceiver.PendingResult pr,
                android.content.Intent intent) {
            r.setPendingResult(pr);
            try {
                r.onReceive(this, intent);
            } catch (Throwable t) {
                android.util.Log.w("acl.broadcast", "a receiver of " + intent.getAction()
                        + " threw: " + t);
            } finally {
                // Left in place for a receiver that took it with goAsync: it is that
                // receiver's own by then.
                if (r.getPendingResult() == pr) r.setPendingResult(null);
            }
        }
        @Override public android.content.Intent registerReceiver(
                android.content.BroadcastReceiver r, android.content.IntentFilter f) {
            return stickyFor(r, f);
        }
        @Override public android.content.Intent registerReceiver(
                android.content.BroadcastReceiver r, android.content.IntentFilter f, int flags) {
            return stickyFor(r, f, null, null, flags);
        }
        @Override public android.content.Intent registerReceiver(
                android.content.BroadcastReceiver r, android.content.IntentFilter f,
                String perm, android.os.Handler h) {
            return stickyFor(r, f, perm, h, 0);
        }
        @Override public android.content.Intent registerReceiver(
                android.content.BroadcastReceiver r, android.content.IntentFilter f,
                String perm, android.os.Handler h, int flags) {
            return stickyFor(r, f, perm, h, flags);
        }
        @Override public void unregisterReceiver(android.content.BroadcastReceiver r) {
            synchronized (receivers) {
                for (java.util.Iterator<Object[]> it = receivers.iterator(); it.hasNext();) {
                    if (it.next()[0] == r) it.remove();
                }
            }
        }
        // A broadcast the app sends: to its receivers here, those it registered and those its
        // manifest declares, and, with the app's processes apart, to those of its other
        // running processes (forwardBroadcast).
        private void send(android.content.Intent i) { send(i, 0); }
        private void send(android.content.Intent i, int code) {
            if (AppBroadcasts.otherApp(i) != null) {  // another app's package: to that app
                AppBroadcasts.send(this, i, false, null, null, null, code, null, null);
                return;
            }
            deliverBroadcast(i, code);
            ManifestReceivers.deliver(i, code);
            HostBootstrap.forwardBroadcast(i, code);
        }
        @Override public void sendBroadcast(android.content.Intent i) { send(i); }
        @Override public void sendBroadcast(android.content.Intent i, String perm) { send(i); }
        // Every other way to send one. ContextWrapper hands each to its base, and this
        // context has none: Google's Meet add-on SDK sends an ordered broadcast when it is
        // started, and that was a NullPointerException on the main thread of Spotify 9. The
        // receivers are the app's own, so the permission, the app op, the options and the
        // user a broadcast names are not looked at. Nothing is kept of a sticky one.
        @Override public void sendBroadcast(android.content.Intent i, String perm,
                android.os.Bundle options) { send(i); }
        @Override public void sendBroadcast(android.content.Intent i, String perm, int appOp) {
            send(i);
        }
        @Override public void sendBroadcastMultiplePermissions(android.content.Intent i,
                String[] perms) { send(i); }
        @Override public void sendBroadcastMultiplePermissions(android.content.Intent i,
                String[] perms, String[] excludedPerms, String[] excludedPackages) {
            send(i);
        }
        @Override public void sendBroadcastMultiplePermissions(android.content.Intent i,
                String[] perms, android.os.Bundle options) { send(i); }
        @Override public void sendBroadcastAsUserMultiplePermissions(android.content.Intent i,
                android.os.UserHandle user, String[] perms) { send(i); }
        @Override public void sendBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user) { send(i); }
        @Override public void sendBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, String perm) { send(i); }
        @Override public void sendBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, String perm, android.os.Bundle options) {
            send(i);
        }
        @Override public void sendBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, String perm, int appOp) { send(i); }
        @Override public void sendStickyBroadcast(android.content.Intent i) { send(i); }
        @Override public void sendStickyBroadcast(android.content.Intent i,
                android.os.Bundle options) { send(i); }
        @Override public void sendStickyBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user) { send(i); }
        @Override public void sendStickyBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, android.os.Bundle options) { send(i); }
        @Override public void removeStickyBroadcast(android.content.Intent i) {}
        @Override public void removeStickyBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user) {}
        @Override public void sendOrderedBroadcast(android.content.Intent i, String perm) {
            deliverOrdered(i, perm, null, null, android.app.Activity.RESULT_OK, null, null);
        }
        @Override public void sendOrderedBroadcast(android.content.Intent i, String perm,
                android.content.BroadcastReceiver last, android.os.Handler scheduler, int code,
                String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcast(android.content.Intent i, String perm,
                android.os.Bundle options, android.content.BroadcastReceiver last,
                android.os.Handler scheduler, int code, String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcast(android.content.Intent i, String perm,
                int appOp, android.content.BroadcastReceiver last, android.os.Handler scheduler,
                int code, String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcast(android.content.Intent i, String perm,
                String appOp, android.content.BroadcastReceiver last,
                android.os.Handler scheduler, int code, String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcast(android.content.Intent i, int code,
                String perm, String appOp, android.content.BroadcastReceiver last,
                android.os.Handler scheduler, String data, android.os.Bundle extras,
                android.os.Bundle options) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, String perm, android.content.BroadcastReceiver last,
                android.os.Handler scheduler, int code, String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, String perm, int appOp,
                android.content.BroadcastReceiver last, android.os.Handler scheduler, int code,
                String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendOrderedBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, String perm, int appOp, android.os.Bundle options,
                android.content.BroadcastReceiver last, android.os.Handler scheduler, int code,
                String data, android.os.Bundle extras) {
            deliverOrdered(i, perm, last, scheduler, code, data, extras);
        }
        @Override public void sendStickyOrderedBroadcast(android.content.Intent i,
                android.content.BroadcastReceiver last, android.os.Handler scheduler, int code,
                String data, android.os.Bundle extras) {
            deliverOrdered(i, null, last, scheduler, code, data, extras);
        }
        @Override public void sendStickyOrderedBroadcastAsUser(android.content.Intent i,
                android.os.UserHandle user, android.content.BroadcastReceiver last,
                android.os.Handler scheduler, int code, String data, android.os.Bundle extras) {
            deliverOrdered(i, null, last, scheduler, code, data, extras);
        }

        // A view's autofill id comes from its context, and ContextWrapper asks the base for
        // it. A view made on the application's context, which is this one under the
        // Application, threw NullPointerException when it was asked for its id. Compose asks
        // in its view's constructor, so Compose content hosted on the application context
        // was never made (Spotify 9, three views of its home page). Numbered as Context
        // numbers them for a view that is not an Activity's: from 0, below
        // View.LAST_APP_AUTOFILL_ID.
        private int lastAutofillId = android.view.View.NO_ID;
        @Override public synchronized int getNextAutofillId() {
            if (lastAutofillId == android.view.View.LAST_APP_AUTOFILL_ID - 1) {
                lastAutofillId = android.view.View.NO_ID;
            }
            return ++lastAutofillId;
        }

        // Main-thread dispatch: ContextWrapper delegates these to the (null) base, so views that
        // post to the main thread (ListView/RecyclerView.getMainExecutor, etc.) NPE. Back them
        // with the real main Looper.
        private android.os.Handler mainHandler;
        private android.os.Handler mainHandler() {
            if (mainHandler == null) mainHandler = new android.os.Handler(android.os.Looper.getMainLooper());
            return mainHandler;
        }
        @Override public java.util.concurrent.Executor getMainExecutor() {
            final android.os.Handler h = mainHandler();
            return new java.util.concurrent.Executor() {
                @Override public void execute(Runnable r) { h.post(r); }
            };
        }

        // Managers built once and handed out again, as Android hands out one per Context
        // (appwidget, shortcut, usagestats).
        private final java.util.Map<String, Object> madeManagers = new java.util.HashMap<>();
        // The host's languages, and none of the app's own: a4l has nowhere to set those, so
        // what an app sets is not kept, and it reads back an empty list.
        private android.app.LocaleManager localeManager() {
            final android.app.ILocaleManager none = (android.app.ILocaleManager)
                    java.lang.reflect.Proxy.newProxyInstance(
                            android.app.ILocaleManager.class.getClassLoader(),
                            new Class<?>[] {android.app.ILocaleManager.class},
                            (proxy, m, args) -> "getSystemLocales".equals(m.getName())
                                    ? android.os.LocaleList.getDefault()
                                    : m.getReturnType() == android.os.LocaleList.class
                                            ? android.os.LocaleList.getEmptyLocaleList()
                                            : defaultValue(m.getReturnType()));
            return new android.app.LocaleManager(this, none);
        }

        // The framework's own, over CameraService (a4l's "media.camera"). Its constructor asks
        // for the fold state, and takes an IllegalStateException for a device that has none; a
        // null it does not.
        private android.hardware.camera2.CameraManager cameraManager() {
            return new android.hardware.camera2.CameraManager(
                    new android.content.ContextWrapper(this) {
                @Override public String getSystemServiceName(Class<?> c) {
                    return c == android.hardware.devicestate.DeviceStateManager.class
                            ? "device_state" : super.getSystemServiceName(c);
                }
                @Override public Object getSystemService(String n) {
                    if ("device_state".equals(n)) throw new IllegalStateException("no fold state");
                    return super.getSystemService(n);
                }
            });
        }

        private Object madeManager(String name) {
            synchronized (madeManagers) { return madeManagers.get(name); }
        }
        private Object keepManager(String name, Object manager) {
            synchronized (madeManagers) {
                Object first = madeManagers.get(name);
                if (first != null) return first;
                madeManagers.put(name, manager);
                return manager;
            }
        }

        // The app's own services run in this process (AppServices): a4l has no ActivityManager
        // (ADR-3), and ContextWrapper would hand these to the null base. Another app's service
        // is not found: start returns null, bind returns false.
        @Override public android.content.ComponentName startService(android.content.Intent service) {
            return AppServices.start(this, service);
        }
        @Override public android.content.ComponentName startForegroundService(android.content.Intent service) {
            return AppServices.start(this, service);
        }
        @Override public boolean stopService(android.content.Intent service) {
            return AppServices.stop(this, service);
        }
        @Override public boolean bindService(android.content.Intent service,
                android.content.ServiceConnection conn, int flags) {
            return AppServices.bind(this, service, conn, flags, null);
        }
        @Override public boolean bindService(android.content.Intent service, int flags,
                java.util.concurrent.Executor executor, android.content.ServiceConnection conn) {
            return AppServices.bind(this, service, conn, flags, executor);
        }
        @Override public boolean bindIsolatedService(android.content.Intent service, int flags,
                String instanceName, java.util.concurrent.Executor executor,
                android.content.ServiceConnection conn) {
            return AppServices.bind(this, service, conn, flags, executor);
        }
        @Override public boolean bindServiceAsUser(android.content.Intent service,
                android.content.ServiceConnection conn, int flags, android.os.UserHandle user) {
            return AppServices.bind(this, service, conn, flags, null);
        }
        // Chromium calls this one by reflection, and blocks its main thread until the
        // connection is reported on the handler's thread.
        @Override public boolean bindServiceAsUser(android.content.Intent service,
                android.content.ServiceConnection conn, int flags, android.os.Handler handler,
                android.os.UserHandle user) {
            if (handler == null) throw new IllegalArgumentException("handler must not be null.");
            return AppServices.bind(this, service, conn, flags, handler::post);
        }
        @Override public void unbindService(android.content.ServiceConnection conn) {
            AppServices.unbind(conn);
        }

        // File-backed SharedPreferences: the real android.app.SharedPreferencesImpl, over
        // <data dir>/shared_prefs as on Android. One store per file for the whole process, as
        // ContextImpl keeps them: the Application and each Activity have AppContexts of their
        // own, and a store each would not see the others' writes.
        private static final java.util.Map<java.io.File, android.content.SharedPreferences>
                sPrefs = new java.util.HashMap<>();
        // Packages whose stores have been looked for where a4l used to keep them.
        private static final java.util.Set<String> sPrefsMoved = new java.util.HashSet<>();

        // Under sPrefs. a4l kept stores in $java.io.tmpdir/acl-prefs-<pkg>: the app's cache
        // root, which a cleaner may empty (with /tmp where java.io.tmpdir is left unset). Move
        // those still there into shared_prefs once, leaving any file that is already in
        // shared_prefs as it is.
        private void movePrefsFromTmp(java.io.File dir) {
            if (!sPrefsMoved.add(pkg)) return;
            final java.io.File old = new java.io.File(System.getProperty("java.io.tmpdir", "/tmp"),
                                                      "acl-prefs-" + pkg);
            final java.io.File[] files = old.listFiles();
            if (files == null) return;
            for (java.io.File f : files) {
                final String n = f.getName();
                if (!f.isFile() || !(n.endsWith(".xml") || n.endsWith(".xml.bak"))) continue;
                final java.io.File to = new java.io.File(dir, n);
                if (to.exists()) continue;
                try {
                    java.nio.file.Files.move(f.toPath(), to.toPath());
                } catch (java.io.IOException | RuntimeException e) {
                    System.err.println("acl HostBootstrap: preferences " + n + " not moved from "
                                       + old + ": " + e);
                }
            }
            old.delete();  // only if it is now empty
        }
        // Under sPrefs. The directory stores are kept in.
        private java.io.File prefsDir() {
            final java.io.File dir = ensure(new java.io.File(dataRoot(), "shared_prefs"));
            movePrefsFromTmp(dir);
            return dir;
        }
        // Under sPrefs. A store's file; a name with a path separator is refused, as Android's.
        private java.io.File prefsFile(String name) {
            if (name != null && name.indexOf(java.io.File.separatorChar) >= 0) {
                throw new IllegalArgumentException(
                        "File " + name + " contains a path separator");
            }
            return new java.io.File(prefsDir(), name + ".xml");
        }
        @Override public java.io.File getSharedPreferencesPath(String name) {
            synchronized (sPrefs) {
                return prefsFile(name);
            }
        }
        @Override public android.content.SharedPreferences getSharedPreferences(String name,
                int mode) {
            return getSharedPreferences(getSharedPreferencesPath(name), mode);
        }
        @Override public android.content.SharedPreferences getSharedPreferences(java.io.File file,
                int mode) {
            synchronized (sPrefs) {
                android.content.SharedPreferences sp = sPrefs.get(file);
                if (sp != null) return sp;
                try {
                    java.lang.reflect.Constructor<?> ctor =
                            Class.forName("android.app.SharedPreferencesImpl")
                                    .getDeclaredConstructor(java.io.File.class, int.class);
                    ctor.setAccessible(true);
                    sp = (android.content.SharedPreferences) ctor.newInstance(file, mode);
                    sPrefs.put(file, sp);
                } catch (Throwable t) {
                    System.err.println("acl HostBootstrap: getSharedPreferences failed: " + t);
                }
                return sp;
            }
        }
        // As Android's: forget the store and remove its file and the backup SharedPreferencesImpl
        // keeps while writing; true if neither is left. Nest's sign-in store calls this from
        // Application.onCreate, and the default would have called it on the null base.
        @Override public boolean deleteSharedPreferences(String name) {
            synchronized (sPrefs) {
                final java.io.File f = prefsFile(name);
                final java.io.File bak = new java.io.File(f.getPath() + ".bak");
                sPrefs.remove(f);
                f.delete();
                bak.delete();
                return !f.exists() && !bak.exists();
            }
        }
        // ── App storage, mapped onto the XDG Base Directory spec ─────────────────────────
        // Android's per-app sandbox (/data/data/<pkg>/{files,databases,cache,app_*}) has no
        // analogue on the host, so a4l roots it under the freedesktop XDG dirs: persistent data
        // at $XDG_DATA_HOME/a4l/<pkg>, caches at $XDG_CACHE_HOME/a4l/<pkg> (defaults per spec:
        // ~/.local/share and ~/.cache). getDataDir() is that data root; the Android subdirs hang
        // off it. This replaces the null base (super(null)) that made every Context.getDir/
        // getFilesDir NPE, and keeps app data out of the (absent) /data sandbox.
        private static java.io.File xdgHome(String var, String fallbackRel) {
            String base = System.getenv(var);
            if (base == null || base.isEmpty()) {
                String home = System.getProperty("user.home");
                if (home == null || home.isEmpty()) home = System.getenv("HOME");
                if (home == null || home.isEmpty()) home = System.getProperty("java.io.tmpdir", "/tmp");
                base = home + "/" + fallbackRel;
            }
            return new java.io.File(base);
        }
        private java.io.File dataPath() {
            return new java.io.File(xdgHome("XDG_DATA_HOME", ".local/share"), "a4l/" + pkg);
        }
        private java.io.File dataRoot() {
            final java.io.File d = dataPath();
            decideDevice(d);
            return ensurePrivate(d);
        }
        private java.io.File cacheRoot() {
            return ensurePrivate(new java.io.File(xdgHome("XDG_CACHE_HOME", ".cache"), "a4l/" + pkg));
        }
        private static final String DEVICE_DIR = "user_de";
        private java.io.File deviceDir;
        private boolean deviceDecided;
        // The device-protected storage: a directory in the data directory, so that one directory
        // is still all of an app's data. Null for an app whose data is from before a4l had it: it
        // has both storages' files in the one place, and nothing tells which are which. Such an
        // app keeps one directory until tools/split-app-storage.sh gives it two.
        //
        // An empty data directory is a new one (the launcher makes it before the app starts), and
        // so is one with nothing but expansion files put there for the app (external/obb).
        // Every path below it comes from dataRoot(), which decides first, so a second process
        // of the app never finds a file there and no DEVICE_DIR.
        private synchronized java.io.File deviceRoot() {
            if (!deviceDecided) decideDevice(dataPath());
            return deviceDir;
        }
        private synchronized void decideDevice(java.io.File data) {
            if (deviceDecided) return;
            final java.io.File d = new java.io.File(ensurePrivate(data), DEVICE_DIR);
            final String[] there = data.list((in, name) -> !"external".equals(name));
            if (there != null && there.length == 0) mkdirPrivate(d);
            deviceDir = d.isDirectory() ? d : null;
            deviceDecided = true;
        }
        // The roots, and the a4l directory above them, are made 0700 whatever the umask, as
        // /data/data/<pkg> is the app's own on Android. mkdirs() follows the umask, and under 002
        // it left the cache root 0775, which a4l's launcher refuses to extract native libraries
        // into. Directories that already exist are left as they are; the launcher tightens its own.
        private static java.io.File ensurePrivate(java.io.File root) {
            if (root.isDirectory()) return root;
            final java.io.File a4l = root.getParentFile();
            if (a4l != null && !a4l.isDirectory()) {
                final java.io.File base = a4l.getParentFile();
                if (base != null) base.mkdirs();
                mkdirPrivate(a4l);
            }
            mkdirPrivate(root);
            return root;
        }
        private static void mkdirPrivate(java.io.File d) {
            try {
                android.system.Os.mkdir(d.getPath(), 0700);
            } catch (android.system.ErrnoException e) {
                // EEXIST: another run made it first. Anything else surfaces at first use.
            }
        }
        private static java.io.File ensure(java.io.File d) { d.mkdirs(); return d; }
        // SharedPreferencesImpl reads its file again once it is not the cached one.
        static void forgetPreferences(java.io.File a, java.io.File b) {
            synchronized (sPrefs) {
                sPrefs.remove(a);
                sPrefs.remove(b);
            }
        }

        @Override public java.io.File getDataDir() { return ensure(dataRoot()); }
        @Override public java.io.File getFilesDir() { return ensure(new java.io.File(dataRoot(), "files")); }
        @Override public java.io.File getCacheDir() { return ensure(cacheRoot()); }
        @Override public java.io.File getCodeCacheDir() { return ensure(new java.io.File(cacheRoot(), "code_cache")); }
        @Override public java.io.File getNoBackupFilesDir() { return ensure(new java.io.File(dataRoot(), "no_backup")); }
        // Context.getDir(name, mode) -> /data/data/<pkg>/app_<name>; keep the app_ prefix.
        @Override public java.io.File getDir(String name, int mode) {
            return ensure(new java.io.File(dataRoot(), "app_" + name));
        }
        @Override public java.io.File getFileStreamPath(String name) {
            return new java.io.File(getFilesDir(), name);
        }
        @Override public java.io.FileInputStream openFileInput(String name) throws java.io.FileNotFoundException {
            return new java.io.FileInputStream(getFileStreamPath(name));
        }
        @Override public java.io.FileOutputStream openFileOutput(String name, int mode) throws java.io.FileNotFoundException {
            return new java.io.FileOutputStream(getFileStreamPath(name), (mode & MODE_APPEND) != 0);
        }
        @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }
        @Override public String[] fileList() {
            String[] l = getFilesDir().list();
            return l != null ? l : new String[0];
        }
        // No real external storage; map it to a subtree of the data root so apps that download
        // to getExternalFilesDir (e.g. F-Droid's APK cache) get a writable, persistent dir.
        @Override public java.io.File getExternalFilesDir(String type) {
            java.io.File d = new java.io.File(dataRoot(), "external/files");
            if (type != null && !type.isEmpty()) d = new java.io.File(d, type);
            return ensure(d);
        }
        @Override public java.io.File[] getExternalFilesDirs(String type) {
            return new java.io.File[] { getExternalFilesDir(type) };
        }
        @Override public java.io.File getExternalCacheDir() {
            return ensure(new java.io.File(dataRoot(), "external/cache"));
        }
        @Override public java.io.File[] getExternalCacheDirs() {
            return new java.io.File[] { getExternalCacheDir() };
        }
        // The same for the app's shared media and its expansion files.
        @Override public java.io.File[] getExternalMediaDirs() {
            return new java.io.File[] { ensure(new java.io.File(dataRoot(), "external/media")) };
        }
        @Override public java.io.File getObbDir() {
            return ensure(new java.io.File(dataRoot(), "external/obb"));
        }
        @Override public java.io.File[] getObbDirs() {
            return new java.io.File[] { getObbDir() };
        }
        // Room/SQLite (androidx WorkManager's WorkDatabase) back onto the host libsqlite under
        // the XDG data root's databases/ dir.
        @Override public java.io.File getDatabasePath(String name) {
            // A full path is used as it is, and its directory is made where the one above it
            // is there, as ContextImpl.getDatabasePath makes it: the Play Store keeps a
            // database in a directory of its cache that nothing else creates.
            if (name != null && name.startsWith("/")) {
                final java.io.File f = new java.io.File(name);
                final java.io.File dir = f.getParentFile();
                if (dir != null && !dir.isDirectory()) dir.mkdir();
                return f;
            }
            return new java.io.File(ensure(new java.io.File(dataRoot(), "databases")), name);
        }
        @Override public android.database.sqlite.SQLiteDatabase openOrCreateDatabase(
                String name, int mode, android.database.sqlite.SQLiteDatabase.CursorFactory f) {
            return android.database.sqlite.SQLiteDatabase.openOrCreateDatabase(
                    getDatabasePath(name).getPath(), f);
        }
        @Override public android.database.sqlite.SQLiteDatabase openOrCreateDatabase(
                String name, int mode, android.database.sqlite.SQLiteDatabase.CursorFactory f,
                android.database.DatabaseErrorHandler eh) {
            return android.database.sqlite.SQLiteDatabase.openOrCreateDatabase(
                    getDatabasePath(name).getPath(), f, eh);
        }
        @Override public boolean deleteDatabase(String name) {
            // With its journal and write-ahead files, as ContextImpl does.
            return android.database.sqlite.SQLiteDatabase.deleteDatabase(getDatabasePath(name));
        }
        // ContextWrapper.databaseList() delegates to mBase, which is null here, so it NPEs. F-Droid's
        // ContentProviderMigrator.needsMigration() calls it during DB pre-population; the NPE is
        // uncaught and its crash reporter tears the process down before the UI. List the databases/
        // dir that getDatabasePath() writes into; empty (never null) when nothing has been created.
        @Override public String[] databaseList() {
            String[] names = new java.io.File(dataRoot(), "databases").list();
            return names != null ? names : new String[0];
        }
        // The app classloader (HostBootstrap is injected on the app classpath, so its loader
        // sees the app classes) — resource/XML inflation resolves app classes through this.
        @Override public synchronized ClassLoader getClassLoader() {
            final ClassLoader own = root != null ? root.mClassLoader : null;
            return own != null ? own : getClass().getClassLoader();
        }
        // How important the service's process is to this app. a4l ranks no processes.
        @Override public void updateServiceGroup(android.content.ServiceConnection c, int group,
                int importance) {}
        // No Binder/PMS (ADR-3) → a defaulted PackageManager (StubPackageManager) with the
        // app-meaningful bits: getPackageInfo throws NameNotFoundException (queries resolve as
        // "not installed"), getPackageName is the app's.
        private android.content.pm.PackageManager pm;
        @Override public android.content.pm.PackageManager getPackageManager() {
            if (pm == null) pm = new AppPackageManager(pkg);
            return pm;
        }
    }

    // <provider> meta-data keyed by fully-qualified class name, parsed once in
    // installContentProviders and re-served via AppPackageManager.getProviderInfo — androidx.startup's
    // Settings.Secure.ANDROID_ID: 64 random bits as 16 hex digits, made on first use and kept in
    // the app's data directory. It is per app and per user, as on Android 8 and later, and it
    // names nothing about the machine. Clearing the app's data makes a new one.
    private static String sAndroidId;
    static synchronized String androidId() {
        if (sAndroidId != null) return sAndroidId;
        java.io.File f = null;
        try {
            AppContext c = sAppContext;
            if (c != null) f = new java.io.File(c.getDataDir(), "android_id");
            if (f != null && f.isFile() && f.length() == 16) {
                String s = new String(java.nio.file.Files.readAllBytes(f.toPath()),
                        java.nio.charset.StandardCharsets.US_ASCII);
                if (s.matches("[0-9a-f]{16}")) return sAndroidId = s;
            }
        } catch (Throwable ignored) {}
        String id = String.format("%016x", new java.security.SecureRandom().nextLong());
        try {
            if (f != null) {
                java.nio.file.Files.write(f.toPath(),
                        id.getBytes(java.nio.charset.StandardCharsets.US_ASCII));
                f.setReadable(false, false);  // the owner alone reads it
                f.setReadable(true, true);
            }
        } catch (Throwable ignored) {}  // not kept: the id then lasts for this run only
        return sAndroidId = id;
    }

    // InitializationProvider re-reads its declared Initializers from getProviderInfo(cn, GET_META_DATA).
    static final java.util.Map<String, android.os.Bundle> sProviderMeta =
            new java.util.HashMap<String, android.os.Bundle>();

    // Per-<service> <meta-data>, keyed by fully-qualified service class name, parsed from the
    // manifest in installContentProviders and re-served via AppPackageManager.getServiceInfo. This
    // is how Firebase's ComponentDiscovery works: it reads getServiceInfo(ComponentDiscoveryService,
    // GET_META_DATA).metaData to find the ComponentRegistrar classes (firebase-messaging, etc.).
    static final java.util.Map<String, android.os.Bundle> sServiceMeta =
            new java.util.HashMap<String, android.os.Bundle>();

    // The app's declared services, fully-qualified class name -> its intent-filter actions, from
    // the manifest (installContentProviders). AppServices runs only these.
    static final java.util.Map<String, java.util.List<String>> sServiceActions =
            java.util.Collections.synchronizedMap(
                    new java.util.LinkedHashMap<String, java.util.List<String>>());

    // A <service> or <receiver> the manifest declares, as PackageManager's intent queries report it.
    static final class Declared {
        final boolean service;
        final String name;
        final String permission;
        private final boolean enabled;  // as the manifest says
        final boolean exported;
        final boolean exportedSaid;  // the manifest gives android:exported
        final java.util.List<String> actions = new java.util.ArrayList<String>();
        Declared(String name, boolean service, String permission, boolean enabled,
                boolean exported, boolean exportedSaid) {
            this.name = name;
            this.service = service;
            this.permission = permission;
            this.enabled = enabled;
            this.exported = exported;
            this.exportedSaid = exportedSaid;
        }
        boolean enabled() {
            return ComponentStates.enabled(name, enabled);
        }
        /**
         * Whether other apps may use it: android:exported, or where the manifest says nothing,
         * whether it has an intent filter, as Android decides for an app that targets an SDK
         * before 31 (a later one must say).
         */
        boolean exportedToOthers() {
            return exportedSaid ? exported : !actions.isEmpty();
        }
    }
    // Fully-qualified class name -> the declaration. Written once by installContentProviders.
    static final java.util.Map<String, Declared> sDeclared =
            java.util.Collections.synchronizedMap(new java.util.LinkedHashMap<String, Declared>());
    // An <activity> or <activity-alias> the manifest declares, as PackageManager reports it.
    // Not exported unless it says so, or, saying nothing, has an <intent-filter>.
    static final class DeclaredActivity {
        final String name;
        final String permission;
        private final boolean enabled;  // as the manifest says
        final String target;  // an alias's targetActivity; null for an <activity>
        final boolean exportedSaid;
        volatile boolean exported;  // set again on an <intent-filter> while the scan runs
        // Its <meta-data>, or null where it has none. NativeActivity reads android.app.lib_name
        // here to find the app's library; without it, it looked for libmain.so.
        volatile android.os.Bundle metaData;
        DeclaredActivity(String name, String permission, boolean enabled, String target,
                boolean exportedSaid, boolean exported) {
            this.name = name;
            this.permission = permission;
            this.enabled = enabled;
            this.target = target;
            this.exportedSaid = exportedSaid;
            this.exported = exported;
        }
        boolean enabled() {
            return ComponentStates.enabled(name, enabled);
        }
    }
    // Fully-qualified name (an alias's own) -> the declaration. Written with sDeclared.
    static final java.util.Map<String, DeclaredActivity> sActivities =
            java.util.Collections.synchronizedMap(
                    new java.util.LinkedHashMap<String, DeclaredActivity>());
    // The class to make for an Activity by its name in the manifest: an <activity-alias> is not
    // a class, and names the one it stands for.
    static String activityClass(String name) {
        final DeclaredActivity d = sActivities.get(name);
        return d != null && d.target != null ? d.target : name;
    }
    // The manifest's components are in sDeclared: one that is not there is not in the app.
    static volatile boolean sManifestRead;

    // Authority -> the provider the app's manifest declares for it, in any of its processes.
    static final java.util.Map<String, android.content.pm.ProviderInfo> sProviderInfo =
            new java.util.concurrent.ConcurrentHashMap<>();

    // Installed providers keyed by each declared authority — AppContentResolver.acquireProvider
    // resolves content:// lookups here so query/insert/openFile reach the live provider instead of
    // the no-op stub. Populated by installContentProviders after a successful attachInfo/onCreate.
    static final java.util.Map<String, android.content.ContentProvider> sProviderByAuthority =
            new java.util.HashMap<String, android.content.ContentProvider>();

    // Authorities whose provider runs in another of the app's processes, with the processes
    // apart: authority -> process. The resolver reaches them there (remoteProvider).
    static final java.util.Map<String, String> sProviderElsewhere =
            new java.util.concurrent.ConcurrentHashMap<String, String>();

    // The providers of other processes this one has reached: authority -> the provider's
    // transport, over a Binder link.
    private static final java.util.Map<String, android.content.IContentProvider> sRemoteProviders =
            new java.util.concurrent.ConcurrentHashMap<String, android.content.IContentProvider>();

    /**
     * The provider of {@code authority}, which runs in the app's process {@code where}: its
     * transport, from that process, which the broker starts when it is not running, as
     * Android starts a provider's process for acquireProvider. Null when it cannot be had.
     * Blocks while the process starts.
     */
    static android.content.IContentProvider remoteProvider(String authority, String where) {
        final android.content.IContentProvider had = sRemoteProviders.get(authority);
        if (had != null && had.asBinder().isBinderAlive()) return had;
        final BinderLink.AppLink app = BinderLink.appLink(where);
        final BinderLink link = app == null ? null : app.starting() ? app.await() : app.link;
        if (link == null) {
            android.util.Log.w("acl", "provider " + authority + ": " + where
                    + " cannot be reached");
            return null;
        }
        return providerOver(link, authority, where);
    }

    // Authorities no running app had when last asked for, and when that was: an app that
    // looks one up over and over asks the broker once a second at most.
    private static final java.util.Map<String, Long> sNoProviderAt =
            new java.util.concurrent.ConcurrentHashMap<>();

    /**
     * The provider of {@code authority} in another app, or null: no running app has it for
     * others, or it does not let this one use it.
     */
    static android.content.IContentProvider otherAppsProvider(String authority) {
        final android.content.IContentProvider had = sRemoteProviders.get(authority);
        if (had != null && had.asBinder().isBinderAlive()) return had;
        final long now = android.os.SystemClock.uptimeMillis();
        final Long at = sNoProviderAt.get(authority);
        if (at != null && now - at < 1000) return null;
        BinderLink link = BinderLink.providerLink(authority);
        if (link == null) {
            // No running app has it. The app it most likely belongs to is started for it, as
            // Android starts a provider's process, and waited for: an app that asks as the
            // other one starts would else get the empty stub, the Play Store an Android ID
            // of 0 and no answer about Play services' modules.
            final String owner = providerOwner(authority);
            if (owner != null) {
                final BinderLink.AppLink app = BinderLink.appLink(owner);
                link = app == null ? null : app.starting() ? app.await() : app.link;
            }
        }
        final android.content.IContentProvider p = link == null ? null
                : providerOver(link, authority, "uid " + link.peerUid());
        if (p == null) sNoProviderAt.put(authority, now);
        else sNoProviderAt.remove(authority);
        return p;
    }

    // Authority -> the installed app taken to have it; bounded.
    private static final java.util.Map<String, String> sProviderOwner =
            new java.util.concurrent.ConcurrentHashMap<>();

    /**
     * The installed app an authority no running app has most likely belongs to, or null:
     * Play services for a4l's Gservices provider, else the app whose package name the
     * authority is or starts with, as authorities are named by convention. The broker has
     * no table of the authorities in each app's manifest.
     */
    private static String providerOwner(String authority) {
        final AppContext c = sAppContext;
        if (c == null || authority == null || !BinderLink.hasBroker()) return null;
        final String own = c.getPackageName();
        final String had = sProviderOwner.get(authority);
        if (had != null) return had;
        String owner = null;
        if (GservicesProvider.AUTHORITY.equals(authority)) {
            owner = GservicesProvider.OWNER;
        } else {
            // Longest first; a single label is no package name.
            for (String p = authority; owner == null && p.indexOf('.') > 0;
                    p = p.substring(0, p.lastIndexOf('.'))) {
                final BinderLink.Package found = BinderLink.findPackage(p);
                if (found == null) continue;
                found.closeApk();
                owner = p;
            }
        }
        if (own.equals(owner)) owner = null;
        // An app may be installed later, so only a find is kept.
        if (owner != null && sProviderOwner.size() < 256) sProviderOwner.put(authority, owner);
        return owner;
    }

    // The provider's transport, asked for over the link to the process that has it.
    private static android.content.IContentProvider providerOver(BinderLink link,
            String authority, String where) {
        final android.os.Parcel d = android.os.Parcel.obtain();
        final android.os.Parcel r = android.os.Parcel.obtain();
        try {
            d.writeString(authority);
            if (!link.rootCall(BinderLink.ROOT_GET_PROVIDER, d, r)) return null;
            final android.os.IBinder b = r.readStrongBinder();
            if (b == null) {
                android.util.Log.w("acl", "provider " + authority + ": " + where
                        + " gave none");
                return null;
            }
            final android.content.IContentProvider p =
                    android.content.ContentProviderNative.asInterface(b);
            sRemoteProviders.put(authority, p);
            android.util.Log.i("acl", "provider " + authority + ": reached in " + where);
            return p;
        } catch (android.os.RemoteException | RuntimeException e) {
            android.util.Log.w("acl", "provider " + authority + " in " + where + ": " + e);
            return null;
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    /**
     * A broadcast the app sent, to its other running processes when they run apart, as
     * Android delivers an app's broadcast to the receivers of each of its processes. Only
     * one meant for this app or for any. Off the sender's thread; a process that is not
     * running is not started for it.
     */
    static void forwardBroadcast(final android.content.Intent intent, final int code) {
        if (intent == null || intent.getAction() == null || sAppContext == null
                || !splitProcesses()) return;
        final String pkg = sAppContext.getPackageName();
        final String target = intent.getPackage() != null ? intent.getPackage()
                : intent.getComponent() != null ? intent.getComponent().getPackageName() : null;
        if (target != null && !target.equals(pkg)) return;
        final android.content.Intent sent = new android.content.Intent(intent);
        final String self = processName(pkg);
        final Thread t = new Thread(() -> {
            final Object[] listed = recentProcesses();
            for (int i = 0; listed != null && i + 1 < listed.length; i += 2) {
                final String name = (String) listed[i];
                if (self.equals(name)) continue;
                final BinderLink.AppLink app = BinderLink.appLink(name);
                // Listed a moment ago; one that has just ended is not waited for.
                if (app == null || app.starting() || app.link == null) continue;
                final android.os.Parcel d = android.os.Parcel.obtain();
                final android.os.Parcel r = android.os.Parcel.obtain();
                try {
                    sent.writeToParcel(d, 0);
                    d.writeInt(code);
                    app.link.rootCall(BinderLink.ROOT_BROADCAST, d, r);
                } catch (android.os.RemoteException | RuntimeException e) {
                    android.util.Log.w("acl.broadcast", sent.getAction() + " to " + name
                            + ": " + e);
                } finally {
                    d.recycle();
                    r.recycle();
                }
            }
        }, "a4l-broadcast");
        t.setDaemon(true);
        t.start();
    }

    // The app's processes as the broker last listed them, and when: an app that sends many
    // broadcasts asks the broker once a second at most.
    private static Object[] sProcesses;
    private static long sProcessesAt;

    private static synchronized Object[] recentProcesses() {
        final long now = android.os.SystemClock.uptimeMillis();
        if (sProcesses == null || now - sProcessesAt > 1000) {
            sProcesses = BinderLink.processes();
            sProcessesAt = now;
        }
        return sProcesses;
    }

    /**
     * The broker's PackageChanged: another app installed (0), updated (1) or removed (2) a
     * package. What this process kept of it is dropped, and its receivers are told what
     * Android's package manager tells them. {@code uid} is 0 where the package has none.
     */
    static void packageChanged(int change, String name, int uid) {
        if (sAppContext == null || name == null) return;
        AppPackageManager.forgetOther(name);
        if (change == 2) AppAccounts.uninstalled(name);
        final android.net.Uri data = android.net.Uri.fromParts("package", name, null);
        final java.util.List<android.content.Intent> tell = new java.util.ArrayList<>();
        if (change == 2) {
            final android.content.Intent gone =
                    new android.content.Intent(android.content.Intent.ACTION_PACKAGE_REMOVED, data);
            gone.putExtra(android.content.Intent.EXTRA_DATA_REMOVED, true);
            tell.add(gone);
            tell.add(new android.content.Intent(
                    android.content.Intent.ACTION_PACKAGE_FULLY_REMOVED, data));
        } else {
            final android.content.Intent added =
                    new android.content.Intent(android.content.Intent.ACTION_PACKAGE_ADDED, data);
            tell.add(added);
            if (change == 1) {
                added.putExtra(android.content.Intent.EXTRA_REPLACING, true);
                final android.content.Intent replaced = new android.content.Intent(
                        android.content.Intent.ACTION_PACKAGE_REPLACED, data);
                replaced.putExtra(android.content.Intent.EXTRA_REPLACING, true);
                tell.add(replaced);
            }
        }
        android.util.Log.i("acl.broadcast", "from the broker: package " + name
                + (change == 2 ? " removed" : change == 1 ? " updated" : " installed"));
        for (android.content.Intent i : tell) {
            if (uid > 0) i.putExtra(android.content.Intent.EXTRA_UID, uid);
            deliverBroadcast(i, 0);
            ManifestReceivers.deliver(i, 0);
        }
    }

    /** ROOT_BROADCAST: a broadcast another process of the app sent, for the receivers here. */
    static void serveBroadcast(BinderLink link, android.os.Parcel data) {
        final android.content.Intent intent =
                android.content.Intent.CREATOR.createFromParcel(data);
        final int code = data.readInt();
        if (link.peerUid() != android.os.Process.myUid() || sAppContext == null) return;
        intent.setExtrasClassLoader(sAppContext.getClassLoader());
        if (AppInstaller.ACTION_SESSION_EVENT.equals(intent.getAction())) {
            AppInstaller.served(intent);  // a4l's own, not for the app's receivers
            return;
        }
        // A package another of the app's processes installed or removed: what this one
        // kept of it is from before.
        final String action = intent.getAction();
        if ((android.content.Intent.ACTION_PACKAGE_ADDED.equals(action)
                || android.content.Intent.ACTION_PACKAGE_REPLACED.equals(action)
                || android.content.Intent.ACTION_PACKAGE_REMOVED.equals(action))
                && intent.getData() != null)
            AppPackageManager.forgetOther(intent.getData().getSchemeSpecificPart());
        android.util.Log.i("acl.broadcast", "from another process: " + intent.getAction());
        deliverBroadcast(intent, code);
        ManifestReceivers.deliver(intent, code);
    }

    /**
     * ROOT_GET_PROVIDER: a provider of this process, for another process of the app or for
     * another app. Its transport, or null: for an authority this process does not have, or
     * one that other app may not use. It may use one that is exported and whose permissions
     * it asks for. Android also gives it one it has a single one of the two permissions for,
     * and the transport then refuses the other half; checkPermission here grants everything
     * (ADR-3), so both are asked for.
     */
    static void serveProvider(BinderLink link, android.os.Parcel data,
            android.os.Parcel reply) {
        final String authority = data.readString();
        android.content.ContentProvider cp = null;
        if (authority != null && AppServices.awaitApplication()
                && (link.peerUid() == android.os.Process.myUid()
                        || providerOpenTo(link, authority))) {
            // Installed before the Application was made, which awaitApplication waited for.
            cp = sProviderByAuthority.get(authority);
        }
        android.os.IBinder b = null;
        if (cp != null) {
            try {
                b = cp.getIContentProvider().asBinder();
            } catch (RuntimeException e) {
                android.util.Log.w("acl", "provider " + authority + ": " + e);
            }
        }
        reply.writeStrongBinder(b);
    }

    // Whether the other app on the link may use the provider of the authority.
    private static boolean providerOpenTo(BinderLink link, String authority) {
        final android.content.pm.ProviderInfo info = sProviderInfo.get(authority);
        if (info == null || !info.exported) {
            android.util.Log.w("acl", "provider " + authority + ": not exported; uid "
                    + link.peerUid() + " may not use it");
            return false;
        }
        for (String perm : new String[] {info.readPermission, info.writePermission}) {
            if (perm == null || AppServices.requests(link, perm)) continue;
            android.util.Log.w("acl", "provider " + authority + ": uid " + link.peerUid()
                    + " does not ask for " + perm + "; it may not use it");
            return false;
        }
        return true;
    }

    // full activity class -> full parentActivityName, parsed once from AndroidManifest.xml. Backs
    // PackageManager.getActivityInfo(...).parentActivityName so onSupportNavigateUp / the Up arrow work.
    // full activity class -> its android:theme resource, and the <application>'s theme, parsed
    // once from AndroidManifest.xml.
    private static java.util.Map<String, Integer> sActivityTheme;
    private static int sManifestAppTheme;
    /** The theme the manifest gives this Activity: its own, else the application's, else 0. */
    static synchronized int manifestThemeFor(String activityClass) {
        if (sActivityTheme == null) {
            java.util.Map<String, Integer> m = new java.util.HashMap<>();
            AppContext c = sAppContext;
            android.content.res.XmlResourceParser xml = null;
            try {
                if (c != null) {
                    final String NS = "http://schemas.android.com/apk/res/android";
                    final String p = c.getPackageName();
                    xml = openBaseManifest(c.getResources().getAssets(),
                            c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir : null);
                    for (int ev = xml.getEventType();
                         ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                        if (ev != android.content.res.XmlResourceParser.START_TAG) continue;
                        final int theme = xml.getAttributeResourceValue(NS, "theme", 0);
                        if ("application".equals(xml.getName())) {
                            sManifestAppTheme = theme;
                        } else if ("activity".equals(xml.getName())) {
                            String name = xml.getAttributeValue(NS, "name");
                            if (name == null) continue;
                            if (theme != 0) m.put(normalizeClass(name, p), theme);
                            final int label = xml.getAttributeResourceValue(NS, "label", 0);
                            final String text = label != 0 ? null : xml.getAttributeValue(NS, "label");
                            if (label != 0 || text != null)
                                sActivityLabel.put(normalizeClass(name, p),
                                        label != 0 ? (Object) label : text);
                            if (xml.getAttributeBooleanValue(NS, "noHistory", false))
                                sNoHistory.add(normalizeClass(name, p));
                            final int mode = xml.getAttributeIntValue(NS, "launchMode", 0);
                            if (mode != 0) sLaunchMode.put(normalizeClass(name, p), mode);
                            final int orientation = xml.getAttributeIntValue(NS,
                                    "screenOrientation", SCREEN_ORIENTATION_UNSPECIFIED);
                            if (orientation != SCREEN_ORIENTATION_UNSPECIFIED)
                                sScreenOrientation.put(normalizeClass(name, p), orientation);
                        }
                    }
                }
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: activity theme parse failed: " + t);
            } finally {
                if (xml != null) xml.close();
            }
            sActivityTheme = m;
        }
        final Integer own = sActivityTheme.get(activityClass);
        return own != null ? own : sManifestAppTheme;
    }

    // Activities declared with an android:label, by class: the string resource's id, or the
    // label itself when given as text. Filled by manifestThemeFor's manifest pass.
    private static final java.util.Map<String, Object> sActivityLabel =
            new java.util.HashMap<String, Object>();
    /**
     * The title Android gives this Activity when it starts: its own android:label, else the
     * application's, else the class name, as ActivityInfo.loadLabel gives it.
     */
    static CharSequence activityTitle(String activityClass) {
        final Object own;
        synchronized (HostBootstrap.class) {
            manifestThemeFor(activityClass);  // makes sure the manifest has been read
            own = sActivityLabel.get(activityClass);
        }
        if (own instanceof String) return (String) own;
        final AppContext c = sAppContext;
        if (own instanceof Integer && c != null) {
            try {
                final CharSequence t = c.getResources().getText((Integer) own);
                if (t != null) return t;
            } catch (RuntimeException ignored) {
            }
        }
        final String app = appLabel();
        return app != null ? app : activityClass;
    }

    private static final int SCREEN_ORIENTATION_UNSPECIFIED =
            android.content.pm.ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
    // Activities declared with an android:screenOrientation, by class. Filled by
    // manifestThemeFor's manifest pass.
    private static final java.util.Map<String, Integer> sScreenOrientation =
            new java.util.HashMap<String, Integer>();
    /** The screenOrientation the manifest gives this Activity; unspecified where it gives none. */
    static synchronized int screenOrientationOf(String activityClass) {
        manifestThemeFor(activityClass);  // makes sure the manifest has been read
        final Integer o = sScreenOrientation.get(activityClass);
        return o != null ? o : SCREEN_ORIENTATION_UNSPECIFIED;
    }
    // What each Activity asked for with setRequestedOrientation, by its token. It stands
    // in place of the manifest's value from then on, as on Android.
    private static final java.util.Map<android.os.IBinder, Integer> sRequestedOrientation =
            new java.util.WeakHashMap<android.os.IBinder, Integer>();
    /** The orientation in force for the Activity of this token: asked for, else declared. */
    static int requestedOrientation(android.os.IBinder token, android.app.Activity a) {
        final Integer asked;
        synchronized (sRequestedOrientation) {
            asked = token != null ? sRequestedOrientation.get(token) : null;
        }
        if (asked != null) return asked;
        return a != null ? screenOrientationOf(a.getClass().getName())
                : SCREEN_ORIENTATION_UNSPECIFIED;
    }
    /**
     * Shows the window the way the Activity now in front asks to be seen. Android turns the
     * display; a4l presents the window's picture turned where the window is upright and fills
     * its screen (a phone), and the app is told the landscape size. An orientation that names
     * no side (unspecified, behind, sensor, user) leaves the window as the Activity before
     * left it: the user is holding the device that way.
     */
    static void applyOrientation(android.os.IBinder token, android.app.Activity a) {
        final int transform;
        final int asked = requestedOrientation(token, a);
        boolean bySensor = false;
        switch (asked) {
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE:
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_USER_LANDSCAPE:
                // Landscape, on the side the device is held: the accelerometer says which.
                bySensor = true;
                transform = sLandscapeSide;
                break;
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE:
                transform = 1;  // wl_output.transform 90
                break;
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE:
                transform = 3;  // 270
                break;
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT:
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT:
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT:
            case android.content.pm.ActivityInfo.SCREEN_ORIENTATION_USER_PORTRAIT:
                transform = 0;
                break;
            default:
                return;
        }
        if (asked != sOrientationShown) {
            sOrientationShown = asked;
            System.out.println("acl orientation: "
                    + (a != null ? a.getClass().getName() : "activity") + " asks " + asked);
        }
        followLandscapeSide(bySensor);
        PresentDriver.setOrientation(transform);  // main thread: the stack's callers
    }
    /**
     * Whether this Activity hides the system bars: FLAG_FULLSCREEN on its window (or
     * android:windowFullscreen in its theme), the old system UI flags on its decor, or the
     * status or navigation bar hidden through its WindowInsetsController.
     */
    static boolean hidesSystemBars(android.app.Activity a) {
        try {
            final android.view.Window w = a.getWindow();
            if (w == null) return false;
            if ((w.getAttributes().flags
                    & android.view.WindowManager.LayoutParams.FLAG_FULLSCREEN) != 0) return true;
            final android.view.View decor = w.peekDecorView();
            if (decor == null) return false;
            final int old = android.view.View.SYSTEM_UI_FLAG_FULLSCREEN
                    | android.view.View.SYSTEM_UI_FLAG_HIDE_NAVIGATION;
            if (((decor.getSystemUiVisibility() | decor.getWindowSystemUiVisibility()) & old) != 0)
                return true;
            final Object ic = decor.getWindowInsetsController();
            if (ic != null) {
                final java.lang.reflect.Method m =
                        ic.getClass().getMethod("isRequestedVisible", int.class);
                // InsetsState.ITYPE_STATUS_BAR, ITYPE_NAVIGATION_BAR
                return !((Boolean) m.invoke(ic, 0)) || !((Boolean) m.invoke(ic, 1));
            }
        } catch (Throwable ignored) {
        }
        return false;
    }
    /**
     * Gives the window the screen when the Activity in front hides the system bars, and
     * takes it back when it shows them. An app hides them when it likes, most often while
     * it is being resumed or given focus, and nothing tells a4l of the old system UI flags:
     * they are read now and again a little later. Main thread.
     */
    static void followSystemBars(final android.app.Activity a) {
        if (a == null) return;
        final Runnable check = () -> {
            final ActivityRecord top = sTask.peek();
            if (top != null && top.activity == a) PresentDriver.setFullscreen(hidesSystemBars(a));
        };
        check.run();
        final android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        for (long ms : new long[] {300, 1500, 5000}) h.postDelayed(check, ms);
    }
    // ── The screen stays on while a window on it asks ─────────────────────────────────────────
    // An app asks with FLAG_KEEP_SCREEN_ON on a window or keepScreenOn on a view of it (a video
    // player's SurfaceView). On Android ViewRootImpl gathers the views' wishes when it
    // traverses, and the window manager reads the flag. a4l looks when the main thread has
    // nothing left to do: what changes a wish runs there, and nothing is woken for it.
    private static final int FLAG_KEEP_SCREEN_ON =
            android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
    private static boolean sFollowsKeepScreenOn;
    private static java.lang.reflect.Field sAttachInfo;    // View.mAttachInfo
    private static java.lang.reflect.Field sRootAttachInfo;  // ViewRootImpl.mAttachInfo
    private static java.lang.reflect.Field sRecompute;     // AttachInfo.mRecomputeGlobalAttributes
    private static java.lang.reflect.Field sKeepsOn;       // AttachInfo.mKeepScreenOn
    private static java.lang.reflect.Field sSystemUi;      // AttachInfo.mSystemUiVisibility
    private static java.lang.reflect.Field sUiListeners;   // AttachInfo.mHasSystemUiListeners
    private static java.lang.reflect.Method sCollect;      // View.dispatchCollectViewAttributes

    /** Starts following it, once, for the life of the process. Main thread. */
    static void followKeepScreenOn() {
        if (sFollowsKeepScreenOn) return;
        sFollowsKeepScreenOn = true;
        try {
            final Class<?> ai = Class.forName("android.view.View$AttachInfo");
            sAttachInfo = android.view.View.class.getDeclaredField("mAttachInfo");
            sRootAttachInfo = Class.forName("android.view.ViewRootImpl")
                    .getDeclaredField("mAttachInfo");
            sRecompute = ai.getDeclaredField("mRecomputeGlobalAttributes");
            sKeepsOn = ai.getDeclaredField("mKeepScreenOn");
            sSystemUi = ai.getDeclaredField("mSystemUiVisibility");
            sUiListeners = ai.getDeclaredField("mHasSystemUiListeners");
            sCollect = android.view.View.class.getDeclaredMethod(
                    "dispatchCollectViewAttributes", ai, int.class);
            for (java.lang.reflect.AccessibleObject o : new java.lang.reflect.AccessibleObject[] {
                    sAttachInfo, sRootAttachInfo, sRecompute, sKeepsOn, sSystemUi, sUiListeners,
                    sCollect}) o.setAccessible(true);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: keep-screen-on is not followed: " + t);
            return;
        }
        android.os.Looper.myQueue().addIdleHandler(() -> {
            ScreenBrightness.follow(windowBrightness(), PresentDriver.onScreen());
            try {
                PresentDriver.setKeepScreenOn(keepsScreenOn());
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: keep-screen-on is not followed: " + t);
                return false;
            }
            return true;
        });
    }

    // The screenBrightness of the topmost shown Activity's window that has one; below 0, none has.
    private static float windowBrightness() {
        int left = shownCount();
        for (ActivityRecord r : sTask) {
            if (left-- <= 0) break;
            final android.view.Window w = r.activity != null ? r.activity.getWindow() : null;
            if (w != null && w.getAttributes().screenBrightness >= 0) {
                return w.getAttributes().screenBrightness;
            }
        }
        return -1;
    }

    /** A view under {@code top}, a window's top view, changed what it asks of the window. */
    static void viewAttributesChanged(android.view.View top) {
        try {
            final Object ai = sAttachInfo != null ? sAttachInfo.get(top) : null;
            if (ai != null) sRecompute.setBoolean(ai, true);
        } catch (IllegalAccessException ignored) {  // made accessible above
        }
    }

    // Whether a window on the screen asks: those of the Activities shown and those over them.
    private static boolean keepsScreenOn() throws Exception {
        int left = shownCount();
        for (ActivityRecord r : sTask) {
            if (left-- <= 0) break;
            final android.view.Window w = r.activity != null ? r.activity.getWindow() : null;
            if (w == null) continue;
            if ((w.getAttributes().flags & FLAG_KEEP_SCREEN_ON) != 0) return true;
            if (viewsKeepScreenOn(w.peekDecorView())) return true;
        }
        final java.util.List<ShownOverlay> over = sShownOverlays;
        for (int i = 0; i < over.size(); i++) {
            final ShownOverlay s = over.get(i);
            if (s.keepsScreenOn || viewsKeepScreenOn(s.view)) return true;
        }
        return false;
    }

    // Whether a visible view of the window asks. The views are walked only after one changed
    // (ViewRootImpl.collectViewAttributes); its system UI flags are left as they were.
    private static boolean viewsKeepScreenOn(android.view.View top) throws Exception {
        final Object ai = top != null ? sAttachInfo.get(top) : null;
        if (ai == null) return false;  // not attached
        boolean changed = sRecompute.getBoolean(ai);
        // An added window's views tell its ViewRootImpl, which marks an AttachInfo of its own.
        final Object root = top.getParent();
        if (sRootAttachInfo.getDeclaringClass().isInstance(root)) {
            final Object own = sRootAttachInfo.get(root);
            if (own != null && own != ai && sRecompute.getBoolean(own)) {
                sRecompute.setBoolean(own, false);
                changed = true;
            }
        }
        if (changed) {
            final int ui = sSystemUi.getInt(ai);
            final boolean listeners = sUiListeners.getBoolean(ai);
            sRecompute.setBoolean(ai, false);
            sKeepsOn.setBoolean(ai, false);
            sCollect.invoke(top, ai, 0);
            sSystemUi.setInt(ai, ui);
            sUiListeners.setBoolean(ai, listeners);
        }
        return sKeepsOn.getBoolean(ai);
    }

    private static int sOrientationShown = SCREEN_ORIENTATION_UNSPECIFIED;
    // The landscape side the device was last held on: 1 its top to the left, 3 to the right
    // (wl_output.transform 90 and 270).
    private static int sLandscapeSide = 1;
    private static android.hardware.SensorEventListener sSideListener;
    /**
     * Watches the accelerometer while the Activity in front asks for landscape on either
     * side, and turns the picture when the device is turned over. A side is taken once
     * gravity has lain along it for 0.4 s: mostly across the screen, the device neither flat
     * nor upright. Main thread.
     */
    private static void followLandscapeSide(boolean on) {
        final AppContext c = sAppContext;
        if (c == null || on == (sSideListener != null)) return;
        final android.hardware.SensorManager sm;
        final android.hardware.Sensor accel;
        try {
            sm = (android.hardware.SensorManager) c.getSystemService("sensor");
            accel = sm != null
                    ? sm.getDefaultSensor(android.hardware.Sensor.TYPE_ACCELEROMETER) : null;
        } catch (Throwable t) {
            return;
        }
        if (accel == null) return;
        if (!on) {
            sm.unregisterListener(sSideListener);
            sSideListener = null;
            return;
        }
        sSideListener = new android.hardware.SensorEventListener() {
            private int pending;
            private long since;
            @Override public void onSensorChanged(android.hardware.SensorEvent ev) {
                final float x = ev.values[0], y = ev.values[1], z = ev.values[2];
                final float ax = Math.abs(x);
                final int side = ax > 5.5f && ax > 1.5f * Math.abs(y) && Math.abs(z) < 8.5f
                        ? (x > 0 ? 1 : 3) : 0;
                if (side == 0 || side == sLandscapeSide) {
                    pending = 0;
                    return;
                }
                if (side != pending) {
                    pending = side;
                    since = ev.timestamp;
                    return;
                }
                if (ev.timestamp - since < 400_000_000L || sSideListener != this) return;
                pending = 0;
                sLandscapeSide = side;
                PresentDriver.setOrientation(side);
            }
            @Override public void onAccuracyChanged(android.hardware.Sensor s, int accuracy) {}
        };
        // At the rate a game reads it at: the hub keeps one rate a sensor.
        sm.registerListener(sSideListener, accel, 20000,
                new android.os.Handler(android.os.Looper.getMainLooper()));
    }
    /** setRequestedOrientation, from the Activity of this token. */
    static void setRequestedOrientation(android.os.IBinder token, int orientation) {
        if (token == null) return;
        synchronized (sRequestedOrientation) {
            sRequestedOrientation.put(token, orientation);
        }
        // The stack is the main thread's.
        if (android.os.Looper.myLooper() != android.os.Looper.getMainLooper()) {
            new android.os.Handler(android.os.Looper.getMainLooper())
                    .post(() -> showAsAsked(token));
        } else {
            showAsAsked(token);
        }
    }
    private static void showAsAsked(android.os.IBinder token) {
        final ActivityRecord r = sByToken.get(token);
        // An Activity not yet on the stack is in its onCreate: it is shown as it asks when
        // it is put there.
        if (r != null && r == sTask.peek()) applyOrientation(token, r.activity);
    }

    // Activities declared with an android:launchMode other than standard, by class: 1 is
    // singleTop, 2 singleTask, 3 singleInstance, 4 singleInstancePerTask. Filled by
    // manifestThemeFor's manifest pass.
    private static final java.util.Map<String, Integer> sLaunchMode =
            new java.util.HashMap<String, Integer>();
    private static final int LAUNCH_SINGLE_INSTANCE = 3;
    /** The launchMode the manifest gives this Activity; 0, standard, where it gives none. */
    static synchronized int launchModeOf(String activityClass) {
        manifestThemeFor(activityClass);  // makes sure the manifest has been read
        final Integer mode = sLaunchMode.get(activityClass);
        return mode != null ? mode : 0;
    }

    // Activities declared android:noHistory="true"; filled by manifestThemeFor's manifest pass.
    private static final java.util.Set<String> sNoHistory = new java.util.HashSet<String>();
    /** True for an Activity the task does not keep once another is started over it. */
    static synchronized boolean noHistory(android.app.Activity a) {
        manifestThemeFor(a.getClass().getName());  // makes sure the manifest has been read
        if (sNoHistory.contains(a.getClass().getName())) return true;
        android.content.Intent i = a.getIntent();
        return i != null
                && (i.getFlags() & android.content.Intent.FLAG_ACTIVITY_NO_HISTORY) != 0;
    }

    // The class of the first <activity>, or the target of the first <activity-alias>, with a
    // MAIN/LAUNCHER intent filter. "" once the manifest has been read and names none.
    private static String sLauncherActivity;
    static synchronized String launcherActivityName() {
        if (sLauncherActivity != null) return sLauncherActivity.isEmpty() ? null : sLauncherActivity;
        String found = "";
        final AppContext c = sAppContext;
        if (c == null) return null;
        android.content.res.XmlResourceParser xml = null;
        try {
            xml = openBaseManifest(c.getResources().getAssets(),
                    c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir : null);
            found = launcherIn(xml, c.getPackageName());
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: launcher activity parse failed: " + t);
        } finally {
            if (xml != null) xml.close();
        }
        sLauncherActivity = found;
        return found.isEmpty() ? null : found;
    }

    /** The launcher Activity of the APK at {@code apk}, package {@code p}; null with none. */
    static String launcherActivityOf(String apk, String p) {
        if (apk == null) return null;
        android.content.res.AssetManager am = null;
        android.content.res.XmlResourceParser xml = null;
        try {
            am = new android.content.res.AssetManager();
            final int cookie = am.addAssetPath(apk);
            if (cookie == 0) return null;
            xml = am.openXmlResourceParser(cookie, "AndroidManifest.xml");
            final String found = launcherIn(xml, p);
            return found.isEmpty() ? null : found;
        } catch (Throwable t) {
            android.util.Log.w("acl", "launcher Activity of " + p + ": " + t);
            return null;
        } finally {
            if (xml != null) xml.close();
            if (am != null) am.close();
        }
    }

    /**
     * The enabled, exported services the APK at {@code apk} declares for package {@code p}:
     * class name to the actions of its intent filters. A service that does not say is
     * exported when it has an intent filter, as on Android. Empty when the APK cannot be
     * read.
     */
    static java.util.Map<String, java.util.Set<String>> servicesOf(String apk, String p) {
        final java.util.Map<String, java.util.Set<String>> out = new java.util.LinkedHashMap<>();
        if (apk == null) return out;
        final String NS = "http://schemas.android.com/apk/res/android";
        final java.util.Set<String> unsaid = new java.util.HashSet<>();
        android.content.res.AssetManager am = null;
        android.content.res.XmlResourceParser xml = null;
        try {
            am = new android.content.res.AssetManager();
            final int cookie = am.addAssetPath(apk);
            if (cookie == 0) return out;
            xml = am.openXmlResourceParser(cookie, "AndroidManifest.xml");
            java.util.Set<String> current = null;
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                if (ev != android.content.res.XmlResourceParser.START_TAG) continue;
                final String tag = xml.getName();
                if ("service".equals(tag)) {
                    current = null;
                    final String name = normalizeClass(xml.getAttributeValue(NS, "name"), p);
                    if (name == null || !xml.getAttributeBooleanValue(NS, "enabled", true))
                        continue;
                    final String exported = xml.getAttributeValue(NS, "exported");
                    if (exported == null) unsaid.add(name);
                    else if (!xml.getAttributeBooleanValue(NS, "exported", false)) continue;
                    current = new java.util.HashSet<>(2);
                    out.put(name, current);
                } else if ("activity".equals(tag) || "activity-alias".equals(tag)
                        || "receiver".equals(tag) || "provider".equals(tag)) {
                    current = null;
                } else if ("action".equals(tag) && current != null) {
                    final String a = xml.getAttributeValue(NS, "name");
                    if (a != null) current.add(a);
                }
            }
            for (String name : unsaid) {
                final java.util.Set<String> actions = out.get(name);
                if (actions != null && actions.isEmpty()) out.remove(name);
            }
        } catch (Throwable t) {
            android.util.Log.w("acl", "services of " + p + ": " + t);
        } finally {
            if (xml != null) xml.close();
            if (am != null) am.close();
        }
        return out;
    }

    /**
     * The enabled, exported providers the APK at {@code apk} declares for package {@code p}, by
     * each of their authorities. Without the applicationInfo and the metaData. Empty when the
     * APK cannot be read.
     */
    static java.util.Map<String, android.content.pm.ProviderInfo> providersOf(String apk,
            String p) {
        final java.util.Map<String, android.content.pm.ProviderInfo> out =
                new java.util.HashMap<>();
        if (apk == null) return out;
        final String NS = "http://schemas.android.com/apk/res/android";
        android.content.res.AssetManager am = null;
        android.content.res.XmlResourceParser xml = null;
        try {
            am = new android.content.res.AssetManager();
            final int cookie = am.addAssetPath(apk);
            if (cookie == 0) return out;
            xml = am.openXmlResourceParser(cookie, "AndroidManifest.xml");
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                if (ev != android.content.res.XmlResourceParser.START_TAG
                        || !"provider".equals(xml.getName())
                        || !xml.getAttributeBooleanValue(NS, "enabled", true)
                        || !xml.getAttributeBooleanValue(NS, "exported", false)) continue;
                final android.content.pm.ProviderInfo i = new android.content.pm.ProviderInfo();
                i.name = normalizeClass(xml.getAttributeValue(NS, "name"), p);
                i.authority = xml.getAttributeValue(NS, "authorities");
                if (i.name == null || i.authority == null) continue;
                i.packageName = p;
                final String process = xml.getAttributeValue(NS, "process");
                i.processName = process == null ? p
                        : process.startsWith(":") ? p + process : process;
                i.exported = true;
                i.grantUriPermissions =
                        xml.getAttributeBooleanValue(NS, "grantUriPermissions", false);
                final String both = xml.getAttributeValue(NS, "permission");
                final String read = xml.getAttributeValue(NS, "readPermission");
                final String write = xml.getAttributeValue(NS, "writePermission");
                i.readPermission = read != null ? read : both;
                i.writePermission = write != null ? write : both;
                for (String a : i.authority.split(";")) {
                    if (!a.isEmpty()) out.putIfAbsent(a, i);
                }
            }
        } catch (Throwable t) {
            android.util.Log.w("acl", "providers of " + p + ": " + t);
        } finally {
            if (xml != null) xml.close();
            if (am != null) am.close();
        }
        return out;
    }

    /** The icon and the label an APK's <application> names; 0 and null where it has none. */
    static final class AppLook {
        int icon, labelRes;
        String label;
    }

    static AppLook appLookOf(String apk, String p) {
        final AppLook out = new AppLook();
        if (apk == null) return out;
        final String NS = "http://schemas.android.com/apk/res/android";
        android.content.res.AssetManager am = null;
        android.content.res.XmlResourceParser xml = null;
        try {
            am = new android.content.res.AssetManager();
            final int cookie = am.addAssetPath(apk);
            if (cookie == 0) return out;
            xml = am.openXmlResourceParser(cookie, "AndroidManifest.xml");
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                if (ev != android.content.res.XmlResourceParser.START_TAG
                        || !"application".equals(xml.getName())) continue;
                out.icon = xml.getAttributeResourceValue(NS, "icon", 0);
                out.labelRes = xml.getAttributeResourceValue(NS, "label", 0);
                if (out.labelRes == 0) out.label = xml.getAttributeValue(NS, "label");
                break;
            }
        } catch (Throwable t) {
            android.util.Log.w("acl", "icon and label of " + p + ": " + t);
        } finally {
            if (xml != null) xml.close();
            if (am != null) am.close();
        }
        return out;
    }

    // The <meta-data> of an APK's <application>, as ApplicationInfo.metaData has it: those
    // directly in the element, not a component's. A value that names a resource is read from
    // the APK's own resources. Empty when the APK cannot be read.
    static android.os.Bundle applicationMetaDataOf(String apk, String p) {
        final android.os.Bundle out = new android.os.Bundle();
        if (apk == null) return out;
        android.content.res.AssetManager am = null;
        android.content.res.XmlResourceParser xml = null;
        try {
            am = new android.content.res.AssetManager();
            final int cookie = am.addAssetPath(apk);
            if (cookie == 0) return out;
            final Resources sys = Resources.getSystem();
            final Resources res = new Resources(am, sys.getDisplayMetrics(), sys.getConfiguration());
            xml = am.openXmlResourceParser(cookie, "AndroidManifest.xml");
            int app = -1;  // the depth of <application>, while inside it
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                if (ev == android.content.res.XmlResourceParser.START_TAG) {
                    if (app < 0 && "application".equals(xml.getName())) app = xml.getDepth();
                    else if (app >= 0 && xml.getDepth() == app + 1
                            && "meta-data".equals(xml.getName()))
                        AppContext.putMetaData(out, xml, res);
                } else if (ev == android.content.res.XmlResourceParser.END_TAG
                        && xml.getDepth() == app && "application".equals(xml.getName())) {
                    break;
                }
            }
        } catch (Throwable t) {
            android.util.Log.w("acl", "meta-data of " + p + ": " + t);
        } finally {
            if (xml != null) xml.close();
            if (am != null) am.close();
        }
        return out;
    }

    // The launcher Activity a manifest names for package p, or "".
    private static String launcherIn(android.content.res.XmlResourceParser xml, String p)
            throws org.xmlpull.v1.XmlPullParserException, java.io.IOException {
        final String NS = "http://schemas.android.com/apk/res/android";
        String current = null;
        boolean main = false, launcher = false;
        for (int ev = xml.getEventType();
             ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
            if (ev != android.content.res.XmlResourceParser.START_TAG) continue;
            final String tag = xml.getName();
            if ("activity".equals(tag)) {
                current = normalizeClass(xml.getAttributeValue(NS, "name"), p);
            } else if ("activity-alias".equals(tag)) {
                current = xml.getAttributeBooleanValue(NS, "enabled", true)
                        ? normalizeClass(xml.getAttributeValue(NS, "targetActivity"), p)
                        : null;
            } else if ("service".equals(tag) || "receiver".equals(tag)
                    || "provider".equals(tag)) {
                current = null;
            } else if ("intent-filter".equals(tag)) {
                main = launcher = false;
            } else if ("action".equals(tag)) {
                main |= android.content.Intent.ACTION_MAIN
                        .equals(xml.getAttributeValue(NS, "name"));
            } else if ("category".equals(tag)) {
                launcher |= android.content.Intent.CATEGORY_LAUNCHER
                        .equals(xml.getAttributeValue(NS, "name"));
            }
            if (current != null && main && launcher) return current;
        }
        return "";
    }

    // The <application>'s android:label, a string or a string resource. "" once the manifest
    // has been read and gives none.
    private static String sAppLabel;
    static synchronized String appLabel() {
        if (sAppLabel != null) return sAppLabel.isEmpty() ? null : sAppLabel;
        final AppContext c = sAppContext;
        if (c == null) return null;
        String found = "";
        android.content.res.XmlResourceParser xml = null;
        try {
            final String NS = "http://schemas.android.com/apk/res/android";
            xml = openBaseManifest(c.getResources().getAssets(),
                    c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir : null);
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                if (ev != android.content.res.XmlResourceParser.START_TAG
                        || !"application".equals(xml.getName())) continue;
                final int res = xml.getAttributeResourceValue(NS, "label", 0);
                final CharSequence label = res != 0 ? c.getResources().getText(res)
                        : xml.getAttributeValue(NS, "label");
                if (label != null) found = label.toString();
                break;
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: app label parse failed: " + t);
        } finally {
            if (xml != null) xml.close();
        }
        sAppLabel = found;
        return found.isEmpty() ? null : found;
    }

    private static java.util.Map<String, String> sParentActivity;
    static String normalizeClass(String name, String pkg) {
        if (name == null) return null;
        if (name.startsWith(".")) return pkg + name;
        return name.indexOf('.') < 0 ? pkg + "." + name : name;
    }
    static synchronized String parentActivityName(String activityClass) {
        if (sParentActivity == null) {
            java.util.Map<String, String> m = new java.util.HashMap<>();
            AppContext c = sAppContext;
            android.content.res.XmlResourceParser xml = null;
            try {
                if (c != null) {
                    final String NS = "http://schemas.android.com/apk/res/android";
                    final String p = c.getPackageName();
                    xml = openBaseManifest(c.getResources().getAssets(),
                            c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir : null);
                    for (int ev = xml.getEventType();
                         ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                        if (ev == android.content.res.XmlResourceParser.START_TAG
                                && "activity".equals(xml.getName())) {
                            String name = xml.getAttributeValue(NS, "name");
                            String parent = xml.getAttributeValue(NS, "parentActivityName");
                            if (name != null && parent != null)
                                m.put(normalizeClass(name, p), normalizeClass(parent, p));
                        }
                    }
                }
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: parentActivityName parse failed: " + t);
            } finally {
                if (xml != null) xml.close();
            }
            sParentActivity = m;
        }
        return sParentActivity.get(activityClass);
    }

    // True if the Intent is an email launch a4l can service via the xdg Email portal: an ACTION_SENDTO
    // to a mailto: URI (the canonical compose-email intent), or an ACTION_SEND[_MULTIPLE] carrying
    // EXTRA_EMAIL recipients or a message/rfc822 type. Drives BOTH the PackageManager resolution (so an
    // app that checks resolveActivity()!=null before offering "email us" / sending a crash report finds
    // a handler) and the actual routing in NoopInstrumentation.maybeComposeEmail.
    static boolean isEmailIntent(android.content.Intent intent) {
        if (intent == null) return false;
        try {
            String action = intent.getAction();
            android.net.Uri data = intent.getData();
            if (android.content.Intent.ACTION_SENDTO.equals(action)
                    && data != null && "mailto".equalsIgnoreCase(data.getScheme())) return true;
            if (android.content.Intent.ACTION_SEND.equals(action)
                    || android.content.Intent.ACTION_SEND_MULTIPLE.equals(action)) {
                if ("message/rfc822".equals(intent.getType())) return true;
                String[] to = intent.getStringArrayExtra(android.content.Intent.EXTRA_EMAIL);
                if (to != null && to.length > 0) return true;
            }
        } catch (Throwable ignored) { }
        return false;
    }

    // Route an email-launch Intent to the host's default mail client via the xdg Email portal
    // (org.freedesktop.portal.Email.ComposeEmail). Recipient/subject/body come from the mailto: URI
    // and/or the intent extras (extras win — they are unencoded). Returns true if the intent was an
    // email launch (consumed), regardless of whether the portal succeeded; false to fall through.
    static boolean composeEmailFromIntent(android.content.Intent intent) {
        if (!isEmailIntent(intent)) return false;
        try {
            android.net.Uri data = intent.getData();
            String address = "";
            String uSubject = null, uBody = null;
            if (data != null && "mailto".equalsIgnoreCase(data.getScheme())) {
                String ssp = data.getSchemeSpecificPart();  // "addr?subject=..&body=.."
                if (ssp != null) {
                    int q = ssp.indexOf('?');
                    address = (q >= 0 ? ssp.substring(0, q) : ssp).trim();
                    if (q >= 0) {
                        for (String kv : ssp.substring(q + 1).split("&")) {
                            int eq = kv.indexOf('=');
                            if (eq < 0) continue;
                            String k = kv.substring(0, eq);
                            String v = android.net.Uri.decode(kv.substring(eq + 1));
                            if ("subject".equalsIgnoreCase(k)) uSubject = v;
                            else if ("body".equalsIgnoreCase(k)) uBody = v;
                        }
                    }
                }
            }
            if (address.isEmpty()) {
                String[] to = intent.getStringArrayExtra(android.content.Intent.EXTRA_EMAIL);
                if (to != null && to.length > 0 && to[0] != null) address = to[0];
            }
            String subject = intent.getStringExtra(android.content.Intent.EXTRA_SUBJECT);
            if (subject == null) subject = uSubject;
            CharSequence text = intent.getCharSequenceExtra(android.content.Intent.EXTRA_TEXT);
            String body = text != null ? text.toString() : uBody;
            // EXTRA_STREAM content:// -> the portal's attachment_fds
            final int[] fds = openAttachmentFds(intent);
            final String to = address, about = subject, message = body;
            // The portal is asked off this thread. composeEmail owns the descriptors from
            // here, so where the call cannot wait its turn it is made on this thread.
            final Runnable compose = () -> {
                boolean ok = HostShare.composeEmail(to, about, message, fds);
                System.out.println("acl HostBootstrap: email intent -> xdg Email portal ("
                        + (ok ? "composed" : "portal unavailable") + "): to=" + to
                        + (about != null ? " subject=\"" + about + "\"" : "")
                        + (fds.length > 0 ? " +" + fds.length + " attachment(s)" : ""));
            };
            if (!askHost(compose)) compose.run();
            return true;
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: composeEmailFromIntent failed: " + t);
            return true;  // still an email intent; don't fall through to Share/clipboard
        }
    }

    // Open every EXTRA_STREAM attachment of a SEND/SEND_MULTIPLE email intent to a DETACHED fd, for the
    // portal's attachment_fds. ACRA ships its report as a content:// file (its AcraContentProvider), so
    // without this the composed mail is empty. Each fd's ownership is transferred to the native (which
    // adopts + closes it); openFileDescriptor resolves the content:// via the app's ContentResolver.
    private static int[] openAttachmentFds(android.content.Intent intent) {
        java.util.List<android.net.Uri> streams = new java.util.ArrayList<>();
        try {
            android.os.Parcelable one = intent.getParcelableExtra(android.content.Intent.EXTRA_STREAM);
            if (one instanceof android.net.Uri) streams.add((android.net.Uri) one);
            java.util.ArrayList<android.os.Parcelable> many =
                    intent.getParcelableArrayListExtra(android.content.Intent.EXTRA_STREAM);
            if (many != null)
                for (android.os.Parcelable p : many)
                    if (p instanceof android.net.Uri) streams.add((android.net.Uri) p);
        } catch (Throwable ignored) { }
        if (streams.isEmpty() || sAppContext == null) return new int[0];
        java.util.List<Integer> fds = new java.util.ArrayList<>();
        android.content.ContentResolver cr = sAppContext.getContentResolver();
        for (android.net.Uri u : streams) {
            try {
                android.os.ParcelFileDescriptor pfd = cr.openFileDescriptor(u, "r");
                if (pfd != null) fds.add(pfd.detachFd());  // ownership -> native
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: attachment open failed (" + u + "): " + t);
            }
        }
        int[] out = new int[fds.size()];
        for (int i = 0; i < out.length; i++) out[i] = fds.get(i);
        return out;
    }

    // A synthetic ResolveInfo naming a4l's portal-backed email handler, so Intent.resolveActivity() and
    // queryIntentActivities() report a mail client for an email launch (there is no email Activity on
    // a4l -- the launch is serviced by the xdg Email portal via composeEmailFromIntent).
    static android.content.pm.ResolveInfo emailResolveInfo() {
        return resolveInfo("org.acl.email", "org.acl.email.ComposeActivity");
    }
    // The app's settings page (HostPermissions.openSettingsPage).
    static android.content.pm.ResolveInfo settingsResolveInfo() {
        return resolveInfo("com.android.settings",
                "com.android.settings.applications.InstalledAppDetails");
    }
    private static android.content.pm.ResolveInfo resolveInfo(String pkg, String activity) {
        android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
        android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
        ai.packageName = pkg;
        ai.name = activity;
        ai.exported = true;
        ai.enabled = true;
        android.content.pm.ApplicationInfo app = new android.content.pm.ApplicationInfo();
        app.packageName = pkg;
        ai.applicationInfo = app;
        ri.activityInfo = ai;
        ri.resolvePackageName = pkg;
        return ri;
    }

    // An ACTION_VIEW of an http or https URI that names no package and no component: what an
    // app sends to open a link in the user's browser.
    static boolean isWebLinkIntent(android.content.Intent intent) {
        if (intent == null || !android.content.Intent.ACTION_VIEW.equals(intent.getAction())
                || intent.getComponent() != null || intent.getPackage() != null) {
            return false;
        }
        final android.net.Uri d = intent.getData();
        final String scheme = d != null ? d.getScheme() : null;
        return "http".equalsIgnoreCase(scheme) || "https".equalsIgnoreCase(scheme);
    }

    // The handler such an intent resolves to. There is no browser Activity in the process: the
    // start goes to the host's handler for the URI (NoopInstrumentation), and this entry is
    // what tells an app that asks first that there is one.
    static final String WEB_LINK_PACKAGE = "org.acl.browser";

    static android.content.pm.ResolveInfo webLinkResolveInfo() {
        android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
        android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
        ai.packageName = WEB_LINK_PACKAGE;
        ai.name = WEB_LINK_PACKAGE + ".ViewActivity";
        ai.exported = true;
        ai.enabled = true;
        ai.applicationInfo = webLinkApplicationInfo();
        ri.activityInfo = ai;
        ri.resolvePackageName = WEB_LINK_PACKAGE;
        // The filter a browser declares, which Android hands back for GET_RESOLVED_FILTER.
        // AppAuth (Nest's sign-in) asks with that flag and reads the filter of each answer to
        // tell a full browser from an app that opens only some links; a null one was an NPE in
        // Application.onCreate.
        final android.content.IntentFilter f =
                new android.content.IntentFilter(android.content.Intent.ACTION_VIEW);
        f.addCategory(android.content.Intent.CATEGORY_DEFAULT);
        f.addCategory(android.content.Intent.CATEGORY_BROWSABLE);
        f.addDataScheme("http");
        f.addDataScheme("https");
        ri.filter = f;
        return ri;
    }

    private static android.content.pm.ApplicationInfo webLinkApplicationInfo() {
        final android.content.pm.ApplicationInfo app = new android.content.pm.ApplicationInfo();
        app.packageName = WEB_LINK_PACKAGE;
        app.enabled = true;
        return app;
    }

    // The package of that handler, for an app that looks up each browser it is offered.
    // AppAuth (Nest's Google sign-in) asks for every answer's package with its signatures,
    // to tell browsers apart by who signed them, and drops one whose package is not found:
    // left out, a4l's handler was dropped and Nest said no app could open the link. The
    // certificate is a fixed placeholder: no APK stands behind the handler, and an app that
    // keeps a list of known browsers by certificate does not find it there.
    private static final byte[] WEB_LINK_CERT =
            "a4l web link handler".getBytes(java.nio.charset.StandardCharsets.US_ASCII);

    static android.content.pm.PackageInfo webLinkPackageInfo(int flags) {
        final android.content.pm.PackageInfo pi = new android.content.pm.PackageInfo();
        pi.packageName = WEB_LINK_PACKAGE;
        pi.versionName = "1.0";
        pi.setLongVersionCode(1L);
        pi.applicationInfo = webLinkApplicationInfo();
        // GET_SIGNATURES only, which is what AppAuth asks for: the placeholder is not a
        // certificate, and SigningInfo (GET_SIGNING_CERTIFICATES) parses each one as X.509.
        if ((flags & android.content.pm.PackageManager.GET_SIGNATURES) != 0) {
            pi.signatures = new android.content.pm.Signature[] {
                    new android.content.pm.Signature(WEB_LINK_CERT)};
        }
        return pi;
    }

    /** The rollback service of a device that keeps no rollbacks. */
    private static final class NoRollbacks extends android.content.rollback.IRollbackManager.Stub {
        @Override public android.content.pm.ParceledListSlice getAvailableRollbacks() {
            return android.content.pm.ParceledListSlice.emptyList();
        }
        @Override public android.content.pm.ParceledListSlice getRecentlyCommittedRollbacks() {
            return android.content.pm.ParceledListSlice.emptyList();
        }
        @Override public void commitRollback(int rollbackId,
                android.content.pm.ParceledListSlice causePackages, String callerPackageName,
                android.content.IntentSender statusReceiver) {
            if (statusReceiver == null) return;
            final android.content.Intent result = new android.content.Intent()
                    .putExtra(android.content.rollback.RollbackManager.EXTRA_STATUS,
                            android.content.rollback.RollbackManager
                                    .STATUS_FAILURE_ROLLBACK_UNAVAILABLE)
                    .putExtra(android.content.rollback.RollbackManager.EXTRA_STATUS_MESSAGE,
                            "no rollback " + rollbackId);
            try {
                statusReceiver.sendIntent(sAppContext, 0, result, null, null);
            } catch (android.content.IntentSender.SendIntentException | RuntimeException e) {
                android.util.Log.w("acl", "rollback " + rollbackId + ": result not sent: " + e);
            }
        }
        @Override public void snapshotAndRestoreUserData(String packageName, int[] userIds,
                int appId, long ceDataInode, String seInfo, int token) {}
        @Override public void reloadPersistedData() {}
        @Override public void expireRollbackForPackage(String packageName) {}
        @Override public int notifyStagedSession(int sessionId) { return -1; }
        @Override public void blockRollbackManager(long millis) {}
    }

    /**
     * The ART service as an app sees it: runtime profiles are not collected for reading,
     * so profiling is off and a snapshot fails as it does for a package with no profile.
     */
    private static final class NoArtProfiles extends android.content.pm.dex.IArtManager.Stub {
        @Override public void snapshotRuntimeProfile(int profileType, String packageName,
                String codePath, android.content.pm.dex.ISnapshotRuntimeProfileCallback callback,
                String callingPackage) {
            if (callback == null) return;
            try {
                callback.onError(
                        android.content.pm.dex.ArtManager.SNAPSHOT_FAILED_INTERNAL_ERROR);
            } catch (android.os.RemoteException | RuntimeException e) {
                android.util.Log.w("acl", "profile snapshot: error not told: " + e);
            }
        }
        @Override public boolean isRuntimeProfilingEnabled(int profileType,
                String callingPackage) {
            return false;
        }
    }

    static final class AppPackageManager extends StubPackageManager {
        // A permission as the platform or the app declares it, as Android answers; null was
        // a NullPointerException in Play services, which reads its protection level.
        @Override public android.content.pm.PermissionInfo getPermissionInfo(String name,
                int flags) throws NameNotFoundException {
            final android.content.pm.PermissionInfo pi = Permissions.info(name);
            if (pi == null) throw new NameNotFoundException(name);
            return pi;
        }
        @Override public void addOnPermissionsChangeListener(OnPermissionsChangedListener l) {
            HostPermissions.addChangeListener(l);
        }
        @Override public void removeOnPermissionsChangeListener(
                OnPermissionsChangedListener l) {
            HostPermissions.removeChangeListener(l);
        }
        private final String pkg;
        AppPackageManager(String pkg) { this.pkg = pkg; }
        @Override public boolean shouldShowRequestPermissionRationale(String permName) {
            return HostPermissions.refusedOnce(permName, pkg);
        }
        // The store is not asked about a name the app made up. About another app that is
        // installed it is: Play services looks at the permission of the app it answers.
        @Override public int checkPermission(String permName, String packageName) {
            if (pkg.equals(packageName) || HostPermissions.device(permName) != null
                    && otherPackage(packageName) != null)
                return HostPermissions.check(permName, packageName);
            return HostPermissions.device(permName) == null
                    ? android.content.pm.PackageManager.PERMISSION_GRANTED
                    : android.content.pm.PackageManager.PERMISSION_DENIED;
        }
        // A <property> the manifest does not declare is a NameNotFoundException, which is
        // what callers catch: Environment.isExternalStorageLegacy() reads one and takes the
        // exception for "not set". The base class throws UnsupportedOperationException, which
        // nobody catches. a4l reads no <property> elements, so none is ever found.
        @Override public android.content.pm.PackageManager.Property getProperty(
                String propertyName, String packageName)
                throws android.content.pm.PackageManager.NameNotFoundException {
            throw new android.content.pm.PackageManager.NameNotFoundException(propertyName);
        }
        @Override public android.content.pm.PackageManager.Property getProperty(
                String propertyName, android.content.ComponentName component)
                throws android.content.pm.PackageManager.NameNotFoundException {
            throw new android.content.pm.PackageManager.NameNotFoundException(propertyName);
        }
        // The app on the other side of a Binder link is named by its uid; any other uid is
        // this package, as one app runs in the process. MediaBrowserService checks a
        // connecting client's package against these and takes null for a caller it cannot
        // name.
        @Override public String[] getPackagesForUid(int uid) {
            return new String[]{nameForUid(uid)};
        }
        @Override public String getNameForUid(int uid) { return nameForUid(uid); }
        // The Play Store asks for it in a job after each install, and the stub's throw
        // failed the job.
        @Override public android.content.pm.dex.ArtManager getArtManager() {
            return new android.content.pm.dex.ArtManager(sAppContext, new NoArtProfiles());
        }
        // The uid a package runs with: this app's own, or the one the broker gave or gives
        // an installed package.
        @Override public int getPackageUid(String p, int flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            if (p != null && p.equals(pkg)) return android.os.Process.myUid();
            final Other other = otherPackage(p);
            if (other == null)
                throw new android.content.pm.PackageManager.NameNotFoundException(
                        String.valueOf(p));
            return other.p.uid;
        }
        @Override public int getPackageUidAsUser(String p, int userId)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getPackageUid(p, 0);
        }
        @Override public int getPackageUidAsUser(String p, int flags, int userId)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getPackageUid(p, flags);
        }
        private String nameForUid(int uid) {
            if (uid == android.os.Process.myUid()) return pkg;
            String peer = BinderLink.packageForUid(uid);
            return peer != null ? peer : pkg;
        }
        // The app's own launch intent, as a launcher would start it. A media app builds its
        // notification's content intent from this, and PendingIntent.getActivity throws on null.
        // The hidden call an installer with DELETE_PACKAGES uses; the stub did nothing and
        // told nobody, so the Play Store's page stayed on "Uninstalling".
        @Override public void deletePackage(String p,
                android.content.pm.IPackageDeleteObserver observer, int flags) {
            AppInstaller.delete(p, observer);
        }
        @Override public void deletePackageAsUser(String p,
                android.content.pm.IPackageDeleteObserver observer, int flags, int userId) {
            AppInstaller.delete(p, observer);
        }
        // Another app's, where the broker knows the package: read from its APK. An installer
        // starts what it installed with this (the Play Store's "Open").
        @Override public android.content.Intent getLaunchIntentForPackage(String packageName) {
            if (packageName == null) return null;
            final String cls;
            if (packageName.equals(pkg)) {
                cls = launcherActivityName();
            } else {
                final Other other = otherPackage(packageName);
                cls = other == null ? null : other.launcher(packageName);
            }
            if (cls == null) return null;
            return new android.content.Intent(android.content.Intent.ACTION_MAIN)
                    .addCategory(android.content.Intent.CATEGORY_LAUNCHER)
                    .setClassName(packageName, cls)
                    .setFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
        }
        // Report a4l's portal-backed email handler for an email launch (Intent.resolveActivity() /
        // queryIntentActivities()) so callers that gate on a mail client being present proceed; the
        // launch itself is routed to the xdg Email portal. Everything else stays unresolved (null/empty),
        // matching StubPackageManager -- a4l hosts no other external Activities.
        @Override public android.content.pm.ResolveInfo resolveActivity(android.content.Intent intent, int flags) {
            final java.util.List<android.content.pm.ResolveInfo> own =
                    queryOwnActivities(intent, flags);
            if (!own.isEmpty()) return own.get(0);
            // The Files app, asked to open a documents provider of the app's own.
            if (FilesActivity.wants(intent)) return filesResolveInfo();
            final android.content.pm.ResolveInfo launcher = otherLauncher(intent);
            if (launcher != null) return launcher;
            if (intent != null && intent.getComponent() != null) return unresolved(intent, null);
            if (isEmailIntent(intent)) return emailResolveInfo();
            if (HostPermissions.isSettingsPage(intent, pkg)
                    || HostPermissions.isRoleRequest(intent)) return settingsResolveInfo();
            // A file to open or save: the desktop's file chooser.
            if (HostFiles.pickRequest(intent) != null) return HostFiles.resolveInfo();
            // A web link has a handler too, the host's: an app that asks before it opens one
            // (and does nothing when there is none) goes on to start it.
            return isWebLinkIntent(intent) ? webLinkResolveInfo() : unresolved(intent, null);
        }
        // An app that asks whether another app can take an Intent, and gives up when none
        // can, never calls startActivity, so nothing else says why it stopped. Each Intent is
        // told once (its toString keeps only a data URI's scheme and host), and only the first
        // few.
        private static final java.util.Set<String> sUnresolved = new java.util.HashSet<>();
        private <T> T unresolved(android.content.Intent intent, T none) {
            final String said = String.valueOf(intent);
            synchronized (sUnresolved) {
                if (sUnresolved.size() >= 32 || !sUnresolved.add(said)) return none;
            }
            System.out.println("acl HostBootstrap: no activity on a4l takes " + said);
            return none;
        }
        // The launcher Activity of another installed package, for an Intent that names it or
        // asks for that package's launcher: what getLaunchIntentForPackage gave is checked
        // with this before it is started. Its other Activities are not known here.
        private android.content.pm.ResolveInfo otherLauncher(android.content.Intent intent) {
            if (intent == null) return null;
            final android.content.ComponentName cn = intent.getComponent();
            final String p = cn != null ? cn.getPackageName() : intent.getPackage();
            if (p == null || p.equals(pkg)) return null;
            if (cn == null && !(android.content.Intent.ACTION_MAIN.equals(intent.getAction())
                    && intent.hasCategory(android.content.Intent.CATEGORY_LAUNCHER)))
                return null;
            final Other other = otherPackage(p);
            final String cls = other == null ? null : other.launcher(p);
            if (cls == null || (cn != null && !cls.equals(cn.getClassName()))) return null;
            final android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
            ai.packageName = p;
            ai.name = cls;
            ai.exported = true;
            ai.enabled = true;
            ai.applicationInfo = otherApplicationInfo(p, other);
            final android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
            ri.activityInfo = ai;
            return ri;
        }
        private android.content.pm.ResolveInfo filesResolveInfo() {
            final android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
            ri.activityInfo = ownActivityInfo(FilesActivity.CLASS, null);
            ri.activityInfo.exported = true;
            return ri;
        }
        @Override public java.util.List<android.content.pm.ResolveInfo> queryIntentActivities(
                android.content.Intent intent, int flags) {
            final java.util.List<android.content.pm.ResolveInfo> own =
                    queryOwnActivities(intent, flags);
            if (!own.isEmpty()) return own;
            if (FilesActivity.wants(intent)) {
                java.util.List<android.content.pm.ResolveInfo> l = new java.util.ArrayList<>(1);
                l.add(filesResolveInfo());
                return l;
            }
            final android.content.pm.ResolveInfo launcher = otherLauncher(intent);
            if (launcher != null) {
                java.util.List<android.content.pm.ResolveInfo> l = new java.util.ArrayList<>(1);
                l.add(launcher);
                return l;
            }
            if (intent != null && intent.getComponent() != null) return unresolved(intent, own);
            if (isWebLinkIntent(intent)) {
                java.util.List<android.content.pm.ResolveInfo> l = new java.util.ArrayList<>(1);
                l.add(webLinkResolveInfo());
                return l;
            }
            if (isEmailIntent(intent)) {
                java.util.List<android.content.pm.ResolveInfo> l = new java.util.ArrayList<>(1);
                l.add(emailResolveInfo());
                return l;
            }
            if (HostPermissions.isSettingsPage(intent, pkg)) {
                java.util.List<android.content.pm.ResolveInfo> l = new java.util.ArrayList<>(1);
                l.add(settingsResolveInfo());
                return l;
            }
            if (HostFiles.pickRequest(intent) != null) {
                java.util.List<android.content.pm.ResolveInfo> l = new java.util.ArrayList<>(1);
                l.add(HostFiles.resolveInfo());
                return l;
            }
            return unresolved(intent, java.util.Collections.emptyList());
        }
        // The app's own activities answer an Intent that names one, or that their filters take
        // (ownActivityFor: an address in a scheme of the app's own, an action of its own), as an
        // installed package's do. One the manifest does not have is not found. Meta's apps ask before they
        // start one of their own and start nothing when nothing answers: WhatsApp opened no chat.
        private java.util.List<android.content.pm.ResolveInfo> queryOwnActivities(
                android.content.Intent intent, int flags) {
            final java.util.List<android.content.pm.ResolveInfo> out = new java.util.ArrayList<>(1);
            if (intent == null) return out;
            final android.content.ComponentName cn = intent.getComponent();
            String name = null;
            if (cn != null) {
                if (pkg.equals(cn.getPackageName())) name = cn.getClassName();
            } else {
                final android.content.ComponentName takes = ownActivityFor(intent, false,
                        (flags & android.content.pm.PackageManager.MATCH_DEFAULT_ONLY) != 0);
                if (takes != null) name = takes.getClassName();
            }
            if (name == null) return out;
            final DeclaredActivity d = sActivities.get(name);
            if (d == null && sManifestRead) return out;
            if (d != null && !d.enabled()
                    && (flags & android.content.pm.PackageManager.MATCH_DISABLED_COMPONENTS) == 0) {
                return out;
            }
            final android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
            ri.activityInfo = ownActivityInfo(name, d);
            out.add(ri);
            return out;
        }
        private android.content.pm.ActivityInfo ownActivityInfo(String name, DeclaredActivity d) {
            final android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
            ai.packageName = pkg;
            ai.name = name;
            ai.applicationInfo = applicationInfo(pkg);
            if (d != null) {
                ai.enabled = d.enabled();
                ai.exported = d.exported;
                ai.permission = d.permission;
                ai.targetActivity = d.target;
                // Filled whatever the flags, as getServiceInfo does; Android fills it for
                // GET_META_DATA, which is what NativeActivity passes.
                if (d.metaData != null) ai.metaData = new android.os.Bundle(d.metaData);
            }
            ai.parentActivityName =
                    parentActivityName(d != null && d.target != null ? d.target : name);
            ai.screenOrientation =
                    screenOrientationOf(d != null && d.target != null ? d.target : name);
            return ai;
        }
        // API 33 (Tiramisu) ResolveInfoFlags overloads: ACRA's EmailIntentSender calls these directly
        // on SDK>=33. StubPackageManager leaves them throwing UnsupportedOperationException (which
        // aborted the crash-report send with a confusing "queryIntentActivities not implemented"),
        // so delegate to the int forms above.
        @Override public android.content.pm.ResolveInfo resolveActivity(android.content.Intent intent,
                android.content.pm.PackageManager.ResolveInfoFlags flags) {
            return resolveActivity(intent, 0);
        }
        @Override public java.util.List<android.content.pm.ResolveInfo> queryIntentActivities(
                android.content.Intent intent, android.content.pm.PackageManager.ResolveInfoFlags flags) {
            return queryIntentActivities(intent, 0);
        }
        // The providers the manifest declares, each once: sProviderInfo has one for each of its
        // authorities.
        private java.util.List<android.content.pm.ProviderInfo> ownProviders(String process) {
            final java.util.Set<String> names = new java.util.HashSet<>();
            final java.util.List<android.content.pm.ProviderInfo> out =
                    new java.util.ArrayList<>();
            for (android.content.pm.ProviderInfo pi : sProviderInfo.values()) {
                if (pkg.equals(pi.packageName)
                        && (process == null || process.equals(pi.processName))
                        && names.add(pi.name))
                    out.add(new android.content.pm.ProviderInfo(pi));
            }
            return out;
        }
        // The app's own: the providers of other apps are found one by one (resolveContentProvider).
        @Override public java.util.List queryContentProviders(String process, int uid,
                int flags) {
            return process != null && uid != android.os.Process.myUid()
                    ? java.util.Collections.emptyList() : ownProviders(process);
        }
        @Override public java.util.List<android.content.pm.ProviderInfo> queryContentProviders(
                String process, int uid,
                android.content.pm.PackageManager.ComponentInfoFlags flags) {
            return queryContentProviders(process, uid, 0);
        }
        // GET_ACTIVITIES, GET_SERVICES, GET_RECEIVERS and GET_PROVIDERS: the ones the manifest declares and that
        // are enabled (all with MATCH_DISABLED_COMPONENTS), or null for none. Firefox counts the
        // services its tabs can run in from this list. Amazon's sign-in library looks for a
        // provider of its own among the app's, and has no device ID without it. Unity's
        // notifications look for the game's Activity, and fail the call without the list.
        private android.content.pm.PackageInfo withComponents(
                android.content.pm.PackageInfo info, int flags) {
            final boolean services =
                    (flags & android.content.pm.PackageManager.GET_SERVICES) != 0;
            final boolean receivers =
                    (flags & android.content.pm.PackageManager.GET_RECEIVERS) != 0;
            if ((flags & android.content.pm.PackageManager.GET_PROVIDERS) != 0) {
                final java.util.List<android.content.pm.ProviderInfo> p = ownProviders(null);
                if (!p.isEmpty())
                    info.providers = p.toArray(new android.content.pm.ProviderInfo[0]);
            }
            final boolean all =
                    (flags & android.content.pm.PackageManager.MATCH_DISABLED_COMPONENTS) != 0;
            if ((flags & android.content.pm.PackageManager.GET_ACTIVITIES) != 0) {
                final java.util.List<DeclaredActivity> declared;
                synchronized (sActivities) {
                    declared = new java.util.ArrayList<>(sActivities.values());
                }
                final java.util.List<android.content.pm.ActivityInfo> a =
                        new java.util.ArrayList<>();
                for (DeclaredActivity d : declared)
                    if (all || d.enabled()) a.add(ownActivityInfo(d.name, d));
                if (!a.isEmpty())
                    info.activities = a.toArray(new android.content.pm.ActivityInfo[0]);
            }
            if (!services && !receivers) return info;
            final java.util.ArrayList<android.content.pm.ServiceInfo> s =
                    new java.util.ArrayList<>();
            final java.util.ArrayList<android.content.pm.ActivityInfo> r =
                    new java.util.ArrayList<>();
            synchronized (sDeclared) {
                for (java.util.Map.Entry<String, Declared> e : sDeclared.entrySet()) {
                    final Declared d = e.getValue();
                    if (!all && !d.enabled()) continue;
                    final android.content.pm.ResolveInfo ri =
                            resolveInfoFor(e.getKey(), d, flags);
                    if (d.service) s.add(ri.serviceInfo); else r.add(ri.activityInfo);
                }
            }
            if (services && !s.isEmpty())
                info.services = s.toArray(new android.content.pm.ServiceInfo[0]);
            if (receivers && !r.isEmpty())
                info.receivers = r.toArray(new android.content.pm.ActivityInfo[0]);
            return info;
        }
        // An app can always query its OWN package (it is installed); other packages resolve as
        // not-installed. Returning null/throwing for the own package broke callers that read their
        // own version/appInfo on a worker (forkyz) — including the API 33 PackageInfoFlags overload,
        // which StubPackageManager leaves throwing UnsupportedOperationException ("not implemented in
        // subclass"), an uncaught crash rather than the NameNotFoundException apps guard against.
        @Override public android.content.pm.PackageInfo getPackageInfo(String p, int flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            if (p != null && p.equals(pkg))
                return withComponents(signed(ownPackageInfo(), flags), flags);
            if (WEB_LINK_PACKAGE.equals(p)) return webLinkPackageInfo(flags);
            // The vendored WebView package (chromium queries it during provider init).
            if (sWebViewPackageInfo != null && sWebViewPackageInfo.packageName.equals(p))
                return webViewPackageInfo(flags);
            final Other other = otherPackage(p);
            if (other != null) return otherPackageInfo(p, other, flags);
            throw new android.content.pm.PackageManager.NameNotFoundException(p);
        }

        // The WebView's package, with its signers where the flags ask for them. They are read
        // from the APK once.
        private static synchronized android.content.pm.PackageInfo webViewPackageInfo(int flags) {
            final android.content.pm.PackageInfo pi = sWebViewPackageInfo;
            final int ask = flags & (android.content.pm.PackageManager.GET_SIGNATURES
                    | android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES);
            if (ask != 0 && !sWebViewSigningRead) {
                sWebViewSigningRead = true;
                sWebViewSigning = readSigning(pi.applicationInfo.sourceDir, pi.packageName);
            }
            return ask == 0 ? pi : signed(pi, ask, sWebViewSigning);
        }
        private static android.content.pm.SigningDetails sWebViewSigning;
        private static boolean sWebViewSigningRead;

        // Other apps, as the broker knows them (BinderLink.findPackage): a package is
        // installed once it has registered with the broker. Found ones are kept for the run;
        // one not found is asked for again, since it may register later. A found one's APK
        // stays open for the run: its ApplicationInfo.sourceDir is that file.
        static final class Other {
            final BinderLink.Package p;
            final android.content.pm.SigningDetails signing;  // null: none could be read
            Other(BinderLink.Package p, android.content.pm.SigningDetails signing) {
                this.p = p;
                this.signing = signing;
            }
            // The launcher Activity, read once: "" when the APK names none.
            private String launcher;
            synchronized String launcher(String name) {
                if (launcher == null) {
                    final String found = launcherActivityOf(apkPathOf(p), name);
                    launcher = found == null ? "" : found;
                }
                return launcher.isEmpty() ? null : launcher;
            }
            // Its <application>'s <meta-data>, read once.
            private android.os.Bundle metaData;
            synchronized android.os.Bundle metaData(String name) {
                if (metaData == null) metaData = applicationMetaDataOf(apkPathOf(p), name);
                return metaData;
            }
            // Its icon and label, and its resources, each read once.
            private AppLook look;
            synchronized AppLook look(String name) {
                if (look == null) look = appLookOf(apkPathOf(p), name);
                return look;
            }
            private Resources resources;
            synchronized Resources resources() {
                final String apk = apkPathOf(p);
                if (resources == null && apk != null) resources = otherPackageResources(apk);
                return resources;
            }
            // Its exported services and their actions, read once.
            private java.util.Map<String, java.util.Set<String>> services;
            synchronized java.util.Map<String, java.util.Set<String>> services(String name) {
                if (services == null) services = servicesOf(apkPathOf(p), name);
                return services;
            }
            // Its exported providers by authority, read once.
            private java.util.Map<String, android.content.pm.ProviderInfo> providers;
            synchronized java.util.Map<String, android.content.pm.ProviderInfo> providers(
                    String name) {
                if (providers == null) providers = providersOf(apkPathOf(p), name);
                return providers;
            }
        }
        private static final java.util.Map<String, Other> sOthers = new java.util.HashMap<>();
        // Packages found missing, each logged once; guarded by sOthers.
        private static final java.util.Set<String> sOthersMissing = new java.util.HashSet<>();
        private Other otherPackage(String p) {
            if (p == null || p.equals(pkg)) return null;
            synchronized (sOthers) {
                final Other known = sOthers.get(p);
                if (known != null) return known;
            }
            final BinderLink.Package found = BinderLink.findPackage(p);
            if (found == null) {
                synchronized (sOthers) {
                    if (sOthersMissing.add(p) && sOthersMissing.size() <= 256)
                        android.util.Log.i("acl", "package " + p + ": not installed");
                }
                return null;
            }
            final android.content.pm.SigningDetails d;
            try {
                d = readSigning(apkPathOf(found), p);
            } catch (Throwable t) {
                found.closeApk();
                throw t;
            }
            final Other other = new Other(found, d);
            synchronized (sOthers) {
                final Other raced = sOthers.putIfAbsent(p, other);
                if (raced != null) {
                    found.closeApk();
                    return raced;
                }
            }
            android.util.Log.i("acl", "package " + p + ": installed, uid " + found.uid
                    + ", version " + found.versionCode + ", "
                    + (d != null ? d.getSignatures().length + " signer(s)"
                            + (d.getPastSigningCertificates() != null ? ", rotated" : "")
                            : "no signers"));
            return other;
        }
        // Where this process can read the APK: the name holds in no other.
        private static String apkPathOf(BinderLink.Package other) {
            return other.apkFd < 0 ? null : "/proc/self/fd/" + other.apkFd;
        }
        private static android.content.pm.ApplicationInfo otherApplicationInfo(String p,
                Other o) {
            final BinderLink.Package other = o.p;
            final android.content.pm.ApplicationInfo ai = new android.content.pm.ApplicationInfo();
            ai.packageName = p;
            ai.processName = p;
            ai.uid = other.uid;
            ai.enabled = true;
            ai.flags = android.content.pm.ApplicationInfo.FLAG_INSTALLED
                    | android.content.pm.ApplicationInfo.FLAG_HAS_CODE;
            // Play services and the Play Store come with the system on every device that has
            // them, and are updated from the Store. Google's client library trusts all of
            // Google's signing keys only for a system copy of either (and only the first key
            // otherwise), so they are described as updated system apps.
            if ("com.google.android.gms".equals(p) || "com.android.vending".equals(p))
                ai.flags |= android.content.pm.ApplicationInfo.FLAG_SYSTEM
                        | android.content.pm.ApplicationInfo.FLAG_UPDATED_SYSTEM_APP;
            ai.minSdkVersion = other.minSdk;
            ai.targetSdkVersion = other.targetSdk;
            // Play services checks an app's signature itself, in this file, before it answers
            // the app's calls: with no path it threw, and YouTube asked again for ever.
            ai.sourceDir = ai.publicSourceDir = apkPathOf(other);
            // Whatever the flags, as for the app's own. Play services reads an app's
            // com.google.android.gms.games.APP_ID here before it signs a game in to Play
            // Games; with none it reported the game as misconfigured.
            ai.metaData = new android.os.Bundle(o.metaData(p));
            // Play services shows both where it asks whether to sign in to an app.
            final AppLook look = o.look(p);
            ai.icon = look.icon;
            ai.labelRes = look.labelRes;
            ai.nonLocalizedLabel = look.label;
            return ai;
        }
        private static android.content.pm.PackageInfo otherPackageInfo(String p, Other o,
                int flags) {
            final android.content.pm.PackageInfo pi = new android.content.pm.PackageInfo();
            pi.packageName = p;
            pi.versionName = o.p.versionName.isEmpty() ? null : o.p.versionName;
            pi.setLongVersionCode(o.p.versionCode);
            pi.applicationInfo = otherApplicationInfo(p, o);
            // When its APK was written, as for the app itself (selfPackageInfo). Play services
            // lets a Google app see the accounts only where this is not 0.
            final String apk = apkPathOf(o.p);
            final long written = apk == null ? 0 : new java.io.File(apk).lastModified();
            if (written > 0) {
                pi.firstInstallTime = written;
                pi.lastUpdateTime = written;
            }
            return signed(pi, flags, o.signing);
        }
        // StubPackageManager returns null, and callers do getApplicationLabel(...).toString(): Urban
        // Airship's UAirship.getAppName() does exactly that on its takeOff worker. The NPE kills that
        // worker, so UAirship never signals takeOff -- and Pandora's main thread, blocked in
        // UAirship.waitForTakeOff() inside PandoraApp.onCreate, hangs forever and no Activity launches.
        // Resolve the real android:label when the ApplicationInfo carries it, else the package name;
        // never null.
        // PackageItemInfo.loadLabel reads a labelRes through this.
        @Override public CharSequence getText(String p, int resId,
                android.content.pm.ApplicationInfo info) {
            try {
                return getResourcesForApplication(p).getText(resId);
            } catch (android.content.pm.PackageManager.NameNotFoundException
                    | Resources.NotFoundException e) {
                return null;
            }
        }
        @Override public android.graphics.drawable.Drawable getDrawable(String p, int resId,
                android.content.pm.ApplicationInfo info) {
            try {
                return resId == 0 ? null : getResourcesForApplication(p).getDrawable(resId, null);
            } catch (android.content.pm.PackageManager.NameNotFoundException
                    | Resources.NotFoundException e) {
                android.util.Log.w("acl", "no drawable 0x" + Integer.toHexString(resId) + " in "
                        + p);
                return null;
            }
        }
        // An icon is never null on Android: an app with none has the system's. Play services
        // measures the icon of the app that asks for a sign-in.
        @Override public android.graphics.drawable.Drawable getDefaultActivityIcon() {
            return Resources.getSystem().getDrawable(android.R.drawable.sym_def_app_icon, null);
        }
        @Override public android.graphics.drawable.Drawable loadUnbadgedItemIcon(
                android.content.pm.PackageItemInfo item,
                android.content.pm.ApplicationInfo app) {
            android.graphics.drawable.Drawable d = item == null || item.packageName == null
                    ? null : getDrawable(item.packageName, item.icon, app);
            if (d == null && app != null && app != item && app.packageName != null)
                d = getDrawable(app.packageName, app.icon, app);
            return d != null ? d : getDefaultActivityIcon();
        }
        @Override public android.graphics.drawable.Drawable loadItemIcon(
                android.content.pm.PackageItemInfo item,
                android.content.pm.ApplicationInfo app) {
            return loadUnbadgedItemIcon(item, app);
        }
        @Override public android.graphics.drawable.Drawable getApplicationIcon(
                android.content.pm.ApplicationInfo info) {
            return loadUnbadgedItemIcon(info, info);
        }
        @Override public android.graphics.drawable.Drawable getApplicationIcon(String p) {
            return getApplicationIcon(applicationInfo(p));
        }
        @Override public android.graphics.drawable.Drawable getActivityIcon(
                android.content.ComponentName c) {
            return getApplicationIcon(c == null ? pkg : c.getPackageName());
        }
        @Override public android.graphics.drawable.Drawable getActivityIcon(
                android.content.Intent i) {
            return getActivityIcon(i == null ? null : i.getComponent());
        }
        @Override public CharSequence getApplicationLabel(android.content.pm.ApplicationInfo info) {
            if (info != null) {
                if (info.nonLocalizedLabel != null) return info.nonLocalizedLabel;
                if (info.labelRes != 0) {
                    try {
                        final CharSequence l = getText(info.packageName != null
                                ? info.packageName : pkg, info.labelRes, info);
                        if (l != null) return l;
                    } catch (Throwable ignored) { }
                }
                if (info.name != null) return info.name;
                if (info.packageName != null) return info.packageName;
            }
            return pkg;
        }
        @Override public android.content.pm.PackageInfo getPackageInfo(String p,
                android.content.pm.PackageManager.PackageInfoFlags flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getPackageInfo(p, flags != null ? (int) flags.getValue() : 0);
        }

        // The certificates the app's APK is signed with. An app asks for them to prove what
        // it is to a server (Firebase and Google's APIs take the SHA-1 of the first one in an
        // X-Android-Cert header), and asks hasSigningCertificate whether it is the build its
        // publisher signed. With none to give, the first had no header, and the second threw
        // "not implemented in subclass" out of the app's first Activity.
        //
        // They are read with the framework's own reader (ApkSignatureVerifier), which takes
        // them from the APK Signing Block, or from META-INF where the APK has only a JAR
        // signature. Read, not verified: whether the signature holds is --verify's to check
        // before the app runs. ACL_APK_SIGNED names the APK to read them from where the one
        // a4l runs is not the one that was signed: tools/run-apk.sh adds a bundle's native
        // libraries to a copy of its base APK, which leaves the copy's Signing Block where a
        // reader no longer finds it. Null where the APK has none that can be read.
        private static android.content.pm.SigningDetails sSigning;
        private static boolean sSigningRead;
        // An APK's signers as PackageManagerService reads them, with a rotated key's past
        // signers; null when it has none that can be read. `what` names it in the log.
        private static android.content.pm.SigningDetails readSigning(String apk, String what) {
            try {
                final android.content.pm.parsing.result.ParseResult<
                        android.content.pm.SigningDetails> r =
                        android.util.apk.ApkSignatureVerifier.unsafeGetCertsWithoutVerification(
                                android.content.pm.parsing.result.ParseTypeImpl
                                        .forParsingWithoutPlatformCompat().reset(),
                                apk,
                                android.content.pm.SigningDetails.SignatureSchemeVersion.JAR);
                if (r.isSuccess() && r.getResult() != null
                        && r.getResult().getSignatures() != null
                        && r.getResult().getSignatures().length > 0) {
                    return r.getResult();
                }
            } catch (Throwable t) {
                android.util.Log.w("acl", "signing certificates of " + what + ": " + t);
            }
            return null;
        }

        private static synchronized android.content.pm.SigningDetails signing() {
            if (sSigningRead) return sSigning;
            sSigningRead = true;
            final String named = System.getenv("ACL_APK_SIGNED");
            final AppContext c = sAppContext;
            final String[] from = {named, c != null ? c.getPackageCodePath() : null};
            for (String apk : from) {
                if (apk == null || apk.isEmpty() || !new java.io.File(apk).isFile()) continue;
                sSigning = readSigning(apk, apk);
                if (sSigning != null) return sSigning;
            }
            android.util.Log.i("acl", "the app's APK has no signing certificates that can be read");
            return null;
        }

        // PackageInfo.signatures and signingInfo, where the flags ask for them, as
        // PackageManagerService fills them: the first signer the app ever had where its key
        // was rotated, else its signers.
        private static android.content.pm.PackageInfo signed(android.content.pm.PackageInfo pi,
                int flags) {
            final boolean old = (flags & android.content.pm.PackageManager.GET_SIGNATURES) != 0;
            final boolean all =
                    (flags & android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES) != 0;
            if (!old && !all) return pi;
            return signed(pi, flags, signing());
        }
        private static android.content.pm.PackageInfo signed(android.content.pm.PackageInfo pi,
                int flags, android.content.pm.SigningDetails d) {
            final boolean old = (flags & android.content.pm.PackageManager.GET_SIGNATURES) != 0;
            final boolean all =
                    (flags & android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES) != 0;
            if (d == null) return pi;
            if (old) {
                final android.content.pm.Signature[] past = d.getPastSigningCertificates();
                pi.signatures = past != null && past.length > 0
                        ? new android.content.pm.Signature[]{past[0]}
                        : d.getSignatures().clone();
            }
            if (all) pi.signingInfo = new android.content.pm.SigningInfo(d);
            return pi;
        }

        // Whether two packages are signed alike, as PackageManagerService tells it: the same
        // signers, or one's key a past key of the other's. The stub said that any two are.
        @Override public int checkSignatures(String p1, String p2) {
            final android.content.pm.SigningDetails[] d =
                    new android.content.pm.SigningDetails[2];
            for (int i = 0; i < 2; i++) {
                final String p = i == 0 ? p1 : p2;
                final Other other = pkg.equals(p) ? null : otherPackage(p);
                if (!pkg.equals(p) && other == null)
                    return android.content.pm.PackageManager.SIGNATURE_UNKNOWN_PACKAGE;
                d[i] = other != null ? other.signing : signing();
            }
            if (pkg.equals(p1) && pkg.equals(p2))
                return android.content.pm.PackageManager.SIGNATURE_MATCH;
            if (d[0] == null || d[1] == null)
                return d[0] == d[1] ? android.content.pm.PackageManager.SIGNATURE_NEITHER_SIGNED
                        : d[0] == null ? android.content.pm.PackageManager.SIGNATURE_FIRST_NOT_SIGNED
                        : android.content.pm.PackageManager.SIGNATURE_SECOND_NOT_SIGNED;
            return d[0].signaturesMatchExactly(d[1]) || d[0].hasAncestor(d[1])
                    || d[1].hasAncestor(d[0])
                    ? android.content.pm.PackageManager.SIGNATURE_MATCH
                    : android.content.pm.PackageManager.SIGNATURE_NO_MATCH;
        }
        @Override public int checkSignatures(int uid1, int uid2) {
            final String[] p1 = getPackagesForUid(uid1), p2 = getPackagesForUid(uid2);
            return p1 == null || p2 == null || p1.length == 0 || p2.length == 0
                    ? android.content.pm.PackageManager.SIGNATURE_UNKNOWN_PACKAGE
                    : checkSignatures(p1[0], p2[0]);
        }

        // Whether the app is signed with this certificate, given whole or as its SHA-256.
        // Only the app's own package has certificates here; no other package is installed.
        @Override public boolean hasSigningCertificate(String packageName, byte[] certificate,
                int type) {
            if (packageName == null || certificate == null) return false;
            final Other other = packageName.equals(pkg) ? null : otherPackage(packageName);
            if (!packageName.equals(pkg) && other == null) return false;
            final android.content.pm.SigningDetails d =
                    other != null ? other.signing : signing();
            if (d == null) return false;
            switch (type) {
                case android.content.pm.PackageManager.CERT_INPUT_RAW_X509:
                    return d.hasCertificate(certificate);
                case android.content.pm.PackageManager.CERT_INPUT_SHA256:
                    return d.hasSha256Certificate(certificate);
                default:
                    return false;
            }
        }
        @Override public boolean hasSigningCertificate(int uid, byte[] certificate, int type) {
            return uid == android.os.Process.myUid()
                    && hasSigningCertificate(pkg, certificate, type);
        }
        // Where the app was installed from. There is no installer/store on a4l (the APK is run
        // directly), so report an unknown source — what a sideloaded app sees — rather than letting
        // the AOSP base class throw UnsupportedOperationException, which aborts Application.onCreate
        // (Pandora's PandoraApp.onCreate queries this during startup).
        // A package an install session put in the package directory has its installer on
        // record there (AppInstaller), and that is its source.
        @Override public android.content.pm.InstallSourceInfo getInstallSourceInfo(String p)
                throws android.content.pm.PackageManager.NameNotFoundException {
            if (p != null && !p.equals(pkg) && !"com.android.webview".equals(p)
                    && otherPackage(p) == null)
                throw new android.content.pm.PackageManager.NameNotFoundException(p);
            final String installer = AppInstaller.installerOf(p != null ? p : pkg);
            return new android.content.pm.InstallSourceInfo(
                    installer /* initiatingPackageName */,
                    null /* initiatingPackageSigningInfo */,
                    null /* originatingPackageName */, installer /* installingPackageName */);
        }
        @Override public String getInstallerPackageName(String p) {
            return AppInstaller.installerOf(p != null ? p : pkg);
        }
        // Digests of a package's APKs (API 31). Play services' app check asks for them
        // each time a package is added, and ended on the base class's "not implemented".
        // The whole-file digests among `required` are computed here, off the caller's
        // thread, and handed to the listener once. The Merkle root kinds come from
        // fs-verity or the signing block on Android; neither is read here, and Android
        // too leaves a kind out where it has none. No installer's own digests are kept,
        // so `trusted` selects nothing.
        @Override public void requestChecksums(String p, boolean splits, int required,
                java.util.List<java.security.cert.Certificate> trusted,
                final android.content.pm.PackageManager.OnChecksumsReadyListener listener)
                throws java.security.cert.CertificateEncodingException,
                android.content.pm.PackageManager.NameNotFoundException {
            if (p == null || listener == null || trusted == null)
                throw new NullPointerException("requestChecksums");
            if (!p.equals(pkg) && !"com.android.webview".equals(p) && otherPackage(p) == null)
                throw new android.content.pm.PackageManager.NameNotFoundException(p);
            final android.content.pm.ApplicationInfo ai = applicationInfo(p);
            final java.util.List<String[]> files = new java.util.ArrayList<>();
            if (ai.sourceDir != null) files.add(new String[] {null, ai.sourceDir});
            if (splits && ai.splitSourceDirs != null) {
                for (int i = 0; i < ai.splitSourceDirs.length; i++) {
                    files.add(new String[] {ai.splitNames != null && i < ai.splitNames.length
                            ? ai.splitNames[i] : "split" + i, ai.splitSourceDirs[i]});
                }
            }
            final int[] types = {android.content.pm.Checksum.TYPE_WHOLE_MD5,
                    android.content.pm.Checksum.TYPE_WHOLE_SHA1,
                    android.content.pm.Checksum.TYPE_WHOLE_SHA256,
                    android.content.pm.Checksum.TYPE_WHOLE_SHA512};
            final String[] names = {"MD5", "SHA-1", "SHA-256", "SHA-512"};
            final int want = required;
            final Thread t = new Thread(() -> {
                final java.util.List<android.content.pm.ApkChecksum> out =
                        new java.util.ArrayList<>();
                for (String[] f : files) {
                    final java.util.List<java.security.MessageDigest> md =
                            new java.util.ArrayList<>();
                    final java.util.List<Integer> kind = new java.util.ArrayList<>();
                    try {
                        for (int i = 0; i < types.length; i++) {
                            if ((want & types[i]) == 0) continue;
                            md.add(java.security.MessageDigest.getInstance(names[i]));
                            kind.add(types[i]);
                        }
                        if (md.isEmpty()) break;
                        final byte[] buf = new byte[1 << 16];
                        try (java.io.InputStream in = new java.io.FileInputStream(f[1])) {
                            for (int n; (n = in.read(buf)) > 0;) {
                                for (java.security.MessageDigest d : md) d.update(buf, 0, n);
                            }
                        }
                        for (int i = 0; i < md.size(); i++) {
                            out.add(new android.content.pm.ApkChecksum(f[0], kind.get(i),
                                    md.get(i).digest()));
                        }
                    } catch (Exception e) {
                        android.util.Log.w("acl", "checksums of " + f[1] + ": " + e);
                    }
                }
                try {
                    listener.onChecksumsReady(out);
                } catch (Throwable e) {
                    android.util.Log.w("acl", "checksums listener threw: " + e);
                }
            }, "acl-checksums");
            t.setDaemon(true);
            t.start();
        }
        // The installed packages: this app, and those the broker knows (BinderLink.packages):
        // what is in the package directory and what runs beside this app. Each is described
        // as getPackageInfo describes it; one that went away meanwhile is left out.
        @Override public java.util.List<android.content.pm.PackageInfo> getInstalledPackages(
                int flags) {
            final java.util.List<android.content.pm.PackageInfo> out = new java.util.ArrayList<>();
            for (String name : installedNames()) {
                try {
                    out.add(getPackageInfo(name, flags));
                } catch (android.content.pm.PackageManager.NameNotFoundException gone) {
                    // Removed since it was listed.
                }
            }
            return out;
        }
        @Override public java.util.List<android.content.pm.PackageInfo> getInstalledPackages(
                android.content.pm.PackageManager.PackageInfoFlags flags) {
            return getInstalledPackages(flags != null ? (int) flags.getValue() : 0);
        }
        @Override public java.util.List getInstalledPackagesAsUser(int flags, int userId) {
            return getInstalledPackages(flags);
        }
        @Override public java.util.List<android.content.pm.ApplicationInfo>
                getInstalledApplications(int flags) {
            final java.util.List<android.content.pm.ApplicationInfo> out =
                    new java.util.ArrayList<>();
            for (String name : installedNames()) {
                final android.content.pm.ApplicationInfo ai = name.equals(pkg)
                        ? applicationInfo(name)
                        : otherPackage(name) != null ? applicationInfo(name) : null;
                if (ai != null) out.add(ai);
            }
            return out;
        }
        @Override public java.util.List<android.content.pm.ApplicationInfo>
                getInstalledApplications(
                        android.content.pm.PackageManager.ApplicationInfoFlags flags) {
            return getInstalledApplications(flags != null ? (int) flags.getValue() : 0);
        }
        @Override public java.util.List getInstalledApplicationsAsUser(int flags, int userId) {
            return getInstalledApplications(flags);
        }
        private java.util.List<String> installedNames() {
            final java.util.List<String> names = new java.util.ArrayList<>();
            names.add(pkg);
            for (String name : BinderLink.packages()) {
                if (!name.equals(pkg)) names.add(name);
            }
            return names;
        }
        // What is kept of a package for the run is dropped when it is installed again: the
        // next question is answered from the new version. Its APK stays open, since a
        // caller may hold the ApplicationInfo that names it.
        static void forgetOther(String p) {
            synchronized (sOthers) {
                sOthers.remove(p);
                sOthersMissing.remove(p);
            }
        }
        // PackageManager.buildRequestPermissionsIntent() calls this to address the permission
        // controller, and the AOSP base throws "Not implemented. Must override in a subclass." That
        // throw escapes Activity.requestPermissions() on the main thread and kills whatever called it
        // -- for castlab it canceled the coroutine expo requests permissions in, leaving the app on
        // its spinner. Name the AOSP controller package; nothing launches it (NoopInstrumentation
        // answers the request with GRANTED), it just has to be a non-throwing, non-null name.
        @Override public String getPermissionControllerPackageName() {
            return "com.android.permissioncontroller";
        }
        // The app's install sessions (AppInstaller). Never null: callers dereference it, as
        // F-Droid's SessionInstallManager does in its constructor.
        private android.content.pm.PackageInstaller pkgInstaller;
        @Override public synchronized android.content.pm.PackageInstaller getPackageInstaller() {
            if (pkgInstaller == null) pkgInstaller = AppInstaller.packageInstaller(pkg);
            return pkgInstaller;
        }
        // The features hasSystemFeature() says yes to, and last the OpenGL ES version in an
        // entry without a name, as PackageManagerService lists it. An app store sends the
        // list as part of the device's description; an empty one described no device. Never
        // null: Kotlin callers dereference it with a non-null assertion.
        @Override public android.content.pm.FeatureInfo[] getSystemAvailableFeatures() {
            final java.util.List<android.content.pm.FeatureInfo> out = new java.util.ArrayList<>();
            for (String name : KNOWN_FEATURES) {
                if (!hasSystemFeature(name)) continue;
                final android.content.pm.FeatureInfo f = new android.content.pm.FeatureInfo();
                f.name = name;
                out.add(f);
            }
            final android.content.pm.FeatureInfo gl = new android.content.pm.FeatureInfo();
            gl.reqGlEsVersion = glEsVersion();
            out.add(gl);
            return out.toArray(new android.content.pm.FeatureInfo[0]);
        }
        // Every feature hasSystemFeature() can say yes to.
        private static final String[] KNOWN_FEATURES = {
            android.content.pm.PackageManager.FEATURE_WEBVIEW,
            android.content.pm.PackageManager.FEATURE_FAKETOUCH,
            android.content.pm.PackageManager.FEATURE_TOUCHSCREEN,
            android.content.pm.PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH,
            android.content.pm.PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_DISTINCT,
            android.content.pm.PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_JAZZHAND,
            android.content.pm.PackageManager.FEATURE_CAMERA_ANY,
            android.content.pm.PackageManager.FEATURE_CAMERA,
            android.content.pm.PackageManager.FEATURE_CAMERA_FRONT,
            android.content.pm.PackageManager.FEATURE_BLUETOOTH,
            android.content.pm.PackageManager.FEATURE_BLUETOOTH_LE,
            android.content.pm.PackageManager.FEATURE_WIFI,
            android.content.pm.PackageManager.FEATURE_TELEPHONY,
            android.content.pm.PackageManager.FEATURE_TELEPHONY_GSM,
            android.content.pm.PackageManager.FEATURE_TELEPHONY_CALLING,
            android.content.pm.PackageManager.FEATURE_TELEPHONY_DATA,
            android.content.pm.PackageManager.FEATURE_TELEPHONY_MESSAGING,
            android.content.pm.PackageManager.FEATURE_TELEPHONY_RADIO_ACCESS,
            android.content.pm.PackageManager.FEATURE_TELEPHONY_SUBSCRIPTION,
            android.content.pm.PackageManager.FEATURE_LOCATION,
            android.content.pm.PackageManager.FEATURE_LOCATION_GPS,
            android.content.pm.PackageManager.FEATURE_LOCATION_NETWORK,
            android.content.pm.PackageManager.FEATURE_MICROPHONE,
            android.content.pm.PackageManager.FEATURE_SCREEN_PORTRAIT,
            android.content.pm.PackageManager.FEATURE_SCREEN_LANDSCAPE,
            android.content.pm.PackageManager.FEATURE_SENSOR_ACCELEROMETER,
            android.content.pm.PackageManager.FEATURE_SENSOR_COMPASS,
            android.content.pm.PackageManager.FEATURE_SENSOR_GYROSCOPE,
            android.content.pm.PackageManager.FEATURE_SENSOR_LIGHT,
            android.content.pm.PackageManager.FEATURE_SENSOR_PROXIMITY,
        };
        // The libraries <uses-library> can be given here: the jars in ACL_SHARED_LIBS. An empty
        // array for none, as callers pass the answer to Arrays.asList().
        @Override public String[] getSystemSharedLibraryNames() {
            final String dir = System.getenv("ACL_SHARED_LIBS");
            final String[] jars = dir == null ? null
                    : new java.io.File(dir).list((d, name) -> name.endsWith(".jar"));
            if (jars == null) return new String[0];
            for (int i = 0; i < jars.length; i++) {
                jars[i] = jars[i].substring(0, jars[i].length() - ".jar".length());
            }
            java.util.Arrays.sort(jars);
            return jars;
        }
        // No mainline modules here. PackageManager's own versions throw
        // UnsupportedOperationException, which callers do not expect.
        @Override public java.util.List<android.content.pm.ModuleInfo> getInstalledModules(
                int flags) {
            return new java.util.ArrayList<>();
        }
        @Override public android.content.pm.ModuleInfo getModuleInfo(String name, int flags)
                throws NameNotFoundException {
            throw new NameNotFoundException("No module info for package: " + name);
        }
        private android.content.pm.PackageInfo ownPackageInfo() {
            android.content.pm.PackageInfo pi = new android.content.pm.PackageInfo();
            pi.packageName = pkg;
            pi.applicationInfo = applicationInfo(pkg);
            // How an app tells which of its modules are installed (Play's SplitInstallManager).
            pi.splitNames = splitNames();
            pi.splitRevisionCodes = new int[pi.splitNames.length];
            // The manifest's own version. An app shows it, sends it in a user agent, and keys
            // migrations and caches on it; a manifest that states none reads as 1 / "1.0".
            requestedPermissions();
            pi.versionName = sVersionName != null ? sVersionName : "1.0";
            long code = sVersionCode > 0 ? sVersionCode : 1L;
            try { pi.setLongVersionCode(code); } catch (Throwable ignored) { pi.versionCode = (int) code; }
            // When the APK was last written, as the time it was installed and last updated. An
            // app that unpacks something from its APK keys the copy on this: Flutter's debug-mode
            // ResourceExtractor keeps its extracted Dart code while version code and
            // lastUpdateTime are unchanged, so with 0 here a rebuilt app ran its old code.
            try {
                String src = pi.applicationInfo != null ? pi.applicationInfo.sourceDir : null;
                long written = src != null ? new java.io.File(src).lastModified() : 0L;
                pi.firstInstallTime = written;
                pi.lastUpdateTime = written;
            } catch (Throwable ignored) { }
            // The app's <uses-permission> names, each marked as checkSelfPermission() answers
            // for it. Granting at checkSelfPermission() is NOT enough: permission libraries first
            // verify the permission is DECLARED, by reading getPackageInfo(GET_PERMISSIONS).requestedPermissions. A null
            // there reads as "not in the manifest", which is a hard denial no runtime grant can undo
            // -- Expo's PermissionsService does exactly
            //   getPackageInfo(pkg, GET_PERMISSIONS).requestedPermissions?.contains(perm) ?: false
            // and castlab's first screen fails with "Missing MEDIA_LIBRARY permissions" and spins
            // forever on its loading indicator.
            String[] perms = requestedPermissions();
            if (perms.length > 0) {
                pi.requestedPermissions = perms;
                int[] flags = new int[perms.length];
                for (int i = 0; i < flags.length; i++) {
                    if (HostPermissions.check(perms[i], pkg)
                            == android.content.pm.PackageManager.PERMISSION_GRANTED)
                        flags[i] = android.content.pm.PackageInfo.REQUESTED_PERMISSION_GRANTED;
                }
                pi.requestedPermissionsFlags = flags;
            }
            return pi;
        }

        // Parsed once from AndroidManifest.xml: what the app asked for.
        private static String[] sPerms;
        // The <manifest> tag's version, read in the same pass: 0 and null when it states none.
        private static long sVersionCode;
        private static String sVersionName;
        static synchronized String[] requestedPermissions() {
            if (sPerms != null) return sPerms;
            android.content.Context base = sAppContext;
            // Do NOT cache before the app context exists, or the empty answer sticks forever and
            // every later query reports "no permissions declared".
            if (base == null) return new String[0];
            java.util.List<String> out = new java.util.ArrayList<String>();
            android.content.res.XmlResourceParser xml = null;
            try {
                // Pin to the app's base apk (openBaseManifest): the first "AndroidManifest.xml" across
                // the AssetManager can be framework-res / the vendored WebView apk / a config split,
                // not the app — which once reported 4 unrelated permissions for an app declaring 22.
                xml = openBaseManifest(base.getResources().getAssets(),
                        base.getApplicationInfo() != null ? base.getApplicationInfo().sourceDir : null);
                final String NS = "http://schemas.android.com/apk/res/android";
                for (int ev = xml.getEventType();
                     ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                    if (ev == android.content.res.XmlResourceParser.START_TAG
                            && "manifest".equals(xml.getName())) {
                        long lo = xml.getAttributeIntValue(NS, "versionCode", 0) & 0xffffffffL;
                        long hi = xml.getAttributeIntValue(NS, "versionCodeMajor", 0) & 0xffffffffL;
                        sVersionCode = (hi << 32) | lo;
                        // A literal, or a reference to a string resource.
                        int ref = xml.getAttributeResourceValue(NS, "versionName", 0);
                        String name = ref != 0 ? base.getResources().getString(ref)
                                : xml.getAttributeValue(NS, "versionName");
                        if (name != null && !name.isEmpty()) sVersionName = name;
                        continue;
                    }
                    if (ev == android.content.res.XmlResourceParser.START_TAG
                            && ("uses-permission".equals(xml.getName())
                                || "uses-permission-sdk-23".equals(xml.getName()))) {
                        String name = xml.getAttributeValue(NS, "name");
                        if (name != null && !out.contains(name)) out.add(name);
                    }
                }
            } catch (Throwable t) {
                android.util.Log.w("acl", "requestedPermissions: manifest parse failed (" + t
                        + "); reporting none");
            } finally {
                if (xml != null) try { xml.close(); } catch (Throwable ignored) { }
            }
            sPerms = out.toArray(new String[0]);
            android.util.Log.i("acl", "requestedPermissions: " + sPerms.length
                    + " declared in the app manifest (all reported granted); version "
                    + sVersionCode + " / " + sVersionName);
            return sPerms;
        }
        /**
         * The app's provider for an authority, whichever of its processes it runs in, as its
         * manifest declares it; null for one it does not declare. FileProvider reads its
         * paths from the metaData. Another installed package's exported one too, where its
         * authority starts with that package's name, as nearly all do: an app takes a Play
         * services with no provider "com.google.android.gms.chimera" for a broken one, and
         * uses none of the modules they share. One with another name is not found.
         */
        @Override public android.content.pm.ProviderInfo resolveContentProvider(
                String authority, int flags) {
            final android.content.pm.ProviderInfo pi =
                    authority == null ? null : sProviderInfo.get(authority);
            if (pi != null) return new android.content.pm.ProviderInfo(pi);
            if (authority == null) return null;
            for (String name : BinderLink.packages()) {
                if (name.equals(pkg) || !authority.startsWith(name)) continue;
                if (authority.length() > name.length() && authority.charAt(name.length()) != '.')
                    continue;
                final Other other = otherPackage(name);
                final android.content.pm.ProviderInfo theirs =
                        other == null ? null : other.providers(name).get(authority);
                if (theirs == null) continue;
                final android.content.pm.ProviderInfo out =
                        new android.content.pm.ProviderInfo(theirs);
                out.applicationInfo = otherApplicationInfo(name, other);
                return out;
            }
            return null;
        }
        @Override public android.content.pm.ProviderInfo resolveContentProviderAsUser(
                String authority, int flags, int userId) {
            return resolveContentProvider(authority, flags);
        }
        // A non-null ProviderInfo carrying the provider's <meta-data> (installContentProviders parsed
        // it). androidx.startup calls this on its own InitializationProvider to discover Initializers;
        // a null return (StubPackageManager default) would NPE it before any app code runs.
        @Override public android.content.pm.ProviderInfo getProviderInfo(
                android.content.ComponentName component, int flags) {
            // As the manifest declares it, with its authorities, where it does.
            if (component != null && pkg.equals(component.getPackageName())) {
                for (android.content.pm.ProviderInfo own : sProviderInfo.values()) {
                    if (component.getClassName().equals(own.name))
                        return new android.content.pm.ProviderInfo(own);
                }
            }
            android.content.pm.ProviderInfo pi = new android.content.pm.ProviderInfo();
            pi.packageName = component != null ? component.getPackageName() : pkg;
            pi.name = component != null ? component.getClassName() : null;
            pi.applicationInfo = applicationInfo(pkg);
            if (pi.name != null) pi.metaData = sProviderMeta.get(pi.name);
            return pi;
        }
        // Non-null ServiceInfo carrying the service's manifest <meta-data> (parsed into sServiceMeta).
        // StubPackageManager returned null here, which NPEs a caller that reads serviceInfo.metaData:
        @Override public void setComponentEnabledSetting(
                android.content.ComponentName component, int state, int flags) {
            ComponentStates.set(component, state, pkg);
        }
        @Override public void setComponentEnabledSettings(java.util.List<
                android.content.pm.PackageManager.ComponentEnabledSetting> settings) {
            for (android.content.pm.PackageManager.ComponentEnabledSetting e : settings)
                ComponentStates.set(e.getComponentName(), e.getEnabledState(), pkg);
        }
        @Override public int getComponentEnabledSetting(android.content.ComponentName component) {
            return component == null || !pkg.equals(component.getPackageName())
                    ? COMPONENT_ENABLED_STATE_DEFAULT
                    : ComponentStates.get(component.getClassName());
        }
        // API 33's forms with typed flags, which PackageManager itself answers with
        // UnsupportedOperationException. Facebook asks for its services this way.
        @Override public android.content.pm.ActivityInfo getActivityInfo(
                android.content.ComponentName p0,
                android.content.pm.PackageManager.ComponentInfoFlags p1)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getActivityInfo(p0, (int) p1.getValue());
        }
        @Override public android.content.pm.ActivityInfo getReceiverInfo(
                android.content.ComponentName p0,
                android.content.pm.PackageManager.ComponentInfoFlags p1)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getReceiverInfo(p0, (int) p1.getValue());
        }
        @Override public android.content.pm.ServiceInfo getServiceInfo(
                android.content.ComponentName p0,
                android.content.pm.PackageManager.ComponentInfoFlags p1)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getServiceInfo(p0, (int) p1.getValue());
        }
        @Override public android.content.pm.ProviderInfo getProviderInfo(
                android.content.ComponentName p0,
                android.content.pm.PackageManager.ComponentInfoFlags p1)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getProviderInfo(p0, (int) p1.getValue());
        }
        @Override public android.content.pm.ProviderInfo resolveContentProvider(
                String p0, android.content.pm.PackageManager.ComponentInfoFlags p1) {
            return resolveContentProvider(p0, (int) p1.getValue());
        }
        @Override public int getPackageUid(
                String p0, android.content.pm.PackageManager.PackageInfoFlags p1)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getPackageUid(p0, (int) p1.getValue());
        }
        @Override public java.util.List<android.content.pm.ResolveInfo> queryIntentContentProviders(
            android.content.Intent p0, android.content.pm.PackageManager.ResolveInfoFlags p1) {
            return queryIntentContentProviders(p0, (int) p1.getValue());
        }
        @Override public java.util.List<android.content.pm.PackageInfo> getPackagesHoldingPermissions(
            String[] p0, android.content.pm.PackageManager.PackageInfoFlags p1) {
            return getPackagesHoldingPermissions(p0, (int) p1.getValue());
        }
        @Override public java.util.List<android.content.pm.SharedLibraryInfo> getSharedLibraries(
                android.content.pm.PackageManager.PackageInfoFlags p0) {
            return getSharedLibraries((int) p0.getValue());
        }
        // Firebase's ComponentDiscovery reads getServiceInfo(ComponentDiscoveryService, GET_META_DATA)
        // .metaData to enumerate its ComponentRegistrars (firebase-messaging, installations, ...), and
        // a null service left FirebaseMessaging.getInstance() throwing "Firebase Messaging component is
        // not present". acl starts no services, so this only re-serves declared metadata.
        @Override public android.content.pm.ServiceInfo getServiceInfo(
                android.content.ComponentName component, int flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            android.content.pm.ServiceInfo si = new android.content.pm.ServiceInfo();
            si.packageName = component != null ? component.getPackageName() : pkg;
            si.name = component != null ? component.getClassName() : null;
            si.applicationInfo = applicationInfo(pkg);
            if (si.name != null) si.metaData = sServiceMeta.get(si.name);
            Declared d = si.name != null ? sDeclared.get(si.name) : null;
            // A service the app does not declare is not found, as on Android. A library asks
            // for one of its own that the app's build may have removed, and takes "not found"
            // as the answer: appcompat reads autoStoreLocales from
            // AppLocalesMetadataHolderService and fails on an info that has no meta-data.
            if (sManifestRead && si.name != null && pkg.equals(si.packageName)
                    && (d == null || !d.service)) {
                throw new android.content.pm.PackageManager.NameNotFoundException(
                        component.flattenToShortString());
            }
            if (si.name != null) si.processName = processOf(si.name, pkg);
            if (d != null && d.service) {
                si.permission = d.permission;
                si.enabled = d.enabled();
                si.exported = d.exported;
            }
            return si;
        }
        // Facebook asks for each receiver it declares, to see which to turn on. Not found where
        // the app declares none of that name.
        @Override public android.content.pm.ActivityInfo getReceiverInfo(
                android.content.ComponentName component, int flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            final Declared d = component != null && pkg.equals(component.getPackageName())
                    ? sDeclared.get(component.getClassName()) : null;
            if (d == null || d.service) {
                throw new android.content.pm.PackageManager.NameNotFoundException(
                        component != null ? component.flattenToShortString() : "null");
            }
            return resolveInfoFor(component.getClassName(), d, flags).activityInfo;
        }
        // The app's own services and receivers answer intent queries, as an installed package's do:
        // by class for an explicit Intent, by intent-filter action otherwise. Libraries gate on
        // this (android-job counts a scheduler API as usable only when its service resolves).
        // Other packages stay unresolved. Filters are matched on the action alone.
        private java.util.List<android.content.pm.ResolveInfo> queryOwn(
                android.content.Intent intent, int flags, boolean service) {
            java.util.List<android.content.pm.ResolveInfo> out = new java.util.ArrayList<>();
            if (intent == null) return out;
            android.content.ComponentName cn = intent.getComponent();
            String target = cn != null ? cn.getPackageName() : intent.getPackage();
            if (target != null && !target.equals(pkg)) {
                // A service of another installed app, which a client library looks up before
                // it binds: Play Billing reports billing unavailable when the Store's is
                // not found.
                if (service) otherServices(intent, target, out);
                return out;
            }
            boolean disabledToo =
                    (flags & android.content.pm.PackageManager.MATCH_DISABLED_COMPONENTS) != 0;
            String action = intent.getAction();
            if (cn == null && action == null) return out;
            synchronized (sDeclared) {
                for (java.util.Map.Entry<String, Declared> e : sDeclared.entrySet()) {
                    Declared d = e.getValue();
                    if (d.service != service) continue;
                    if (cn != null ? !e.getKey().equals(cn.getClassName())
                                   : !d.actions.contains(action)) continue;
                    if (!disabledToo && !d.enabled()) continue;
                    final android.content.pm.ResolveInfo ri = resolveInfoFor(e.getKey(), d, flags);
                    // Google's account library compares a receiver's filter with the broadcast
                    // it got, and does not look for null.
                    if (!service && cn == null && (flags
                            & android.content.pm.PackageManager.GET_RESOLVED_FILTER) != 0)
                        ri.filter = ManifestReceivers.filterFor(e.getKey(), action);
                    out.add(ri);
                }
            }
            return out;
        }
        private void otherServices(android.content.Intent intent, String target,
                java.util.List<android.content.pm.ResolveInfo> out) {
            final android.content.ComponentName cn = intent.getComponent();
            final String action = intent.getAction();
            if (cn == null && action == null) return;
            final Other other = otherPackage(target);
            if (other == null) return;
            for (java.util.Map.Entry<String, java.util.Set<String>> e
                    : other.services(target).entrySet()) {
                if (cn != null ? !e.getKey().equals(cn.getClassName())
                               : !e.getValue().contains(action)) continue;
                final android.content.pm.ServiceInfo si = new android.content.pm.ServiceInfo();
                si.packageName = target;
                si.name = e.getKey();
                si.enabled = true;
                si.exported = true;
                si.applicationInfo = otherApplicationInfo(target, other);
                final android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
                ri.serviceInfo = si;
                out.add(ri);
            }
        }
        private android.content.pm.ResolveInfo resolveInfoFor(String name, Declared d, int flags) {
            android.content.pm.ComponentInfo ci = d.service
                    ? new android.content.pm.ServiceInfo() : new android.content.pm.ActivityInfo();
            ci.packageName = pkg;
            ci.name = name;
            ci.processName = processOf(name, pkg);
            ci.enabled = d.enabled();
            ci.exported = d.exported;
            ci.applicationInfo = applicationInfo(pkg);
            android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
            if (d.service) {
                android.content.pm.ServiceInfo si = (android.content.pm.ServiceInfo) ci;
                si.permission = d.permission;
                if ((flags & android.content.pm.PackageManager.GET_META_DATA) != 0)
                    si.metaData = sServiceMeta.get(name);
                ri.serviceInfo = si;
            } else {
                android.content.pm.ActivityInfo ai = (android.content.pm.ActivityInfo) ci;
                ai.permission = d.permission;
                ri.activityInfo = ai;
            }
            return ri;
        }
        @Override public java.util.List queryIntentServices(android.content.Intent intent, int flags) {
            return queryOwn(intent, flags, true);
        }
        @Override public java.util.List<android.content.pm.ResolveInfo> queryIntentServices(
                android.content.Intent intent, android.content.pm.PackageManager.ResolveInfoFlags flags) {
            return queryOwn(intent, (int) flags.getValue(), true);
        }
        @Override public android.content.pm.ResolveInfo resolveService(
                android.content.Intent intent, int flags) {
            java.util.List<android.content.pm.ResolveInfo> l = queryOwn(intent, flags, true);
            return l.isEmpty() ? null : l.get(0);
        }
        @Override public android.content.pm.ResolveInfo resolveService(
                android.content.Intent intent, android.content.pm.PackageManager.ResolveInfoFlags flags) {
            return resolveService(intent, (int) flags.getValue());
        }
        @Override public java.util.List queryBroadcastReceivers(android.content.Intent intent, int flags) {
            return queryOwn(intent, flags, false);
        }
        // There is one user. The framework's own code asks by user: Telephony's lookup of the
        // default SMS app does, for its receivers, its service and its Activity.
        @Override public java.util.List<android.content.pm.ResolveInfo>
                queryBroadcastReceiversAsUser(android.content.Intent intent, int flags,
                        int userId) {
            return queryOwn(intent, flags, false);
        }
        @Override public java.util.List<android.content.pm.ResolveInfo> queryIntentServicesAsUser(
                android.content.Intent intent, int flags, int userId) {
            return queryIntentServices(intent, flags);
        }
        @Override public java.util.List<android.content.pm.ResolveInfo>
                queryIntentActivitiesAsUser(android.content.Intent intent, int flags,
                        int userId) {
            return queryIntentActivities(intent, flags);
        }
        @Override public java.util.List<android.content.pm.ResolveInfo> queryBroadcastReceivers(
                android.content.Intent intent, android.content.pm.PackageManager.ResolveInfoFlags flags) {
            return queryOwn(intent, (int) flags.getValue(), false);
        }
        // Non-null ActivityInfo (no parent activity) so androidx NavUtils.getParentActivityName
        // and similar reads don't NPE on a null result.
        @Override public android.content.pm.ActivityInfo getActivityInfo(
                android.content.ComponentName component, int flags) {
            // As the manifest declares it, where it does (exported, enabled, permission).
            if (component != null && pkg.equals(component.getPackageName())) {
                return ownActivityInfo(component.getClassName(),
                        sActivities.get(component.getClassName()));
            }
            android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
            ai.packageName = component != null ? component.getPackageName() : pkg;
            ai.name = component != null ? component.getClassName() : null;
            ai.applicationInfo = applicationInfo(pkg);
            // The manifest's android:parentActivityName — NavUtils.getParentActivityName reads it here
            // (via PackageManager, not the Activity), so AppCompatActivity.onSupportNavigateUp (the
            // toolbar Up arrow) can navigate up. Without it Up-nav finds no parent and no-ops.
            if (ai.name != null) ai.parentActivityName = parentActivityName(ai.name);
            return ai;
        }
        // NameNotFoundException for a package that is not installed, as from getPackageInfo.
        @Override public android.content.pm.ApplicationInfo getApplicationInfo(String p, int flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            if (p != null && !p.equals(pkg) && !"android".equals(p)
                    && !WEB_LINK_PACKAGE.equals(p) && !"com.android.webview".equals(p)
                    && (sWebViewPackageInfo == null || !sWebViewPackageInfo.packageName.equals(p))
                    && otherPackage(p) == null)
                throw new android.content.pm.PackageManager.NameNotFoundException(p);
            return applicationInfo(p);
        }
        private android.content.pm.ApplicationInfo applicationInfo(String p) {
            // Delegate to the app Context's ApplicationInfo, which carries the manifest <meta-data>
            // Bundle (plus sourceDir/nativeLibraryDir/dataDir). Callers read app meta-data through
            // PackageManager, not the Context: Flutter's ApplicationInfoLoader reads
            // io.flutter.embedding.android.EnableImpeller here — a bare info with null metaData made
            // it default to Impeller, whose GL context init fails on a4l ("Bad Display" -> raster
            // SIGSEGV); a4l's supported Flutter backend is Skia/GLES, which the app's manifest
            // selects via EnableImpeller=false. Firebase/WorkManager read their config the same way.
            if (sWebViewPackageInfo != null && sWebViewPackageInfo.packageName.equals(p))
                return sWebViewPackageInfo.applicationInfo;
            final Other other = otherPackage(p);
            if (other != null) return otherApplicationInfo(p, other);
            AppContext c = sAppContext;
            if (c != null && (p == null || p.equals(pkg))) {
                try {
                    android.content.pm.ApplicationInfo ai = c.getApplicationInfo();
                    if (ai != null) return ai;
                } catch (Throwable ignored) {
                }
            }
            android.content.pm.ApplicationInfo ai = new android.content.pm.ApplicationInfo();
            ai.packageName = p;
            ai.processName = p;
            return ai;
        }
        @Override public android.content.pm.ApplicationInfo getApplicationInfo(String p,
                android.content.pm.PackageManager.ApplicationInfoFlags flags)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getApplicationInfo(p, 0);  // API 33 typed-flags overload (StubPackageManager throws)
        }
        // The app's Resources for the app's own package, the system's for "android" and
        // "system", and NameNotFoundException for a package that is not installed, as
        // Android answers. The base class answered null. AppCompat reads the Configuration
        // from these in attachBaseContext, for an Activity that sets a night mode or a
        // locale, and its NullPointerException there left the Activity without the
        // delegate's wrapped context.
        @Override public Resources getResourcesForApplication(String p)
                throws android.content.pm.PackageManager.NameNotFoundException {
            final AppContext c = sAppContext;
            if (c != null && pkg.equals(p)) return c.getResources();
            if ("android".equals(p) || "system".equals(p)) return Resources.getSystem();
            final Other other = otherPackage(p);
            final Resources theirs = other == null ? null : other.resources();
            if (theirs != null) return theirs;
            throw new android.content.pm.PackageManager.NameNotFoundException(String.valueOf(p));
        }
        @Override public Resources getResourcesForApplication(
                android.content.pm.ApplicationInfo app)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getResourcesForApplication(app == null ? null : app.packageName);
        }
        /** An XML resource of a package here; null, as on Android, where it has none such. */
        @Override public android.content.res.XmlResourceParser getXml(String p, int resid,
                android.content.pm.ApplicationInfo app) {
            try {
                return getResourcesForApplication(p).getXml(resid);
            } catch (android.content.pm.PackageManager.NameNotFoundException
                    | Resources.NotFoundException e) {
                android.util.Log.w("acl", "no XML resource 0x" + Integer.toHexString(resid)
                        + " in " + p);
                return null;
            }
        }
        @Override public Resources getResourcesForApplicationAsUser(String p, int userId)
                throws android.content.pm.PackageManager.NameNotFoundException {
            return getResourcesForApplication(p);
        }
        // WebView support gate (WebViewFactory.isWebViewSupported): a4l provides a vendored Chromium
        // WebView provider (installWebViewProvider), so advertise the feature when it is configured.
        // The hardware a4l has a host service behind is reported when the host has it. An
        // app asks before it reads the state: Sonos's setup takes "no Bluetooth LE feature"
        // to mean Bluetooth is off, and "no Wi-Fi feature" the same for Wi-Fi, without
        // asking the adapter or the WifiManager.
        @Override public boolean hasSystemFeature(String name) {
            if (name == null) return false;
            switch (name) {
                case android.content.pm.PackageManager.FEATURE_WEBVIEW:
                    return System.getenv("ACL_WEBVIEW_APK") != null;
                // Touches come as a touchscreen's, up to ten fingers, each followed by itself.
                // Google Maps turns its map with two fingers only where they are told apart.
                // Faketouch with it, as Android gives every device with a touchscreen.
                case android.content.pm.PackageManager.FEATURE_FAKETOUCH:
                case android.content.pm.PackageManager.FEATURE_TOUCHSCREEN:
                case android.content.pm.PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH:
                case android.content.pm.PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_DISTINCT:
                case android.content.pm.PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_JAZZHAND:
                    return true;
                // The host's cameras, as Camera.getCameraInfo describes them: a webcam is a
                // front one there. FEATURE_CAMERA is the back camera's. An app that finds
                // none of these leaves its camera button out.
                case android.content.pm.PackageManager.FEATURE_CAMERA_ANY:
                    return hasCamera(-1);
                case android.content.pm.PackageManager.FEATURE_CAMERA:
                    return hasCamera(android.hardware.Camera.CameraInfo.CAMERA_FACING_BACK);
                case android.content.pm.PackageManager.FEATURE_CAMERA_FRONT:
                    return hasCamera(android.hardware.Camera.CameraInfo.CAMERA_FACING_FRONT);
                // The host has a Bluetooth adapter (BlueZ gives its address). BlueZ does
                // not say whether the controller does LE; one made since 2010 does.
                case android.content.pm.PackageManager.FEATURE_BLUETOOTH:
                case android.content.pm.PackageManager.FEATURE_BLUETOOTH_LE:
                    return !BluetoothBridge.address().isEmpty();
                // A Wi-Fi radio that is on, or the wired network shown as Wi-Fi
                // (ACL_NET_WIRED_AS_WIFI). A radio that is switched off is not told from
                // none here. The host's network daemon is asked, so a yes is kept: a
                // device's features do not change while an app runs, and a radio that is
                // switched off later is WifiManager.isWifiEnabled's to report.
                case android.content.pm.PackageManager.FEATURE_WIFI:
                    if (!sWifiFeature)
                        sWifiFeature = new android.net.wifi.WifiManager().isWifiEnabled();
                    return sWifiFeature;
                // A modem, from ModemManager. Not the features for calls and SMS: those are
                // not made or sent yet.
                case android.content.pm.PackageManager.FEATURE_TELEPHONY:
                case android.content.pm.PackageManager.FEATURE_TELEPHONY_GSM:
                case android.content.pm.PackageManager.FEATURE_TELEPHONY_CALLING:
                case android.content.pm.PackageManager.FEATURE_TELEPHONY_DATA:
                case android.content.pm.PackageManager.FEATURE_TELEPHONY_MESSAGING:
                case android.content.pm.PackageManager.FEATURE_TELEPHONY_RADIO_ACCESS:
                case android.content.pm.PackageManager.FEATURE_TELEPHONY_SUBSCRIPTION:
                    return HostTelephony.present();
                // As LocationManager lists its providers: all of them where the host has a
                // location source. An app store leaves out an app that needs one otherwise.
                case android.content.pm.PackageManager.FEATURE_LOCATION:
                case android.content.pm.PackageManager.FEATURE_LOCATION_GPS:
                case android.content.pm.PackageManager.FEATURE_LOCATION_NETWORK:
                    return AclLocationManager.enabled();
                // AudioRecord opens on every host; one with no microphone records silence.
                case android.content.pm.PackageManager.FEATURE_MICROPHONE:
                    return true;
                // An app gets a window of either shape.
                case android.content.pm.PackageManager.FEATURE_SCREEN_PORTRAIT:
                case android.content.pm.PackageManager.FEATURE_SCREEN_LANDSCAPE:
                    return true;
                case android.content.pm.PackageManager.FEATURE_SENSOR_ACCELEROMETER:
                    return hasSensor(android.hardware.Sensor.TYPE_ACCELEROMETER);
                case android.content.pm.PackageManager.FEATURE_SENSOR_COMPASS:
                    return hasSensor(android.hardware.Sensor.TYPE_MAGNETIC_FIELD);
                case android.content.pm.PackageManager.FEATURE_SENSOR_GYROSCOPE:
                    return hasSensor(android.hardware.Sensor.TYPE_GYROSCOPE);
                case android.content.pm.PackageManager.FEATURE_SENSOR_LIGHT:
                    return hasSensor(android.hardware.Sensor.TYPE_LIGHT);
                case android.content.pm.PackageManager.FEATURE_SENSOR_PROXIMITY:
                    return hasSensor(android.hardware.Sensor.TYPE_PROXIMITY);
                default:
                    return false;
            }
        }
        // Whether SensorManager has a sensor of the type to give an app.
        private static boolean hasSensor(int type) {
            final AppContext c = sAppContext;
            if (c == null) return false;
            try {
                final android.hardware.SensorManager sm =
                        (android.hardware.SensorManager) c.getSystemService("sensor");
                return sm != null && sm.getDefaultSensor(type) != null;
            } catch (Throwable t) {
                return false;  // natives absent
            }
        }
        private static volatile boolean sWifiFeature;
        // Whether the host has a camera that faces `facing`; -1 for any. The cameras are found
        // once per process, by the first to ask.
        @SuppressWarnings("deprecation")
        private static boolean hasCamera(int facing) {
            try {
                final int n = android.hardware.Camera.getNumberOfCameras();
                if (facing < 0) return n > 0;
                final android.hardware.Camera.CameraInfo info =
                        new android.hardware.Camera.CameraInfo();
                for (int i = 0; i < n; i++) {
                    android.hardware.Camera.getCameraInfo(i, info);
                    if (info.facing == facing) return true;
                }
            } catch (Throwable t) {  // a build with no camera natives
                android.util.Log.w("acl", "camera feature: " + t);
            }
            return false;
        }
        @Override public boolean hasSystemFeature(String name, int version) {
            return hasSystemFeature(name);
        }
    }

    // a4l has no ContentProvider host yet (ADR-3): a ContentResolver whose provider lookups
    // return null, so ContentResolver's concrete query/insert/… yield null/no-op and callers
    // (e.g. PhoneWindow reading Settings.System) fall back to defaults. Compiled against the
    // framework classes.jar (the abstract methods + IContentProvider are hidden).
    static final class AppContentResolver extends android.content.ContentResolver {
        AppContentResolver(android.content.Context c) { super(c); }
        // A no-Binder IContentProvider whose calls return defaults (null Cursor/Bundle).
        // Not null: ContentResolver.call() derefs the provider without a null check, and
        // PhoneWindow reads Settings via call() — a null provider would NPE.
        private static android.content.IContentProvider stubProvider() {
            return (android.content.IContentProvider) noop(android.content.IContentProvider.class);
        }
        // Route to an installed provider (its in-process Transport IContentProvider) when the
        // authority matches; otherwise the default no-op provider so unresolved lookups still
        // return null/defaults rather than NPE.
        private static android.content.IContentProvider resolve(String authority) {
            android.content.ContentProvider cp =
                    authority == null ? null : sProviderByAuthority.get(authority);
            if (cp != null) {
                try { return cp.getIContentProvider(); } catch (Throwable ignore) {}
            }
            final String where = authority == null ? null : sProviderElsewhere.get(authority);
            if (where != null) {
                final android.content.IContentProvider remote = remoteProvider(authority, where);
                if (remote != null) return remote;
            }
            if ("settings".equals(authority)) return settingsProvider();
            if (SmsStore.serves(authority) && sAppContext != null) {
                try {
                    return SmsStore.provider(sAppContext).getIContentProvider();
                } catch (RuntimeException e) {
                    android.util.Log.w("acl", "provider " + authority + ": " + e);
                }
            }
            if (authority != null && where == null) {
                final android.content.IContentProvider other = otherAppsProvider(authority);
                if (other != null) return other;
            }
            if (authority != null && sStubbed.add(authority))
                android.util.Log.i("acl", "provider " + authority
                        + ": none here; answered by the empty stub");
            return stubProvider();
        }
        // Authorities the stub has answered, each logged once.
        private static final java.util.Set<String> sStubbed =
                java.util.concurrent.ConcurrentHashMap.newKeySet();
        // The settings provider, answering six keys. Settings.Secure.ANDROID_ID: Android always
        // has a value there and apps hash it unchecked (Firebase Performance does).
        // Settings.Secure.LOCATION_MODE: on (LOCATION_MODE_ON) when the host has a location
        // source, which is what LocationManager.isLocationEnabled answers, and off without
        // one. An app reads it in place of asking the LocationManager (Sonos's setup does), and
        // takes a setting that is not there to mean location is off.
        // Settings.System.SCREEN_BRIGHTNESS: the host backlight's level, or AOSP's default
        // where it has none; Android always has a value, and an app reading it with getInt and
        // no default fails without one. Writing it sets the backlight. SCREEN_BRIGHTNESS_MODE:
        // manual, as there is no automatic brightness. Settings.Global.DEVICE_PROVISIONED and
        // Settings.Secure.USER_SETUP_COMPLETE: 1, as on any device past its setup wizard. Play
        // services reads 0 as a device still in setup and turns off every feature module
        // outside a short list, which leaves apps' requests to those modules unanswered.
        // Every other setting stays unset, so its reader takes the default.
        private static android.content.IContentProvider sSettings;
        private static synchronized android.content.IContentProvider settingsProvider() {
            if (sSettings == null) {
                final Class<?> iface = android.content.IContentProvider.class;
                sSettings = (android.content.IContentProvider) java.lang.reflect.Proxy.newProxyInstance(
                        iface.getClassLoader(), new Class<?>[]{iface}, (p, method, a) -> {
                            // call(AttributionSource, authority, method, arg, extras)
                            if ("call".equals(method.getName()) && a != null && a.length == 5
                                    && "GET_system".equals(a[2])) {
                                return systemSetting((String) a[3]);
                            }
                            if ("call".equals(method.getName()) && a != null && a.length == 5
                                    && "PUT_system".equals(a[2])
                                    && android.provider.Settings.System.SCREEN_BRIGHTNESS
                                            .equals(a[3])
                                    && a[4] instanceof android.os.Bundle) {
                                try {
                                    PowerBridge.setScreenBrightness(Integer.parseInt(
                                            ((android.os.Bundle) a[4]).getString("value")));
                                } catch (NumberFormatException e) {
                                    // Not a number: not set, as Android would not set it.
                                }
                                // As the settings provider does on Android, whatever the
                                // backlight did: an observer reads the value again.
                                ContentObservers.notify(android.provider.Settings.System
                                        .getUriFor(android.provider.Settings.System
                                                .SCREEN_BRIGHTNESS));
                                return null;
                            }
                            // DeviceConfig.setProperties, the flags of Android's own services. a4l
                            // has none of them and keeps no flags, so the answer is Android's for
                            // a device where setting them is turned off: setProperties returns
                            // false. No answer at all was a NullPointerException in it.
                            if ("call".equals(method.getName()) && a != null && a.length == 5
                                    && android.provider.Settings.CALL_METHOD_SET_ALL_CONFIG
                                            .equals(a[2])) {
                                final android.os.Bundle b = new android.os.Bundle();
                                b.putInt(android.provider.Settings.KEY_CONFIG_SET_ALL_RETURN,
                                        android.provider.Settings.SET_ALL_RESULT_DISABLED);
                                return b;
                            }
                            if ("call".equals(method.getName()) && a != null && a.length == 5
                                    && "GET_secure".equals(a[2])) {
                                String value = null;
                                if ("android_id".equals(a[3])) {
                                    value = androidId();
                                } else if (android.provider.Settings.Secure.USER_SETUP_COMPLETE
                                        .equals(a[3])) {
                                    value = "1";
                                } else if ("location_mode".equals(a[3])) {
                                    value = String.valueOf(AclLocationManager.enabled()
                                            ? android.provider.Settings.Secure.LOCATION_MODE_ON
                                            : android.provider.Settings.Secure.LOCATION_MODE_OFF);
                                }
                                if (value != null) {
                                    android.os.Bundle b = new android.os.Bundle();
                                    b.putString("value", value);
                                    return b;
                                }
                            }
                            if ("call".equals(method.getName()) && a != null && a.length == 5
                                    && "GET_global".equals(a[2])
                                    && android.provider.Settings.Global.DEVICE_PROVISIONED
                                            .equals(a[3])) {
                                android.os.Bundle b = new android.os.Bundle();
                                b.putString("value", "1");
                                return b;
                            }
                            return defaultValue(method.getReturnType());
                        });
            }
            return sSettings;
        }
        private static android.os.Bundle systemSetting(String name) {
            String value = null;
            if (android.provider.Settings.System.SCREEN_BRIGHTNESS.equals(name)) {
                final int level = PowerBridge.screenBrightness();
                value = String.valueOf(level >= 0 ? level : 102);  // AOSP's default
            } else if (android.provider.Settings.System.SCREEN_BRIGHTNESS_MODE.equals(name)) {
                value = String.valueOf(
                        android.provider.Settings.System.SCREEN_BRIGHTNESS_MODE_MANUAL);
            }
            if (value == null) return null;
            final android.os.Bundle b = new android.os.Bundle();
            b.putString("value", value);
            return b;
        }
        @Override protected android.content.IContentProvider acquireProvider(
                android.content.Context c, String name) { return resolve(name); }
        @Override protected android.content.IContentProvider acquireUnstableProvider(
                android.content.Context c, String name) { return resolve(name); }
        @Override public boolean releaseProvider(android.content.IContentProvider p) { return false; }
        @Override public boolean releaseUnstableProvider(android.content.IContentProvider p) { return false; }
        @Override public void unstableProviderDied(android.content.IContentProvider p) {}
    }

    // a4l has no JobScheduler service (ADR-3): the app's jobs run in its own process
    // (AppJobs), while it runs. androidx WorkManager's SystemJobScheduler is one caller.
    static final class AppJobScheduler extends StubJobScheduler {
        private final android.content.Context ctx;
        AppJobScheduler(android.content.Context ctx) { this.ctx = ctx; }
        @Override public int schedule(android.app.job.JobInfo job) {
            return AppJobs.schedule(ctx, job, null);
        }
        @Override public int enqueue(android.app.job.JobInfo job,
                android.app.job.JobWorkItem work) {
            if (work == null) throw new NullPointerException("work is null");
            return AppJobs.schedule(ctx, job, work);
        }
        // For another package: a4l has one package in a process, so it is this app's job.
        @Override public int scheduleAsPackage(android.app.job.JobInfo job, String pkg,
                int userId, String tag) {
            return AppJobs.schedule(ctx, job, null);
        }
        @Override public void cancel(int id) { AppJobs.cancel(id); }
        @Override public void cancelAll() { AppJobs.cancelAll(); }
        @Override public java.util.List getAllPendingJobs() { return AppJobs.pending(); }
        @Override public android.app.job.JobInfo getPendingJob(int id) {
            return AppJobs.pending(id);
        }
    }

    /** Attach a real Activity: base context + mActivityInfo + PhoneWindow + the app Application. */
    public static void attachActivityContext(android.app.Activity a, android.content.Context ctx,
            android.app.Application app) throws Exception {
        if (sAppContext != null)
            ctx = SplitLoaders.context(sAppContext, a.getClass().getName(), ctx);
        // Activity.attach calls attachBaseContext, which an Activity overrides to wrap the
        // context or to set itself up before onCreate (a base Activity that fills its injected
        // fields there finds them null in onCreate otherwise). A failure there is the app's
        // and is reported; the base is set either way.
        try {
            final java.lang.reflect.Method attach =
                    ContextWrapper.class.getDeclaredMethod("attachBaseContext",
                            android.content.Context.class);
            attach.setAccessible(true);
            attach.invoke(a, ctx);
        } catch (Throwable t) {
            final Throwable cause = t instanceof java.lang.reflect.InvocationTargetException
                    && t.getCause() != null ? t.getCause() : t;
            System.err.println("acl HostBootstrap: Activity.attachBaseContext incomplete for "
                    + a.getClass().getName() + " (" + cause + ")");
            cause.printStackTrace();
        }
        if (a.getBaseContext() == null) setField(ContextWrapper.class, a, "mBase", ctx);
        if (app != null) {
            try { setField(android.app.Activity.class, a, "mApplication", app); }
            catch (Throwable ignored) {}
        }
        attachActivity(a, ctx);
    }

    // Create + run the app's Application (the singleton real apps set in Application.onCreate,
    // e.g. FDroidApp.INSTANCE). ActivityThread normally does this; we construct it, bind an app
    // Context, and call onCreate. Returns the Application (a4l also sets it as Activity.mApplication
    // so getApplication()/getApplicationContext() work). appClass empty → a bare Application.
    // The app's temporary files go in its cache directory, as ActivityThread.handleBindApplication
    // sets them: java.io.tmpdir for Java, TMPDIR for native code. Left as the host's /tmp, a
    // DexFile.loadDex into it was refused ("Optimized data directory /tmp is not owned by the
    // current user"), and Netflix's start-up, which unpacks its code there, failed.
    private static void useCacheDirForTemp(android.content.Context c) {
        try {
            final java.io.File cache = c.getCacheDir();
            if (cache == null) return;
            cache.mkdirs();
            final String dir = cache.getAbsolutePath();
            System.setProperty("java.io.tmpdir", dir);
            android.system.Os.setenv("TMPDIR", dir, true);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: no cache directory for temporary files: " + t);
        }
    }

    // The app's AppComponentFactory (android:appComponentFactory on <application>), which Android
    // asks to make the app's Application, each Activity and each ContentProvider. An app does work
    // there: Teams registers its ActivityLifecycleCallbacks from instantiateActivity, and with
    // the factory never asked, it took itself to be in the background and refused to sign in
    // ("App is not visible"). null where the app names none, or it cannot be made.
    private static android.app.AppComponentFactory sComponentFactory;
    private static boolean sComponentFactoryRead;
    static synchronized android.app.AppComponentFactory componentFactory(android.content.Context c) {
        if (sComponentFactoryRead || c == null) return sComponentFactory;
        sComponentFactoryRead = true;
        String name = null;
        android.content.res.XmlResourceParser xml = null;
        try {
            xml = openBaseManifest(c.getResources().getAssets(), c.getPackageCodePath());
            for (int ev = xml.getEventType(); ev != org.xmlpull.v1.XmlPullParser.END_DOCUMENT;
                    ev = xml.next()) {
                if (ev == org.xmlpull.v1.XmlPullParser.START_TAG
                        && "application".equals(xml.getName())) {
                    name = normalizeClass(xml.getAttributeValue(
                            "http://schemas.android.com/apk/res/android", "appComponentFactory"),
                            c.getPackageName());
                    break;
                }
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: appComponentFactory not read: " + t);
        } finally {
            if (xml != null) xml.close();
        }
        if (name == null) return null;
        try {
            sComponentFactory = (android.app.AppComponentFactory) Class.forName(name, true,
                    c.getClassLoader()).getConstructor().newInstance();
            android.util.Log.i("acl", "AppComponentFactory: " + name);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: AppComponentFactory " + name
                    + " not made (" + t + "); components made directly");
        }
        return sComponentFactory;
    }

    // An Activity of the app's, made through its AppComponentFactory as Android makes it, or
    // directly where it has none. `intent` is the one it is started with; the launcher's when
    // null. Called from jvm_vm.cpp for the first Activity.
    public static android.app.Activity instantiateActivity(Class<?> cls,
            android.content.Intent intent) throws Exception {
        final android.app.AppComponentFactory f = componentFactory(sAppContext);
        if (f == null) return (android.app.Activity) cls.getConstructor().newInstance();
        if (intent == null) {
            intent = new android.content.Intent(android.content.Intent.ACTION_MAIN)
                    .addCategory(android.content.Intent.CATEGORY_LAUNCHER)
                    .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
            if (sAppContext != null) intent.setClassName(sAppContext.getPackageName(), cls.getName());
        }
        return askedFor(f.instantiateActivity(cls.getClassLoader(), cls.getName(), intent),
                cls.getName());
    }

    // The first Activity by name, for an app whose class is not loadable until its Application and
    // AppComponentFactory have run: Facebook keeps most of the app in dex files that its
    // Application adds on other threads. Called from jvm_vm.cpp.
    public static android.app.Activity instantiateActivity(String name) throws Exception {
        return instantiateActivity(name, null);
    }
    private static android.app.Activity instantiateActivity(String name,
            android.content.Intent intent) throws Exception {
        final android.content.Context c = sApplication != null ? sApplication : sAppContext;
        if (c == null) throw new ClassNotFoundException(name);
        final ClassLoader loader = SplitLoaders.of(c, name);
        final android.app.AppComponentFactory f = componentFactory(sAppContext);
        if (f == null) {
            return (android.app.Activity) Class.forName(name, true, loader).getConstructor()
                    .newInstance();
        }
        return askedFor(f.instantiateActivity(loader, name, intent != null ? intent
                : new android.content.Intent(android.content.Intent.ACTION_MAIN)
                        .addCategory(android.content.Intent.CATEGORY_LAUNCHER)
                        .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK)
                        .setClassName(c.getPackageName(), name)), name);
    }

    // The app's networkSecurityConfig, as handleBindApplication installs it: before the app's
    // code makes a TLS object. An app may bring the CA of its own servers in it. Apple Music
    // has Apple's for the server it signs in with.
    private static void useNetworkSecurityConfig(android.content.Context base) {
        try {
            android.security.net.config.NetworkSecurityConfigProvider.install(base);
            BrowserActivity.ownCleartextRule();
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: networkSecurityConfig not used: " + t);
        }
    }

    public static android.app.Application createApplication(String appClass, String apkPath,
            String frameworkResPath, String pkg) throws Exception {
        android.content.Context base = newAppContext(apkPath, frameworkResPath, pkg);
        useCacheDirForTemp(base);
        // RenderScript asks for the code cache directory Android's ActivityThread gives it as
        // the app starts, and RenderScript.create throws without one.
        try {
            android.renderscript.RenderScriptCacheDir.setupDiskCache(base.getCodeCacheDir());
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: RenderScript cache directory not set ("
                    + t + ")");
        }
        // Before any of the app's code, as ActivityThread.handleBindApplication has it. Google
        // Maps reads Application.getProcessName() in attachBaseContext, and starts the app proper
        // only where it is the package's name.
        seedActivityThread(pkg);
        useNetworkSecurityConfig(base);
        // Construct the app's Application, falling back to a bare Application if the declared
        // class can't be instantiated — so getApplication() is ALWAYS a real object.
        android.app.Application app = null;
        if (appClass != null && !appClass.isEmpty()) {
            try {
                final android.app.AppComponentFactory f = componentFactory(base);
                app = f != null ? f.instantiateApplication(base.getClassLoader(), appClass)
                        : (android.app.Application) Class.forName(appClass).getConstructor()
                                .newInstance();
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: Application " + appClass
                        + " construct failed (" + t + "); using a bare Application");
            }
        }
        if (app == null) app = new android.app.Application();
        sApplication = app;  // process Application — the fallback for any unwired AppContext
        if (base instanceof AppContext) ((AppContext) base).setApplication(app);
        // Application.attach calls attachBaseContext, which an app overrides to set itself up
        // before its providers and onCreate run. A failure there leaves the base set, as a
        // failure in onCreate leaves the Application attached.
        try {
            final java.lang.reflect.Method attach =
                    ContextWrapper.class.getDeclaredMethod("attachBaseContext",
                            android.content.Context.class);
            attach.setAccessible(true);
            attach.invoke(app, base);
        } catch (Throwable t) {
            final Throwable cause = t instanceof java.lang.reflect.InvocationTargetException
                    && t.getCause() != null ? t.getCause() : t;
            System.err.println("acl HostBootstrap: Application.attachBaseContext incomplete for "
                    + app.getClass().getName() + " (" + cause + ")");
            cause.printStackTrace();
        }
        if (app.getBaseContext() == null) setField(ContextWrapper.class, app, "mBase", base);
        // ActivityThread.currentApplication() (read by e.g. AutofillManager) → mInitialApplication.
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Object cur = at.getMethod("currentActivityThread").invoke(null);
            if (cur != null) setField(at, cur, "mInitialApplication", app);
        } catch (Throwable ignored) {
        }
        // ActivityThread gives FontsContract its context. Without one, the first downloadable
        // font ends the thread that fetches them, and each one after it holds its caller, the
        // main thread as a rule, for the half second it waits for an answer.
        try {
            Class.forName("android.provider.FontsContract")
                    .getMethod("setApplicationContextForResources", android.content.Context.class)
                    .invoke(null, app);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: no context for downloadable fonts: " + t);
        }
        // WebView needs the full app environment (process name from seedActivityThread above, initial
        // Application, app Context), so install the provider here — not in init() (too early: chromium's
        // AwBrowserProcess reads ActivityThread.currentProcessName() and NPEs on a null). Before
        // app.onCreate so an app using WebView in its Application still finds it.
        installWebViewProvider();
        // ActivityThread.installContentProviders runs every <provider>'s onCreate BEFORE
        // Application.onCreate — androidx.startup's InitializationProvider bootstraps WorkManager/
        // Firebase from there, so it must run first.
        installContentProviders(base, pkg);
        // The files the user chose in an earlier run open again (HostFiles).
        HostFiles.installAtStart(base);
        // Of the app's processes, the main one.
        if (pkg != null && base instanceof AppContext && pkg.equals(processName(pkg)))
            HostPermissions.askAtStart(base, pkg);
        // Run the app's own init (sets its singleton). A failure here (unsupported API, missing
        // native lib — e.g. React Native's SoLoader) must NOT discard the Application: the
        // Activity still needs a non-null getApplication(). Log and continue with the object.
        try {
            app.onCreate();
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: Application.onCreate incomplete for "
                    + (appClass == null || appClass.isEmpty() ? "(default)" : appClass)
                    + " (" + t + "); continuing with the Application attached");
            t.printStackTrace();
        }
        // DIAG (ACL_FORCE_STATIC_TRUE="pkg.Class:FIELD[,pkg.Class:FIELD]"): reflectively set boolean
        // static field(s) to true after the app's classloader is up — e.g. to force an app's debug/
        // logging flag on (org.telegram.messenger.BuildVars:LOGS_ENABLED routes Telegram's FileLog
        // through android.util.Log into a4l's stderr, so a network/sign-in response is visible).
        try {
            String spec = System.getenv("ACL_FORCE_STATIC_TRUE");
            if (spec != null && !spec.isEmpty()) {
                for (String one : spec.split(",")) {
                    int c = one.lastIndexOf(':');
                    if (c <= 0) continue;
                    String cls = one.substring(0, c).trim(), fld = one.substring(c + 1).trim();
                    try {
                        java.lang.reflect.Field f = Class.forName(cls, true, app.getClassLoader())
                                .getDeclaredField(fld);
                        f.setAccessible(true);
                        f.setBoolean(null, true);
                        System.out.println("acl HostBootstrap: forced " + cls + "." + fld + " = true");
                    } catch (Throwable t) {
                        System.err.println("acl HostBootstrap: ACL_FORCE_STATIC_TRUE " + one + " -> " + t);
                    }
                }
            }
        } catch (Throwable ignored) {}
        AppServices.applicationCreated();
        AppAccounts.applicationCreated();
        AccountSync.accountsChanged();
        ManifestReceivers.bootCompletedOnce();
        HostSms.applicationCreated();
        HostTelephony.applicationCreated();
        return app;  // never null → Activity.getApplication() works even if app init failed
    }

    // Parse <provider> entries straight from AndroidManifest.xml (no PMS/Binder, ADR-3),
    // instantiate each via the app classloader, and attachInfo() — which runs ContentProvider.
    // onCreate(). ActivityThread does this before Application.onCreate. The per-provider
    // <meta-data> is stashed in sProviderMeta so getProviderInfo() can re-serve it (the whole
    // reason androidx.startup's InitializationProvider works). Best-effort per provider: a
    // failing onCreate is logged and skipped so one bad provider doesn't sink app startup.
    private static Declared declare(android.content.res.XmlResourceParser xml, String ns,
            String name, boolean service) {
        Declared d = new Declared(name, service, xml.getAttributeValue(ns, "permission"),
                xml.getAttributeBooleanValue(ns, "enabled", true),
                xml.getAttributeBooleanValue(ns, "exported", false),
                xml.getAttributeValue(ns, "exported") != null);
        sDeclared.put(name, d);
        return d;
    }

    // ── The app's processes ─────────────────────────────────────────────────────────────────
    // An app may put components in processes of their own (android:process). a4l runs each
    // process the app uses as an a4l run of its own; `a4l run --process=:name` is the one
    // named, and sets ACL_PROCESS to its full name ("<package>:name").

    // The process each component the manifest puts in another process runs in, by class.
    private static final java.util.Map<String, String> sComponentProcess =
            new java.util.HashMap<>();
    // <application android:process>, the process of the components that name none; null for
    // the package's name.
    private static String sAppProcess;

    // Whether the app's processes run apart (ACL_PROCESSES=split, with the app broker to find
    // them by): a call to a component the manifest puts in another process goes to that
    // process, which the broker starts. Otherwise the main run hosts every component, as
    // before.
    static boolean splitProcesses() {
        return "split".equals(System.getenv("ACL_PROCESSES"))
                && System.getenv("ACL_BROKER_FD") != null;
    }

    // The process `cls` runs in when that is not this one and the processes run apart, else
    // null: the component is here.
    static String otherProcess(String cls, String pkg) {
        if (cls == null || pkg == null || !splitProcesses()) return null;
        final String where = processOf(cls, pkg);
        return where.equals(processName(pkg)) ? null : where;
    }

    // This run's process name: ACL_PROCESS, else the package's.
    static String processName(String pkg) {
        final String named = System.getenv("ACL_PROCESS");
        return named != null && !named.isEmpty() ? named : pkg;
    }

    // An android:process value as a process name: ":name" is private to the app
    // ("<package>:name"); another name is used as written. Null for none.
    static String resolveProcess(String attr, String pkg) {
        if (attr == null || attr.isEmpty()) return null;
        return attr.startsWith(":") ? pkg + attr : attr;
    }

    // The process the manifest puts the component `cls` in.
    static String processOf(String cls, String pkg) {
        synchronized (sComponentProcess) {
            final String p = sComponentProcess.get(cls);
            if (p != null) return p;
            return sAppProcess != null ? sAppProcess : pkg;
        }
    }

    private static void recordProcess(android.content.res.XmlResourceParser xml, String ns,
            String cls, String pkg) {
        final String p = resolveProcess(xml.getAttributeValue(ns, "process"), pkg);
        if (p == null) return;
        synchronized (sComponentProcess) {
            sComponentProcess.put(cls, p);
        }
    }

    static void installContentProviders(android.content.Context base, String pkg) {
        // {className, authorities, exported, grantUriPermissions, readPermission,
        // writePermission, initOrder}. exported and grantUriPermissions decide whether FileProvider
        // starts (exported=false + grantUriPermissions=true, else it throws in attachInfo);
        // a DocumentsProvider throws in attachInfo unless both permissions are
        // MANAGE_DOCUMENTS.
        java.util.List<String[]> providers = new java.util.ArrayList<String[]>();
        // Providers made in every process of the app (android:multiprocess).
        final java.util.Set<String> multiprocess = new java.util.HashSet<>();
        android.content.res.XmlResourceParser xml = null;
        try {
            xml = openBaseManifest(base.getResources().getAssets(),
                    base.getApplicationInfo() != null ? base.getApplicationInfo().sourceDir : null);
            final String NS = "http://schemas.android.com/apk/res/android";
            String cur = null;
            android.os.Bundle curMeta = null;
            // <service> parsing runs in parallel: each declared service and its intent-filter
            // actions (AppServices starts and binds them), and its <meta-data>, re-servable via
            // getServiceInfo — Firebase's ComponentDiscoveryService is a metadata-only holder
            // listing the ComponentRegistrars.
            String curSvc = null;
            android.os.Bundle curSvcMeta = null;
            Declared curDecl = null;
            DeclaredActivity curAct = null;
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                if (ev == android.content.res.XmlResourceParser.START_TAG) {
                    String tag = xml.getName();
                    if ("application".equals(tag)) {
                        final String p = resolveProcess(xml.getAttributeValue(NS, "process"), pkg);
                        synchronized (sComponentProcess) {
                            sAppProcess = p;
                        }
                    } else if ("provider".equals(tag)) {
                        String name = xml.getAttributeValue(NS, "name");
                        if (name != null) {
                            if (name.startsWith(".")) name = pkg + name;
                            else if (name.indexOf('.') < 0) name = pkg + "." + name;
                            cur = name;
                            recordProcess(xml, NS, name, pkg);
                            if (xml.getAttributeBooleanValue(NS, "multiprocess", false)) {
                                multiprocess.add(name);
                            }
                            curMeta = new android.os.Bundle();
                            // The authorities may be a string resource, which reads back
                            // as "@<id>": the provider is then reached by a name no URI has.
                            String authorities = xml.getAttributeValue(NS, "authorities");
                            final int authRes =
                                    xml.getAttributeResourceValue(NS, "authorities", 0);
                            if (authRes != 0) {
                                try {
                                    authorities = base.getResources().getString(authRes);
                                } catch (RuntimeException e) {
                                    // Keep what the attribute gave.
                                }
                            }
                            // android:permission covers both; readPermission and
                            // writePermission each override their half.
                            final String both = xml.getAttributeValue(NS, "permission");
                            final String read = xml.getAttributeValue(NS, "readPermission");
                            final String write = xml.getAttributeValue(NS, "writePermission");
                            providers.add(new String[]{name, authorities,
                                    Boolean.toString(xml.getAttributeBooleanValue(NS, "exported", false)),
                                    Boolean.toString(xml.getAttributeBooleanValue(NS, "grantUriPermissions", false)),
                                    read != null ? read : both, write != null ? write : both,
                                    Integer.toString(
                                            xml.getAttributeIntValue(NS, "initOrder", 0))});
                        }
                    } else if ("service".equals(tag)) {
                        String name = xml.getAttributeValue(NS, "name");
                        if (name != null) {
                            if (name.startsWith(".")) name = pkg + name;
                            else if (name.indexOf('.') < 0) name = pkg + "." + name;
                            curSvc = name;
                            curSvcMeta = new android.os.Bundle();
                            recordProcess(xml, NS, name, pkg);
                            sServiceActions.put(name, new java.util.ArrayList<String>());
                            curDecl = declare(xml, NS, name, true);
                        }
                    } else if ("receiver".equals(tag)) {
                        String name = xml.getAttributeValue(NS, "name");
                        if (name != null) {
                            if (name.startsWith(".")) name = pkg + name;
                            else if (name.indexOf('.') < 0) name = pkg + "." + name;
                            recordProcess(xml, NS, name, pkg);
                            curDecl = declare(xml, NS, name, false);
                        }
                    } else if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                        final String name = normalizeClass(xml.getAttributeValue(NS, "name"), pkg);
                        if (name != null) {
                            if ("activity".equals(tag)) recordProcess(xml, NS, name, pkg);
                            final String said = xml.getAttributeValue(NS, "exported");
                            curAct = new DeclaredActivity(name,
                                    xml.getAttributeValue(NS, "permission"),
                                    xml.getAttributeBooleanValue(NS, "enabled", true),
                                    "activity-alias".equals(tag) ? normalizeClass(
                                            xml.getAttributeValue(NS, "targetActivity"), pkg)
                                            : null,
                                    said != null,
                                    xml.getAttributeBooleanValue(NS, "exported", false));
                            sActivities.put(name, curAct);
                        }
                    } else if ("intent-filter".equals(tag) && curAct != null
                            && !curAct.exportedSaid) {
                        curAct.exported = true;
                    } else if ("action".equals(tag) && curDecl != null) {
                        String action = xml.getAttributeValue(NS, "name");
                        if (action != null) {
                            curDecl.actions.add(action);
                            java.util.List<String> actions =
                                    curSvc != null ? sServiceActions.get(curSvc) : null;
                            if (actions != null) actions.add(action);
                        }
                    } else if ("meta-data".equals(tag)) {
                        // Attribute to whichever component encloses it (service takes precedence when
                        // both are open, though they never nest); a bare <application> meta-data with
                        // no open component is handled separately by parseManifestMetaData.
                        if (curSvc != null) AppContext.putMetaData(curSvcMeta, xml, base.getResources());
                        else if (cur != null) AppContext.putMetaData(curMeta, xml, base.getResources());
                        else if (curAct != null) {
                            final android.os.Bundle b = curAct.metaData != null
                                    ? curAct.metaData : new android.os.Bundle();
                            AppContext.putMetaData(b, xml, base.getResources());
                            curAct.metaData = b;
                        }
                    }
                } else if (ev == android.content.res.XmlResourceParser.END_TAG) {
                    String end = xml.getName();
                    if ("provider".equals(end)) {
                        if (cur != null) { sProviderMeta.put(cur, curMeta); cur = null; curMeta = null; }
                    } else if ("service".equals(end)) {
                        if (curSvc != null) { sServiceMeta.put(curSvc, curSvcMeta); curSvc = null; curSvcMeta = null; }
                        curDecl = null;
                    } else if ("receiver".equals(end)) {
                        curDecl = null;
                    } else if ("activity".equals(end) || "activity-alias".equals(end)) {
                        curAct = null;
                    }
                }
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: <provider> parse failed (" + t + "); "
                    + "no ContentProviders installed");
            return;
        } finally {
            if (xml != null) xml.close();
        }
        sManifestRead = true;
        final String here = processName(pkg);
        // A run named with --process makes the providers of its own process only, as
        // ActivityThread does, and a multiprocess one; so does the main run where the
        // processes run apart. Otherwise the main run makes them all, as before.
        final boolean named = !here.equals(pkg) || splitProcesses();
        // All are known to resolveContentProvider before the first is made: a FileProvider may
        // look itself up in attachInfo, and any onCreate may look up another provider.
        final java.util.Map<String[], android.content.pm.ProviderInfo> infos =
                new java.util.IdentityHashMap<>();
        for (String[] p : providers) {
            final android.content.pm.ProviderInfo info = new android.content.pm.ProviderInfo();
            info.name = p[0];
            info.authority = p[1];
            info.packageName = pkg;
            info.processName = processOf(p[0], pkg);
            info.applicationInfo = base.getApplicationInfo();
            info.metaData = sProviderMeta.get(p[0]);
            info.exported = Boolean.parseBoolean(p[2]);
            info.grantUriPermissions = Boolean.parseBoolean(p[3]);
            info.readPermission = p[4];
            info.writePermission = p[5];
            info.initOrder = Integer.parseInt(p[6]);
            infos.put(p, info);
            if (p[1] == null) continue;
            for (String a : p[1].split(";")) {
                if (!a.isEmpty()) sProviderInfo.putIfAbsent(a, info);
            }
        }
        installGservices(base, pkg, here);
        // The highest initOrder first, those with the same one as the manifest has them, as the
        // package manager lists them for ActivityThread. One may wait for another: Reddit's
        // startup provider did, for a minute, and the app ended.
        providers.sort((a, b) -> Integer.compare(infos.get(b).initOrder, infos.get(a).initOrder));
        for (String[] p : providers) {
            String cls = p[0], auth = p[1];
            final String where = processOf(cls, pkg);
            if (named && !where.equals(here) && !multiprocess.contains(cls)) {
                System.out.println("acl HostBootstrap: ContentProvider " + cls + " runs in "
                        + where + ", not in " + here + "; not installed here");
                if (auth != null && splitProcesses()) {
                    for (String a : auth.split(";")) {
                        if (!a.isEmpty()) sProviderElsewhere.put(a, where);
                    }
                }
                continue;
            }
            try {
                final android.app.AppComponentFactory f = componentFactory(base);
                android.content.ContentProvider cp = f != null
                        ? f.instantiateProvider(SplitLoaders.of(base, cls), cls)
                        : (android.content.ContentProvider) Class.forName(cls, false,
                                SplitLoaders.of(base, cls)).getConstructor().newInstance();
                // The Application, as ActivityThread.installProvider has it: Google Keep's
                // provider takes getContext() for it.
                cp.attachInfo(SplitLoaders.context(base, cls,
                        sApplication != null ? sApplication : base), infos.get(p));
                // android:authorities is a ';'-separated list; register each so the resolver routes.
                if (auth != null) {
                    for (String a : auth.split(";")) {
                        if (a.isEmpty()) continue;
                        sProviderByAuthority.put(a, cp);
                        if (infos.get(p).exported) BinderLink.publishProvider(a);
                    }
                }
                System.out.println("acl HostBootstrap: ContentProvider installed: " + cls
                        + (auth != null ? " (authorities=" + auth + ")" : ""));
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: ContentProvider " + cls
                        + " install failed (" + t + "); continuing");
            }
        }
    }

    private static Object sPermissionChecker;

    /**
     * The PermissionCheckerManager of a device whose permission service grants what it is
     * asked (ADR-3). A provider's transport asks it when another app calls a provider that
     * has a read or write permission, and threw NullPointerException for want of one, back to
     * the caller. Whether that app may use the provider was decided when it was given the
     * transport (providerOpenTo).
     */
    private static synchronized Object permissionChecker(android.content.Context c) {
        if (sPermissionChecker != null) return sPermissionChecker;
        try {
            final Class<?> k = Class.forName("android.permission.PermissionCheckerManager");
            final Object m = allocateHollow(k);
            setField(k, m, "mContext", c);
            setField(k, m, "mPackageManager", c.getPackageManager());
            // Every call answers 0: PERMISSION_GRANTED.
            setField(k, m, "mService", noop(Class.forName("android.permission.IPermissionChecker")));
            sPermissionChecker = m;
        } catch (Throwable t) {
            android.util.Log.w("acl", "permission checker: " + t);
        }
        return sPermissionChecker;
    }

    /**
     * The Gservices provider (GservicesProvider), in Play services' main process when no
     * provider of the app's has the authority; the app's other processes reach it there.
     */
    private static void installGservices(android.content.Context base, String pkg,
            String here) {
        final String a = GservicesProvider.AUTHORITY;
        if (!GservicesProvider.OWNER.equals(pkg) || sProviderInfo.containsKey(a)) return;
        final android.content.pm.ProviderInfo info = new android.content.pm.ProviderInfo();
        info.authority = a;
        info.name = GservicesProvider.class.getName();
        info.packageName = pkg;
        info.processName = pkg;
        info.applicationInfo = base.getApplicationInfo();
        info.exported = true;
        info.readPermission = GservicesProvider.READ_PERMISSION;
        sProviderInfo.put(a, info);
        if (!pkg.equals(here)) {
            if (splitProcesses()) sProviderElsewhere.put(a, pkg);
            return;
        }
        try {
            final GservicesProvider cp = new GservicesProvider();
            cp.attachInfo(base, info);
            sProviderByAuthority.put(a, cp);
            BinderLink.publishProvider(a);
            android.util.Log.i("acl", "provider " + a + ": a4l's, in " + here);
        } catch (RuntimeException e) {
            android.util.Log.w("acl", "provider " + a + ": not installed: " + e);
        }
    }

    // Allocate an instance without running its constructor (no side effects) — for seeding
    // hollow framework singletons a4l doesn't fully stand up.
    static Object allocateHollow(Class<?> c) throws Exception {
        Class<?> u = Class.forName("sun.misc.Unsafe");
        java.lang.reflect.Field tf = u.getDeclaredField("theUnsafe");
        tf.setAccessible(true);
        Object unsafe = tf.get(null);
        return u.getMethod("allocateInstance", Class.class).invoke(unsafe, c);
    }

    // Seed a minimal ActivityThread so Application.getProcessName() (→ ActivityThread.
    // currentProcessName() → mBoundApplication.processName) is non-null — androidx
    // WorkManager requires it. a4l has no real ActivityThread (ADR-2/3); this is a hollow
    // instance (Unsafe-allocated, no ctor) carrying only the process name + appInfo.
    static void seedActivityThread(String pkg) {
        // Process.myProcessName() returns sArgV0, which ActivityThread sets with
        // Process.setArgV0 when it binds the application. It is declared non-null, and
        // Kotlin code that reads it throws on null.
        try {
            java.lang.reflect.Field argv0 = android.os.Process.class.getDeclaredField("sArgV0");
            argv0.setAccessible(true);
            if (argv0.get(null) == null) argv0.set(null, processName(pkg));
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: process name not set: " + t);
        }
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            if (at.getMethod("currentActivityThread").invoke(null) != null) return;
            Object atInst = allocateHollow(at);
            Class<?> abd = Class.forName("android.app.ActivityThread$AppBindData");
            Object abdInst = allocateHollow(abd);
            setField(abd, abdInst, "processName", processName(pkg));
            android.content.pm.ApplicationInfo ai = new android.content.pm.ApplicationInfo();
            ai.packageName = pkg;
            ai.processName = processName(pkg);
            setField(abd, abdInst, "appInfo", ai);
            setField(at, atInst, "mBoundApplication", abdInst);
            // Unsafe.allocateInstance skips field initializers, so ActivityThread's final locks/
            // singletons are null. Seed the ones View/resource code reaches: mCoreSettingsLock
            // (ViewConfiguration.getLongPressTimeout → AppGlobals.getIntCoreSetting synchronizes
            // on it — a null lock is "synchronize on null" and takes down Spinner/ForwardingListener
            // inflation) and mResourcesManager (the real singleton).
            try { setField(at, atInst, "mCoreSettingsLock", new Object()); } catch (Throwable ignored) {}
            try {
                Class<?> rm = Class.forName("android.content.res.ResourcesManager");
                setField(at, atInst, "mResourcesManager", rm.getMethod("getInstance").invoke(null));
            } catch (Throwable ignored) {}
            // Activity.recreate() (AppCompat applyDayNight, etc.) checks
            // Looper.myLooper() == mMainThread.getLooper(), then calls mMainThread.
            // scheduleRelaunchActivity(mToken). Seed the main Looper (getLooper() was null →
            // "Must be called from main thread") and what the relaunch goes through.
            try { setField(at, atInst, "mLooper", android.os.Looper.getMainLooper()); } catch (Throwable ignored) {}
            try {
                ActivityRelaunch.seed(atInst);
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: Activity.recreate() will do nothing: " + t);
            }
            java.lang.reflect.Field s = at.getDeclaredField("sCurrentActivityThread");
            s.setAccessible(true);
            s.set(null, atInst);
            // ActivityThread.main makes this handler, and the framework posts to it from
            // other threads without a look: SharedPreferences.Editor.apply() on a worker
            // thread hands its listeners' notification to it. Null, that apply() threw
            // (Spotify, on a coroutine worker).
            try {
                java.lang.reflect.Field h = at.getDeclaredField("sMainThreadHandler");
                h.setAccessible(true);
                if (h.get(null) == null) {
                    h.set(null, new android.os.Handler(android.os.Looper.getMainLooper()));
                }
            } catch (Throwable ignored) {}
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: seedActivityThread failed: " + t);
        }
    }

    /** Best-effort MIME for an ACL_INTENT_VIEW_FILE path (extension-based); null if unknown. */
    private static String guessViewMime(String path) {
        String p = path.toLowerCase(java.util.Locale.ROOT);
        if (p.endsWith(".epub")) return "application/epub+zip";
        if (p.endsWith(".pdf")) return "application/pdf";
        if (p.endsWith(".txt")) return "text/plain";
        if (p.endsWith(".fb2")) return "application/x-fictionbook+xml";
        if (p.endsWith(".html") || p.endsWith(".htm")) return "text/html";
        return null;
    }

    // Lightweight Activity attach: a real Activity is normally attach()'d by ActivityThread
    // (mActivityInfo, mWindow=PhoneWindow, mApplication, …) before onCreate. We can't stand up
    // ActivityThread, so seed the minimum onCreate/setContentView need via reflection: a
    // default ActivityInfo and a PhoneWindow bound to the context. Returns the Activity so the
    // caller can drive onCreate then read getWindow().getDecorView() as the content view.
    // ── In-process Activity task stack (a4l plays the ActivityManager role; no Binder, ADR-3) ──
    // Android tracks activities in AMS as a token-keyed task; startActivity pushes, finish() pops and
    // resumes the one beneath. a4l already owns both seams (Instrumentation.execStartActivity for the
    // launch, and the IActivityClientController stub for finish), so it maintains the SAME model here:
    // one task (a stack of ActivityRecord), each activity carrying a real Binder token so finish()'s
    // ActivityClient.finishActivity(mToken,...) resolves to its record. This is what makes the toolbar
    // back arrow, the BACK key, and programmatic finish() all navigate back — they converge on finish()
    // -> finishActivity(token). Single-threaded: every activity lifecycle transition, the finish post,
    // and the present loop all run on the main Looper, so no synchronization is needed.
    static final class ActivityRecord {
        final android.app.Activity activity;
        final android.os.IBinder token;
        // The record that startActivityForResult'd us, or null, and its request code, or -1. Both
        // go to an Activity this one starts with FLAG_ACTIVITY_FORWARD_RESULT.
        android.os.IBinder callerToken;
        int requestCode;
        AppServices.Caller caller;  // the same, where it is in another process
        int resultCode = android.app.Activity.RESULT_CANCELED;
        android.content.Intent resultData;
        // Its theme has windowIsTranslucent or windowIsFloating: the Activity under it stays
        // on screen, as ActivityInfo.isTranslucentOrFloating decides on Android.
        final boolean translucent;
        boolean started;  // onStart has been called, and onStop has not been since
        boolean stopped;  // onStop has been called, and onStart has not been since
        boolean resumed;  // onResume has been called, and onPause has not been since
        boolean created = true;  // false while a launch is still inside its onCreate
        ActivityRecord(android.app.Activity a, android.os.IBinder t, android.os.IBinder caller, int rc) {
            activity = a; token = t; callerToken = caller; requestCode = rc;
            translucent = translucentOrFloating(a);
        }
    }

    private static boolean translucentOrFloating(android.app.Activity a) {
        android.content.res.TypedArray t = null;
        try {
            // In ascending order, as obtainStyledAttributes wants its attributes.
            t = a.getTheme().obtainStyledAttributes(new int[] {
                    android.R.attr.windowIsFloating, android.R.attr.windowIsTranslucent});
            return t.getBoolean(0, false) || t.getBoolean(1, false);
        } catch (Throwable e) {
            return false;  // no theme to read: an ordinary, opaque Activity
        } finally {
            if (t != null) t.recycle();
        }
    }
    static final java.util.ArrayDeque<ActivityRecord> sTask = new java.util.ArrayDeque<>();  // head = top
    static final java.util.Map<android.os.IBinder, ActivityRecord> sByToken = new java.util.HashMap<>();
    // Set by execStartActivity just before an internal launch so the record the new activity registers
    // (in attachActivity) can remember who to return a result to. Consumed once, then cleared.
    static android.os.IBinder sPendingCallerToken = null;
    static int sPendingRequestCode = -1;
    // The same for an Activity in another process that waits for the result.
    private static AppServices.Caller sPendingCaller;
    // The record whose result the new Activity gives in its place (FLAG_ACTIVITY_FORWARD_RESULT).
    private static ActivityRecord sPendingForward;

    // The current top-of-stack activity's decor view (null if none). The runtime presents this at
    // nOpen instead of the entry activity's own decor: a launcher/trampoline Activity (e.g. Pandora's
    // LauncherActivity) can synchronously start the real Activity and finish() itself DURING its
    // onCreate — before the presenter opens — so the entry activity is already gone and its decor
    // would show a frozen splash. Presenting the live top shows the real screen.
    // A blank window while no Activity is left and the app runs on.
    private static void showNothing() {
        if (sAppContext == null) return;
        try {
            final android.view.View blank = new android.view.View(sAppContext);
            blank.setBackgroundColor(android.graphics.Color.BLACK);
            PresentDriver.setContentView(blank);
        } catch (Throwable t) {
            System.out.println("acl activity-stack: could not blank the window: " + t);
        }
    }

    // Set when the task emptied and a started Service kept the app running (main thread).
    private static boolean sHeldByService;

    // Whether this process has started an Activity in another of the app's processes.
    private static volatile boolean sStartedElsewhere;

    // Whether this run is a --background one (HostBootstrap.runBackground).
    private static volatile boolean sBackground;

    // Whether the window a --background run has open was asked for by another app (main thread).
    private static boolean sForOtherApp;

    /**
     * Keeps the app running, its task empty, while another of its processes runs one of the
     * Activities this one started there, as Android keeps a process the app has not ended.
     * The app ends once no other process of it is left. Main thread.
     */
    private static void holdForOtherProcesses() {
        showNothing();
        final String self = processName(sAppContext.getPackageName());
        final Thread watch = new Thread(() -> {
            for (;;) {
                try {
                    Thread.sleep(2000);
                } catch (InterruptedException e) {
                    return;
                }
                final Object[] listed = BinderLink.processes();
                boolean others = false;
                for (int i = 0; listed != null && i + 1 < listed.length; i += 2)
                    others |= !self.equals(listed[i]);
                if (!others) {
                    new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                        if (!sTask.isEmpty() || AppServices.anyStarted()) return;
                        System.out.println("acl activity-stack: task empty and no other"
                                + " process of the app -> exit");
                        System.exit(0);
                    });
                    return;
                }
            }
        }, "a4l-hold");
        watch.setDaemon(true);
        watch.start();
    }

    /**
     * An Activity another process of the app, or another app, started here
     * (AppServices.serveStartActivity), {@code from} its package, or null when not known,
     * on the main thread. A run in the background has no window: it opens one, which shows
     * the task's top from then on.
     */
    static void startRoutedActivity(android.content.Intent intent, boolean forOtherApp,
            String from, AppServices.Caller caller) {
        bringToFront();  // an app in the back is shown again for what it is asked to open
        // Before the launch: an Activity that only starts another finishes during it.
        sForOtherApp = forOtherApp || (sForOtherApp && PresentDriver.presenting());
        sPendingCallerToken = null;
        sPendingRequestCode = -1;
        sPendingForward = null;
        sPendingCaller = caller;
        final boolean opens = sBackground && !PresentDriver.presenting();
        if (opens) PresentDriver.windowComing(true);
        final boolean launched = launchInternalActivity(intent, from);
        // No new Activity took it: there is none, or one that was there took the Intent.
        if (caller != null && !caller.taken)
            caller.result(android.app.Activity.RESULT_CANCELED, null);
        sPendingCaller = null;
        if (!launched) {
            android.util.Log.w("acl", "startRoutedActivity: " + intent + " was not launched");
            if (opens) PresentDriver.windowComing(false);
            return;
        }
        if (sBackground && !PresentDriver.presenting())
            PresentDriver.presentFromBackground(sAppContext.getPackageName());
    }

    // A started Service has stopped (AppServices.maybeDestroy, on the main thread). Where only
    // started Services kept the app after its task emptied, and none is left and no Activity
    // came back, the app is done, as the empty task's would have been. A run with no Activity
    // (--service, --background) is not held this way and does not end here.
    static void serviceStopped() {
        if (!sHeldByService || !sTask.isEmpty() || AppServices.anyStarted()) return;
        System.out.println("acl activity-stack: task empty and no started service -> exit");
        System.exit(0);
    }

    public static android.view.View currentTopDecorView() {
        return decorOf(sTask.peek());
    }

    private static android.view.View decorOf(ActivityRecord r) {
        if (r == null || r.activity == null) return null;
        try {
            android.view.Window w = r.activity.getWindow();
            return w != null ? w.getDecorView() : null;
        } catch (Throwable t) { return null; }
    }

    // ── Activities on screen under a translucent one ──────────────────────────────────────────
    // An Activity whose theme is translucent, or floating, does not hide the one under it: a
    // sign-in card over a map, a dialog-themed Activity over a list. On Android the one under
    // it is paused and not stopped, its window stays on screen with any SurfaceView surface it
    // has, and it is resumed with no restart when the one over it finishes. a4l draws every
    // Activity into the one surface, so the windows on screen are drawn bottom one first, each
    // a full traversal (layoutUnderlays, drawUnderlays), and the top one over them.

    // How many Activities are on screen, counted from the top of the task: the top one, and
    // each one that has only translucent ones over it.
    private static int shownCount() {
        int n = 0;
        for (ActivityRecord r : sTask) {  // top first
            n++;
            if (!r.translucent) break;
        }
        return n;
    }

    private static final java.util.List<android.view.View> NO_VIEWS =
            java.util.Collections.emptyList();

    // The windows of the Activities on screen under the top one, bottom one first. Empty
    // unless the top one is translucent, which is nearly always.
    private static java.util.List<android.view.View> decorsUnderTop() {
        final ActivityRecord top = sTask.peek();
        if (top == null || !top.translucent || sTask.size() < 2) return NO_VIEWS;
        final java.util.ArrayList<android.view.View> out = new java.util.ArrayList<>(2);
        for (ActivityRecord r : sTask) {
            if (r == top) continue;
            final android.view.View decor = decorOf(r);
            if (decor != null) out.add(decor);
            if (!r.translucent) break;
        }
        java.util.Collections.reverse(out);
        return out;
    }

    private static boolean onScreen(android.view.View v) {
        final android.view.View root = v.getRootView();
        int left = shownCount();
        for (ActivityRecord r : sTask) {
            if (left-- <= 0) break;
            if (decorOf(r) == root) return true;
        }
        return false;
    }

    // After the task changed: stops each Activity an opaque one now covers, and starts again
    // each one that is back on screen. Resuming the top one is the caller's.
    private static void syncShown() {
        final int shown = shownCount();
        int i = 0;
        // A copy: an Activity may start or finish another from the callback.
        for (ActivityRecord r : new java.util.ArrayList<ActivityRecord>(sTask)) {
            final boolean visible = i++ < shown;
            if (!sByToken.containsKey(r.token)) continue;
            if (!visible) {
                stop(r);
            } else if (r.stopped) {
                r.stopped = false;
                safeLifecycle(r.activity, "onRestart");
                safeLifecycle(r.activity, "onStart");
            }
        }
    }

    // The windows under the top one that layoutUnderlays laid out for this frame and whose
    // draw no pre-draw listener cancelled, bottom one first. Main thread.
    private static java.util.List<android.view.View> sUnderlays = NO_VIEWS;
    private static int sUnderlayFailures;

    /**
     * Lays out the window of each Activity on screen under the top one, at the size of the
     * screen, and runs its tree observer, as the present loop does for the top one. Returns
     * whether there are any to draw. Called by the present loop once a frame.
     */
    public static boolean layoutUnderlays(int w, int h) {
        final java.util.List<android.view.View> under = decorsUnderTop();
        if (under.isEmpty()) {
            sUnderlays = NO_VIEWS;
            return false;
        }
        final java.util.ArrayList<android.view.View> drawn =
                new java.util.ArrayList<>(under.size());
        final int wspec = android.view.View.MeasureSpec.makeMeasureSpec(
                w, android.view.View.MeasureSpec.EXACTLY);
        final int hspec = android.view.View.MeasureSpec.makeMeasureSpec(
                h, android.view.View.MeasureSpec.EXACTLY);
        for (android.view.View decor : under) {
            try {
                // One the app covered before its first frame has not been attached yet.
                if (!decor.isAttachedToWindow()) attachDecorToWindow(decor);
                final boolean didLayout = decor.isLayoutRequested();
                decor.measure(wspec, hspec);
                layoutBegins(decor);
                try {
                    decor.layout(0, 0, decor.getMeasuredWidth(), decor.getMeasuredHeight());
                } finally {
                    layoutEnds(decor);
                }
                if (!dispatchTreeObserver(decor, didLayout)) drawn.add(decor);
            } catch (Throwable t) {
                if (sUnderlayFailures++ < 3) {
                    System.err.println("acl HostBootstrap: layoutUnderlays: " + t);
                    t.printStackTrace();
                }
            }
        }
        sUnderlays = drawn;
        return true;
    }

    /**
     * Draws the windows layoutUnderlays laid out, bottom one first, then the dim the top
     * window asks for behind itself (FLAG_DIM_BEHIND). The present loop draws the top one
     * over them.
     */
    public static void drawUnderlays(android.graphics.Canvas canvas) {
        if (canvas == null) return;
        try {
            for (android.view.View decor : sUnderlays) decor.draw(canvas);
            final ActivityRecord top = sTask.peek();
            final android.view.Window w = top != null ? top.activity.getWindow() : null;
            final android.view.WindowManager.LayoutParams lp = w != null ? w.getAttributes() : null;
            if (lp != null
                    && (lp.flags & android.view.WindowManager.LayoutParams.FLAG_DIM_BEHIND) != 0) {
                final int a = (int) (Math.max(0f, Math.min(1f, lp.dimAmount)) * 255f);
                if (a > 0) canvas.drawColor(a << 24);
            }
        } catch (Throwable t) {
            if (sUnderlayFailures++ < 3) {
                System.err.println("acl HostBootstrap: drawUnderlays: " + t);
                t.printStackTrace();
            }
        }
    }

    // How many more frames surfaces may wait for the layout after a resize. Main thread.
    private static int sSizeFrames;

    /**
     * Before a frame: gives the SurfaceView on screen its surface and the TextureViews
     * theirs, in the top Activity's window and in each one on screen under it. There is one
     * plane: it goes to the SurfaceView nearest the top that can take it.
     */
    static void prepareWindows(android.view.View top) {
        if (sTopDecor == null || sTopDecor.get() != top) {
            sTopDecor = new java.lang.ref.WeakReference<>(top);
        }
        releaseHiddenViews();
        // The window has a new size and its views are not laid out to it yet: a surface made
        // or resized now would have the old size, and another right after. An app that takes
        // a surface's change for the end of a configuration change (SketchBook) waited for
        // good on a second one. Not longer than a few frames: an app may ask for a layout
        // on every one.
        if (sSizeFrames > 0 && top.isLayoutRequested()) {
            sSizeFrames--;
            return;
        }
        sSizeFrames = 0;
        boolean surfaced = maybeInjectVideoSurface(top);
        maybeLogVideoPlayer(top);
        if (surfaced) prepareInTree(top);
        prepareTextureViews(top);
        final java.util.List<android.view.View> under = decorsUnderTop();
        for (int i = under.size() - 1; i >= 0; i--) {
            final android.view.View decor = under.get(i);
            if (!surfaced) surfaced = maybeInjectVideoSurface(decor);
            if (surfaced) prepareInTree(decor);
            prepareTextureViews(decor);
        }
    }

    // Give an activity a real token and push it as the task's new top. Called from attachActivity, so
    // BOTH the jvm_vm-launched ROOT (via attachActivityContext) and internal startActivity launches are
    // adopted uniformly — the first push is the root (finishing it ends the task -> process exit).
    private static void registerActivity(android.app.Activity a) {
        try {
            final ActivityRecord old = sRelaunched;
            sRelaunched = null;
            // One made again by recreate() has the token of the one it replaces: a result it
            // waits for still finds it.
            android.os.IBinder token = old != null ? old.token : new android.os.Binder();
            setField(android.app.Activity.class, a, "mToken", token);
            if (old != null) {
                final ActivityRecord rec =
                        new ActivityRecord(a, token, old.callerToken, old.requestCode);
                rec.caller = old.caller;
                rec.resultCode = old.resultCode;
                rec.resultData = old.resultData;
                final java.util.List<ActivityRecord> task =
                        new java.util.ArrayList<ActivityRecord>(sTask);
                task.set(task.indexOf(old), rec);
                sTask.clear();
                sTask.addAll(task);
                sByToken.put(token, rec);
                ActivityRelaunch.add(token, a);
                if (sTask.peek() == rec) {
                    applyOrientation(token, a);
                    followSystemBars(a);
                }
                seedBackFallback(a);
                return;
            }
            final android.os.IBinder caller = sPendingCallerToken;
            final int rc = sPendingRequestCode;
            sPendingCallerToken = null; sPendingRequestCode = -1;
            ActivityRecord rec = new ActivityRecord(a, token, caller, rc);
            rec.caller = sPendingCaller;
            sPendingCaller = null;
            if (rec.caller != null) rec.caller.taken = true;
            final ActivityRecord forward = sPendingForward;
            sPendingForward = null;
            if (forward != null && rc < 0) {
                rec.callerToken = forward.callerToken;
                rec.requestCode = forward.requestCode;
                rec.caller = forward.caller;
                forward.callerToken = null;
                forward.requestCode = -1;
                forward.caller = null;
            }
            sTask.push(rec);
            sByToken.put(token, rec);
            ActivityRelaunch.add(token, a);
            applyOrientation(token, a);
            followSystemBars(a);
            seedBackFallback(a);  // so onBackPressed()/the Up arrow finish when the app doesn't handle back
            System.out.println("acl activity-stack: pushed " + a.getClass().getName()
                    + " (depth=" + sTask.size() + (rc >= 0 ? ", forResult rc=" + rc : "") + ")");
        } catch (Throwable t) {
            System.err.println("acl activity-stack: register failed: " + t);
        }
    }

    private static void forget(android.os.IBinder token) {
        sByToken.remove(token);
        ActivityRelaunch.remove(token);
    }

    // The name each Activity was asked for by. The app's AppComponentFactory may make one of
    // another class for it: Messenger's makes its splash screen for the main one, which then
    // calls recreate() to get the real one.
    private static final java.util.Map<android.app.Activity, String> sAskedFor =
            new java.util.WeakHashMap<android.app.Activity, String>();

    private static android.app.Activity askedFor(android.app.Activity a, String name) {
        if (a != null) sAskedFor.put(a, name);
        return a;
    }
    static String nameOf(android.app.Activity a) {
        final String name = sAskedFor.get(a);
        return name != null ? name : a.getClass().getName();
    }

    // The record recreate() replaces, while the new Activity is attached, and the state it is
    // created with. Main thread.
    private static ActivityRecord sRelaunched;
    private static android.os.Bundle sRelaunchState;
    // The last relaunches, by time: see relaunch.
    private static final java.util.ArrayDeque<Long> sRelaunches = new java.util.ArrayDeque<>();
    private static final int RELAUNCHES = 8;
    private static final long RELAUNCHES_MS = 10000;

    /**
     * Activity.recreate(): the Activity is stopped, saved and destroyed, and a new one made in
     * its place with what it saved, as ActivityThread.handleRelaunchActivity does. It ends in
     * the state the old one was in. Main thread.
     */
    static void relaunch(android.os.IBinder token) {
        final ActivityRecord old = sByToken.get(token);
        if (old == null || !old.created || old.activity.isFinishing()
                || sDestroyed.contains(old.activity)) return;
        final android.app.Activity was = old.activity;
        final String name = nameOf(was);
        if (PresentDriver.glWindow()) {
            android.util.Log.w("acl", "recreate: " + name + " has the whole window; left as it is");
            return;
        }
        // An app that asks again each time, for a configuration it does not get, would do
        // nothing else.
        final long now = android.os.SystemClock.uptimeMillis();
        while (!sRelaunches.isEmpty() && now - sRelaunches.peekFirst() > RELAUNCHES_MS)
            sRelaunches.pollFirst();
        if (sRelaunches.size() >= RELAUNCHES) {
            android.util.Log.w("acl", "recreate: " + name + " asks without end; left as it is");
            return;
        }
        sRelaunches.addLast(now);
        final boolean top = sTask.peek() == old;
        final boolean resumed = old.resumed;
        final boolean started = old.started;
        final android.os.Bundle state = new android.os.Bundle();
        Object kept = null;
        try {
            setField(android.app.Activity.class, was, "mChangingConfigurations", true);
        } catch (Exception e) {
            android.util.Log.w("acl", "recreate: " + name + ": " + e);
        }
        pause(old);
        // Saved after onStop from Android 9 on, before it for an app made for an older one.
        final boolean before = sAppContext.getApplicationInfo().targetSdkVersion
                < android.os.Build.VERSION_CODES.P;
        if (before) saveState(was, state);
        stop(old);
        if (!before) saveState(was, state);
        try {
            kept = callActivity(was, "retainNonConfigurationInstances", null, null);
        } catch (Exception e) {
            android.util.Log.w("acl", "recreate: " + name + " keeps nothing: " + causeOf(e));
        }
        safeLifecycle(was, "onDestroy");
        final android.content.Intent intent = was.getIntent();
        ActivityRecord rec = null;
        try {
            final android.app.Activity a = instantiateActivity(name, intent);
            state.setClassLoader(a.getClass().getClassLoader());
            sRelaunched = old;
            attachActivityContext(a, sAppContext, was.getApplication());
            rec = sByToken.get(token);
            if (rec == null || rec.activity != a) throw new IllegalStateException("not attached");
            rec.created = false;
            setField(android.app.Activity.class, a, "mIntent", intent);
            setField(android.app.Activity.class, a, "mReferrer",
                    getField(android.app.Activity.class, was, "mReferrer"));
            setField(android.app.Activity.class, a, "mLastNonConfigurationInstances", kept);
            sRelaunchState = state;
            try {
                invokeActivityLifecycle(a, "onCreate", android.os.Bundle.class, state);
            } finally {
                sRelaunchState = null;
            }
            if (!sTask.contains(rec)) return;  // cleared by what it started
            rec.created = true;
            if (a.isFinishing()) {
                finishRecord(rec);
                return;
            }
            invokeActivityLifecycle(a, "onStart", null, null);
            if (!sTask.contains(rec)) return;
            callActivity(a, "performRestoreInstanceState", android.os.Bundle.class, state);
            invokeActivityLifecycle(a, "onPostCreate", android.os.Bundle.class, state);
            if (!sTask.contains(rec) || a.isFinishing()) return;
            // What it started from there is over it, and it was covered by that.
            final boolean still = !top || sTask.peek() == rec;
            if (resumed && still) {
                invokeActivityLifecycle(a, "onResume", null, null);
                if (!sTask.contains(rec) || a.isFinishing()) return;
                ensureResumed(a);
            } else if (!started) {
                stop(rec);
            }
            setField(android.app.Activity.class, a, "mLastNonConfigurationInstances", null);
            final android.view.View decor = decorOf(rec);
            if (decor != null) attachDecorToWindow(decor);
            final android.view.View shown = decorOf(sTask.peek());
            if (shown != null && (started || top)) PresentDriver.setContentView(shown);
            android.util.Log.i("acl", "recreate: " + name + " made again"
                    + (a.getClass() == was.getClass() ? "" : ", as " + a.getClass().getName()));
        } catch (Throwable t) {
            sRelaunched = null;
            final Throwable cause = causeOf(t);
            android.util.Log.e("acl", "recreate: " + name + " could not be made again", cause);
            // The old one is destroyed, so there is nothing to go back to.
            finishRecord(rec != null ? rec : old);
        }
    }

    private static Throwable causeOf(Throwable t) {
        return t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null
                ? t.getCause() : t;
    }

    private static void saveState(android.app.Activity a, android.os.Bundle state) {
        try {
            callActivity(a, "performSaveInstanceState", android.os.Bundle.class, state);
        } catch (Exception e) {
            android.util.Log.w("acl", "recreate: " + nameOf(a) + " saved nothing: " + causeOf(e));
        }
    }

    // A method of Activity's own that the ActivityThread calls.
    private static Object callActivity(android.app.Activity a, String method, Class<?> type,
            Object arg) throws Exception {
        final java.lang.reflect.Method m = type == null
                ? android.app.Activity.class.getDeclaredMethod(method)
                : android.app.Activity.class.getDeclaredMethod(method, type);
        m.setAccessible(true);
        return type == null ? m.invoke(a) : m.invoke(a, arg);
    }

    // Provide the platform's "finish on unhandled back" default to a ComponentActivity's
    // OnBackPressedDispatcher. On API 33+androidx, onBackPressed() (called by app code — e.g. a
    // toolbar Up arrow wired to onBackPressed(), or a plain back) no longer finishes on its own; the
    // default moved to the OnBackInvokedDispatcher, which a4l doesn't drive. So a4l seeds the
    // dispatcher's fallback Runnable to finish() the activity (-> finishActivityByToken -> pop). Field
    // is mFallbackOnBackPressed in AOSP; obfuscated apps rename it, so fall back to the sole
    // Runnable-typed field. Best-effort (plain Activities finish natively; non-androidx apps skip this).
    private static void seedBackFallback(android.app.Activity a) {
        try {
            Object d = a.getClass().getMethod("getOnBackPressedDispatcher").invoke(a);
            if (d == null) return;
            final Runnable finish = () -> {
                System.out.println("acl activity-stack: back fallback -> finish " + a.getClass().getName());
                try { a.finish(); } catch (Throwable ignored) {}
            };
            java.lang.reflect.Field target = null;
            for (Class<?> k = d.getClass(); k != null && target == null; k = k.getSuperclass())
                for (java.lang.reflect.Field f : k.getDeclaredFields())
                    if ("mFallbackOnBackPressed".equals(f.getName())) { target = f; break; }
            if (target == null)
                for (Class<?> k = d.getClass(); k != null && target == null; k = k.getSuperclass())
                    for (java.lang.reflect.Field f : k.getDeclaredFields())
                        if (Runnable.class.equals(f.getType())) { target = f; break; }
            if (target != null) { target.setAccessible(true); target.set(d, finish); }
        } catch (Throwable ignored) {}
    }

    // Best-effort call of a no-arg Activity lifecycle method (onPause/onStop/onDestroy/onRestart/…).
    private static void safeLifecycle(android.app.Activity a, String name) {
        try { invokeActivityLifecycle(a, name, null, null); }
        catch (Throwable t) { System.err.println("acl activity-stack: " + name + " failed: " + t); }
    }
    // onPause for an Activity that is resumed, and onStop for one that is started: each
    // once, and neither for one that has not got that far. An Activity that finishes from
    // under another one was paused and stopped when that one covered it, and gets onDestroy
    // and no more, as on Android. One that starts another from inside its own onCreate is
    // covered before it has been started, and has nothing to be stopped from. An app counts
    // its started and resumed Activities by these calls (androidx's ProcessLifecycleOwner
    // does), and an onPause or onStop too many takes the count below what is on screen: the
    // app then believes it is in the background.
    private static void pause(ActivityRecord r) {
        if (!r.resumed) return;
        safeLifecycle(r.activity, "onPause");
        r.resumed = false;  // even where onPause threw
    }
    // Android's permission dialog is an Activity of its own: the one under it is paused, and
    // resumed after the answer, and an app may look at its permissions again in onResume. One
    // that did not ask itself (HostPermissions.askAtStart) has no other way to hear of the
    // answer. a4l's dialog is the desktop's, so the two calls are made when the user has
    // allowed something. Not for a no: an app that asks in each onResume would ask without
    // end where there is no dialog to show.
    // The Activity on top, if it is {@code a} or that is null, paused; null if there is none.
    private static ActivityRecord pauseTop(android.app.Activity a) {
        final ActivityRecord top = sTask.peek();
        if (top == null || !top.resumed || (a != null && top.activity != a)) return null;
        pause(top);
        return top;
    }
    /** Whether an Activity of the app is resumed. Main thread. */
    static boolean onScreen() {
        final ActivityRecord top = sTask.peek();
        return top != null && top.resumed;
    }
    // Unless the answer had the app finish it or start another one over it.
    private static void resumeTop(ActivityRecord r) {
        if (r == null || r.resumed || sTask.peek() != r || r.activity.isFinishing()) return;
        safeLifecycle(r.activity, "onResume");
        ensureResumed(r.activity);
    }
    /** The uid of an app a4l runs, this one or another; -1 for any other name. */
    static int uidOfPackage(String pkg) {
        if (sAppContext == null || pkg == null) return -1;
        if (pkg.equals(sAppContext.getPackageName())) return android.os.Process.myUid();
        try {
            return sAppContext.getPackageManager().getApplicationInfo(pkg, 0).uid;
        } catch (Throwable t) {
            return -1;  // not installed
        }
    }
    /** The app's permissions have changed, and not by its own request. Any thread. */
    static void permissionsChanged() {
        new android.os.Handler(android.os.Looper.getMainLooper())
                .post(() -> resumeTop(pauseTop(null)));
    }
    /**
     * The app's settings page opens over it. On Android that page covers the app: the Activity
     * under it is paused and stopped until the user is back (settingsPageClosed). Maps finds a
     * permission given there only when it has been in the background. Any thread.
     */
    static void settingsPageOpened() {
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            final ActivityRecord top = pauseTop(null);
            if (top != null) stop(top);
        });
    }
    /**
     * The user is back: started, {@code back} run, and resumed, on the main thread. As on
     * Android, a result for startActivityForResult comes between onStart and onResume, so
     * an app that reads the new answers in onResume has its result by then. Any thread.
     */
    static void settingsPageClosed(Runnable back) {
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            syncShown();
            try {
                back.run();
            } catch (Throwable t) {
                System.err.println("acl activity-stack: the settings page's result failed: " + t);
            }
            resumeTop(sTask.peek());
        });
    }
    /**
     * Activity.moveTaskToBack: the app steps aside, as a game does on Back at its first
     * screen. Returns whether it will be done. Any thread.
     */
    static boolean moveTaskToBack() {
        if (!BinderLink.hasBroker()) {
            android.util.Log.i("acl", "moveTaskToBack: not done; no broker runs to bring the"
                    + " app back");
            return false;
        }
        new android.os.Handler(android.os.Looper.getMainLooper())
                .post(() -> stepAside("moveTaskToBack"));
        return true;
    }

    /**
     * Whether the app can step aside and be brought back: it has a window on the screen,
     * and a broker runs that its launcher entry asks for it. Main thread.
     */
    public static boolean canStepAside() {
        return BinderLink.hasBroker() && PresentDriver.canHide() && sTask.peek() != null;
    }

    /**
     * The home action (a swipe up from the bottom edge): the app steps aside, whatever it
     * would do with a key. An app that takes Back itself, a game at its first screen, could
     * otherwise not be left. Main thread.
     */
    public static void goHome() {
        if (!canStepAside()) return;
        new android.os.Handler(android.os.Looper.getMainLooper())
                .post(() -> stepAside("the home gesture"));
    }

    // As on Android when an app goes to the back: its Activities are paused and stopped,
    // the surface it draws to goes, and it runs on; its window is taken off the screen.
    // The launcher entry brings it back (bringToFront). Main thread.
    private static void stepAside(String why) {
        final ActivityRecord top = sTask.peek();
        if (top == null || PresentDriver.hidden()) return;
        final boolean gl = PresentDriver.glWindow();
        pause(top);
        for (ActivityRecord r : new java.util.ArrayList<ActivityRecord>(sTask)) {
            if (sByToken.containsKey(r.token)) stop(r);
        }
        if (gl) {
            releaseGlSurface(decorOf(top));
        } else {
            releaseVideoSurface();
            releaseGlPlane();
            releaseAllInTree();
        }
        if (PresentDriver.hideWindow()) {
            android.util.Log.i("acl", why + ": the window is off the screen; the app runs on");
            return;
        }
        android.util.Log.w("acl", why + ": the window cannot be taken off the screen here;"
                + " the app stays");
        shownAgain(gl);
    }

    /**
     * The app is asked for again while it is in the back: its window is put back and its
     * Activities are started and resumed. Returns whether it was in the back. Main thread.
     */
    static boolean bringToFront() {
        if (!PresentDriver.hidden()) return false;
        final boolean gl = PresentDriver.glWindow();
        if (!PresentDriver.showWindow())
            android.util.Log.w("acl", "bringToFront: the window did not come back at once");
        android.util.Log.i("acl", "bringToFront: the window is back on the screen");
        shownAgain(gl);
        return true;
    }

    // Started and resumed again, and the GL view given its surface back.
    private static void shownAgain(boolean gl) {
        syncShown();
        final ActivityRecord top = sTask.peek();
        resumeTop(top);
        if (gl && top != null && sGlSurfaceW > 0)
            injectGlSurface(decorOf(top), sGlSurfaceW, sGlSurfaceH);
    }

    private static void stop(ActivityRecord r) {
        if (!r.started) return;
        safeLifecycle(r.activity, "onStop");
        r.started = false;  // even where onStop threw
        r.stopped = true;
    }
    private static ActivityRecord recordOf(Object activity) {
        for (ActivityRecord r : sByToken.values()) if (r.activity == activity) return r;
        return null;
    }
    // Gives the result to the Activity in another process that waits for it, if there is one.
    private static void resultElsewhere(ActivityRecord r) {
        final AppServices.Caller caller = r.caller;
        r.caller = null;
        if (caller != null) caller.result(r.resultCode, r.resultData);
    }
    // The result of an Activity another process ran (AppServices.ResultTo). Main thread.
    static void resultFromElsewhere(android.os.IBinder token, int requestCode, int resultCode,
                                    android.content.Intent data) {
        final ActivityRecord r = sByToken.get(token);
        if (r == null) return;  // finished meanwhile
        if (data != null) data.setExtrasClassLoader(sAppContext.getClassLoader());
        deliverActivityResult(r.activity, requestCode, resultCode, data);
    }
    // The Activity of this process that waits for a result from one in another, or null.
    private static AppServices.Caller callerFor(android.os.IBinder token, int requestCode) {
        final ActivityRecord r = token == null || requestCode < 0 ? null : sByToken.get(token);
        return r == null ? null : new AppServices.Caller(
                new AppServices.ResultTo(token, requestCode), sAppContext.getPackageName(),
                r.activity.getClass().getName());
    }
    // Activity.getCallingActivity: the Activity that waits for this one's result, or null.
    private static android.content.ComponentName callingActivity(android.os.IBinder token) {
        final ActivityRecord r = token == null ? null : sByToken.get(token);
        if (r == null) return null;
        if (r.caller != null) return r.caller.pkg == null || r.caller.cls == null ? null
                : new android.content.ComponentName(r.caller.pkg, r.caller.cls);
        final ActivityRecord by = r.requestCode < 0 ? null : sByToken.get(r.callerToken);
        return by == null ? null : new android.content.ComponentName(
                sAppContext.getPackageName(), by.activity.getClass().getName());
    }
    // Deliver a for-result callback to the caller being returned to (Activity.onActivityResult is protected).
    private static void deliverActivityResult(android.app.Activity a, int requestCode, int resultCode,
                                              android.content.Intent data) {
        try {
            java.lang.reflect.Method m = android.app.Activity.class.getDeclaredMethod(
                    "onActivityResult", int.class, int.class, android.content.Intent.class);
            m.setAccessible(true);
            m.invoke(a, requestCode, resultCode, data);
        } catch (Throwable t) {
            final Throwable cause = t instanceof java.lang.reflect.InvocationTargetException
                    && t.getCause() != null ? t.getCause() : t;
            android.util.Log.w("acl", "activity-stack: " + a.getClass().getName()
                    + ".onActivityResult failed", cause);
        }
    }

    // The real finish() seam: ActivityClient.finishActivity(token,…) routes here (see makeActivityTask
    // Handler). Deferred to the next main-loop tick because finish() is still unwinding when it calls in
    // (matching Android's async finish) — running the teardown inline would re-enter a half-finished
    // activity. Records the result first so the caller sees it on the way back.
    static boolean finishActivityByToken(android.os.IBinder token, int resultCode,
                                         android.content.Intent resultData) {
        System.out.println("acl activity-stack: finishActivity(token) -> "
                + (token != null && sByToken.get(token) != null
                        ? sByToken.get(token).activity.getClass().getName() : "UNKNOWN/null token"));
        // ACL_TRACE_FINISH: who called finish(). The call arrives on the caller's own stack.
        if (System.getenv("ACL_TRACE_FINISH") != null)
            new Throwable("acl activity-stack: finish() called from").printStackTrace();
        final ActivityRecord rec = token != null ? sByToken.get(token) : null;
        if (rec == null) return false;
        rec.resultCode = resultCode;
        rec.resultData = resultData;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> finishRecord(rec));
        return true;
    }
    /**
     * ACL_INPUT_DIAG: the views the current gesture is going to, outermost first, read from each
     * ViewGroup's touch target after the DOWN was dispatched. Names the view that took a click
     * when nothing visible reacts.
     */
    public static String touchTargetChain(android.view.View root) {
        StringBuilder sb = new StringBuilder();
        try {
            java.lang.reflect.Field first =
                    android.view.ViewGroup.class.getDeclaredField("mFirstTouchTarget");
            first.setAccessible(true);
            android.view.View v = root;
            for (int depth = 0; v != null && depth < 64; depth++) {
                if (sb.length() > 0) sb.append(" > ");
                sb.append(v.getClass().getSimpleName());
                if (v.getId() != android.view.View.NO_ID) {
                    try {
                        sb.append('#').append(v.getResources().getResourceEntryName(v.getId()));
                    } catch (Throwable ignored) {}
                }
                sb.append('[').append(v.getWidth()).append('x').append(v.getHeight()).append(']');
                if (!(v instanceof android.view.ViewGroup)) break;
                Object target = first.get(v);
                if (target == null) break;
                java.lang.reflect.Field child = target.getClass().getDeclaredField("child");
                child.setAccessible(true);
                v = (android.view.View) child.get(target);
            }
        } catch (Throwable t) {
            sb.append(" (").append(t).append(')');
        }
        return sb.toString();
    }

    /**
     * Runs the back callback on top of the Activity's window: the one of the highest
     * priority, and of those the one registered last. False when the window has none, which
     * is an app that did not ask for back callbacks. There is no ViewRootImpl to take them, so
     * the window's dispatcher keeps what was registered (ProxyOnBackInvokedDispatcher).
     */
    @SuppressWarnings("unchecked")
    private static boolean backCallback(android.app.Activity a) {
        final android.window.OnBackInvokedCallback top;
        try {
            final Object dispatcher = a.getWindow().getOnBackInvokedDispatcher();
            final java.util.List<android.util.Pair<android.window.OnBackInvokedCallback, Integer>>
                    callbacks = (java.util.List<android.util.Pair<
                            android.window.OnBackInvokedCallback, Integer>>)
                            getField(dispatcher.getClass(), dispatcher, "mCallbacks");
            android.util.Pair<android.window.OnBackInvokedCallback, Integer> best = null;
            synchronized (getField(dispatcher.getClass(), dispatcher, "mLock")) {
                for (android.util.Pair<android.window.OnBackInvokedCallback, Integer> c
                        : new java.util.ArrayList<>(callbacks)) {
                    if (best == null || c.second >= best.second) best = c;
                }
            }
            if (best == null) return false;
            top = best.first;
        } catch (Throwable t) {
            return false;  // not a PhoneWindow's dispatcher: the key, then
        }
        top.onBackInvoked();
        return true;
    }

    // Whether an app's class, not the framework's or androidx's, defines onBackPressed.
    private static boolean overridesOnBackPressed(Class<?> c) {
        for (; c != null && c != android.app.Activity.class; c = c.getSuperclass()) {
            final String n = c.getName();
            if (n.startsWith("android.") || n.startsWith("androidx.")) continue;
            try {
                c.getDeclaredMethod("onBackPressed");
                return true;
            } catch (NoSuchMethodException | LinkageError ignored) {
                // not this one
            }
        }
        return false;
    }

    /**
     * Gives Back to the Activity as a key, as Android does before anything else, and says
     * whether the app took it. A game takes it: GameActivity hands every key to its native
     * code, and Unity and Cocos do the same, to ask "quit?" or to close a menu. a4l finished
     * the Activity instead, and a game that was then shown again started a second Activity
     * its native code could not serve, the main thread waiting in onStart for ever.
     *
     * An Activity that does not override the key gets Activity.onKeyDown, which only starts
     * tracking the key for its onKeyUp: that is the system's own handling, done by the
     * caller, and the key is dropped here with no up.
     */
    private static boolean backKeyTaken(android.app.Activity a) {
        final android.view.View decor = decorOf(sTask.peek());
        final android.view.KeyEvent.DispatcherState state =
                decor == null ? null : decor.getKeyDispatcherState();
        if (state == null) return false;  // no window yet: nothing of the app's could take it
        final long now = android.os.SystemClock.uptimeMillis();
        final android.view.KeyEvent down = new android.view.KeyEvent(now, now,
                android.view.KeyEvent.ACTION_DOWN, android.view.KeyEvent.KEYCODE_BACK, 0, 0,
                android.view.KeyCharacterMap.VIRTUAL_KEYBOARD, 0,
                android.view.KeyEvent.FLAG_FROM_SYSTEM | android.view.KeyEvent.FLAG_VIRTUAL_HARD_KEY,
                android.view.InputDevice.SOURCE_KEYBOARD);
        final boolean taken = a.dispatchKeyEvent(down);
        if (state.isTracking(down)) {
            state.reset();
            return false;
        }
        if (!taken) return false;
        // Finished by the app in its own handling: the up has no Activity to go to.
        if (sTask.peek() == null || sTask.peek().activity != a) return true;
        a.dispatchKeyEvent(android.view.KeyEvent.changeAction(down,
                android.view.KeyEvent.ACTION_UP));
        return true;
    }

    // The system's BACK action. A real ViewRootImpl routes the BACK key to the top window's back
    // handling; a4l owns that system side, so it invokes the top activity's onBackPressed() — which
    // consults the OnBackPressedDispatcher (app interception: closing a drawer/sheet, WebView history,
    // a registered callback) and otherwise falls through to finish(), popping the task stack via
    // finishActivityByToken. This is why it is invoked here rather than reconstructed from raw-key
    // onKeyUp tracking, which a4l's direct (no-ViewRootImpl-input-stage) dispatch doesn't carry. Posted
    // to the main Looper because the caller is mid key-dispatch and onBackPressed may finish+re-present.
    public static void dispatchBack() {
        final ActivityRecord top = sTask.peek();
        if (top == null) return;
        final android.app.Activity a = top.activity;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            try {
                if (backToKeyWindow()) return;
                // An app that asked for back callbacks (enableOnBackInvokedCallback) gets
                // the one on top, as from Android 13: its own, androidx's when one of its
                // callbacks is on, or the Activity's, which finishes it. It gets no key.
                if (backCallback(a)) return;
                if (backKeyTaken(a)) return;
                // Mirror the platform's decision: if the app has an enabled OnBackPressedCallback (a
                // drawer/bottom-sheet/WebView-history handler), dispatch to it via onBackPressed();
                // otherwise the SYSTEM finishes the top activity. On API 33 + androidx, an unhandled
                // onBackPressed() no longer finishes on its own (the legacy fallback is gone in favor of
                // the OnBackInvokedDispatcher a4l doesn't drive), so a4l must finish() here — which pops
                // the task stack via ActivityClient.finishActivity(mToken) -> finishActivityByToken.
                boolean appHandles = false;
                try {
                    Object d = a.getClass().getMethod("getOnBackPressedDispatcher").invoke(a);
                    if (d != null)
                        appHandles = Boolean.TRUE.equals(
                                d.getClass().getMethod("hasEnabledCallbacks").invoke(d));
                } catch (Throwable ignored) {}
                // An Activity's own onBackPressed is the app's handling as well: "press again
                // to leave", or a game's menu. It was passed over, and the Activity finished.
                if (!appHandles) appHandles = overridesOnBackPressed(a.getClass());
                if (appHandles) a.onBackPressed();  // app intercepts back
                else a.finish();                    // system default: finish -> pop
            } catch (Throwable t) {
                System.err.println("acl activity-stack: dispatchBack failed: " + t);
            }
        });
    }

    // Tear down a finishing activity and, if it was the visible top, resume + re-present the one beneath.
    // Bring a previously-shown decor back to the foreground. Swapping s->view alone is not enough:
    // the present loop (nTraverse) re-runs measure/layout/draw every frame, but draw replays each
    // view's CACHED RenderNode display list, and a4l's default present path relies on those cached
    // lists rather than re-recording every frame. A decor that was backgrounded while another activity
    // ran comes back with a fully measured/laid-out tree but STALE display lists for its content (only
    // the chrome, which the restore's forceLayout touches, repaints) — so the content area draws
    // nothing and, on a live compositor, the previous activity's frame bleeds through it, reading as a
    // "page overlay". View.invalidate() does not help: a4l's re-owned RenderNode replay only re-records
    // a node when its parent re-records (stock hwui semantics), and a cached parent never re-traverses
    // its children. So drive a4l's force-record for a short pulse of frames — the whole tree re-records
    // top-down once, refreshing the restored content — then the cheap cache path resumes.
    private static final int RESTORE_RECORD_FRAMES = 4;
    private static void restoreDecor(android.view.View decor) {
        PresentDriver.setContentView(decor);
        clearOverlays(decor);   // drop any GhostView left by an unfinished shared-element transition
        forceFullRelayout(decor);
        decor.requestLayout();
        PresentDriver.pulseForceRecord(RESTORE_RECORD_FRAMES);
    }

    // Clear leftover ViewOverlay content across the restored tree. A shared-element activity
    // transition (F-Droid list<->detail app icon) parks a GhostView in the decor's overlay; a4l has no
    // transition coordinator to end the transition, so on a pop the ghost stays and draws on top of the
    // restored content (a stray icon floating over the list). Nothing legitimate lives in an overlay
    // right after a restore, so clearing them removes the abandoned ghost without side effects.
    private static java.lang.reflect.Field sViewOverlayField;
    private static void clearOverlays(android.view.View v) {
        if (v == null) return;
        try {
            if (sViewOverlayField == null) {
                sViewOverlayField = android.view.View.class.getDeclaredField("mOverlay");
                sViewOverlayField.setAccessible(true);
            }
            Object overlay = sViewOverlayField.get(v);
            if (overlay instanceof android.view.ViewOverlay) ((android.view.ViewOverlay) overlay).clear();
        } catch (Throwable ignored) {}
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup vg = (android.view.ViewGroup) v;
            for (int i = 0, n = vg.getChildCount(); i < n; i++) clearOverlays(vg.getChildAt(i));
        }
    }

    private static void forceFullRelayout(android.view.View v) {
        if (v == null) return;
        v.forceLayout();
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0, n = g.getChildCount(); i < n; i++) forceFullRelayout(g.getChildAt(i));
        }
    }

    // How long the app runs on with no Activity before it ends. Android keeps the process, and
    // the app may start its next Activity a moment after its last one finished, from another
    // thread or a posted task (Teams finishes its welcome screen, then opens its sign-in).
    private static final long EMPTY_TASK_WAIT_MS = 1000;

    // The wait under way, or null, and the Handler it is posted on: only the one that posted
    // it can take it back (main thread).
    private static Runnable sEmptyWait;
    private static android.os.Handler sEmptyWaitHandler;

    /**
     * Whether the window keeps its last picture: no Activity is left, and one may come yet or
     * the app ends in a moment. Drawn, the window would turn black in between. Main thread.
     */
    static boolean keepsLastPicture() {
        return sEmptyWait != null && sTask.isEmpty();
    }

    /**
     * The last Activity has finished: keeps the app where something still runs for it, and
     * ends it otherwise, once {@code waited} for an Activity that comes late. Main thread.
     */
    private static void taskEmptied(boolean waited) {
        // Started for another app while this one ran in the background: that app may
        // use it still (a Service it binds), so only the window goes. Once unused it
        // ends as it would have without one (runBackground).
        if (sBackground && sForOtherApp) {
            System.out.println("acl activity-stack: task empty (root finished); in the"
                    + " background again");
            sForOtherApp = false;
            PresentDriver.closeWindow();
            return;
        }
        if (AppServices.anyStarted()) {
            // Unless a started Service runs on: Android keeps its process, and the
            // Service may start an Activity again (Zoom's launcher finishes once a
            // meeting link has started ConfService, which opens the meeting screen).
            // The window shows nothing meanwhile: the finished Activity's views are
            // not left on it to take input.
            System.out.println("acl activity-stack: task empty (root finished); a started"
                    + " service keeps the app running");
            sHeldByService = true;
            showNothing();
            return;
        }
        if (sStartedElsewhere && splitProcesses()) {
            System.out.println("acl activity-stack: task empty (root finished); the"
                    + " app's other processes keep it running");
            holdForOtherProcesses();
            return;
        }
        if (waited) {
            System.out.println("acl activity-stack: task empty (root finished) -> exit");
            System.exit(0);
            return;
        }
        // Takes the finished Activity's views off the window, so that they get no input; it is
        // not drawn (keepsLastPicture).
        showNothing();
        if (sEmptyWaitHandler == null)
            sEmptyWaitHandler = new android.os.Handler(android.os.Looper.getMainLooper());
        // An Activity may have come and finished within an earlier wait: it gets its own.
        if (sEmptyWait != null) sEmptyWaitHandler.removeCallbacks(sEmptyWait);
        sEmptyWait = () -> {
            sEmptyWait = null;
            if (sTask.isEmpty()) taskEmptied(true);
        };
        sEmptyWaitHandler.postDelayed(sEmptyWait, EMPTY_TASK_WAIT_MS);
    }

    // Set while finishRecord takes an Activity off the task and brings back the one under it.
    // An Activity that one starts meanwhile, from onActivityResult, onRestart, onStart or
    // onResume, is started when finishRecord is done. On Android startActivity only asks:
    // the Activity that asked is resumed first, then paused under the new one. Started at
    // once, the new one was on top before the one under it had been brought back, and that
    // one was then resumed over it and given the screen. Main thread.
    private static boolean sFinishing;

    private static void finishRecord(ActivityRecord rec) {
        if (rec == null || !sByToken.containsKey(rec.token)) return;  // already gone
        sFinishing = true;
        try {
            final boolean wasTop = (sTask.peek() == rec);
            pause(rec);
            stop(rec);
            safeLifecycle(rec.activity, "onDestroy");
            sTask.remove(rec);
            forget(rec.token);
            resultElsewhere(rec);
            if (!wasTop) {  // a below-top finish: no foreground change
                // Unless it was on screen under a translucent top one: then what is under
                // the top one has changed, and a plane it had goes with it.
                final ActivityRecord top = sTask.peek();
                final android.view.View topDecor = decorOf(top);
                if (top != null && top.translucent && topDecor != null) {
                    syncShown();
                    PresentDriver.setContentView(topDecor);
                }
                return;
            }
            final ActivityRecord next = sTask.peek();
            if (next == null) {  // the root finished -> the task is done
                taskEmptied(false);
                return;
            }
            // Started again if it was stopped, which one under a translucent Activity was
            // not; and with it the ones on screen under it, if it is translucent itself.
            syncShown();
            // The result comes after onStart and before onResume, where
            // ActivityThread.performResumeActivity delivers it.
            if (rec.requestCode >= 0 && rec.callerToken == next.token)
                deliverActivityResult(next.activity, rec.requestCode, rec.resultCode, rec.resultData);
            // Paused when the finished one was started over it, so resumed now, which
            // brings onPostResume with it: a FragmentActivity resumes its fragments there.
            safeLifecycle(next.activity, "onResume");
            ensureResumed(next.activity);
            applyOrientation(next.token, next.activity);
            followSystemBars(next.activity);
            android.view.Window w = next.activity.getWindow();
            android.view.View decor = w != null ? w.getDecorView() : null;
            if (decor != null) restoreDecor(decor);
            System.out.println("acl activity-stack: popped to " + next.activity.getClass().getName()
                    + " (depth=" + sTask.size() + ")");
        } catch (Throwable t) {
            System.err.println("acl activity-stack: finishRecord failed: " + t);
        } finally {
            sFinishing = false;
        }
    }

    public static void attachActivity(android.app.Activity a, android.content.Context ctx)
            throws Exception {
        seedCompatCallbacks();  // before any Dialog: keep opt-in compat changes off (crash-free)
        // Real Activity.attach() applies the activity/app theme from ActivityInfo.getThemeResource()
        // before onCreate; layout inflation (obtainStyledAttributes) then resolves framework + app
        // attributes off it. Without it the Activity's ContextThemeWrapper theme is bare (Themes=[])
        // → InflateException "Failed to resolve attribute". Apply the manifest app theme, or a
        // framework default (DeviceDefault has a full attribute set) when the app declares none.
        // The Activity's own android:theme, else the application's, as ActivityInfo
        // .getThemeResource() gives on Android. The default is what the launch was given,
        // which is the launcher Activity's theme: right for the launcher, wrong for the
        // Activities it starts (a home screen inflated under a splash theme cannot resolve
        // the attributes its layouts name).
        int themeRes = manifestThemeFor(nameOf(a));
        if (themeRes == 0) themeRes = defaultAppTheme();
        android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
        ai.theme = themeRes;
        // A valid ApplicationInfo (ComponentInfo.getIconResource reads applicationInfo.icon; the
        // ActionBar/task-description path NPEs on a null one). Reuse the app Context's.
        try {
            android.content.pm.ApplicationInfo appInfo = ctx.getApplicationInfo();
            if (appInfo == null) { appInfo = new android.content.pm.ApplicationInfo(); appInfo.packageName = ctx.getPackageName(); }
            ai.applicationInfo = appInfo;
            ai.packageName = appInfo.packageName;
        } catch (Throwable ignored) {}
        // ComponentInfo.name is the activity's own class; getComponentName()/ActivityInfo readers use it.
        String actClass = nameOf(a);
        ai.name = actClass;
        ai.screenOrientation = screenOrientationOf(actClass);
        setField(android.app.Activity.class, a, "mActivityInfo", ai);
        // getTitle(): an app's Toolbar set as its action bar shows it.
        try {
            setField(android.app.Activity.class, a, "mTitle", activityTitle(actClass));
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: activity title not set: " + t);
        }
        // Activity.getComponentName() reads mComponent; real attach() sets it. Left null, any
        // getComponentName().getClassName() NPEs — androidx NavUtils.getParentActivityName does exactly
        // this, and so does e.g. octalsuntime's ClockActivity.onCreate.
        android.content.ComponentName cn = null;
        try {
            cn = new android.content.ComponentName(
                    ai.packageName != null ? ai.packageName : ctx.getPackageName(), actClass);
            setField(android.app.Activity.class, a, "mComponent", cn);
        } catch (Throwable ignored) {}
        // Set the theme on the Activity's ContextThemeWrapper (mBase is already attached), forcing
        // a re-resolve, then log what actually landed on the theme stack.
        try {
            Class<?> ctw = Class.forName("android.view.ContextThemeWrapper");
            setField(ctw, a, "mThemeResource", themeRes);
            // The Activity's theme is its own style over the system default, as on Android,
            // where an Activity's base context carries no app theme. Left to
            // ContextThemeWrapper it would start as a copy of the app Context's theme, which
            // is the launcher Activity's: an attribute this Activity's theme leaves unset
            // then takes the launcher's value (Pandora's home screen read hasToolbar=false
            // from its splash theme, and removed its own toolbar).
            android.content.res.Resources.Theme t = a.getResources().newTheme();
            t.applyStyle(android.R.style.Theme_DeviceDefault_Light_DarkActionBar, true);
            t.applyStyle(themeRes, true);
            setField(ctw, a, "mTheme", t);
            System.err.println("acl HostBootstrap: activity theme -> 0x"
                    + Integer.toHexString(themeRes) + " => " + t);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: activity theme apply failed: " + t);
        }
        // The launch Intent — getIntent() is read in onCreate (a null mIntent NPEs). Give it the
        // launcher component so getIntent().getComponent() also resolves (not just getComponentName()).
        // ACL_INTENT_VIEW_URI makes it an ACTION_VIEW at any URI (a link); it wins over
        // ACL_INTENT_VIEW_FILE.
        // ACL_INTENT_VIEW_FILE overrides ACTION_MAIN with an ACTION_VIEW at a file:// URI, so an
        // activity whose real content (e.g. a reader's book WebView) is reachable only via a VIEW
        // intent can be driven straight there without the library/import UI. The app's manifest
        // VIEW intent-filter (file:// + mime) matches; onCreate reads getIntent().getData()/getType().
        // a4l sets mIntent directly (no ActivityManager IPC), so no FileUriExposedException fires, and
        // getContentResolver().openInputStream(file://) is plain FileInputStream (no provider needed).
        try {
            android.content.Intent launch;
            String viewFile = System.getenv("ACL_INTENT_VIEW_FILE");
            String viewUri = System.getenv("ACL_INTENT_VIEW_URI");
            if (viewUri != null && !viewUri.isEmpty()) {
                // A link, as a browser hands one to the app that claims it (a meeting link to
                // the activity its BROWSABLE filter names; pick that activity with --main).
                // Logged by scheme and host only: the rest of a link can carry an id or a key.
                android.net.Uri data = android.net.Uri.parse(viewUri);
                launch = new android.content.Intent(android.content.Intent.ACTION_VIEW, data)
                        .addCategory(android.content.Intent.CATEGORY_DEFAULT)
                        .addCategory(android.content.Intent.CATEGORY_BROWSABLE);
                System.err.println("acl HostBootstrap: ACTION_VIEW intent -> " + data.getScheme()
                        + "://" + data.getHost() + "/...");
            } else if (viewFile != null && !viewFile.isEmpty()) {
                android.net.Uri data = android.net.Uri.fromFile(new java.io.File(viewFile));
                String type = System.getenv("ACL_INTENT_VIEW_TYPE");
                if (type == null || type.isEmpty()) type = guessViewMime(viewFile);
                launch = new android.content.Intent(android.content.Intent.ACTION_VIEW)
                        .addCategory(android.content.Intent.CATEGORY_DEFAULT);
                if (type != null) launch.setDataAndType(data, type); else launch.setData(data);
                launch.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION);
                System.err.println("acl HostBootstrap: ACTION_VIEW intent -> " + data + " (" + type + ")");
            } else {
                launch = new android.content.Intent(android.content.Intent.ACTION_MAIN)
                        .addCategory(android.content.Intent.CATEGORY_LAUNCHER);
            }
            // A launcher, or a browser with a link, starts the app in a task of its own, and the
            // Activity can read that. Chrome starts itself again from onCreate without it.
            launch.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
            if (cn != null) launch.setComponent(cn);
            setField(android.app.Activity.class, a, "mIntent", launch);
        } catch (Throwable ignored) {
        }
        try {
            setField(android.app.Activity.class, a, "mUiThread", Thread.currentThread());
        } catch (Throwable ignored) {
        }
        // Activity.startActivityForResult (used by rememberLauncherForActivityResult and any
        // startActivity) reads mMainThread.getApplicationThread() then mInstrumentation.execStartActivity
        // -> the real path needs an ActivityManager (Binder) a4l has no v1. Seed the hollow
        // ActivityThread (so mMainThread isn't null) and a no-op Instrumentation that suppresses the
        // launch: a4l can't host external activities (file pickers, browsers), so a tap on such a
        // button becomes a safe no-op instead of crashing the app on an uncaught NPE.
        try {
            Object at = Class.forName("android.app.ActivityThread")
                    .getMethod("currentActivityThread").invoke(null);
            if (at != null) setField(android.app.Activity.class, a, "mMainThread", at);
        } catch (Throwable ignored) {}
        try {
            setField(android.app.Activity.class, a, "mInstrumentation", new NoopInstrumentation());
        } catch (Throwable ignored) {}
        // PhoneWindow is best-effort: its ctor reads settings via getContentResolver (which our
        // minimal Context lacks). Needed for setContentView but not for early onCreate; don't
        // let it fail the attach.
        try {
            // The window (and thus its LayoutInflater) MUST be created with the Activity as its
            // context, not the app Context: a View's getContext() returns the inflater's context, and
            // apps cast it to their Activity type — e.g. F-Droid's SettingsView.onAttachedToWindow does
            // (AppCompatActivity) getContext(), which ClassCastExceptions on the AppContext and aborts
            // the bottom-nav page attach (the tab appears not to respond). The Activity's base context
            // is already set (attachActivityContext) so it is a usable Context here.
            Object window = Class.forName("com.android.internal.policy.PhoneWindow")
                    .getConstructor(android.content.Context.class).newInstance(a);
            setField(android.app.Activity.class, a, "mWindow", window);
            // Activity implements Window.Callback; real Activity.attach() wires it so the
            // window routes events to the Activity (AppCompat requires a non-null callback).
            ((android.view.Window) window).setCallback(a);
            // Wire a real WindowManager onto the Activity's window (real Activity.attach() does
            // mWindow.setWindowManager(...); mWindowManager = mWindow.getWindowManager()). Without
            // it, Activity.getSystemService(WINDOW_SERVICE) returns null and any Dialog/PopupWindow/
            // Toast NPEs in Window.setWindowManager. Seed WindowManagerGlobal's no-Binder session
            // so the eventual addView -> ViewRootImpl.setView path has a session.
            seedWindowManagerGlobal();
            Object wmImpl = Class.forName("android.view.WindowManagerImpl")
                    .getConstructor(android.content.Context.class).newInstance(a);
            java.lang.reflect.Method setWm = android.view.Window.class.getMethod(
                    "setWindowManager", android.view.WindowManager.class,
                    android.os.IBinder.class, String.class);
            setWm.invoke(window, wmImpl, null, a.getClass().getName());
            setField(android.app.Activity.class, a, "mWindowManager",
                    ((android.view.Window) window).getWindowManager());
            // Real Activity.attach() (Activity.java:8242) sets the Activity as the Window inflater's
            // private factory. LayoutInflater then routes a <fragment> tag (and other tags the
            // Activity claims via onCreateView) to Activity.onCreateView -> mFragments.onCreateView.
            // Without it, inflating a layout XML containing <fragment> falls through to
            // createView("fragment","android.view.") -> ClassNotFoundException: android.view.fragment.
            // (androidx FragmentActivity overrides onCreateView to use its own FragmentController.)
            try {
                ((android.view.Window) window).getLayoutInflater()
                        .setPrivateFactory((android.view.LayoutInflater.Factory2) a);
            } catch (Throwable t) {
                System.err.println("acl HostBootstrap: setPrivateFactory deferred: " + t);
            }
        } catch (Throwable t) {
            Throwable cause = (t instanceof java.lang.reflect.InvocationTargetException
                    && t.getCause() != null) ? t.getCause() : t;
            System.err.println("acl HostBootstrap: PhoneWindow deferred: " + cause);
        }
        // Attach the (framework) FragmentController host — real Activity.attach() calls
        // mFragments.attachHost(null). Activity.onCreate → mFragments.dispatchCreate() throws
        // "No activity" otherwise (the base Activity drives it even for androidx apps).
        try {
            java.lang.reflect.Field mf = android.app.Activity.class.getDeclaredField("mFragments");
            mf.setAccessible(true);
            Object fragments = mf.get(a);
            if (fragments != null) {
                fragments.getClass()
                        .getMethod("attachHost", Class.forName("android.app.Fragment"))
                        .invoke(fragments, (Object) null);
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: fragment host attach deferred: " + t);
        }
        // Adopt this activity into the task stack with a token (see ActivityRecord). The first push is
        // the root; each internal startActivity pushes on top. finish()/BACK/the toolbar arrow pop it.
        registerActivity(a);
    }

    // An Activity of the app, started from a Context that is not an Activity. There is no
    // caller to give a result to. Launched on the main thread, and once a finish that is
    // under way is done (sFinishing), as a start from an Activity is.
    // What an ACTION_VIEW of a web address carries when the app wants the page in a tab over
    // itself and not in the browser app: a Custom Tabs session (androidx.browser, and the
    // support library before it). The value is the session's binder, or null.
    private static final String EXTRA_TAB_SESSION = "android.support.customtabs.extra.SESSION";

    // A web link the app opens: an ACTION_VIEW of an http or https address. False when the
    // intent is not one, or nothing took it.
    //
    // A link that asks for a tab is shown in the app's window (BrowserActivity), which is
    // where a tab is on a phone. A sign-in page is opened so, and hands its answer back
    // through an address only a browser inside the app can pass on. Any other link goes to
    // the host's handler, and is shown in the app's window when the host opens nothing (a
    // kiosk with no browser). ACL_BROWSER=app shows every link in the app's window;
    // ACL_BROWSER=host sends every link to the host, tabs too.
    //
    // The host is asked on a thread of its own (askHost), and a link that is on its way is
    // not opened a second time (sOpening). The host's answer can take five seconds to be
    // "no": on a kiosk the bus starts a portal that never comes up. Asked on the main
    // thread, the app stood still that long, the taps made meanwhile were queued, and each
    // one that landed on the link asked again and opened a tab of its own.
    static boolean openWebLink(final android.content.Intent intent) {
        final android.net.Uri d;
        boolean tab;
        try {
            d = intent != null ? intent.getData() : null;
            if (d == null || !android.content.Intent.ACTION_VIEW.equals(intent.getAction())
                    || !BrowserActivity.isWeb(d)) {
                return false;
            }
            tab = intent.hasExtra(EXTRA_TAB_SESSION);
        } catch (RuntimeException e) {
            return false;  // extras that do not unparcel
        }
        final String where = System.getenv("ACL_BROWSER");
        final boolean hostOnly = "host".equals(where);
        final boolean inApp = !hostOnly && (tab || "app".equals(where));
        final String url = d.toString();
        if (!opening(url, true)) return true;  // a second tap on a link that has not opened
        if (inApp && browseInApp(d)) return true;
        final boolean asked = askHost(() -> {
            boolean inTab = false;
            try {
                if (HostShare.openUri(url)) return;
                inTab = !hostOnly && !inApp && browseInApp(d);
                if (!inTab) {
                    android.util.Log.w("acl", "browser: nothing opened "
                            + BrowserActivity.site(d));
                }
            } finally {
                if (!inTab) opening(url, false);
            }
        });
        if (!asked) opening(url, false);
        return asked;
    }

    // The web addresses that are on their way to being shown: the host has been asked and
    // has not answered, or a tab has been posted and has not started. True when `url` was
    // added (begin) or taken out.
    private static final java.util.Set<String> sOpening = new java.util.HashSet<>();
    private static boolean opening(String url, boolean begin) {
        synchronized (sOpening) {
            return begin ? sOpening.add(url) : sOpening.remove(url);
        }
    }

    // Run a call to the host's portal off the caller's thread: it can take seconds to
    // fail. One thread, which ends when it has been idle; the calls are made in the order
    // asked. False when sixteen are waiting and this one was not taken.
    private static final class HostAsks {
        static final java.util.concurrent.ThreadPoolExecutor POOL =
                new java.util.concurrent.ThreadPoolExecutor(1, 1, 10,
                        java.util.concurrent.TimeUnit.SECONDS,
                        new java.util.concurrent.ArrayBlockingQueue<Runnable>(16), r -> {
                            final Thread t = new Thread(r, "a4l-host-ask");
                            t.setDaemon(true);
                            return t;
                        });
        static {
            POOL.allowCoreThreadTimeOut(true);
        }
    }
    static boolean askHost(Runnable ask) {
        try {
            HostAsks.POOL.execute(ask);
            return true;
        } catch (java.util.concurrent.RejectedExecutionException e) {
            android.util.Log.w("acl", "host: too many calls waiting; one was not made");
            return false;
        }
    }

    // Show `page` in the app's window. False when there is no WebView to show it in. The
    // caller has put the page in sOpening; it is taken out once the tab's start has run.
    private static boolean browseInApp(final android.net.Uri page) {
        final String apk = System.getenv("ACL_WEBVIEW_APK");
        final AppContext c = sAppContext;
        if (c == null || apk == null || apk.isEmpty() || !new java.io.File(apk).exists()) {
            return false;
        }
        final android.content.Intent view =
                new android.content.Intent(android.content.Intent.ACTION_VIEW, page)
                        .setClassName(c.getPackageName(), BrowserActivity.CLASS);
        // On a later turn of the main loop, as a start is on Android: the app is often
        // inside its own onCreate or onResume when it asks.
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            try {
                startOwnActivity(view);
            } finally {
                opening(page.toString(), false);
            }
        });
        return true;
    }

    // The Application an Activity of a4l's own is attached to. An app's
    // ActivityLifecycleCallbacks are on its own Application. On a phone they are not told of
    // a browser tab's Activity, which is another app's, and they are not told of this one:
    // an app that keeps track of its current Activity would take it for one of its own.
    private static android.app.Application sHostApplication;
    private static synchronized android.app.Application hostApplication() throws Exception {
        if (sHostApplication == null) {
            final android.app.Application app = new android.app.Application();
            setField(ContextWrapper.class, app, "mBase", sAppContext);
            sHostApplication = app;
        }
        return sHostApplication;
    }

    // An <intent-filter> of one of the app's Activities. One that names data takes addresses,
    // from the app itself or from a browser.
    private static final class ActivityFilter {
        final String name;      // the component: an alias's own
        final String activity;  // the class to start: an alias's target
        final boolean enabled;  // as the manifest says
        final boolean exported;
        final boolean data;
        final boolean verify;   // android:autoVerify: the app says these web links are its own
        final android.content.IntentFilter filter;
        ActivityFilter(String name, String activity, boolean enabled, boolean exported,
                boolean data, boolean verify, android.content.IntentFilter filter) {
            this.name = name;
            this.enabled = enabled;
            this.activity = activity;
            this.exported = exported;
            this.data = data;
            this.verify = verify;
            this.filter = filter;
        }
    }
    // Read from the manifest the first time an Intent has to be matched.
    private static java.util.List<ActivityFilter> sActivityFilters;
    private static synchronized java.util.List<ActivityFilter> activityFilters() {
        if (sActivityFilters != null) return sActivityFilters;
        final java.util.List<ActivityFilter> out = new java.util.ArrayList<ActivityFilter>();
        final AppContext c = sAppContext;
        if (c == null) return out;  // asked again once there is a context
        android.content.res.XmlResourceParser xml = null;
        try {
            final String NS = "http://schemas.android.com/apk/res/android";
            final String p = c.getPackageName();
            final android.content.res.Resources res = c.getResources();
            xml = openBaseManifest(res.getAssets(),
                    c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir : null);
            String name = null, current = null;
            boolean enabled = true, exported = false;
            android.content.IntentFilter filter = null;
            boolean data = false, verify = false;
            for (int ev = xml.getEventType();
                 ev != android.content.res.XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
                final String tag = xml.getName();
                if (ev == android.content.res.XmlResourceParser.END_TAG) {
                    if ("intent-filter".equals(tag)) {
                        if (filter != null && current != null) {
                            out.add(new ActivityFilter(name, current, enabled, exported, data,
                                    verify, filter));
                        }
                        filter = null;
                    } else if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                        current = null;
                    }
                    continue;
                }
                if (ev != android.content.res.XmlResourceParser.START_TAG) continue;
                if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                    name = normalizeClass(xml.getAttributeValue(NS, "name"), p);
                    current = "activity".equals(tag) ? name : normalizeClass(
                            xml.getAttributeValue(NS, "targetActivity"), p);
                    enabled = xml.getAttributeBooleanValue(NS, "enabled", true);
                    // An Activity with a filter is exported unless it says it is not: the
                    // rule before Android 12, from which a manifest has to say.
                    exported = xml.getAttributeBooleanValue(NS, "exported", true);
                } else if (current == null) {
                    continue;  // a service's, a receiver's
                } else if ("intent-filter".equals(tag)) {
                    filter = new android.content.IntentFilter();
                    filter.setPriority(xml.getAttributeIntValue(NS, "priority", 0));
                    data = false;
                    verify = xml.getAttributeBooleanValue(NS, "autoVerify", false);
                } else if (filter == null) {
                    continue;
                } else if ("action".equals(tag)) {
                    final String action = xml.getAttributeValue(NS, "name");
                    if (action != null) filter.addAction(action);
                } else if ("category".equals(tag)) {
                    final String category = xml.getAttributeValue(NS, "name");
                    if (category != null) filter.addCategory(category);
                } else if ("data".equals(tag)) {
                    final String scheme = manifestString(xml, res, NS, "scheme");
                    final String host = manifestString(xml, res, NS, "host");
                    final String path = manifestString(xml, res, NS, "path");
                    final String prefix = manifestString(xml, res, NS, "pathPrefix");
                    final String pattern = manifestString(xml, res, NS, "pathPattern");
                    final String type = manifestString(xml, res, NS, "mimeType");
                    if (scheme != null) {
                        filter.addDataScheme(scheme);
                        data = true;
                    }
                    if (host != null) {
                        filter.addDataAuthority(host, manifestString(xml, res, NS, "port"));
                    }
                    if (path != null) {
                        filter.addDataPath(path, android.os.PatternMatcher.PATTERN_LITERAL);
                    }
                    if (prefix != null) {
                        filter.addDataPath(prefix, android.os.PatternMatcher.PATTERN_PREFIX);
                    }
                    if (pattern != null) {
                        filter.addDataPath(pattern,
                                android.os.PatternMatcher.PATTERN_SIMPLE_GLOB);
                    }
                    if (type != null) {
                        try {
                            filter.addDataType(type);
                        } catch (android.content.IntentFilter.MalformedMimeTypeException e) {
                            // The filter is kept without the type.
                        }
                    }
                }
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: activity filter parse failed: " + t);
        } finally {
            if (xml != null) xml.close();
        }
        sActivityFilters = out;
        return out;
    }

    // A manifest attribute that is a string or a string resource (android:scheme="@string/…").
    static String manifestString(android.content.res.XmlResourceParser xml,
            android.content.res.Resources res, String ns, String name) {
        final int id = xml.getAttributeResourceValue(ns, name, 0);
        if (id == 0) return xml.getAttributeValue(ns, name);
        try {
            return res.getString(id);
        } catch (RuntimeException e) {
            return null;
        }
    }

    // The Activity of the app's own that takes `intent`, which names no component; null when
    // none does. The match is IntentFilter's. As on Android, for a start the filter has to
    // have CATEGORY_DEFAULT, and for an address that comes from a web page (`fromBrowser`)
    // CATEGORY_BROWSABLE too, on an Activity that is exported: a page does not get to start
    // the others.
    static android.content.ComponentName ownActivityFor(android.content.Intent intent,
            boolean fromBrowser) {
        return ownActivityFor(intent, fromBrowser, true);
    }

    // `needDefault`: whether the filter has to have CATEGORY_DEFAULT. A query asks for it with
    // MATCH_DEFAULT_ONLY.
    static android.content.ComponentName ownActivityFor(android.content.Intent intent,
            boolean fromBrowser, boolean needDefault) {
        final ActivityFilter f = ownFilterFor(intent, fromBrowser, fromBrowser, needDefault);
        return f == null ? null : new android.content.ComponentName(
                sAppContext.getPackageName(), f.activity);
    }

    // The one another app's Intent goes to, which names this app's package and no Activity. An
    // Activity that other apps may not start does not answer; one behind a permission does, and
    // AppServices checks that.
    static DeclaredActivity ownActivityForOthers(android.content.Intent intent) {
        final ActivityFilter f = ownFilterFor(intent, false, true, true);
        return f == null ? null : sActivities.get(f.name);
    }

    private static ActivityFilter ownFilterFor(android.content.Intent intent,
            boolean fromBrowser, boolean exportedOnly, boolean needDefault) {
        final AppContext c = sAppContext;
        if (intent == null || c == null || intent.getComponent() != null) return null;
        final String pkg = c.getPackageName();
        if (intent.getPackage() != null && !intent.getPackage().equals(pkg)) return null;
        final String action = intent.getAction();
        final android.net.Uri d = intent.getData();
        final String scheme = d != null ? d.getScheme() : null;
        final boolean address = android.content.Intent.ACTION_VIEW.equals(action);
        if (address) {
            // http and https addresses are web links, for the desktop's browser whatever the
            // app's filters say, unless the Intent names this app: a browser is sent its links
            // so (AppServices.viewIntent). File and content addresses are files, and keep the
            // handlers they have.
            final boolean web = "http".equalsIgnoreCase(scheme)
                    || "https".equalsIgnoreCase(scheme);
            if (scheme == null || (web && intent.getPackage() == null)
                    || "file".equalsIgnoreCase(scheme) || "content".equalsIgnoreCase(scheme)) {
                return null;
            }
        } else if (fromBrowser || action == null
                || (action.startsWith("android.") && intent.getPackage() == null)) {
            // One of Android's actions is for whichever app takes it (a share, a settings
            // screen), unless the app says it means itself.
            return null;
        }
        final java.util.Set<String> categories = new java.util.HashSet<String>();
        if (intent.getCategories() != null) categories.addAll(intent.getCategories());
        if (needDefault) categories.add(android.content.Intent.CATEGORY_DEFAULT);
        if (fromBrowser) categories.add(android.content.Intent.CATEGORY_BROWSABLE);
        ActivityFilter best = null;
        for (ActivityFilter f : activityFilters()) {
            if (exportedOnly && !f.exported) continue;
            if (address && !f.data) continue;
            if (best != null && f.filter.getPriority() <= best.filter.getPriority()) continue;
            if (f.filter.match(action, intent.getType(), scheme, d, categories, "acl") >= 0
                    && ComponentStates.enabled(f.name, f.enabled)) {
                best = f;
            }
        }
        return best;
    }

    // The Activity of the app's own that claims the https address `to` as a verified link; null
    // when none does. The site has a say in it too: AppLinks.
    static android.content.ComponentName ownLinkActivityFor(android.net.Uri to) {
        final AppContext c = sAppContext;
        if (c == null || to == null || !"https".equalsIgnoreCase(to.getScheme())) return null;
        final java.util.Set<String> categories = new java.util.HashSet<String>();
        categories.add(android.content.Intent.CATEGORY_DEFAULT);
        categories.add(android.content.Intent.CATEGORY_BROWSABLE);
        ActivityFilter best = null;
        for (ActivityFilter f : activityFilters()) {
            if (!f.verify || !f.exported || !f.data) continue;
            // A filter with no host names no site.
            if (f.filter.countDataAuthorities() == 0) continue;
            if (best != null && f.filter.getPriority() <= best.filter.getPriority()) continue;
            if (f.filter.match(android.content.Intent.ACTION_VIEW, null, "https", to, categories,
                        "acl") >= 0
                    && ComponentStates.enabled(f.name, f.enabled)) {
                best = f;
            }
        }
        return best == null ? null
                : new android.content.ComponentName(c.getPackageName(), best.activity);
    }

    static void startOwnActivity(final android.content.Intent intent) {
        if (android.os.Looper.myLooper() != android.os.Looper.getMainLooper() || sFinishing) {
            new android.os.Handler(android.os.Looper.getMainLooper())
                    .post(() -> startOwnActivity(intent));
            return;
        }
        sPendingCallerToken = null;
        sPendingRequestCode = -1;
        sPendingForward = null;
        sPendingCaller = null;
        if (!launchInternalActivity(intent)) {
            System.out.println("acl HostBootstrap: Context.startActivity did not launch " + intent);
        }
    }

    // The Activities a launch clears (NEW_TASK | CLEAR_TASK, or a noHistory one it covers), as
    // settled before the new one was made, that are still in the task. Each is finished the way
    // its own finish() would: on a later turn of the main loop. The Activity that called
    // startActivity is often still inside its onCreate (a router screen), and its remaining
    // lifecycle calls must not land on a destroyed one.
    private static void finishCleared(java.util.List<ActivityRecord> gone, boolean clear) {
        for (ActivityRecord r : gone) {
            if (!sTask.contains(r)) continue;  // finished meanwhile
            System.out.println("acl activity-stack: clearing " + r.activity.getClass().getName()
                    + (clear ? " (clear task)" : " (no history)"));
            finishActivityByToken(r.token, android.app.Activity.RESULT_CANCELED, null);
        }
    }

    // Launch an Activity of THIS app internally and make it the presented decor. Many apps run a
    // splash/router Activity that immediately startActivity()s the real main Activity and finish()es
    // (Pandora: LauncherActivity -> com.pandora.android.Main). a4l launches only the first Activity
    // natively; NoopInstrumentation suppresses the rest (it exists to drop EXTERNAL launches a4l
    // can't host), so the app would stall on its splash. Mirror jvm_vm's native launch here for an
    // OWN-package component: instantiate -> attach -> onCreate/onStart/onResume -> attach the decor
    // and swap it into the present window. Returns true if it launched and presented.
    static boolean launchInternalActivity(android.content.Intent intent) {
        return launchInternalActivity(intent,
                sAppContext == null ? null : sAppContext.getPackageName());
    }

    // from: the package that started it, which Activity.getReferrer reads. An Activity that a
    // PendingIntent starts is started by the app that made it. Play services' sign-in screen
    // drops what it was given, where to answer included, when this is not a Google app.
    private static boolean launchInternalActivity(android.content.Intent intent, String from) {
        android.content.ComponentName cmp = intent != null ? intent.getComponent() : null;
        if (cmp == null || sAppContext == null) return false;
        // The Intent keeps an alias's name, which getIntent() gives the Activity on Android.
        // YouTube follows its links to one.
        final String targetCls = activityClass(cmp.getClassName());
        // An Activity the manifest puts in another process, with the processes apart: it is
        // started there, and sends its result back.
        final String elsewhere = otherProcess(targetCls, sAppContext.getPackageName());
        if (elsewhere != null) {
            final AppServices.Caller waits = callerFor(sPendingCallerToken, sPendingRequestCode);
            sPendingCallerToken = null;
            sPendingRequestCode = -1;
            sPendingForward = null;
            final boolean sent = AppServices.startActivityIn(sAppContext, intent,
                    targetCls, elsewhere, waits);
            if (sent) sStartedElsewhere = true;
            return sent;
        }
        final int flags = intent.getFlags();
        // The manifest's launchMode decides as the Intent's flags do. A singleTop Activity
        // that is on top takes the Intent. A singleTask one, or one of the single-instance
        // modes, is in the task once at most: the one that is there takes the Intent, and
        // what is over it is finished. Read only from the flags, an app's main screen that
        // is singleTask and starts itself again for each link it follows was made a second
        // time over the first (Spotify 9), and the first stayed under it with its state.
        final int mode = launchModeOf(targetCls);
        final int reuse = flags
                | (mode >= 1 ? android.content.Intent.FLAG_ACTIVITY_SINGLE_TOP : 0)
                | (mode >= 2 ? android.content.Intent.FLAG_ACTIVITY_CLEAR_TOP : 0);
        // FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK comes before either: Android
        // finishes the task's Activities, one of this class with them, and makes a new one.
        // Given to the one that is there, an app that starts its main screen afresh and
        // finishes the old one was left with none. A singleInstance one is still reused.
        final int clearTask = android.content.Intent.FLAG_ACTIVITY_NEW_TASK
                | android.content.Intent.FLAG_ACTIVITY_CLEAR_TASK;
        final boolean clear = (flags & clearTask) == clearTask;
        final boolean afresh = clear && mode != LAUNCH_SINGLE_INSTANCE;
        android.app.Activity a = null;
        ActivityRecord prev = null;
        try {
            // FLAG_ACTIVITY_SINGLE_TOP: relaunching the current top delivers onNewIntent, no new instance.
            ActivityRecord top = sTask.peek();
            if (top != null && !afresh
                    && (reuse & android.content.Intent.FLAG_ACTIVITY_SINGLE_TOP) != 0
                    && targetCls.equals(nameOf(top.activity))) {
                try { setField(android.app.Activity.class, top.activity, "mIntent", intent); } catch (Throwable ignored) {}
                // Paused for it and resumed after, as Android gives onNewIntent to a resumed
                // Activity: each onResume then has its onPause, which an app that counts
                // them needs.
                pause(top);
                invokeActivityLifecycle(top.activity, "onNewIntent", android.content.Intent.class, intent);
                invokeActivityLifecycle(top.activity, "onResume", null, null);
                android.util.Log.i("acl", "launchInternalActivity: " + targetCls + " singleTop -> onNewIntent");
                return true;
            }
            // FLAG_ACTIVITY_CLEAR_TOP: an existing instance is brought forward, finishing everything above it.
            if (!afresh && (reuse & android.content.Intent.FLAG_ACTIVITY_CLEAR_TOP) != 0) {
                ActivityRecord existing = null;
                for (ActivityRecord r : sTask) if (targetCls.equals(nameOf(r.activity))) { existing = r; break; }
                if (existing != null) {
                    while (sTask.peek() != null && sTask.peek() != existing) {
                        ActivityRecord r = sTask.pop(); forget(r.token);
                        // One that is still inside its own onCreate was never started: it
                        // is destroyed and no more, as an Activity that finishes in onCreate
                        // is on Android. A redirect screen passes its address on from there.
                        if (r.created) {
                            pause(r);
                            stop(r);
                        }
                        safeLifecycle(r.activity, "onDestroy");
                        resultElsewhere(r);
                    }
                    try { setField(android.app.Activity.class, existing.activity, "mIntent", intent); } catch (Throwable ignored) {}
                    invokeActivityLifecycle(existing.activity, "onNewIntent", android.content.Intent.class, intent);
                    syncShown();  // onRestart and onStart, if it was stopped
                    invokeActivityLifecycle(existing.activity, "onResume", null, null); ensureResumed(existing.activity);
                    android.view.Window ew = existing.activity.getWindow();
                    android.view.View ed = ew != null ? ew.getDecorView() : null;
                    if (ed != null) restoreDecor(ed);
                    android.util.Log.i("acl", "launchInternalActivity: " + targetCls + " clearTop -> reused");
                    return true;
                }
            }
            // Standard launch: instantiate, pause the current top, attach (pushes the record), resume, present.
            Class<?> cls = SplitLoaders.of(sAppContext, targetCls).loadClass(targetCls);
            if (!android.app.Activity.class.isAssignableFrom(cls)) return false;
            a = instantiateActivity(cls, intent);
            prev = sTask.peek();
            // FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK: the Activities already in the task
            // are finished and the new one becomes its root. An app's router screen starts its
            // home screen this way; kept underneath, the router would come back when home finishes.
            // android:noHistory (or FLAG_ACTIVITY_NO_HISTORY): the Activity the new one covers is
            // finished rather than kept. Pandora's startup screen is one.
            // Which ones is settled now, before the new one is made, as Android does: what the
            // new one starts while it is being made is kept. Teams' setup screen, started with
            // CLEAR_TASK, starts the home screen from its onCreate and finishes; with the task
            // cleared afterwards, the home screen went too, and with nothing left the app ended.
            // A singleInstance Activity is alone in a task of its own on Android: started so it
            // clears no other Activity, and none started so clears it. sTask has them all, in
            // the order they come back. A call screen is one (Conversations'): with the list
            // under it cleared, a hang-up left an empty window.
            final boolean alone = mode == LAUNCH_SINGLE_INSTANCE;
            final java.util.List<ActivityRecord> gone = new java.util.ArrayList<ActivityRecord>();
            for (ActivityRecord r : sTask) {
                final boolean sameTask = !alone
                        && launchModeOf(nameOf(r.activity)) != LAUNCH_SINGLE_INSTANCE;
                if ((clear && sameTask) || (r == prev && noHistory(r.activity))) gone.add(r);
            }
            if (prev != null) pause(prev);  // pause the outgoing before the new resumes
            // attachActivityContext (not attachActivity) also sets mApplication, so getApplication()
            // is non-null before onCreate -- androidx ComponentActivity.getDefaultViewModelProvider
            // Factory() throws "activity is not yet attached to the Application instance" otherwise.
            // An Activity of a4l's own (BrowserActivity, FilesActivity) is not the app's: see
            // hostApplication.
            attachActivityContext(a, sAppContext,
                    a instanceof BrowserActivity || a instanceof FilesActivity
                            ? hostApplication() : sApplication);  // pushes record
            try { setField(android.app.Activity.class, a, "mIntent", intent); } catch (Throwable ignored) {}
            setField(android.app.Activity.class, a, "mReferrer", from);
            final ActivityRecord rec = sTask.peek();
            final boolean own = rec != null && rec.activity == a;
            if (own) rec.created = false;
            // Each step but onCreate is skipped once the Activity has been cleared from the
            // task inside an earlier one, by starting another Activity with
            // FLAG_ACTIVITY_CLEAR_TOP: it has been destroyed, and is not started, resumed or
            // shown. What it started is on top and on screen. A launch screen that takes the
            // app's links passes one on that way from onStart (Waze's), and was resumed
            // destroyed: its launch failed, and the link was dropped.
            final String[] steps = {"onCreate", "onStart", "onPostCreate", "onResume"};
            for (String step : steps) {
                // One that finished in onCreate is not started, and one that finished in
                // onStart is not resumed, as in ActivityThread. Play services' web page screen
                // starts the page in onCreate and finishes, with no theme it could start with.
                if (("onStart".equals(step) || "onResume".equals(step)) && a.isFinishing()) break;
                if ("onStart".equals(step) && own) rec.created = true;
                final boolean bundle = "onCreate".equals(step) || "onPostCreate".equals(step);
                invokeActivityLifecycle(a, step, bundle ? android.os.Bundle.class : null, null);
                if (own && !sTask.contains(rec)) {
                    android.util.Log.i("acl", "launchInternalActivity: " + targetCls
                            + " cleared during " + step);
                    return true;
                }
            }
            // One that finished itself while it was being made (a setup screen with nothing to
            // set up, which starts the home screen and finishes) is never shown: put on screen,
            // its empty window covered what it had started, and stayed once it was destroyed.
            // The task is still cleared for it.
            if (a.isFinishing()) {
                finishCleared(gone, clear);
                android.util.Log.i("acl", "launchInternalActivity: " + targetCls
                        + " finished while starting; not shown");
                return true;
            }
            ensureResumed(a);
            android.view.Window w = a.getWindow();
            android.view.View decor = w != null ? w.getDecorView() : null;
            if (decor == null) { android.util.Log.w("acl", "launchInternalActivity: no decor for " + targetCls); return false; }
            attachDecorToWindow(decor);
            boolean shown = PresentDriver.setContentView(decor);
            // The outgoing one is stopped once the new one shows, unless the new one is
            // translucent: then it stays on screen under it, paused.
            syncShown();
            finishCleared(gone, clear);
            // Not shown yet, before the app's first frame: it is the top of the task, and the
            // present loop shows the top when it starts. Launched all the same; false here made
            // a splash screen's relaunch of itself (Zoom's) read as a launch that was refused.
            android.util.Log.i("acl", "launchInternalActivity: " + targetCls
                    + (shown ? " presented" : " launched; shown when the window opens"));
            return true;
        } catch (Throwable t) {
            // The launch failed. If the new activity was already pushed (attach happens before onCreate),
            // pop it and resume the previous top so the stack + presented screen stay consistent.
            if (a != null && sTask.peek() != null && sTask.peek().activity == a) {
                ActivityRecord bad = sTask.pop(); forget(bad.token);
                resultElsewhere(bad);
                if (prev != null) {
                    try {
                        invokeActivityLifecycle(prev.activity, "onResume", null, null);
                        android.view.Window pw = prev.activity.getWindow();
                        android.view.View pd = pw != null ? pw.getDecorView() : null;
                        if (pd != null) restoreDecor(pd);
                    } catch (Throwable ignored) {}
                }
            }
            Throwable cause = (t instanceof java.lang.reflect.InvocationTargetException && t.getCause() != null)
                    ? t.getCause() : t;
            android.util.Log.w("acl", "launchInternalActivity " + cmp.getClassName() + " failed: " + cause);
            // A layout that cannot be built says only which view it was: LayoutInflater takes the
            // frames out of its exception, and what went wrong is in the causes.
            int depth = 0;
            for (Throwable c = cause; c != null && depth < 8; c = c.getCause(), ++depth) {
                if (depth > 0) android.util.Log.w("acl", "  caused by: " + c);
                int frames = 0;
                for (StackTraceElement e : c.getStackTrace()) {
                    if (++frames > 24) break;
                    android.util.Log.w("acl", "    at " + e);
                }
            }
            return false;
        }
    }
    // Invoke a protected Activity lifecycle method (declared on android.app.Activity) reflectively;
    // Method.invoke virtual-dispatches to the app's override. onCreate takes a Bundle, the rest none.
    // The ActivityLifecycleCallbacks that come before and after it are run with it: see
    // activityCallbacks.
    private static void invokeActivityLifecycle(android.app.Activity a, String name,
                                                Class<?> argType, Object arg) throws Exception {
        java.lang.reflect.Method m = argType != null
                ? android.app.Activity.class.getDeclaredMethod(name, argType)
                : android.app.Activity.class.getDeclaredMethod(name);
        m.setAccessible(true);
        activityCallbacks(a, name, false);
        if (argType != null) m.invoke(a, arg); else m.invoke(a);
        // Activity.performResume calls onPostResume after onResume. androidx FragmentActivity
        // resumes its fragments there, not in onResume. The framework's own are resumed before
        // it (activityFragments).
        if ("onResume".equals(name)) invokeActivityLifecycle(a, "onPostResume", null, null);
        activityCallbacks(a, name, true);
        if ("onResume".equals(name)) AppAccounts.resumed();
    }

    // Activities whose onDestroy has run. Weak: an Activity is not kept for being in it.
    private static final java.util.Set<Object> sDestroyed = java.util.Collections.newSetFromMap(
            new java.util.WeakHashMap<Object, Boolean>());

    /**
     * Runs the ActivityLifecycleCallbacks that come before ({@code after} false) or after a
     * lifecycle method: onActivityPreCreated and onActivityPostCreated around onCreate, and
     * the same pair for onStart, onResume, onPause, onStop and onDestroy. Does nothing for
     * any other method.
     *
     * <p>On Android Activity.performCreate and its siblings run them, through the
     * Activity's own dispatchActivityPre and dispatchActivityPost methods. a4l calls the
     * lifecycle method itself, which runs only the middle callback of each three
     * (onActivityCreated, from Activity.onCreate), so the outer two are run from here. An
     * app counts on them: androidx's ProcessLifecycleOwner takes an Activity up in
     * onActivityPreCreated and counts it started and resumed in onActivityPostStarted and
     * onActivityPostResumed, and an app that never saw those believes it is in the
     * background. A ComponentActivity moves its own Lifecycle on the Post and Pre callbacks.
     *
     * <p>Called from the native launch of the first Activity too (jvm_vm.cpp).
     */
    public static void activityCallbacks(Object activity, String method, boolean after) {
        if (!(activity instanceof android.app.Activity) || method == null) return;
        final String step;
        switch (method) {
            case "onCreate": step = "Created"; break;
            case "onStart": step = "Started"; break;
            case "onResume": step = "Resumed"; break;
            case "onPause": step = "Paused"; break;
            case "onStop": step = "Stopped"; break;
            case "onDestroy": step = "Destroyed"; break;
            case "onPostResume":
                if (!after && !sDestroyed.contains(activity))
                    activityFragments(activity, method, false);
                return;
            default: return;
        }
        // Where the Activity now is, for pause() and stop(). Kept here because every
        // lifecycle call, a4l's and the native launch's, comes through.
        if (after) {
            final ActivityRecord r = recordOf(activity);
            if (r != null) {
                switch (step) {
                    case "Started": r.started = true; r.stopped = false; break;
                    case "Resumed": r.resumed = true; break;
                    case "Paused": r.resumed = false; break;
                    case "Stopped": r.started = false; r.stopped = true; break;
                    default: break;
                }
            }
        }
        final boolean destroy = "Destroyed".equals(step);
        // An Activity cleared from inside one of its own lifecycle methods has been
        // destroyed by the time that method returns, and gets nothing after it.
        if (!destroy && sDestroyed.contains(activity)) return;
        if (destroy && after) sDestroyed.add(activity);
        if (after) activityFragments(activity, method, true);
        final String name = "dispatchActivity" + (after ? "Post" : "Pre") + step;
        try {
            final boolean bundle = "Created".equals(step);
            final java.lang.reflect.Method m = bundle
                    ? android.app.Activity.class.getDeclaredMethod(name, android.os.Bundle.class)
                    : android.app.Activity.class.getDeclaredMethod(name);
            m.setAccessible(true);
            if (bundle) m.invoke(activity, sRelaunchState); else m.invoke(activity);
        } catch (java.lang.reflect.InvocationTargetException e) {
            // A callback of the app's threw, or the Activity has no Application to run
            // them. The lifecycle goes on, as it does when one of the app's lifecycle
            // methods throws here.
            android.util.Log.w("acl", name + " on " + activity.getClass().getName() + ": "
                    + e.getCause());
        } catch (ReflectiveOperationException e) {
            // Not in this framework: these callbacks came with Android 10.
        }
        if (!after) activityFragments(activity, method, false);
    }

    /**
     * Moves the Activity's framework fragments (android.app.Fragment) and their loaders on with
     * it, where Activity.performCreate and its siblings do. The Activity's own methods move them
     * for onCreate alone: a fragment was never started or resumed, one added in code had no
     * view, and a loader begun in one never ran. Gmail's setup screen listed no account.
     */
    private static void activityFragments(Object activity, String method, boolean after) {
        final String[] calls;
        switch (method + (after ? " after" : " before")) {
            case "onCreate after": calls = new String[] {"dispatchActivityCreated"}; break;
            case "onStart before":
            case "onResume before":
                calls = new String[] {"noteStateNotSaved", "execPendingActions"}; break;
            case "onStart after":
                calls = new String[] {"dispatchStart", "reportLoaderStart"}; break;
            case "onPostResume before":
                calls = new String[] {"dispatchResume", "execPendingActions"}; break;
            case "onPause before": calls = new String[] {"dispatchPause"}; break;
            case "onStop before": calls = new String[] {"doLoaderStop", "dispatchStop"}; break;
            case "onDestroy before": calls = new String[] {"dispatchDestroy"}; break;
            case "onDestroy after": calls = new String[] {"doLoaderDestroy"}; break;
            default: return;
        }
        try {
            final Object fragments = getField(android.app.Activity.class, activity, "mFragments");
            for (String call : calls) {
                if ("doLoaderStop".equals(call)) {
                    fragments.getClass().getMethod(call, boolean.class).invoke(fragments,
                            ((android.app.Activity) activity).isChangingConfigurations());
                } else {
                    fragments.getClass().getMethod(call).invoke(fragments);
                }
            }
        } catch (java.lang.reflect.InvocationTargetException e) {
            // A fragment threw. The Activity goes on, as it does when one of its own lifecycle
            // methods throws here.
            android.util.Log.w("acl", "fragments of " + activity.getClass().getName() + ", "
                    + method, e.getCause());
        } catch (Exception e) {
            android.util.Log.w("acl", "no fragments for " + method + ": " + e);
        }
    }

    // Attach the decor view tree to a window before the measure/layout/draw pass — real
    // Android does this via ViewRootImpl.setView(). We construct a ViewRootImpl (it builds a
    // valid View.AttachInfo with a Handler/Choreographer/Display) and dispatch attach directly,
    // skipping setView's Binder-heavy relayout. dispatchAttachedToWindow fires onAttachedToWindow
    // across the tree — needed by e.g. Jetpack ComposeView (it can't locate its window recomposer
    // until attached).
    // Make sure an androidx ComponentActivity's Lifecycle is RESUMED once the Activity is. On
    // Android 10 and later androidx moves it on the Activity's lifecycle callbacks
    // (activityCallbacks: ON_CREATE on onActivityPostCreated, ON_START on
    // onActivityPostStarted, ON_RESUME on onActivityPostResumed). Compose content,
    // LaunchedEffect, collectAsStateWithLifecycle and ViewModels wait for RESUMED, so a
    // registry the callbacks did not move is moved here. Reflection only (no compile-time
    // androidx dependency). Best effort.
    /**
     * {@code a4l run --background} (#155): the app with no Activity, for other apps that bind
     * its Services. The main Looper runs their calls into it. The app ends once nothing has
     * kept it (keepsBackground) and no call has crossed a Binder link for
     * ACL_BACKGROUND_IDLE_MS (60 s when unset), as Android ends a process nothing needs; the
     * app broker starts it again when another app asks for it.
     */
    public static void runBackground() {
        if (android.os.Looper.myLooper() == null) android.os.Looper.prepareMainLooper();
        sBackground = true;
        PresentDriver.bridgeForBackground();
        final long idleMs = backgroundIdleMs();
        Thread watch = new Thread(() -> {
            // It looks once in an idle time and not more often: every app the broker starts
            // has this thread for as long as it runs, in the back too, and each woke the
            // processor every second. When a link was last used is known, so an
            // app that only had links ends in time; after a window or a job it may take up
            // to twice as long.
            long idleSince = android.os.SystemClock.uptimeMillis();
            long wait = idleMs;
            String kept = null;
            final java.util.concurrent.atomic.AtomicBoolean ending =
                    new java.util.concurrent.atomic.AtomicBoolean();
            for (;;) {
                try {
                    Thread.sleep(wait);
                } catch (InterruptedException e) {
                    return;
                }
                long now = android.os.SystemClock.uptimeMillis();
                idleSince = Math.max(idleSince, lastUsed());
                wait = idleMs;
                String keeps = keepsBackground();
                if (keeps != null && !keeps.equals(kept))
                    android.util.Log.i("acl.background", "stays: " + keeps);
                kept = keeps;
                if (keeps != null) {
                    idleSince = now;
                } else if (ending.get()) {
                    // The main thread has not come to it yet.
                } else if (now - idleSince >= idleMs) {
                    ending.set(true);
                    android.util.Log.i("acl.background",
                            "not used for " + idleMs + " ms; ending");
                    // On the main thread, so no call into the app is half run. It looks
                    // again there: the app may have been opened since, and its window
                    // closed as it came up.
                    final long since = idleSince;
                    new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                        if (keepsBackground() == null && lastUsed() <= since) System.exit(0);
                        android.util.Log.i("acl.background", "used again; stays");
                        sStayed = android.os.SystemClock.uptimeMillis();
                        ending.set(false);
                    });
                } else {
                    wait = idleMs - (now - idleSince);
                }
            }
        }, "a4l-background");
        watch.setDaemon(true);
        watch.start();
        android.os.Looper.loop();  // the main Looper cannot be quit: System.exit ends it
    }

    // When it was last kept though it had been found unused: the idle time starts over.
    private static volatile long sStayed;

    // When something last used this background app, by SystemClock.uptimeMillis.
    private static long lastUsed() {
        return Math.max(Math.max(sStayed, AppServices.lastAsked()),
                Math.max(BinderLink.lastLinkDown(), BinderLink.lastUse()));
    }

    /**
     * Why this background app does not end now, or null. An open Binder link is no reason: it
     * stays until one side ends, so two idle apps would keep each other.
     */
    private static String keepsBackground() {
        // The user's choice for an app others count on, such as Play services, which holds the
        // connection push messages come over. Without its broker no app reaches it any more.
        if ("1".equals(System.getenv("ACL_BACKGROUND_KEEP")) && !BinderLink.brokerLost())
            return "ACL_BACKGROUND_KEEP";
        if (BinderLink.inCall()) return "a Binder call";
        String service = AppServices.keeping();
        if (service != null) return service;
        if (PresentDriver.presenting()) return "a window";
        // Work the app was asked to do, and ending drops it: a job that runs or is due before
        // long, or an install session with a file open.
        if (AppJobs.keep(BinderLink.brokerLost())) return "a job";
        if (AppInstaller.busy()) return "an install session";
        return null;
    }

    private static long backgroundIdleMs() {
        String v = System.getenv("ACL_BACKGROUND_IDLE_MS");
        if (v != null) {
            try {
                long ms = Long.parseLong(v.trim());
                if (ms >= 100 && ms <= 24L * 3600 * 1000) return ms;
            } catch (NumberFormatException ignored) {
            }
            System.err.println("acl HostBootstrap: ACL_BACKGROUND_IDLE_MS '" + v
                    + "' is not 100 to 86400000; 60000 is used");
        }
        return 60_000L;
    }

    /**
     * Whether the first Activity, launched from jvm_vm.cpp, gets its next lifecycle step. One
     * that finished in onCreate is not started, and one that finished in onStart is not resumed,
     * as in ActivityThread. One that was cleared from the task inside a step was destroyed there
     * and gets nothing more. launchInternalActivity does the same for the others.
     */
    public static boolean launchGoesOn(Object activity) {
        if (!(activity instanceof android.app.Activity)) return true;
        return !((android.app.Activity) activity).isFinishing() && !sDestroyed.contains(activity);
    }

    public static void ensureResumed(Object activity) {
        if (activity == null) return;
        // An app that renames androidx.lifecycle keeps neither
        // getLifecycle() nor Lifecycle.Event by name, so the registry is told from its shape:
        // handleLifecycleEvent(Event) takes an enum of 7 constants and getCurrentState() returns
        // one of 5. Events go by ordinal, which renaming leaves alone.
        Object reg = null;
        try {
            Object lc = activity.getClass().getMethod("getLifecycle").invoke(activity);
            if (isLifecycleRegistry(lc)) reg = lc;
        } catch (Throwable ignored) {}
        if (reg == null) {
            for (Class<?> c = activity.getClass(); c != null && c != Object.class && reg == null;
                    c = c.getSuperclass()) {
                for (java.lang.reflect.Field f : c.getDeclaredFields()) {
                    if (java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
                    Object val;
                    try { f.setAccessible(true); val = f.get(activity); } catch (Throwable ignored) { continue; }
                    if (isLifecycleRegistry(val)) { reg = val; break; }
                }
            }
        }
        if (reg == null) return;
        try {
            java.lang.reflect.Method handle = findEventHandle(reg.getClass());
            java.lang.reflect.Method state = findStateGetter(reg.getClass());
            handle.setAccessible(true);
            state.setAccessible(true);
            Object cur = state.invoke(reg);
            // State ordinals: DESTROYED, INITIALIZED, CREATED, STARTED, RESUMED.
            int at = ((Enum<?>) cur).ordinal();
            if (at == 0 || at == 4) return;
            Object[] events = enumConstants(handle.getParameterTypes()[0]);
            // Event ordinals: ON_CREATE=0, ON_START=1, ON_RESUME=2. Send only the ones still owed.
            for (int i = at - 1; i <= 2; i++) {
                try { handle.invoke(reg, events[i]); } catch (Throwable ignored) {}
            }
            System.out.println("acl HostBootstrap: lifecycle " + cur + " -> " + state.invoke(reg));
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: ensureResumed skipped: " + t);
        }
    }

    // The constants of the enum `cls`, in order. Class.getEnumConstants calls the enum's values()
    // and throws where a code shrinker removed it because the app never calls it. They are then
    // read from the fields that hold them.
    private static Object[] enumConstants(Class<?> cls) {
        try {
            final Object[] all = cls.getEnumConstants();
            if (all != null) return all;
        } catch (RuntimeException | LinkageError noValues) {
            // Read from the fields.
        }
        final java.util.TreeMap<Integer, Object> byOrdinal = new java.util.TreeMap<>();
        try {
            for (java.lang.reflect.Field f : cls.getDeclaredFields()) {
                if (!java.lang.reflect.Modifier.isStatic(f.getModifiers())
                        || f.getType() != cls) continue;
                f.setAccessible(true);
                final Object v = f.get(null);
                if (v != null) byOrdinal.put(((Enum<?>) v).ordinal(), v);
            }
        } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
            return new Object[0];  // an enum that cannot be read is not the one looked for
        }
        return byOrdinal.values().toArray();
    }

    private static boolean isLifecycleRegistry(Object o) {
        return o != null && findEventHandle(o.getClass()) != null
                && findStateGetter(o.getClass()) != null;
    }

    // cls.getMethods(), or none: an app's own class may have a method of a later Android, with
    // a type (ComponentCaller, API 35) this one does not have.
    private static java.lang.reflect.Method[] publicMethods(Class<?> cls) {
        try {
            return cls.getMethods();
        } catch (LinkageError e) {
            return new java.lang.reflect.Method[0];
        }
    }

    // getCurrentState(): the no-argument method that returns an enum of the 5 Lifecycle.State
    // constants.
    private static java.lang.reflect.Method findStateGetter(Class<?> cls) {
        for (java.lang.reflect.Method m : publicMethods(cls)) {
            if (m.getParameterCount() != 0) continue;
            Class<?> rt = m.getReturnType();
            if (rt.isEnum() && enumConstants(rt).length == 5) return m;
        }
        return null;
    }

    // A LifecycleRegistry exposes exactly one method taking a single enum whose type has the 7
    // Lifecycle.Event constants (ON_CREATE..ON_ANY): that's handleLifecycleEvent(Event).
    private static java.lang.reflect.Method findEventHandle(Class<?> cls) {
        for (java.lang.reflect.Method m : publicMethods(cls)) {
            Class<?>[] p = m.getParameterTypes();
            if (p.length == 1 && p[0].isEnum()) {
                if (enumConstants(p[0]).length == 7) return m;
            }
        }
        return null;
    }

    // Instrumentation that suppresses activity launches. a4l has no ActivityManager to start another
    // activity (external file picker, browser, or a second in-app Activity), so execStartActivity
    // returning null makes startActivityForResult a no-op — no result is delivered and the app
    // survives the tap instead of NPE-ing on the missing ApplicationThread/ActivityManager.
    static final class NoopInstrumentation extends android.app.Instrumentation {
        // An intent targeting THIS app's own component is internal navigation (a splash routing to
        // the main Activity) -- launch it and present it, don't drop it. Everything else (ACTION_VIEW
        // to a browser, another package) a4l can't host, so suppress. Returns true if handled.
        private boolean routeInternal(android.content.Intent intent) {
            if (intent == null || sAppContext == null) return false;
            android.content.ComponentName cmp = intent.getComponent();
            String pkg = sAppContext.getPackageName();
            if (cmp == null) {
                // An address in a scheme of the app's own, or an action of its own, goes to the
                // Activity that takes it.
                final android.content.ComponentName takes = ownActivityFor(intent, false);
                return takes != null && launchInternalActivity(
                        new android.content.Intent(intent).setComponent(takes));
            }
            boolean ownComponent = pkg != null && pkg.equals(cmp.getPackageName());
            if (!ownComponent) return false;
            return launchInternalActivity(intent);
        }
        // MediaProjectionManager.createScreenCaptureIntent: Android's screen that asks whether the
        // app may record. a4l cannot record the desktop, so the answer is the user's "Cancel".
        private boolean isScreenCapture(android.content.Intent intent) {
            return intent != null && SCREEN_CAPTURE.equals(intent.getComponent());
        }
        private static final android.content.ComponentName SCREEN_CAPTURE =
                new android.content.ComponentName("com.android.systemui",
                        "com.android.systemui.media.MediaProjectionPermissionActivity");
        // `callerToken` is the starting activity's token and `requestCode` its startActivityForResult
        // code (-1 for a plain startActivity). Stash them so the launched activity's record can remember
        // who to return a result to (consumed in registerActivity). Cleared if the launch is suppressed.
        private android.app.Instrumentation.ActivityResult suppress(android.content.Intent intent,
                android.os.IBinder callerToken, int requestCode) {
            HostCalls.enforce(intent);  // throws to the caller, on its own thread
            // startActivity may be called from any thread, and the Activity is made on the main
            // one: an Activity cannot be constructed on a thread that has no Looper.
            if (android.os.Looper.myLooper() != android.os.Looper.getMainLooper()) {
                new android.os.Handler(android.os.Looper.getMainLooper()).post(
                        () -> suppress(intent, callerToken, requestCode));
                return null;
            }
            // Asked for by an Activity that is being brought back: started once it has been.
            if (sFinishing) {
                new android.os.Handler(android.os.Looper.getMainLooper()).post(
                        () -> suppress(intent, callerToken, requestCode));
                return null;
            }
            sPendingCallerToken = callerToken;
            sPendingRequestCode = requestCode;
            sPendingCaller = null;
            sPendingForward = intent != null && callerToken != null && (intent.getFlags()
                    & android.content.Intent.FLAG_ACTIVITY_FORWARD_RESULT) != 0
                    ? sByToken.get(callerToken) : null;
            if (routeInternal(intent)) return null;  // internal transition handled
            // The Files app, asked to open a documents provider of the app's own: a4l's. Made
            // whether or not it can be shown yet (before the app's first frame it cannot);
            // launchInternalActivity tells of a launch that failed.
            if (FilesActivity.wants(intent)) {
                launchInternalActivity(new android.content.Intent(intent).setClassName(
                        sAppContext.getPackageName(), FilesActivity.CLASS));
                return null;
            }
            // not launched; don't leak to the next
            sPendingCallerToken = null; sPendingRequestCode = -1; sPendingForward = null;
            if (isScreenCapture(intent)) {
                android.util.Log.i("acl", "screen capture asked; a4l has none, so declined");
                if (requestCode >= 0 && callerToken != null) {
                    // Posted: on Android the answer never comes inside startActivityForResult.
                    new android.os.Handler(android.os.Looper.getMainLooper()).post(
                            () -> resultFromElsewhere(callerToken, requestCode,
                                    android.app.Activity.RESULT_CANCELED, null));
                }
                return null;
            }
            // An Activity of another app, named: that app's to start.
            if (intent != null && intent.getComponent() != null && sAppContext != null
                    && AppServices.startActivityOf(sAppContext, intent,
                            callerFor(callerToken, requestCode))) return null;
            // An email launch (ACTION_SENDTO mailto:, or a SEND with recipients) -> the host's default
            // mail client via the xdg Email portal. Checked before Share so an email-share isn't
            // mistaken for a plain text share. Consumes the intent whether or not the portal succeeds.
            if (composeEmailFromIntent(intent)) return null;
            if (HostCalls.call(intent)) return null;
            // A Share (ACTION_SEND, or ACTION_CHOOSER wrapping it) has no other app to target on a4l,
            // but its text/URL is still useful — route it to the host clipboard so it can be pasted.
            String shared = extractShareText(intent);
            if (shared != null && !shared.isEmpty()) {
                PresentDriver.setClipboard(shared);      // always available to paste
                final String url = firstUrl(shared);
                // + open in the host handler, asked off this thread
                final boolean asked = url != null && askHost(() -> HostShare.openUri(url));
                System.out.println("acl HostBootstrap: Share -> host clipboard (" + shared.length()
                        + " chars)" + (asked ? " + portal OpenURI asked for " + url : ""));
                return null;
            }
            // A web link an Activity opens is opened as one opened from a Context is.
            if (openWebLink(intent)) return null;
            // The request to be exempted from battery optimization: every app already is (see
            // the "deviceidle" service), so there is nothing to ask.
            if (android.provider.Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS
                    .equals(intent.getAction())) {
                System.out.println("acl HostBootstrap: battery optimization exemption asked; "
                        + "every app is exempt");
                return null;
            }
            if (sAppContext != null
                    && HostPermissions.isSettingsPage(intent, sAppContext.getPackageName())) {
                // startActivityForResult gets its answer when the user is back, before onResume,
                // as on Android. On the main thread (settingsPageClosed).
                HostPermissions.openSettingsPage(sAppContext, sAppContext.getPackageName(),
                        () -> {
                            if (requestCode >= 0 && callerToken != null)
                                resultFromElsewhere(callerToken, requestCode,
                                        android.app.Activity.RESULT_CANCELED, null);
                        });
                return null;
            }
            if (sAppContext != null && BluetoothSwitch.isRequest(intent)) {
                BluetoothSwitch.request(sAppContext, on -> {
                    if (requestCode >= 0 && callerToken != null)
                        resultFromElsewhere(callerToken, requestCode,
                                on ? android.app.Activity.RESULT_OK
                                   : android.app.Activity.RESULT_CANCELED, null);
                });
                return null;
            }
            if (sAppContext != null && HostPermissions.isRoleRequest(intent)) {
                // RoleManager.createRequestRoleIntent: Android's screen asks the user and
                // answers RESULT_OK when the app has the role. The question is the desktop's.
                final String roleFor = sAppContext.getPackageName();
                final Thread asking = new Thread(() -> {
                    final boolean has =
                            HostPermissions.requestRole(sAppContext, roleFor, intent);
                    new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                        if (requestCode >= 0 && callerToken != null)
                            resultFromElsewhere(callerToken, requestCode,
                                    has ? android.app.Activity.RESULT_OK
                                        : android.app.Activity.RESULT_CANCELED, null);
                    });
                }, "a4l-role");
                asking.setDaemon(true);
                asking.start();
                return null;
            }
            if (android.provider.Settings.ACTION_ADD_ACCOUNT.equals(intent.getAction())
                    && addAccount(intent, callerToken, requestCode)) return null;
            // For another app, whichever of its Activities takes it.
            if (sAppContext != null && AppServices.startActivityOf(sAppContext, intent,
                    callerFor(callerToken, requestCode))) return null;
            System.out.println("acl HostBootstrap: startActivity suppressed (no external-activity host): " + intent);
            return null;
        }

        // Settings' "Add account" screen, asked for with the account types it may offer: there is
        // no choice to show where one of them is known, and its authenticator is run. The screen
        // that asked has its result when that is done.
        private boolean addAccount(android.content.Intent intent,
                android.os.IBinder callerToken, int requestCode) {
            final ActivityRecord caller = callerToken != null ? sByToken.get(callerToken) : null;
            final String[] asked = intent.getStringArrayExtra(
                    android.provider.Settings.EXTRA_ACCOUNT_TYPES);
            final android.accounts.AccountManager am =
                    android.accounts.AccountManager.get(sAppContext);
            if (caller == null || asked == null || am == null) return false;
            final java.util.Set<String> known = new java.util.HashSet<>();
            for (android.accounts.AuthenticatorDescription d : am.getAuthenticatorTypes())
                known.add(d.type);
            for (String type : asked) {
                if (!known.contains(type)) continue;
                android.util.Log.i("acl", "adding an account of " + type);
                am.addAccount(type, null, null, null, caller.activity, future -> {
                    int code = android.app.Activity.RESULT_CANCELED;
                    try {
                        if (future.getResult().containsKey(
                                android.accounts.AccountManager.KEY_ACCOUNT_NAME))
                            code = android.app.Activity.RESULT_OK;
                    } catch (Exception e) {
                        android.util.Log.i("acl", "no account of " + type + " added: " + e);
                    }
                    if (requestCode >= 0 && sByToken.get(callerToken) == caller)
                        deliverActivityResult(caller.activity, requestCode, code, null);
                }, new android.os.Handler(android.os.Looper.getMainLooper()));
                return true;
            }
            return false;
        }

        // Pull the shared text from a Share intent: EXTRA_TEXT of an ACTION_SEND, or of the wrapped
        // EXTRA_INTENT inside an ACTION_CHOOSER (Intent.createChooser). Returns null if not a text share.
        private String extractShareText(android.content.Intent intent) {
            if (intent == null) return null;
            try {
                android.content.Intent send = intent;
                if (android.content.Intent.ACTION_CHOOSER.equals(intent.getAction())) {
                    android.os.Parcelable p = intent.getParcelableExtra(android.content.Intent.EXTRA_INTENT);
                    if (p instanceof android.content.Intent) send = (android.content.Intent) p;
                }
                if (android.content.Intent.ACTION_SEND.equals(send.getAction())) {
                    CharSequence t = send.getCharSequenceExtra(android.content.Intent.EXTRA_TEXT);
                    if (t != null) return t.toString();
                }
            } catch (Throwable ignored) {}
            return null;
        }

        // The first http(s) URL token in a shared string (the whole text is usually just the URL, but
        // some apps prefix "Check out ...:"). Returns null if none — then only the clipboard is used.
        private String firstUrl(String text) {
            if (text == null) return null;
            for (String tok : text.split("\\s+")) {
                if (tok.startsWith("http://") || tok.startsWith("https://")) return tok;
            }
            return null;
        }
        @Override public android.app.Instrumentation.ActivityResult execStartActivity(
                android.content.Context who, android.os.IBinder contextThread, android.os.IBinder token,
                android.app.Activity target, android.content.Intent intent, int requestCode,
                android.os.Bundle options) {
            // A file to open or a place to save one: the desktop's file chooser answers.
            if (who instanceof android.app.Activity
                    && HostFiles.pick((android.app.Activity) who, null, intent, requestCode)) {
                return null;
            }
            return suppress(intent, token, requestCode);
        }
        @Override public android.app.Instrumentation.ActivityResult execStartActivity(
                android.content.Context who, android.os.IBinder contextThread, android.os.IBinder token,
                String target, android.content.Intent intent, int requestCode, android.os.Bundle options) {
            if (grantPermissionRequest(who, target, intent, requestCode)) return null;
            if (who instanceof android.app.Activity
                    && HostFiles.pick((android.app.Activity) who, target, intent, requestCode)) {
                return null;
            }
            return suppress(intent, token, requestCode);
        }

        // Activity.requestPermissions() does not call a service — it builds an ACTION_REQUEST_PERMISSIONS
        // intent and startActivityForResult()s the permission controller, then waits for the result to
        // come back through onRequestPermissionsResult(). a4l has no permission controller to launch, so
        // suppressing it silently leaves the app waiting forever: castlab's first screen requests
        // permissions inside a coroutine and sits on its loading spinner. Answer the request
        // directly with what checkSelfPermission returns for each name asked. For one the desktop has
        // no answer about, the user is asked first, with the desktop's dialog and on a thread of its
        // own (HostPermissions.request). Posted rather than called inline because the framework
        // finishes bookkeeping in requestPermissions() after this returns.
        //
        // The answer goes in through Activity.dispatchActivityResult, as the permission
        // controller's does: that is what ends the request. Activity refuses a second request
        // while one is open ("Can request only one set of permissions at a time") and answers it
        // with no names at all, so a result handed straight to onRequestPermissionsResult left
        // every later request refused. `target` says whose request it is, the activity's or one
        // of its fragments'.
        private boolean grantPermissionRequest(android.content.Context who, final String target,
                                               android.content.Intent intent, final int requestCode) {
            if (intent == null || !(who instanceof android.app.Activity)) return false;
            if (!"android.content.pm.action.REQUEST_PERMISSIONS".equals(intent.getAction())) return false;
            final String[] names = intent.getStringArrayExtra(
                    "android.content.pm.extra.REQUEST_PERMISSIONS_NAMES");
            if (names == null || names.length == 0) return false;
            final android.app.Activity a = (android.app.Activity) who;
            final String pkg = who.getPackageName();
            String[] inManifest = AppPackageManager.requestedPermissions();
            final java.util.Set<String> declared = inManifest == null
                    ? java.util.Collections.<String>emptySet()
                    : new java.util.HashSet<>(java.util.Arrays.asList(inManifest));
            if (!HostPermissions.mustAsk(names, pkg, declared)) {
                answerPermissionRequest(a, target, requestCode, names,
                        HostPermissions.results(names, pkg), false);
                return true;
            }
            final String label = HostPermissions.label(a, pkg);
            Thread asking = new Thread("a4l-permission") {
                @Override public void run() {
                    final int[] before = HostPermissions.results(names, pkg);
                    final int[] grants = HostPermissions.request(names, pkg, label, declared);
                    answerPermissionRequest(a, target, requestCode, names, grants,
                            HostPermissions.newlyGranted(before, grants));
                }
            };
            asking.setDaemon(true);
            asking.start();
            return true;
        }

        private static void answerPermissionRequest(final android.app.Activity a,
                final String target, final int requestCode, final String[] names,
                final int[] grants, final boolean changed) {
            int granted = 0;
            for (int grant : grants) {
                if (grant == android.content.pm.PackageManager.PERMISSION_GRANTED) granted++;
            }
            final android.content.Intent result =
                    new android.content.Intent("android.content.pm.action.REQUEST_PERMISSIONS");
            result.putExtra("android.content.pm.extra.REQUEST_PERMISSIONS_NAMES", names);
            result.putExtra("android.content.pm.extra.REQUEST_PERMISSIONS_RESULTS", grants);
            new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
                @Override public void run() {
                    if (a.isDestroyed()) return;  // gone while the user was asked
                    final ActivityRecord paused = changed ? pauseTop(a) : null;
                    java.lang.reflect.Method dispatch = null;
                    try {
                        dispatch = android.app.Activity.class.getDeclaredMethod(
                                "dispatchActivityResult", String.class, int.class, int.class,
                                android.content.Intent.class, String.class);
                        dispatch.setAccessible(true);
                    } catch (Throwable t) {
                        android.util.Log.w("acl", "no Activity.dispatchActivityResult: " + t);
                    }
                    try {
                        if (dispatch != null && target != null) {
                            dispatch.invoke(a, target, requestCode,
                                    android.app.Activity.RESULT_OK, result, "permissions");
                        } else {
                            a.onRequestPermissionsResult(requestCode, names, grants);
                        }
                    } catch (Throwable t) {
                        android.util.Log.w("acl", "onRequestPermissionsResult failed: "
                                + (t instanceof java.lang.reflect.InvocationTargetException
                                        ? t.getCause() : t));
                    }
                    resumeTop(paused);
                }
            });
            android.util.Log.i("acl", "requestPermissions: granted " + granted + " of "
                    + names.length + " permission(s)");
        }
        @Override public android.app.Instrumentation.ActivityResult execStartActivity(
                android.content.Context who, android.os.IBinder contextThread, android.os.IBinder token,
                String target, android.content.Intent intent, int requestCode, android.os.Bundle options,
                android.os.UserHandle user) {
            return suppress(intent, token, requestCode);
        }
    }

    // ── Overlay windows (Dialog / PopupWindow / Toast) ────────────────────────────────────────────
    // a4l runs a single Wayland surface for the Activity. A Dialog/PopupWindow adds its decor via
    // WindowManager.addView. AclWindowManager (below) intercepts that and records the decor here
    // instead of building a real ViewRootImpl; the present loop composites the list over the
    // Activity. Add order == Z order (last = topmost). removeView drops it (stops drawing).
    // WindowManagerImpl is final and WindowManagerGlobal's ctor private, so a4l can't intercept
    // addView — it reads WindowManagerGlobal.mViews (where addView lands the decor) live each frame.
    //
    // A window belongs to the Activity it was opened from, and is shown only while that Activity
    // is the top one: on Android a Dialog left open by an Activity that starts another is under
    // the new Activity, with it. Drawn regardless, it sat over the new screen and took its
    // touches. WhatsApp opens its transcript language screen from a bottom sheet and dismisses
    // the sheet when the Activity under it restarts: the sheet stayed over the language list,
    // and each tap on it opened the list again.
    private static final java.util.WeakHashMap<android.view.View, Boolean> sOverlayAttached =
            new java.util.WeakHashMap<>();

    // The Activity a window was opened from, or null for one opened from no Activity (a Toast,
    // a Service's window). A Dialog's window carries its Activity's token; a PopupWindow's
    // view has its anchor's context, which leads to the Activity.
    private static android.app.Activity overlayOwner(android.view.View v,
            android.view.WindowManager.LayoutParams lp) {
        if (lp.token != null) {
            for (ActivityRecord r : sTask) {
                if (r.token == lp.token) return r.activity;
            }
        }
        android.content.Context c = v.getContext();
        for (int depth = 0; c != null && depth < 16; depth++) {
            if (c instanceof android.app.Activity) return (android.app.Activity) c;
            if (!(c instanceof android.content.ContextWrapper)) break;
            c = ((android.content.ContextWrapper) c).getBaseContext();
        }
        return null;
    }

    public static void presentOverlays(android.graphics.Canvas canvas, int w, int h) {
        if (canvas == null) return;
        try {
            Class<?> wmgCls = Class.forName("android.view.WindowManagerGlobal");
            Object wmg = wmgCls.getMethod("getInstance").invoke(null);
            java.util.List<?> views = new java.util.ArrayList<>((java.util.List<?>) getField(wmgCls, wmg, "mViews"));
            java.util.List<?> params = new java.util.ArrayList<>((java.util.List<?>) getField(wmgCls, wmg, "mParams"));
            java.util.List<?> roots = new java.util.ArrayList<>((java.util.List<?>) getField(wmgCls, wmg, "mRoots"));
            if (OVERLAY_DIAG) {
                android.view.View md = currentTopDecorView();
                StringBuilder sig = new StringBuilder();
                for (int i = 0; i < views.size(); i++) {
                    android.view.View vv = (android.view.View) views.get(i);
                    android.view.WindowManager.LayoutParams pp = i < params.size()
                            ? (android.view.WindowManager.LayoutParams) params.get(i) : null;
                    sig.append(i).append(':').append(vv == null ? "null" : vv.getClass().getSimpleName());
                    sig.append('#').append(vv == null ? 0 : System.identityHashCode(vv));
                    if (vv != null && vv == md) sig.append("=TOPDECOR");
                    if (pp != null) sig.append('[').append(pp.width).append('x').append(pp.height)
                            .append(" type=").append(pp.type).append(" fl=0x").append(Integer.toHexString(pp.flags)).append(']');
                    sig.append(' ');
                }
                String s = sig.toString();
                if (!s.equals(sOverlayRosterSig)) {
                    sOverlayRosterSig = s;
                    System.err.println("acl OVERLAY_ROSTER (" + views.size() + " windows; topDecor#"
                            + (md == null ? 0 : System.identityHashCode(md)) + "): " + s);
                }
            }
            final java.util.ArrayList<ShownOverlay> shown = new java.util.ArrayList<>();
            final ActivityRecord topRecord = sTask.peek();
            final android.app.Activity topActivity = topRecord != null ? topRecord.activity : null;
            for (int i = 0; i < views.size() && i < params.size(); i++) {
                android.view.View v = (android.view.View) views.get(i);
                android.view.WindowManager.LayoutParams lp =
                        (android.view.WindowManager.LayoutParams) params.get(i);
                if (v == null || lp == null) continue;
                // Another Activity's window: under the top Activity, so not drawn and not touched.
                final android.app.Activity owner = overlayOwner(v, lp);
                if (owner != null && owner != topActivity) continue;
                // A window whose views are hidden (Dialog.hide() leaves the window added and its
                // decor GONE) is not shown, as the window manager does not show it, and takes no
                // touch or key. Drawn as nothing and counted as there, two dialogs Zoom had hidden
                // took every click on its home screen.
                if (v.getVisibility() != android.view.View.VISIBLE) continue;
                if (i < roots.size()) neuterViewRoot(roots.get(i));
                // Each time it is shown, not once for the view: a Dialog keeps its top view
                // over dismiss and show, and the dismiss detaches it (ViewRootImpl.doDie). Left
                // detached the second time, the dialog was drawn and touched, but a WebView in
                // it took itself for off screen: the agreement page of a game heard the tap on
                // Accept and never answered.
                if (!v.isAttachedToWindow()) attachDecorToWindow(v);
                sOverlayAttached.put(v, Boolean.TRUE);
                if ((lp.flags & 2 /*FLAG_DIM_BEHIND*/) != 0) {
                    int a = (int) (Math.max(0f, Math.min(1f, lp.dimAmount)) * 255f);
                    canvas.drawColor(a << 24);  // black scrim behind the dialog
                }
                android.graphics.Rect r = drawOverlayView(canvas, v, lp, w, h);
                if (r != null) shown.add(new ShownOverlay(v, r, lp.flags));
            }
            sShownOverlays = shown;
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: presentOverlays: " + t);
            if (sOverlayFailures++ < 3) t.printStackTrace();
        }
    }

    // The windows drawn in the last frame, bottom to top, with where each was placed, for input
    // routing. Written by presentOverlays and read by routeOverlayTouch, both on the main thread.
    private static final class ShownOverlay {
        final android.view.View view;
        final android.graphics.Rect rect;
        final boolean touchable;     // not FLAG_NOT_TOUCHABLE
        // Takes touches outside itself too: neither FLAG_NOT_TOUCH_MODAL nor FLAG_NOT_FOCUSABLE,
        // which turns FLAG_NOT_TOUCH_MODAL on whether or not it is set. A PopupWindow is not
        // focusable unless told to be; taken as modal, a tooltip took every touch on the screen.
        final boolean modal;
        final boolean watchOutside;  // FLAG_WATCH_OUTSIDE_TOUCH: told of a touch that lands elsewhere
        final boolean focusable;     // not FLAG_NOT_FOCUSABLE: takes keys and typed text
        final boolean keepsScreenOn; // FLAG_KEEP_SCREEN_ON
        ShownOverlay(android.view.View v, android.graphics.Rect r, int flags) {
            view = v; rect = r;
            touchable = (flags & 0x10) == 0;
            modal = (flags & 0x20) == 0 && (flags & 0x8) == 0;
            watchOutside = (flags & 0x40000) != 0;
            focusable = (flags & 0x8) == 0;
            keepsScreenOn = (flags & FLAG_KEEP_SCREEN_ON) != 0;
        }
    }

    // The window that takes keys and typed text, as the window manager gives them to the focused
    // window: the topmost of those over the Activity that can take focus, or null, and the
    // Activity's own window takes them. A Dialog's window can take focus; a PopupWindow's only
    // where it was made focusable, and a Toast's never. Taps went to a Dialog while keys and
    // typing went to the Activity under it, so the text field of a date dialog took none.
    public static android.view.View keyWindow() {
        final java.util.List<ShownOverlay> shown = sShownOverlays;
        for (int i = shown.size() - 1; i >= 0; i--) {
            if (shown.get(i).focusable) return shown.get(i).view;
        }
        return null;
    }

    // Back for a window over the Activity that takes keys: a Dialog's onBackPressed, which
    // cancels it where it is cancelable (and runs an androidx dialog's back callbacks), as
    // Android sends Back to the focused window; another window gets the key itself. False
    // when no such window is up, and Back is the Activity's.
    private static boolean backToKeyWindow() {
        final android.view.View w = keyWindow();
        if (w == null) return false;
        try {
            final Object window = getField(w.getClass(), w, "mWindow");
            final Object cb = window instanceof android.view.Window
                    ? ((android.view.Window) window).getCallback() : null;
            if (cb instanceof android.app.Dialog) {
                ((android.app.Dialog) cb).onBackPressed();
                return true;
            }
        } catch (Throwable ignored) {
            // not a DecorView: a PopupWindow's root
        }
        final long now = android.os.SystemClock.uptimeMillis();
        for (int action : new int[] {android.view.KeyEvent.ACTION_DOWN,
                                     android.view.KeyEvent.ACTION_UP}) {
            w.dispatchKeyEvent(new android.view.KeyEvent(now, now, action,
                    android.view.KeyEvent.KEYCODE_BACK, 0));
        }
        return true;
    }
    private static int sOverlayFailures;
    private static volatile java.util.List<ShownOverlay> sShownOverlays =
            java.util.Collections.emptyList();
    // The window the gesture under way went down in, and whether it is an overlay's gesture at
    // all: its moves and its up follow the down.
    private static android.view.View sTouchTarget;
    private static boolean sTouchInOverlay;

    // Overlay drop diagnostic (ACL_OVERLAY_DIAG=1): log only on a per-view DRAWN<->DROPPED transition
    // (the flicker signature) so it stays cheap even at the present loop's frame rate.
    private static final boolean OVERLAY_DIAG = System.getenv("ACL_OVERLAY_DIAG") != null
            && !System.getenv("ACL_OVERLAY_DIAG").isEmpty() && !"0".equals(System.getenv("ACL_OVERLAY_DIAG"));
    private static final java.util.Map<android.view.View, Integer> sOverlayDiagState =
            new java.util.WeakHashMap<>();
    private static volatile String sOverlayRosterSig = "";

    // The Activity window that has window focus: the one on screen. As the window manager does,
    // a window shown gets focus (its views see hasWindowFocus(), and its Activity is told,
    // onWindowFocusChanged(true)) and the one it replaces loses it. a4l told no window: a Unity
    // game's player resumes only once its Activity has focus as well as being resumed, and Gems
    // of War drew nothing. Main thread.
    private static android.view.View sFocusedDecor;

    static void giveWindowFocus(android.view.View decor) {
        if (decor == null || decor == sFocusedDecor) return;
        final android.view.View old = sFocusedDecor;
        sFocusedDecor = decor;
        if (old != null) setWindowFocus(old, false);
        setWindowFocus(decor, true);
        final android.view.View focus = decor.findFocus();
        serveView(focus != null ? focus : decor);
    }

    /**
     * Whether the keyboard is shown for the focused view: a text editor, and not a TextView
     * that turned the keyboard off for itself ({@code setShowSoftInputOnFocus(false)}), as
     * the display of a calculator with its own keys does. Android's Editor asks for the
     * keyboard on a touch only with that flag set; a4l shows it for the focused editor, so
     * it reads the flag here. From the present thread too (jvm_vm.cpp).
     */
    public static boolean wantsKeyboard(android.view.View focus) {
        final java.lang.ref.WeakReference<android.view.View> asked = sKeyboardAsked;
        final boolean wants = focus != null
                && ((asked != null && asked.get() == focus)
                        || (focus.onCheckIsTextEditor()
                                && (!(focus instanceof android.widget.TextView)
                                        || ((android.widget.TextView) focus)
                                                .getShowSoftInputOnFocus())));
        // Each change of the answer, with the view's class: what a report of a keyboard
        // that came or stayed away needs. The class only, never what the view holds.
        final String now = (focus == null ? "no view" : focus.getClass().getName())
                + (wants ? " takes text" : " takes none");
        if (!now.equals(sKeyboardSaid)) {
            sKeyboardSaid = now;
            android.util.Log.i("acl.present", "keyboard: the focus is on " + now);
        }
        if (!wants && IME_DIAG) imeDiag();
        return wants;
    }

    private static volatile String sKeyboardSaid;

    // The focused view when the app last asked for the keyboard, until the app hides it or
    // the view takes no text any more (input type 0). Flutter draws its fields in one view
    // that does not say it is a text editor, and asks for the keyboard itself: a4l's look
    // after each touch found no editor and sent the keyboard away again.
    private static volatile java.lang.ref.WeakReference<android.view.View> sKeyboardAsked;

    private static void keyboardAsked(boolean shown) {
        final android.view.View root = shown ? textWindow() : null;
        final android.view.View focus = root == null ? null : root.findFocus();
        sKeyboardAsked = focus == null ? null : new java.lang.ref.WeakReference<>(focus);
    }

    // ACL_IME_DIAG=1: with no keyboard wanted, say once a second at most what in the windows
    // could take text and why it has not the focus. Classes and flags only.
    private static final boolean IME_DIAG = "1".equals(System.getenv("ACL_IME_DIAG"));
    private static long sImeDiagAt;

    private static final java.util.HashMap<String, Long> sImeDiagCalls = new java.util.HashMap<>();

    /** ACL_IME_DIAG: a call the app made on the keyboard service or the insets host, by name,
     *  each name once a second at most. */
    static void imeDiagCall(String where, String name) {
        if (!IME_DIAG) return;
        final String key = where + "." + name;
        final long now = android.os.SystemClock.uptimeMillis();
        synchronized (sImeDiagCalls) {
            final Long last = sImeDiagCalls.get(key);
            if (last != null && now - last < 1000) return;
            sImeDiagCalls.put(key, now);
        }
        android.util.Log.i("acl.present", "keyboard diag: call " + key);
    }

    private static void imeDiag() {
        final long now = android.os.SystemClock.uptimeMillis();
        if (now - sImeDiagAt < 1000) return;
        sImeDiagAt = now;
        try {
            final StringBuilder sb = new StringBuilder("keyboard diag:");
            final java.util.List<ShownOverlay> shown = sShownOverlays;
            for (ShownOverlay s : shown) {
                sb.append(" over[").append(s.view.getClass().getName())
                        .append(s.focusable ? " focusable" : " not-focusable").append(']');
                imeDiagScan(s.view, sb, new int[]{0});
            }
            final android.view.View decor = sFocusedDecor;
            if (decor != null) {
                sb.append(" activity[touchMode=").append(decor.isInTouchMode())
                        .append(" windowFocus=").append(decor.hasWindowFocus()).append(']');
                imeDiagScan(decor, sb, new int[]{0});
            }
            android.util.Log.i("acl.present", sb.toString());
        } catch (Throwable t) {
            android.util.Log.i("acl.present", "keyboard diag: " + t);
        }
    }

    private static void imeDiagScan(android.view.View v, StringBuilder sb, int[] seen) {
        if (v == null || seen[0]++ > 4000) return;
        final String cls = v.getClass().getName();
        boolean editor = false;
        try { editor = v.onCheckIsTextEditor(); } catch (Throwable ignored) {}
        if (editor || cls.contains("ComposeView") || v.isFocused()) {
            String blocks = "";
            for (android.view.ViewParent p = v.getParent(); p instanceof android.view.ViewGroup;
                    p = p.getParent()) {
                if (((android.view.ViewGroup) p).getDescendantFocusability()
                        == android.view.ViewGroup.FOCUS_BLOCK_DESCENDANTS)
                    blocks = " blockedBy=" + p.getClass().getName();
            }
            sb.append(" {").append(cls).append(editor ? " EDITOR" : "")
                    .append(v.isFocused() ? " focused" : "")
                    .append(v.hasFocus() ? " hasFocus" : "")
                    .append(v.isFocusable() ? " focusable" : " not-focusable")
                    .append(v.isFocusableInTouchMode() ? " touchFocusable" : "")
                    .append(v.isShown() ? " shown" : " hidden")
                    .append(v.isAttachedToWindow() ? "" : " detached")
                    .append(' ').append(v.getWidth()).append('x').append(v.getHeight())
                    .append(blocks).append('}');
        }
        if (v instanceof android.view.ViewGroup) {
            final android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) imeDiagScan(g.getChildAt(i), sb, seen);
        }
    }

    /** The top view of the window that takes typed text: keyWindow, or the Activity's. */
    static android.view.View textWindow() {
        final android.view.View over = keyWindow();
        return over != null ? over : sFocusedDecor;
    }

    private static final Object IMM_LOCK = new Object();
    private static Object sImm;  // the app's InputMethodManager; under IMM_LOCK

    // The view that takes text, as InputMethodManager knows it: the focused view of the
    // focused window. Android's ViewRootImpl tells it on each focus change; a4l's stands in
    // for one and told it nothing, so no view was ever "served" and InputMethodManager
    // dropped every showSoftInput, hideSoftInputFromWindow and restartInput before it
    // reached a4l. An app that asks for the keyboard itself (the Play Store's search page,
    // which gives its field the focus after the tap that opened it) got none.
    //
    // The served view and the next one are set alike, so InputMethodManager.checkFocus finds
    // nothing to start. Main thread.
    static void serveView(android.view.View view) {
        if (view == null) return;
        try {
            final Object vri = android.view.View.class.getMethod("getViewRootImpl").invoke(view);
            if (vri == null) return;
            Object imm = view.getContext().getSystemService(
                    android.view.inputmethod.InputMethodManager.class);
            if (imm == null && sAppContext != null) {
                imm = sAppContext.getSystemService(
                        android.view.inputmethod.InputMethodManager.class);
            }
            final Object ctl = getField(vri.getClass(), vri, "mImeFocusController");
            if (imm == null || ctl == null) return;
            ctl.getClass().getMethod("setServedView", android.view.View.class).invoke(ctl, view);
            ctl.getClass().getMethod("setNextServedView", android.view.View.class)
                    .invoke(ctl, view);
            setField(android.view.inputmethod.InputMethodManager.class, imm, "mCurRootView", vri);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: serveView: " + t);
        }
    }

    // Touch mode, one state for the app as on Android: on at the start, as on a phone
    // (config_defaultInTouchMode), on again at each touch down, and off at a key that moves the
    // focus or types (ViewRootImpl.checkForLeavingTouchModeAndConsume). It was never on:
    // every window said it was worked with keys. A Compose screen then gives the focus to
    // whatever is tapped and draws it as focused, and the Play Store's search field did not
    // take the focus from the search button, so no keyboard came.
    private static volatile boolean sInTouchMode = true;

    static void applyTouchMode(android.view.View root) {
        if (root == null) return;
        final boolean on = sInTouchMode;
        try {
            final Object info = getField(android.view.View.class, root, "mAttachInfo");
            if (info == null) return;
            if (Boolean.valueOf(on).equals(getField(info.getClass(), info, "mInTouchMode"))) return;
            setField(info.getClass(), info, "mInTouchMode", on);
            final android.view.ViewTreeObserver obs = root.getViewTreeObserver();
            java.lang.reflect.Method m = android.view.ViewTreeObserver.class.getDeclaredMethod(
                    "dispatchOnTouchModeChanged", boolean.class);
            m.setAccessible(true);
            m.invoke(obs, on);
            if (!on) return;
            // ViewRootImpl.enterTouchMode: a focused view that does not keep the focus in touch
            // mode gives it to an ancestor that takes it after its descendants, or loses it.
            final android.view.View focused = root.findFocus();
            if (focused == null || focused.isFocusableInTouchMode()) return;
            android.view.ViewParent p = focused.getParent();
            while (p instanceof android.view.ViewGroup) {
                final android.view.ViewGroup g = (android.view.ViewGroup) p;
                if (g.getDescendantFocusability() == android.view.ViewGroup.FOCUS_AFTER_DESCENDANTS
                        && g.isFocusableInTouchMode()) {
                    g.requestFocus();
                    return;
                }
                if (g.isRootNamespace()) break;
                p = g.getParent();
            }
            focused.clearFocus();
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: touch mode: " + t);
        }
    }

    /** Called at a touch down (true) and at a key that leaves touch mode (false). */
    public static void setTouchMode(boolean on) {
        if (sInTouchMode == on) return;
        sInTouchMode = on;
        try {
            for (ActivityRecord r : sTask) {
                if (r.activity != null && r.activity.getWindow() != null)
                    applyTouchMode(r.activity.getWindow().peekDecorView());
            }
            for (ShownOverlay s : sShownOverlays) applyTouchMode(s.view);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: touch mode: " + t);
        }
    }

    /** A key about to go to the app: Android leaves touch mode at one that moves the focus
     *  or types. */
    public static void keyTouchMode(android.view.KeyEvent ev) {
        if (!sInTouchMode || ev == null) return;
        final int action = ev.getAction();
        if (action != android.view.KeyEvent.ACTION_DOWN
                && action != android.view.KeyEvent.ACTION_MULTIPLE) return;
        if ((ev.getFlags() & android.view.KeyEvent.FLAG_KEEP_TOUCH_MODE) != 0) return;
        boolean leave = false;
        switch (ev.getKeyCode()) {
            case android.view.KeyEvent.KEYCODE_DPAD_LEFT:
            case android.view.KeyEvent.KEYCODE_DPAD_RIGHT:
            case android.view.KeyEvent.KEYCODE_DPAD_UP:
            case android.view.KeyEvent.KEYCODE_DPAD_DOWN:
            case android.view.KeyEvent.KEYCODE_DPAD_CENTER:
            case android.view.KeyEvent.KEYCODE_PAGE_UP:
            case android.view.KeyEvent.KEYCODE_PAGE_DOWN:
            case android.view.KeyEvent.KEYCODE_MOVE_HOME:
            case android.view.KeyEvent.KEYCODE_MOVE_END:
            case android.view.KeyEvent.KEYCODE_TAB:
            case android.view.KeyEvent.KEYCODE_SPACE:
            case android.view.KeyEvent.KEYCODE_ENTER:
                leave = ev.hasNoModifiers();
                break;
            default:
                break;
        }
        if (!leave) leave = ev.getUnicodeChar() > 0;
        if (leave) setTouchMode(false);
    }

    private static void setWindowFocus(android.view.View decor, boolean focused) {
        try {
            final Object info = getField(android.view.View.class, decor, "mAttachInfo");
            if (info != null) setField(info.getClass(), info, "mHasWindowFocus", focused);
        } catch (Throwable ignored) {}
        try {
            decor.dispatchWindowFocusChanged(focused);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: window focus " + focused + ": " + t);
        }
        // And the listeners on the window, after its views, as ViewRootImpl does. Compose takes
        // the window's focus from there in newer versions, and starts no text field without it:
        // the keyboard stayed away from the Play Store's search field.
        try {
            final java.lang.reflect.Method tell = android.view.ViewTreeObserver.class
                    .getDeclaredMethod("dispatchOnWindowFocusChange", boolean.class);
            tell.setAccessible(true);
            tell.invoke(decor.getViewTreeObserver(), focused);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: window focus listeners: " + t);
        }
    }

    // Route a pointer event to the Dialog/PopupWindow windows over the Activity, as the window
    // manager does. A touch goes to the topmost window it lands in; failing that, to the topmost
    // modal window, which takes touches outside itself (that is how a touch beside a PopupWindow
    // dismisses it). Every window above the one that takes it, and every one when none does, is
    // sent ACTION_OUTSIDE if it asked to watch for that. The event is translated into the
    // window's own space, where a4l placed it. Returns true if a window took the gesture, so
    // the caller must NOT also deliver it to the Activity.
    //
    // Only the topmost window used to be asked. With a submenu open, a touch on the menu under
    // it went to the Activity, nothing told either popup of it, and both stayed up.
    public static boolean routeOverlayTouch(android.view.MotionEvent me) {
        final java.util.List<ShownOverlay> shown = sShownOverlays;
        final int action = me.getActionMasked();
        if (action != android.view.MotionEvent.ACTION_DOWN) {
            if (!sTouchInOverlay) return false;
            final android.view.View target = sTouchTarget;
            if (action == android.view.MotionEvent.ACTION_UP
                    || action == android.view.MotionEvent.ACTION_CANCEL) {
                sTouchInOverlay = false;
                sTouchTarget = null;
            }
            // A window that went away mid-gesture: the rest of the gesture is dropped.
            for (ShownOverlay s : shown) {
                if (s.view == target) { sendOverlayTouch(s, me, me.getAction()); break; }
            }
            return true;
        }
        sTouchInOverlay = false;
        sTouchTarget = null;
        setTouchMode(true);
        final int x = (int) me.getX(), y = (int) me.getY();
        int taker = -1;
        for (int i = shown.size() - 1; i >= 0 && taker < 0; i--) {
            final ShownOverlay s = shown.get(i);
            if (s.touchable && (s.rect.contains(x, y) || s.modal)) taker = i;
        }
        for (int i = shown.size() - 1; i > taker; i--) {
            final ShownOverlay s = shown.get(i);
            if (s.touchable && s.watchOutside)
                sendOverlayTouch(s, me, android.view.MotionEvent.ACTION_OUTSIDE);
        }
        if (taker < 0) return false;
        final ShownOverlay s = shown.get(taker);
        sTouchInOverlay = true;
        sTouchTarget = s.view;
        sendOverlayTouch(s, me, action);
        return true;
    }

    // The MotionEvent of one or more fingers on the touchscreen: each one's id, and x and y.
    // Native code calls it.
    static android.view.MotionEvent touchEvent(long downTime, long eventTime, int action,
            int[] ids, float[] xy) {
        final int n = ids.length;
        final android.view.MotionEvent.PointerProperties[] fingers =
                new android.view.MotionEvent.PointerProperties[n];
        final android.view.MotionEvent.PointerCoords[] at =
                new android.view.MotionEvent.PointerCoords[n];
        for (int i = 0; i < n; i++) {
            fingers[i] = new android.view.MotionEvent.PointerProperties();
            fingers[i].id = ids[i];
            fingers[i].toolType = android.view.MotionEvent.TOOL_TYPE_FINGER;
            at[i] = new android.view.MotionEvent.PointerCoords();
            at[i].x = xy[2 * i];
            at[i].y = xy[2 * i + 1];
            at[i].pressure = 1;
            at[i].size = 1;
        }
        return android.view.MotionEvent.obtain(downTime, eventTime, action, n, fingers, at,
                0, 0, 1, 1, TOUCHSCREEN_ID, 0, android.view.InputDevice.SOURCE_TOUCHSCREEN, 0);
    }

    private static void sendOverlayTouch(ShownOverlay s, android.view.MotionEvent me, int action) {
        final android.view.MotionEvent local = android.view.MotionEvent.obtain(me);
        try {
            local.setAction(action);
            local.offsetLocation(-s.rect.left, -s.rect.top);
            s.view.dispatchTouchEvent(local);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: routeOverlayTouch: " + t);
        } finally {
            local.recycle();
        }
    }

    // Stop a Dialog/Popup's real ViewRootImpl from running its own traversal (a4l drives render via
    // presentOverlays — measure/layout/draw the decor directly each frame). When the overlay's
    // ViewRootImpl schedules a traversal it (a) posts a Choreographer CALLBACK_TRAVERSAL that runs
    // performTraversals (which would fight a4l / draw to a surface a4l never gave it) and (b) posts a
    // main-looper SYNC BARRIER (mTraversalBarrier) that holds until doTraversal runs. So each frame we
    // CANCEL the pending traversal exactly the way doTraversal's cleanup would — remove the
    // Choreographer callback, remove the sync barrier, clear mTraversalScheduled — but WITHOUT running
    // performTraversals. Crucially this leaves NO lasting sync barrier: an earlier version set
    // mTraversalScheduled=TRUE and left a barrier posted for the overlay's whole lifetime, which
    // stranded every synchronous main-looper message — including a PopupWindow list item's postDelayed
    // performClick/pressed-state runnables, so menu items dispatched (consumed=true) but never
    // selected. And because mTraversalScheduled ends up FALSE, doDie -> unscheduleTraversals skips its
    // removeSyncBarrier(mTraversalBarrier) (no stale-token throw), so overlay removal still works.
    /**
     * Cancels the traversal each added window's ViewRootImpl has scheduled. The present loop
     * calls this every frame after the animation callbacks, which is where a view's
     * postInvalidateOnAnimation schedules one, and before the traversal callbacks are taken
     * up. A traversal that got to run would attach the window's views a second time with
     * ViewRootImpl's own AttachInfo: not hardware accelerated, and in a window that is not
     * visible, so a WebView there stops drawing.
     */
    static void cancelOverlayTraversals() {
        try {
            Class<?> wmgCls = Class.forName("android.view.WindowManagerGlobal");
            Object wmg = wmgCls.getMethod("getInstance").invoke(null);
            java.util.List<?> roots = (java.util.List<?>) getField(wmgCls, wmg, "mRoots");
            final java.util.List<Object> now =
                    roots != null ? new java.util.ArrayList<>(roots) : new java.util.ArrayList<>();
            // A window added or taken away changes the frame, though nothing in it has.
            if (!sameRoots(now, sLastRoots)) {
                sLastRoots = now;
                PresentDriver.viewInvalidated();
            }
            for (Object root : now) {
                sSeenRoots.put(root, Boolean.TRUE);
                neuterViewRoot(root);
            }
        } catch (Throwable ignored) {}
        clearLeftBarriers();
    }

    // The added windows' ViewRootImpls at the last frame. Main thread.
    private static java.util.List<Object> sLastRoots = new java.util.ArrayList<>();

    private static boolean sameRoots(java.util.List<Object> a, java.util.List<Object> b) {
        if (a.size() != b.size()) return false;
        for (int i = 0; i < a.size(); i++) {
            if (a.get(i) != b.get(i)) return false;
        }
        return true;
    }

    // Each window's ViewRootImpl a4l has cancelled traversals for, so that a barrier one left
    // behind can be named after the window has gone. Main thread.
    private static final java.util.WeakHashMap<Object, Boolean> sSeenRoots =
            new java.util.WeakHashMap<>();
    private static java.lang.reflect.Field sQueueHead, sMessageTarget;
    private static java.lang.reflect.Method sRemoveBarrier;
    private static int sBarriersTaken, sBarrierFailures;

    /**
     * Takes away a sync barrier at the head of the main thread's queue. Called right after
     * every window's pending traversal has been cancelled, and the windows a4l attached itself
     * never post one, so nothing is waiting on a barrier then: one still there was left by a
     * window whose traversal nothing will run, such as one taken away while its traversal was
     * pending. A barrier holds back every message that is not asynchronous. Frames and
     * scrolling went on, as they do not wait on one, but a tap finishes with a posted
     * View.performClick, and Spotify took no tap once one was left.
     */
    static void clearLeftBarriers() {
        try {
            final android.os.MessageQueue q = android.os.Looper.getMainLooper().getQueue();
            if (sQueueHead == null) {
                final java.lang.reflect.Field head =
                        android.os.MessageQueue.class.getDeclaredField("mMessages");
                head.setAccessible(true);
                final java.lang.reflect.Field target =
                        android.os.Message.class.getDeclaredField("target");
                target.setAccessible(true);
                final java.lang.reflect.Method remove = android.os.MessageQueue.class
                        .getDeclaredMethod("removeSyncBarrier", int.class);
                remove.setAccessible(true);
                sMessageTarget = target;
                sRemoveBarrier = remove;
                sQueueHead = head;
            }
            // A few at most a frame; another is taken on the next.
            for (int n = 0; n < 4; n++) {
                final int token;
                final long when;
                synchronized (q) {  // as MessageQueue itself locks
                    final android.os.Message m = (android.os.Message) sQueueHead.get(q);
                    if (m == null || sMessageTarget.get(m) != null) return;  // not a barrier
                    token = m.arg1;
                    when = m.getWhen();
                }
                sRemoveBarrier.invoke(q, token);
                if (sBarriersTaken++ < 10 || sBarriersTaken % 100 == 0) {
                    System.out.println("acl HostBootstrap: took away a sync barrier left on the main"
                            + " thread (token " + token + ", "
                            + (android.os.SystemClock.uptimeMillis() - when) + " ms old, "
                            + barrierOwner(token) + "); " + sBarriersTaken + " so far");
                }
            }
        } catch (Throwable t) {
            if (sBarrierFailures++ < 3) System.err.println("acl HostBootstrap: clearLeftBarriers: " + t);
        }
    }

    // The window whose ViewRootImpl last posted the barrier `token`, if a4l saw one.
    private static String barrierOwner(int token) {
        try {
            final Class<?> vriCls = Class.forName("android.view.ViewRootImpl");
            for (Object vri : new java.util.ArrayList<>(sSeenRoots.keySet())) {
                if (vri == null) continue;
                final Object b = getField(vriCls, vri, "mTraversalBarrier");
                if (!(b instanceof Integer) || (Integer) b != token) continue;
                final Object lp = getField(vriCls, vri, "mWindowAttributes");
                final CharSequence title = lp instanceof android.view.WindowManager.LayoutParams
                        ? ((android.view.WindowManager.LayoutParams) lp).getTitle() : null;
                final boolean removed = Boolean.TRUE.equals(getField(vriCls, vri, "mRemoved"));
                return "posted by window '" + title + "'" + (removed ? ", since removed" : "");
            }
        } catch (Throwable ignored) {}
        return "posted by no window a4l saw";
    }

    private static void neuterViewRoot(Object vri) {
        if (vri == null) return;
        try {
            Class<?> vriCls = Class.forName("android.view.ViewRootImpl");
            if (!Boolean.TRUE.equals(getField(vriCls, vri, "mTraversalScheduled"))) return;  // nothing pending
            // A view of the window asked to be drawn or laid out again: the frame is drawn,
            // as a4l draws added windows itself.
            PresentDriver.viewInvalidated();
            // Cancel the pending Choreographer traversal callback so performTraversals never runs.
            Object choreo = getField(vriCls, vri, "mChoreographer");
            Object traversalRunnable = getField(vriCls, vri, "mTraversalRunnable");
            if (choreo != null && traversalRunnable instanceof Runnable) {
                try {
                    java.lang.reflect.Method rm = choreo.getClass().getMethod(
                            "removeCallbacks", int.class, Runnable.class, Object.class);
                    rm.invoke(choreo, 3 /*Choreographer.CALLBACK_TRAVERSAL*/, traversalRunnable, null);
                } catch (Throwable ignored) {}
            }
            // Remove the sync barrier scheduleTraversals posted (else it strands sync messages).
            Object barrier = getField(vriCls, vri, "mTraversalBarrier");
            if (barrier instanceof Integer) {
                try {
                    android.os.MessageQueue mq = android.os.Looper.getMainLooper().getQueue();
                    java.lang.reflect.Method remove = android.os.MessageQueue.class.getDeclaredMethod(
                            "removeSyncBarrier", int.class);
                    remove.setAccessible(true);
                    remove.invoke(mq, ((Integer) barrier).intValue());
                } catch (Throwable ignored) {}
            }
            setField(vriCls, vri, "mTraversalScheduled", Boolean.FALSE);
        } catch (Throwable ignored) {}
    }

    // Measure/layout the overlay decor per its LayoutParams (MATCH/WRAP/exact + gravity) and draw it.
    // Measure/lay out/draw the overlay decor; returns the screen Rect it was placed at (for input
    // routing), or null if it had nothing to draw.
    private static android.graphics.Rect drawOverlayView(android.graphics.Canvas canvas, android.view.View v,
            android.view.WindowManager.LayoutParams lp, int w, int h) {
        final int MATCH = -1, WRAP = -2;
        // A sub-window (a PopupWindow's, types 1000-1999) is the size the app gave it, and a
        // size of 0 is no window at all: new PopupWindow(view) is 0x0 until it is sized. Measured
        // to its content instead, a 0-wide popup Zoom keeps over its home screen covered all of
        // it and took every click.
        final boolean sub = lp.type >= 1000 && lp.type <= 1999;
        int wspec = sub && lp.width == 0 ? 0 : measureSpec(lp.width, w, MATCH, WRAP);
        int hspec = sub && lp.height == 0 ? 0 : measureSpec(lp.height, h, MATCH, WRAP);
        final boolean didLayout = v.isLayoutRequested();
        v.measure(wspec, hspec);
        int mw = v.getMeasuredWidth(), mh = v.getMeasuredHeight();
        if (OVERLAY_DIAG) {
            int st = (mw <= 0 || mh <= 0) ? 0 : 1;
            Integer prev = sOverlayDiagState.get(v);
            if (prev == null || prev.intValue() != st) {
                sOverlayDiagState.put(v, Integer.valueOf(st));
                System.err.println("acl OVERLAY_DIAG: " + v.getClass().getName()
                        + " -> " + (st == 1 ? "DRAWN " + mw + "x" + mh : "DROPPED (measured " + mw + "x" + mh + ")")
                        + " wspec=" + android.view.View.MeasureSpec.toString(wspec)
                        + " hspec=" + android.view.View.MeasureSpec.toString(hspec)
                        + " lp=" + lp.width + "x" + lp.height);
            }
        }
        if (mw <= 0 || mh <= 0) return null;
        v.layout(0, 0, mw, mh);
        int gravity = lp.gravity == 0 ? android.view.Gravity.CENTER : lp.gravity;
        android.graphics.Rect out = new android.graphics.Rect();
        // A PopupWindow's x and y are in the window it was opened from. For one opened from
        // the Activity that is the screen; for one opened from another popup it is that popup.
        android.graphics.Rect frame = popupParentFrame(v);
        if (frame == null) frame = new android.graphics.Rect(0, 0, w, h);
        android.view.Gravity.apply(gravity, mw, mh, frame, lp.x, lp.y, out);
        noteWindowPosition(v, out.left, out.top);
        // The window's tree observer, as for the Activity's decor: a window that starts its
        // opening animation from a pre-draw listener never starts it otherwise. A listener that
        // cancels the draw leaves the window out of this frame.
        if (dispatchTreeObserver(v, didLayout)) return out;
        prepareTextureViews(v);
        int save = canvas.save();
        canvas.translate(out.left, out.top);
        v.draw(canvas);
        canvas.restoreToCount(save);
        return out;
    }

    // Where the window is on the screen, for View.getLocationOnScreen: ViewRootImpl writes it
    // to the AttachInfo from the frame the window manager gives it, and here there is neither.
    // Left at 0,0 a view in a popup reported its place in the popup as its place on the
    // screen, and a PopupWindow anchored to it (a submenu, a dropdown in a dialog) opened
    // there: as far up and left of its anchor as the first popup is from the corner.
    private static void noteWindowPosition(android.view.View decor, int left, int top) {
        try {
            final Object info = getField(android.view.View.class, decor, "mAttachInfo");
            if (info == null) return;
            final Class<?> aiCls = info.getClass();
            if (!Integer.valueOf(left).equals(getField(aiCls, info, "mWindowLeft")))
                setField(aiCls, info, "mWindowLeft", left);
            if (!Integer.valueOf(top).equals(getField(aiCls, info, "mWindowTop")))
                setField(aiCls, info, "mWindowTop", top);
        } catch (Throwable t) {
            if (sOverlayFailures++ < 3) System.err.println("acl HostBootstrap: window position: " + t);
        }
    }

    // The frame of the window a PopupWindow was opened from, when that is another overlay
    // window: the root of its anchor (showAsDropDown) or of its parent view (showAtLocation),
    // where noteWindowPosition last put it. Null for anything else, the Activity's own window
    // among them, which is the screen. PopupWindow works its position out against that root
    // because WindowManagerGlobal knows no window for the token it asks about.
    private static android.graphics.Rect popupParentFrame(android.view.View decor) {
        try {
            if (!"android.widget.PopupWindow$PopupDecorView".equals(decor.getClass().getName()))
                return null;
            final Object popup = getField(decor.getClass(), decor, "this$0");
            android.view.View root = null;
            for (String name : new String[] {"mAnchorRoot", "mParentRootView"}) {
                final Object ref = getField(android.widget.PopupWindow.class, popup, name);
                if (ref instanceof java.lang.ref.WeakReference)
                    root = (android.view.View) ((java.lang.ref.WeakReference<?>) ref).get();
                if (root != null) break;
            }
            if (root == null || root == decor || !Boolean.TRUE.equals(sOverlayAttached.get(root)))
                return null;
            final Object info = getField(android.view.View.class, root, "mAttachInfo");
            if (info == null) return null;
            final int left = (Integer) getField(info.getClass(), info, "mWindowLeft");
            final int top = (Integer) getField(info.getClass(), info, "mWindowTop");
            return new android.graphics.Rect(left, top, left + root.getWidth(), top + root.getHeight());
        } catch (Throwable t) {
            if (sOverlayFailures++ < 3) System.err.println("acl HostBootstrap: popup parent: " + t);
            return null;
        }
    }

    private static int measureSpec(int lpDim, int avail, int match, int wrap) {
        if (lpDim == match) return android.view.View.MeasureSpec.makeMeasureSpec(avail, android.view.View.MeasureSpec.EXACTLY);
        // WRAP_CONTENT, or an unsized window (<= 0): on device the WindowManagerService relayout
        // sizes the window; a4l's no-Binder session returns a 0 frame, so a Dialog's LayoutParams
        // stay 0x0. (Not a sub-window's: drawOverlayView keeps a popup's 0 as 0.) Measure the decor against the screen (AT_MOST) so the Compose/View content
        // reports its natural size instead of collapsing to EXACTLY(0).
        if (lpDim == wrap || lpDim <= 0) return android.view.View.MeasureSpec.makeMeasureSpec(avail, android.view.View.MeasureSpec.AT_MOST);
        return android.view.View.MeasureSpec.makeMeasureSpec(lpDim, android.view.View.MeasureSpec.EXACTLY);
    }

    // ── A layout asked for during layout ────────────────────────────────────────────────────
    // While Android's ViewRootImpl lays a window out it says it is in layout (View.isInLayout),
    // and View.requestLayout() then records the view that asks (requestLayoutDuringLayout). a4l
    // lays its windows out itself, and its ViewRootImpl never said so: a view that asked for a
    // layout during the pass had its request cleared when the pass returned through it, and was
    // laid out again only if something else asked. Android has many such things; a4l, which
    // never dispatches window insets, few. Spotify's video page gives its first page content
    // from ViewPager2's onPageSelected, which comes during RecyclerView's first layout, and
    // tells the adapter: the RecyclerView's request was lost, and the page stayed a skeleton.
    //
    // So, around each layout of a window a4l attached itself: its ViewRootImpl says it is in
    // layout, and afterwards each view that asked, still attached and not under a GONE view,
    // asks again, for the next frame's pass. Android drops such a request when nothing else
    // comes along; a4l asks once more, and a view that asks again during that pass is not
    // asked for again (no layout every frame for a view that always asks).
    private static java.lang.reflect.Field sInLayout, sLayoutRequesters;
    private static java.lang.reflect.Method sViewRootOf;
    private static final java.util.WeakHashMap<android.view.View, java.util.Set<android.view.View>>
            sAskedAgain = new java.util.WeakHashMap<>();
    private static int sLayoutRequestFailures;

    // Looked up once: a window is laid out every frame.
    private static Object hollowRootOf(android.view.View root) throws Exception {
        if (sViewRootOf == null) {
            sViewRootOf = android.view.View.class.getMethod("getViewRootImpl");
        }
        final Object vri = sViewRootOf.invoke(root);
        if (vri == null) return null;
        if (sInLayout == null) {
            final Class<?> vriCls = Class.forName("android.view.ViewRootImpl");
            final java.lang.reflect.Field requesters = vriCls.getDeclaredField("mLayoutRequesters");
            requesters.setAccessible(true);
            final java.lang.reflect.Field inLayout = vriCls.getDeclaredField("mInLayout");
            inLayout.setAccessible(true);
            sLayoutRequesters = requesters;
            sInLayout = inLayout;
        }
        return vri;
    }

    /** Before a4l lays out the window `root` is the top of. Main thread. */
    public static void layoutBegins(android.view.View root) {
        if (root == null || !(root.getParent() instanceof WindowParent)) return;
        try {
            final Object vri = hollowRootOf(root);
            if (vri == null) return;
            if (sLayoutRequesters.get(vri) == null) {
                sLayoutRequesters.set(vri, new java.util.ArrayList<android.view.View>());
            }
            sInLayout.setBoolean(vri, true);
        } catch (Throwable t) {
            if (sLayoutRequestFailures++ < 3)
                System.err.println("acl HostBootstrap: layoutBegins: " + t);
        }
    }

    /** After it. */
    public static void layoutEnds(android.view.View root) {
        if (root == null || !(root.getParent() instanceof WindowParent)) return;
        final java.util.List<android.view.View> asked;
        try {
            final Object vri = hollowRootOf(root);
            if (vri == null) return;
            sInLayout.setBoolean(vri, false);
            @SuppressWarnings("unchecked")
            final java.util.List<android.view.View> list =
                    (java.util.List<android.view.View>) sLayoutRequesters.get(vri);
            if (list == null || list.isEmpty()) {
                sAskedAgain.remove(root);
                return;
            }
            asked = new java.util.ArrayList<>(list);
            list.clear();
        } catch (Throwable t) {
            if (sLayoutRequestFailures++ < 3)
                System.err.println("acl HostBootstrap: layoutEnds: " + t);
            return;
        }
        final java.util.Set<android.view.View> before = sAskedAgain.get(root);
        final java.util.Set<android.view.View> now =
                java.util.Collections.newSetFromMap(new java.util.WeakHashMap<>());
        for (android.view.View v : asked) {
            if (v == null || !v.isAttachedToWindow() || underGone(v)) continue;
            now.add(v);
            if (before == null || !before.contains(v)) v.requestLayout();
        }
        sAskedAgain.put(root, now);
    }

    private static boolean underGone(android.view.View v) {
        Object p = v;
        while (p instanceof android.view.View) {
            final android.view.View at = (android.view.View) p;
            if (at.getVisibility() == android.view.View.GONE) return true;
            p = at.getParent();
        }
        return false;
    }

    public static void attachDecorToWindow(android.view.View decor) {
        if (decor == null) return;
        // Once only. A second attach makes a new AttachInfo and moves every view to it, and
        // what the first one holds is lost: the tree observer's listeners (a view registers
        // OnGlobalLayoutListener or OnPreDrawListener from its constructor or onAttachedToWindow)
        // are never called again. An Activity started from another's onCreate is attached when
        // it is launched, and was attached again when the present loop opened.
        if (decor.isAttachedToWindow()) return;
        try {
            android.content.Context ctx = decor.getContext();
            Class<?> dmgCls = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Object dmg = dmgCls.getMethod("getInstance").invoke(null);
            // Disable DisplayManagerGlobal's display-info PropertyInvalidatedCache: its nonce
            // lookup goes through a SystemProperties path that faults on this host, and any
            // Display.getRefreshRate/updateDisplayInfoLocked (e.g. RecyclerView.onAttachedToWindow)
            // would re-query through it. With the cache off, getDisplayInfo falls through to the
            // no-Binder IDisplayManager (→ null) and the Display keeps the DisplayInfo we set here.
            try { setField(dmgCls, dmg, "mDisplayCache", null); } catch (Throwable ignored) {}
            Class<?> diCls = Class.forName("android.view.DisplayInfo");
            Object di = buildDisplayInfo();  // Wayland output metrics + 60Hz mode
            Class<?> daCls = Class.forName("android.view.DisplayAdjustments");
            Object da = daCls.getConstructor().newInstance();
            android.view.Display display = (android.view.Display) android.view.Display.class
                    .getConstructor(dmgCls, int.class, diCls, daCls)
                    .newInstance(dmg, 0, di, da);
            // Build a View.AttachInfo directly rather than via ViewRootImpl (whose ctor pulls in
            // SurfaceControl + Binder relayout). No-Binder IWindowSession/IWindow + Callbacks; a
            // hollow ViewRootImpl (Unsafe-allocated, no ctor) satisfies the field without the
            // heavy setup. Enough for dispatchAttachedToWindow + a one-shot measure/layout/draw.
            Object session = noop(Class.forName("android.view.IWindowSession"));
            Object window = noop(Class.forName("android.view.IWindow"));
            Object callbacks = noop(Class.forName("android.view.View$AttachInfo$Callbacks"));
            Object vri = allocateHollow(Class.forName("android.view.ViewRootImpl"));
            // Seed the hollow ViewRootImpl fields the DecorView's attach touches: the window-
            // callback list; the running thread (checkThread); and pretend a traversal is already
            // scheduled so requestFitSystemWindows()'s scheduleTraversals() early-returns instead
            // of driving the real Choreographer/relayout path (a4l does its own measure/draw).
            Class<?> vriCls = Class.forName("android.view.ViewRootImpl");
            try { setField(vriCls, vri, "mWindowCallbacks", new java.util.ArrayList<>()); } catch (Throwable ignored) {}
            try { setField(vriCls, vri, "mThread", Thread.currentThread()); } catch (Throwable ignored) {}
            try { setField(vriCls, vri, "mTraversalScheduled", Boolean.TRUE); } catch (Throwable ignored) {}
            // Touch dispatch goes through View.removeCallbacks -> mViewRootImpl.mChoreographer
            // .removeCallbacks (e.g. Compose's AndroidComposeView.handleMotionEvent); the hollow
            // ViewRootImpl's mChoreographer is null -> NPE before hit-testing. Seed the main
            // thread's Choreographer so pointer events reach the Compose hit-test / onClick.
            try {
                setField(vriCls, vri, "mChoreographer",
                        android.view.Choreographer.getInstance());
            } catch (Throwable ignored) {}
            // Key dispatch: DecorView.superDispatchKeyEvent -> ViewRootImpl.dispatchUnhandledKeyEvent
            // -> mUnhandledKeyManager.dispatch(mView, event). The ctor-created final mUnhandledKeyManager
            // is skipped by the hollow allocate -> NPE that aborts the WHOLE key dispatch before the
            // focused view (an EditText) ever sees onKeyDown -> physical keyboard typing does nothing.
            // Seed a real one (a no-arg static inner class).
            try {
                Class<?> ukmCls = Class.forName("android.view.ViewRootImpl$UnhandledKeyManager");
                java.lang.reflect.Constructor<?> ukmCtor = ukmCls.getDeclaredConstructor();
                ukmCtor.setAccessible(true);
                setField(vriCls, vri, "mUnhandledKeyManager", ukmCtor.newInstance());
            } catch (Throwable ignored) {}
            // An input event handed back to the root is queued on its handler and taken up by
            // doProcessInputEvents, which uses these two before it looks for an input stage.
            // A WebView hands back each key event its page did not take
            // (WebViewClient.onUnhandledKeyEvent -> dispatchUnhandledInputEvent), and
            // BaseInputConnection.sendKeyEvent comes the same way (dispatchKeyFromIme). Left
            // null, every such key threw on the main loop, and typing into a page ended the
            // app. This root has no input stages, so the event ends there, not handled.
            for (String[] f : new String[][]{
                    {"mInputEventAssigner", "android.view.InputEventAssigner"},
                    {"mViewFrameInfo", "android.view.ViewFrameInfo"}}) {
                try {
                    setField(vriCls, vri, f[0],
                            Class.forName(f[1]).getDeclaredConstructor().newInstance());
                } catch (Throwable ignored) {}
            }
            // The ViewRootImpl ctor creates mImeFocusController (final); the hollow one skips it, so
            // a focus change during dispatchAttachedToWindow — View.onFocusChanged reaches
            // mViewRootImpl.getImeFocusController().onViewFocusChanged (View.java) — NPEs on the null
            // controller. A fullscreen GLSurfaceView decor (halma, doodledudette) takes focus on
            // attach, so it hits this. Seed a real one: onViewFocusChanged's getImmDelegate() resolves
            // (a4l maps getSystemService(InputMethodManager.class)) and isCurrentRootView() is false
            // (a4l never setCurrentRootView), so it early-returns without touching IME/Binder.
            try {
                Class<?> imefcCls = Class.forName("android.view.ImeFocusController");
                java.lang.reflect.Constructor<?> imefcCtor = imefcCls.getDeclaredConstructor(vriCls);
                imefcCtor.setAccessible(true);
                setField(vriCls, vri, "mImeFocusController", imefcCtor.newInstance(vri));
            } catch (Throwable ignored) {}
            // A text-input view (EditText) registers a stylus-handwriting area on attach:
            // View.updateHandwritingArea -> getViewRootImpl().getHandwritingInitiator()
            // .updateHandwritingAreasForView(this). The hollow ViewRootImpl's final mHandwritingInitiator
            // is null (ctor-created, skipped) -> NPE on attach. Seed it (API 33+; absent on older
            // frameworks -> caught): HandwritingInitiator(ViewConfiguration, InputMethodManager).
            try {
                Class<?> hiCls = Class.forName("android.view.HandwritingInitiator");
                java.lang.reflect.Constructor<?> hiCtor = hiCls.getDeclaredConstructor(
                        android.view.ViewConfiguration.class,
                        android.view.inputmethod.InputMethodManager.class);
                hiCtor.setAccessible(true);
                Object imm = ctx.getSystemService(android.view.inputmethod.InputMethodManager.class);
                setField(vriCls, vri, "mHandwritingInitiator",
                        hiCtor.newInstance(android.view.ViewConfiguration.get(ctx), imm));
            } catch (Throwable ignored) {}
            // SurfaceView.onAttachedToWindow calls getViewRootImpl().addSurfaceChangedCallback ->
            // mSurfaceChangedCallbacks.add, a final ArrayList the hollow ViewRootImpl leaves null.
            // Seed it so GLSurfaceView apps (halma, doodledudette) attach their decor.
            try {
                setField(vriCls, vri, "mSurfaceChangedCallbacks", new java.util.ArrayList<>());
            } catch (Throwable ignored) {}
            // Chromium's WindowAndroid.<init> (API-33 path) calls ViewRootImpl
            // .addOnBufferTransformHintChangedListener -> mTransformHintListeners.contains(), a
            // final ArrayList (added in Android 13) the hollow ViewRootImpl leaves null -> NPE in
            // AwContents.<init>, so a WebView hosted in a Compose AndroidView (e.g. Areada's book
            // reader) never initializes. Seed it (field absent on pre-T frameworks -> caught).
            try {
                setField(vriCls, vri, "mTransformHintListeners", new java.util.ArrayList<>());
            } catch (Throwable ignored) {}
            // A classic (XML-inflated / fragment) View hierarchy drives the real ViewRootImpl during
            // attach + traversal, unlike Compose (which draws through its own layers). These fields are
            // field-initialized in the ViewRootImpl ctor a4l skips, so a null one NPEs the traversal:
            // mHandler (ViewRootHandler.removeMessages), mInvalidateOnAnimationRunnable (.addView), and
            // the three ViewRootRectTracker fields (updateRectsForView). Seed them.
            // ViewRootImpl.getConfiguration() (reached from getWindowInsets → View.getRootWindowInsets,
            // e.g. androidx DrawerLayout.onLayout) dereferences mContext.getResources(); seed it.
            try { setField(vriCls, vri, "mContext", ctx); } catch (Throwable ignored) {}
            // ViewRootImpl.getDisplayId() dereferences mDisplay; the hollow ViewRootImpl leaves it
            // null. A WebView loadUrl triggers chromium's ImeAdapterImpl.onConnectedToRenderProcess ->
            // InputMethodManager.isActive() -> getFallbackInputMethodManagerIfNecessary() ->
            // ViewRootImpl.getDisplayId() -> NPE on the null mDisplay, which chromium's jni_android
            // CheckException turns into a FATAL abort (the WebView never loads). Seed the Display.
            try { setField(vriCls, vri, "mDisplay", buildDisplay()); } catch (Throwable ignored) {}
            // getWindowInsets() reads mWindowAttributes.type; seed a default LayoutParams.
            try {
                android.view.WindowManager.LayoutParams wa = new android.view.WindowManager.LayoutParams();
                wa.type = android.view.WindowManager.LayoutParams.TYPE_APPLICATION;
                setField(vriCls, vri, "mWindowAttributes", wa);
            } catch (Throwable ignored) {}
            // A Popup/DropdownMenu positions itself against the parent window's visible frame:
            // ViewRootImpl.getWindowVisibleDisplayFrame reads mTmpFrames.displayFrame. The hollow
            // ViewRootImpl has a null mTmpFrames (ctor-initialized, skipped by Unsafe) → NPE in
            // presentOverlays, so overflow menus / dropdowns / spinners never open. Seed a
            // ClientWindowFrames covering the display so the frame reads resolve.
            try {
                Class<?> cwf = Class.forName("android.window.ClientWindowFrames");
                Object frames = cwf.getConstructor().newInstance();
                for (String fld : new String[]{"frame", "displayFrame", "parentFrame"}) {
                    try {
                        Object r = cwf.getField(fld).get(frames);
                        if (r instanceof android.graphics.Rect)
                            ((android.graphics.Rect) r).set(0, 0, DISPLAY_W, windowHeight());
                    } catch (Throwable ignored) {}
                }
                setField(vriCls, vri, "mTmpFrames", frames);
            } catch (Throwable ignored) {}
            // The visible-insets/frame Rects some paths read directly off the ViewRootImpl.
            for (String rf : new String[]{"mWinFrame"}) {
                try { setField(vriCls, vri, rf, new android.graphics.Rect(0, 0, DISPLAY_W, windowHeight())); }
                catch (Throwable ignored) {}
            }
            try {
                setField(vriCls, vri, "mHandler",
                        innerInstance("android.view.ViewRootImpl$ViewRootHandler", vriCls, vri));
            } catch (Throwable ignored) {}
            try {
                setField(vriCls, vri, "mInvalidateOnAnimationRunnable",
                        innerInstance("android.view.ViewRootImpl$InvalidateOnAnimationRunnable", vriCls, vri));
            } catch (Throwable ignored) {}
            try {
                Class<?> rtCls = Class.forName("android.view.ViewRootRectTracker");
                java.lang.reflect.Constructor<?> rtCtor =
                        rtCls.getDeclaredConstructor(java.util.function.Function.class);
                rtCtor.setAccessible(true);
                java.util.function.Function<Object, Object> emptyRects = v -> new java.util.ArrayList<>();
                for (String f : new String[]{"mGestureExclusionTracker", "mKeepClearRectsTracker",
                                             "mUnrestrictedKeepClearRectsTracker"}) {
                    try { setField(vriCls, vri, f, rtCtor.newInstance(emptyRects)); } catch (Throwable ignored) {}
                }
            } catch (Throwable ignored) {}
            // View.getWindowInsetsController() -> mViewRootImpl.getInsetsController() (mInsetsController);
            // null on the hollow ViewRootImpl -> WindowInsetsControllerCompat.show() NPEs (apps drive
            // edge-to-edge / IME visibility from a LaunchedEffect on startup). Seed a real
            // InsetsController over a no-op InsetsController.Host so show/hide are safe no-ops (a4l has
            // no system bars/IME insets to animate).
            try {
                Class<?> hostCls = Class.forName("android.view.InsetsController$Host");
                // When the overlay requests the IME (a focusable Compose field / a sheet grabbing focus),
                // InsetsController.show(ime) -> ImeInsetsSourceConsumer.requestShow calls
                // host.getInputMethodManager().requestImeShow(...) — a null IMM here throws an UNCAUGHT
                // NPE inside the Choreographer doFrame callback, killing the Looper thread and the whole
                // app (the areada settings sheet "opens then vanishes"). Provide a PLAIN stub IMM: its
                // stub mService no-ops requestImeShow, so the null-check is satisfied WITHOUT actually
                // showing the IME. (Using the getSystemService IMM instead routes requestImeShow ->
                // setImeVisible, whose IME-inset animation makes the sheet toggle in/out — a slow flicker.)
                Object hostImm = null;
                try {
                    java.lang.reflect.Method csi = android.view.inputmethod.InputMethodManager.class
                            .getDeclaredMethod("createStubInstance", int.class, android.os.Looper.class);
                    csi.setAccessible(true);
                    hostImm = csi.invoke(null, 0 /* Display.DEFAULT_DISPLAY */, android.os.Looper.getMainLooper());
                } catch (Throwable ignored) {}
                if (hostImm == null) {  // fallback: any non-null IMM beats an NPE
                    try { hostImm = ctx.getSystemService(android.view.inputmethod.InputMethodManager.class); }
                    catch (Throwable ignored) {}
                }
                final Object fHostImm = hostImm;
                Object host = java.lang.reflect.Proxy.newProxyInstance(
                        hostCls.getClassLoader(), new Class<?>[]{hostCls},
                        (p, m, a) -> {
                            if (!"getHandler".equals(m.getName())
                                    && !"hasAnimationCallbacks".equals(m.getName()))
                                imeDiagCall("insets", m.getName());
                            switch (m.getName()) {
                                case "getHandler": return new android.os.Handler(android.os.Looper.getMainLooper());
                                case "hasAnimationCallbacks": return Boolean.FALSE;
                                case "getSystemBarsAppearance":
                                case "getSystemBarsBehavior": return 0;
                                case "dipToPx": return (a != null && a.length > 0) ? a[0] : Integer.valueOf(0);
                                case "updateRequestedVisibilities":
                                case "updateCompatSysUiVisibility": {
                                    // The app showed or hid a system bar through this controller.
                                    // One look, after the call that changed it returns.
                                    new android.os.Handler(android.os.Looper.getMainLooper())
                                            .post(() -> {
                                                final ActivityRecord top = sTask.peek();
                                                if (top != null && top.activity != null)
                                                    PresentDriver.setFullscreen(
                                                            hidesSystemBars(top.activity));
                                            });
                                    return null;
                                }
                                case "getRootViewTitle": return "acl";
                                case "getInputMethodManager": return fHostImm;
                                case "getWindowToken":
                                    // Asked for only where the app shows or hides the keyboard
                                    // through this controller (ImeInsetsSourceConsumer), as
                                    // Compose does for a field that takes the focus by itself:
                                    // the Play Store's search page. The request goes on to an
                                    // InputMethodManager that does nothing with it, and showing
                                    // and hiding as asked made a sheet toggle. So a4l looks
                                    // again at whether the focused view takes text, as after a
                                    // touch, once the call that asked has returned.
                                    PresentDriver.syncImeFocusSoon();
                                    return null;
                                default: return defaultValue(m.getReturnType());
                            }
                        });
                Object ic = Class.forName("android.view.InsetsController")
                        .getConstructor(hostCls).newInstance(host);
                setField(vriCls, vri, "mInsetsController", ic);
            } catch (Throwable ignored) {}
            android.os.Handler handler = new android.os.Handler(android.os.Looper.getMainLooper());
            Class<?> aiCls = Class.forName("android.view.View$AttachInfo");
            java.lang.reflect.Constructor<?> aiCtor = aiCls.getDeclaredConstructor(
                    Class.forName("android.view.IWindowSession"),
                    Class.forName("android.view.IWindow"),
                    android.view.Display.class,
                    Class.forName("android.view.ViewRootImpl"),
                    android.os.Handler.class,
                    Class.forName("android.view.View$AttachInfo$Callbacks"),
                    android.content.Context.class);
            aiCtor.setAccessible(true);
            Object attachInfo = aiCtor.newInstance(session, window, display, vri, handler, callbacks, ctx);
            // A non-null window token. View.getWindowToken() returns mAttachInfo.mWindowToken, and
            // several views GATE on it: ViewPager.populate() early-returns while getWindowToken()==null,
            // so the pager never instantiates its pages — the Telegram intro's ViewPager sat at
            // childViews=0 (adapter had 6 pages) and could not be swiped. a4l has no Binder window, but
            // a plain Binder is a valid IBinder and satisfies the non-null gate; populate() then runs on
            // the next measure and the pages (and swipe) come alive.
            try { setField(aiCls, attachInfo, "mWindowToken", new android.os.Binder()); } catch (Throwable ignored) {}
            // KeyEvent tracking state. The BACK key is delivered as a down+up pair; Activity.onKeyDown
            // (KEYCODE_BACK) calls event.startTracking() and onKeyUp fires onBackPressed() only if
            // event.isTracking() — which needs a non-null DispatcherState here (View.dispatchKeyEvent
            // passes mAttachInfo.mKeyDispatchState). Without it, startTracking is a no-op, the up isn't
            // tracked, onBackPressed never fires, and BACK/finish() → the task stack never pops.
            try {
                setField(aiCls, attachInfo, "mKeyDispatchState", new android.view.KeyEvent.DispatcherState());
            } catch (Throwable ignored) {}
            // a4l's present canvas is a hardware-accelerated RecordingCanvas over a GPU (Skia/Ganesh
            // → dma-buf) surface, so the view tree must believe it is hardware-accelerated. This is
            // what makes View.isHardwareAccelerated() true, so Jetpack Compose picks RenderNodeLayer
            // (recorded display lists replayed via Canvas.drawRenderNode) instead of a software
            // ViewLayer — a4l re-owns that RenderNode record/replay path in graphics_jni.
            try { setField(aiCls, attachInfo, "mHardwareAccelerated", Boolean.TRUE); } catch (Throwable ignored) {}
            // View.canHaveDisplayList() gates the hardware display-list path on
            // mAttachInfo.mThreadedRenderer != null. Without it, View.updateDisplayListIfDirty()
            // never records a RenderNode (Compose layers + classic View children draw empty), so
            // seed a hollow ThreadedRenderer purely to satisfy the non-null check — a4l drives its
            // own present loop and never calls into it (its record/replay is re-owned in graphics_jni).
            try {
                Object tr = allocateHollow(Class.forName("android.view.ThreadedRenderer"));
                // HardwareRenderer.registerAnimatingRenderNode reads mRootNode.mNativeRenderNode; the
                // hollow renderer (no ctor) leaves mRootNode null, so a RippleDrawable / reveal / AVD
                // animation NPEs mid-View.draw and aborts the whole frame (buttons stop responding
                // visually while a ripple is pending). Seed a real RootRenderNode so the register call
                // resolves to a4l's no-op native instead of dereferencing null.
                try {
                    Object rootNode = Class.forName("android.graphics.RenderNode")
                            .getConstructor(String.class).newInstance("acl$rt$root");
                    setField(Class.forName("android.graphics.HardwareRenderer"), tr, "mRootNode", rootNode);
                } catch (Throwable ignored) {}
                setField(aiCls, attachInfo, "mThreadedRenderer", tr);
            } catch (Throwable ignored) {}
            // The DecorView's attach calls back into mViewRootImpl.setOnContentApplyWindowInsets
            // Listener etc., which read the ViewRootImpl's own mAttachInfo — link them.
            try {
                setField(Class.forName("android.view.ViewRootImpl"), vri, "mAttachInfo", attachInfo);
            } catch (Throwable ignored) {
            }
            // The window's top view has a parent that is not a View, as on Android, where it is
            // the ViewRootImpl: without one no view in the window is shown (View.isShown). Set
            // before the attach, which tells a view it is visible only if it is shown. A window
            // added through WindowManager already has its ViewRootImpl.
            if (decor.getParent() == null) {
                try {
                    java.lang.reflect.Method assign = android.view.View.class.getDeclaredMethod(
                            "assignParent", android.view.ViewParent.class);
                    assign.setAccessible(true);
                    assign.invoke(decor, new WindowParent(decor));
                } catch (Throwable t) {
                    System.err.println("acl HostBootstrap: the window's top view has no parent: "
                            + t);
                }
            }
            java.lang.reflect.Method dispatch = android.view.View.class.getDeclaredMethod(
                    "dispatchAttachedToWindow", aiCls, int.class);
            dispatch.setAccessible(true);
            try {
                setField(aiCls, attachInfo, "mInTouchMode", sInTouchMode);
            } catch (Throwable ignored) {}
            dispatch.invoke(decor, attachInfo, 0 /* View.VISIBLE */);
            // AwContents (WebView) tracks window visibility via onWindowVisibilityChanged and DEFERS
            // its navigation's network fetch until the window is visible — dispatchAttachedToWindow
            // alone does not deliver that. Without it a WebView loadUrl sticks at progress=10
            // (navigation started, request never dispatched). Dispatch VISIBLE to the decor tree.
            try { decor.dispatchWindowVisibilityChanged(android.view.View.VISIBLE); }
            catch (Throwable ignored) {}
            // The view the focus moves to in this window is the one that takes text.
            try {
                decor.getViewTreeObserver().addOnGlobalFocusChangeListener(
                        (was, now) -> {
                            serveView(now);
                            // A focus that moved with no touch: to a field, or off one.
                            PresentDriver.syncImeFocusSoon();
                        });
            } catch (Throwable ignored) {}
            System.out.println("acl HostBootstrap: decor attached to window");
        } catch (Throwable t) {
            Throwable c = (t instanceof java.lang.reflect.InvocationTargetException
                    && t.getCause() != null) ? t.getCause() : t;
            System.err.println("acl HostBootstrap: attachDecorToWindow deferred: " + c);
        }
    }

    // DIAG (ACL_VIEWTREE_DIAG): dump the decor view tree — class, LTRB bounds, visibility,
    // clickable/enabled — so an input-routing gap (a custom View never getting onTouchEvent) can
    // be pinned to layout (0-size view => hit-test misses) vs. tree structure.
    public static void dumpViewTree(android.view.View v, int depth) {
        if (v == null) return;
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < depth; i++) sb.append("  ");
        sb.append(v.getClass().getName())
          .append(" [").append(v.getLeft()).append(',').append(v.getTop()).append(',')
          .append(v.getRight()).append(',').append(v.getBottom()).append(']')
          .append(" vis=").append(v.getVisibility())
          .append(" shown=").append(v.isShown())
          .append(" click=").append(v.isClickable())
          .append(" enabled=").append(v.isEnabled())
          // hscroll/vscroll = canScroll{Horizontally,Vertically}(-1),(+1): a ViewPager/scroller only
          // intercepts a drag in a direction it reports it CAN scroll — false,false means it won't
          // page/scroll no matter how far you drag (empty adapter / single page / wrong bounds).
          .append(" hscroll=").append(v.canScrollHorizontally(-1)).append(',').append(v.canScrollHorizontally(1))
          .append(" vscroll=").append(v.canScrollVertically(-1)).append(',').append(v.canScrollVertically(1))
          .append(" attached=").append(v.isAttachedToWindow());
        // What makes a view drawn but not seen: its alpha (and the alpha a transition gives
        // it), and a move or scale off its place. Only when not the default.
        if (v.getAlpha() != 1f) sb.append(" alpha=").append(v.getAlpha());
        if (v.getTransitionAlpha() != 1f) {
            sb.append(" transitionAlpha=").append(v.getTransitionAlpha());
        }
        if (v.getTranslationX() != 0f || v.getTranslationY() != 0f) {
            sb.append(" translation=").append(v.getTranslationX()).append(',')
              .append(v.getTranslationY());
        }
        if (v.getScaleX() != 1f || v.getScaleY() != 1f) {
            sb.append(" scale=").append(v.getScaleX()).append(',').append(v.getScaleY());
        }
        if (v.willNotDraw() && !(v instanceof android.view.ViewGroup)) sb.append(" willNotDraw");
        if (v.getId() != android.view.View.NO_ID) {
            try {
                sb.append(" id=").append(v.getResources().getResourceEntryName(v.getId()));
            } catch (RuntimeException e) {
                // An id set in code has no resource name.
            }
        }
        if (v.getClass().getName().contains("RecyclerView")) {
            try {
                Object ad = v.getClass().getMethod("getAdapter").invoke(v);
                sb.append(" [LIST adapter=").append(ad == null ? "null" : ad.getClass().getName());
                if (ad != null) {
                    sb.append(" count=").append(ad.getClass().getMethod("getItemCount").invoke(ad));
                }
                sb.append(']');
            } catch (ReflectiveOperationException e) {
                // getAdapter or getItemCount renamed: nothing to add.
            }
        }
        // Only when set: a view can be laid out and visible and still show nothing.
        if (v.getAlpha() != 1f) sb.append(" alpha=").append(v.getAlpha());
        if (v.getTranslationX() != 0f || v.getTranslationY() != 0f) {
            sb.append(" trans=").append(v.getTranslationX()).append(',').append(v.getTranslationY());
        }
        if (v.getScaleX() != 1f || v.getScaleY() != 1f) {
            sb.append(" scale=").append(v.getScaleX()).append(',').append(v.getScaleY());
        }
        if (v instanceof android.widget.ImageView) {
            android.graphics.drawable.Drawable d = ((android.widget.ImageView) v).getDrawable();
            sb.append(" drawable=").append(d == null ? "null" : d.getClass().getSimpleName()
                    + " " + d.getIntrinsicWidth() + "x" + d.getIntrinsicHeight());
        }
        if (v instanceof android.widget.TextView) {
            sb.append(" textLen=").append(((android.widget.TextView) v).length());
        }
        // A ViewPager with an adapter but no child views never populated its pages (nothing to swipe).
        if (v.getClass().getName().contains("ViewPager")) {
            try {
                Object ad = v.getClass().getMethod("getAdapter").invoke(v);
                int cnt = ad == null ? -1 : (Integer) ad.getClass().getMethod("getCount").invoke(ad);
                sb.append(" [PAGER adapter=").append(ad == null ? "null" : ad.getClass().getSimpleName())
                  .append(" count=").append(cnt)
                  .append(" childViews=").append(((android.view.ViewGroup) v).getChildCount())
                  .append(" curItem=").append(v.getClass().getMethod("getCurrentItem").invoke(v)).append(']');
            } catch (Throwable t) { sb.append(" [PAGER reflect-fail: ").append(t).append(']'); }
            // ViewPager2: the page it has selected, and whether it is still scrolling to one
            // (0 idle, 1 dragging, 2 settling). Its adapter is a RecyclerView one: no getCount.
            try {
                sb.append(" [PAGER2 currentItem=")
                  .append(v.getClass().getMethod("getCurrentItem").invoke(v))
                  .append(" scrollState=")
                  .append(v.getClass().getMethod("getScrollState").invoke(v)).append(']');
            } catch (Throwable ignored) {}
            if (v.getClass().getName().endsWith("ViewPager2")) dumpPagerFields(v);
        }
        System.out.println("acl viewtree: " + sb);
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) dumpViewTree(g.getChildAt(i), depth + 1);
        }
    }

    // DIAG (ACL_VIEWTREE_DIAG): what a ViewPager2 holds, one level down, by type, since an app's
    // build may rename its fields: each object it refers to, and in each list it holds (its
    // page callbacks), each element's class and fields. Primitive fields with their values,
    // object fields as set or null.
    private static void dumpPagerFields(Object pager) {
        try {
            for (java.lang.reflect.Field f : pager.getClass().getDeclaredFields()) {
                if (java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
                f.setAccessible(true);
                final Object o = f.get(pager);
                if (o == null || f.getType().isPrimitive()) continue;
                System.out.println("acl viewtree:   pager field " + f.getName() + ": "
                        + o.getClass().getName() + " " + describeFields(o));
                for (java.lang.reflect.Field g : o.getClass().getDeclaredFields()) {
                    if (java.lang.reflect.Modifier.isStatic(g.getModifiers())) continue;
                    g.setAccessible(true);
                    final Object l = g.get(o);
                    if (!(l instanceof java.util.List)) continue;
                    for (Object e : new java.util.ArrayList<Object>((java.util.List<?>) l)) {
                        System.out.println("acl viewtree:     list element " + (e == null ? "null"
                                : e.getClass().getName() + " " + describeFields(e)));
                    }
                }
            }
        } catch (Throwable t) {
            System.out.println("acl viewtree:   pager fields: " + t);
        }
    }

    private static String describeFields(Object o) {
        final StringBuilder b = new StringBuilder("{");
        for (Class<?> c = o.getClass(); c != null && c != Object.class
                && !c.getName().startsWith("android."); c = c.getSuperclass()) {
            for (java.lang.reflect.Field f : c.getDeclaredFields()) {
                if (java.lang.reflect.Modifier.isStatic(f.getModifiers())) continue;
                try {
                    f.setAccessible(true);
                    final Object v = f.get(o);
                    b.append(' ').append(f.getName()).append('=');
                    if (f.getType().isPrimitive()) b.append(v);
                    else b.append(v == null ? "null" : v.getClass().getSimpleName());
                } catch (Throwable ignored) {}
            }
        }
        return b.append(" }").toString();
    }

    static Object getField(Class<?> c, Object obj, String name) throws Exception {
        java.lang.reflect.Field f = c.getDeclaredField(name);
        f.setAccessible(true);
        return f.get(obj);
    }

    static void setField(Class<?> c, Object obj, String name, Object val) throws Exception {
        java.lang.reflect.Field f = c.getDeclaredField(name);
        f.setAccessible(true);
        f.set(obj, val);
    }

    // Instantiate a non-static inner class (its synthetic constructor takes the enclosing instance).
    private static Object innerInstance(String innerName, Class<?> outerCls, Object outer) throws Exception {
        java.lang.reflect.Constructor<?> c = Class.forName(innerName).getDeclaredConstructor(outerCls);
        c.setAccessible(true);
        return c.newInstance(outer);
    }

    static final class ViewContext extends ContextWrapper {
        private Resources.Theme theme;
        ViewContext() { super(null); }
        @Override public Resources getResources() { return Resources.getSystem(); }
        // getDisplayId() is @hide; overrides at runtime by signature. DEFAULT_DISPLAY = 0.
        public int getDisplayId() { return 0; }
        public int getAssociatedDisplayId() { return 0; }
        @Override public Object getSystemService(String name) {
            // PhoneWindow/setContentView needs a LayoutInflater (LayoutInflater.from →
            // getSystemService(LAYOUT_INFLATER_SERVICE)). Concrete impl is internal.
            if ("layout_inflater".equals(name)) {
                try {
                    return Class.forName("com.android.internal.policy.PhoneLayoutInflater")
                            .getConstructor(android.content.Context.class).newInstance(this);
                } catch (Throwable t) {
                    return null;
                }
            }
            return null;
        }
        // A real (empty) Theme from the system Resources — View/ViewGroup constructors call
        // context.obtainStyledAttributes(), which delegates to getTheme().
        @Override public Resources.Theme getTheme() {
            if (theme == null) theme = Resources.getSystem().newTheme();
            return theme;
        }
        @Override public android.os.Looper getMainLooper() {
            return android.os.Looper.getMainLooper();
        }
        @Override public android.content.pm.ApplicationInfo getApplicationInfo() {
            return new android.content.pm.ApplicationInfo();  // defaults (targetSdk etc.)
        }
    }

    // A no-op InvocationHandler returning type-appropriate defaults (false/0/null).
    // IMediaRouterService for MediaRouter2. Its constructor asks for the system's routes and
    // the system's routing session, and throws without them ("Null or empty
    // currentSystemRoutes. Something is wrong."): Spotify makes one once it is signed in.
    // What an app with no audio-routing permission is given on a device with nothing
    // attached (SystemMediaRoute2Provider's default route): one route, the device's own
    // output, and a session that has it selected. Its volume is fixed: the volume is the
    // host's to set. Everything else is the no-op it was.
    private static final String SYSTEM_ROUTE_PROVIDER =
            "com.android.server.media/.SystemMediaRoute2Provider";
    private static Object makeMediaRouterHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface}, (p, method, a) -> {
                    switch (method.getName()) {
                        case "getSystemRoutes": {
                            final java.util.ArrayList<android.media.MediaRoute2Info> routes =
                                    new java.util.ArrayList<>();
                            routes.add(new android.media.MediaRoute2Info.Builder(
                                    "DEFAULT_ROUTE", "Speaker")
                                    .setVolumeHandling(
                                            android.media.MediaRoute2Info.PLAYBACK_VOLUME_FIXED)
                                    .setType(android.media.MediaRoute2Info.TYPE_BUILTIN_SPEAKER)
                                    .addFeature(android.media.MediaRoute2Info.FEATURE_LIVE_AUDIO)
                                    .addFeature(android.media.MediaRoute2Info.FEATURE_LIVE_VIDEO)
                                    .addFeature(
                                            android.media.MediaRoute2Info.FEATURE_LOCAL_PLAYBACK)
                                    .setConnectionState(android.media.MediaRoute2Info
                                            .CONNECTION_STATE_CONNECTED)
                                    .setSystemRoute(true)
                                    .setProviderId(SYSTEM_ROUTE_PROVIDER)
                                    .build());
                            return routes;
                        }
                        case "getSystemSessionInfo":
                        case "getSystemSessionInfoForPackage":
                            return new android.media.RoutingSessionInfo.Builder(
                                    "SYSTEM_SESSION", "" /* clientPackageName */)
                                    .setProviderId(SYSTEM_ROUTE_PROVIDER)
                                    .setSystemSession(true)
                                    .addSelectedRoute("DEFAULT_ROUTE")
                                    .build();
                        default:
                            return defaultValue(method.getReturnType());
                    }
                });
    }

    private static Object noop(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    if ("getWindowId".equals(method.getName()))
                        return newWindowId(method.getReturnType());
                    if (BinderLink.TRACE
                            && sTraced.add(iface.getName() + "." + method.getName()))
                        android.util.Log.i("acl.binder", "no-op service: " + iface.getName()
                                + "." + method.getName());
                    return defaultValue(method.getReturnType());
                });
    }

    /**
     * The autofill service of a device that has none. It answers the receiver a call hands it:
     * AutofillManager blocks its caller, the main thread for most, 5 s for an answer.
     */
    private static Object noAutofill(Class<?> iface) {
        final Object none = noop(iface);
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    Object last = a == null || a.length == 0 ? null : a[a.length - 1];
                    if (last instanceof com.android.internal.os.IResultReceiver) {
                        // 0 is no, none and no flags; a session has an id of its own for none.
                        ((com.android.internal.os.IResultReceiver) last).send(
                                "startSession".equals(method.getName())
                                        ? android.view.autofill.AutofillManager.NO_SESSION : 0,
                                null);
                    }
                    return method.invoke(none, a);
                });
    }

    // What ACL_BINDER_TRACE has logged, so each is logged once.
    private static final java.util.Set<String> sTraced =
            java.util.concurrent.ConcurrentHashMap.newKeySet();

    // IWindowSession.getWindowId: an IWindowId with a binder of its own. View.getWindowId asks
    // once per window and keeps the answer, so one made per call is one per window, and two
    // WindowIds are equal exactly when they are the same window's. The default stand-in's
    // asBinder() is null, and WindowId.equals calls equals on it: a PopupWindow that ended its
    // exit transition while another window's was running died in Transition.forceToEnd with a
    // NullPointerException, half removed, and stayed on the screen.
    private static Object newWindowId(Class<?> iface) {
        final android.os.IBinder binder = new android.os.Binder();
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> "asBinder".equals(method.getName())
                        ? binder : defaultValue(method.getReturnType()));
    }

    // IBinders an app has written to a Parcel, by the handle written in their place
    // (binder_link_jni.cpp): in the process the handle reads back as the same object, and a
    // BinderLink turns it into an id of the link's own when the Parcel goes to another
    // process. Kept for the life of the process: the bytes of a Parcel can be read long after
    // they were written, and an app writes few distinct binders.
    private static final java.util.IdentityHashMap<android.os.IBinder, Long> sBinderHandles =
            new java.util.IdentityHashMap<android.os.IBinder, Long>();
    private static final java.util.ArrayList<android.os.IBinder> sBindersByHandle =
            new java.util.ArrayList<android.os.IBinder>();

    /** The handle for a binder, never 0. Called from Parcel.nativeWriteStrongBinder. */
    public static long binderHandle(android.os.IBinder binder) {
        synchronized (sBinderHandles) {
            Long handle = sBinderHandles.get(binder);
            if (handle == null) {
                sBindersByHandle.add(binder);
                handle = Long.valueOf(sBindersByHandle.size());  // 1-based; 0 is null
                sBinderHandles.put(binder, handle);
            }
            return handle;
        }
    }

    /** The binder a handle was given for, or null. Called from Parcel.nativeReadStrongBinder. */
    public static android.os.IBinder binderForHandle(long handle) {
        synchronized (sBinderHandles) {
            return handle >= 1 && handle <= sBindersByHandle.size()
                    ? sBindersByHandle.get((int) (handle - 1)) : null;
        }
    }

    // One PendingIntent the app made: what to send and how.
    private static final class IntentSenderRecord {
        int type;              // ActivityManager.INTENT_SENDER_*
        int requestCode;
        android.content.Intent intent;
        boolean immutable;     // made with FLAG_IMMUTABLE
        Object sender;         // the IIntentSender handed to the app
    }
    // Guarded by itself. An app makes these from any thread.
    private static final java.util.List<IntentSenderRecord> sIntentSenders =
            new java.util.ArrayList<IntentSenderRecord>();
    private static final int INTENT_SENDER_BROADCAST = 1, INTENT_SENDER_ACTIVITY = 2,
            INTENT_SENDER_SERVICE = 4, INTENT_SENDER_FOREGROUND_SERVICE = 5;

    // The notification id each foreground Service gave startForeground.
    private static final java.util.Map<android.content.ComponentName, Integer> sForegroundIds =
            new java.util.concurrent.ConcurrentHashMap<android.content.ComponentName, Integer>();

    // The binder of a PendingIntent another app made, which reached this one over a binder
    // link; null for one of this app's own or one from nowhere known.
    private static RemoteBinder remoteSender(Object sender) {
        if (!(sender instanceof android.os.IInterface)) return null;
        final android.os.IBinder b = ((android.os.IInterface) sender).asBinder();
        return b instanceof RemoteBinder ? (RemoteBinder) b : null;
    }

    private static IntentSenderRecord intentSenderFor(Object sender) {
        synchronized (sIntentSenders) {
            for (IntentSenderRecord r : sIntentSenders) if (r.sender == sender) return r;
        }
        return null;
    }

    // The IIntentSender of a PendingIntent this app made. A Binder of its own, so another app
    // that is given the PendingIntent can send it, and one that comes back is this one again.
    // Sent from there, it is still this app that sends the Intent, with what this app may do:
    // that is what a PendingIntent is for.
    private static final class OwnSender extends android.content.IIntentSender.Stub {
        @Override public void send(int code, android.content.Intent intent, String resolvedType,
                android.os.IBinder token, android.content.IIntentReceiver finished,
                String permission, android.os.Bundle options) {
            final android.os.IBinder to = options == null ? null : options.getBinder(RESULT_TO);
            if (to == null) {
                sendIntentSender(this, code, intent);
                return;
            }
            final String by = BinderLink.packageForUid(android.os.Binder.getCallingUid());
            final AppServices.Caller caller = new AppServices.Caller(to, by,
                    options.getString(RESULT_CLASS));
            if (!sendIntentSender(this, code, intent, 0, 0, null, -1, caller))
                caller.result(android.app.Activity.RESULT_CANCELED, null);
        }
    }

    // In the options of a send from another app: who waits for the result of the Activity it
    // starts (AppServices.ResultTo), and that Activity's class.
    private static final String RESULT_TO = "org.acl.result_to";
    private static final String RESULT_CLASS = "org.acl.result_class";

    // PendingIntent.getActivity/getBroadcast/getService. Two requests of the same kind, request
    // code and Intent (by filterEquals) are one PendingIntent, as on Android; the flags decide
    // whether the existing one is returned, updated, replaced or required.
    private static Object getIntentSender(int type, int requestCode,
            android.content.Intent[] intents, int flags) {
        if (intents == null || intents.length == 0 || intents[intents.length - 1] == null) {
            return null;
        }
        final android.content.Intent intent = intents[intents.length - 1];
        synchronized (sIntentSenders) {
            IntentSenderRecord found = null;
            for (IntentSenderRecord r : sIntentSenders) {
                if (r.type == type && r.requestCode == requestCode
                        && r.intent.filterEquals(intent)) {
                    found = r;
                    break;
                }
            }
            if ((flags & android.app.PendingIntent.FLAG_NO_CREATE) != 0) {
                return found != null ? found.sender : null;
            }
            if (found != null && (flags & android.app.PendingIntent.FLAG_CANCEL_CURRENT) != 0) {
                sIntentSenders.remove(found);
                found = null;
            }
            if (found != null) {
                if ((flags & android.app.PendingIntent.FLAG_UPDATE_CURRENT) != 0) {
                    found.intent = new android.content.Intent(intent);
                }
                return found.sender;
            }
            final IntentSenderRecord r = new IntentSenderRecord();
            r.type = type;
            r.requestCode = requestCode;
            r.intent = new android.content.Intent(intent);
            r.immutable = (flags & android.app.PendingIntent.FLAG_IMMUTABLE) != 0;
            r.sender = new OwnSender();
            sIntentSenders.add(r);
            return r.sender;
        }
    }

    // PendingIntent.send. The Intent goes out on the main thread. One that another app made is
    // sent by that app. Returns false for a sender that is unknown or cancelled, or whose app
    // has ended. What is sent with one that is immutable (`fillIn`) is left out, as on Android.
    // `code` is the result code a broadcast's receivers get.
    private static boolean sendIntentSender(Object sender, int code,
            android.content.Intent fillIn) {
        return sendIntentSender(sender, code, fillIn, 0, 0, null, -1, null);
    }

    // The flags in `flagsMask` are set as `flagsValues` has them (Activity.startIntentSender).
    // `resultTo`, where `requestCode` is not negative, is the Activity that waits for a result:
    // it. `caller` is one in the app that sent it from there.
    private static boolean sendIntentSender(Object sender, int code,
            android.content.Intent fillIn, int flagsMask, int flagsValues,
            android.os.IBinder resultTo, int requestCode, AppServices.Caller caller) {
        final IntentSenderRecord r = intentSenderFor(sender);
        if (r == null && remoteSender(sender) != null) {
            try {
                final AppServices.Caller waits = callerFor(resultTo, requestCode);
                android.os.Bundle options = null;
                if (waits != null) {
                    options = new android.os.Bundle();
                    options.putBinder(RESULT_TO, waits.resultTo);
                    options.putString(RESULT_CLASS, waits.cls);
                }
                final android.content.IIntentSender to = (android.content.IIntentSender) sender;
                to.send(code, fillIn, null, null, null, null, options);
                // Canceled when the app that made it ends with no result sent.
                if (waits != null)
                    ((AppServices.ResultTo) waits.resultTo).waitFor(to.asBinder());
                return true;
            } catch (android.os.RemoteException e) {
                return false;
            }
        }
        final AppContext ctx = sAppContext;
        if (r == null || ctx == null) return false;
        final android.content.Intent intent;
        final int type;
        synchronized (sIntentSenders) {
            intent = new android.content.Intent(r.intent);
            type = r.type;
        }
        if (fillIn != null && !r.immutable) {
            // One that came from another app is read with this app's classes.
            fillIn.setExtrasClassLoader(ctx.getClassLoader());
            intent.fillIn(fillIn, 0);
        }
        if (!r.immutable) {
            final int mask = flagsMask & ~android.content.Intent.IMMUTABLE_FLAGS;
            intent.setFlags((intent.getFlags() & ~mask) | (flagsValues & mask));
        }
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            try {
                if (caller != null) {
                    startForCaller(ctx, type, intent, caller);
                    return;
                }
                switch (type) {
                    case INTENT_SENDER_BROADCAST:
                        ctx.send(intent, code);
                        break;
                    case INTENT_SENDER_ACTIVITY:
                        if (requestCode >= 0 && sByToken.containsKey(resultTo)) {
                            new NoopInstrumentation().suppress(intent, resultTo, requestCode);
                            break;
                        }
                        intent.addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK);
                        ctx.startActivity(intent);
                        break;
                    case INTENT_SENDER_SERVICE:
                    case INTENT_SENDER_FOREGROUND_SERVICE:
                        ctx.startService(intent);
                        break;
                    default:
                        System.err.println("acl HostBootstrap: PendingIntent kind " + type
                                + " not sent");
                }
            } catch (RuntimeException e) {
                System.err.println("acl HostBootstrap: PendingIntent send failed: " + e);
            }
        });
        return true;
    }

    // A PendingIntent of this app's that another app sent for a result, on the main thread. Only
    // an Activity gives one. This app starts it, whoever sent it, so it need not be exported.
    private static void startForCaller(AppContext ctx, int type, android.content.Intent intent,
            AppServices.Caller caller) {
        final String pkg = ctx.getPackageName();
        boolean sent = false;
        try {
            if (type != INTENT_SENDER_ACTIVITY) {
                if (type == INTENT_SENDER_BROADCAST) ctx.send(intent, 0);
                else ctx.startService(intent);
            } else if (AppServices.startActivityOf(ctx, intent, caller)) {
                sent = true;
            } else {
                if (intent.getComponent() == null) {
                    final android.content.pm.ResolveInfo r =
                            ctx.getPackageManager().resolveActivity(intent, 0);
                    if (r != null && r.activityInfo != null
                            && pkg.equals(r.activityInfo.packageName)) {
                        intent.setComponent(new android.content.ComponentName(pkg,
                                r.activityInfo.name));
                    }
                }
                final String name = intent.getComponent() == null ? null
                        : activityClass(intent.getComponent().getClassName());
                final String proc = name == null ? null : otherProcess(name, pkg);
                if (proc != null) {
                    sent = AppServices.startActivityIn(ctx, intent, name, proc, caller);
                } else {
                    sent = true;  // it answers for one that does not start too
                    startRoutedActivity(intent, true, pkg, caller);
                }
            }
        } finally {
            if (!sent) caller.result(android.app.Activity.RESULT_CANCELED, null);
        }
    }

    // ActivityManager.getMemoryInfo: the host's memory, from /proc/meminfo. Left to the default
    // every field was 0, and an app that checks for room before a large allocation found none:
    // WhatsApp sizes its speech model against availMem and gave up on every transcription
    // ("transcription failed status=17"). The low-memory threshold is a sixteenth of the total;
    // the host has no figure of its own for it.
    private static void fillMemoryInfo(android.app.ActivityManager.MemoryInfo info) {
        if (info == null) return;
        long total = 0, avail = 0;
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/proc/meminfo"))) {
            String line;
            while ((line = r.readLine()) != null && (total == 0 || avail == 0)) {
                final boolean isTotal = line.startsWith("MemTotal:");
                if (!isTotal && !line.startsWith("MemAvailable:")) continue;
                // "MemTotal:       63365608 kB"
                final String[] f = line.trim().split("\\s+");
                if (f.length < 2) continue;
                final long bytes = Long.parseLong(f[1]) * 1024L;
                if (isTotal) total = bytes; else avail = bytes;
            }
        } catch (java.io.IOException | NumberFormatException e) {
            android.util.Log.w("acl", "getMemoryInfo: /proc/meminfo: " + e);
        }
        info.totalMem = total;
        info.availMem = avail;
        info.threshold = total / 16;
        info.lowMemory = avail < info.threshold;
    }

    // IActivityManager. PendingIntents are kept and sent in this process, and a foreground
    // Service's notification goes to the desktop; everything else defaults (an empty process
    // list and the like, enough for the probes apps make at start).
    // IWindowManager. The animation scales are 1: WindowManagerGlobal hands
    // getCurrentAnimatorScale() to ValueAnimator.setDurationScale the first time anything asks
    // for the window manager, and the default 0 made every animator in the app end on its
    // first frame. A window drew the first frame of its opening transition and then its last:
    // WhatsApp's overflow menu showed for one frame as a grey sliver over the toolbar, where
    // its reveal starts from, before it appeared whole. Everything else defaults as before.
    private static Object makeWindowManagerHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    switch (method.getName()) {
                        case "getCurrentAnimatorScale":
                        case "getAnimationScale":   // (which)
                            return 1.0f;
                        case "getAnimationScales":
                            return new float[] {1.0f, 1.0f, 1.0f};  // window, transition, animator
                        default:
                            return defaultValue(method.getReturnType());
                    }
                });
    }

    // The app's processes that run: those registered with the app broker (one a4l run each),
    // or this one alone without a broker. Android lists the calling app's own processes only.
    // Zoom looks for its ":conf" process here before it routes a meeting to it.
    static java.util.List<android.app.ActivityManager.RunningAppProcessInfo>
            runningAppProcesses() {
        final String pkg = sAppContext != null ? sAppContext.getPackageName() : null;
        final java.util.List<android.app.ActivityManager.RunningAppProcessInfo> out =
                new java.util.ArrayList<>();
        if (pkg == null) return out;
        final String self = processName(pkg);
        final int myPid = android.os.Process.myPid();
        final Object[] listed = BinderLink.processes();
        boolean sawSelf = false;
        if (listed != null) {
            for (int i = 0; i + 1 < listed.length; i += 2) {
                final String name = (String) listed[i];
                final int pid = (Integer) listed[i + 1];
                sawSelf |= name.equals(self);
                out.add(processInfo(name, pid, pkg, name.equals(self)));
            }
        }
        if (!sawSelf) out.add(0, processInfo(self, myPid, pkg, true));
        return out;
    }

    private static android.app.ActivityManager.RunningAppProcessInfo processInfo(String name,
            int pid, String pkg, boolean self) {
        final android.app.ActivityManager.RunningAppProcessInfo info =
                new android.app.ActivityManager.RunningAppProcessInfo(name, pid,
                        new String[] {pkg});
        info.uid = android.os.Process.myUid();
        // This one is in front where it has an Activity; the others serve it.
        info.importance = self && !sTask.isEmpty()
                ? android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND
                : android.app.ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE;
        return info;
    }

    private static Object makeActivityManagerHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    switch (method.getName()) {
                        case "getRunningAppProcesses":
                            return runningAppProcesses();
                        case "finishReceiver":  // (who, code, data, extras, abort, flags)
                            AppBroadcasts.finished(a[0], a[1], a[2], a[3], a[4]);
                            return null;
                        case "getMemoryInfo":
                            fillMemoryInfo((android.app.ActivityManager.MemoryInfo) a[0]);
                            return null;
                        case "getIntentSender":
                            // (type, pkg, token, resultWho, requestCode, intents, types, flags, ...)
                            return getIntentSender((Integer) a[0], (Integer) a[4],
                                    (android.content.Intent[]) a[5], (Integer) a[7]);
                        case "getIntentSenderWithFeature":
                            // (type, pkg, feature, token, resultWho, requestCode, intents, types,
                            //  flags, ...)
                            return getIntentSender((Integer) a[0], (Integer) a[5],
                                    (android.content.Intent[]) a[6], (Integer) a[8]);
                        case "sendIntentSender":
                            // (target, token, code, intent, ...). 0 is ActivityManager's
                            // START_SUCCESS, -96 its START_CANCELED.
                            return sendIntentSender(a[0], (Integer) a[2],
                                    (android.content.Intent) a[3]) ? 0 : -96;
                        case "cancelIntentSender": {
                            final IntentSenderRecord r = intentSenderFor(a[0]);
                            if (r != null) {
                                synchronized (sIntentSenders) { sIntentSenders.remove(r); }
                            }
                            return null;
                        }
                        case "getPackageForIntentSender": {
                            if (intentSenderFor(a[0]) != null)
                                return sAppContext != null ? sAppContext.getPackageName() : null;
                            final RemoteBinder rb = remoteSender(a[0]);
                            return rb != null ? BinderLink.packageForUid(rb.link.peerUid()) : null;
                        }
                        case "getInfoForIntentSender": {
                            // What PendingIntent.getCreatorPackage, getCreatorUid, isImmutable
                            // and isActivity/isBroadcast/isService read. One that was cancelled
                            // still names the app; its kind is no longer known (0,
                            // INTENT_SENDER_UNKNOWN). One from another app (it came over a
                            // binder link) is that app's: the app on the other side of the
                            // link made it. Its kind and whether it is immutable are not
                            // known here (0, false).
                            final IntentSenderRecord r = intentSenderFor(a[0]);
                            final RemoteBinder rb = r == null ? remoteSender(a[0]) : null;
                            if (rb != null) {
                                final int uid = rb.link.peerUid();
                                return new android.app.ActivityManager.PendingIntentInfo(
                                        BinderLink.packageForUid(uid), uid, false, 0);
                            }
                            final String pkg =
                                    sAppContext != null ? sAppContext.getPackageName() : null;
                            return new android.app.ActivityManager.PendingIntentInfo(pkg,
                                    android.os.Process.myUid(), r != null && r.immutable,
                                    r != null ? r.type : 0);
                        }
                        case "isIntentSenderAnActivity": {
                            final IntentSenderRecord r = intentSenderFor(a[0]);
                            return r != null && r.type == INTENT_SENDER_ACTIVITY;
                        }
                        case "setServiceForeground": {
                            // (component, token, id, notification, flags, type).
                            // stopForeground sends id 0 and no notification; flag 1
                            // (STOP_FOREGROUND_REMOVE) takes the notification down too.
                            final android.content.ComponentName cn =
                                    (android.content.ComponentName) a[0];
                            final android.app.Notification n = (android.app.Notification) a[3];
                            if (n != null) {
                                sForegroundIds.put(cn, (Integer) a[2]);
                                // The service runs; its notification is not shown when
                                // the user has turned them off, as on Android 13.
                                if (notificationsOn(cn.getPackageName()))
                                    NotifyBridge.post(cn.getPackageName(), (Integer) a[2], n);
                            } else if (((Integer) a[4] & 1) != 0) {
                                final Integer id = sForegroundIds.remove(cn);
                                if (id != null) NotifyBridge.cancel(id);
                            }
                            return null;
                        }
                        default:
                            return defaultValue(method.getReturnType());
                    }
                });
    }

    // The app's Activities are one task to it, whatever their launch mode. Android's IDs start
    // at 1 too.
    private static final int TASK_ID = 1;

    // The Activities, top first, for a thread that is not the main one, which alone changes
    // them: a copy made during a change is made again.
    private static java.util.List<ActivityRecord> taskSnapshot() {
        for (int i = 0; ; i++) {
            try {
                final java.util.List<ActivityRecord> out = new java.util.ArrayList<>();
                for (ActivityRecord r : sTask) if (r != null) out.add(r);
                return out;
            } catch (java.util.ConcurrentModificationException | IndexOutOfBoundsException e) {
                if (i == 20) throw e;
                Thread.yield();
            }
        }
    }

    // ActivityManager.getAppTasks: the app's task while it has an Activity in this process.
    // Google Meet looks for its call's task here and leaves the call when it is missing.
    private static java.util.List<android.os.IBinder> appTasks() {
        final java.util.List<android.os.IBinder> out = new java.util.ArrayList<>();
        if (!taskSnapshot().isEmpty()) out.add(new AppTask());
        return out;
    }

    private static final class AppTask extends android.app.IAppTask.Stub {
        @Override public android.app.ActivityManager.RecentTaskInfo getTaskInfo() {
            final java.util.List<ActivityRecord> task = taskSnapshot();
            final android.app.ActivityManager.RecentTaskInfo info =
                    new android.app.ActivityManager.RecentTaskInfo();
            info.taskId = info.persistentId = TASK_ID;
            info.id = task.isEmpty() ? -1 : TASK_ID;  // -1: not running
            info.isRunning = !task.isEmpty();
            info.numActivities = task.size();
            info.taskDescription = new android.app.ActivityManager.TaskDescription();
            if (task.isEmpty()) return info;
            final android.app.Activity root = task.get(task.size() - 1).activity;
            info.baseIntent = root.getIntent() != null
                    ? new android.content.Intent(root.getIntent()) : new android.content.Intent();
            info.baseActivity = root.getComponentName();
            info.origActivity = info.realActivity = info.baseActivity;
            if (info.baseIntent.getComponent() == null)
                info.baseIntent.setComponent(info.baseActivity);
            info.topActivity = task.get(0).activity.getComponentName();
            return info;
        }

        @Override public void finishAndRemoveTask() {
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                // The top one last: none under it is resumed on the way.
                final java.util.List<ActivityRecord> task = taskSnapshot();
                java.util.Collections.reverse(task);
                for (ActivityRecord r : task) r.activity.finish();
            });
        }

        @Override public void moveToFront(android.app.IApplicationThread thread, String pkg) {
            new android.os.Handler(android.os.Looper.getMainLooper())
                    .post(HostBootstrap::bringToFront);
        }

        @Override public int startActivity(android.os.IBinder who, String pkg, String feature,
                android.content.Intent intent, String type, android.os.Bundle options) {
            sAppContext.startActivity(new android.content.Intent(intent)
                    .addFlags(android.content.Intent.FLAG_ACTIVITY_NEW_TASK), options);
            return 0;  // START_SUCCESS
        }

        // The desktop's list of windows is its own.
        @Override public void setExcludeFromRecents(boolean exclude) {
        }
    }

    // IActivityTaskManager: getActivityClientController() hands back a controller whose finishActivity
    // (token, code, data, finishTask) drives a4l's Activity task stack — Activity.finish() ->
    // ActivityClient.finishActivity(mToken,...) -> here. The toolbar Up arrow, the BACK key
    // (onBackPressed -> finish), and programmatic finish() all converge on this one seam. Every other
    // IActivityTaskManager/controller method still defaults (no-op), preserving prior behavior.
    private static Object makeActivityTaskHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    if ("getActivityClientController".equals(method.getName())) {
                        final Class<?> ctrl = method.getReturnType();  // IActivityClientController
                        return java.lang.reflect.Proxy.newProxyInstance(
                                ctrl.getClassLoader(), new Class<?>[]{ctrl},
                                (cp, cm, ca) -> {
                                    // Up navigation (AppCompatActivity.onSupportNavigateUp -> Activity
                                    // .navigateUpTo). target=ca[1]; go to it with CLEAR_TOP so a4l reuses
                                    // the existing parent (MainActivity) and finishes everything above it
                                    // (the detail). Posted to avoid reentrancy: this runs inside the Up
                                    // arrow's onClick, and launchInternalActivity destroys the source.
                                    if ("navigateUpTo".equals(cm.getName()) && ca != null && ca.length >= 2
                                            && ca[1] instanceof android.content.Intent) {
                                        final android.content.Intent target = (android.content.Intent) ca[1];
                                        target.addFlags(android.content.Intent.FLAG_ACTIVITY_CLEAR_TOP);
                                        new android.os.Handler(android.os.Looper.getMainLooper())
                                                .post(() -> launchInternalActivity(target));
                                        return cm.getReturnType() == boolean.class ? Boolean.TRUE
                                                : defaultValue(cm.getReturnType());
                                    }
                                    if ("setRequestedOrientation".equals(cm.getName()) && ca != null
                                            && ca.length >= 2 && ca[0] instanceof android.os.IBinder
                                            && ca[1] instanceof Integer) {
                                        setRequestedOrientation((android.os.IBinder) ca[0], (Integer) ca[1]);
                                        return defaultValue(cm.getReturnType());
                                    }
                                    if ("getRequestedOrientation".equals(cm.getName()) && ca != null
                                            && ca.length >= 1 && ca[0] instanceof android.os.IBinder) {
                                        final ActivityRecord r = sByToken.get((android.os.IBinder) ca[0]);
                                        return requestedOrientation((android.os.IBinder) ca[0],
                                                r != null ? r.activity : null);
                                    }
                                    // Activity.getTaskId, and isTaskRoot, which asks for 0 or more.
                                    if ("getTaskForActivity".equals(cm.getName()))
                                        return TASK_ID;
                                    if ("moveActivityTaskToBack".equals(cm.getName()))
                                        return moveTaskToBack();
                                    if ("finishActivity".equals(cm.getName()) && ca != null && ca.length >= 1
                                            && ca[0] instanceof android.os.IBinder) {
                                        int code = ca.length > 1 && ca[1] instanceof Integer
                                                ? (Integer) ca[1] : android.app.Activity.RESULT_CANCELED;
                                        android.content.Intent data = ca.length > 2 && ca[2] instanceof android.content.Intent
                                                ? (android.content.Intent) ca[2] : null;
                                        boolean handled = finishActivityByToken((android.os.IBinder) ca[0], code, data);
                                        return cm.getReturnType() == boolean.class ? handled : defaultValue(cm.getReturnType());
                                    }
                                    // Activity.onBackPressed, where nothing of the app's took
                                    // Back, asks the system what to do, and Android answers
                                    // through the callback: finish. Unanswered, an Activity
                                    // whose own onBackPressed ended in super's stayed open.
                                    if ("onBackPressed".equals(cm.getName()) && ca != null
                                            && ca.length == 2 && ca[0] instanceof android.os.IBinder) {
                                        try {
                                            ca[1].getClass().getMethod("requestFinish").invoke(ca[1]);
                                        } catch (Throwable t) {
                                            finishActivityByToken((android.os.IBinder) ca[0],
                                                    android.app.Activity.RESULT_CANCELED, null);
                                        }
                                        return defaultValue(cm.getReturnType());
                                    }
                                    if (("getCallingActivity".equals(cm.getName())
                                            || "getCallingPackage".equals(cm.getName()))
                                            && ca != null && ca.length == 1
                                            && ca[0] instanceof android.os.IBinder) {
                                        final android.content.ComponentName by =
                                                callingActivity((android.os.IBinder) ca[0]);
                                        return by == null || cm.getReturnType() != String.class
                                                ? by : by.getPackageName();
                                    }
                                    return defaultValue(cm.getReturnType());
                                });
                    }
                    if ("getAppTasks".equals(method.getName())) return appTasks();
                    if ("getDeviceConfigurationInfo".equals(method.getName())) {
                        return deviceConfigurationInfo();
                    }
                    // Activity.startIntentSender, and startIntentSenderForResult: (caller,
                    // target, whitelistToken, fillIn, resolvedType, resultTo, resultWho,
                    // requestCode, flagsMask, flagsValues, options).
                    if ("startActivityIntentSender".equals(method.getName())) {
                        return sendIntentSender(a[1], 0, (android.content.Intent) a[3],
                                (Integer) a[8], (Integer) a[9], (android.os.IBinder) a[5],
                                (Integer) a[7], null) ? 0 : -96;  // START_SUCCESS, START_CANCELED
                    }
                    return defaultValue(method.getReturnType());
                });
    }

    // ActivityManager.getMemoryClass() and getLargeMemoryClass() read dalvik.vm.heapgrowthlimit
    // and dalvik.vm.heapsize, and fall back to "16m" when neither is set. On the host these
    // are in-process properties nothing set, so apps were told 16 MB while ART allowed 256 MB;
    // some size their caches by it. Both are set to the heap ART allows, unless already set.
    private static void seedHeapProperties() {
        try {
            long mb = Runtime.getRuntime().maxMemory() / (1024 * 1024);
            if (mb <= 0 || mb >= Integer.MAX_VALUE) return;
            for (String key : new String[] {"dalvik.vm.heapsize", "dalvik.vm.heapgrowthlimit"}) {
                if (android.os.SystemProperties.get(key, "").isEmpty())
                    android.os.SystemProperties.set(key, mb + "m");
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: heap properties not set: " + t);
        }
    }

    // The app's default time zone: the host's, which a4l run puts in TZ (bionic takes it from
    // there too). On a device RuntimeInit points libcore at persist.sys.timezone; a4l does not
    // run it, and libcore then reads /etc/timezone, which Fedora has not: the default was GMT.
    // A TZ that is a POSIX rule rather than a zone ID (one libcore does not know) is left to
    // bionic.
    private static void seedTimeZone() {
        try {
            String tz = System.getenv("TZ");
            if (tz == null) return;
            if (tz.startsWith(":")) tz = tz.substring(1);
            if (tz.isEmpty() || !java.util.TimeZone.getTimeZone(tz).getID().equals(tz)) return;
            if (android.os.SystemProperties.get("persist.sys.timezone", "").isEmpty())
                android.os.SystemProperties.set("persist.sys.timezone", tz);
            try {
                dalvik.system.RuntimeHooks.setTimeZoneIdSupplier(
                        () -> android.os.SystemProperties.get("persist.sys.timezone"));
            } catch (UnsupportedOperationException alreadySet) {
                java.util.TimeZone.setDefault(null);  // recomputed by the supplier there is
            }
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: time zone not set: " + t);
        }
    }

    // The host's time zone changed while the app runs (a4l watches /etc/localtime; called on
    // its watcher thread). What a device does when the zone is set: persist.sys.timezone names
    // it, the default zone is computed again from there (setDefault(null) also drops ICU's),
    // and the app hears ACTION_TIMEZONE_CHANGED with the zone. On the main thread, as there.
    public static void hostTimeZoneChanged(final String zone) {
        if (zone == null || !java.util.TimeZone.getTimeZone(zone).getID().equals(zone)) return;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                try {
                    android.os.SystemProperties.set("persist.sys.timezone", zone);
                    java.util.TimeZone.setDefault(null);
                } catch (Throwable t) {
                    System.err.println("acl HostBootstrap: time zone change not applied: " + t);
                    return;
                }
                deliverBroadcast(new android.content.Intent(
                        android.content.Intent.ACTION_TIMEZONE_CHANGED)
                        .putExtra(android.content.Intent.EXTRA_TIMEZONE, zone));
            }
        });
    }

    // What ActivityTaskManagerService.getDeviceConfigurationInfo() answers: the input kinds of
    // the current Configuration and the GLES version. Returning null (the proxy's default) was
    // a NullPointerException in apps that read reqGlEsVersion.
    static android.content.pm.ConfigurationInfo deviceConfigurationInfo() {
        android.content.pm.ConfigurationInfo info = new android.content.pm.ConfigurationInfo();
        android.content.res.Configuration c = null;
        try {
            c = sAppContext != null ? sAppContext.getResources().getConfiguration()
                    : android.content.res.Resources.getSystem().getConfiguration();
        } catch (Throwable ignored) {
        }
        if (c != null) {
            info.reqTouchScreen = c.touchscreen;
            info.reqKeyboardType = c.keyboard;
            info.reqNavigation = c.navigation;
            if (c.navigation == android.content.res.Configuration.NAVIGATION_DPAD
                    || c.navigation == android.content.res.Configuration.NAVIGATION_TRACKBALL)
                info.reqInputFeatures |= android.content.pm.ConfigurationInfo.INPUT_FEATURE_FIVE_WAY_NAV;
            if (c.keyboard != android.content.res.Configuration.KEYBOARD_UNDEFINED
                    && c.keyboard != android.content.res.Configuration.KEYBOARD_NOKEYS)
                info.reqInputFeatures |= android.content.pm.ConfigurationInfo.INPUT_FEATURE_HARD_KEYBOARD;
        }
        info.reqGlEsVersion = glEsVersion();
        return info;
    }

    private static final Object sGlEsLock = new Object();
    private static int sGlEsVersion = -1;

    // The GLES version as ro.opengles.version encodes it ((major << 16) | minor). A set
    // ro.opengles.version wins; otherwise it is read once from the host's GL, and the property
    // is set to agree. 0 (undefined) when no ES context can be made.
    static int glEsVersion() {
        synchronized (sGlEsLock) {
            if (sGlEsVersion >= 0) return sGlEsVersion;
            int v = 0;
            try {
                v = android.os.SystemProperties.getInt("ro.opengles.version", 0);
            } catch (Throwable ignored) {
            }
            if (v == 0) {
                v = probeGlEsVersionOnOwnThread();
                if (v != 0) {
                    try {
                        android.os.SystemProperties.set("ro.opengles.version", Integer.toString(v));
                    } catch (Throwable ignored) {
                    }
                }
            }
            sGlEsVersion = v;
            return v;
        }
    }

    // A thread of its own has no current context, so the caller's (an app's GLThread may ask)
    // is left alone.
    private static int probeGlEsVersionOnOwnThread() {
        final java.util.concurrent.atomic.AtomicInteger out =
                new java.util.concurrent.atomic.AtomicInteger();
        Thread t = new Thread(() -> {
            try {
                out.set(probeGlEsVersion());
            } catch (Throwable e) {
                System.err.println("acl HostBootstrap: GLES version probe failed: " + e);
            }
        }, "acl-gles-probe");
        t.setDaemon(true);
        t.start();
        try {
            t.join(5000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return out.get();
    }

    // A surfaceless context, ES 3 first, then ES 2, from a config of any surface type: on
    // Mesa's surfaceless platform there are no window configs, and eglChooseConfig asks for
    // a window one unless told otherwise. The display is not terminated: it is the process's
    // one default display, which the app's own EGL use shares.
    private static int probeGlEsVersion() {
        android.opengl.EGLDisplay dpy = android.opengl.EGL14.eglGetDisplay(
                android.opengl.EGL14.EGL_DEFAULT_DISPLAY);
        if (dpy == null || dpy.equals(android.opengl.EGL14.EGL_NO_DISPLAY)) return 0;
        int[] ver = new int[2];
        if (!android.opengl.EGL14.eglInitialize(dpy, ver, 0, ver, 1)) return 0;
        try {
            for (int client : new int[] {3, 2}) {
                int bit = client == 3 ? android.opengl.EGLExt.EGL_OPENGL_ES3_BIT_KHR
                        : android.opengl.EGL14.EGL_OPENGL_ES2_BIT;
                android.opengl.EGLConfig[] cfg = new android.opengl.EGLConfig[1];
                int[] n = new int[1];
                if (!android.opengl.EGL14.eglChooseConfig(dpy,
                        new int[] {android.opengl.EGL14.EGL_RENDERABLE_TYPE, bit,
                                android.opengl.EGL14.EGL_SURFACE_TYPE, -1 /* EGL_DONT_CARE */,
                                android.opengl.EGL14.EGL_NONE}, 0, cfg, 0, 1, n, 0)
                        || n[0] < 1) continue;
                android.opengl.EGLContext ctx = android.opengl.EGL14.eglCreateContext(dpy, cfg[0],
                        android.opengl.EGL14.EGL_NO_CONTEXT,
                        new int[] {android.opengl.EGL14.EGL_CONTEXT_CLIENT_VERSION, client,
                                android.opengl.EGL14.EGL_NONE}, 0);
                if (ctx == null || ctx.equals(android.opengl.EGL14.EGL_NO_CONTEXT)) continue;
                try {
                    if (!android.opengl.EGL14.eglMakeCurrent(dpy, android.opengl.EGL14.EGL_NO_SURFACE,
                            android.opengl.EGL14.EGL_NO_SURFACE, ctx)) continue;
                    String s = android.opengl.GLES20.glGetString(android.opengl.GLES20.GL_VERSION);
                    android.opengl.EGL14.eglMakeCurrent(dpy, android.opengl.EGL14.EGL_NO_SURFACE,
                            android.opengl.EGL14.EGL_NO_SURFACE, android.opengl.EGL14.EGL_NO_CONTEXT);
                    int v = parseGlEsVersion(s);
                    if (v != 0) return v;
                } finally {
                    android.opengl.EGL14.eglDestroyContext(dpy, ctx);
                }
            }
            return 0;
        } finally {
            android.opengl.EGL14.eglReleaseThread();
        }
    }

    // "OpenGL ES 3.1 Mesa 25.0.7" -> 0x30001. 0 for anything else.
    static int parseGlEsVersion(String s) {
        final String prefix = "OpenGL ES ";
        if (s == null || !s.startsWith(prefix)) return 0;
        java.util.regex.Matcher m =
                java.util.regex.Pattern.compile("(\\d+)\\.(\\d+)").matcher(s.substring(prefix.length()));
        if (!m.lookingAt()) return 0;
        try {
            int major = Integer.parseInt(m.group(1));
            int minor = Integer.parseInt(m.group(2));
            if (major < 1 || major > 0x7fff || minor > 0xffff) return 0;
            return (major << 16) | minor;
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    // INotificationManager translated to the host notification daemon (svc/notify).
    // enqueue → NotifyBridge.post (host Notify), cancel → NotifyBridge.cancel. The app's
    // channels are kept, so it reads back what it created (an app checks a channel's
    // importance before startForeground); nothing else is done with them. Whether the app's
    // notifications are on is answered as its POST_NOTIFICATIONS permission is. Everything
    // else defaults.
    private static boolean notificationsOn(String pkg) {
        return HostPermissions.check("android.permission.POST_NOTIFICATIONS", pkg)
                == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    // The app's notification channels, by ID.
    private static final java.util.Map<String, android.app.NotificationChannel> sChannels =
            java.util.Collections.synchronizedMap(
                    new java.util.LinkedHashMap<String, android.app.NotificationChannel>());

    /**
     * How much {@code n} may interrupt, an IMPORTANCE_ value: its channel's. From an app that
     * names no channel, as one for Android 7 or older does not, its priority says.
     */
    static int notificationImportance(android.app.Notification n) {
        final android.app.NotificationChannel ch =
                n.getChannelId() == null ? null : sChannels.get(n.getChannelId());
        if (ch != null) return ch.getImportance();
        if (n.priority >= android.app.Notification.PRIORITY_HIGH)
            return android.app.NotificationManager.IMPORTANCE_HIGH;
        return n.priority < android.app.Notification.PRIORITY_DEFAULT
                ? android.app.NotificationManager.IMPORTANCE_LOW
                : android.app.NotificationManager.IMPORTANCE_DEFAULT;
    }

    private static Object makeNotificationHandler(Class<?> iface) {
        final java.util.Map<String, android.app.NotificationChannel> channels = sChannels;
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    switch (method.getName()) {
                        case "enqueueNotificationWithTag":
                            // (String pkg, String opPkg, String tag, int id, Notification n, int user)
                            // Not shown when the user has turned them off, as on Android.
                            if (!notificationsOn((String) a[0])) return null;
                            NotifyBridge.post((String) a[0], (Integer) a[3],
                                    (android.app.Notification) a[4]);
                            return null;
                        case "cancelNotificationWithTag":
                            NotifyBridge.cancel((Integer) a[3]);
                            return null;
                        case "cancelAllNotifications":
                            NotifyBridge.cancelAll();
                            return null;
                        case "createNotificationChannels": {
                            // (String pkg, ParceledListSlice channels). Creating one that
                            // exists keeps the first, as Android keeps the user's settings.
                            java.util.List<?> list = (java.util.List<?>) a[1].getClass()
                                    .getMethod("getList").invoke(a[1]);
                            for (Object c : list) {
                                if (c instanceof android.app.NotificationChannel) {
                                    android.app.NotificationChannel ch =
                                            (android.app.NotificationChannel) c;
                                    synchronized (channels) {
                                        if (!channels.containsKey(ch.getId()))
                                            channels.put(ch.getId(), ch);
                                    }
                                }
                            }
                            return null;
                        }
                        case "getNotificationChannel":              // (callingPkg, user, pkg, id)
                        case "getConversationNotificationChannel":  // (callingPkg, user, pkg, id, ...)
                            return channels.get((String) a[3]);
                        case "deleteNotificationChannel":           // (pkg, id)
                            channels.remove((String) a[1]);
                            return null;
                        // NotificationManager.areNotificationsEnabled() and getImportance().
                        // On Android the first is the POST_NOTIFICATIONS permission: on
                        // unless the user has turned them off. Left to the default they said
                        // off and blocked: an app then asks the user to turn notifications
                        // on, and nothing the user does turns them on (Spotify 9's "Turn on
                        // notifications" screen, at each start).
                        case "areNotificationsEnabled":            // (pkg)
                        case "areNotificationsEnabledForPackage":  // (pkg, uid)
                            return notificationsOn((String) a[0]);
                        case "getPackageImportance":               // (pkg)
                            return notificationsOn((String) a[0])
                                    ? android.app.NotificationManager.IMPORTANCE_DEFAULT
                                    : android.app.NotificationManager.IMPORTANCE_NONE;
                        case "getNotificationChannels": {
                            // A ParceledListSlice, never null: NotificationManager calls
                            // getList() on it.
                            java.util.List<android.app.NotificationChannel> all;
                            synchronized (channels) {
                                all = new java.util.ArrayList<>(channels.values());
                            }
                            return method.getReturnType().getConstructor(java.util.List.class)
                                    .newInstance(all);
                        }
                        default:
                            return defaultValue(method.getReturnType());
                    }
                });
    }

    private static final java.util.ArrayList<android.media.IAudioModeDispatcher>
            sAudioModeDispatchers = new java.util.ArrayList<>();
    private static int sAudioMode;  // AudioManager.MODE_NORMAL; under sAudioModeDispatchers

    private static void setAudioMode(int mode) {
        final java.util.ArrayList<android.media.IAudioModeDispatcher> tell;
        synchronized (sAudioModeDispatchers) {
            // Below MODE_NORMAL are MODE_CURRENT and MODE_INVALID, which set nothing.
            if (mode < 0 || mode == sAudioMode) return;
            sAudioMode = mode;
            tell = new java.util.ArrayList<>(sAudioModeDispatchers);
        }
        for (android.media.IAudioModeDispatcher d : tell) {
            try {
                d.dispatchAudioModeChanged(mode);
            } catch (Throwable t) {
                android.util.Log.w("acl.audio", "audio mode listener: " + t);
            }
        }
    }

    // IAudioService translated to the host PipeWire master volume (svc/audio → default sink):
    // stream get/set/adjust/mute route to AudioBridge; everything else defaults. The stream type
    // (arg 0) is passed through but currently maps to the one master output.
    private static Object makeAudioHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    try {
                        switch (method.getName()) {
                            // The mode is the app's own: a4l changes nothing for it, but an app
                            // reads back what it set (Google Meet, for a call).
                            case "setMode":  // (int mode, IBinder cb, String pkg)
                                setAudioMode((Integer) a[0]);
                                return null;
                            case "getMode":
                                synchronized (sAudioModeDispatchers) {
                                    return sAudioMode;
                                }
                            case "registerModeDispatcher":
                                synchronized (sAudioModeDispatchers) {
                                    sAudioModeDispatchers.add(
                                            (android.media.IAudioModeDispatcher) a[0]);
                                }
                                return null;
                            case "unregisterModeDispatcher":
                                synchronized (sAudioModeDispatchers) {
                                    sAudioModeDispatchers.remove(a[0]);
                                }
                                return null;
                            case "getStreamVolume":    return AudioBridge.getVolume((Integer) a[0]);
                            case "getStreamMaxVolume": return AudioBridge.maxVolume((Integer) a[0]);
                            case "getStreamMinVolume": return AudioBridge.minVolume((Integer) a[0]);
                            case "isStreamMute":       return AudioBridge.isMuted((Integer) a[0]);
                            case "setStreamVolume":    // (int stream, int index, int flags, String pkg)
                                AudioBridge.setVolume((Integer) a[0], (Integer) a[1]);
                                return null;
                            case "adjustStreamVolume": // (int stream, int direction, int flags, String pkg)
                                AudioBridge.adjust((Integer) a[0], (Integer) a[1]);
                                return null;
                            // Audio-focus arbitration. a4l runs one app in-process with nothing else
                            // competing for the output (ADR-3), so always grant. A FAILED (0) here —
                            // the default — makes media3/ExoPlayer treat focus as denied and SUPPRESS
                            // playback (position frozen, playWhenReady honored but paused), which is
                            // why a video_player app decoded one frame and never advanced. Return
                            // AUDIOFOCUS_REQUEST_GRANTED (1) so playback proceeds. We never call the
                            // IAudioFocusDispatcher back (no LOSS/GAIN events) — correct, since no
                            // other stream ever takes focus away. abandon likewise reports granted.
                            case "requestAudioFocus":
                            case "abandonAudioFocus":
                                return 1;  // AudioManager.AUDIOFOCUS_REQUEST_GRANTED
                            // AudioManager.getAvailableCommunicationDevices() walks this array
                            // without a null check. Chromium calls it when a page starts media
                            // (AudioManagerAndroid.getAudioInputDeviceNames), and ends the
                            // process on the NullPointerException. Google Meet throws where
                            // the list is empty. The speaker, which is the host's default
                            // output whatever that is, and is always the one in use.
                            case "getAvailableCommunicationDeviceIds":
                                return new int[] {AudioBridge.SPEAKER_ID};
                            case "getCommunicationDevice":
                                return AudioBridge.SPEAKER_ID;
                            case "setCommunicationDevice": {  // (IBinder cb, int portId)
                                final int id = (Integer) a[1];  // 0: the choice is taken back
                                return id == 0 || id == AudioBridge.SPEAKER_ID;
                            }
                            default:
                                return defaultValue(method.getReturnType());
                        }
                    } catch (Throwable t) {
                        // An unresolvable return type or a bad arg must not propagate out of the
                        // IAudioService proxy (the real framework only catches RemoteException).
                        android.util.Log.w("acl.audio", "IAudioService." + method.getName()
                                + " defaulted: " + t.getClass().getName());
                        return defaultForReturn(method);
                    }
                });
    }

    // IStatusBarService on a desktop: no status bar of Android's, so nothing to open, close or
    // disable, and no Quick Settings for an app's tile. An app that asks for one is answered as
    // on a device without a status bar.
    private static Object makeStatusBarHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    if ("requestAddTile".equals(method.getName())
                            && a[a.length - 1] instanceof
                                    com.android.internal.statusbar.IAddTileResultCallback) {
                        ((com.android.internal.statusbar.IAddTileResultCallback) a[a.length - 1])
                                .onTileRequest(android.app.StatusBarManager
                                        .TILE_ADD_REQUEST_ERROR_NO_STATUS_BAR_SERVICE);
                        return null;
                    }
                    return defaultForReturn(method);
                });
    }

    // IBlobStoreManager: large files that apps share with one another. a4l keeps none, so there
    // is no blob to open or to lease, and none can be added. Refused as Android refuses: with a
    // SecurityException for a blob the app has no access to, and an IOException for a new one.
    private static Object makeBlobStoreHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    switch (method.getName()) {
                        case "getLeasedBlobs":
                        case "queryBlobsForUser":
                            return new java.util.ArrayList<>();
                        case "createSession":
                            throw new android.os.ParcelableException(
                                    new java.io.IOException("a4l has no blob store"));
                        case "openSession":
                        case "openBlob":
                        case "acquireLease":
                        case "releaseLease":
                            throw new SecurityException("no such blob");
                        case "waitForIdle":
                            ((android.os.RemoteCallback) a[0]).sendResult(null);
                            return null;
                        default:
                            return defaultForReturn(method);
                    }
                });
    }

    // IPackageManager for a uid's package. The rest has the default answers: the app's
    // PackageManager (AppContext's) does not go through here.
    private static Object makePackageHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    final android.content.Context c = sAppContext;
                    if (c != null && "getPackagesForUid".equals(method.getName()))
                        return c.getPackageManager().getPackagesForUid((Integer) a[0]);
                    return defaultValue(method.getReturnType());
                });
    }

    // IStorageManager translated to the app's StorageVolume list (svc/storage): getVolumeList →
    // the primary emulated volume (app external root) + host UDisks2 removable media; everything
    // else defaults. getVolumeList's signature is (int userId, String pkg, int flags) across the
    // levels we target, but callers vary — build the list off the current app context regardless
    // of args. Without this, StorageManager.mStorageManager stays null and getExternalStorageState
    // NPEs (a2dp.Vol).
    private static Object makeStorageHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    final String mn = method.getName();
                    if ("getVolumeList".equals(mn)) {
                        android.content.Context ctx = sAppContext;
                        return ctx != null ? StorageBridge.getVolumeList(ctx)
                                : java.lang.reflect.Array.newInstance(
                                        Class.forName("android.os.storage.StorageVolume"), 0);
                    }
                    // The volume a path is on (StorageManager.getUuidForPath) and the room on
                    // it. An app's directories are not under Environment.getDataDirectory()
                    // here, so the one internal volume is said to hold every path: its uuid
                    // is the default one, as for /data on Android. The Play Store asks before
                    // it copies a download into an install session.
                    if ("getVolumes".equals(mn)) {
                        final android.os.storage.VolumeInfo v = new android.os.storage.VolumeInfo(
                                "private", android.os.storage.VolumeInfo.TYPE_PRIVATE, null, null);
                        v.state = android.os.storage.VolumeInfo.STATE_MOUNTED;
                        v.path = "/";
                        return new android.os.storage.VolumeInfo[] {v};
                    }
                    if ("getAllocatableBytes".equals(mn)) {
                        final android.content.Context ctx = sAppContext;
                        final java.io.File dir = ctx == null ? null : ctx.getDataDir();
                        return dir == null ? 0L : dir.getUsableSpace();
                    }
                    return defaultValue(method.getReturnType());
                });
    }

    // Seed WindowManagerGlobal.sWindowSession with a no-Binder IWindowSession so the real
    // WindowManagerGlobal.addView -> ViewRootImpl.setView path (Dialog/PopupWindow/Toast) does
    // not NPE on getWindowManagerService().openSession() (our IWindowManager returns null).
    private static boolean sWmgSeeded;
    static synchronized void seedWindowManagerGlobal() {
        if (sWmgSeeded) return;
        sWmgSeeded = true;
        try {
            Class<?> wmg = Class.forName("android.view.WindowManagerGlobal");
            setStaticField(wmg, "sWindowSession", makeWindowSession());
            // a4l draws every window itself, so none has a renderer of its own. Without this, a
            // window with FLAG_HARDWARE_ACCELERATED makes one in ViewRootImpl.setView, whose
            // natives are not here, and addView throws.
            setStaticField(Class.forName("android.view.ThreadedRenderer"), "sRendererEnabled",
                    false);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: seedWindowManagerGlobal failed: " + t);
        }
    }

    // A no-Binder IWindowSession for the addView -> ViewRootImpl.setView path (Dialog/PopupWindow).
    // addToDisplayAsUser/relayout must return ADD_OKAY (0) AND fill the outSizeCompatScale float[]
    // with 1.0 — a default-0 leaves ViewRootImpl.mInvCompatScale = 1/0 = Infinity, corrupting layout.
    private static Object makeWindowSession() throws Exception {
        Class<?> iface = Class.forName("android.view.IWindowSession");
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    String n = method.getName();
                    if (n.startsWith("addToDisplay") || n.startsWith("relayout")) {
                        if (a != null) for (Object arg : a) {
                            if (arg instanceof float[] && ((float[]) arg).length > 0) ((float[]) arg)[0] = 1.0f;
                            // ViewRootImpl.setView passes an empty InputChannel expecting WMS to fill it;
                            // an unfilled one makes WindowInputEventReceiver's nativeInit throw
                            // "InputChannel is not initialized." Give it a real host socketpair channel.
                            if (arg instanceof android.view.InputChannel) initInputChannel((android.view.InputChannel) arg);
                        }
                        return method.getReturnType() == void.class ? null : Integer.valueOf(0);
                    }
                    if ("getWindowId".equals(n)) return newWindowId(method.getReturnType());
                    return defaultValue(method.getReturnType());
                });
    }

    // Server ends of the host InputChannel socketpairs, kept alive so the client ends handed to
    // ViewRootImpl stay open (a4l never dispatches through them — the pair just satisfies the
    // framework's "channel must be initialized" invariant on the no-WMS Dialog/PopupWindow path).
    private static final java.util.List<android.view.InputChannel> sChannelServerEnds =
            new java.util.ArrayList<>();

    private static void initInputChannel(android.view.InputChannel out) {
        try {
            android.view.InputChannel[] pair = android.view.InputChannel.openInputChannelPair("acl-host-window");
            synchronized (sChannelServerEnds) { sChannelServerEnds.add(pair[0]); }
            android.os.Parcel parcel = android.os.Parcel.obtain();
            pair[1].writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            out.readFromParcel(parcel);
            parcel.recycle();
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: initInputChannel failed: " + t);
        }
    }

    // Install a compat-change delegate so android.compat.Compatibility.isChangeEnabled(id) returns
    // FALSE (old behavior) instead of the framework default TRUE ("No Compatibility callbacks set!").
    // The default-TRUE drives device-only paths off-device — e.g. ViewRootImpl.getViewBoundsSandboxing
    // Enabled() then calls PackageManager.queryApplicationProperty and throws a boot-classloader
    // NoClassDefFoundError during a Dialog's setView, which was silently killing every Dialog. a4l is
    // not a real device, so disabling all opt-in compat changes is the correct + crash-free default.
    private static boolean sCompatSeeded;
    static synchronized void seedCompatCallbacks() {
        if (sCompatSeeded) return;
        sCompatSeeded = true;
        try {
            Class<?> compat = Class.forName("android.compat.Compatibility");
            Class<?> delegateCls = Class.forName("android.compat.Compatibility$BehaviorChangeDelegate");
            Object delegate = java.lang.reflect.Proxy.newProxyInstance(
                    delegateCls.getClassLoader(), new Class<?>[]{delegateCls},
                    (p, m, a) -> m.getName().equals("isChangeEnabled")
                            ? Boolean.FALSE : defaultValue(m.getReturnType()));
            compat.getMethod("setBehaviorChangeDelegate", delegateCls).invoke(null, delegate);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: seedCompatCallbacks failed: " + t);
        }
    }

    // A real android.view.Display carrying a4l's Wayland output metrics (a DisplayManagerGlobal
    // Display with the buildDisplayInfo() DisplayInfo). Needed by WindowManagerImpl.addView and
    // any getDisplay()/getDisplayNoVerify() on the null-base app context.
    static android.view.Display buildDisplay() {
        try {
            Class<?> dmgCls = Class.forName("android.hardware.display.DisplayManagerGlobal");
            Object dmg = dmgCls.getMethod("getInstance").invoke(null);
            try { setField(dmgCls, dmg, "mDisplayCache", null); } catch (Throwable ignored) {}
            Class<?> diCls = Class.forName("android.view.DisplayInfo");
            Object di = buildDisplayInfo();
            Class<?> daCls = Class.forName("android.view.DisplayAdjustments");
            Object da = daCls.getConstructor().newInstance();
            return (android.view.Display) android.view.Display.class
                    .getConstructor(dmgCls, int.class, diCls, daCls)
                    .newInstance(dmg, 0, di, da);
        } catch (Throwable t) {
            return null;
        }
    }

    private static void setStaticField(Class<?> cls, String name, Object val) {
        try {
            java.lang.reflect.Field f = cls.getDeclaredField(name);
            f.setAccessible(true);
            f.set(null, val);
        } catch (Throwable ignored) {
        }
    }

    // A DisplayInfo carrying a4l's output metrics (Wayland output; 60Hz mode). Used both to
    // build the attach Display and as the IDisplayManager.getDisplayInfo result so every
    // Display object (Compose's, RecyclerView's, …) is valid.
    static Object buildDisplayInfo() {
        try {
            final int dw = DISPLAY_W, dh = DISPLAY_H, dpi = DISPLAY_DPI;  // the advertised display
            Class<?> diCls = Class.forName("android.view.DisplayInfo");
            Object di = diCls.getConstructor().newInstance();
            for (String[] f : new String[][]{
                    {"logicalWidth", Integer.toString(dw)}, {"logicalHeight", Integer.toString(dh)},
                    {"appWidth", Integer.toString(dw)}, {"appHeight", Integer.toString(dh)},
                    {"logicalDensityDpi", Integer.toString(dpi)}, {"rotation", "0"}, {"state", "2"}}) {
                try { setField(diCls, di, f[0], Integer.parseInt(f[1])); } catch (Throwable ignored) {}
            }
            // physical DPI (float): Display.getMetrics() fills DisplayMetrics.xdpi/ydpi from these.
            // Left 0, any app sizing from the physical DPI gets 0 — libGDX's getPpiX()/getDensity()
            // path does exactly this, and doodledudette sizes an SVG-icon Bitmap by (int)xdpi, so a
            // 0 xdpi meant createBitmap(0,0) → IllegalArgumentException in its GLThread.
            try { setField(diCls, di, "physicalXDpi", Float.valueOf((float) dpi)); } catch (Throwable ignored) {}
            try { setField(diCls, di, "physicalYDpi", Float.valueOf((float) dpi)); } catch (Throwable ignored) {}
            try {
                Class<?> modeCls = Class.forName("android.view.Display$Mode");
                Object mode = modeCls.getConstructor(int.class, int.class, int.class, float.class)
                        .newInstance(1, dw, dh, 60.0f);
                Object modes = java.lang.reflect.Array.newInstance(modeCls, 1);
                java.lang.reflect.Array.set(modes, 0, mode);
                setField(diCls, di, "supportedModes", modes);
                setField(diCls, di, "modeId", 1);
                setField(diCls, di, "defaultModeId", 1);
            } catch (Throwable ignored) {}
            return di;
        } catch (Throwable t) {
            return null;
        }
    }

    // IDisplayManager translated: getDisplayInfo → a valid DisplayInfo (so Display objects have
    // metrics), getDisplayIds → {0}. Other calls default. Without this, DisplayManagerGlobal
    // hands out Displays with a null DisplayInfo and getRefreshRate() NPEs (Compose, etc.).
    private static Object makeDisplayHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    switch (method.getName()) {
                        case "getDisplayInfo": return buildDisplayInfo();
                        case "getDisplayIds": return new int[]{0};
                        // The display's size apart from its rotation. Play services reads it
                        // unguarded as it registers with its configuration service.
                        case "getStableDisplaySize":
                            return new android.graphics.Point(DISPLAY_W, DISPLAY_H);
                        // Never null on Android. No Wi-Fi display here: the default status is
                        // "feature unavailable". android.media.MediaRouter reads it unguarded.
                        case "getWifiDisplayStatus":
                            return method.getReturnType().getConstructor().newInstance();
                        default: return defaultValue(method.getReturnType());
                    }
                });
    }

    // Live logind inhibitor cookies for the wake locks the app currently holds, keyed by the
    // IBinder token PowerManager.WakeLock passes to acquire/releaseWakeLock.
    private static final java.util.Map<android.os.IBinder, Long> sWakeLocks =
            java.util.Collections.synchronizedMap(new java.util.HashMap<>());

    // IAppOpsService: every op is allowed, which is 0, the default. noteOp and startOp have an
    // object for the answer, and AppOpsManager reads its mode: with null in its place the app got
    // a NullPointerException (Play services' location service ended with one).
    private static Object makeAppOpsHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(iface.getClassLoader(),
                new Class<?>[]{iface}, (p, m, a) -> {
                    if (m.getReturnType() != android.app.SyncNotedAppOp.class)
                        return defaultValue(m.getReturnType());
                    int op = 0;  // the first number: a client's IBinder may come before it
                    for (Object arg : a) {
                        if (arg instanceof Integer) { op = (Integer) arg; break; }
                    }
                    return new android.app.SyncNotedAppOp(
                            android.app.AppOpsManager.MODE_ALLOWED, op, null,
                            sAppContext == null ? "" : sAppContext.getPackageName());
                });
    }

    private static Object makePowerHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    // Backed by svc/power (systemd-logind session state + power-profiles), not
                    // hardcoded: isInteractive follows the session being active/unlocked/non-idle,
                    // isPowerSaveMode follows the host power profile.
                    switch (method.getName()) {
                        case "isInteractive":
                        case "isDisplayInteractive":
                            return PowerBridge.isInteractive();
                        case "isPowerSaveMode":
                            return PowerBridge.isPowerSaveMode();
                        // a4l holds no service back in battery saver; only the global state
                        // is the host's. PowerManager reads the answer without a null check.
                        case "getPowerSaveState":
                            return new android.os.PowerSaveState.Builder()
                                    .setBatterySaverEnabled(false)
                                    .setGlobalBatterySaverEnabled(PowerBridge.isPowerSaveMode())
                                    .build();
                        case "isDeviceIdleMode":
                        case "isLightDeviceIdleMode":
                            return PowerBridge.isDeviceIdleMode();
                        // A held Android wake lock becomes a real logind inhibitor, so playback
                        // genuinely keeps the host awake. acquireWakeLock(IBinder lock, int flags,
                        // String tag, ...) / releaseWakeLock(IBinder lock, int flags).
                        case "acquireWakeLock":
                        case "acquireWakeLockWithUid": {
                            android.os.IBinder tok = (a != null && a.length > 0
                                    && a[0] instanceof android.os.IBinder) ? (android.os.IBinder) a[0] : null;
                            int flags = (a != null && a.length > 1 && a[1] instanceof Integer)
                                    ? (Integer) a[1] : 1 /* PARTIAL_WAKE_LOCK */;
                            String tag = (a != null && a.length > 2 && a[2] instanceof String)
                                    ? (String) a[2] : "";
                            long cookie = PowerBridge.acquireWakeLock(flags, tag);
                            if (tok != null && cookie != 0L) sWakeLocks.put(tok, cookie);
                            return defaultValue(method.getReturnType());
                        }
                        case "releaseWakeLock": {
                            android.os.IBinder tok = (a != null && a.length > 0
                                    && a[0] instanceof android.os.IBinder) ? (android.os.IBinder) a[0] : null;
                            Long cookie = tok != null ? sWakeLocks.remove(tok) : null;
                            if (cookie != null) PowerBridge.releaseWakeLock(cookie);
                            return defaultValue(method.getReturnType());
                        }
                        default: return defaultValue(method.getReturnType());
                    }
                });
    }

    // ISessionManager: the app's media sessions are kept by MediaSessions, which answers
    // ISession and ISessionController too.
    private static Object makeSessionManagerHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> MediaSessions.managerCall(method, a));
    }

    // A session's MediaController.PlaybackInfo. A session always has one on Android
    // (MediaController.getPlaybackInfo is never null there), and MediaControllerCompat callers
    // read getPlaybackInfo().getPlaybackType() unguarded. Local playback on the music stream,
    // with the host's master volume.
    static Object sessionVolumeAttributes(Class<?> type) {
        try {
            final int music = android.media.AudioManager.STREAM_MUSIC;
            java.lang.reflect.Constructor<?> c = type.getDeclaredConstructor(int.class,
                    int.class, int.class, int.class, android.media.AudioAttributes.class,
                    String.class);
            c.setAccessible(true);
            return c.newInstance(
                    android.media.session.MediaController.PlaybackInfo.PLAYBACK_TYPE_LOCAL,
                    android.media.VolumeProvider.VOLUME_CONTROL_ABSOLUTE,
                    AudioBridge.maxVolume(music), AudioBridge.getVolume(music),
                    new android.media.AudioAttributes.Builder()
                            .setLegacyStreamType(music).build(),
                    null);
        } catch (Throwable t) {
            android.util.Log.w("acl", "session volume attributes: " + t);
            return null;
        }
    }

    // IThermalService: the kernel thermal zones, via svc/power.
    private static Object makeThermalHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    String n = method.getName();
                    if ("getCurrentThermalStatus".equals(n)) return PowerBridge.thermalStatus();
                    // IThermalService's (un)register* return boolean, and the framework reads false
                    // as failure: PowerManager.addThermalStatusListener throws
                    // RuntimeException("Listener failed to set") on it. That escapes into callers
                    // that do not expect it -- chromium's PowerMonitor.isBatteryPower() takes it
                    // during WebView startup, which aborts the renderer
                    // ([FATAL:jni_android.cc] uncaught Java exception) and kills every WebView app.
                    // a4l has no thermal callbacks to deliver, but accepting the registration is the
                    // honest answer: the listener is held, it simply never fires.
                    if ((n.startsWith("register") || n.startsWith("unregister"))
                            && method.getReturnType() == boolean.class)
                        return Boolean.TRUE;
                    return defaultValue(method.getReturnType());
                });
    }

    private static Object makeUiModeHandler(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(
                iface.getClassLoader(), new Class<?>[]{iface},
                (p, method, a) -> {
                    // Desktop host: normal UI mode, not car/desk/tv/watch. (Automotive car-mode is a
                    // separate concern — forcing UI_MODE_TYPE_CAR here would flip apps to car UI.) The
                    // day/night uiMode is carried on the Configuration (setColorScheme/sNightMode), so
                    // getNightMode and the rest default; enable/disableCarMode etc. no-op.
                    if ("getCurrentModeType".equals(method.getName()))
                        return android.content.res.Configuration.UI_MODE_TYPE_NORMAL;
                    return defaultValue(method.getReturnType());
                });
    }

    // Read android.title / android.text out of a Notification's extras Bundle (reflectively —
    // HostBootstrap compiles against the framework classes.jar).
    // Safe default when a proxied method's return type can't even be resolved (getReturnType()
    // may throw NoClassDefFoundError if the return class references a missing type). An
    // unresolvable return type is always a reference type (primitives always load) → null.
    private static Object defaultForReturn(java.lang.reflect.Method method) {
        try { return defaultValue(method.getReturnType()); }
        catch (Throwable t) { return null; }
    }

    static Object defaultValue(Class<?> rt) {
        if (rt == boolean.class) return false;
        if (rt == int.class || rt == long.class || rt == short.class || rt == byte.class
                || rt == char.class) return 0;
        if (rt == float.class || rt == double.class) return 0;
        // Empty collections (not null) so callers that iterate a Binder result don't NPE.
        if (java.util.List.class.isAssignableFrom(rt)) return new java.util.ArrayList<>();
        if (java.util.Map.class.isAssignableFrom(rt)) return new java.util.HashMap<>();
        if (java.util.Set.class.isAssignableFrom(rt)) return new java.util.HashSet<>();
        // The list a system service sends over Binder: the framework reads it with no check
        // (ActivityManager.getRecentTasks, which the Play Store calls when it follows a link).
        if (rt == android.content.pm.ParceledListSlice.class)
            return android.content.pm.ParceledListSlice.emptyList();
        // A Binder method that returns another Binder interface (e.g. IActivityTaskManager.
        // getActivityClientController → IActivityClientController) → a nested no-op, so the
        // caller's follow-up call doesn't NPE. IBinder stays null (callers null-check it).
        if (rt.isInterface() && rt != android.os.IBinder.class) return noop(rt);
        return null;
    }

    // TelephonyManager methods (getSignalStrength/getNetworkType/…) resolve ITelephony via
    // TelephonyFrameworkInitializer.getTelephonyServiceManager(), which the framework normally seeds
    // during boot but a4l does not — so getTelephonyServiceManager() is null and every telephony call
    // NPEs. Chromium's NetworkChangeNotifierAutoDetect / AndroidNetworkLibrary up-call these, and its
    // JNI CheckException turns the NPE into a fatal process abort. Seed a real TelephonyServiceManager:
    // its per-service ServiceRegisterers resolve through the (no-Binder) ServiceManager → null binders,
    // so telephony calls degrade to null/defaults instead of throwing. Idempotent (the setter throws if
    // called twice).
    private static void seedTelephonyFrameworkInitializer() {
        try {
            Class<?> tfi = Class.forName("android.telephony.TelephonyFrameworkInitializer");
            Class<?> tsm = Class.forName("android.os.TelephonyServiceManager");
            if (tfi.getMethod("getTelephonyServiceManager").invoke(null) == null)
                tfi.getMethod("setTelephonyServiceManager", tsm)
                   .invoke(null, tsm.getConstructor().newInstance());
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: telephony framework init seed skipped: " + t);
        }
    }

    // MediaSessionManager(Context) resolves ISessionManager via
    // MediaFrameworkPlatformInitializer.getMediaServiceManager(), which the framework normally seeds
    // during boot but a4l does not — so it is null and the constructor NPEs, leaving
    // getSystemService(MEDIA_SESSION_SERVICE) null and every MediaSession/MediaSessionCompat
    // construction to NPE on it (the entry point for every media app, and the automotive media
    // path). Seed a real MediaServiceManager: its per-service ServiceRegisterers resolve through the
    // (no-Binder) ServiceManager, where "media_session" is seeded, so the manager builds and its
    // createSession() reaches a4l's no-op ISession. Idempotent (the setter throws if called twice).
    private static void seedMediaFrameworkInitializer() {
        try {
            Class<?> mfpi = Class.forName("android.media.MediaFrameworkPlatformInitializer");
            Class<?> msm = Class.forName("android.media.MediaServiceManager");
            if (mfpi.getMethod("getMediaServiceManager").invoke(null) == null)
                mfpi.getMethod("setMediaServiceManager", msm)
                    .invoke(null, msm.getConstructor().newInstance());
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: media framework init seed skipped: " + t);
        }
    }

    // The MIME types the framework knows, as RuntimeInit.commonInit installs them on Android:
    // its android.mime.types over the Debian table, from framework.jar's resources. Without
    // this MimeTypeMap and URLConnection answer from libcore's few built-in types, and some
    // differently: text/plain's extension was "text", not "txt".
    private static void seedMimeMap() {
        try {
            final java.lang.reflect.Method create =
                    Class.forName("android.content.type.DefaultMimeMapFactory").getMethod("create");
            final Class<?> mimeMap = Class.forName("libcore.content.type.MimeMap");
            final java.util.function.Supplier<Object> supplier = () -> {
                try {
                    return create.invoke(null);
                } catch (ReflectiveOperationException e) {
                    throw new IllegalStateException(e);
                }
            };
            mimeMap.getMethod("setDefaultSupplier", java.util.function.Supplier.class)
                    .invoke(null, supplier);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: MIME map not installed: " + t);
        }
    }

    // a4l has no Binder (ADR-3): seed a no-op ServiceManager. getService(name) returns a
    // local IBinder whose queryLocalInterface hands back a no-op service interface, so
    // framework callers (ViewConfiguration → IWindowManager, getSystemService, …) get a stub
    // that returns defaults instead of transacting over Binder. Unknown services → null.
    private static void seedNoBinderServiceManager() throws Exception {
        final java.util.Map<String, String> svc = new java.util.HashMap<>();
        svc.put("window", "android.view.IWindowManager");
        // A real ActivityManager (constructed in AppContext.getSystemService) routes its calls
        // through ServiceManager.getService("activity") → IActivityManager; a defaulting proxy
        // (empty process list, etc.) is enough for boot-time probes like isAcraProcess.
        svc.put("activity", "android.app.IActivityManager");
        // NotificationManager routes through INotificationManager; a4l translates it to the
        // host notification daemon (svc/notify → org.freedesktop.Notifications) instead of a
        // no-op proxy.
        svc.put("notification", "android.app.INotificationManager");
        // IActivityTaskManager.getActivityClientController() → a controller that drives a4l's Activity
        // task stack: finishActivity(token,…) pops+restores (makeActivityTaskHandler), everything else
        // (setTaskDescription during theme init, activityIdle/Paused/…) defaults harmlessly.
        svc.put("activity_task", "android.app.IActivityTaskManager");
        svc.put("display", "android.hardware.display.IDisplayManager");
        // ViewRootImpl.<init> resolves the IME service; a no-Binder proxy suffices (no IME host).
        svc.put("input_method", "com.android.internal.view.IInputMethodManager");
        svc.put("accessibility", "android.view.accessibility.IAccessibilityManager");
        svc.put("clipboard", "android.content.IClipboard");
        // InputManager.getInstance() resolves ServiceManager.getService("input") during the first
        // traversal (input-device / ViewConfiguration queries); a no-Binder proxy suffices.
        svc.put("input", "android.hardware.input.IInputManager");
        // AudioManager routes stream volume through IAudioService; a4l translates it to the host
        // PipeWire master volume (svc/audio → default sink) instead of a no-op.
        svc.put("audio", "android.media.IAudioService");
        // StorageManager / Environment.getExternalStorageState resolve ServiceManager.getService
        // ("mount") → IStorageManager; a4l translates getVolumeList to the app's primary emulated
        // volume + host UDisks2 removable media (svc/storage) instead of leaving it null (NPE).
        svc.put("mount", "android.os.storage.IStorageManager");
        // KeyguardManager's ctor does ServiceManager.getServiceOrThrow("trust") (throws without it);
        // a no-op ITrustManager proxy is enough (isDeviceLocked/isKeyguardLocked → false).
        svc.put("trust", "android.app.trust.ITrustManager");
        // StatusBarManager finds its service by name, and calls it without a null check.
        svc.put("statusbar", "com.android.internal.statusbar.IStatusBarService");
        svc.put("blob_store", "android.app.blob.IBlobStoreManager");
        // No projection is ever active, so there is nothing to report or stop.
        svc.put("media_projection", "android.media.projection.IMediaProjectionManager");
        // TelephonyRegistryManager (getSystemService("telephony_registry")) registers telephony
        // callbacks and listeners with ITelephonyRegistry; HostTelephony calls them as the
        // host's modem changes. Its "phone" and "isub" are there only while there is a modem.
        svc.put("telephony.registry", "com.android.internal.telephony.ITelephonyRegistry");
        // LocationManager finds its service by name for what it does not do through the
        // manager object: isLocationEnabled() (its cache) and the GNSS callbacks. Unpublished,
        // those throw "No service published for: location". It is the service the manager has.
        svc.put("location", "android.location.ILocationManager");
        // WebView provider init reads IWebViewUpdateService.isMultiProcessEnabled() etc.; a no-op proxy
        // (multiprocess=false, no updates) is enough — a4l installs the provider directly (see
        // installWebViewProvider), so the update-service is only queried for these secondary flags.
        svc.put("webviewupdate", "android.webkit.IWebViewUpdateService");
        // WallpaperManager.Globals resolves ServiceManager.getService("wallpaper") → IWallpaperManager
        // (getWallpaperColors for dynamic theming); a no-op proxy (colors → null, a valid "no colors"
        // response) is enough. No wallpaper host — set/clear are dropped. Single desktop surface.
        svc.put("wallpaper", "android.app.IWallpaperManager");
        // UiModeManager(Context) resolves ServiceManager.getServiceOrThrow("uimode") → IUiModeManager.
        // getCurrentModeType → UI_MODE_TYPE_NORMAL (desktop host, not car/desk/tv); night mode follows
        // the Configuration.uiMode a4l already sets (setColorScheme). React Native / AppCompat read it.
        svc.put("uimode", "android.app.IUiModeManager");
        // PowerManager routes isInteractive()/isPowerSaveMode()/wake locks through IPowerManager.
        // makePowerHandler answers the display-state queries truthfully for a desktop host (screen
        // on, no battery saver); wake-lock acquire/release no-op.
        svc.put("power", "android.os.IPowerManager");
        // MediaSession routes through ISessionManager; makeSessionManagerHandler returns a no-op
        // ISession (with a no-op ISessionController) so MediaSession construction completes.
        svc.put("media_session", "android.media.session.ISessionManager");
        // android.media.MediaRouter asks for IMediaRouterService when it is made; one that
        // keeps no client state and has no remote routes is enough for the local route.
        // MediaRouter2 will not be made without the system's route and session, which
        // makeMediaRouterHandler gives.
        svc.put("media_router", "android.media.IMediaRouterService");
        // An Activity makes its SearchManager when a menu holds a SearchView; a no-op service
        // answers that no Activity is searchable.
        svc.put("search", "android.app.ISearchManager");
        // android.hardware.Camera finds AppOps by name as it opens a camera, watches whether
        // it may play its shutter sound, and asks once; with nothing published the watch
        // threw and no camera opened. Every op is allowed, as getSystemService("appops")
        // answers, and a watch is taken and never called.
        svc.put("appops", "com.android.internal.app.IAppOpsService");
        // ContentResolver.takePersistableUriPermission and getPersistedUriPermissions, which an
        // app calls on a file the user chose (HostFiles): kept, and listed back.
        svc.put("uri_grants", "android.app.IUriGrantsManager");
        // Build.getSerial. A desktop has no serial an app should see: "unknown", which is
        // Android's answer for a device without one. Play services' check-in asks for it.
        svc.put("device_identifiers", "android.os.IDeviceIdentifiersPolicyService");
        // The framework's own lookups, which do not go through the app's PackageManager.
        // Environment's shared directories ask it for the app's name while there is no
        // Application yet, so in what the Application's class sets up first.
        svc.put("package", "android.content.pm.IPackageManager");
        Class<?> ism = Class.forName("android.os.IServiceManager");
        Object proxy = java.lang.reflect.Proxy.newProxyInstance(
                ism.getClassLoader(), new Class<?>[]{ism},
                (p, method, a) -> {
                    final String mn = method.getName();
                    if ("addService".equals(mn) && a != null && a.length >= 2
                            && a[1] instanceof android.os.IBinder) {
                        // Published for the other a4l process on the link, if there is one.
                        BinderLink.publish((String) a[0], (android.os.IBinder) a[1]);
                        return null;
                    }
                    if ("getService".equals(mn) || "checkService".equals(mn)) {
                        String name = (String) a[0];
                        if ("media.camera".equals(name)) return CameraService.get();
                        String ifaceName = svc.get(name);
                        if (ifaceName == null) ifaceName = HostTelephony.service(name);
                        if (ifaceName == null) {
                            // Not one of a4l's: the other process may have published it.
                            android.os.IBinder got =
                                    BinderLink.active() ? BinderLink.lookup(name) : null;
                            if (got == null && BinderLink.TRACE && sTraced.add("service " + name))
                                android.util.Log.i("acl.binder", "service " + name + ": none");
                            return got;
                        }
                        Class<?> iface = Class.forName(ifaceName);
                        final Object localIface = "notification".equals(name)
                                ? makeNotificationHandler(iface)
                                : "display".equals(name) ? makeDisplayHandler(iface)
                                : "audio".equals(name) ? makeAudioHandler(iface)
                                : "mount".equals(name) ? makeStorageHandler(iface)
                                : "uimode".equals(name) ? makeUiModeHandler(iface)
                                : "power".equals(name) ? makePowerHandler(iface)
                                : "statusbar".equals(name) ? makeStatusBarHandler(iface)
                                : "blob_store".equals(name) ? makeBlobStoreHandler(iface)
                                : "media_session".equals(name) ? makeSessionManagerHandler(iface)
                                : "media_router".equals(name) ? makeMediaRouterHandler(iface)
                                : "activity_task".equals(name) ? makeActivityTaskHandler(iface)
                                : "activity".equals(name) ? makeActivityManagerHandler(iface)
                                : "window".equals(name) ? makeWindowManagerHandler(iface)
                                : "location".equals(name) ? AclLocationManager.newService()
                                : "appops".equals(name) ? makeAppOpsHandler(iface)
                                : "phone".equals(name) || "isub".equals(name)
                                        || "isms".equals(name) || "telecom".equals(name)
                                        || "carrier_config".equals(name)
                                        ? HostTelephony.newService(iface)
                                : "telephony.registry".equals(name)
                                        ? HostTelephony.newRegistry(iface)
                                : "uri_grants".equals(name) ? HostFiles.uriGrants(iface)
                                : "package".equals(name) ? makePackageHandler(iface)
                                : "device_identifiers".equals(name)
                                        ? java.lang.reflect.Proxy.newProxyInstance(
                                                iface.getClassLoader(), new Class<?>[]{iface},
                                                (ip, im, ia) -> im.getReturnType()
                                                        == String.class ? android.os.Build.UNKNOWN
                                                        : defaultValue(im.getReturnType()))
                                : noop(iface);
                        final String descriptor = ifaceName;  // AIDL DESCRIPTOR == interface FQN
                        // Proxy IBinder (an interface) rather than new Binder() — the latter
                        // needs Binder natives. asInterface() calls queryLocalInterface and
                        // uses the local stub directly.
                        return java.lang.reflect.Proxy.newProxyInstance(
                                iface.getClassLoader(), new Class<?>[]{android.os.IBinder.class},
                                (bp, bm, ba) -> {
                                    if ("queryLocalInterface".equals(bm.getName()))
                                        return descriptor.equals(ba[0]) ? localIface : null;
                                    Class<?> brt = bm.getReturnType();
                                    if (brt == boolean.class) return false;
                                    if (brt == int.class) return 0;
                                    return null;
                                });
                    }
                    Class<?> rt = method.getReturnType();
                    if (rt == boolean.class) return false;
                    if (rt == int.class) return 0;
                    return null;
                });
        java.lang.reflect.Field f =
                Class.forName("android.os.ServiceManager").getDeclaredField("sServiceManager");
        f.setAccessible(true);
        f.set(null, proxy);
    }

    // ── GLSurfaceView (Stage 3) ────────────────────────────────────────────────────────────
    // a4l has no Binder/ViewRootImpl-backed Surface, so a SurfaceView's updateSurface() never
    // creates a Surface and surfaceCreated never fires — its GLThread blocks forever in
    // eglCreateWindowSurface. These helpers let a4l route a GLSurfaceView app to the GL present
    // and hand its SurfaceView a ready Surface (backed natively by a4l's toplevel wl_surface).

    // Does the view tree contain an android.view.SurfaceView (e.g. a GLSurfaceView)?
    public static boolean hasSurfaceView(android.view.View v) {
        return findSurfaceView(v) != null;
    }

    // Does the view tree contain a SurfaceView the app renders GL into? Such an app is given
    // the GL present, where the whole window is the GL surface. Any other SurfaceView is a
    // video surface: the app stays on the View-tree present and the SurfaceView gets a decoder
    // Surface when it is laid out (maybeInjectVideoSurface).
    //
    // The GL present draws none of the app's other views. A game that shows one over its
    // picture is not seen doing it: Zwift edits text in an EditText it lays over the game,
    // and what is typed shows only once the field is left. ACL_SURFACEVIEW=plane keeps such
    // an app on the View-tree present, with its GL on the plane under the views
    // (maybeInjectGlPlane), as for a GL view in an Activity after the first. A Flutter app
    // is kept there too: it shows a web page or a map as a view among its own picture.
    public static boolean hasGlSurfaceView(android.view.View v) {
        // A window that takes its own surface (NativeActivity) is all native GL.
        if (NativeActivityHost.takenSurface(v) != null) {
            android.util.Log.i("acl", "the window takes its surface -> GL present");
            return true;
        }
        android.view.SurfaceView sv = findSurfaceView(v);
        if (sv == null) return false;
        boolean gl = isGlSurfaceView(sv);
        boolean present = gl && !glOnPlane() && !PresentDriver.viewsWithEngine();
        android.util.Log.i("acl", "SurfaceView at launch: " + sv.getClass().getName()
                + (present ? " -> GL present"
                        : gl ? " -> GL on the plane under the View-tree present"
                        : " -> video surface on the View-tree present"));
        return present;
    }

    /**
     * Whether the window is the GL view's: the Activity on top is a game's (NativeActivity,
     * or the Games SDK's GameActivity, whose splash view over the game goes when it has
     * loaded), or, from the view up to the window's content, no parent has another child
     * that is shown, as on a Flutter screen. A browser's window, with its toolbar beside the
     * page, is not, and its views must be drawn: it stays on the View-tree present, its GL
     * on the plane under them.
     */
    static boolean glViewIsWholeWindow(android.view.View decor) {
        if (NativeActivityHost.takenSurface(decor) != null) return true;
        final ActivityRecord top = sTask.peek();
        for (Class<?> c = top == null ? null : top.activity.getClass(); c != null;
                c = c.getSuperclass()) {
            final String n = c.getName();
            if (n.equals("android.app.NativeActivity")
                    || n.equals("com.google.androidgamesdk.GameActivity")) {
                return true;
            }
        }
        final android.view.SurfaceView sv = findSurfaceView(decor);
        if (sv == null) return false;
        android.view.View v = sv;
        while (v.getId() != android.R.id.content
                && v.getParent() instanceof android.view.ViewGroup) {
            final android.view.ViewGroup g = (android.view.ViewGroup) v.getParent();
            for (int i = 0; i < g.getChildCount(); i++) {
                final android.view.View other = g.getChildAt(i);
                if (other != v && other.getVisibility() == android.view.View.VISIBLE) {
                    android.util.Log.i("acl", "the GL view shares its window with "
                            + other.getClass().getName() + " -> the View-tree present");
                    return false;
                }
            }
            v = g;
        }
        return true;
    }

    static boolean glOnPlane() {
        return "plane".equals(System.getenv("ACL_SURFACEVIEW"));
    }

    // Nothing at launch says what an app will do with a SurfaceView, so the class decides.
    // Every engine that renders GL brings its own subclass: GLSurfaceView and what extends it
    // (libGDX, cocos), Flutter's FlutterSurfaceView, SDL's SDLSurface. A player lays out the
    // platform class itself, or VideoView. So android.view.SurfaceView exactly, and VideoView,
    // are video; any other subclass is GL. An app that renders GL into a plain SurfaceView
    // from native code is the case this gets wrong; ACL_SURFACEVIEW=gl (or =video) overrides.
    // =plane is GL too, on the plane rather than the GL present (hasGlSurfaceView).
    // One such engine is told by where its view sits: Unity lays out a plain SurfaceView in
    // its player view, com.unity3d.player.UnityPlayer. Taken for video, it had no GL window,
    // and Unity's eglCreateWindowSurface failed.
    static boolean isGlSurfaceView(android.view.SurfaceView sv) {
        String mode = System.getenv("ACL_SURFACEVIEW");
        if ("gl".equals(mode) || "plane".equals(mode)) return true;
        if ("video".equals(mode)) return false;
        if (sv instanceof android.widget.VideoView) return false;
        if (inUnityPlayer(sv)) return true;
        return sv.getClass() != android.view.SurfaceView.class;
    }

    private static boolean inUnityPlayer(android.view.View v) {
        for (android.view.ViewParent p = v.getParent(); p != null; p = p.getParent()) {
            for (Class<?> c = p.getClass(); c != null; c = c.getSuperclass()) {
                if ("com.unity3d.player.UnityPlayer".equals(c.getName())) return true;
            }
        }
        return false;
    }

    private static android.view.SurfaceView findSurfaceView(android.view.View v) {
        if (v instanceof android.view.SurfaceView) return (android.view.SurfaceView) v;
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) {
                android.view.SurfaceView sv = findSurfaceView(g.getChildAt(i));
                if (sv != null) return sv;
            }
        }
        return null;
    }

    // The size SurfaceView.updateSurface would set, and the frame its holder reports. An app
    // that gets the holder after surfaceChanged has the size only from getSurfaceFrame.
    private static void setSurfaceSize(android.view.SurfaceView sv, int w, int h)
            throws Exception {
        Class<?> c = android.view.SurfaceView.class;
        setIntField(c, sv, "mSurfaceWidth", w);
        setIntField(c, sv, "mSurfaceHeight", h);
        Object frame = getField(c, sv, "mSurfaceFrame");
        if (frame instanceof android.graphics.Rect) {
            ((android.graphics.Rect) frame).set(0, 0, w, h);
        }
    }

    // The size of the GL window's surface as the app was last told. Main thread.
    private static int sGlSurfaceW, sGlSurfaceH;

    // Inject a ready Surface into the SurfaceView, bypassing updateSurface() entirely: mark the
    // state fields and invoke the registered SurfaceHolder.Callbacks (a GLSurfaceView registers
    // itself). The GLThread then unblocks and calls eglCreateWindowSurface(holder); a4l's EGLImpl
    // hook backs it with the toplevel wl_surface, so mNativeObject stays 0 (the GL path never
    // dereferences it). Runs on the main thread.
    public static void injectGlSurface(android.view.View decor, int w, int h) {
        sGlSurfaceW = w;
        sGlSurfaceH = h;
        try {
            android.view.SurfaceHolder.Callback2 taker = NativeActivityHost.takenSurface(decor);
            if (taker != null) {
                NativeActivityHost.surfaceReady(decor, taker, w, h);
                return;
            }
            android.view.SurfaceView sv = findSurfaceView(decor);
            if (sv == null) return;
            Class<?> c = android.view.SurfaceView.class;
            int fmt = getIntField(c, sv, "mRequestedFormat", android.graphics.PixelFormat.RGBX_8888);
            setField(c, sv, "mHaveFrame", Boolean.TRUE);
            setField(c, sv, "mVisible", Boolean.TRUE);
            setField(c, sv, "mRequestedVisible", Boolean.TRUE);
            setField(c, sv, "mSurfaceCreated", Boolean.TRUE);
            setSurfaceSize(sv, w, h);
            setIntField(c, sv, "mFormat", fmt);
            android.view.SurfaceHolder holder = sv.getHolder();
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb == null) continue;
                cb.surfaceCreated(holder);
                cb.surfaceChanged(holder, fmt, w, h);
            }
            android.util.Log.i("acl", "injectGlSurface: SurfaceView surfaceCreated (" + w + "x" + h + ")");
        } catch (Throwable t) {
            android.util.Log.w("acl", "injectGlSurface failed: " + t);
        }
    }

    // The GL window is off the screen (moveTaskToBack): the app is told its surface is gone,
    // as on Android when an Activity stops, and its renderer lets go of it before this
    // returns. injectGlSurface gives it a surface again. Main thread.
    static void releaseGlSurface(android.view.View decor) {
        try {
            android.view.SurfaceHolder.Callback2 taker = NativeActivityHost.takenSurface(decor);
            if (taker != null) {
                NativeActivityHost.surfaceGone(taker);
                return;
            }
            android.view.SurfaceView sv = findSurfaceView(decor);
            if (sv == null) return;
            Class<?> c = android.view.SurfaceView.class;
            android.view.SurfaceHolder holder = sv.getHolder();
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb != null) cb.surfaceDestroyed(holder);
            }
            setField(c, sv, "mSurfaceCreated", Boolean.FALSE);
            android.util.Log.i("acl", "releaseGlSurface: SurfaceView surfaceDestroyed");
        } catch (Throwable t) {
            android.util.Log.w("acl", "releaseGlSurface failed: " + t);
        }
    }

    // The compositor resized a GL app's window (nDispatch -> gl_session_resize). The Surface is
    // the same one at a new size, so the holder's callbacks get surfaceChanged and not a
    // destroy and create: a GLSurfaceView hands it to its renderer as onSurfaceChanged, and
    // Flutter's FlutterSurfaceView to its engine. Main thread.
    public static void resizeGlSurface(android.view.View decor, int w, int h) {
        sGlSurfaceW = w;
        sGlSurfaceH = h;
        try {
            android.view.SurfaceHolder.Callback2 taker = NativeActivityHost.takenSurface(decor);
            if (taker != null) {
                NativeActivityHost.surfaceResized(taker, w, h);
                return;
            }
            android.view.SurfaceView sv = findSurfaceView(decor);
            if (sv == null) return;
            Class<?> c = android.view.SurfaceView.class;
            setSurfaceSize(sv, w, h);
            int fmt = getIntField(c, sv, "mFormat", android.graphics.PixelFormat.RGBX_8888);
            android.view.SurfaceHolder holder = sv.getHolder();
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb != null) cb.surfaceChanged(holder, fmt, w, h);
            }
            android.util.Log.i("acl", "resizeGlSurface: surfaceChanged (" + w + "x" + h + ")");
        } catch (Throwable t) {
            android.util.Log.w("acl", "resizeGlSurface failed: " + t);
        }
    }

    // The compositor resized a View-tree app's window (nDispatch -> view_session_resize). On
    // Android a window that changes size is a configuration change: the resources take the new
    // screen size, the application and each activity get onConfigurationChanged, and the view
    // tree is told and laid out again. a4l's window is its display (DISPLAY_W/H), so that moves
    // too. Every activity is treated as if it declared screenSize|smallestScreenSize|
    // screenLayout|orientation in configChanges: none is destroyed and created again, which a4l
    // cannot do. An app that needs a relaunch to pick up, say, a layout-sw600dp resource keeps
    // the layout it inflated. Main thread.
    //
    // `keyboard`: the on-screen keyboard is up, or has just gone. A window that only got lower
    // then has the keyboard under it: the views are laid out in what is left, and nothing else
    // changes, as on Android. Google Meet hides the keyboard when its configuration changes:
    // told of one here, it hid each keyboard as it came. The same when the window is back at
    // the display's height. Returns whether the window is lower for the keyboard now.
    public static boolean resizeWindow(android.view.View decor, int w, int h, boolean keyboard) {
        if (w <= 0 || h <= 0) return false;
        if (w == DISPLAY_W && (sResourcesDpi == 0 || sResourcesDpi == DISPLAY_DPI)
                && (h == DISPLAY_H ? sKeyboardWindowH != 0 : keyboard && h < DISPLAY_H)) {
            sKeyboardWindowH = h == DISPLAY_H ? 0 : h;
            for (android.view.View d : decorsWith(decor)) {
                resizeViewRootFrames(d, w, h);
                d.requestLayout();
            }
            sSizeFrames = 10;
            android.util.Log.i("acl", "resizeWindow: " + w + "x" + h
                    + (h == DISPLAY_H ? ", the keyboard is gone" : ", for the keyboard"));
            return h != DISPLAY_H;
        }
        try {
            DISPLAY_W = w;
            DISPLAY_H = h;
            sKeyboardWindowH = 0;
            final android.content.res.Configuration cfg = appConfiguration();
            // The application is handed this one, and reads the device's language from it. Not
            // Locale.getDefault(): an app that has a language setting of its own changes that.
            cfg.setLocales(Resources.getSystem().getConfiguration().getLocales());
            final android.util.DisplayMetrics dm = appMetrics();
            final boolean density = sResourcesDpi != 0 && sResourcesDpi != DISPLAY_DPI;
            sResourcesDpi = DISPLAY_DPI;
            // Every Resources an app can reach, once each. They may share one implementation.
            java.util.Set<Resources> seen =
                    java.util.Collections.newSetFromMap(new java.util.IdentityHashMap<Resources, Boolean>());
            if (sAppContext != null) seen.add(sAppContext.getResources());
            if (sApplication != null) seen.add(sApplication.getResources());
            for (ActivityRecord r : sTask) seen.add(r.activity.getResources());
            seen.add(Resources.getSystem());
            seen.remove(null);
            for (Resources r : seen) applyDisplaySize(r, cfg, dm, density);
            // ViewConfiguration keeps one instance a density, with the software layer limit
            // it took from the display's bounds when it was made. The next one made takes
            // the new bounds: a View larger than the old display is still drawn.
            try {
                final java.lang.reflect.Field made =
                        android.view.ViewConfiguration.class.getDeclaredField("sConfigurations");
                made.setAccessible(true);
                ((android.util.SparseArray<?>) made.get(null)).clear();
            } catch (ReflectiveOperationException | RuntimeException e) {
                android.util.Log.w("acl", "resizeWindow: ViewConfiguration keeps its limit: " + e);
            }
            // The frames a hollow ViewRootImpl answers getWindowVisibleDisplayFrame from.
            final java.util.List<android.view.View> decors = decorsWith(decor);
            for (android.view.View d : decors) resizeViewRootFrames(d, w, h);
            if (sApplication != null) sApplication.onConfigurationChanged(cfg);
            // Bottom of the task first, as each would have seen it had it been on top.
            java.util.Iterator<ActivityRecord> it = sTask.descendingIterator();
            while (it.hasNext()) {
                android.app.Activity a = it.next().activity;
                try {
                    android.content.res.Configuration ac = a.getResources().getConfiguration();
                    try { setField(android.app.Activity.class, a, "mCurrentConfig",
                            new android.content.res.Configuration(ac)); } catch (Throwable ignored) {}
                    a.onConfigurationChanged(new android.content.res.Configuration(ac));
                } catch (Throwable t) {
                    android.util.Log.w("acl", "resizeWindow: " + a.getClass().getName()
                            + ".onConfigurationChanged threw: " + t);
                }
            }
            for (android.view.View d : decors) {
                d.dispatchConfigurationChanged(d.getResources().getConfiguration());
                d.requestLayout();
            }
            sSizeFrames = 10;
            android.util.Log.i("acl", "resizeWindow: " + w + "x" + h + " (" + cfg.screenWidthDp + "x"
                    + cfg.screenHeightDp + " dp" + (density ? ", now " + DISPLAY_DPI + " dpi" : "")
                    + "), " + sTask.size() + " activity(ies) told");
        } catch (Throwable t) {
            android.util.Log.w("acl", "resizeWindow failed: " + t);
        }
        return false;
    }

    // `decor`, and those of the task's activities, once each. Main thread.
    private static java.util.List<android.view.View> decorsWith(android.view.View decor) {
        final java.util.List<android.view.View> decors = new java.util.ArrayList<>();
        if (decor != null) decors.add(decor);
        for (ActivityRecord r : sTask) {
            final android.view.Window win = r.activity.getWindow();
            final android.view.View d = win != null ? win.peekDecorView() : null;
            if (d != null && !decors.contains(d)) decors.add(d);
        }
        return decors;
    }

    private static void resizeViewRootFrames(android.view.View decor, int w, int h) {
        try {
            Object vri = android.view.View.class.getMethod("getViewRootImpl").invoke(decor);
            if (vri == null) return;
            Class<?> vriCls = Class.forName("android.view.ViewRootImpl");
            Object frames = getField(vriCls, vri, "mTmpFrames");
            if (frames != null) {
                for (String fld : new String[]{"frame", "displayFrame", "parentFrame"}) {
                    try {
                        Object r = frames.getClass().getField(fld).get(frames);
                        if (r instanceof android.graphics.Rect) ((android.graphics.Rect) r).set(0, 0, w, h);
                    } catch (Throwable ignored) {}
                }
            }
            Object win = getField(vriCls, vri, "mWinFrame");
            if (win instanceof android.graphics.Rect) ((android.graphics.Rect) win).set(0, 0, w, h);
        } catch (Throwable ignored) {}
    }

    // A video SurfaceView we have already backed with a real Surface (so we fire surfaceCreated once).
    private static java.lang.ref.WeakReference<android.view.SurfaceView> sVideoSv;
    // The size the app was last told its video surface has.
    private static int sVideoW, sVideoH;

    /**
     * An Activity transition: forgets the video SurfaceView and releases the GL plane of an
     * Activity that is no longer on screen, so the next screen is given its own. Returns
     * true when one is still in use, by an Activity that is on screen under a translucent
     * one or that the translucent one has just left.
     */
    public static boolean dropHiddenPlanes() {
        final android.view.SurfaceView video = sVideoSv != null ? sVideoSv.get() : null;
        final boolean keepVideo = video != null && onScreen(video);
        if (!keepVideo) releaseVideoSurface();
        final android.view.SurfaceView gl = sGlPlaneSv != null ? sGlPlaneSv.get() : null;
        final boolean keepGl = gl != null && onScreen(gl);
        if (!keepGl) releaseGlPlane();
        return keepVideo || keepGl;
    }

    // A SurfaceView that an engine draws GL into, in an app that is on the View-tree present:
    // a map under the app's own views (Waze), a game board beside its menus. The whole window
    // is not the GL surface, as it is for an app whose first Activity is one (runGl), and the
    // view is not a video. Its EGL window is an offscreen one (PresentDriver.setGlPlane, and
    // eglCreateWindowSurface's hook in the runtime) whose frames are shown on the plane under
    // the view tree, through a hole punched where the view is.
    private static java.lang.ref.WeakReference<android.view.SurfaceView> sGlPlaneSv;
    private static int sGlPlaneW, sGlPlaneH;

    // A SurfaceView the app has hidden, or taken out of its window, has no surface on Android:
    // who draws into it is told, and what it showed goes. One that was never shown keeps the
    // one it was given early (planeSurfaceView). Before a frame, main thread.
    private static void releaseHiddenViews() {
        final android.view.SurfaceView video = sVideoSv != null ? sVideoSv.get() : null;
        if (video != null && wasHidden(video)) {
            fillPlaneHole(video);
            releaseVideoSurface();
        }
        final android.view.SurfaceView gl = sGlPlaneSv != null ? sGlPlaneSv.get() : null;
        if (gl != null && wasHidden(gl)) {
            fillPlaneHole(gl);
            releaseGlPlane();
        }
        for (android.view.SurfaceView sv :
                new java.util.ArrayList<android.view.SurfaceView>(sInTree.keySet())) {
            if (wasHidden(sv)) releaseInTree(sv);
        }
    }

    // The other GL SurfaceViews of a window: there is one plane, and a video call shows two
    // pictures. Each of these is drawn among the app's views, where the view is, by a
    // TextureView in the view's own overlay. The app draws into that one's SurfaceTexture: the
    // view's Surface holds what a Surface made on it holds. Main thread.
    private static final class InTree {
        final android.view.TextureView picture;
        android.view.Surface surface;  // null until the picture was first drawn
        int w, h;
        InTree(android.view.TextureView picture) { this.picture = picture; }
    }
    private static final java.util.WeakHashMap<android.view.SurfaceView, InTree> sInTree =
            new java.util.WeakHashMap<>();
    private static java.lang.reflect.Method sOverlayView;

    // Gives every GL SurfaceView on screen under `v` but the plane's its place in the tree.
    private static void prepareInTree(android.view.View v) {
        if (v instanceof android.view.SurfaceView) {
            final android.view.SurfaceView sv = (android.view.SurfaceView) v;
            if (sv.getWidth() <= 0 || sv.getHeight() <= 0 || !isGlSurfaceView(sv)) return;
            if (sGlPlaneSv != null && sGlPlaneSv.get() == sv) return;
            if (!canShow(sv)) return;
            sShownOnce.add(sv);
            try {
                showInTree(sv);
            } catch (Throwable t) {
                android.util.Log.w("acl", "a second SurfaceView has no surface: " + t);
            }
            return;
        }
        if (v instanceof android.view.ViewGroup) {
            final android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0; i < g.getChildCount(); i++) prepareInTree(g.getChildAt(i));
        }
    }

    private static void showInTree(android.view.SurfaceView sv) throws Exception {
        final Class<?> c = android.view.SurfaceView.class;
        final int w = sv.getWidth(), h = sv.getHeight();
        InTree in = sInTree.get(sv);
        if (in == null) {
            if (sOverlayView == null) {
                sOverlayView = android.view.ViewOverlay.class.getDeclaredMethod("getOverlayView");
                sOverlayView.setAccessible(true);
            }
            in = new InTree(new android.view.TextureView(sv.getContext()));
            in.picture.setOpaque(!wantsAlpha(sv));
            ((android.view.ViewGroup) sOverlayView.invoke(sv.getOverlay())).addView(in.picture);
            sInTree.put(sv, in);
        }
        final boolean resized = in.w != w || in.h != h;
        if (resized) {
            in.w = w;
            in.h = h;
            in.picture.measure(
                    android.view.View.MeasureSpec.makeMeasureSpec(w,
                            android.view.View.MeasureSpec.EXACTLY),
                    android.view.View.MeasureSpec.makeMeasureSpec(h,
                            android.view.View.MeasureSpec.EXACTLY));
            in.picture.layout(0, 0, w, h);
        }
        prepareTextureView(in.picture);
        final int fmt = getIntField(c, sv, "mRequestedFormat",
                android.graphics.PixelFormat.RGBX_8888);
        final android.view.SurfaceHolder holder = sv.getHolder();
        if (in.surface != null) {
            if (!resized) return;
            setSurfaceSize(sv, w, h);
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb != null) cb.surfaceChanged(holder, fmt, w, h);
            }
            return;
        }
        if (!in.picture.isAvailable()) return;
        final android.view.Surface held = (android.view.Surface) getField(c, sv, "mSurface");
        if (held == null) return;
        in.surface = new android.view.Surface(in.picture.getSurfaceTexture());
        setField(android.view.Surface.class, held, "mNativeObject",
                getField(android.view.Surface.class, in.surface, "mNativeObject"));
        // mHaveFrame stays false, as for a video view (maybeInjectVideoSurface), and
        // mDrawFinished too: with it the view would clear its place, as over a plane.
        setField(c, sv, "mDrawFinished", Boolean.FALSE);
        setField(c, sv, "mVisible", Boolean.TRUE);
        setField(c, sv, "mRequestedVisible", Boolean.TRUE);
        setField(c, sv, "mSurfaceCreated", Boolean.TRUE);
        setSurfaceSize(sv, w, h);
        setIntField(c, sv, "mFormat", fmt);
        for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
            if (cb == null) continue;
            cb.surfaceCreated(holder);
            cb.surfaceChanged(holder, fmt, w, h);
        }
        android.util.Log.i("acl", "a second SurfaceView, " + sv.getClass().getName() + " " + w
                + "x" + h + ", is drawn among the views");
    }

    private static void releaseInTree(android.view.SurfaceView sv) {
        final InTree in = sInTree.remove(sv);
        if (in == null) return;
        try {
            final Class<?> c = android.view.SurfaceView.class;
            if (in.surface != null) {
                final android.view.SurfaceHolder holder = sv.getHolder();
                for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                    if (cb != null) cb.surfaceDestroyed(holder);
                }
                setField(c, sv, "mSurfaceCreated", Boolean.FALSE);
                final Object held = getField(c, sv, "mSurface");
                if (held != null) {
                    setField(android.view.Surface.class, held, "mNativeObject", Long.valueOf(0L));
                }
            }
            ((android.view.ViewGroup) sOverlayView.invoke(sv.getOverlay()))
                    .removeView(in.picture);
            if (in.surface != null) in.surface.release();
        } catch (Throwable t) {
            android.util.Log.w("acl", "releaseInTree failed: " + t);
        }
    }

    private static void releaseAllInTree() {
        for (android.view.SurfaceView sv :
                new java.util.ArrayList<android.view.SurfaceView>(sInTree.keySet())) {
            releaseInTree(sv);
        }
    }

    // The SurfaceViews that have been shown.
    private static final java.util.Set<android.view.SurfaceView> sShownOnce =
            java.util.Collections.newSetFromMap(new java.util.WeakHashMap<>());

    // Whether the view was on screen and is not now.
    private static boolean wasHidden(android.view.SurfaceView sv) {
        if (!canShow(sv)) return sShownOnce.contains(sv);
        sShownOnce.add(sv);
        return false;
    }

    private static boolean canShow(android.view.View view) {
        if (!view.isAttachedToWindow()) return false;
        for (Object v = view; v instanceof android.view.View;
                v = ((android.view.View) v).getParent()) {
            if (((android.view.View) v).getVisibility() != android.view.View.VISIBLE) return false;
        }
        return true;
    }

    // {handle, width, height} of the surface each video view was given last. The same one is
    // given again to a view that is shown again: its buffers are never freed, as a decoder may
    // still hold it.
    private static final java.util.WeakHashMap<android.view.SurfaceView, long[]> sVideoHandles =
            new java.util.WeakHashMap<>();

    private static long videoSurfaceFor(android.view.SurfaceView sv, int w, int h) {
        final long[] had = sVideoHandles.get(sv);
        final long again = had != null && had[1] == w && had[2] == h ? had[0] : 0L;
        final long handle = PresentDriver.makeVideoSurface(w, h, again);
        if (handle != 0L) sVideoHandles.put(sv, new long[] {handle, w, h});
        return handle;
    }

    // The Activity that holds a player's SurfaceView is no longer shown: the view is told its
    // surface is gone, as on Android, where that is what makes a player stop drawing to it.
    // Not told, a player went on decoding, and its pictures went on to the plane under the
    // next screen: unseen under views, and over an engine's picture where that screen has
    // one (GlPlane). The view gets a surface again when it is next found on screen
    // (maybeInjectVideoSurface). Main thread.
    private static void releaseVideoSurface() {
        final android.view.SurfaceView sv = sVideoSv != null ? sVideoSv.get() : null;
        sVideoSv = null;
        if (sv == null) return;
        // First: another process that draws into it is told now, and the callbacks below may
        // wait for that process to stop.
        // The handle is the one the view was given: a view taken out of its window has
        // cleared its Surface by now.
        final long[] had = sVideoHandles.get(sv);
        if (had != null) PresentDriver.planeSurfaceGone(had[0]);
        try {
            Class<?> c = android.view.SurfaceView.class;
            android.view.SurfaceHolder holder = sv.getHolder();
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb != null) cb.surfaceDestroyed(holder);
            }
            setField(c, sv, "mSurfaceCreated", Boolean.FALSE);
        } catch (Throwable t) {
            android.util.Log.w("acl", "releaseVideoSurface failed: " + t);
        }
    }

    // The Activity that holds the view is no longer the one shown: its surface goes, as it
    // does on Android when an Activity stops, and comes back with surfaceCreated when the
    // view is found again (maybeInjectGlPlane). Main thread.
    private static void releaseGlPlane() {
        final android.view.SurfaceView sv = sGlPlaneSv != null ? sGlPlaneSv.get() : null;
        sGlPlaneSv = null;
        if (sv == null) return;
        try {
            Class<?> c = android.view.SurfaceView.class;
            android.view.SurfaceHolder holder = sv.getHolder();
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb != null) cb.surfaceDestroyed(holder);
            }
            setField(c, sv, "mSurfaceCreated", Boolean.FALSE);
            markGlPlaneSurface(sv, false);
        } catch (Throwable t) {
            android.util.Log.w("acl", "releaseGlPlane failed: " + t);
        }
        PresentDriver.setGlPlane(0, 0, 0, 0, false, false);
        sGlPlaneOnTop = false;
    }

    // Whether the view's plane goes over the app's surface: the view asks to be over its
    // window (SurfaceView.setZOrderOnTop, which a Flutter screen with a clear background
    // does), and its Activity is the one on top. What is clear in its picture then shows
    // the window, and the Activity under a translucent one with it. The plane was always
    // under the views, through a hole: what was clear showed nothing, black.
    //
    // In an Activity that another is shown over, the plane stays under, as before: there is
    // one surface for all the Activities' views, and a plane over it would be over the top
    // Activity's as well.
    private static boolean overWindow(android.view.SurfaceView sv) {
        final android.view.View top = sTopDecor != null ? sTopDecor.get() : null;
        return top != null && sv.getRootView() == top
                && getIntField(android.view.SurfaceView.class, sv, "mSubLayer", -2) > 0;
    }
    // Whether the view asked for a surface with alpha (SurfaceHolder.setFormat). Android
    // shows a surface as opaque unless it did, whatever its EGL config holds.
    private static boolean wantsAlpha(android.view.SurfaceView sv) {
        return android.graphics.PixelFormat.formatHasAlpha(getIntField(
                android.view.SurfaceView.class, sv, "mRequestedFormat",
                android.graphics.PixelFormat.RGBX_8888));
    }
    private static boolean sGlPlaneOnTop;
    private static java.lang.ref.WeakReference<android.view.View> sTopDecor;

    // What Surface.mNativeObject holds for the Surface of a GL view on the plane. The
    // window is made by eglCreateWindowSurface, whatever Surface it is given, so there is
    // no native object to name; but Surface.isValid() is "mNativeObject != 0", and a map
    // view's renderer (Mapbox) waits for a valid Surface before it makes its window. Not a
    // pointer: every native reader of the field checks it against the live image readers
    // first (reader_live), and release is a no-op.
    private static final long GL_PLANE_SURFACE = 1L;

    // The view's Surface is valid while the view has its plane, and not after.
    private static void markGlPlaneSurface(android.view.SurfaceView sv, boolean valid)
            throws Exception {
        final android.view.Surface surf = (android.view.Surface)
                getField(android.view.SurfaceView.class, sv, "mSurface");
        if (surf == null) return;
        final Object now = getField(android.view.Surface.class, surf, "mNativeObject");
        final long held = now instanceof Long ? (Long) now : 0L;
        if (valid && held == 0L) {
            setField(android.view.Surface.class, surf, "mNativeObject",
                    Long.valueOf(GL_PLANE_SURFACE));
        } else if (!valid && held == GL_PLANE_SURFACE) {
            setField(android.view.Surface.class, surf, "mNativeObject", Long.valueOf(0L));
        }
    }

    private static void maybeInjectGlPlane(android.view.SurfaceView sv, int[] loc, int w, int h)
            throws Exception {
        Class<?> c = android.view.SurfaceView.class;
        final boolean onTop = overWindow(sv);
        if (sGlPlaneSv != null && sGlPlaneSv.get() == sv) {  // backed: keep the plane where it is
            if (onTop != sGlPlaneOnTop) {
                // Its Activity was covered, or is on top again: the hole comes and goes
                // with the plane's place.
                sGlPlaneOnTop = onTop;
                if (onTop) fillPlaneHole(sv);
                else punchPlaneHole(sv);
            }
            PresentDriver.setGlPlane(loc[0], loc[1], w, h, onTop, wantsAlpha(sv));
            if (w != sGlPlaneW || h != sGlPlaneH) {
                sGlPlaneW = w;
                sGlPlaneH = h;
                setSurfaceSize(sv, w, h);
                int fmt = getIntField(c, sv, "mFormat", android.graphics.PixelFormat.RGBX_8888);
                android.view.SurfaceHolder holder = sv.getHolder();
                for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                    if (cb != null) cb.surfaceChanged(holder, fmt, w, h);
                }
            }
            return;
        }
        // Another view's, in an Activity that is still on top. That one may be drawn among the
        // views from here on (prepareInTree), where the hole would clear it.
        final android.view.SurfaceView before = sGlPlaneSv != null ? sGlPlaneSv.get() : null;
        if (before != null) fillPlaneHole(before);
        releaseGlPlane();
        releaseInTree(sv);
        sGlPlaneOnTop = onTop;
        PresentDriver.setGlPlane(loc[0], loc[1], w, h, onTop, wantsAlpha(sv));
        int fmt = getIntField(c, sv, "mRequestedFormat", android.graphics.PixelFormat.RGBX_8888);
        // mHaveFrame stays false, as for a video view (maybeInjectVideoSurface).
        setField(c, sv, "mVisible", Boolean.TRUE);
        setField(c, sv, "mRequestedVisible", Boolean.TRUE);
        setField(c, sv, "mSurfaceCreated", Boolean.TRUE);
        setSurfaceSize(sv, w, h);
        setIntField(c, sv, "mFormat", fmt);
        markGlPlaneSurface(sv, true);
        sGlPlaneSv = new java.lang.ref.WeakReference<>(sv);
        sGlPlaneW = w;
        sGlPlaneH = h;
        android.view.SurfaceHolder holder = sv.getHolder();
        for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
            if (cb == null) continue;
            cb.surfaceCreated(holder);
            cb.surfaceChanged(holder, fmt, w, h);
        }
        final int punched = onTop ? 0 : punchPlaneHole(sv);
        android.util.Log.i("acl", "maybeInjectGlPlane: " + sv.getClass().getName()
                + " surfaceCreated (" + w + "x" + h + " @" + loc[0] + "," + loc[1]
                + ") " + (onTop ? "over the window" : "punchHole nodes=" + punched));
    }

    // Take back the holes punchPlaneHole made in the view's node and its ancestors': the
    // plane is over the window now. The view punches none of its own while it is over its
    // parent (SurfaceView.draw).
    private static void fillPlaneHole(android.view.SurfaceView sv) {
        for (Object v = sv; v instanceof android.view.View;
                v = ((android.view.View) v).getParent()) {
            if (v.getClass().getName().contains("androidx.compose.ui.platform")) break;
            final long rn = renderNodeHandle((android.view.View) v);
            if (rn != 0L) PresentDriver.setVideoPunchHole(rn, false);
        }
        sv.invalidate();
    }

    // A TextureView makes its SurfaceTexture, and tells its listener the surface is available,
    // the first time it is drawn (TextureView.draw -> getTextureLayer). On Android that draw
    // comes from the display-list pass, which visits every visible child of a ViewGroup whether
    // or not the group's own drawChild draws it (ViewGroup.dispatchGetDisplayList). a4l draws a
    // tree with View.draw, which only reaches the children drawChild lets through. A group
    // that keeps its TextureView out of drawChild until the first frame is up never got a
    // surface, so the first frame never came.
    //
    // Called for each window before it is drawn: a visible, attached TextureView that has no
    // surface yet has its display list updated, as that pass would.
    static void prepareTextureViews(android.view.View root) {
        if (!(root instanceof android.view.ViewGroup)) {
            if (root instanceof android.view.TextureView) prepareTextureView((android.view.TextureView) root);
            return;
        }
        final android.view.ViewGroup group = (android.view.ViewGroup) root;
        for (int i = 0, n = group.getChildCount(); i < n; i++) {
            final android.view.View child = group.getChildAt(i);
            if (child == null || child.getVisibility() != android.view.View.VISIBLE) continue;
            if (child instanceof android.view.TextureView) {
                prepareTextureView((android.view.TextureView) child);
            } else if (child instanceof android.view.ViewGroup) {
                prepareTextureViews(child);
            }
        }
    }

    private static java.lang.reflect.Method sUpdateDisplayList;

    private static void prepareTextureView(android.view.TextureView tv) {
        if (tv.isAvailable() || !tv.isAttachedToWindow() || tv.getWidth() <= 0 || tv.getHeight() <= 0) {
            return;
        }
        try {
            if (sUpdateDisplayList == null) {
                sUpdateDisplayList = android.view.View.class.getMethod("updateDisplayListIfDirty");
            }
            tv.invalidate();  // dirty, so that the update records (and so draws) it
            sUpdateDisplayList.invoke(tv);
        } catch (Throwable t) {
            System.err.println("acl HostBootstrap: TextureView not prepared: " + t);
        }
    }

    // The SurfaceView the plane goes to. A window may hold several: YouTube keeps its watch
    // page's, with no size, ahead of the one its Shorts play in. The first one found was taken,
    // whatever it was, so a Short had sound and no picture. Now the first on screen is. With
    // none, the one that has the plane keeps it, or the first with a size gets it: an app may
    // hide its view until the first frame is up. Not one it has shown and hidden since.
    private static android.view.SurfaceView planeSurfaceView(android.view.View decor) {
        final android.view.SurfaceView[] sized = new android.view.SurfaceView[1];
        final android.view.SurfaceView shown =
                firstShownSurfaceView(decor, new android.graphics.Rect(), sized);
        if (shown != null) return shown;
        final android.view.SurfaceView held = sVideoSv != null ? sVideoSv.get() : null;
        return held != null && held.getRootView() == decor && held.getWidth() > 0
                && held.getHeight() > 0 ? held : sized[0];
    }

    private static android.view.SurfaceView firstShownSurfaceView(android.view.View v,
            android.graphics.Rect seen, android.view.SurfaceView[] sized) {
        if (v instanceof android.view.SurfaceView) {
            if (v.getWidth() <= 0 || v.getHeight() <= 0) return null;
            if (sized[0] == null && !wasHidden((android.view.SurfaceView) v)) {
                sized[0] = (android.view.SurfaceView) v;
            }
            return v.isShown() && v.getGlobalVisibleRect(seen)
                    ? (android.view.SurfaceView) v : null;
        }
        if (v instanceof android.view.ViewGroup) {
            final android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = 0, n = g.getChildCount(); i < n; i++) {
                final android.view.SurfaceView sv =
                        firstShownSurfaceView(g.getChildAt(i), seen, sized);
                if (sv != null) return sv;
            }
        }
        return null;
    }

    // Back a video SurfaceView (media3 PlayerView's content SurfaceView) with a REAL,
    // MediaCodec-decodable Surface in the Skia/Compose present path, and fire surfaceCreated so the
    // app calls player.setVideoSurface(it). Without this, ExoPlayer keeps rendering to a 64x64
    // PlaceholderSurface and SKIPS every frame (render=false) → the video never plays and the decoder
    // stalls. Unlike injectGlSurface (GL path, EGL-window holder, mNativeObject stays 0), here we set
    // the SurfaceView's Surface.mNativeObject to an a4l ReaderCtx whose queue the codec decodes into,
    // and route those frames to the wl_subsurface HW plane. Called each present frame (view appears
    // lazily via AndroidView after navigation); injects once, then just refreshes the plane bounds.
    // Returns whether the window has a SurfaceView that the plane now backs.
    public static boolean maybeInjectVideoSurface(android.view.View decor) {
        final android.view.SurfaceView sv = planeSurfaceView(decor);
        if (sv == null) return false;
        injectVideoSurface(sv);
        return (sVideoSv != null && sVideoSv.get() == sv)
                || (sGlPlaneSv != null && sGlPlaneSv.get() == sv);
    }

    private static void injectVideoSurface(android.view.SurfaceView sv) {
        try {
            final int w = sv.getWidth(), h = sv.getHeight();
            if (w <= 0 || h <= 0) return;  // not laid out yet — wait for real bounds
            final int[] loc = new int[2];
            sv.getLocationInWindow(loc);
            if (isGlSurfaceView(sv)) {  // an engine's view, not a player's
                maybeInjectGlPlane(sv, loc, w, h);
                return;
            }
            if (sVideoSv != null && sVideoSv.get() == sv) {  // already backed — keep the plane aligned
                PresentDriver.setVideoBounds(loc[0], loc[1], w, h);
                if (w != sVideoW || h != sVideoH) {
                    // The app laid its video View out again at another size: a media3 PlayerView
                    // does once it knows the picture's aspect ratio. The surface is the same one;
                    // the app is told its new size, as SurfaceView.updateSurface would.
                    sVideoW = w;
                    sVideoH = h;
                    Class<?> c = android.view.SurfaceView.class;
                    setSurfaceSize(sv, w, h);
                    int fmt = getIntField(c, sv, "mFormat", android.graphics.PixelFormat.RGBX_8888);
                    android.view.SurfaceHolder holder = sv.getHolder();
                    for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                        if (cb != null) cb.surfaceChanged(holder, fmt, w, h);
                    }
                }
                return;
            }
            if (System.getenv("ACL_MC_DIAG") != null) {  // one-shot: what region does the app lay the video into?
                StringBuilder chain = new StringBuilder();
                for (Object v = sv; v instanceof android.view.View; v = ((android.view.View) v).getParent()) {
                    android.view.View vv = (android.view.View) v;
                    int[] l = new int[2];
                    try { vv.getLocationInWindow(l); } catch (Throwable t) {}
                    chain.append("\n  ").append(vv.getClass().getName())
                         .append(" ").append(vv.getWidth()).append("x").append(vv.getHeight())
                         .append(" @").append(l[0]).append(",").append(l[1]);
                }
                android.util.Log.i("acl.mc", "video view chain:" + chain);
            }
            releaseVideoSurface();  // another view's, which is not the one shown now
            final long handle = videoSurfaceFor(sv, w, h);
            if (handle == 0L) return;
            Class<?> c = android.view.SurfaceView.class;
            android.view.Surface surf = (android.view.Surface) getField(c, sv, "mSurface");
            if (surf == null) return;
            setField(android.view.Surface.class, surf, "mNativeObject", Long.valueOf(handle));
            int fmt = getIntField(c, sv, "mRequestedFormat", android.graphics.PixelFormat.RGBX_8888);
            // mHaveFrame stays false. With it set, every later layout of the view runs
            // SurfaceView.updateSurface, which finds no window surface under a4l (there is no
            // ViewRootImpl surface), tells the app its surface is destroyed and throws on a
            // native a4l does not have. The player then has nowhere to show its frames. Resizes
            // are handled above instead.
            setField(c, sv, "mVisible", Boolean.TRUE);
            setField(c, sv, "mRequestedVisible", Boolean.TRUE);
            setField(c, sv, "mSurfaceCreated", Boolean.TRUE);
            setSurfaceSize(sv, w, h);
            setIntField(c, sv, "mFormat", fmt);
            PresentDriver.setVideoBounds(loc[0], loc[1], w, h);
            android.view.SurfaceHolder holder = sv.getHolder();
            for (android.view.SurfaceHolder.Callback cb : snapshotCallbacks(c, sv)) {
                if (cb == null) continue;
                cb.surfaceCreated(holder);
                cb.surfaceChanged(holder, fmt, w, h);
            }
            final int punched = punchPlaneHole(sv);
            sVideoSv = new java.lang.ref.WeakReference<>(sv);
            sVideoW = w;
            sVideoH = h;
            android.util.Log.i("acl", "maybeInjectVideoSurface: video SurfaceView surfaceCreated ("
                    + w + "x" + h + " @" + loc[0] + "," + loc[1] + ") punchHole nodes=" + punched);
        } catch (Throwable t) {
            android.util.Log.w("acl", "maybeInjectVideoSurface failed: " + t);
        }
    }

    // Punch a transparent hole where a SurfaceView is, so the plane under the ARGB toplevel
    // (a video's, or a GL view's) shows through while the app's views composite on top.
    // Returns how many render nodes were marked.
    private static int punchPlaneHole(android.view.SurfaceView sv) throws Exception {
        Class<?> c = android.view.SurfaceView.class;
        // Compose does NOT draw the SurfaceView's own RenderNode into the walked tree (it draws
        // the hosting Android view as a unit), so register the punch on the SurfaceView AND each
        // Android-view ancestor up to the Compose boundary — whichever node the walk actually
        // draws gets cleared. For a player these are the PlayerView subtree (video only, no UI),
        // so clearing their rect is safe.
        int punched = 0;
        for (Object v = sv; v instanceof android.view.View; v = ((android.view.View) v).getParent()) {
            String cn = v.getClass().getName();
            if (cn.contains("androidx.compose.ui.platform")) break;  // reached the Compose host
            long rn = renderNodeHandle((android.view.View) v);
            if (rn != 0L) { PresentDriver.setVideoPunchHole(rn, true); punched++; }
        }
        // And let the SurfaceView punch its own hole, as it does on Android once its surface
        // has drawn (mDrawFinished): SurfaceView.draw/dispatchDraw then calls
        // Canvas.punchHole() over its bounds. That hole lands after the ancestors' backgrounds,
        // which the node punches above do not survive: an ancestor's background is drawn after
        // its node is cleared. Without this a plane under an opaque background stays hidden.
        setField(c, sv, "mDrawFinished", Boolean.TRUE);
        sv.invalidate();
        // The parent recorded this child while it had nothing to draw, and a4l records such
        // a child inline instead of by reference. Record the parent again so that it refers
        // to the SurfaceView's node, which now holds the hole.
        if (sv.getParent() instanceof android.view.View)
            ((android.view.View) sv.getParent()).invalidate();
        return punched;
    }

    // ACL_MC_DIAG: poll the media3 Player's state/position so we can see WHY video frames render vs
    // drop (BUFFERING vs READY, playWhenReady, suppression, and whether the position clock advances).
    // Reflection-only (media3 is app-bundled, not on the framework classpath). No-op without the flag.
    private static boolean sPlayerDiag = System.getenv("ACL_MC_DIAG") != null;
    private static int sPlayerDiagN = 0;
    public static void maybeLogVideoPlayer(android.view.View decor) {
        if (!sPlayerDiag) return;
        if ((sPlayerDiagN++ % 60) != 1) return;  // ~once/sec at 60fps
        try {
            android.view.SurfaceView sv = findSurfaceView(decor);
            if (sv == null) return;
            // Walk up to the media3 PlayerView, then getPlayer().
            Object playerView = null;
            for (android.view.ViewParent p = sv.getParent(); p != null; p = p.getParent()) {
                if (p.getClass().getName().contains("media3.ui.PlayerView")) { playerView = p; break; }
            }
            if (playerView == null) return;
            Object player = playerView.getClass().getMethod("getPlayer").invoke(playerView);
            if (player == null) { android.util.Log.i("acl.mc", "player=null on PlayerView"); return; }
            Class<?> pc = player.getClass();
            Object st  = tryCall(pc, player, "getPlaybackState");
            Object pwr = tryCall(pc, player, "getPlayWhenReady");
            Object sup = tryCall(pc, player, "getPlaybackSuppressionReason");
            Object pos = tryCall(pc, player, "getCurrentPosition");
            Object dur = tryCall(pc, player, "getDuration");
            Object playing = tryCall(pc, player, "isPlaying");
            Object err = tryCall(pc, player, "getPlayerError");
            android.util.Log.i("acl.mc", "player state=" + st + " (1=IDLE 2=BUF 3=READY 4=END)"
                    + " playWhenReady=" + pwr + " suppress=" + sup + " isPlaying=" + playing
                    + " pos=" + pos + "/" + dur + "ms err=" + err);
        } catch (Throwable t) {
            android.util.Log.i("acl.mc", "maybeLogVideoPlayer: " + t);
        }
    }
    private static Object tryCall(Class<?> c, Object o, String m) {
        try { java.lang.reflect.Method mm = c.getMethod(m); mm.setAccessible(true); return mm.invoke(o); }
        catch (Throwable t) { return "?"; }
    }

    // The native AclRenderNode* behind a View's RenderNode: View.mRenderNode -> RenderNode.mNativeRenderNode.
    // Used to mark the video SurfaceView's node as a hole-punch. 0 if the fields aren't found.
    private static long renderNodeHandle(android.view.View v) {
        try {
            java.lang.reflect.Field rnf = android.view.View.class.getDeclaredField("mRenderNode");
            rnf.setAccessible(true);
            Object rn = rnf.get(v);
            if (rn == null) return 0L;
            java.lang.reflect.Field nf = rn.getClass().getDeclaredField("mNativeRenderNode");
            nf.setAccessible(true);
            return nf.getLong(rn);
        } catch (Throwable t) {
            android.util.Log.w("acl", "renderNodeHandle: " + t);
            return 0L;
        }
    }

    @SuppressWarnings("unchecked")
    private static android.view.SurfaceHolder.Callback[] snapshotCallbacks(Class<?> c, Object sv)
            throws Exception {
        java.lang.reflect.Field f = c.getDeclaredField("mCallbacks");
        f.setAccessible(true);
        java.util.ArrayList<android.view.SurfaceHolder.Callback> list =
                (java.util.ArrayList<android.view.SurfaceHolder.Callback>) f.get(sv);
        return list.toArray(new android.view.SurfaceHolder.Callback[0]);
    }

    private static int getIntField(Class<?> c, Object obj, String name, int dflt) {
        try {
            java.lang.reflect.Field f = c.getDeclaredField(name);
            f.setAccessible(true);
            return f.getInt(obj);
        } catch (Throwable t) {
            return dflt;
        }
    }

    private static void setIntField(Class<?> c, Object obj, String name, int val) throws Exception {
        java.lang.reflect.Field f = c.getDeclaredField(name);
        f.setAccessible(true);
        f.setInt(obj, val);
    }
}
