// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture; Android SDK public API (android.app.Service,
// Context.startService/bindService/stopService, Messenger). No GPL-3.0 sources.
//
// The app's own Services, run by a4l in the app's process. Main walks through the cases on the
// main thread, one after another, and logs a "SERVICE:" line for each; the test reads them. The
// last line is "SERVICE: PASS", after which the process exits 0. A case that fails logs
// "SERVICE: FAIL <why>" and exits 1; one that never finishes is caught by a 30 s limit (exit 3).
package com.acl.svc;

import android.app.Activity;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import android.util.Log;

public class Main extends Activity {
    // Window focus as Main is told of it (case 40): T gained, F lost.
    static final StringBuilder sFocus = new StringBuilder();
    // And as a listener on its window hears of it, which is where Compose listens.
    static final StringBuilder sFocusHeard = new StringBuilder();

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        sFocus.append(hasFocus ? 'T' : 'F');
    }

    /** The manifest's Application: records that attachBaseContext came before onCreate. */
    // The app's AppComponentFactory (the manifest names it): what Android was asked to make
    // through it, for case 36.
    public static class Factory extends android.app.AppComponentFactory {
        static final java.util.List<String> sMade =
                java.util.Collections.synchronizedList(new java.util.ArrayList<String>());

        @Override
        public android.app.Application instantiateApplication(ClassLoader cl, String className)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            sMade.add("application " + className);
            return super.instantiateApplication(cl, className);
        }

        @Override
        public android.app.Activity instantiateActivity(ClassLoader cl, String className,
                android.content.Intent intent)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            sMade.add("activity " + className);
            return super.instantiateActivity(cl, className, intent);
        }
    }

    public static class App extends android.app.Application {
        static final StringBuilder calls = new StringBuilder();
        // The process name as attachBaseContext finds it. Some apps choose there what to start.
        static String attachProcess;

        @Override protected void attachBaseContext(Context base) {
            super.attachBaseContext(base);
            attachProcess = android.app.Application.getProcessName() + ","
                    + android.os.Process.myProcessName();
            calls.append('a');
        }

        @Override public void onCreate() {
            super.onCreate();
            calls.append('c');
        }
    }

    static final String TAG = "acl";
    static Main sMain;
    final Handler main = new Handler(Looper.getMainLooper());
    int step;

    // True when the file's group and others have no permission on it.
    private static boolean ownerOnly(java.io.File f) {
        try {
            return (android.system.Os.stat(f.getPath()).st_mode & 077) == 0;
        } catch (android.system.ErrnoException e) {
            return false;
        }
    }

    static final class CallStateCallback extends android.telephony.TelephonyCallback
            implements android.telephony.TelephonyCallback.CallStateListener {
        @Override public void onCallStateChanged(int state) {}
    }

    static void log(String s) {
        Log.i(TAG, "SERVICE: " + s);
    }

    void fail(String why) {
        log("FAIL " + why);
        System.exit(1);
    }

    void expect(boolean ok, String what) {
        if (!ok) fail(what);
    }

    /** The launch callbacks in the order they came: a (attachBaseContext), c, s, C (post create), r, R (post resume). */
    private final StringBuilder launch = new StringBuilder();

    @Override
    protected void onStart() {
        super.onStart();
        launch.append('s');
        if (resultOrder != null) resultOrder.append('s');
    }

    @Override
    protected void onPostCreate(Bundle b) {
        super.onPostCreate(b);
        launch.append('C');
    }

    @Override
    protected void onResume() {
        super.onResume();
        launch.append('r');
        if (resultOrder != null) resultOrder.append('r');
    }

    @Override
    protected void onPause() {
        super.onPause();
        if (resultOrder != null) resultOrder.append('p');
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != ASKED || resultOrder == null) return;
        resultOrder.append('A');
        startActivity(new Intent(this, Answered.class));
    }

    @Override
    protected void onPostResume() {
        super.onPostResume();
        launch.append('R');
        if (launch.length() > 6) return;  // back from Cover, which afterCover reports
        // Activity.performCreate/Start/Resume and ActivityThread give this order.
        log("launch order " + launch);
        expect("acsCrR".contentEquals(launch), "launch order " + launch);
        // Resources.getSystem() has the display's size, as the app's own Resources does.
        final android.util.DisplayMetrics sys =
                android.content.res.Resources.getSystem().getDisplayMetrics();
        final android.util.DisplayMetrics app = getResources().getDisplayMetrics();
        final boolean sized = sys.widthPixels > 0 && sys.widthPixels == app.widthPixels
                && sys.heightPixels == app.heightPixels;
        log("system resources sized=" + sized);
        expect(sized, "system resources " + sys.widthPixels + "x" + sys.heightPixels
                + ", app " + app.widthPixels + "x" + app.heightPixels);
        // The device's own density, which the Play Store picks an app's pictures by, is the
        // screen's; the test sets it with ACL_DENSITY_DPI.
        final int device = android.util.DisplayMetrics.DENSITY_DEVICE_STABLE;
        log("device density " + device + ", the app's " + app.densityDpi);
        expect(device == app.densityDpi, "device density " + device);
        // Bitmap.setPixel: an opaque color and a translucent one read back as written, and
        // the pixels beside them are untouched.
        final android.graphics.Bitmap dots = android.graphics.Bitmap.createBitmap(
                4, 4, android.graphics.Bitmap.Config.ARGB_8888);
        dots.setPixel(1, 2, 0xFF336699);
        dots.setPixel(3, 0, 0x80FF0000);
        final boolean set = dots.getPixel(1, 2) == 0xFF336699
                && dots.getPixel(3, 0) == 0x80FF0000
                && dots.getPixel(2, 2) == 0 && dots.getPixel(0, 0) == 0;
        log("bitmap pixel set=" + set);
        expect(set, String.format("setPixel read back %08x %08x %08x", dots.getPixel(1, 2),
                dots.getPixel(3, 0), dots.getPixel(2, 2)));
        // Bitmap.copyPixelsFromBuffer and copyPixelsToBuffer: ARGB_8888 is R, G, B, A in the
        // buffer. A direct buffer, an array-backed one, and an IntBuffer whose position is not
        // zero; the position moves past what was copied.
        boolean copied = true;
        final byte[] rgba = new byte[4 * 4 * 4];
        rgba[4 * (2 * 4 + 1)] = 0x11;      // (1, 2): R
        rgba[4 * (2 * 4 + 1) + 1] = 0x22;  // G
        rgba[4 * (2 * 4 + 1) + 2] = 0x33;  // B
        rgba[4 * (2 * 4 + 1) + 3] = (byte) 0xff;
        for (int pass = 0; pass < 2; pass++) {
            final java.nio.ByteBuffer in = pass == 0
                    ? java.nio.ByteBuffer.allocateDirect(rgba.length)
                    : java.nio.ByteBuffer.allocate(rgba.length);
            in.put(rgba).rewind();
            final android.graphics.Bitmap bm = android.graphics.Bitmap.createBitmap(
                    4, 4, android.graphics.Bitmap.Config.ARGB_8888);
            bm.copyPixelsFromBuffer(in);
            copied &= bm.getPixel(1, 2) == 0xFF112233 && bm.getPixel(0, 0) == 0
                    && in.position() == rgba.length;
            final java.nio.ByteBuffer out = pass == 0
                    ? java.nio.ByteBuffer.allocate(rgba.length)
                    : java.nio.ByteBuffer.allocateDirect(rgba.length);
            bm.copyPixelsToBuffer(out);
            out.rewind();
            final byte[] back = new byte[rgba.length];
            out.get(back);
            copied &= java.util.Arrays.equals(rgba, back);
        }
        final java.nio.IntBuffer ints = java.nio.IntBuffer.allocate(3 + 16);
        ints.position(3);
        dots.copyPixelsToBuffer(ints);
        // (1, 2) of dots is 0xFF336699: bytes 33 66 99 ff, a little-endian int ff996633.
        copied &= ints.position() == 19 && ints.get(3 + 2 * 4 + 1) == 0xFF996633
                && ints.get(0) == 0 && ints.get(3) == 0;
        log("bitmap copied through buffers=" + copied);
        expect(copied, "copyPixelsFromBuffer or copyPixelsToBuffer");
        // Bitmap.extractAlpha: the alpha alone, as ALPHA_8. Through a blur it spreads past
        // the source, and the offset says by how much. Apps build shadows and glows this way.
        String alphaOf;
        try {
            final android.graphics.Bitmap spot = android.graphics.Bitmap.createBitmap(8, 8,
                    android.graphics.Bitmap.Config.ARGB_8888);
            spot.setPixel(3, 4, 0x80FF0000);
            final android.graphics.Bitmap mask = spot.extractAlpha();
            final android.graphics.Paint blur = new android.graphics.Paint();
            blur.setMaskFilter(new android.graphics.BlurMaskFilter(4f,
                    android.graphics.BlurMaskFilter.Blur.NORMAL));
            final int[] at = new int[2];
            final android.graphics.Bitmap glow = spot.extractAlpha(blur, at);
            alphaOf = mask.getConfig() + " " + mask.getWidth() + "x" + mask.getHeight()
                    + " alpha " + android.graphics.Color.alpha(mask.getPixel(3, 4)) + "/"
                    + android.graphics.Color.alpha(mask.getPixel(0, 0))
                    + " blurred larger " + (glow.getWidth() > 8 && glow.getHeight() > 8)
                    + " offset negative " + (at[0] < 0 && at[1] < 0)
                    + " spread " + (android.graphics.Color.alpha(
                            glow.getPixel(3 - at[0] + 1, 4 - at[1])) > 0);
        } catch (Throwable t) {
            Log.w(TAG, "Bitmap.extractAlpha", t);
            alphaOf = t.toString();
        }
        log("extract alpha " + alphaOf);
        expect(alphaOf.equals("ALPHA_8 8x8 alpha 128/0 blurred larger true offset negative true"
                + " spread true"), "Bitmap.extractAlpha: " + alphaOf);
        // A grayscale PNG asked for as ALPHA_8 decodes to one, its gray levels the alpha: a
        // tint mask. Without the preference it is an opaque gray ARGB_8888.
        final byte[] grayPng = {-119, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82,
                0, 0, 0, 2, 0, 0, 0, 1, 8, 0, 0, 0, 0, -47, 73, 32, 86, 0, 0, 0, 11, 73, 68, 65,
                84, 120, -100, 99, 112, 56, 0, 0, 1, 67, 1, 1, 5, 17, 119, 124, 0, 0, 0, 0, 73,
                69, 78, 68, -82, 66, 96, -126};
        String mask;
        try {
            final android.graphics.BitmapFactory.Options asAlpha =
                    new android.graphics.BitmapFactory.Options();
            asAlpha.inPreferredConfig = android.graphics.Bitmap.Config.ALPHA_8;
            final android.graphics.Bitmap m = android.graphics.BitmapFactory.decodeByteArray(
                    grayPng, 0, grayPng.length, asAlpha);
            final android.graphics.Bitmap plain = android.graphics.BitmapFactory.decodeByteArray(
                    grayPng, 0, grayPng.length);
            mask = m.getConfig() + " " + m.getWidth() + "x" + m.getHeight() + " alpha "
                    + android.graphics.Color.alpha(m.getPixel(0, 0)) + "/"
                    + android.graphics.Color.alpha(m.getPixel(1, 0)) + " plain "
                    + plain.getConfig() + " " + Integer.toHexString(plain.getPixel(0, 0));
        } catch (Throwable t) {
            Log.w(TAG, "decode as ALPHA_8", t);
            mask = t.toString();
        }
        log("gray png as mask " + mask);
        expect(mask.equals("ALPHA_8 2x1 alpha 64/192 plain ARGB_8888 ff404040"),
                "grayscale PNG decoded as ALPHA_8: " + mask);
        // A BlurMaskFilter on the paint: a square's edge spreads past where it was drawn, the
        // middle stays opaque, and a corner well away is untouched.
        final android.graphics.Bitmap soft = android.graphics.Bitmap.createBitmap(
                48, 48, android.graphics.Bitmap.Config.ARGB_8888);
        final android.graphics.Paint blur = new android.graphics.Paint();
        blur.setColor(0xFFFF0000);
        blur.setMaskFilter(new android.graphics.BlurMaskFilter(
                4, android.graphics.BlurMaskFilter.Blur.NORMAL));
        new android.graphics.Canvas(soft).drawRect(16, 16, 32, 32, blur);
        final int edge = soft.getPixel(14, 24) >>> 24;
        final boolean blurred = edge > 0 && edge < 255 && (soft.getPixel(24, 24) >>> 24) > 200
                && soft.getPixel(1, 1) == 0;
        log("mask filter blurred=" + blurred);
        expect(blurred, String.format("blur edge alpha %d middle %08x corner %08x", edge,
                soft.getPixel(24, 24), soft.getPixel(1, 1)));
        // The app's own accounts: added with a password and user data, listed by type,
        // changed, and removed. The file they are kept in is the owner's alone.
        final android.accounts.AccountManager am = android.accounts.AccountManager.get(this);
        expect(am != null, "AccountManager.get() is null");
        final android.accounts.Account acct =
                new android.accounts.Account("user@example", "com.acl.svc.account");
        for (android.accounts.Account old : am.getAccountsByType(acct.type)) {
            am.removeAccountExplicitly(old);  // from a run that did not finish
        }
        final Bundle data = new Bundle();
        data.putString("region", "us");
        final boolean added = am.addAccountExplicitly(acct, "secret", data);
        final boolean twice = am.addAccountExplicitly(acct, "other", null);
        final android.accounts.Account[] mine = am.getAccountsByType(acct.type);
        final android.accounts.Account[] others = am.getAccountsByType("com.acl.svc.none");
        am.setUserData(acct, "tier", "premium");
        am.setAuthToken(acct, "api", "token-1");
        final java.io.File kept = new java.io.File(getDataDir(), "a4l_accounts.json");
        final boolean stored = added && !twice && mine.length == 1 && acct.equals(mine[0])
                && others.length == 0 && am.getAccounts().length == 1
                && "secret".equals(am.getPassword(acct))
                && "us".equals(am.getUserData(acct, "region"))
                && "premium".equals(am.getUserData(acct, "tier"))
                && "token-1".equals(am.peekAuthToken(acct, "api"))
                && kept.isFile() && ownerOnly(kept);
        am.invalidateAuthToken(acct.type, "token-1");
        final boolean dropped = am.peekAuthToken(acct, "api") == null;
        final boolean removed = am.removeAccountExplicitly(acct)
                && am.getAccountsByType(acct.type).length == 0
                && !am.removeAccountExplicitly(acct);
        log("accounts stored=" + stored + " token dropped=" + dropped + " removed=" + removed);
        expect(stored && dropped && removed, "accounts");
        // The app's own PackageInfo carries its uid, which is the one a caller of its own
        // services has: a media browser service checks a client this way.
        int infoUid = -1;
        String[] forUid = null;
        try {
            infoUid = getPackageManager().getPackageInfo(getPackageName(),
                    android.content.pm.PackageManager.GET_PERMISSIONS).applicationInfo.uid;
            forUid = getPackageManager().getPackagesForUid(android.os.Binder.getCallingUid());
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            // infoUid stays -1
        }
        final boolean uids = infoUid == android.os.Process.myUid()
                && infoUid == android.os.Binder.getCallingUid()
                && forUid != null && forUid.length == 1 && getPackageName().equals(forUid[0]);
        // A manifest <property> that is not declared is a NameNotFoundException, and
        // Environment.isExternalStorageLegacy(), which reads one, answers.
        boolean noProperty = false;
        try {
            getPackageManager().getProperty("com.acl.svc.absent", getPackageName());
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            noProperty = true;
        }
        final boolean legacy = android.os.Environment.isExternalStorageLegacy();
        log("absent property not found=" + noProperty + " legacy storage=" + legacy);
        // What a store app asks at startup: the shared libraries, the mainline modules (a4l
        // has none), staged installs, and a metric with a repeated field.
        String store;
        try {
            final android.content.pm.PackageManager pm = getPackageManager();
            final String dir = System.getenv("ACL_SHARED_LIBS");
            final boolean http = dir != null
                    && new java.io.File(dir, "org.apache.http.legacy.jar").exists();
            boolean noModule = false;
            try {
                pm.getModuleInfo("com.acl.svc.absent", 0);
            } catch (android.content.pm.PackageManager.NameNotFoundException e) {
                noModule = true;
            }
            store = "libraries=" + (http == java.util.Arrays.asList(
                            pm.getSystemSharedLibraryNames()).contains("org.apache.http.legacy"))
                    + " modules=" + pm.getInstalledModules(0).size() + " absent=" + noModule
                    + " staged=" + pm.getPackageInstaller().getStagedSessions().size();
            final Class<?> event = Class.forName("android.util.StatsEvent");
            final Object builder = event.getMethod("newBuilder").invoke(null);
            for (Object a : new Object[]{new boolean[1], new int[1], new long[1], new float[1],
                    new String[]{"a"}}) {
                final String type = a.getClass().getComponentType().getSimpleName();
                builder.getClass().getMethod("write" + type.substring(0, 1).toUpperCase(
                        java.util.Locale.ROOT) + type.substring(1) + "Array", a.getClass())
                        .invoke(builder, a);
            }
            store += " metric=true";
        } catch (ReflectiveOperationException | RuntimeException e) {
            store = e.toString();
        }
        log("store queries " + store);
        // Battery saver changes nothing for location, and a downloadable font whose provider is
        // not here is answered at once, the second time too, and not by the 500 ms timeout.
        String asked;
        try {
            final int mode = ((android.os.PowerManager) getSystemService(POWER_SERVICE))
                    .getLocationPowerSaveMode();
            final java.lang.reflect.Method get = Class.forName("android.provider.FontsContract")
                    .getMethod("getFontSync", android.provider.FontRequest.class);
            boolean fast = true;
            Object font = null;
            for (int i = 0; i < 2; i++) {
                final long t0 = android.os.SystemClock.elapsedRealtime();
                font = get.invoke(null, new android.provider.FontRequest("com.acl.svc.absent",
                        "com.acl.svc.absent", "font " + i,
                        java.util.Collections.<java.util.List<byte[]>>emptyList()));
                fast &= android.os.SystemClock.elapsedRealtime() - t0 < 400;
            }
            asked = "location mode=" + mode + " font=" + font + " fast=" + fast;
        } catch (ReflectiveOperationException | RuntimeException e) {
            asked = e.toString();
        }
        log("power and fonts " + asked);
        // Two calls an app's context has to answer without a base context behind it:
        // KeyguardManager.isDeviceLocked() asks it for getAssociatedDisplayId(), and the
        // enforce forms of the permission checks (LocationManager.getProvider() calls one)
        // return for a permission the app holds.
        String contextCalls;
        try {
            final boolean locked = ((android.app.KeyguardManager)
                    getApplicationContext().getSystemService(KEYGUARD_SERVICE)).isDeviceLocked();
            getApplicationContext().enforceCallingOrSelfPermission(
                    android.Manifest.permission.INTERNET, "fixture");
            getApplicationContext().enforcePermission(android.Manifest.permission.INTERNET,
                    android.os.Process.myPid(), android.os.Process.myUid(), "fixture");
            contextCalls = "locked=" + locked + " enforced=true";
        } catch (RuntimeException e) {
            contextCalls = e.toString();
        }
        log("context calls " + contextCalls);
        // A telephony callback registers on a host with no telephony (and is never called):
        // registerTelephonyCallback() throws "telephony service is null." without a registry.
        String telephony;
        try {
            final android.telephony.TelephonyManager tm =
                    getSystemService(android.telephony.TelephonyManager.class);
            final android.telephony.TelephonyCallback cb = new CallStateCallback();
            tm.registerTelephonyCallback(getMainExecutor(), cb);
            tm.unregisterTelephonyCallback(cb);
            tm.listen(new android.telephony.PhoneStateListener(),
                    android.telephony.PhoneStateListener.LISTEN_CALL_STATE);
            telephony = "registered=true";
        } catch (RuntimeException e) {
            telephony = e.toString();
        }
        log("telephony callback " + telephony);
        // LocationManager looks its service up by name for isLocationEnabled() and for a
        // GNSS status callback; both threw "No service published for: location". An app asks
        // whether location is on, and which providers are, before it asks for a location: the
        // test runs with a source (ACL_LOCATION_LATLON), so the answer is yes from the start.
        String location;
        try {
            final android.location.LocationManager lm =
                    getSystemService(android.location.LocationManager.class);
            final boolean enabled = lm.isLocationEnabled();
            final boolean gps = lm.isProviderEnabled(android.location.LocationManager.GPS_PROVIDER);
            final int providers = lm.getProviders(true).size();
            final android.location.GnssStatus.Callback gnss =
                    new android.location.GnssStatus.Callback() {};
            lm.registerGnssStatusCallback(getMainExecutor(), gnss);
            lm.unregisterGnssStatusCallback(gnss);
            location = "enabled=" + enabled + " gps=" + gps + " providers=" + (providers > 0)
                    + " gnss=true";
        } catch (RuntimeException e) {
            location = e.toString();
        }
        log("location service " + location);
        expect("enabled=true gps=true providers=true gnss=true".equals(location),
                "location service " + location);
        // The vibrator manager, which an app asks for from API 31 where it once asked for the
        // vibrator. A host has no vibrator: there is a manager all the same, and its vibrator
        // says so and takes an effect without complaint.
        String haptics;
        try {
            final android.os.VibratorManager vm =
                    (android.os.VibratorManager) getSystemService(VIBRATOR_MANAGER_SERVICE);
            final android.os.Vibrator v = vm.getDefaultVibrator();
            v.vibrate(android.os.VibrationEffect.createOneShot(10, 1));
            haptics = "ids=" + vm.getVibratorIds().length + " has=" + v.hasVibrator()
                    + " same=" + (vm == getSystemService(android.os.VibratorManager.class));
        } catch (RuntimeException e) {
            haptics = e.toString();
        }
        log("vibrator manager " + haptics);
        expect("ids=0 has=false same=true".equals(haptics), "vibrator manager " + haptics);
        // Process.getElapsedCpuTime(), and a signal for a process that is not the app's,
        // which is not sent.
        String process;
        try {
            final long cpu = android.os.Process.getElapsedCpuTime();
            android.os.Process.sendSignal(1, android.os.Process.SIGNAL_USR1);
            process = "cpu=" + (cpu > 0) + " signal=true";
        } catch (Throwable t) {
            process = t.toString();
        }
        log("process natives " + process);
        // The largest software layer a View may have, which ViewConfiguration takes from the
        // display's bounds: four bytes a pixel. At 0 a View with LAYER_TYPE_SOFTWARE is not
        // drawn at all ("too large to fit into a software layer").
        final android.util.DisplayMetrics screen = getResources().getDisplayMetrics();
        final int limit =
                android.view.ViewConfiguration.get(this).getScaledMaximumDrawingCacheSize();
        final String softwareLayer = "limit=" + (limit > 0
                && limit == 4 * screen.widthPixels * screen.heightPixels);
        log("software layer " + softwareLayer);
        expect("limit=true".equals(softwareLayer),
                "software layer " + softwareLayer + " (" + limit + ")");
        // What an app reads off its network before it looks for devices on it: the link's
        // properties, which come to a network callback after the capabilities, and for a
        // Wi-Fi network its WifiInfo, as the capabilities' transport info, with the address
        // the app has on that link. Whatever the host's network is, the three agree.
        String network;
        try {
            final android.net.ConnectivityManager cm =
                    getSystemService(android.net.ConnectivityManager.class);
            final android.net.NetworkCapabilities[] caps = new android.net.NetworkCapabilities[1];
            final android.net.LinkProperties[] link = new android.net.LinkProperties[1];
            final android.net.ConnectivityManager.NetworkCallback cb =
                    new android.net.ConnectivityManager.NetworkCallback() {
                        @Override public void onCapabilitiesChanged(android.net.Network n,
                                android.net.NetworkCapabilities c) { caps[0] = c; }
                        @Override public void onLinkPropertiesChanged(android.net.Network n,
                                android.net.LinkProperties l) { link[0] = l; }
                    };
            cm.registerDefaultNetworkCallback(cb);
            cm.unregisterNetworkCallback(cb);
            final boolean connected = cm.getActiveNetwork() != null;
            final boolean wifi = caps[0] != null && caps[0].hasTransport(
                    android.net.NetworkCapabilities.TRANSPORT_WIFI);
            final android.net.TransportInfo info =
                    caps[0] != null ? caps[0].getTransportInfo() : null;
            int address = 0;
            if (link[0] != null) {
                for (android.net.LinkAddress a : link[0].getLinkAddresses()) {
                    final byte[] b = a.getAddress().getAddress();
                    if (b.length != 4) continue;
                    address = (b[0] & 0xff) | (b[1] & 0xff) << 8 | (b[2] & 0xff) << 16
                            | (b[3] & 0xff) << 24;
                    break;
                }
            }
            final boolean ip = !(info instanceof android.net.wifi.WifiInfo)
                    || ((android.net.wifi.WifiInfo) info).getIpAddress() == address;
            network = "link=" + ((link[0] != null) == connected)
                    + " wifi info=" + ((info instanceof android.net.wifi.WifiInfo) == wifi)
                    + " ip=" + ip;
        } catch (RuntimeException e) {
            network = e.toString();
        }
        log("network callback " + network);
        expect("link=true wifi info=true ip=true".equals(network), "network callback " + network);
        // android.net.DnsResolver: a name resolved on a thread of the resolver's, answered
        // on the caller's executor. An app's own HTTP stack uses it; the class was missing.
        String dns;
        try {
            final java.util.concurrent.CountDownLatch answered =
                    new java.util.concurrent.CountDownLatch(2);
            final boolean[] loopback = new boolean[1];
            final int[] codes = {-1, -1};
            final java.util.concurrent.Executor direct = new java.util.concurrent.Executor() {
                @Override public void execute(Runnable r) { r.run(); }
            };
            final android.net.DnsResolver resolver = android.net.DnsResolver.getInstance();
            resolver.query(null, "localhost", android.net.DnsResolver.FLAG_EMPTY, direct, null,
                    new android.net.DnsResolver.Callback<java.util.List<java.net.InetAddress>>() {
                        @Override public void onAnswer(java.util.List<java.net.InetAddress> a,
                                int rcode) {
                            for (java.net.InetAddress x : a) loopback[0] |= x.isLoopbackAddress();
                            codes[0] = rcode;
                            answered.countDown();
                        }
                        @Override public void onError(android.net.DnsResolver.DnsException e) {
                            answered.countDown();
                        }
                    });
            // The DNS packet itself is not something a4l answers with.
            resolver.rawQuery(null, "localhost", android.net.DnsResolver.CLASS_IN,
                    android.net.DnsResolver.TYPE_A, android.net.DnsResolver.FLAG_EMPTY, direct,
                    null, new android.net.DnsResolver.Callback<byte[]>() {
                        @Override public void onAnswer(byte[] a, int rcode) {
                            answered.countDown();
                        }
                        @Override public void onError(android.net.DnsResolver.DnsException e) {
                            codes[1] = e.code;
                            answered.countDown();
                        }
                    });
            final boolean done = answered.await(10, java.util.concurrent.TimeUnit.SECONDS);
            dns = "answered=" + done + " loopback=" + loopback[0] + " rcode=" + codes[0]
                    + " raw=" + codes[1];
        } catch (Throwable t) {
            dns = t.toString();
        }
        log("dns resolver " + dns);
        expect("answered=true loopback=true rcode=0 raw=1".equals(dns), "dns resolver " + dns);
        expect("cpu=true signal=true".equals(process), "process natives " + process);
        expect("registered=true".equals(telephony), "telephony callback " + telephony);
        expect("locked=false enforced=true".equals(contextCalls), "context calls " + contextCalls);
        expect(noProperty, "getProperty for an absent property");
        log("package uid consistent=" + uids);
        expect(uids, "uid: info " + infoUid + " process " + android.os.Process.myUid()
                + " caller " + android.os.Binder.getCallingUid());
        // ImageDecoder from a file: a PNG written here is decoded at its size with its
        // pixel, and a file that is no image is an IOException, not a crash.
        boolean decoded = false, refused = false;
        try {
            final java.io.File png = new java.io.File(getCacheDir(), "decode.png");
            final android.graphics.Bitmap src = android.graphics.Bitmap.createBitmap(
                    12, 7, android.graphics.Bitmap.Config.ARGB_8888);
            src.eraseColor(0xFF336699);
            try (java.io.FileOutputStream os = new java.io.FileOutputStream(png)) {
                src.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, os);
            }
            final android.graphics.Bitmap out = android.graphics.ImageDecoder.decodeBitmap(
                    android.graphics.ImageDecoder.createSource(png))
                    .copy(android.graphics.Bitmap.Config.ARGB_8888, false);
            decoded = out.getWidth() == 12 && out.getHeight() == 7
                    && out.getPixel(5, 3) == 0xFF336699;
            final java.io.File junk = new java.io.File(getCacheDir(), "decode.junk");
            try (java.io.FileOutputStream os = new java.io.FileOutputStream(junk)) {
                os.write(new byte[]{1, 2, 3, 4, 5, 6, 7, 8});
            }
            try {
                android.graphics.ImageDecoder.decodeBitmap(
                        android.graphics.ImageDecoder.createSource(junk));
            } catch (java.io.IOException e) {
                refused = true;
            }
        } catch (java.io.IOException e) {
            Log.w(TAG, "image decode: " + e);
        }
        log("image file decoded=" + decoded + " junk refused=" + refused);
        expect(decoded && refused, "ImageDecoder from a file");
        // A base-context chain ends: from the Activity and from the Application, taking the
        // base while it is a ContextWrapper reaches a Context that is not one, is not null,
        // and still names the Application. An image loader walks the chain this way.
        boolean ends = true;
        for (android.content.Context start : new android.content.Context[]{
                this, getApplicationContext()}) {
            android.content.Context c = start;
            int steps = 0;
            while (c instanceof android.content.ContextWrapper && steps < 20) {
                c = ((android.content.ContextWrapper) c).getBaseContext();
                steps++;
            }
            ends &= steps < 20 && c != null && c.getApplicationContext() == getApplication()
                    && getPackageName().equals(c.getPackageName());
        }
        log("base context chain ends=" + ends);
        expect(ends, "base context chain");
        // The directories and the display context an app asks any Context for.
        boolean dirs = true;
        for (android.content.Context c : new android.content.Context[]{
                this, getApplicationContext()}) {
            final java.io.File[] media = c.getExternalMediaDirs();
            dirs &= media != null && media.length == 1 && media[0].isDirectory()
                    && c.getObbDir().isDirectory() && c.getObbDirs().length == 1
                    && c.createDisplayContext(getWindowManager().getDefaultDisplay()) != null;
        }
        log("media and obb dirs, display context=" + dirs);
        expect(dirs, "getExternalMediaDirs, getObbDir or createDisplayContext");
        final android.net.wifi.WifiManager wlan = (android.net.wifi.WifiManager)
                getApplicationContext().getSystemService(WIFI_SERVICE);
        log("wifi bands 5 GHz=" + wlan.is5GHzBandSupported() + " 6 GHz="
                + wlan.is6GHzBandSupported());
        // What a call's network probe reads of the Wi-Fi link. The host reports one rate and
        // no standard, security type or beacon, and each getter says so instead of missing.
        final android.net.wifi.WifiInfo wifi = ((android.net.wifi.WifiManager)
                getApplicationContext().getSystemService(WIFI_SERVICE)).getConnectionInfo();
        final android.net.wifi.ScanResult scan = new android.net.wifi.ScanResult();
        String link;
        try {
            final int rate = wifi.getLinkSpeed() > 0 ? wifi.getLinkSpeed() : -1;
            link = (wifi.getTxLinkSpeedMbps() == rate)
                    + " " + wifi.getRxLinkSpeedMbps() + "/" + wifi.getMaxSupportedTxLinkSpeedMbps()
                    + "/" + wifi.getMaxSupportedRxLinkSpeedMbps() + " standard "
                    + wifi.getWifiStandard() + " security " + wifi.getCurrentSecurityType()
                    + " scan " + scan.channelWidth + "/" + scan.getInformationElements().size()
                    + "/" + scan.getWifiStandard();
        } catch (Throwable t) {
            link = t.toString();
        }
        log("wifi link " + link);
        expect("true -1/-1/-1 standard 0 security -1 scan 0/0/0".equals(link),
                "WifiInfo and ScanResult: " + link);
        // An app asks whether the device has Wi-Fi or Bluetooth before it reads their
        // state, and takes "no such feature" to mean off. The answer is the host's: Wi-Fi
        // where WifiManager says it is on, Bluetooth and Bluetooth LE where there is an
        // adapter, which has a name. Its address is the placeholder, as on Android since 6.
        final android.content.pm.PackageManager features = getPackageManager();
        final boolean wifiOn = ((android.net.wifi.WifiManager) getApplicationContext()
                .getSystemService(WIFI_SERVICE)).isWifiEnabled();
        final android.bluetooth.BluetoothAdapter adapter =
                android.bluetooth.BluetoothAdapter.getDefaultAdapter();
        final String name = adapter != null ? adapter.getName() : null;
        final boolean radio = name != null && !name.isEmpty();
        final String has = "wifi "
                + (features.hasSystemFeature(android.content.pm.PackageManager.FEATURE_WIFI)
                        == wifiOn)
                + " bluetooth "
                + (features.hasSystemFeature(
                        android.content.pm.PackageManager.FEATURE_BLUETOOTH) == radio)
                + " le "
                + (features.hasSystemFeature(
                        android.content.pm.PackageManager.FEATURE_BLUETOOTH_LE) == radio)
                + " nfc "
                + features.hasSystemFeature(android.content.pm.PackageManager.FEATURE_NFC)
                + " none " + features.hasSystemFeature(null);
        log("features follow the host: " + has + " (wifi on=" + wifiOn + " bluetooth radio="
                + radio + ")");
        expect("wifi true bluetooth true le true nfc false none false".equals(has),
                "hasSystemFeature: " + has);
        // Location, the sensors, a microphone and the screen's two ways up: as the managers
        // give them. An app store leaves out the apps that need one the host does not name.
        final android.location.LocationManager lm =
                (android.location.LocationManager) getSystemService(LOCATION_SERVICE);
        final android.hardware.SensorManager sensors =
                (android.hardware.SensorManager) getSystemService(SENSOR_SERVICE);
        final boolean located = !lm.getAllProviders().isEmpty();
        final java.util.Set<String> listed = new java.util.HashSet<>();
        for (android.content.pm.FeatureInfo f : features.getSystemAvailableFeatures()) {
            listed.add(f.name);
        }
        String more = "";
        for (String f : new String[] {
                android.content.pm.PackageManager.FEATURE_LOCATION,
                android.content.pm.PackageManager.FEATURE_LOCATION_GPS,
                android.content.pm.PackageManager.FEATURE_LOCATION_NETWORK}) {
            if (features.hasSystemFeature(f) != located || listed.contains(f) != located) more += f;
        }
        final String accel = android.content.pm.PackageManager.FEATURE_SENSOR_ACCELEROMETER;
        final boolean tilts = sensors.getDefaultSensor(
                android.hardware.Sensor.TYPE_ACCELEROMETER) != null;
        if (features.hasSystemFeature(accel) != tilts || listed.contains(accel) != tilts) {
            more += accel;
        }
        for (String f : new String[] {
                android.content.pm.PackageManager.FEATURE_MICROPHONE,
                android.content.pm.PackageManager.FEATURE_SCREEN_PORTRAIT,
                android.content.pm.PackageManager.FEATURE_SCREEN_LANDSCAPE}) {
            if (!features.hasSystemFeature(f) || !listed.contains(f)) more += f;
        }
        log("features of the managers: located=" + located + " tilts=" + tilts
                + " wrong=" + more);
        expect(more.isEmpty(), "features not as the managers give them: " + more);
        // What Play services asks of the system: a Wi-Fi scanner, distances by Wi-Fi, a safety
        // center, a work profile and apps with verified links (none),
        // the metrics daemon (not running), scans with Bluetooth off and tethering (not here),
        // and to store flags of Android's services (turned off). By reflection where the SDK
        // has no such method.
        String system;
        try {
            final Class<?> scanner = Class.forName("android.net.wifi.WifiScanner");
            final Class<?> stats = Class.forName("android.app.StatsManager");
            String daemon = "answered";
            try {
                stats.getMethod("removeConfig", long.class)
                        .invoke(getSystemService(stats), 1L);
            } catch (java.lang.reflect.InvocationTargetException e) {
                daemon = e.getCause().getClass().getSimpleName();
            }
            final Class<?> builder =
                    Class.forName("android.provider.DeviceConfig$Properties$Builder");
            final Object flags = builder.getMethod("build").invoke(
                    builder.getMethod("setString", String.class, String.class).invoke(
                            builder.getConstructor(String.class).newInstance("a4l_test"),
                            "flag", "1"));
            final android.net.ConnectivityManager net = (android.net.ConnectivityManager)
                    getSystemService(CONNECTIVITY_SERVICE);
            final Object links = getSystemService(Class.forName(
                    "android.content.pm.verify.domain.DomainVerificationManager"));
            system = "scanner " + getSystemService(scanner) + " rtt "
                    + getSystemService(Class.forName("android.net.wifi.rtt.WifiRttManager"))
                    + " safety " + getSystemService(
                            Class.forName("android.safetycenter.SafetyCenterManager"))
                    + " links " + links.getClass()
                            .getMethod("queryValidVerificationPackageNames").invoke(links)
                    + " profiles "
                    + getSystemService(android.content.pm.CrossProfileApps.class)
                            .getTargetUserProfiles()
                    + " stats " + daemon + " ble "
                    + android.bluetooth.BluetoothAdapter.class
                            .getMethod("isBleScanAlwaysAvailable").invoke(adapter)
                    + " tethering "
                    + net.getClass().getMethod("isTetheringSupported").invoke(net) + " flags "
                    + Class.forName("android.provider.DeviceConfig")
                            .getMethod("setProperties", flags.getClass()).invoke(null, flags);
        } catch (Throwable t) {
            system = t + " " + t.getCause();
        }
        log("system services: " + system);
        expect(("scanner null rtt null safety null links [] profiles [] "
                + "stats StatsUnavailableException ble false tethering false flags false")
                        .equals(system), "system services: " + system);
        // ColorMatrixColorFilter: red drawn through a matrix that moves red into blue and
        // adds 51 to green comes out (0, 51, 255). The 51 is the matrix's fifth column, which
        // Android gives on the 0..255 scale.
        final android.graphics.Bitmap tinted = android.graphics.Bitmap.createBitmap(
                4, 4, android.graphics.Bitmap.Config.ARGB_8888);
        final android.graphics.Paint matrixPaint = new android.graphics.Paint();
        matrixPaint.setColor(0xFFFF0000);
        matrixPaint.setColorFilter(new android.graphics.ColorMatrixColorFilter(new float[]{
                0, 0, 0, 0, 0,
                0, 0, 0, 0, 51,
                1, 0, 0, 0, 0,
                0, 0, 0, 1, 0}));
        new android.graphics.Canvas(tinted).drawRect(0, 0, 4, 4, matrixPaint);
        final int through = tinted.getPixel(2, 2);
        final boolean filtered = android.graphics.Color.red(through) == 0
                && Math.abs(android.graphics.Color.green(through) - 51) <= 1
                && android.graphics.Color.blue(through) == 255
                && android.graphics.Color.alpha(through) == 255;
        log("color matrix filtered=" + filtered);
        expect(filtered, String.format("ColorMatrixColorFilter gave %08x", through));
        // ActivityManager.getMemoryInfo is the host's memory, not zeros.
        final android.app.ActivityManager.MemoryInfo mem = new android.app.ActivityManager.MemoryInfo();
        ((android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE)).getMemoryInfo(mem);
        final boolean memSane = mem.availMem > (16L << 20) && mem.totalMem >= mem.availMem
                && mem.threshold > 0 && mem.threshold < mem.totalMem
                && mem.lowMemory == (mem.availMem < mem.threshold);
        log("memory info sane=" + memSane);
        expect(memSane, "MemoryInfo avail " + mem.availMem + " total " + mem.totalMem
                + " threshold " + mem.threshold + " low " + mem.lowMemory);
        // LinkProperties names the interface of the host's default route, with its addresses
        // and MTU, or says there is none. Checked against the interface itself.
        String linkProps;
        try {
            final android.net.LinkProperties lp = new android.net.LinkProperties();
            final String ifName = lp.getInterfaceName();
            final java.util.List<android.net.LinkAddress> addrs = lp.getLinkAddresses();
            if (ifName == null) {
                linkProps = "consistent=" + (addrs.isEmpty() && lp.getMtu() == 0);
            } else {
                final java.net.NetworkInterface nif = java.net.NetworkInterface.getByName(ifName);
                boolean ok = nif != null && !nif.isLoopback() && lp.getMtu() == nif.getMTU()
                        && addrs.size() == nif.getInterfaceAddresses().size();
                for (android.net.LinkAddress a : addrs) {
                    ok &= a.getAddress() != null && a.getPrefixLength() > 0
                            && a.getPrefixLength() <= 128;
                }
                linkProps = "consistent=" + ok;
                Log.i(TAG, "link " + ifName + " " + addrs + " mtu " + lp.getMtu());
            }
        } catch (Throwable t) {
            Log.w(TAG, "LinkProperties", t);
            linkProps = t.toString();
        }
        log("link properties " + linkProps);
        expect("consistent=true".equals(linkProps), "LinkProperties: " + linkProps);
        // The process has the package's name, from both places an app reads it.
        final String proc = android.os.Process.myProcessName();
        // The Application's attachBaseContext ran, before its onCreate, and the context
        // names the APK the code is in.
        final String code = getPackageCodePath();
        final boolean attached = "ac".contentEquals(App.calls) && code != null
                && new java.io.File(code).isFile() && code.equals(getPackageResourcePath())
                && code.equals(getApplicationInfo().sourceDir);
        log("application attached=" + attached);
        expect(attached, "Application calls " + App.calls + ", code path " + code);
        log("process name " + proc + " application " + android.app.Application.getProcessName());
        expect(getPackageName().equals(proc), "Process.myProcessName() is " + proc);
        expect((proc + "," + proc).equals(App.attachProcess),
                "the process name in attachBaseContext is " + App.attachProcess);
        // Native libraries are extracted to nativeLibraryDir, and the flags say so: a loader
        // that reads the flag clear expects to load them out of the APK instead.
        final android.content.pm.ApplicationInfo self = getApplicationInfo();
        final boolean extracted = (self.flags
                & android.content.pm.ApplicationInfo.FLAG_EXTRACT_NATIVE_LIBS) != 0
                && self.nativeLibraryDir != null;
        log("native libs extracted=" + extracted);
        expect(extracted, "ApplicationInfo.flags is 0x" + Integer.toHexString(self.flags));
        // There is no Android input method, so the lists of them are empty. They are never
        // null: an app that lists keyboard languages iterates them unguarded.
        final android.view.inputmethod.InputMethodManager imm =
                getSystemService(android.view.inputmethod.InputMethodManager.class);
        String imes;
        try {
            imes = imm.getInputMethodList().size() + "/" + imm.getEnabledInputMethodList().size()
                    + "/" + imm.getEnabledInputMethodSubtypeList(null, true).size();
        } catch (RuntimeException e) {
            imes = e.toString();
        }
        log("input methods " + imes);
        expect("0/0/0".equals(imes), "input method lists are " + imes);
        // Process.readProcFile and parseProcLine split a line by a format, as the framework
        // and apps read /proc/self/stat: a number, a name in parentheses that has a space in
        // it, a state letter, and a number after a run of spaces.
        boolean parsed = false;
        try {
            final int space = 0x20, combine = 0x100, parens = 0x200, chr = 0x800;
            final int outString = 0x1000, outLong = 0x2000;
            final int[] format = {space | outLong, space | parens | outString,
                    space | combine | outLong | chr, space | outLong, '\n' | outString};
            final byte[] line = "42 (a b) R   7 tail\n".getBytes("US-ASCII");
            final java.io.File f = new java.io.File(getCacheDir(), "stat");
            try (java.io.FileOutputStream os = new java.io.FileOutputStream(f)) {
                os.write(line);
            }
            parsed = true;
            for (int pass = 0; pass < 2; pass++) {
                final String[] strings = new String[5];
                final long[] longs = new long[5];
                final boolean ok = pass == 0
                        ? (Boolean) android.os.Process.class.getMethod("readProcFile",
                                String.class, int[].class, String[].class, long[].class,
                                float[].class).invoke(null, f.getPath(), format, strings, longs,
                                null)
                        : (Boolean) android.os.Process.class.getMethod("parseProcLine",
                                byte[].class, int.class, int.class, int[].class, String[].class,
                                long[].class, float[].class).invoke(null, line, 0, line.length,
                                format, strings, longs, null);
                parsed &= ok && longs[0] == 42 && "a b".equals(strings[1]) && longs[2] == 'R'
                        && longs[3] == 7 && "tail".equals(strings[4]);
            }
            // A format longer than the data, and a file that is not there.
            parsed &= !(Boolean) android.os.Process.class.getMethod("parseProcLine", byte[].class,
                    int.class, int.class, int[].class, String[].class, long[].class,
                    float[].class).invoke(null, line, 0, 2, format, new String[5], new long[5],
                    null);
            parsed &= !(Boolean) android.os.Process.class.getMethod("readProcFile", String.class,
                    int[].class, String[].class, long[].class, float[].class).invoke(null,
                    f.getPath() + ".none", format, null, null, null);
        } catch (Exception e) {
            parsed = false;
            Log.w(TAG, "readProcFile", e);
        }
        log("proc file parsed=" + parsed);
        expect(parsed, "Process.readProcFile or parseProcLine");
        // A PendingIntent says who made it and what it is. Apps check the creator of one
        // before trusting it, from any thread.
        String creator;
        try {
            final android.app.PendingIntent sent = android.app.PendingIntent.getBroadcast(this,
                    41, new Intent("com.acl.svc.INFO").setPackage(getPackageName()),
                    android.app.PendingIntent.FLAG_IMMUTABLE);
            final android.app.PendingIntent shown = android.app.PendingIntent.getActivity(this,
                    42, new Intent(this, Main.class), android.app.PendingIntent.FLAG_MUTABLE);
            creator = sent.getCreatorPackage() + " uid "
                    + (sent.getCreatorUid() == android.os.Process.myUid())
                    + " broadcast " + sent.isBroadcast() + "/" + sent.isActivity()
                    + " immutable " + sent.isImmutable()
                    + " activity " + shown.isActivity() + "/" + shown.isService()
                    + " immutable " + shown.isImmutable();
            sent.cancel();
            shown.cancel();
        } catch (Throwable t) {
            Log.w(TAG, "PendingIntent info", t);
            creator = t.toString();
        }
        log("pending intent " + creator);
        expect(creator.equals(getPackageName() + " uid true broadcast true/false immutable true"
                + " activity true/false immutable false"), "PendingIntent info: " + creator);
        // The native heap's sizes, which an app samples for its memory reports: what is in
        // use and what is free are both within the whole, and an allocation shows.
        // Other threads free memory too, so the two readings may differ by less: a few tries.
        long heap = 0, used = 0, free = 0, usedAfter = 0;
        boolean heapOk = false;
        for (int i = 0; i < 10 && !heapOk; i++) {
            heap = android.os.Debug.getNativeHeapSize();
            used = android.os.Debug.getNativeHeapAllocatedSize();
            free = android.os.Debug.getNativeHeapFreeSize();
            final android.graphics.Bitmap held = android.graphics.Bitmap.createBitmap(1024, 1024,
                    android.graphics.Bitmap.Config.ARGB_8888);
            usedAfter = android.os.Debug.getNativeHeapAllocatedSize();
            heapOk = heap > 0 && used > 0 && used <= heap && free >= 0 && free <= heap
                    && usedAfter - used >= held.getByteCount();
            held.recycle();
        }
        log("native heap sane=" + heapOk);
        expect(heapOk, "native heap " + heap + " used " + used + " free " + free + " after "
                + usedAfter);
        {
            // The process's memory, from the kernel. Another process's is asked for by pid; one
            // that is not there has none.
            String memory;
            try {
                final android.os.Debug.MemoryInfo mi = new android.os.Debug.MemoryInfo();
                android.os.Debug.getMemoryInfo(mi);
                final long pss = android.os.Debug.getPss();
                // 10 MB is less than any Android process takes; 64 GB is a wrong unit.
                final boolean total = mi.getTotalPss() > 10 * 1024
                        && mi.getTotalPss() < 64 * 1024 * 1024 && pss > 10 * 1024
                        && pss < 64 * 1024 * 1024;
                final long[] parts = new long[3];
                final java.lang.reflect.Method of = android.os.Debug.class.getMethod("getPss",
                        int.class, long[].class, long[].class);
                final long share = (Long) of.invoke(null, android.os.Process.myPid(), parts, null);
                final long none = (Long) of.invoke(null, -1, null, null);
                // Memory of its own is part of its share, and its share of what it has resident.
                final boolean ordered = parts[0] > 0 && parts[0] <= share
                        && share - parts[1] <= parts[2];
                memory = "total=" + total + " ordered=" + ordered + " gone=" + none;
            } catch (Throwable t) {
                memory = String.valueOf(t.getCause() != null ? t.getCause() : t);
            }
            log("process memory " + memory);
            expect("total=true ordered=true gone=0".equals(memory), "process memory");
        }
        // requestNetwork: a request that names no transport is met by the host's network when
        // there is one. One for a transport the host does not have (Bluetooth) is not, and with
        // a timeout its callback hears so.
        final android.net.ConnectivityManager cm = (android.net.ConnectivityManager)
                getSystemService(CONNECTIVITY_SERVICE);
        final boolean online = cm.getActiveNetwork() != null;
        final boolean[] got = new boolean[2];
        final java.util.concurrent.CountDownLatch gone = new java.util.concurrent.CountDownLatch(1);
        final android.os.HandlerThread netThread = new android.os.HandlerThread("net-request");
        netThread.start();
        final android.net.ConnectivityManager.NetworkCallback any =
                new android.net.ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(android.net.Network n) { got[0] = true; }
        };
        final android.net.ConnectivityManager.NetworkCallback bluetooth =
                new android.net.ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(android.net.Network n) { got[1] = true; }
            @Override public void onUnavailable() { gone.countDown(); }
        };
        boolean timedOut = false;
        try {
            cm.requestNetwork(new android.net.NetworkRequest.Builder().build(), any);
            cm.requestNetwork(new android.net.NetworkRequest.Builder()
                    .addTransportType(android.net.NetworkCapabilities.TRANSPORT_BLUETOOTH)
                    .build(), bluetooth, new Handler(netThread.getLooper()), 20);
            timedOut = gone.await(5, java.util.concurrent.TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        final boolean met = got[0] == online;
        cm.unregisterNetworkCallback(any);
        got[0] = false;
        cm.registerBestMatchingNetworkCallback(new android.net.NetworkRequest.Builder().build(),
                any, main);
        final boolean best = got[0] == online;
        cm.unregisterNetworkCallback(any);
        cm.reportNetworkConnectivity(cm.getActiveNetwork(), true);
        netThread.quitSafely();
        final boolean requested = met && best && !got[1] && timedOut;
        log("network requested=" + requested);
        expect(requested, "requestNetwork: online " + online + " met " + met + " best " + best
                + " bluetooth " + got[1] + " timed out " + timedOut);
        // The data directory can be measured, as an app does to size its caches, and it is
        // in the user's data directory, not a path inside the runtime's install.
        String dataDir = android.os.Environment.getDataDirectory().getPath();
        boolean measured = false;
        try {
            measured = new android.os.StatFs(dataDir).getBlockCountLong() > 0;
        } catch (RuntimeException e) {
            dataDir += " (" + e + ")";
        }
        log("data directory measured=" + measured + " at " + dataDir);
        expect(measured, "StatFs of the data directory " + dataDir);
        // A SweepGradient from red to blue around the center: red just past the positive x
        // axis, an even mix opposite it, blue just before the axis again.
        final android.graphics.Bitmap bmp = android.graphics.Bitmap.createBitmap(
                64, 64, android.graphics.Bitmap.Config.ARGB_8888);
        final android.graphics.Paint paint = new android.graphics.Paint();
        paint.setShader(new android.graphics.SweepGradient(32f, 32f, 0xFFFF0000, 0xFF0000FF));
        new android.graphics.Canvas(bmp).drawRect(0, 0, 64, 64, paint);
        final int start = bmp.getPixel(60, 33), half = bmp.getPixel(4, 32),
                end = bmp.getPixel(60, 30);
        final boolean swept = android.graphics.Color.red(start) > 240
                && android.graphics.Color.blue(start) < 16
                && Math.abs(android.graphics.Color.red(half) - 128) < 24
                && Math.abs(android.graphics.Color.blue(half) - 128) < 24
                && android.graphics.Color.blue(end) > 240
                && android.graphics.Color.red(end) < 16;
        log("sweep gradient drawn=" + swept);
        expect(swept, String.format("sweep gradient %08x %08x %08x", start, half, end));
        // Paint.setColor(long), the form Compose sets every color with: Color.pack's sRGB
        // layout, and its wide one, here Display P3's red, which an sRGB bitmap shows as red.
        final android.graphics.Paint longPaint = new android.graphics.Paint();
        final android.graphics.Bitmap longBitmap = android.graphics.Bitmap.createBitmap(
                2, 1, android.graphics.Bitmap.Config.ARGB_8888);
        final android.graphics.Canvas longCanvas = new android.graphics.Canvas(longBitmap);
        longPaint.setColor(android.graphics.Color.pack(0xff336699));
        longCanvas.drawRect(0f, 0f, 1f, 1f, longPaint);
        longPaint.setColor(android.graphics.Color.pack(1f, 0f, 0f, 1f,
                android.graphics.ColorSpace.get(android.graphics.ColorSpace.Named.DISPLAY_P3)));
        longCanvas.drawRect(1f, 0f, 2f, 1f, longPaint);
        final int packed = longBitmap.getPixel(0, 0);
        final int wide = longBitmap.getPixel(1, 0);
        final boolean wideRed = android.graphics.Color.alpha(wide) == 255
                && android.graphics.Color.red(wide) > 250
                && android.graphics.Color.green(wide) < 16
                && android.graphics.Color.blue(wide) < 16;
        log(String.format("paint long color srgb=%08x wide red=%b", packed, wideRed));
        expect(packed == 0xff336699 && wideRed,
                String.format("paint long color %08x %08x", packed, wide));
        // android.graphics.Camera, the 3D transform a legacy Animation rotates a View with.
        // A turn of 60 degrees about Y halves the width (cos 60) and adds perspective in x;
        // restore() undoes it; the canvas takes the same matrix.
        final android.graphics.Camera camera = new android.graphics.Camera();
        final float cameraZ = camera.getLocationZ();
        camera.save();
        camera.rotateY(60f);
        final float[] turned = new float[9];
        final android.graphics.Matrix cameraMatrix = new android.graphics.Matrix();
        camera.getMatrix(cameraMatrix);
        cameraMatrix.getValues(turned);
        final android.graphics.Canvas cameraCanvas = new android.graphics.Canvas(
                android.graphics.Bitmap.createBitmap(4, 4, android.graphics.Bitmap.Config.ARGB_8888));
        camera.applyToCanvas(cameraCanvas);
        final float[] onCanvas = new float[9];
        cameraCanvas.getMatrix().getValues(onCanvas);
        final float facing = camera.dotWithNormal(0f, 0f, 1f);
        camera.restore();
        camera.getMatrix(cameraMatrix);
        final String cameraSeen = String.format(java.util.Locale.ROOT,
                "z %.1f turned %.3f/%.3f/%.5f canvas %b facing %.3f restored %b",
                cameraZ, turned[0], turned[4], turned[6],
                java.util.Arrays.equals(turned, onCanvas), facing, cameraMatrix.isIdentity());
        log("camera " + cameraSeen);
        // A ComposeShader of a red shader (the destination) and a green one (the source):
        // SRC is the green, DST the red, and MULTIPLY their product, black.
        final android.graphics.Shader redShader = new android.graphics.LinearGradient(
                0, 0, 8, 0, 0xFFFF0000, 0xFFFF0000, android.graphics.Shader.TileMode.CLAMP);
        final android.graphics.Shader greenShader = new android.graphics.LinearGradient(
                0, 0, 8, 0, 0xFF00FF00, 0xFF00FF00, android.graphics.Shader.TileMode.CLAMP);
        final int[] composed = new int[3];
        final android.graphics.PorterDuff.Mode[] modes = {
            android.graphics.PorterDuff.Mode.SRC, android.graphics.PorterDuff.Mode.DST,
            android.graphics.PorterDuff.Mode.MULTIPLY};
        for (int i = 0; i < modes.length; i++) {
            final android.graphics.Bitmap out = android.graphics.Bitmap.createBitmap(
                    8, 8, android.graphics.Bitmap.Config.ARGB_8888);
            final android.graphics.Paint both = new android.graphics.Paint();
            both.setShader(new android.graphics.ComposeShader(redShader, greenShader, modes[i]));
            new android.graphics.Canvas(out).drawRect(0, 0, 8, 8, both);
            composed[i] = out.getPixel(4, 4);
        }
        final boolean compose = composed[0] == 0xFF00FF00 && composed[1] == 0xFFFF0000
                && composed[2] == 0xFF000000;
        log("compose shader blended=" + compose);
        // Animators take the time they are given: the duration scale is 1, not the 0 that ends
        // each one on its first frame. ViewConfiguration asks the window manager about the
        // menu key, which is the first use of it here, and the scale is set from it then.
        android.view.ViewConfiguration.get(this).hasPermanentMenuKey();
        log("animators enabled=" + android.animation.ValueAnimator.areAnimatorsEnabled()
                + " scale=" + android.animation.ValueAnimator.getDurationScale());
        expect(compose, String.format("ComposeShader %08x %08x %08x", composed[0], composed[1],
                composed[2]));
        // drawPoint, drawPoints and drawLines, with a 3-pixel square stroke: each mark is
        // where it was put, and a pixel between marks is untouched. drawPoints takes its
        // offset and count in floats; the first pair here is skipped.
        final android.graphics.Bitmap marks = android.graphics.Bitmap.createBitmap(
                40, 20, android.graphics.Bitmap.Config.ARGB_8888);
        final android.graphics.Canvas markCanvas = new android.graphics.Canvas(marks);
        final android.graphics.Paint mark = new android.graphics.Paint();
        mark.setColor(0xFF00FF00);
        mark.setStrokeWidth(3);
        markCanvas.drawPoint(4, 4, mark);
        markCanvas.drawPoints(new float[]{30, 4, 12, 4, 20, 4}, 2, 4, mark);
        markCanvas.drawLines(new float[]{4, 14, 16, 14, 24, 14, 36, 14}, mark);
        final boolean marked = marks.getPixel(4, 4) == 0xFF00FF00
                && marks.getPixel(12, 4) == 0xFF00FF00 && marks.getPixel(20, 4) == 0xFF00FF00
                && marks.getPixel(30, 4) == 0 && marks.getPixel(8, 4) == 0
                && marks.getPixel(10, 14) == 0xFF00FF00 && marks.getPixel(30, 14) == 0xFF00FF00
                && marks.getPixel(20, 14) == 0;
        log("points and lines drawn=" + marked);
        expect(marked, "drawPoint, drawPoints, drawLines");
        // drawPaint fills the clip and no more; drawColor with CLEAR erases; a layer saved
        // with a half-transparent paint comes back at half alpha; skew moves a row sideways
        // by its y; a double round rect is a ring; isOpaque follows the bitmap's config.
        final android.graphics.Bitmap sheet = android.graphics.Bitmap.createBitmap(
                40, 40, android.graphics.Bitmap.Config.ARGB_8888);
        final android.graphics.Canvas sc = new android.graphics.Canvas(sheet);
        final android.graphics.Paint blue = new android.graphics.Paint();
        blue.setColor(0xFF0000FF);
        sc.save();
        sc.clipRect(0, 0, 20, 40);
        sc.drawPaint(blue);
        sc.restore();
        final boolean painted = sheet.getPixel(10, 20) == 0xFF0000FF
                && sheet.getPixel(30, 20) == 0;
        sc.drawColor(0, android.graphics.PorterDuff.Mode.CLEAR);
        final boolean cleared = sheet.getPixel(10, 20) == 0;
        final android.graphics.Paint halfPaint = new android.graphics.Paint();
        halfPaint.setAlpha(128);
        final int layer = sc.saveLayer(0, 0, 40, 40, halfPaint);
        sc.drawRect(0, 0, 40, 40, blue);
        sc.restoreToCount(layer);
        final int layered = sheet.getPixel(20, 20) >>> 24;
        sc.drawColor(0, android.graphics.PorterDuff.Mode.CLEAR);
        sc.save();
        sc.skew(1, 0);
        sc.drawRect(0, 20, 4, 24, blue);
        sc.restore();
        final boolean skewed = sheet.getPixel(23, 21) == 0xFF0000FF
                && sheet.getPixel(2, 21) == 0;
        sc.drawColor(0, android.graphics.PorterDuff.Mode.CLEAR);
        sc.drawDoubleRoundRect(new android.graphics.RectF(0, 0, 40, 40), 4, 4,
                new android.graphics.RectF(10, 10, 30, 30), 2, 2, blue);
        final boolean ring = sheet.getPixel(5, 20) == 0xFF0000FF && sheet.getPixel(20, 20) == 0;
        sc.drawColor(0, android.graphics.PorterDuff.Mode.CLEAR);
        final float[] corners = {4, 4, 4, 4, 4, 4, 4, 4};
        sc.drawDoubleRoundRect(new android.graphics.RectF(0, 0, 40, 40), corners,
                new android.graphics.RectF(10, 10, 30, 30), corners, blue);
        final boolean ringRadii = sheet.getPixel(20, 35) == 0xFF0000FF
                && sheet.getPixel(20, 20) == 0;
        final boolean opaque = !sc.isOpaque() && new android.graphics.Canvas(
                android.graphics.Bitmap.createBitmap(
                        2, 2, android.graphics.Bitmap.Config.RGB_565)).isOpaque();
        final boolean canvasOps = painted && cleared && layered > 120 && layered < 136
                && skewed && ring && ringRadii && opaque;
        log("canvas paint layer skew ring=" + canvasOps);
        expect(canvasOps, "drawPaint " + painted + " clear " + cleared + " layer alpha "
                + layered + " skew " + skewed + " ring " + ring + "/" + ringRadii
                + " opaque " + opaque);
    }

    @Override
    protected void attachBaseContext(Context base) {
        super.attachBaseContext(base);
        launch.append('a');
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        launch.append('c');
        sMain = this;
        getWindow().getDecorView().getViewTreeObserver().addOnWindowFocusChangeListener(
                has -> sFocusHeard.append(has ? 'T' : 'F'));
        main.postDelayed(new Runnable() {
            @Override public void run() {
                log("FAIL timed out at step " + step);
                System.exit(3);
            }
        }, 30000);
        main.post(new Runnable() {
            @Override public void run() { next(); }
        });
    }

    /** Runs the next case; each calls next() again when it is done. */
    void next() {
        switch (++step) {
            case 1: refused(); break;
            case 2: localBinder(); break;
            case 3: messenger(); break;
            case 4: startedTwice(); break;
            case 5: bindBeforeStart(); break;
            case 6: foreground(); break;
            case 7: systemServices(); break;
            case 8: components(); break;
            case 9: androidId(); break;
            case 10: job(); break;
            case 11: artwork(); break;
            case 12: keyGenerators(); break;
            case 13: permissions(); break;
            case 14: coveredDialog(); break;
            case 15: resultThenStart(); break;
            case 16: contextStart(); break;
            case 17: videoSurface(); break;
            case 18: windowIds(); break;
            case 19: overlayTouches(); break;
            case 20: popupPlaces(); break;
            case 21: startUp(); break;
            case 22: network(); break;
            case 23: orderedBroadcast(); break;
            case 24: launchModes(); break;
            case 25: applicationContextView(); break;
            case 26: notificationsOn(); break;
            case 27: picture(); break;
            case 28: leftBarrier(); break;
            case 29: shown(); break;
            case 30: deviceConfiguration(); break;
            case 31: timeZone(); break;
            case 32: timeZoneChange(); break;
            case 33: tempDir(); break;
            case 34: ownFiles(); break;
            case 35: managedAndPower(); break;
            case 36: componentFactory(); break;
            case 37: webViewPackage(); break;
            case 38: keyInfo(); break;
            case 39: cameras(); break;
            case 40: windowFocus(); break;
            case 41: resourcesForApplication(); break;
            case 42: locationRequests(); break;
            case 43: bindPerIntent(); break;
            case 44: manifestReceiver(); break;
            case 45: alarms(); break;
            case 46: permissionInfo(); break;
            default:
                log("PASS");
                // An app ends itself this way; it does not return.
                android.os.Process.killProcess(android.os.Process.myPid());
                log("FAIL killProcess returned");
                System.exit(4);
        }
    }

    void later(Runnable r) {
        main.postDelayed(r, 100);
    }

    // A view in a PopupWindow knows where it is on the screen, and a second PopupWindow
    // anchored to it opens under it, as a submenu does under its item.
    // 21. What an app's start-up code reads and does. Each threw with nothing behind it,
    //     and took the app's first screen with it:
    //     - the window's metrics, from which androidx.window takes a size class: a window
    //       0 wide is "Width must be positive";
    //     - a media session's token as a key: hashCode and equals go to its binder;
    //     - MediaRouter2, which will not be made without the system's route and session;
    //     - a SharedPreferences change applied on a worker thread with a listener
    //       registered: the listener is told on the main thread.
    void startUp() {
        final android.graphics.Rect bounds =
                getWindowManager().getCurrentWindowMetrics().getBounds();
        final android.util.DisplayMetrics dm = getResources().getDisplayMetrics();
        final boolean metrics = bounds.width() > 0 && bounds.width() == dm.widthPixels
                && bounds.height() == dm.heightPixels;
        String tokens;
        try {
            final android.media.session.MediaSession a =
                    new android.media.session.MediaSession(this, "start-a");
            final android.media.session.MediaSession b =
                    new android.media.session.MediaSession(this, "start-b");
            final java.util.HashSet<android.media.session.MediaSession.Token> set =
                    new java.util.HashSet<>();
            set.add(a.getSessionToken());
            set.add(a.getController().getSessionToken());
            set.add(b.getSessionToken());
            tokens = set.size() + "/" + a.getSessionToken().equals(a.getSessionToken());
            a.release();
            b.release();
        } catch (Throwable t) {
            tokens = t.toString();
        }
        String router;
        try {
            final android.media.MediaRouter2 r = android.media.MediaRouter2.getInstance(this);
            final java.util.List<android.media.MediaRoute2Info> selected =
                    r.getSystemController().getSelectedRoutes();
            router = selected.size() + "/"
                    + (selected.size() == 1 && selected.get(0).isSystemRoute());
        } catch (Throwable t) {
            router = t.toString();
        }
        final android.content.SharedPreferences prefs =
                getSharedPreferences("start-up", MODE_PRIVATE);
        final String[] told = {"not told"}, applied = {"not applied"};
        final android.content.SharedPreferences.OnSharedPreferenceChangeListener listener =
                new android.content.SharedPreferences.OnSharedPreferenceChangeListener() {
            @Override public void onSharedPreferenceChanged(
                    android.content.SharedPreferences p, String key) {
                told[0] = key + " on " + (android.os.Looper.myLooper()
                        == android.os.Looper.getMainLooper() ? "main" : "another thread");
            }
        };
        prefs.registerOnSharedPreferenceChangeListener(listener);
        final Thread worker = new Thread(new Runnable() {
            @Override public void run() {
                try {
                    prefs.edit().putLong("at", android.os.SystemClock.uptimeMillis()).apply();
                    applied[0] = "applied";
                } catch (Throwable t) {
                    applied[0] = t.toString();
                }
            }
        }, "start-up-worker");
        worker.start();
        final String first = "start-up window metrics=" + metrics + " session tokens=" + tokens
                + " router=" + router;
        new Handler(getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                prefs.unregisterOnSharedPreferenceChangeListener(listener);
                final String line = first + " prefs " + applied[0] + ", " + told[0];
                log(line);
                expect(("start-up window metrics=true session tokens=2/true router=1/true"
                        + " prefs applied, at on main").equals(line), "start-up");
                next();
            }
        }, 500);
    }

    // 22. The network's capabilities as a list, which Android has had since 12, and the ones
    //     every ordinary network has there. An app decides from them whether it is online:
    //     Spotify 9 looks through the list in its network callback, and counts a network
    //     without NOT_RESTRICTED as one it may not use.
    void network() {
        String line;
        try {
            final android.net.ConnectivityManager cm =
                    (android.net.ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            Object found = cm.getNetworkCapabilities(cm.getActiveNetwork());
            if (found == null) {
                // This machine has no network: one as a4l makes it for a connected,
                // validated Wi-Fi network.
                final java.lang.reflect.Method made = android.net.NetworkCapabilities.class
                        .getDeclaredMethod("fromPacked", int.class);
                made.setAccessible(true);
                found = made.invoke(null, 0x1 | 0x2 | (1 << 3));
            }
            final android.net.NetworkCapabilities nc = (android.net.NetworkCapabilities) found;
            // By name: the fixture is built against a4l's own classes, which did not have it.
            final int[] list = (int[]) android.net.NetworkCapabilities.class
                    .getMethod("getCapabilities").invoke(nc);
            boolean agrees = true;
            int had = 0;
            for (int c = 0; c < 32; c++) if (nc.hasCapability(c)) had++;
            for (int i = 0; i < list.length; i++) {
                agrees &= nc.hasCapability(list[i]) && (i == 0 || list[i] > list[i - 1]);
            }
            agrees &= had == list.length && !nc.hasCapability(40) && !nc.hasCapability(-1);
            // INTERNET, and with it NOT_RESTRICTED, TRUSTED, NOT_VPN, FOREGROUND,
            // NOT_CONGESTED and NOT_SUSPENDED.
            boolean ordinary = nc.hasCapability(12);
            for (int c : new int[] {13, 14, 15, 19, 20, 21}) ordinary &= nc.hasCapability(c);
            line = "network capabilities listed=" + agrees + " ordinary=" + ordinary;
        } catch (Throwable t) {
            line = "network capabilities " + t;
        }
        log(line);
        expect("network capabilities listed=true ordinary=true".equals(line), "network");

        // What else an app reads of a network and of a request: nothing is made up for what
        // a4l does not know, and a request says what would satisfy it.
        try {
            final android.net.ConnectivityManager cm =
                    (android.net.ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            final android.net.NetworkCapabilities fresh = new android.net.NetworkCapabilities();
            boolean made = fresh.getCapabilities().length == 3 && fresh.hasCapability(13)
                    && fresh.hasCapability(14) && fresh.hasCapability(15);
            final java.lang.reflect.Method packed = android.net.NetworkCapabilities.class
                    .getDeclaredMethod("fromPacked", int.class);
            packed.setAccessible(true);
            final android.net.NetworkCapabilities wifi = new android.net.NetworkCapabilities(
                    (android.net.NetworkCapabilities) packed.invoke(null, 0x1 | 0x2 | (1 << 3)));
            made &= wifi.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                    && wifi.hasCapability(12);
            final boolean unknown = wifi.getNetworkSpecifier() == null
                    && wifi.getOwnerUid() == android.os.Process.INVALID_UID
                    && wifi.getEnterpriseIds().length == 0 && !wifi.hasEnterpriseId(1);
            final android.net.NetworkRequest any =
                    new android.net.NetworkRequest.Builder().addCapability(12).build();
            final android.net.NetworkRequest onWifi = new android.net.NetworkRequest.Builder()
                    .addTransportType(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                    .addTransportType(android.net.NetworkCapabilities.TRANSPORT_ETHERNET).build();
            final android.net.NetworkRequest onCell = new android.net.NetworkRequest.Builder()
                    .addTransportType(android.net.NetworkCapabilities.TRANSPORT_CELLULAR).build();
            final String asked = java.util.Arrays.toString(any.getCapabilities()) + "/"
                    + java.util.Arrays.toString(onWifi.getTransportTypes());
            final String met = any.canBeSatisfiedBy(wifi) + "," + onWifi.canBeSatisfiedBy(wifi)
                    + "," + onCell.canBeSatisfiedBy(wifi) + "," + any.canBeSatisfiedBy(fresh)
                    + "," + any.canBeSatisfiedBy(null);
            boolean handles = false;
            final android.net.Network active = cm.getActiveNetwork();
            try {
                android.net.Network.fromNetworkHandle(0);
            } catch (IllegalArgumentException e) {
                handles = active == null || active.equals(
                        android.net.Network.fromNetworkHandle(active.getNetworkHandle()));
            }
            cm.getDefaultProxy();  // what it is depends on this machine; it is there to ask
            line = "network request made=" + made + " unknown=" + unknown + " asked=" + asked
                    + " met=" + met + " handles=" + handles;
        } catch (Throwable t) {
            line = "network request " + t;
        }
        log(line);
        expect(("network request made=true unknown=true asked=[12, 13, 14, 15]/[1, 3]"
                + " met=true,true,false,false,false handles=true").equals(line),
                "network request");
        next();
    }

    // 23. An ordered broadcast, and the other ways to send one that a4l's context had
    //     nothing behind: each was a NullPointerException in the sender. The app's own
    //     receivers get an ordered one in turn, each with the result the one before left;
    //     one may abort it; and the sender's receiver gets what is left, last, after the
    //     send has returned. With no receiver at all it gets back what it sent.
    void orderedBroadcast() {
        final String action = getPackageName() + ".ORDERED";
        final StringBuilder story = new StringBuilder();
        final int[] plain = {0};
        final android.content.BroadcastReceiver first = new android.content.BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                story.append("first ").append(getResultCode()).append('/')
                        .append(getResultData()).append(' ');
                setResult(7, "seven", null);
            }
        };
        final android.content.BroadcastReceiver second = new android.content.BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                story.append("second ").append(getResultCode()).append('/')
                        .append(getResultData()).append(' ');
                setResultCode(8);
                abortBroadcast();
            }
        };
        final android.content.BroadcastReceiver third = new android.content.BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                story.append("third ");
            }
        };
        final android.content.BroadcastReceiver counted = new android.content.BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                plain[0]++;
            }
        };
        final android.content.IntentFilter filter = new android.content.IntentFilter(action);
        registerReceiver(first, filter);
        registerReceiver(second, filter);
        registerReceiver(third, filter);
        registerReceiver(counted, new android.content.IntentFilter(action + ".PLAIN"));
        try {
            sendOrderedBroadcast(new Intent(action), null, new android.content.BroadcastReceiver() {
                @Override public void onReceive(Context c, Intent i) {
                    story.append("last ").append(getResultCode()).append('/')
                            .append(getResultData()).append(" on ")
                            .append(Looper.myLooper() == Looper.getMainLooper() ? "main" : "other");
                }
            }, null, 1, "one", null);
            story.append("sent ");
            sendOrderedBroadcast(new Intent(action + ".NOBODY"), null,
                    new android.content.BroadcastReceiver() {
                @Override public void onReceive(Context c, Intent i) {
                    story.append(" nobody ").append(getResultCode()).append('/')
                            .append(getResultData());
                }
            }, null, 5, "five", null);
            sendOrderedBroadcast(new Intent(action + ".PLAIN"), null);
            sendBroadcastAsUser(new Intent(action + ".PLAIN"), android.os.Process.myUserHandle());
            sendStickyBroadcast(new Intent(action + ".PLAIN"));
        } catch (Throwable t) {
            story.append(t);
        }
        main.postDelayed(new Runnable() {
            @Override public void run() {
                for (android.content.BroadcastReceiver r : new android.content.BroadcastReceiver[] {
                        first, second, third, counted}) {
                    unregisterReceiver(r);
                }
                final String line = "ordered broadcast " + story + " plain=" + plain[0];
                log(line);
                expect(("ordered broadcast sent first 1/one second 7/seven last 8/seven on main"
                        + " nobody 5/five plain=3").equals(line), "ordered broadcast");
                next();
            }
        }, 400);
    }

    static int sOnceCreated, sOnceNew, sOnceGone, sTopCreated, sTopNew, sTopGone;
    static boolean sOnceGotExtra, sModesDone;

    /**
     * android:launchMode="singleTask". It starts OnTop over itself, and is started again
     * from there: the task has it once, so it is the one that is there that gets the Intent,
     * and OnTop is finished.
     */
    public static class Once extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setContentView(new android.view.View(this));
            if (++sOnceCreated > 1) {  // made a second time: the mode was not kept
                sModesDone = true;
                finish();
                return;
            }
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() { startActivity(new Intent(Once.this, OnTop.class)); }
            }, 200);
        }
        @Override protected void onNewIntent(Intent i) {
            super.onNewIntent(i);
            sOnceNew++;
            sOnceGotExtra = i.getBooleanExtra("again", false);
            sModesDone = true;
            finish();
        }
        @Override protected void onResume() {
            super.onResume();
            if (sModesDone) finish();
        }
        @Override protected void onDestroy() {
            super.onDestroy();
            sOnceGone++;
        }
    }

    /**
     * android:launchMode="singleTop". It starts itself, which gives the one on top the
     * Intent and makes no second one, and then starts Once, which is under it.
     */
    public static class OnTop extends Activity {
        private void startOnce() {
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    startActivity(new Intent(OnTop.this, Once.class).putExtra("again", true));
                }
            }, 200);
        }
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setContentView(new android.view.View(this));
            if (++sTopCreated > 1) {  // made a second time: go on as if told
                startOnce();
                return;
            }
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() { startActivity(new Intent(OnTop.this, OnTop.class)); }
            }, 200);
        }
        @Override protected void onNewIntent(Intent i) {
            super.onNewIntent(i);
            sTopNew++;
            startOnce();
        }
        @Override protected void onResume() {
            super.onResume();
            if (sModesDone) finish();
        }
        @Override protected void onDestroy() {
            super.onDestroy();
            sTopGone++;
        }
    }

    // 24. The launchMode an Activity is declared with in the manifest: a singleTop one that
    //     is on top takes an Intent for it, and a singleTask one is in the task once. a4l
    //     went by the Intent's flags alone and made each a second time.
    void launchModes() {
        startActivity(new Intent(this, Once.class));
        final int[] waited = {0};
        main.postDelayed(new Runnable() {
            @Override public void run() {
                final boolean back = sModesDone && sOnceGone == sOnceCreated
                        && sTopGone == sTopCreated;
                if (!back && ++waited[0] < 40) {
                    main.postDelayed(this, 200);
                    return;
                }
                final String line = "launch modes singleTask made=" + sOnceCreated + " told="
                        + sOnceNew + "/" + sOnceGotExtra + " singleTop made=" + sTopCreated
                        + " told=" + sTopNew + " all gone=" + back;
                log(line);
                expect(("launch modes singleTask made=1 told=1/true singleTop made=1 told=1"
                        + " all gone=true").equals(line), "launch modes");
                next();
            }
        }, 400);
    }

    // 25. A view made on the application's context, not an Activity's, has an autofill id
    //     like any other. Compose asks for its view's in the view's constructor: with no
    //     answer, content an app hosts on the application context was never made.
    void applicationContextView() {
        String line;
        try {
            final android.view.View a = new android.view.View(getApplicationContext());
            final android.view.View b = new android.view.View(getApplicationContext());
            line = "application context views have ids=" + (a.getAutofillId() != null
                    && !a.getAutofillId().equals(b.getAutofillId()));
        } catch (Throwable t) {
            line = "application context views " + t;
        }
        log(line);
        expect("application context views have ids=true".equals(line), "autofill ids");
        next();
    }

    // 26. Whether the app's notifications are on. On Android that is the POST_NOTIFICATIONS
    //     permission; an app that has the permission and is told they are off asks the user
    //     to turn them on, to no end.
    void notificationsOn() {
        final NotificationManager nm =
                (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        final boolean permitted = checkSelfPermission("android.permission.POST_NOTIFICATIONS")
                == android.content.pm.PackageManager.PERMISSION_GRANTED;
        final String line = "notifications permitted=" + permitted + " on="
                + nm.areNotificationsEnabled() + " importance=" + nm.getImportance();
        log(line);
        expect("notifications permitted=true on=true importance=3".equals(line),
                "notifications on");
        next();
    }

    // 32. The host's zone changes while the app runs: the test's /etc/localtime stand-in
    //     (ACL_TZ_LOCALTIME_PATH) is linked to Asia/Kolkata (+5:30, no daylight saving), as
    //     timedatectl does it. The app hears ACTION_TIMEZONE_CHANGED with the zone, on the
    //     main thread, and by then the default zone is the new one. It kept the zone it
    //     started with.
    void timeZoneChange() {
        final String path = System.getenv("ACL_TZ_LOCALTIME_PATH");
        final boolean[] done = {false};
        final android.content.BroadcastReceiver r = new android.content.BroadcastReceiver() {
            @Override
            public void onReceive(Context c, Intent i) {
                if (done[0]) return;
                done[0] = true;
                unregisterReceiver(this);
                final java.util.TimeZone zone = java.util.TimeZone.getDefault();
                final String line = "time zone changed to "
                        + i.getStringExtra(Intent.EXTRA_TIMEZONE) + " default " + zone.getID()
                        + " " + zone.getOffset(System.currentTimeMillis()) / 1000
                        + " on main=" + (Looper.myLooper() == Looper.getMainLooper());
                log(line);
                expect("time zone changed to Asia/Kolkata default Asia/Kolkata 19800 on main=true"
                        .equals(line), "time zone change");
                next();
            }
        };
        registerReceiver(r, new android.content.IntentFilter(Intent.ACTION_TIMEZONE_CHANGED));
        try {
            if (path == null) throw new IllegalStateException("no ACL_TZ_LOCALTIME_PATH");
            final String fresh = path + ".new";
            new java.io.File(fresh).delete();
            android.system.Os.symlink("/usr/share/zoneinfo/Asia/Kolkata", fresh);
            android.system.Os.rename(fresh, path);
        } catch (Exception e) {
            done[0] = true;
            unregisterReceiver(r);
            log("time zone change not made: " + e);
            expect(false, "time zone change");
            next();
            return;
        }
        main.postDelayed(new Runnable() {
            @Override
            public void run() {
                if (done[0]) return;
                done[0] = true;
                unregisterReceiver(r);
                log("time zone change: no broadcast in 10 s");
                expect(false, "time zone change");
                next();
            }
        }, 10000);
    }

    // 33. Temporary files go in the app's cache directory, as Android sets java.io.tmpdir
    //     and TMPDIR when an app starts. They were the host's /tmp, a directory the app does
    //     not own, where DexFile refuses to put optimized code.
    void tempDir() {
        final String cache = getCacheDir().getAbsolutePath();
        final boolean property = cache.equals(System.getProperty("java.io.tmpdir"));
        final boolean env = cache.equals(android.system.Os.getenv("TMPDIR"));
        boolean made = false;
        try {
            final java.io.File f = java.io.File.createTempFile("a4l", ".tmp");
            made = cache.equals(f.getParent());
            f.delete();
        } catch (java.io.IOException e) {
            made = false;
        }
        final String line = "temp dir is the cache dir: property=" + property + " TMPDIR=" + env
                + " createTempFile=" + made;
        log(line);
        expect(property && env && made, "temp dir");
        next();
    }

    // 34. The app's own files are its uid's: a directory it made has the owner Os.getuid()
    //     names. a4l reports an app uid from getuid() but gave the host user's as a file's
    //     owner, and DexFile, which writes optimized code only into a directory the caller
    //     owns, refused the app's own cache directory.
    void ownFiles() {
        final java.io.File dir = new java.io.File(getCacheDir(), "own-files");
        dir.mkdirs();
        boolean owner = false;
        try {
            owner = android.system.Os.stat(dir.getPath()).st_uid == android.system.Os.getuid();
        } catch (android.system.ErrnoException e) {
            owner = false;
        }
        String loaded;
        try {
            dalvik.system.DexFile.loadDex(getApplicationInfo().sourceDir,
                    new java.io.File(dir, "app.odex").getPath(), 0).close();
            loaded = "yes";
        } catch (Throwable t) {
            loaded = t.getClass().getSimpleName();
        }
        final String line = "own files: owner=" + owner + " loadDex=" + loaded;
        log(line);
        expect(owner && "yes".equals(loaded), "own files");
        next();
    }

    // 35. What an app reads of a managed, power-saving device: the restrictions its
    //     organization set, none on a host (an empty Bundle), and whether it is exempt from
    //     battery optimization, which every app is on a4l: it has no Doze. Both managers
    //     were null: Teams' sign-in screen threw in onCreate, and its telemetry threads died
    //     on the second.
    void managedAndPower() {
        String restrictions;
        try {
            final android.os.Bundle b = getSystemService(android.content.RestrictionsManager.class)
                    .getApplicationRestrictions();
            restrictions = b == null ? "null" : String.valueOf(b.size());
        } catch (Throwable t) {
            restrictions = t.getClass().getSimpleName();
        }
        String exempt;
        try {
            exempt = String.valueOf(((android.os.PowerManager) getSystemService(POWER_SERVICE))
                    .isIgnoringBatteryOptimizations(getPackageName()));
        } catch (Throwable t) {
            exempt = t.getClass().getSimpleName();
        }
        final String line = "managed: restrictions " + restrictions
                + ", ignoring battery optimizations " + exempt;
        log(line);
        expect(line.endsWith("restrictions 0, ignoring battery optimizations true"),
                "managed and power");
        next();
    }

    // 36. The app's AppComponentFactory made its Application, its launcher Activity and the
    //     Activities it started after. a4l made them all directly: Teams registers its
    //     lifecycle callbacks from its factory, and took itself to be in the background.
    void componentFactory() {
        final java.util.List<String> made;
        synchronized (Factory.sMade) {
            made = new java.util.ArrayList<String>(Factory.sMade);
        }
        final String pkg = getPackageName();
        final boolean app = made.contains("application " + pkg + ".Main$App");
        final boolean launcher = made.contains("activity " + pkg + ".Main");
        final boolean started = made.contains("activity " + pkg + ".Main$Cover");
        final String line = "component factory made the application=" + app
                + " the launcher=" + launcher + " a started activity=" + started;
        log(line);
        expect(app && launcher && started, "component factory");
        next();
    }

    // 40. Window focus: Main's window has it while it is on screen, loses it while another
    //     Activity covers it (Cover, earlier), and has it again after. a4l gave no window
    //     focus, and a Unity game, which waits for it, drew nothing.
    // 41. PackageManager.getResourcesForApplication: the app's own Resources for its own
    //     package, by name and by ApplicationInfo, and NameNotFoundException for a package
    //     that is not installed. a4l answered null, and AppCompatDelegate.attachBaseContext2
    //     reads a Configuration from the answer.
    void resourcesForApplication() {
        final android.content.pm.PackageManager pm = getPackageManager();
        boolean byName = false, byInfo = false, system = false, unknown = false;
        try {
            final android.content.res.Resources r = pm.getResourcesForApplication(getPackageName());
            byName = r != null && r.getConfiguration() != null
                    && r.getConfiguration().equals(getResources().getConfiguration());
            final android.content.res.Resources ri =
                    pm.getResourcesForApplication(getApplicationInfo());
            byInfo = ri != null && ri.getConfiguration() != null;
            system = pm.getResourcesForApplication("android") != null;
        } catch (Throwable t) {
            log("resources for application: " + t);
        }
        try {
            pm.getResourcesForApplication("com.acl.not.installed");
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            unknown = true;
        } catch (Throwable t) {
            log("resources for application: " + t);
        }
        final String line = "resources for application own " + byName + " by info " + byInfo
                + " system " + system + " unknown refused " + unknown;
        log(line);
        expect(line.equals("resources for application own true by info true system true"
                + " unknown refused true"), "resources for application");
        next();
    }

    /**
     * An app's one-off and PendingIntent location requests, with the test's fixed source
     * (ACL_LOCATION_LATLON 1.5,2.5). getCurrentLocation answers with the source's fix, and a
     * second call answers at once from it; a PendingIntent request brings a broadcast with the
     * fix as KEY_LOCATION_CHANGED; a flush is answered; GNSS capabilities are there, if none.
     * A GNSS status callback, registered first, hears the source start and its first fix. Where
     * the fix comes before the other requests are made, nothing wants the source and it stops;
     * they start it again.
     */
    void locationRequests() {
        final android.location.LocationManager lm =
                getSystemService(android.location.LocationManager.class);
        final String gps = android.location.LocationManager.GPS_PROVIDER;
        final String[] current = {"none"}, cached = {"none"}, intent = {"none"}, flush = {"none"};
        final String action = getPackageName() + ".LOCATION";
        final android.content.BroadcastReceiver got = new android.content.BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                final android.location.Location l = i.getParcelableExtra(
                        android.location.LocationManager.KEY_LOCATION_CHANGED);
                if (l != null) intent[0] = where(l);
            }
        };
        registerReceiver(got, new android.content.IntentFilter(action));
        final android.app.PendingIntent pi = android.app.PendingIntent.getBroadcast(this, 0,
                new Intent(action).setPackage(getPackageName()),
                android.app.PendingIntent.FLAG_MUTABLE
                        | android.app.PendingIntent.FLAG_UPDATE_CURRENT);
        final android.location.LocationListener listener = new android.location.LocationListener() {
            @Override public void onLocationChanged(android.location.Location l) {}
            @Override public void onFlushComplete(int requestCode) {
                flush[0] = String.valueOf(requestCode);
            }
        };
        final StringBuilder gnss = new StringBuilder();
        final android.location.GnssStatus.Callback status =
                new android.location.GnssStatus.Callback() {
            @Override public void onStarted() {
                gnss.append("started,");
            }
            @Override public void onFirstFix(int ttffMillis) {
                gnss.append("first-fix,");
            }
            @Override public void onStopped() {
                gnss.append("stopped,");
            }
        };
        boolean caps = false;
        try {
            lm.registerGnssStatusCallback(getMainExecutor(), status);
            lm.getCurrentLocation(gps, null, getMainExecutor(), l -> {
                current[0] = where(l);
                final boolean[] atOnce = {false};
                lm.getCurrentLocation(gps, null, Runnable::run, l2 -> {
                    atOnce[0] = true;
                    cached[0] = where(l2);
                });
                if (!atOnce[0]) cached[0] = "late";
            });
            lm.requestLocationUpdates(gps, 0, 0, pi);
            lm.requestLocationUpdates(gps, 0, 0, listener, Looper.getMainLooper());
            lm.requestFlush(gps, listener, 7);
            caps = lm.getGnssCapabilities() != null;
        } catch (RuntimeException e) {
            current[0] = e.toString();
        }
        final boolean hasCaps = caps;
        main.postDelayed(new Runnable() {
            @Override public void run() {
                lm.removeUpdates(pi);
                lm.removeUpdates(listener);
                lm.unregisterGnssStatusCallback(status);
                unregisterReceiver(got);
                final String line = "location requests current=" + current[0] + " cached="
                        + cached[0] + " intent=" + intent[0] + " flush=" + flush[0] + " caps="
                        + hasCaps + " gnss=" + gnss;
                log(line);
                expect(line.matches("location requests current=1\\.5,2\\.5 cached=1\\.5,2\\.5"
                        + " intent=1\\.5,2\\.5 flush=7 caps=true"
                        + " gnss=(started,first-fix,stopped,)?started,first-fix,"),
                        "location requests");
                next();
            }
        }, 1500);
    }

    private static String where(android.location.Location l) {
        return l == null ? "null" : l.getLatitude() + "," + l.getLongitude();
    }

    void windowFocus() {
        final String seen = sFocus.toString();
        final boolean now = getWindow().getDecorView().hasWindowFocus();
        final String line = "window focus first " + (seen.startsWith("T"))
                + " lost and back " + seen.contains("TFT") + " now " + now
                + " a listener heard the same " + seen.equals(sFocusHeard.toString());
        log(line);
        expect(line.equals("window focus first true lost and back true now true"
                + " a listener heard the same true"), "window focus");
        next();
    }

    // 39. The cameras, through android.hardware.Camera: how many, and what each is. a4l had no
    //     native side for them, and Zoom, asking from its native code, ended. On any host
    //     (none, a webcam, a camera module) each listed camera describes itself, and an id
    //     past the last is refused as getCameraInfo documents. Opening one first finds
    //     AppOps by name, as Camera.open does on any host with a camera; with no camera
    //     that is asked here directly.
    @SuppressWarnings("deprecation")
    void cameras() {
        String line;
        try {
            final boolean appOps = appOpsAsCameraAsks();
            final int n = android.hardware.Camera.getNumberOfCameras();
            boolean described = n >= 0;
            boolean back = false;
            boolean front = false;
            for (int i = 0; i < n; i++) {
                final android.hardware.Camera.CameraInfo info =
                        new android.hardware.Camera.CameraInfo();
                info.facing = -1;
                info.orientation = -1;
                android.hardware.Camera.getCameraInfo(i, info);
                described &= (info.facing == android.hardware.Camera.CameraInfo.CAMERA_FACING_BACK
                        || info.facing == android.hardware.Camera.CameraInfo.CAMERA_FACING_FRONT)
                        && info.orientation >= 0 && info.orientation < 360
                        && info.orientation % 90 == 0;
                back |= info.facing == android.hardware.Camera.CameraInfo.CAMERA_FACING_BACK;
                front |= info.facing == android.hardware.Camera.CameraInfo.CAMERA_FACING_FRONT;
                // Opened, it says what it can do, takes a size it has, refuses one it has
                // not, and is let go.
                final android.hardware.Camera c = android.hardware.Camera.open(i);
                try {
                    final android.hardware.Camera.Parameters p = c.getParameters();
                    final java.util.List<android.hardware.Camera.Size> sizes =
                            p.getSupportedPreviewSizes();
                    described &= sizes != null && !sizes.isEmpty()
                            && p.getPreviewFormat() == android.graphics.ImageFormat.NV21;
                    if (sizes != null && !sizes.isEmpty()) {
                        p.setPreviewSize(sizes.get(0).width, sizes.get(0).height);
                        c.setParameters(p);
                        boolean odd = false;
                        try {
                            final android.hardware.Camera.Parameters q = c.getParameters();
                            q.setPreviewSize(7, 3);
                            c.setParameters(q);
                        } catch (RuntimeException e) {
                            odd = true;
                        }
                        described &= odd;
                    }
                } finally {
                    c.release();
                }
            }
            boolean refused = false;
            try {
                android.hardware.Camera.getCameraInfo(n, new android.hardware.Camera.CameraInfo());
            } catch (RuntimeException e) {
                refused = true;
            }
            // An app asks for the feature before it shows a camera button.
            final android.content.pm.PackageManager pm = getPackageManager();
            final boolean features =
                    pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_CAMERA_ANY)
                                    == (n > 0)
                    && pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_CAMERA)
                                    == back
                    && pm.hasSystemFeature(android.content.pm.PackageManager.FEATURE_CAMERA_FRONT)
                                    == front;
            line = "described=" + described + " past the last refused=" + refused
                    + " appops=" + appOps + " features=" + features;
            android.util.Log.i("acl", "SERVICE: cameras listed " + n);
        } catch (Throwable t) {
            line = t.getClass().getSimpleName() + ": " + t.getMessage();
        }
        log("cameras " + line);
        expect(line.equals("described=true past the last refused=true appops=true features=true"),
                "cameras");
        next();
    }

    // What Camera.initAppOps does: the service by name, a watch on OP_PLAY_AUDIO, and whether
    // the shutter sound may play (MODE_ALLOWED).
    private boolean appOpsAsCameraAsks() throws Exception {
        final Object binder = Class.forName("android.os.ServiceManager")
                .getMethod("getService", String.class).invoke(null, "appops");
        final Class<?> iface = Class.forName("com.android.internal.app.IAppOpsService");
        final Object svc = Class.forName("com.android.internal.app.IAppOpsService$Stub")
                .getMethod("asInterface", android.os.IBinder.class).invoke(null, binder);
        if (svc == null)
            return false;
        final int opPlayAudio = 28;
        iface.getMethod("startWatchingMode", int.class, String.class,
                Class.forName("com.android.internal.app.IAppOpsCallback"))
                .invoke(svc, opPlayAudio, getPackageName(), null);
        final int mode = (Integer) iface.getMethod("checkAudioOperation", int.class, int.class,
                int.class, String.class).invoke(svc, opPlayAudio,
                android.media.AudioAttributes.USAGE_ASSISTANCE_SONIFICATION,
                android.os.Process.myUid(), getPackageName());
        return mode == android.app.AppOpsManager.MODE_ALLOWED;
    }

    // 38. What an RSA key of the AndroidKeyStore is, through its KeyFactory, as Microsoft's
    //     sign-in library asks before it wraps its token cache's key: there was no
    //     KeyFactory.RSA, and Teams lost its account at each restart.
    void keyInfo() {
        String line;
        final String alias = "acl-test-keyinfo";
        try {
            final java.security.KeyPairGenerator g =
                    java.security.KeyPairGenerator.getInstance("RSA", "AndroidKeyStore");
            g.initialize(new android.security.keystore.KeyGenParameterSpec.Builder(alias,
                    android.security.keystore.KeyProperties.PURPOSE_ENCRYPT
                            | android.security.keystore.KeyProperties.PURPOSE_DECRYPT)
                    .setEncryptionPaddings(
                            android.security.keystore.KeyProperties.ENCRYPTION_PADDING_RSA_PKCS1)
                    .build());
            g.generateKeyPair();
            final java.security.KeyStore ks = java.security.KeyStore.getInstance("AndroidKeyStore");
            ks.load(null);
            final java.security.Key key = ks.getKey(alias, null);
            final android.security.keystore.KeyInfo info = java.security.KeyFactory
                    .getInstance(key.getAlgorithm(), "AndroidKeyStore")
                    .getKeySpec(key, android.security.keystore.KeyInfo.class);
            line = "size=" + info.getKeySize() + " pkcs1="
                    + java.util.Arrays.asList(info.getEncryptionPaddings()).contains(
                            android.security.keystore.KeyProperties.ENCRYPTION_PADDING_RSA_PKCS1);
            // The store's ciphers, by the name of the provider Android has them in, as
            // flutter_secure_storage asks for them: wrap a key with the store's RSA key, seal
            // with it, and refuse what the store has no keys for though the platform has it.
            final String own = "AndroidKeyStoreBCWorkaround";
            final String how = "RSA/ECB/OAEPWithSHA-256AndMGF1Padding";
            final String none = "ChaCha20/Poly1305/NoPadding";
            final javax.crypto.SecretKey data =
                    new javax.crypto.spec.SecretKeySpec(new byte[16], "AES");
            boolean wrapped = !own.equals(javax.crypto.Cipher.getInstance("AES/GCM/NoPadding")
                    .getProvider().getName());
            final java.security.spec.AlgorithmParameterSpec spec =
                    new javax.crypto.spec.OAEPParameterSpec("SHA-256", "MGF1",
                            java.security.spec.MGF1ParameterSpec.SHA1,
                            javax.crypto.spec.PSource.PSpecified.DEFAULT);
            final javax.crypto.Cipher c = javax.crypto.Cipher.getInstance(how, own);
            c.init(javax.crypto.Cipher.WRAP_MODE, ks.getCertificate(alias).getPublicKey(), spec);
            final byte[] kept = c.wrap(data);
            final javax.crypto.Cipher d = javax.crypto.Cipher.getInstance(how, own);
            d.init(javax.crypto.Cipher.UNWRAP_MODE, key, spec);
            wrapped &= own.equals(d.getProvider().getName()) && data.equals(
                    d.unwrap(kept, "AES", javax.crypto.Cipher.SECRET_KEY));
            final javax.crypto.Cipher gcm =
                    javax.crypto.Cipher.getInstance("AES/GCM/NoPadding", own);
            gcm.init(javax.crypto.Cipher.ENCRYPT_MODE, data);
            wrapped &= gcm.doFinal(new byte[5]).length == 21;
            wrapped &= javax.crypto.Mac.getInstance("HmacSHA256", own) != null
                    && java.security.Signature.getInstance("SHA256withRSA", own) != null
                    && java.security.Signature.getInstance("SHA256withECDSA", own) != null;
            wrapped &= javax.crypto.Cipher.getInstance(none) != null;
            try {
                javax.crypto.Cipher.getInstance(none, own);
                wrapped = false;
            } catch (java.security.NoSuchAlgorithmException refused) {
                // as on Android, where the store makes no such key
            }
            line += " wrapped=" + wrapped;
            ks.deleteEntry(alias);
        } catch (Throwable t) {
            line = t.getClass().getSimpleName() + ": " + t.getMessage();
        }
        log("key info " + line);
        expect(line.equals("size=2048 pkcs1=true wrapped=true"), "key info");
        next();
    }

    // 37. The installed WebView package, asked before any WebView is made, as Microsoft's
    //     OneAuth asks before it shows its sign-in page. a4l said none until a WebView was made,
    //     and Teams' sign-in gave up ("WebView is not installed").
    void webViewPackage() {
        String name;
        try {
            final android.content.pm.PackageInfo pi = android.webkit.WebView.getCurrentWebViewPackage();
            name = pi == null ? "none" : pi.packageName;
        } catch (Throwable t) {
            name = t.getClass().getSimpleName();
        }
        final String line = "webview package before one is made: " + name;
        log(line);
        expect(line.endsWith("com.android.webview"), "webview package");
        next();
    }

    // 31. The default time zone, which the test sets to Asia/Tokyo through the host's zone (a
    //     link in place of /etc/localtime, fixed +9 h): an app's clock read UTC, as libcore
    //     fell back to GMT where the host has no /etc/timezone. persist.sys.timezone, which
    //     framework code reads, says the same.
    void timeZone() {
        final java.util.TimeZone zone = java.util.TimeZone.getDefault();
        String prop = "?";
        try {
            prop = (String) Class.forName("android.os.SystemProperties")
                    .getMethod("get", String.class).invoke(null, "persist.sys.timezone");
        } catch (Throwable ignored) {
        }
        final String line = "time zone " + zone.getID() + " "
                + zone.getOffset(System.currentTimeMillis()) / 1000 + " property " + prop;
        log(line);
        expect("time zone Asia/Tokyo 32400 property Asia/Tokyo".equals(line), "time zone");
        next();
    }

    // 30. What a game reads before it picks a renderer and sizes its caches: the device
    //     configuration (a null one was a NullPointerException in the app) with its GLES
    //     version, and the memory classes, which were 16 MB while ART allowed far more.
    void deviceConfiguration() {
        final android.app.ActivityManager am =
                (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
        final android.content.pm.ConfigurationInfo ci = am.getDeviceConfigurationInfo();
        final int gl = ci == null ? -1 : ci.reqGlEsVersion;
        final long max = Runtime.getRuntime().maxMemory() / (1024 * 1024);
        log("device gles=0x" + Integer.toHexString(gl) + " memoryClass=" + am.getMemoryClass()
                + " large=" + am.getLargeMemoryClass() + " max=" + max);
        final String line = "device config=" + (ci != null) + " gles2+=" + (gl >= 0x20000)
                + " memory class=" + (am.getMemoryClass() == max)
                + "/" + (am.getLargeMemoryClass() == max);
        log(line);
        expect("device config=true gles2+=true memory class=true/true".equals(line),
                "device configuration");
        // What an app store sends as the device's description: the input kinds, which were
        // all undefined, and the feature list, which was empty. The list has what
        // hasSystemFeature() says yes to and, last, the GLES version without a name; the
        // build's fingerprint has AOSP's shape.
        final android.content.pm.FeatureInfo[] fs = getPackageManager().getSystemAvailableFeatures();
        boolean touch = false, agree = true;
        for (android.content.pm.FeatureInfo f : fs) {
            if (f.name == null) continue;
            touch |= android.content.pm.PackageManager.FEATURE_TOUCHSCREEN.equals(f.name);
            agree &= getPackageManager().hasSystemFeature(f.name);
        }
        final android.content.pm.FeatureInfo last = fs.length == 0 ? null : fs[fs.length - 1];
        final String desc = "device description touch=" + (ci == null ? -1 : ci.reqTouchScreen)
                + " keyboard=" + (ci == null ? -1 : ci.reqKeyboardType)
                + " navigation=" + (ci == null ? -1 : ci.reqNavigation)
                + " features touch=" + touch + " agree=" + agree
                + " gles last=" + (last != null && last.name == null && last.reqGlEsVersion == gl)
                + " fingerprint=" + android.os.Build.FINGERPRINT.matches(
                        "Android-4-Linux/a4l_\\w+/a4l:13/[A-Z0-9.]+/\\d+:eng/test-keys")
                + " brand=" + android.os.Build.BRAND + " device=" + android.os.Build.DEVICE;
        log(desc);
        expect(("device description touch=3 keyboard=1 navigation=1 features touch=true agree=true"
                + " gles last=true fingerprint=true brand=Android-4-Linux device=a4l").equals(desc),
                "device description");
        next();
    }

    // 27. A Picture: recorded through the Canvas it hands out, drawn back into a Bitmap,
    //     copied, and recorded again, which replaces what it held; and a view drawn into
    //     one, as an androidx transition takes its snapshot of a view.
    // 28. A sync barrier left on the main thread with no window waiting on it, as a window
    //     that goes away with its traversal pending leaves one. A barrier holds back every
    //     message that is not asynchronous, a click among them; frames, which are, go on. A
    //     message posted after it must run all the same. If it has not in 3 s the fixture
    //     takes the barrier away itself, to carry on, and says so.
    void leftBarrier() {
        final android.os.MessageQueue q = Looper.getMainLooper().getQueue();
        final int token;
        try {
            final java.lang.reflect.Method post =
                    android.os.MessageQueue.class.getDeclaredMethod("postSyncBarrier");
            post.setAccessible(true);
            token = (Integer) post.invoke(q);
        } catch (Throwable t) {
            log("left barrier " + t);
            expect(false, "left barrier");
            next();
            return;
        }
        final java.util.concurrent.CountDownLatch ran = new java.util.concurrent.CountDownLatch(1);
        main.post(new Runnable() {
            @Override public void run() { ran.countDown(); }
        });
        new Thread(new Runnable() {
            @Override public void run() {
                boolean ok = false;
                try {
                    ok = ran.await(3, java.util.concurrent.TimeUnit.SECONDS);
                } catch (InterruptedException ignored) {
                }
                if (!ok) {
                    try {
                        final java.lang.reflect.Method remove = android.os.MessageQueue.class
                                .getDeclaredMethod("removeSyncBarrier", int.class);
                        remove.setAccessible(true);
                        remove.invoke(q, token);
                    } catch (Throwable ignored) {
                    }
                }
                final boolean result = ok;
                main.post(new Runnable() {
                    @Override public void run() {
                        log("left barrier: a message posted after it ran=" + result);
                        expect(result, "left barrier");
                        next();
                    }
                });
            }
        }).start();
    }

    // 29. A view in the Activity's window is shown, as Android says of one in a window on
    //     screen: the window's top view has a parent that is not a View (View.isShown), and a
    //     view added to the window is told it is visible (onVisibilityAggregated). Spotify's
    //     video page waits for its player's view to be shown.
    void shown() {
        final boolean[] told = new boolean[1];
        final android.view.View seen = new android.view.View(this) {
            @Override public void onVisibilityAggregated(boolean isVisible) {
                super.onVisibilityAggregated(isVisible);
                if (isVisible) told[0] = true;
            }
        };
        final android.view.View gone = new android.view.View(this);
        gone.setVisibility(android.view.View.GONE);
        final android.widget.FrameLayout box = new android.widget.FrameLayout(this);
        box.addView(seen, new android.widget.FrameLayout.LayoutParams(40, 30));
        box.addView(gone, new android.widget.FrameLayout.LayoutParams(40, 30));
        addContentView(box, new android.view.ViewGroup.LayoutParams(-1, -1));
        final android.view.ViewParent top = getWindow().getDecorView().getParent();
        final String line = "shown visible=" + seen.isShown() + " gone=" + gone.isShown()
                + " told=" + told[0] + " top=" + (top == null ? "none"
                        : top instanceof android.view.View ? "a view" : "the window");
        ((android.view.ViewGroup) box.getParent()).removeView(box);
        log(line);
        expect("shown visible=true gone=false told=true top=the window".equals(line), "shown");
        next();
    }

    void picture() {
        String line;
        try {
            final android.graphics.Paint red = new android.graphics.Paint();
            red.setColor(0xffff0000);
            final android.graphics.Paint blue = new android.graphics.Paint();
            blue.setColor(0xff0000ff);
            final android.graphics.Picture p = new android.graphics.Picture();
            final android.graphics.Canvas c = p.beginRecording(10, 10);
            final boolean sized = c.getWidth() == 10 && c.getHeight() == 10;
            c.drawRect(2, 2, 6, 6, red);
            p.endRecording();
            c.drawRect(0, 0, 10, 10, blue);  // after the end: draws nothing
            final android.graphics.Picture copy = new android.graphics.Picture(p);
            final android.graphics.Bitmap first = drawn(p);
            final android.graphics.Bitmap copied = drawn(copy);
            p.beginRecording(10, 10).drawRect(7, 7, 9, 9, blue);
            p.endRecording();
            final android.graphics.Bitmap again = drawn(p);
            final android.view.View v = new android.view.View(this);
            v.setBackgroundColor(0xff00ff00);
            v.measure(android.view.View.MeasureSpec.makeMeasureSpec(4,
                            android.view.View.MeasureSpec.EXACTLY),
                    android.view.View.MeasureSpec.makeMeasureSpec(4,
                            android.view.View.MeasureSpec.EXACTLY));
            v.layout(0, 0, 4, 4);
            final android.graphics.Picture snap = new android.graphics.Picture();
            v.draw(snap.beginRecording(10, 10));
            snap.endRecording();
            final android.graphics.Bitmap view = drawn(snap);
            line = "picture " + p.getWidth() + "x" + p.getHeight() + " canvas sized="
                    + sized + " drawn=" + px(first, 3, 3) + "/" + px(first, 8, 8)
                    + " copy=" + px(copied, 3, 3) + " again=" + px(again, 3, 3) + "/"
                    + px(again, 8, 8) + " view=" + px(view, 1, 1) + "/" + px(view, 6, 6);
        } catch (Throwable t) {
            line = "picture " + t;
        }
        log(line);
        expect(("picture 10x10 canvas sized=true drawn=ffff0000/0 copy=ffff0000"
                + " again=0/ff0000ff view=ff00ff00/0").equals(line), "picture");
        next();
    }

    private static android.graphics.Bitmap drawn(android.graphics.Picture p) {
        final android.graphics.Bitmap b = android.graphics.Bitmap.createBitmap(10, 10,
                android.graphics.Bitmap.Config.ARGB_8888);
        new android.graphics.Canvas(b).drawPicture(p);
        return b;
    }

    private static String px(android.graphics.Bitmap b, int x, int y) {
        return Integer.toHexString(b.getPixel(x, y));
    }

    void popupPlaces() {
        final android.view.View first = new android.view.View(this);
        final android.view.View second = new android.view.View(this);
        final android.widget.PopupWindow popup = new android.widget.PopupWindow(first, 100, 50);
        final android.widget.PopupWindow dropdown = new android.widget.PopupWindow(second, 80, 40);
        popup.showAtLocation(getWindow().getDecorView(), android.view.Gravity.NO_GRAVITY, 300, 200);
        main.postDelayed(new Runnable() {
            @Override public void run() {
                final int[] at = new int[2];
                first.getLocationOnScreen(at);
                final String popupAt = at[0] + "," + at[1];
                dropdown.showAsDropDown(first);
                main.postDelayed(new Runnable() {
                    @Override public void run() {
                        second.getLocationOnScreen(at);
                        log("popup at " + popupAt + " dropdown at " + at[0] + "," + at[1]);
                        dropdown.dismiss();
                        popup.dismiss();
                        next();
                    }
                }, 300);
            }
        }, 300);
    }

    // A touch goes to the window it lands in, not only to the topmost; a window above that
    // watches for outside touches is told and dismisses; and a touch nowhere reaches the modal
    // window, which dismisses too. No pointer can be injected from here, so the events are
    // handed to a4l's own router, where the compositor's would arrive.
    private static boolean routeTouch(int action, float x, float y) throws Exception {
        final long now = android.os.SystemClock.uptimeMillis();
        final android.view.MotionEvent e = android.view.MotionEvent.obtain(now, now, action, x, y, 0);
        try {
            return (Boolean) Class.forName("org.acl.internal.HostBootstrap")
                    .getMethod("routeOverlayTouch", android.view.MotionEvent.class).invoke(null, e);
        } finally {
            e.recycle();
        }
    }

    void overlayTouches() {
        final StringBuilder seen = new StringBuilder();
        final android.view.View under = new android.view.View(this) {
            @Override public boolean onTouchEvent(android.view.MotionEvent e) {
                seen.append(e.getActionMasked()).append('@').append((int) e.getX()).append(',')
                        .append((int) e.getY()).append(' ');
                return true;
            }
        };
        // Modal, as a focusable PopupWindow is unless told otherwise, and dismissed by an
        // outside touch.
        final android.widget.PopupWindow menu = new android.widget.PopupWindow(under, 100, 50);
        menu.setFocusable(true);
        menu.setOutsideTouchable(true);
        menu.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(0));
        // Above it and beside it: not modal, and watching for touches outside itself.
        final android.widget.PopupWindow submenu =
                new android.widget.PopupWindow(new android.view.View(this), 80, 40);
        submenu.setTouchModal(false);
        submenu.setOutsideTouchable(true);
        submenu.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(0));
        final android.view.View decor = getWindow().getDecorView();
        menu.showAtLocation(decor, android.view.Gravity.NO_GRAVITY, 300, 200);
        submenu.showAtLocation(decor, android.view.Gravity.NO_GRAVITY, 600, 400);
        main.postDelayed(new Runnable() {
            @Override public void run() {
                String first;
                try {
                    // In the lower window, with the other one above it.
                    final boolean down = routeTouch(android.view.MotionEvent.ACTION_DOWN, 310, 212);
                    final boolean up = routeTouch(android.view.MotionEvent.ACTION_UP, 310, 212);
                    first = "taken " + down + "/" + up + " at " + seen.toString().trim();
                } catch (Throwable t) {
                    first = t.toString();
                }
                final String lower = first;
                main.postDelayed(new Runnable() {
                    @Override public void run() {
                        final boolean aboveGone = !submenu.isShowing();
                        String rest;
                        try {
                            // In no window: the modal one takes it, and goes.
                            final boolean down = routeTouch(android.view.MotionEvent.ACTION_DOWN, 900, 900);
                            routeTouch(android.view.MotionEvent.ACTION_UP, 900, 900);
                            rest = "outside taken " + down;
                        } catch (Throwable t) {
                            rest = t.toString();
                        }
                        final String outside = rest;
                        // A PopupWindow left as it comes is not focusable, and so not modal
                        // either (FLAG_NOT_FOCUSABLE turns FLAG_NOT_TOUCH_MODAL on): a touch
                        // beside it goes to the window under it. a4l gave it every touch, and
                        // a tooltip over Zoom's home screen took all of them.
                        final android.widget.PopupWindow tip =
                                new android.widget.PopupWindow(new android.view.View(Main.this), 120, 40);
                        // A Dialog shown and then hidden: its window stays added, its views GONE.
                        // It is not on the screen and takes no touch.
                        final android.app.Dialog hidden = new android.app.Dialog(Main.this);
                        hidden.setContentView(new android.view.View(Main.this),
                                new android.view.ViewGroup.LayoutParams(200, 100));
                        hidden.show();
                        hidden.hide();
                        // A PopupWindow 0 wide and the screen high: no window to show or touch.
                        final android.widget.PopupWindow zero = new android.widget.PopupWindow(
                                new android.view.View(Main.this), 0,
                                android.view.ViewGroup.LayoutParams.MATCH_PARENT);
                        main.postDelayed(new Runnable() {
                            @Override public void run() {
                                tip.showAtLocation(decor, android.view.Gravity.NO_GRAVITY, 300, 200);
                                zero.showAtLocation(decor, android.view.Gravity.NO_GRAVITY, 0, 0);
                                main.postDelayed(new Runnable() {
                                    @Override public void run() {
                                        String beside;
                                        try {
                                            // On the screen (1024x640 under test), in
                                            // none of the windows that take touches.
                                            final boolean down = routeTouch(
                                                    android.view.MotionEvent.ACTION_DOWN, 900, 500);
                                            routeTouch(android.view.MotionEvent.ACTION_UP, 900, 500);
                                            beside = "beside a tooltip, a hidden dialog and a"
                                                    + " 0-wide popup taken " + down;
                                        } catch (Throwable t) {
                                            beside = t.toString();
                                        }
                                        log("overlay touch " + lower + " above dismissed " + aboveGone
                                                + " " + outside + " dismissed " + !menu.isShowing()
                                                + " " + beside);
                                        if (submenu.isShowing()) submenu.dismiss();
                                        if (menu.isShowing()) menu.dismiss();
                                        if (tip.isShowing()) tip.dismiss();
                                        hidden.dismiss();
                                        zero.dismiss();
                                        next();
                                    }
                                }, 300);
                            }
                        }, 300);
                    }
                }, 300);
            }
        }, 300);
    }

    // A Dialog left open by an Activity that starts another is under the new Activity: it is
    // not drawn while that one is on top, and is drawn again when it finishes. The dialog's
    // view counts its draws and asks for another each time, so it is drawn on every frame it
    // is shown in.
    static int sDialogDraws;
    static int sCoveredDraws = -1;

    static final class DrawCounter extends android.view.View {
        DrawCounter(Context c) { super(c); }
        @Override protected void onDraw(android.graphics.Canvas canvas) {
            sDialogDraws++;
            canvas.drawColor(0xff336699);
            invalidate();
        }
    }

    /** Covers Main for a while, counts the dialog's draws meanwhile, and finishes. */
    public static class Cover extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setContentView(new android.view.View(this));
            final Handler h = new Handler(Looper.getMainLooper());
            // After the frames that were under way when this was started.
            h.postDelayed(new Runnable() {
                @Override public void run() {
                    final int before = sDialogDraws;
                    h.postDelayed(new Runnable() {
                        @Override public void run() {
                            sCoveredDraws = sDialogDraws - before;
                            finish();
                            sMain.main.postDelayed(new Runnable() {
                                @Override public void run() { sMain.afterCover(); }
                            }, 300);
                        }
                    }, 400);
                }
            }, 300);
        }
    }

    static final int ASKED = 77;
    /** Main's callbacks from the time it asks Asked for a result: p, s, r, and A for the result. */
    private StringBuilder resultOrder;
    static String sAnsweredOrder;
    static int sAnsweredDraws;

    /** Takes the app's own scheme, aclsvc:. Never started: case 8 only resolves it. */
    public static class Linked extends Activity {
    }

    /** Finishes at once with a result. */
    public static class Asked extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setContentView(new android.view.View(this));
            setResult(RESULT_OK);
            finish();
        }
    }

    static final class AnsweredView extends android.view.View {
        AnsweredView(Context c) { super(c); }
        @Override protected void onDraw(android.graphics.Canvas canvas) {
            sAnsweredDraws++;
            canvas.drawColor(0xff996633);
            invalidate();
        }
    }

    /**
     * Started by Main from onActivityResult. Notes what Main had been through by then, and
     * its view counts its draws: it is the screen only if it is the one drawn.
     */
    public static class Answered extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            sAnsweredOrder = sMain.resultOrder.toString();
            setContentView(new AnsweredView(this));
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    finish();
                    sMain.main.postDelayed(new Runnable() {
                        @Override public void run() { sMain.afterAnswered(); }
                    }, 300);
                }
            }, 500);
        }
    }

    static int sVideoCreated, sVideoDestroyed;
    static boolean sVideoDestroyedWhileCovered;
    static String sVideoRemoved = "not tried", sVideoDisconnect = "not tried";
    static String sVideoCopy = "not told";

    /**
     * A screen with a player's SurfaceView. It is covered by another Activity for a while,
     * then finishes: the view's surface goes each time the screen is no longer shown, as it
     * does on Android, where that is what tells a player to stop drawing to it. Before it
     * finishes it does three things an app does with a player's view: asks for a copy of
     * the picture (PixelCopy), which a4l answers and does not make; cuts the Surface's
     * connection, as SurfaceView does each time the surface goes; and takes the view out of
     * its window, as an app does when it leaves the page the player is on, at which
     * SurfaceView destroys its Surface.
     */
    public static class VideoScreen extends Activity {
        private android.view.SurfaceView view;
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            view = new android.view.SurfaceView(this);
            view.getHolder().addCallback(new android.view.SurfaceHolder.Callback() {
                @Override public void surfaceCreated(android.view.SurfaceHolder h) {
                    sVideoCreated++;
                }
                @Override public void surfaceChanged(android.view.SurfaceHolder h, int format,
                        int width, int height) { }
                @Override public void surfaceDestroyed(android.view.SurfaceHolder h) {
                    sVideoDestroyed++;
                }
            });
            setContentView(view);
            final Handler h = new Handler(Looper.getMainLooper());
            h.postDelayed(new Runnable() {
                @Override public void run() {
                    startActivity(new Intent(VideoScreen.this, VideoCover.class));
                }
            }, 500);
        }

        // Back from under VideoCover: the view is given a surface again, and then this
        // screen is done.
        @Override protected void onRestart() {
            super.onRestart();
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    final int before = sVideoDestroyed;
                    try {
                        android.view.PixelCopy.request(view,
                                android.graphics.Bitmap.createBitmap(8, 8,
                                        android.graphics.Bitmap.Config.ARGB_8888),
                                new android.view.PixelCopy.OnPixelCopyFinishedListener() {
                            @Override public void onPixelCopyFinished(int result) {
                                sVideoCopy = "told " + result;
                            }
                        }, new Handler(Looper.getMainLooper()));
                    } catch (Throwable t) {
                        sVideoCopy = t.toString();
                    }
                    try {
                        // What SurfaceView.notifySurfaceDestroyed calls; not public.
                        final java.lang.reflect.Method cut = android.view.Surface.class
                                .getDeclaredMethod("forceScopedDisconnect");
                        cut.setAccessible(true);
                        cut.invoke(view.getHolder().getSurface());
                        sVideoDisconnect = "true";
                    } catch (java.lang.reflect.InvocationTargetException e) {
                        sVideoDisconnect = String.valueOf(e.getCause());
                    } catch (Throwable t) {
                        sVideoDisconnect = t.toString();
                    }
                    try {
                        ((android.view.ViewGroup) view.getParent()).removeView(view);
                        sVideoRemoved = "true";
                    } catch (Throwable t) {
                        sVideoRemoved = t.toString();
                    }
                    sVideoDestroyed = before;  // counted to here; the removal is told apart
                    finish();
                    sMain.main.postDelayed(new Runnable() {
                        @Override public void run() { sMain.afterVideoSurface(); }
                    }, 400);
                }
            }, 500);
        }
    }

    /** Covers VideoScreen, notes whether its surface went, and finishes. */
    public static class VideoCover extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setContentView(new android.view.View(this));
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    sVideoDestroyedWhileCovered = sVideoDestroyed == 1;
                    finish();
                }
            }, 400);
        }
    }

    void videoSurface() {
        startActivity(new Intent(this, VideoScreen.class));
    }

    void afterVideoSurface() {
        log("video surface created=" + sVideoCreated + " destroyed=" + sVideoDestroyed
                + " while covered=" + sVideoDestroyedWhileCovered + " copy=" + sVideoCopy
                + " disconnected=" + sVideoDisconnect + " taken out=" + sVideoRemoved);
        next();
    }

    static boolean sFromContextCreated;

    /** Started from the Application's context, which is not an Activity's. */
    public static class FromContext extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            sFromContextCreated = true;
            setContentView(new android.view.View(this));
            finish();
        }
    }

    // An app starts one of its own Activities from its Application's context, with
    // FLAG_ACTIVITY_NEW_TASK, and from a thread that is not the main one: a plugin does that
    // to bring up its screen. It is started as one started from an Activity is.
    void contextStart() {
        final Context app = getApplicationContext();
        new Thread(new Runnable() {
            @Override public void run() {
                app.startActivity(new Intent(app, FromContext.class)
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            }
        }, "context-start").start();
        main.postDelayed(new Runnable() {
            @Override public void run() {
                log("activity started from the application context=" + sFromContextCreated);
                next();
            }
        }, 600);
    }

    void resultThenStart() {
        resultOrder = new StringBuilder();
        startActivityForResult(new Intent(this, Asked.class), ASKED);
    }

    void afterAnswered() {
        // Paused under Asked, given the result, resumed, and only then paused under the
        // Activity the result made it start: the order ActivityThread gives. Asked finishes in
        // its onCreate and is never shown, so Main is not stopped and not started again.
        log("result then start order=" + sAnsweredOrder + " drawn=" + (sAnsweredDraws > 0));
        resultOrder = null;
        next();
    }

    private android.app.Dialog coverDialog;
    private int shownDraws;

    void coveredDialog() {
        coverDialog = new android.app.Dialog(this);
        coverDialog.setContentView(new DrawCounter(this),
                new android.view.ViewGroup.LayoutParams(200, 100));
        coverDialog.show();
        main.postDelayed(new Runnable() {
            @Override public void run() {
                shownDraws = sDialogDraws;
                startActivity(new Intent(Main.this, Cover.class));
            }
        }, 400);
    }

    void afterCover() {
        final int before = sDialogDraws;
        main.postDelayed(new Runnable() {
            @Override public void run() {
                // Coming back, Main is started and resumed again: s, r and R after the launch.
                log("dialog drawn=" + (shownDraws > 0) + " while covered=" + sCoveredDraws
                        + " back=" + (sDialogDraws > before) + " returned=" + launch.substring(6));
                coverDialog.dismiss();
                next();
            }
        }, 400);
    }

    // A view's WindowId is its window's: equal for two views of one window, not for a
    // Dialog's and the Activity's. Transition.forceToEnd compares them when a window with a
    // running transition goes away.
    void windowIds() {
        final android.view.View inDialog = new android.view.View(this);
        final android.view.View alsoInDialog = new android.view.View(this);
        final android.widget.LinearLayout box = new android.widget.LinearLayout(this);
        box.addView(inDialog, 40, 40);
        box.addView(alsoInDialog, 40, 40);
        final android.app.Dialog dialog = new android.app.Dialog(this);
        dialog.setContentView(box);
        dialog.show();
        main.postDelayed(new Runnable() {
            @Override public void run() {
                String seen;
                try {
                    final android.view.WindowId a = inDialog.getWindowId();
                    final android.view.WindowId b = alsoInDialog.getWindowId();
                    final android.view.WindowId mine = getWindow().getDecorView().getWindowId();
                    seen = "dialog " + (a != null) + " same " + (a != null && a.equals(b))
                            + " activity " + (mine != null)
                            + " other " + (a != null && mine != null && a.equals(mine));
                } catch (Throwable t) {
                    seen = t.toString();
                }
                log("window ids " + seen);
                dialog.dismiss();
                next();
            }
        }, 300);
    }

    // A second requestPermissions is answered like the first. Activity refuses a request
    // while an earlier one is open, and answers it with no names.
    private String asked = "";

    void permissions() {
        requestPermissions(new String[] {"android.permission.INTERNET"}, 5);
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] grants) {
        asked += " " + code + "/" + names.length + "/" + (grants.length > 0 ? grants[0] : -9);
        if (code == 5) {
            requestPermissions(new String[] {"android.permission.INTERNET",
                                             "android.permission.VIBRATE"}, 6);
            return;
        }
        log("permissions asked twice" + asked);
        next();
    }

    static final ServiceConnection NONE = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName n, IBinder s) {}
        @Override public void onServiceDisconnected(ComponentName n) {}
    };

    // 1. What is not this app's declared service is not found.
    void refused() {
        Intent other = new Intent().setComponent(
                new ComponentName("com.example.other", "com.example.other.Svc"));
        boolean otherBound = bindService(other, NONE, BIND_AUTO_CREATE);
        Intent implicit = new Intent("com.acl.svc.MESSENGER");
        boolean implicitBound = bindService(implicit, NONE, BIND_AUTO_CREATE);
        ComponentName implicitStarted = startService(implicit);
        Intent undeclared = new Intent().setComponent(
                new ComponentName(getPackageName(), "com.acl.svc.NotDeclared"));
        boolean undeclaredBound = bindService(undeclared, NONE, BIND_AUTO_CREATE);
        // No autofill, and the answer is not waited for (AutofillManager gives up after 5 s).
        long asked = android.os.SystemClock.uptimeMillis();
        android.view.autofill.AutofillManager autofill =
                getSystemService(android.view.autofill.AutofillManager.class);
        boolean fills = autofill != null
                && (autofill.isAutofillSupported() || autofill.hasEnabledAutofillServices());
        long waited = android.os.SystemClock.uptimeMillis() - asked;
        log("autofill=" + fills + " after " + waited + " ms");
        expect(autofill != null && !fills && waited < 2000, "autofill was waited for");
        log("refused other=" + otherBound + " implicit=" + implicitBound + "/" + implicitStarted
                + " undeclared=" + undeclaredBound);
        expect(!otherBound && !implicitBound && implicitStarted == null && !undeclaredBound,
                "a service that is not this app's was found");
        next();
    }

    // 2. A local Binder: the client calls the Service's own object; unbinding destroys it.
    final ServiceConnection localConn = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName n, IBinder s) {
            expect(Looper.myLooper() == Looper.getMainLooper(), "connected off the main thread");
            int sum = ((LocalService.LocalBinder) s).service().add(2, 3);
            log("local connected " + n.getShortClassName() + " add=" + sum);
            expect(sum == 5, "local add");
            unbindService(this);
            later(new Runnable() {
                @Override public void run() {
                    log("local after unbind created=" + LocalService.created + " unbound="
                            + LocalService.unbound + " destroyed=" + LocalService.destroyed);
                    expect(LocalService.created == 1 && LocalService.unbound == 1
                            && LocalService.destroyed == 1, "local lifecycle");
                    next();
                }
            });
        }
        @Override public void onServiceDisconnected(ComponentName n) {}
    };

    void localBinder() {
        boolean ok = bindService(new Intent(this, LocalService.class), localConn,
                BIND_AUTO_CREATE);
        expect(ok, "bind LocalService");
    }

    // 3. A Messenger (an AIDL stub underneath), bound by action and package.
    Messenger toService;
    final Messenger replies = new Messenger(new Handler(Looper.getMainLooper()) {
        @Override public void handleMessage(Message m) {
            log("messenger reply " + m.arg1);
            expect(m.arg1 == 21, "messenger reply");
            unbindService(messengerConn);
            next();
        }
    });
    final ServiceConnection messengerConn = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName n, IBinder s) {
            toService = new Messenger(s);
            Message m = Message.obtain(null, 1, 20, 0);
            m.replyTo = replies;
            try {
                toService.send(m);
            } catch (RemoteException e) {
                fail("messenger send " + e);
            }
        }
        @Override public void onServiceDisconnected(ComponentName n) {}
    };

    void messenger() {
        Intent i = new Intent("com.acl.svc.MESSENGER").setPackage(getPackageName());
        expect(bindService(i, messengerConn, BIND_AUTO_CREATE), "bind MessengerService");
    }

    // 4. Started twice: stopSelfResult(1) is refused once start 2 has come in; (2) stops it.
    void startedTwice() {
        Intent i = new Intent(this, StartedService.class);
        expect(startService(i) != null, "start StartedService");
        expect(startService(i) != null, "start StartedService again");
        later(new Runnable() {
            @Override public void run() {
                log("started ids=" + StartedService.ids + " stopped=" + StartedService.results
                        + " destroyed=" + StartedService.destroyed);
                expect("1,2".equals(StartedService.ids)
                        && "false,true".equals(StartedService.results)
                        && StartedService.destroyed == 1, "started lifecycle");
                next();
            }
        });
    }

    // 43. One Service bound with two intents that differ in their data, and a third binding
    // equal to the first but for an extra: onBind runs once per distinct intent, the third
    // gets the first's binder, and onUnbind runs for an intent once its last binding goes.
    static final class Recorded implements ServiceConnection {
        IBinder binder;
        @Override public void onServiceConnected(ComponentName n, IBinder s) { binder = s; }
        @Override public void onServiceDisconnected(ComponentName n) {}
    }

    void bindPerIntent() {
        final Intent a = new Intent(this, MultiService.class).setData(android.net.Uri.parse("x:a"));
        final Intent b = new Intent(this, MultiService.class).setData(android.net.Uri.parse("x:b"));
        final Intent a2 = new Intent(a).putExtra("n", 2);
        final Recorded ra = new Recorded(), rb = new Recorded(), ra2 = new Recorded();
        expect(bindService(a, ra, BIND_AUTO_CREATE), "bind MultiService a");
        expect(bindService(b, rb, BIND_AUTO_CREATE), "bind MultiService b");
        expect(bindService(a2, ra2, BIND_AUTO_CREATE), "bind MultiService a again");
        later(new Runnable() {
            @Override public void run() {
                log("per intent binds=" + MultiService.binds + " a!=b=" + (ra.binder != rb.binder)
                        + " a==a2=" + (ra.binder == ra2.binder));
                expect(MultiService.binds == 2 && ra.binder != null && rb.binder != null
                        && ra.binder != rb.binder && ra.binder == ra2.binder, "binder per intent");
                unbindService(ra);
                later(new Runnable() {
                    @Override public void run() {
                        final int afterFirst = MultiService.unbinds;
                        unbindService(ra2);
                        unbindService(rb);
                        later(new Runnable() {
                            @Override public void run() {
                                log("per intent unbinds after one=" + afterFirst + " all="
                                        + MultiService.unbinds + " " + MultiService.unboundData
                                        + " destroyed=" + MultiService.destroyed);
                                expect(afterFirst == 0 && MultiService.unbinds == 2
                                        && "x:a,x:b".equals(MultiService.unboundData)
                                        && MultiService.destroyed == 1, "unbind per intent");
                                next();
                            }
                        });
                    }
                });
            }
        });
    }

    // 44. A receiver the manifest declares (TickReceiver, for com.acl.svc.TICK) gets a
    // broadcast sent to this package and one sent to it by name, not one that names no
    // package (this app targets an SDK past 26) nor one whose action it does not take. And
    // the one user is its own only profile.
    void manifestReceiver() {
        sendBroadcast(new Intent("com.acl.svc.TICK").setPackage(getPackageName()));
        sendBroadcast(new Intent("com.acl.svc.TICK"));
        sendBroadcast(new Intent("com.acl.svc.TOCK").setPackage(getPackageName()));
        sendBroadcast(new Intent().setComponent(new ComponentName(this, TickReceiver.class)));
        final java.util.List<android.os.UserHandle> profiles =
                ((android.os.UserManager) getSystemService(USER_SERVICE)).getUserProfiles();
        later(new Runnable() {
            @Override public void run() {
                log("manifest receiver got " + TickReceiver.got + " profiles=" + profiles);
                expect("TICK,-".equals(TickReceiver.got.toString()), "manifest receiver");
                expect(profiles.size() == 1
                        && profiles.get(0).equals(android.os.Process.myUserHandle()),
                        "user profiles");
                next();
            }
        });
    }

    // 45. Alarms go off: one with a PendingIntent to TickReceiver (ALARM), one with a listener,
    // and one every 150 ms (REPEAT) until it is cancelled; one cancelled before it is due
    // (CANCELLED) does not.
    boolean listenerAlarm;

    void alarms() {
        final android.app.AlarmManager am =
                (android.app.AlarmManager) getSystemService(ALARM_SERVICE);
        final ComponentName tick = new ComponentName(this, TickReceiver.class);
        final android.app.PendingIntent once = android.app.PendingIntent.getBroadcast(this, 0,
                new Intent("com.acl.svc.ALARM").setComponent(tick),
                android.app.PendingIntent.FLAG_IMMUTABLE);
        final android.app.PendingIntent cancelled = android.app.PendingIntent.getBroadcast(this,
                1, new Intent("com.acl.svc.CANCELLED").setComponent(tick),
                android.app.PendingIntent.FLAG_IMMUTABLE);
        final android.app.PendingIntent repeat = android.app.PendingIntent.getBroadcast(this, 2,
                new Intent("com.acl.svc.REPEAT").setComponent(tick),
                android.app.PendingIntent.FLAG_IMMUTABLE);
        TickReceiver.got.setLength(0);
        final long now = android.os.SystemClock.elapsedRealtime();
        expect(am.canScheduleExactAlarms(), "exact alarms allowed");
        am.setExact(android.app.AlarmManager.ELAPSED_REALTIME, now + 300, once);
        am.setExact(android.app.AlarmManager.ELAPSED_REALTIME, now + 300, cancelled);
        am.set(android.app.AlarmManager.ELAPSED_REALTIME, now + 300, "a4l-test",
                () -> listenerAlarm = true, null);
        am.setRepeating(android.app.AlarmManager.ELAPSED_REALTIME, now + 100, 150, repeat);
        am.cancel(cancelled);
        main.postDelayed(new Runnable() {
            @Override public void run() {
                am.cancel(repeat);
                later(new Runnable() {
                    @Override public void run() {
                        final String got = TickReceiver.got.toString();
                        int repeats = 0;
                        for (String g : got.split(",")) if (g.equals("REPEAT")) repeats++;
                        log("alarms got " + got + " listener=" + listenerAlarm);
                        expect(got.contains("ALARM") && !got.contains("CANCELLED")
                                && repeats >= 3 && listenerAlarm, "alarms");
                        next();
                    }
                });
            }
        }, 1000);
    }

    // 46. getPermissionInfo answers from the platform's declarations: CAMERA is dangerous,
    // INTERNET normal, both the "android" package's; a name nothing declares throws.
    void permissionInfo() {
        final android.content.pm.PackageManager pm = getPackageManager();
        String got;
        try {
            final android.content.pm.PermissionInfo camera =
                    pm.getPermissionInfo(android.Manifest.permission.CAMERA, 0);
            final android.content.pm.PermissionInfo internet =
                    pm.getPermissionInfo(android.Manifest.permission.INTERNET, 0);
            got = camera.packageName + " camera=" + camera.getProtection() + " internet="
                    + internet.getProtection();
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            got = "not found " + e.getMessage();
        }
        boolean unknownThrows = false;
        try {
            pm.getPermissionInfo("com.acl.svc.NOT_DECLARED", 0);
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            unknownThrows = true;
        }
        log("permission info " + got + " unknown throws=" + unknownThrows);
        log("boot broadcasts " + BootReceiver.got);
        // ApplicationInfo.deviceProtectedDataDir (hidden): the data directory, as
        // createDeviceProtectedStorageContext().getDataDir() is.
        Object dpDir;
        try {
            dpDir = android.content.pm.ApplicationInfo.class.getField("deviceProtectedDataDir")
                    .get(getApplicationInfo());
        } catch (ReflectiveOperationException e) {
            dpDir = e;
        }
        final String deDir = createDeviceProtectedStorageContext().getDataDir().getPath();
        log("device protected dir same=" + deDir.equals(dpDir));
        // <uses-library android:name="org.apache.http.legacy">: its classes load when the
        // runtime has the library (an AOSP build without it has none to give).
        final String libs = System.getenv("ACL_SHARED_LIBS");
        final boolean have = libs != null
                && new java.io.File(libs, "org.apache.http.legacy.jar").isFile();
        boolean loads;
        try {
            Class.forName("org.apache.http.client.HttpClient");
            loads = true;
        } catch (ClassNotFoundException e) {
            loads = false;
        }
        log("http legacy " + (loads == have ? "as the runtime has it" : "loads=" + loads
                + " have=" + have) + (have ? "" : " (not in this runtime)"));
        expect(loads == have, "http legacy");
        // Build.getSerial: "unknown", as for a device without a serial.
        String serial;
        try {
            serial = android.os.Build.getSerial();
        } catch (RuntimeException e) {
            serial = String.valueOf(e);
        }
        log("serial " + serial);
        // DevicePolicyManager: there, and the device unmanaged.
        final android.app.admin.DevicePolicyManager dpm =
                (android.app.admin.DevicePolicyManager) getSystemService(DEVICE_POLICY_SERVICE);
        final String policy = dpm == null ? "none"
                : "owner app=" + dpm.isDeviceOwnerApp(getPackageName()) + " admins="
                        + dpm.getActiveAdmins() + " keyguard="
                        + dpm.getKeyguardDisabledFeatures(null);
        log("device policy " + policy);
        // SubscriptionManager: there, with no SIM.
        final android.telephony.SubscriptionManager subs =
                getSystemService(android.telephony.SubscriptionManager.class);
        String ids;
        try {  // getActiveSubscriptionIdList (API 30) is newer than the API this builds against
            ids = subs == null ? "none" : String.valueOf(((int[]) subs.getClass()
                    .getMethod("getActiveSubscriptionIdList").invoke(subs)).length);
        } catch (ReflectiveOperationException e) {
            ids = String.valueOf(e);
        }
        log("subscriptions " + ids);
        expect("0".equals(ids), "subscriptions");
        expect("owner app=false admins=[] keyguard=0".equals(policy), "device policy");
        // The same by class, which is how Google's client library asks, and the downloads.
        final android.app.admin.DevicePolicyManager byClass =
                getSystemService(android.app.admin.DevicePolicyManager.class);
        final String classes = "policy=" + (byClass == null ? "none"
                : "profile owner " + byClass.isProfileOwnerApp(getPackageName()))
                + " downloads=" + (getSystemService(android.app.DownloadManager.class) != null);
        log("services by class " + classes);
        expect("policy=profile owner false downloads=true".equals(classes), "services by class");
        expect(android.os.Build.UNKNOWN.equals(serial), "serial");
        expect(deDir.equals(dpDir), "device protected dir");
        expect("LOCKED_BOOT_COMPLETED,BOOT_COMPLETED".equals(BootReceiver.got.toString()),
                "boot broadcasts");
        // DisplayManager.getStableDisplaySize (hidden): a size, never null.
        Object stable = null;
        try {
            stable = android.hardware.display.DisplayManager.class
                    .getMethod("getStableDisplaySize")
                    .invoke(getSystemService(DISPLAY_SERVICE));
        } catch (ReflectiveOperationException e) {
            stable = e;
        }
        log("stable display size " + (stable instanceof android.graphics.Point
                && ((android.graphics.Point) stable).x > 0 ? "set" : String.valueOf(stable)));
        expect(stable instanceof android.graphics.Point
                && ((android.graphics.Point) stable).x > 0, "stable display size");
        expect(("android camera=" + android.content.pm.PermissionInfo.PROTECTION_DANGEROUS
                + " internet=" + android.content.pm.PermissionInfo.PROTECTION_NORMAL)
                .equals(got) && unknownThrows, "permission info");
        next();
    }

    // 5. A binding without BIND_AUTO_CREATE connects once the Service is started.
    boolean lateConnected;
    final ServiceConnection lateConn = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName n, IBinder s) {
            lateConnected = true;
        }
        @Override public void onServiceDisconnected(ComponentName n) {}
    };

    void bindBeforeStart() {
        final Intent i = new Intent(this, LateService.class);
        expect(bindService(i, lateConn, 0), "bind LateService");
        later(new Runnable() {
            @Override public void run() {
                boolean before = lateConnected;
                startService(i);
                later(new Runnable() {
                    @Override public void run() {
                        log("late connected before=" + before + " after=" + lateConnected);
                        expect(!before && lateConnected, "late binding");
                        unbindService(lateConn);
                        boolean stopped = stopService(i);
                        later(new Runnable() {
                            @Override public void run() {
                                log("late stopped=" + stopped + " destroyed="
                                        + LateService.destroyed);
                                expect(stopped && LateService.destroyed == 1, "late stop");
                                next();
                            }
                        });
                    }
                });
            }
        });
    }

    // 6. A foreground Service: startForeground and stopForeground do not throw.
    void foreground() {
        expect(startForegroundService(new Intent(this, ForegroundService.class)) != null,
                "start ForegroundService");
        later(new Runnable() {
            @Override public void run() {
                log("foreground ran=" + ForegroundService.ran + " destroyed="
                        + ForegroundService.destroyed);
                expect(ForegroundService.ran && ForegroundService.destroyed == 1, "foreground");
                next();
            }
        });
    }

    // 7. System services that always exist on Android, and that a Service's setup reads: a null
    //    manager, or a null answer where Android gives a value, fails whatever asked for it.
    void systemServices() {
        // No app has a role, and the framework's SMS code, which asks RoleManager, says so.
        final android.app.role.RoleManager roles =
                getSystemService(android.app.role.RoleManager.class);
        String rolesLine;
        try {
            rolesLine = "roles available="
                    + roles.isRoleAvailable(android.app.role.RoleManager.ROLE_SMS) + " held="
                    + roles.isRoleHeld(android.app.role.RoleManager.ROLE_SMS) + " sms="
                    + android.provider.Telephony.Sms.getDefaultSmsPackage(this);
        } catch (Throwable t) {
            rolesLine = "roles " + t;
        }
        log(rolesLine);
        expect("roles available=false held=false sms=null".equals(rolesLine), "roles");
        // What a4l has none of, asked as an app does: calls, the app's own languages. And camera2,
        // which has the cameras android.hardware.Camera has, on a PC with a webcam or without.
        String absent;
        try {
            final android.telecom.TelecomManager calls =
                    getSystemService(android.telecom.TelecomManager.class);
            final android.app.LocaleManager locales =
                    getSystemService(android.app.LocaleManager.class);
            final android.hardware.camera2.CameraManager cameras =
                    getSystemService(android.hardware.camera2.CameraManager.class);
            absent = "dialer=" + calls.getDefaultDialerPackage() + " call=" + calls.isInCall()
                    + " locales=" + locales.getApplicationLocales().size() + "/"
                    + (locales.getSystemLocales().size() > 0)
                    + " cameras=" + (cameras.getCameraIdList().length
                            == android.hardware.Camera.getNumberOfCameras())
                    + " same=" + (cameras == getSystemService(CAMERA_SERVICE));
        } catch (Throwable t) {
            absent = String.valueOf(t);
        }
        log("absent services " + absent);
        expect("dialer=null call=false locales=0/true cameras=true same=true".equals(absent),
                "absent services");
        // What Google Meet asks for a call: the mode it set, read back and told to its listener,
        // and the video sizes of a camera, of which there is no hundredth.
        String call;
        try {
            final android.media.AudioManager audio =
                    getSystemService(android.media.AudioManager.class);
            final int[] told = {-1};
            final java.util.concurrent.CountDownLatch heard =
                    new java.util.concurrent.CountDownLatch(1);
            audio.addOnModeChangedListener(Runnable::run, m -> {
                told[0] = m;
                heard.countDown();
            });
            call = "mode " + audio.getMode();
            audio.setMode(android.media.AudioManager.MODE_IN_COMMUNICATION);
            heard.await(5, java.util.concurrent.TimeUnit.SECONDS);
            call += " " + audio.getMode() + " told " + told[0];
            audio.setMode(android.media.AudioManager.MODE_NORMAL);
            call += " " + audio.getMode() + " profile " + android.media.CamcorderProfile.hasProfile(
                    99, android.media.CamcorderProfile.QUALITY_HIGH)
                    + " " + android.media.CamcorderProfile.getAll(
                    "99", android.media.CamcorderProfile.QUALITY_HIGH);
        } catch (Throwable t) {
            call = "call " + t;
        }
        log(call);
        expect("mode 0 3 told 3 0 profile false null".equals(call), "call mode");
        // The status bar, which an app asks for to offer its Quick Settings tile (Google Keep,
        // before its first screen): there is no such bar, and the app is told so.
        String bar;
        try {
            final int[] said = {-1};
            getSystemService(android.app.StatusBarManager.class).requestAddTileService(
                    new ComponentName(this, Main.class), "tile",
                    android.graphics.drawable.Icon.createWithResource(
                            this, android.R.drawable.ic_menu_add),
                    Runnable::run, answer -> said[0] = answer);
            bar = "status bar tile " + (said[0] == android.app.StatusBarManager
                    .TILE_ADD_REQUEST_ERROR_NO_STATUS_BAR_SERVICE ? "no service" : said[0]);
        } catch (Throwable t) {
            bar = "status bar " + t;
        }
        log(bar);
        expect("status bar tile no service".equals(bar), "status bar");
        // Files shared between apps: none here. Google Messages lists its leases when it starts.
        String blobs;
        try {
            android.app.blob.BlobStoreManager store =
                    getSystemService(android.app.blob.BlobStoreManager.class);
            blobs = "blobs " + store.getLeasedBlobs().size();
            android.app.blob.BlobHandle one = android.app.blob.BlobHandle.createWithSha256(
                    new byte[32], "one", 0, "tag");
            try {
                store.createSession(one);
                blobs += " made";
            } catch (java.io.IOException e) {
                blobs += " none made";
            }
            try {
                store.openBlob(one);
                blobs += " opened";
            } catch (SecurityException e) {
                blobs += " none opened";
            }
        } catch (Throwable t) {
            blobs = "blobs " + t;
        }
        log(blobs);
        expect("blobs 0 none made none opened".equals(blobs), "blob store");
        // A Binder of a vendor interface, as SEService's listener is: both calls are native.
        String stability = "binder stability set";
        try {
            final Binder b = new Binder();
            Binder.class.getMethod("markVintfStability").invoke(b);
            Binder.class.getMethod("forceDowngradeToSystemStability").invoke(b);
        } catch (Throwable t) {
            stability = "binder stability " + (t.getCause() != null ? t.getCause() : t);
        }
        log(stability);
        expect("binder stability set".equals(stability), "binder stability");
        android.app.usage.UsageStatsManager usage =
                getSystemService(android.app.usage.UsageStatsManager.class);
        android.content.pm.ShortcutManager shortcuts =
                getSystemService(android.content.pm.ShortcutManager.class);
        android.appwidget.AppWidgetManager widgets =
                android.appwidget.AppWidgetManager.getInstance(this);
        NotificationManager nm = getSystemService(NotificationManager.class);
        nm.createNotificationChannel(new NotificationChannel("probe", "Probe",
                NotificationManager.IMPORTANCE_HIGH));
        NotificationChannel channel = nm.getNotificationChannel("probe");
        int listed = nm.getNotificationChannels().size();
        android.media.session.MediaSession session =
                new android.media.session.MediaSession(this, "probe");
        android.media.session.MediaController.PlaybackInfo playback =
                session.getController().getPlaybackInfo();
        android.media.MediaRouter router = getSystemService(android.media.MediaRouter.class);
        android.app.SearchManager search =
                (android.app.SearchManager) getSystemService(SEARCH_SERVICE);
        String line = "system usage=" + (usage != null ? usage.getAppStandbyBucket() : -1)
                + " shortcuts=" + (shortcuts != null ? shortcuts.getDynamicShortcuts().size() : -1)
                + " widgets=" + (widgets != null
                        ? widgets.getAppWidgetIds(new ComponentName(this, Main.class)).length : -1)
                + " channel=" + (channel != null ? channel.getImportance() : -1) + "/" + listed
                + " playback=" + (playback != null ? playback.getPlaybackType() : -1)
                + " router=" + (router != null && router.getRouteCount() > 0)
                + " search=" + (search != null
                        ? String.valueOf(search.getSearchableInfo(getComponentName())) : "none");
        session.release();
        log(line);
        // Bucket 10 is STANDBY_BUCKET_ACTIVE; channel "svc" from case 6 and "probe" are listed.
        expect(("system usage=10 shortcuts=0 widgets=0 channel=4/2 playback=1 router=true"
                        + " search=null").equals(line),
                "system services");
        next();
    }

    static String shortName(android.content.pm.ComponentInfo ci) {
        return ci == null ? "null" : ci.name.substring(ci.packageName.length());
    }

    // 8. PackageManager finds the app's own services and receivers, by class and by action, and
    //    nothing of another package. Libraries ask this before they use a component.
    // GET_RESOLVED_FILTER: the receiver's filter that takes the broadcast.
    static boolean resolvedFilter(android.content.pm.PackageManager pm) {
        java.util.List<android.content.pm.ResolveInfo> l = pm.queryBroadcastReceivers(
                new Intent("com.acl.svc.TICK"),
                android.content.pm.PackageManager.GET_RESOLVED_FILTER);
        return l.size() == 1 && l.get(0).filter != null
                && l.get(0).filter.matchAction("com.acl.svc.TICK");
    }

    void components() {
        android.content.pm.PackageManager pm = getPackageManager();
        int explicit = pm.queryIntentServices(new Intent(this, LocalService.class), 0).size();
        java.util.List<android.content.pm.ResolveInfo> byAction =
                pm.queryIntentServices(new Intent("com.acl.svc.MESSENGER"), 0);
        android.content.pm.ResolveInfo job =
                pm.resolveService(new Intent(this, JobLikeService.class), 0);
        Intent off = new Intent("com.acl.svc.OFF");
        int disabled = pm.queryIntentServices(off, 0).size();
        int disabledToo = pm.queryIntentServices(off,
                android.content.pm.PackageManager.MATCH_DISABLED_COMPONENTS).size();
        Intent other = new Intent().setComponent(
                new ComponentName("com.example.other", "com.example.other.Svc"));
        java.util.List<android.content.pm.ResolveInfo> ticks =
                pm.queryBroadcastReceivers(new Intent("com.acl.svc.TICK"), 0);
        String line = "components explicit=" + explicit
                + " action=" + (byAction.size() == 1 ? shortName(byAction.get(0).serviceInfo) : "?")
                + " permission=" + (job != null ? job.serviceInfo.permission : "?")
                + " disabled=" + disabled + "/" + disabledToo
                + " other=" + pm.queryIntentServices(other, 0).size() + "/"
                + pm.resolveService(other, 0)
                + " receiver=" + (ticks.size() == 1 ? shortName(ticks.get(0).activityInfo) : "?")
                + "/" + pm.queryBroadcastReceivers(new Intent("com.acl.svc.MESSENGER"), 0).size()
                + " filter=" + (ticks.size() == 1 && ticks.get(0).filter == null ? "unasked" : "?")
                + "/" + resolvedFilter(pm);
        log(line);
        expect(("components explicit=1 action=.Main$MessengerService"
                + " permission=android.permission.BIND_JOB_SERVICE disabled=0/1 other=0/null"
                + " receiver=.Main$TickReceiver/0 filter=unasked/true").equals(line), "components");
        // A service the manifest does not have is not found; one it has is.
        boolean undeclared = false;
        boolean declared = false;
        try {
            getPackageManager().getServiceInfo(
                    new android.content.ComponentName(this, getPackageName() + ".NoSuchService"),
                    android.content.pm.PackageManager.GET_META_DATA);
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            undeclared = true;
        }
        try {
            declared = getPackageManager().getServiceInfo(
                    new android.content.ComponentName(this, LocalService.class), 0) != null;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            declared = false;
        }
        log("undeclared service not found=" + undeclared + " declared found=" + declared);
        expect(undeclared && declared, "getServiceInfo");
        // A receiver likewise, and a Service is not one. Each is in the app's process.
        boolean noReceiver = false;
        boolean serviceAsReceiver = false;
        String receiver = "?";
        String inProcess = "?";
        try {
            pm.getReceiverInfo(new android.content.ComponentName(this,
                    getPackageName() + ".NoSuchReceiver"), 0);
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            noReceiver = true;
        }
        try {
            pm.getReceiverInfo(new android.content.ComponentName(this, LocalService.class), 0);
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            serviceAsReceiver = true;
        }
        try {
            final android.content.pm.ActivityInfo ri = pm.getReceiverInfo(
                    new android.content.ComponentName(this, TickReceiver.class), 0);
            receiver = shortName(ri);
            inProcess = ri.processName + "/" + pm.getServiceInfo(
                    new android.content.ComponentName(this, LocalService.class), 0).processName;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            receiver = "not found";
        }
        log("getReceiverInfo " + receiver + " missing=" + noReceiver + " service="
                + serviceAsReceiver + " process=" + inProcess);
        expect(".Main$TickReceiver".equals(receiver) && noReceiver && serviceAsReceiver
                && (getPackageName() + "/" + getPackageName()).equals(inProcess),
                "getReceiverInfo");
        // getPackageInfo lists them when asked to, and only then; a disabled one only with
        // MATCH_DISABLED_COMPONENTS.
        try {
            final android.content.pm.PackageInfo plain = pm.getPackageInfo(getPackageName(), 0);
            final android.content.pm.PackageInfo with = pm.getPackageInfo(getPackageName(),
                    android.content.pm.PackageManager.GET_SERVICES
                            | android.content.pm.PackageManager.GET_RECEIVERS);
            final android.content.pm.PackageInfo all = pm.getPackageInfo(getPackageName(),
                    android.content.pm.PackageManager.GET_SERVICES
                            | android.content.pm.PackageManager.MATCH_DISABLED_COMPONENTS);
            boolean local = false;
            boolean tick = false;
            boolean mixed = false;
            for (android.content.pm.ServiceInfo si : with.services) {
                local |= LocalService.class.getName().equals(si.name);
                mixed |= TickReceiver.class.getName().equals(si.name);
            }
            for (android.content.pm.ActivityInfo ai : with.receivers) {
                tick |= TickReceiver.class.getName().equals(ai.name);
                mixed |= LocalService.class.getName().equals(ai.name);
            }
            final String listed = "plain=" + (plain.services == null && plain.receivers == null)
                    + " service=" + local + " receiver=" + tick + " mixed=" + mixed
                    + " disabled=" + (all.services.length - with.services.length)
                    + " receiversUnasked=" + (all.receivers == null);
            log("getPackageInfo components " + listed);
            expect(("plain=true service=true receiver=true mixed=false disabled=1"
                    + " receiversUnasked=true").equals(listed), "getPackageInfo components");
        } catch (android.content.pm.PackageManager.NameNotFoundException | RuntimeException e) {
            log("getPackageInfo components: " + e);
            expect(false, "getPackageInfo components");
        }
        // A web link has a handler, the host's; one aimed at a package that is not here does
        // not, and neither does a scheme nothing handles.
        final Intent link = new Intent(Intent.ACTION_VIEW,
                android.net.Uri.parse("https://example.com/a"));
        final boolean web = pm.resolveActivity(link, 0) != null
                && pm.queryIntentActivities(link, 0).size() == 1
                && link.resolveActivity(pm) != null
                && pm.resolveActivity(new Intent(link).setPackage("com.example.other"), 0) == null
                && pm.resolveActivity(new Intent(Intent.ACTION_VIEW,
                        android.net.Uri.parse("nosuch://example")), 0) == null;
        log("web link resolves=" + web);
        expect(web, "resolveActivity for a web link");
        // The app's own activities resolve, as an installed package's do: one an Intent names,
        // and the one an address in a scheme of the app's own goes to. Meta's apps ask before
        // they start one of their own (WhatsApp opens a chat so) and start nothing when nothing
        // resolves. One the manifest does not have does not, nor does another package's.
        final Intent asked = new Intent(this, Asked.class);
        final android.content.pm.ResolveInfo own = pm.resolveActivity(asked, 0);
        final android.content.pm.ResolveInfo byScheme = pm.resolveActivity(
                new Intent(Intent.ACTION_VIEW, android.net.Uri.parse("aclsvc://open")), 0);
        final String activities = "own activities " + (own != null ? shortName(own.activityInfo)
                        : "null")
                + " exported=" + (own != null && own.activityInfo.exported)
                + " app=" + (own != null && own.activityInfo.applicationInfo != null
                        && getPackageName().equals(own.activityInfo.applicationInfo.packageName))
                + " query=" + pm.queryIntentActivities(asked,
                        android.content.pm.PackageManager.MATCH_DEFAULT_ONLY).size()
                + " scheme=" + (byScheme != null ? shortName(byScheme.activityInfo) + "/"
                        + byScheme.activityInfo.exported : "null")
                + " undeclared=" + pm.queryIntentActivities(new Intent().setClassName(this,
                        getPackageName() + ".NoSuchActivity"), 0).size()
                + " other=" + pm.queryIntentActivities(new Intent().setComponent(
                        new ComponentName("com.example.other", "com.example.other.Act")), 0)
                        .size();
        log(activities);
        expect(("own activities .Main$Asked exported=false app=true query=1"
                + " scheme=.Main$Linked/true undeclared=0 other=0").equals(activities),
                "own activities resolve");
        next();
    }

    // 9. Settings.Secure.ANDROID_ID always has a value on Android: 16 hex digits, the same each
    //    time it is read.
    void androidId() {
        String id = android.provider.Settings.Secure.getString(getContentResolver(),
                android.provider.Settings.Secure.ANDROID_ID);
        String again = android.provider.Settings.Secure.getString(getContentResolver(),
                android.provider.Settings.Secure.ANDROID_ID);
        boolean hex = id != null && id.matches("[0-9a-f]{16}");
        log("settings android_id=" + (hex ? 16 : -1) + " stable=" + (id != null && id.equals(again)));
        // A device past its setup wizard: both read 1, with a default of 0 given.
        log("settings provisioned=" + android.provider.Settings.Global.getInt(
                getContentResolver(), android.provider.Settings.Global.DEVICE_PROVISIONED, 0)
                + " setup complete=" + android.provider.Settings.Secure.getInt(
                getContentResolver(), "user_setup_complete", 0));
        expect(hex && id.equals(again), "android_id");
        // Settings.Secure.LOCATION_MODE is what LocationManager.isLocationEnabled answers: an
        // app reads either, and takes a setting that is not there to mean location is off.
        int mode = -1;
        try {
            mode = android.provider.Settings.Secure.getInt(getContentResolver(),
                    android.provider.Settings.Secure.LOCATION_MODE);
        } catch (android.provider.Settings.SettingNotFoundException e) {
            // stays -1
        }
        final boolean on = ((android.location.LocationManager) getSystemService(LOCATION_SERVICE))
                .isLocationEnabled();
        log("settings location_mode=" + mode + " enabled=" + on);
        expect(mode == (on ? android.provider.Settings.Secure.LOCATION_MODE_HIGH_ACCURACY
                : android.provider.Settings.Secure.LOCATION_MODE_OFF), "location_mode");
        // Settings.System.SCREEN_BRIGHTNESS always has a value on Android, 0 to 255, and an
        // app reading it with getInt and no default fails without one. Brightness is set by
        // hand: there is no automatic brightness.
        int brightness = -1, brightnessMode = -1;
        try {
            brightness = android.provider.Settings.System.getInt(getContentResolver(),
                    android.provider.Settings.System.SCREEN_BRIGHTNESS);
            brightnessMode = android.provider.Settings.System.getInt(getContentResolver(),
                    android.provider.Settings.System.SCREEN_BRIGHTNESS_MODE);
        } catch (android.provider.Settings.SettingNotFoundException e) {
            // stays -1
        }
        log("settings screen_brightness in range=" + (brightness >= 0 && brightness <= 255)
                + " mode=" + brightnessMode);
        expect(brightness >= 0 && brightness <= 255
                && brightnessMode
                        == android.provider.Settings.System.SCREEN_BRIGHTNESS_MODE_MANUAL,
                "screen_brightness");
        // ContentObservers hear of changes: a change to a URI reaches an observer of it, and
        // one of an ancestor that asked for descendants, not one of another URI; and writing
        // the brightness tells its observers, as the settings provider does. a4l's content
        // service dropped every observer.
        final int[] heard = new int[4];
        final android.net.Uri items = android.net.Uri.parse("content://com.acl.service.test/items");
        final android.database.ContentObserver[] obs = {
                new android.database.ContentObserver(null) {
                    @Override public void onChange(boolean self) { heard[0]++; }
                },
                new android.database.ContentObserver(null) {
                    @Override public void onChange(boolean self) { heard[1]++; }
                },
                new android.database.ContentObserver(null) {
                    @Override public void onChange(boolean self) { heard[2]++; }
                },
                new android.database.ContentObserver(null) {
                    @Override public void onChange(boolean self) { heard[3]++; }
                }};
        final android.content.ContentResolver cr = getContentResolver();
        cr.registerContentObserver(items, true, obs[0]);
        cr.registerContentObserver(items.buildUpon().appendPath("7").build(), false, obs[1]);
        cr.registerContentObserver(android.net.Uri.parse("content://com.acl.other/items"), true,
                obs[2]);
        cr.registerContentObserver(android.provider.Settings.System.getUriFor(
                android.provider.Settings.System.SCREEN_BRIGHTNESS), false, obs[3]);
        cr.notifyChange(items.buildUpon().appendPath("7").build(), null);
        android.provider.Settings.System.putInt(cr,
                android.provider.Settings.System.SCREEN_BRIGHTNESS, brightness);
        for (android.database.ContentObserver o : obs) cr.unregisterContentObserver(o);
        cr.notifyChange(items, null);  // after unregistering: heard by none
        log("settings observers " + heard[0] + " " + heard[1] + " " + heard[2] + " " + heard[3]);
        expect(heard[0] == 1 && heard[1] == 1 && heard[2] == 0 && heard[3] == 1,
                "content observers");
        next();
    }

    // 10. A job that needs a network: the JobInfo builds, reads its network request back, and
    //     the scheduler accepts it.
    void job() {
        android.net.NetworkRequest request = new android.net.NetworkRequest.Builder()
                .addCapability(android.net.NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .addTransportType(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                .removeTransportType(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                .build();
        android.app.job.JobInfo info = new android.app.job.JobInfo.Builder(1,
                new ComponentName(this, JobLikeService.class))
                .setRequiredNetwork(request)
                .build();
        android.net.NetworkRequest back = info.getRequiredNetwork();
        int scheduled = getSystemService(android.app.job.JobScheduler.class).schedule(info);
        String line = "job network="
                + back.hasCapability(android.net.NetworkCapabilities.NET_CAPABILITY_INTERNET)
                + "/" + back.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)
                + " specifier=" + back.getNetworkSpecifier() + " scheduled=" + scheduled;
        log(line);
        // 1 is JobScheduler.RESULT_SUCCESS.
        expect("job network=true/false specifier=null scheduled=1".equals(line), "job");
        contentJob();
    }

    // A job that waits for content to change: it runs for a change, told which, and not
    // before one. It waits for the next each time it runs, as such jobs do.
    static final android.net.Uri WATCHED = android.net.Uri.parse("content://com.acl.watched/things");
    void contentJob() {
        final Handler h = new Handler(android.os.Looper.getMainLooper());
        expect(ContentJobService.schedule(this) == 1, "content job scheduled");
        h.postDelayed(() -> {
            final int early = ContentJobService.runs;
            getContentResolver().notifyChange(
                    android.net.Uri.parse("content://com.acl.watched/others"), null);
            getContentResolver().notifyChange(android.net.Uri.withAppendedPath(WATCHED, "7"), null);
            getContentResolver().notifyChange(android.net.Uri.withAppendedPath(WATCHED, "8"), null);
            h.postDelayed(() -> {
                final int once = ContentJobService.runs;
                final String what = ContentJobService.what;
                getSystemService(android.app.job.JobScheduler.class).cancel(2);
                getContentResolver().notifyChange(WATCHED, null);
                h.postDelayed(() -> {
                    String line = "content job early=" + early + " once=" + once + " " + what
                            + " canceled=" + (ContentJobService.runs - once);
                    log(line);
                    expect(line.equals("content job early=0 once=1 7,8 of com.acl.watched"
                            + " canceled=0"), "content job");
                    next();
                }, 1500);
            }, 2500);
        }, 1500);
    }

    /** The last pixel of `b`. */
    static int pixel(android.graphics.Bitmap b) {
        int[] px = new int[b.getWidth() * b.getHeight()];
        b.getPixels(px, 0, b.getWidth(), 0, 0, b.getWidth(), b.getHeight());
        return px[px.length - 1];
    }

    // 11. Artwork as a playing app hands it on: Bitmap.asShared(), a Bitmap through a Parcel,
    //     and a notification's RemoteViews, bitmap included, cloned through a Parcel.
    // 12. A key generator of the AndroidKeyStore provider makes a key, with that provider
    //     where an app has put it: last, and first. First is the order in which a generator
    //     that asks for the algorithm alone gets the keystore's own.
    void keyGenerators() {
        boolean made = true;
        final java.security.Provider ks = java.security.Security.getProvider("AndroidKeyStore");
        try {
            for (int pass = 0; pass < 2 && ks != null; pass++) {
                if (pass == 1) {
                    java.security.Security.removeProvider("AndroidKeyStore");
                    java.security.Security.insertProviderAt(ks, 1);
                }
                final javax.crypto.KeyGenerator kg =
                        javax.crypto.KeyGenerator.getInstance("AES", "AndroidKeyStore");
                kg.init(256);  // no alias: nothing is stored
                made &= kg.generateKey().getEncoded().length == 32;
                final java.security.KeyPairGenerator kpg =
                        java.security.KeyPairGenerator.getInstance("EC", "AndroidKeyStore");
                made &= kpg.generateKeyPair().getPrivate() != null;
            }
        } catch (Throwable t) {
            made = false;
            Log.w(TAG, "key generators", t);
        }
        log("keystore generators made keys=" + (made && ks != null));
        expect(made && ks != null, "AndroidKeyStore KeyGenerator or KeyPairGenerator");
        next();
    }

    void artwork() {
        android.graphics.Bitmap src = android.graphics.Bitmap.createBitmap(3, 2,
                android.graphics.Bitmap.Config.ARGB_8888);
        src.eraseColor(0xff336699);
        android.graphics.Bitmap shared = src.asShared();
        android.os.Parcel p = android.os.Parcel.obtain();
        src.writeToParcel(p, 0);
        p.writeInt(77);
        p.setDataPosition(0);
        android.graphics.Bitmap back = android.graphics.Bitmap.CREATOR.createFromParcel(p);
        int after = p.readInt();
        p.recycle();
        String views;
        try {
            android.widget.RemoteViews rv = new android.widget.RemoteViews(getPackageName(),
                    android.R.layout.simple_list_item_1);
            rv.setImageViewBitmap(android.R.id.icon, src);
            rv.setTextViewText(android.R.id.text1, "x");
            rv.setOnClickPendingIntent(android.R.id.text1, android.app.PendingIntent.getBroadcast(
                    this, 0, new Intent("com.acl.svc.TICK").setPackage(getPackageName()),
                    android.app.PendingIntent.FLAG_IMMUTABLE));
            android.os.Parcel q = android.os.Parcel.obtain();
            rv.writeToParcel(q, 0);
            q.setDataPosition(0);
            android.widget.RemoteViews copy = android.widget.RemoteViews.CREATOR.createFromParcel(q);
            q.recycle();
            views = String.valueOf(copy.getLayoutId() == android.R.layout.simple_list_item_1);
        } catch (Throwable t) {
            Log.w(TAG, "RemoteViews through a Parcel", t);
            views = t.toString();
        }
        String cloned;
        try {
            android.app.PendingIntent tick = android.app.PendingIntent.getBroadcast(this, 0,
                    new Intent("com.acl.svc.TICK").setPackage(getPackageName()),
                    android.app.PendingIntent.FLAG_IMMUTABLE);
            Notification n = new Notification.Builder(this, "probe")
                    .setSmallIcon(android.R.drawable.ic_media_play)
                    .setLargeIcon(src)
                    .setContentTitle("Title")
                    .setContentText("Text")
                    .setContentIntent(tick)
                    .addAction(new Notification.Action.Builder(
                            android.graphics.drawable.Icon.createWithResource(this,
                                    android.R.drawable.ic_media_pause), "Pause", tick).build())
                    .setStyle(new Notification.MediaStyle().setShowActionsInCompactView(0))
                    .build();
            cloned = String.valueOf(n.clone().getLargeIcon() != null);
        } catch (Throwable t) {
            Log.w(TAG, "Notification.clone", t);
            cloned = t.toString();
        }
        android.content.pm.ApplicationInfo ai = getApplicationInfo();
        String sdk = ai.minSdkVersion + "/" + ai.targetSdkVersion;
        String line = "artwork shared=" + shared.getWidth() + "x" + shared.getHeight() + "/"
                + Integer.toHexString(pixel(shared)) + "/" + shared.isMutable()
                + " parcel=" + back.getWidth() + "x" + back.getHeight() + "/"
                + Integer.toHexString(pixel(back))
                + " next=" + after + " views=" + views + " notification=" + cloned + " sdk=" + sdk;
        log(line);
        expect(("artwork shared=3x2/ff336699/false parcel=3x2/ff336699 next=77 views=true"
                + " notification=true sdk=24/33")
                .equals(line), "artwork");
        next();
    }

    public static class ContentJobService extends android.app.job.JobService {
        static int runs;
        static String what = "";
        static int schedule(Context c) {
            return c.getSystemService(android.app.job.JobScheduler.class).schedule(
                    new android.app.job.JobInfo.Builder(2,
                            new ComponentName(c, ContentJobService.class))
                    .addTriggerContentUri(new android.app.job.JobInfo.TriggerContentUri(WATCHED,
                            android.app.job.JobInfo.TriggerContentUri
                                    .FLAG_NOTIFY_FOR_DESCENDANTS))
                    .setTriggerContentUpdateDelay(500).setTriggerContentMaxDelay(1000).build());
        }
        @Override public boolean onStartJob(android.app.job.JobParameters p) {
            runs++;
            final StringBuilder b = new StringBuilder();
            if (p.getTriggeredContentUris() != null) {
                for (android.net.Uri u : p.getTriggeredContentUris())
                    b.append(b.length() > 0 ? "," : "").append(u.getLastPathSegment());
                b.append(" of ").append(String.join(",", p.getTriggeredContentAuthorities()));
            }
            what = b.toString();
            schedule(this);
            return false;
        }
        @Override public boolean onStopJob(android.app.job.JobParameters p) { return false; }
    }

    public static class JobLikeService extends Service {
        @Override public IBinder onBind(Intent i) { return null; }
    }

    // Case 44: the actions it was sent, in order; "-" for none.
    public static class TickReceiver extends android.content.BroadcastReceiver {
        static final StringBuilder got = new StringBuilder();

        @Override public void onReceive(Context c, Intent i) {
            if (got.length() > 0) got.append(',');
            got.append(c == null ? "no-context" : i.getAction() == null ? "-" : i.getAction()
                    .substring(i.getAction().lastIndexOf('.') + 1));
        }
    }

    // Case 46: the boot broadcasts, which a4l sends once the first time the app runs in a
    // boot of the host (the test's data directory is new, so this run is the first).
    public static class BootReceiver extends android.content.BroadcastReceiver {
        static final StringBuilder got = new StringBuilder();

        @Override public void onReceive(Context c, Intent i) {
            if (got.length() > 0) got.append(',');
            got.append(i.getAction().substring(i.getAction().lastIndexOf('.') + 1));
        }
    }

    // Case 43: a binder of its own for each onBind, and what it was asked and told.
    public static class MultiService extends Service {
        static int binds, unbinds, destroyed;
        static String unboundData = "";

        @Override public IBinder onBind(Intent i) {
            binds++;
            return new Binder();
        }
        @Override public boolean onUnbind(Intent i) {
            unbinds++;
            unboundData += (unboundData.isEmpty() ? "" : ",") + i.getData();
            return false;
        }
        @Override public void onDestroy() { destroyed++; }
    }

    public static class LocalService extends Service {
        static int created, unbound, destroyed;

        public class LocalBinder extends Binder {
            LocalService service() { return LocalService.this; }
        }

        final LocalBinder binder = new LocalBinder();

        int add(int a, int b) { return a + b; }

        @Override public void onCreate() { created++; }
        @Override public IBinder onBind(Intent i) { return binder; }
        @Override public boolean onUnbind(Intent i) {
            unbound++;
            return false;
        }
        @Override public void onDestroy() { destroyed++; }
    }

    public static class MessengerService extends Service {
        final Messenger messenger = new Messenger(new Handler(Looper.getMainLooper()) {
            @Override public void handleMessage(Message m) {
                try {
                    m.replyTo.send(Message.obtain(null, 2, m.arg1 + 1, 0));
                } catch (RemoteException e) {
                    log("FAIL messenger reply " + e);
                }
            }
        });

        @Override public IBinder onBind(Intent i) { return messenger.getBinder(); }
    }

    public static class StartedService extends Service {
        static String ids = "", results = "";
        static int destroyed;

        @Override public int onStartCommand(Intent i, int flags, int startId) {
            boolean stopped = stopSelfResult(startId);
            ids += (ids.isEmpty() ? "" : ",") + startId;
            results += (results.isEmpty() ? "" : ",") + stopped;
            return START_NOT_STICKY;
        }
        @Override public IBinder onBind(Intent i) { return null; }
        @Override public void onDestroy() { destroyed++; }
    }

    public static class LateService extends Service {
        static int destroyed;
        final Binder binder = new Binder();

        @Override public IBinder onBind(Intent i) { return binder; }
        @Override public void onDestroy() { destroyed++; }
    }

    public static class ForegroundService extends Service {
        static boolean ran;
        static int destroyed;

        @Override public int onStartCommand(Intent i, int flags, int startId) {
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null)
                nm.createNotificationChannel(new NotificationChannel("svc", "Service",
                        NotificationManager.IMPORTANCE_LOW));
            Notification n = new Notification.Builder(this, "svc")
                    .setContentTitle("a4l service test")
                    .setSmallIcon(android.R.drawable.ic_media_play)
                    .build();
            startForeground(7, n);
            stopForeground(STOP_FOREGROUND_REMOVE);
            ran = true;
            stopSelf();
            return START_NOT_STICKY;
        }
        @Override public IBinder onBind(Intent i) { return null; }
        @Override public void onDestroy() { destroyed++; }
    }
}
