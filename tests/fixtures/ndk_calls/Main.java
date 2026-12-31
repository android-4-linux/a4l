// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// Makes the pictures ndkcalls.c decodes with AImageDecoder, and runs it. The picture is
// 16x8: its left half red, its right half blue, and its right half's lower part see-through
// in the PNG. The JPEG carries an EXIF orientation that turns it upright by 90 degrees.
package com.acl.ndkcalls;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.os.Bundle;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;

public class Main extends Activity {
    static native void run(byte[] png, byte[] jpeg, String file);
    static native void draw(Bitmap b, String name, int format, int pixelBytes, byte[] first,
                            byte[] png);

    // 73 arguments, most of them on the stack. The first whose value is not its own, or -1.
    static native int many(
            int i0, int i1, int i2, int i3, int i4, int i5, int i6, int i7, int i8, int i9, int i10,
            int i11, int i12, int i13, int i14, int i15, int i16, int i17, int i18, int i19,
            int i20, int i21, int i22, int i23, int i24, int i25, int i26, int i27, int i28,
            int i29, int i30, int i31, int i32, int i33, int i34, int i35, int i36, int i37,
            int i38, int i39, long l0, long l1, long l2, long l3, long l4, long l5, long l6,
            long l7, long l8, long l9, long l10, long l11, long l12, long l13, long l14, long l15,
            long l16, long l17, long l18, long l19, float f0, float f1, float f2, float f3,
            float f4, float f5, float f6, float f7, float f8, float f9, float f10, float f11,
            byte[] last);

    // A class with a method that names a class the app does not have (Gone, left out of the
    // dex file). Its natives are to be found all the same.
    static class Odd {
        static native int answer();
        static Gone gone(Gone g) { return g; }
    }

    // Gives the thread a signal stack of its own, as a crash handler does. The thread's id.
    static native int signalStack();

    static native int signalThread(int tid);
    static native int nativeTid();

    // An app's signal handler runs on a thread that is in Java when the signal comes: one
    // that has run native code before, and one that never has.
    static int signalInJava(boolean ranNative) throws InterruptedException {
        final java.util.concurrent.atomic.AtomicInteger tid =
                new java.util.concurrent.atomic.AtomicInteger();
        final java.util.concurrent.atomic.AtomicBoolean stop =
                new java.util.concurrent.atomic.AtomicBoolean();
        final Thread t = new Thread(() -> {
            tid.set(ranNative ? nativeTid() : android.system.Os.gettid());
            while (!stop.get()) Thread.yield();
        });
        t.start();
        while (tid.get() == 0) Thread.sleep(1);
        Thread.sleep(20);
        final int wrong = signalThread(tid.get());
        stop.set(true);
        t.join();
        return wrong;
    }

    // The library has been set up once, though its JNI_OnLoad loads it again and so does this;
    // Discord's ends the app at a second time. A native is found from inside its load.
    static void loadedOnce() {
        System.loadLibrary("ndkcalls");
        final int all = Nested.loads();
        Log.i("acl", "NC: load-once " + (Nested.seen == 1 && all == 1 ? "ok"
                : "FAIL " + Nested.seen + " inside its load, " + all + " after"));
    }

    // A library a second package loads finds that package's class as it is loaded, not the app's
    // of the same name. Chromium keeps the loader of the class it finds, for all of its own.
    static void ownClasses(Activity a) {
        String said;
        try {
            final ClassLoader two = new dalvik.system.DexClassLoader(a.getPackageCodePath(), null,
                    a.getApplicationInfo().nativeLibraryDir, Activity.class.getClassLoader());
            final Class<?> twin = two.loadClass(Twin.class.getName());
            twin.getMethod("load").invoke(null);
            final Object found = twin.getMethod("found").invoke(null);
            said = found == twin ? "ok" : found == Twin.class ? "FAIL the app's" : "FAIL " + found;
        } catch (Exception | LinkageError e) {
            said = "FAIL " + e + " " + e.getCause();
        }
        Log.i("acl", "NC: own-classes " + said);
    }

    // Calls Google Drive links as it starts.
    static void traffic() {
        String said;
        try {
            said = android.net.TrafficStats.getUidTcpRxBytes(1) == -1
                    && android.net.TrafficStats.getUidUdpTxPackets(1) == -1
                    && android.net.TrafficStats.getMobileRxPackets() >= 0
                    && android.net.TrafficStats.getRxBytes("lo") >= 0 ? "ok" : "FAIL values";
        } catch (NoSuchMethodError e) {
            said = "FAIL " + e.getMessage();
        }
        Log.i("acl", "NC: traffic-stats " + said);
    }

    private static <T extends android.os.Parcelable> T sent(T t,
            android.os.Parcelable.Creator<T> creator) {
        final android.os.Parcel p = android.os.Parcel.obtain();
        t.writeToParcel(p, 0);
        final int end = p.dataPosition();
        p.setDataPosition(0);
        final T back = creator.createFromParcel(p);
        if (p.dataPosition() != end) throw new IllegalStateException(t + " read short");
        p.recycle();
        return back;
    }
    private static void need(boolean ok, String what) {
        if (!ok) throw new IllegalStateException(what);
    }

    // Public API of the network and Bluetooth classes a4l has its own of. Pandora links the
    // first two as it starts.
    @SuppressWarnings("deprecation")
    static void publicApi(android.content.Context c) {
        String said = "ok";
        try {
            need(android.net.wifi.WifiInfo.getDetailedStateOf(
                    android.net.wifi.SupplicantState.COMPLETED)
                    == android.net.NetworkInfo.DetailedState.OBTAINING_IPADDR, "detailed state");
            final android.bluetooth.BluetoothAdapter bt =
                    android.bluetooth.BluetoothAdapter.getDefaultAdapter();
            if (bt != null) {
                try {
                    bt.listenUsingRfcommWithServiceRecord("a4l", new java.util.UUID(1, 2));
                    need(false, "listens");
                } catch (java.io.IOException | SecurityException expected) {
                    // No sockets, or no permission to ask for one.
                }
            }
            final android.net.wifi.WifiManager wifi =
                    c.getSystemService(android.net.wifi.WifiManager.class);
            need(wifi.addNetwork(new android.net.wifi.WifiConfiguration()) == -1, "addNetwork");
            need(wifi.getConfiguredNetworks().isEmpty(), "configured networks");
            need(wifi.calculateSignalLevel(-30) == wifi.getMaxSignalLevel(), "signal level");
            need(android.net.wifi.ScanResult.convertFrequencyMhzToChannelIfSupported(5180) == 36,
                    "channel");
            final android.net.MacAddress mac =
                    android.net.MacAddress.fromString("02:00:5e:10:00:ff");
            need(sent(mac, android.net.MacAddress.CREATOR).toString()
                    .equals("02:00:5e:10:00:ff"), "MAC address");
            final android.net.LinkProperties lp = new android.net.LinkProperties();
            lp.setInterfaceName("test0");
            lp.setMtu(1400);
            lp.setDnsServers(java.util.Arrays.asList(
                    java.net.InetAddress.getByAddress(new byte[] {(byte) 192, 0, 2, 1})));
            final android.net.LinkProperties back =
                    sent(lp, android.net.LinkProperties.CREATOR);
            need(back.getInterfaceName().equals("test0") && back.getMtu() == 1400
                    && back.getDnsServers().equals(lp.getDnsServers()), "link properties");
            final android.net.nsd.NsdServiceInfo nsd = new android.net.nsd.NsdServiceInfo();
            nsd.setServiceName("n");
            nsd.setServiceType("_t._tcp");
            nsd.setPort(9);
            nsd.setAttribute("k", "v");
            final android.net.nsd.NsdServiceInfo found =
                    sent(nsd, android.net.nsd.NsdServiceInfo.CREATOR);
            need(found.getPort() == 9 && found.getAttributes().containsKey("k"), "service");
            for (android.net.RouteInfo r : new android.net.LinkProperties().getRoutes())
                need(r.getDestination() != null, "route");
        } catch (Throwable t) {
            said = "FAIL " + t;
        }
        Log.i("acl", "NC: public-api " + said);
    }

    static void natives() throws InterruptedException {
        for (boolean ranNative : new boolean[] {true, false}) {
            final int e = signalInJava(ranNative);
            Log.i("acl", "NC: signal-" + (ranNative ? "attached" : "unattached")
                    + (e == 0 ? " ok" : " FAIL step " + e));
        }
        final int wrong = many(
                0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
                23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 0L << 33,
                1L << 33, 2L << 33, 3L << 33, 4L << 33, 5L << 33, 6L << 33, 7L << 33, 8L << 33,
                9L << 33, 10L << 33, 11L << 33, 12L << 33, 13L << 33, 14L << 33, 15L << 33,
                16L << 33, 17L << 33, 18L << 33, 19L << 33, 0.5f, 1.5f, 2.5f, 3.5f, 4.5f, 5.5f,
                6.5f, 7.5f, 8.5f, 9.5f, 10.5f, 11.5f, new byte[7]);
        Log.i("acl", "NC: many-arguments " + (wrong == -1 ? "ok" : "FAIL argument " + wrong));
        try {
            Log.i("acl", "NC: missing-type " + (Odd.answer() == 42 ? "ok" : "FAIL"));
        } catch (UnsatisfiedLinkError e) {
            Log.i("acl", "NC: missing-type FAIL " + e);
        }
        final int[] tid = new int[1];
        final Thread t = new Thread(() -> tid[0] = signalStack());
        t.start();
        t.join();
        // The runtime is done with it only when the kernel no longer has it.
        final File task = new File("/proc/self/task/" + tid[0]);
        for (int i = 0; i < 500 && task.exists(); i++) Thread.sleep(10);
        Log.i("acl", "NC: signal-stack " + (tid[0] > 0 && !task.exists() ? "ok" : "FAIL"));
    }

    // The same answer from Java: no DRM scheme, as on a device without a plugin.
    static void drm() {
        final java.util.UUID widevine =
                new java.util.UUID(0xedef8ba979d64aceL, 0xa3c827dcd51d21edL);
        String made = "FAIL made one";
        try {
            if (android.media.MediaDrm.isCryptoSchemeSupported(widevine)) {
                made = "FAIL supported";
            } else if (!android.media.MediaDrm.getSupportedCryptoSchemes().isEmpty()) {
                made = "FAIL some scheme";
            } else {
                new android.media.MediaDrm(widevine).close();
            }
        } catch (android.media.UnsupportedSchemeException e) {
            made = "ok";
        } catch (Throwable t) {
            made = "FAIL " + t;
        }
        Log.i("acl", "NC: java-drm " + made);
    }

    // Writes to the memory through a descriptor of its own. Its size, or -1.
    static native int sharedMemory(android.os.SharedMemory m);

    static void sharedMemory() {
        String said = "ok";
        try (android.os.SharedMemory m = android.os.SharedMemory.create("nc", 100)) {
            java.nio.ByteBuffer b = m.mapReadWrite();
            int size = sharedMemory(m);
            if (size < 100) said = "FAIL size " + size;
            else if (b.get(0) != 42) said = "FAIL not the same memory";
            android.os.SharedMemory.unmap(b);
            if (m.getSize() != 100) said = "FAIL Java's size " + m.getSize();
            if (!m.setProtect(android.system.OsConstants.PROT_READ)
                    || m.setProtect(android.system.OsConstants.PROT_WRITE)) {
                said = "FAIL protection";
            }
            try {
                m.mapReadWrite();
                said = "FAIL written to when read-only";
            } catch (android.system.ErrnoException e) {
                // As it should be.
            }
            m.close();
            if (sharedMemory(m) != -1) said = "FAIL a closed one";
            if (sharedMemory(null) != -1) said = "FAIL none";
        } catch (Throwable t) {
            said = "FAIL " + t;
        }
        Log.i("acl", "NC: shared-memory " + said);
    }

    static native boolean systemLibrary();
    // 0, or the check that failed; rate[0] gets MB a second.
    static native int inflateBounds(int[] rate);

    static native boolean loseDirectory(String in);

    // As in a process that shut itself in a sandbox: what asks for the directory is refused.
    static void paths(File in) {
        String said = loseDirectory(in.getPath()) ? "ok" : "FAIL directory still there";
        try {
            new File("/x").toPath();
        } catch (Throwable t) {
            said = "FAIL " + t;
        }
        Log.i("acl", "NC: late-paths " + said);
    }

    // Native code reads and writes a Bitmap's pixels in the Bitmap's own format.
    static void draw(Bitmap.Config config, int format, byte[] first, byte[] png) {
        String name = "bitmap-" + config;
        Bitmap b = Bitmap.createBitmap(16, 8, config);
        b.eraseColor(0xFF00FF00);
        draw(b, name, format, first.length, first, png);
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 16; x++) {
                int want = config == Bitmap.Config.ALPHA_8 ? (y * 16 + x) << 24
                        : x < 8 ? Color.RED : Color.BLUE;
                if (b.getPixel(x, y) != want) {
                    Log.i("acl", "NC: " + name + " FAIL " + x + "," + y + " is "
                            + Integer.toHexString(b.getPixel(x, y)));
                    return;
                }
            }
        }
        Log.i("acl", "NC: " + name + " ok");
    }

    static byte[] picture(boolean alpha, Bitmap.CompressFormat format) {
        Bitmap b = Bitmap.createBitmap(16, 8, Bitmap.Config.ARGB_8888);
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 16; x++) {
                b.setPixel(x, y, x < 8 ? Color.RED
                        : alpha && y >= 4 ? Color.argb(128, 0, 0, 255) : Color.BLUE);
            }
        }
        b.setHasAlpha(alpha);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        b.compress(format, 100, out);
        return out.toByteArray();
    }

    // The JPEG with an EXIF segment of one entry, the orientation, after its first marker.
    static byte[] turned(byte[] jpeg, int orientation) {
        byte[] exif = {(byte) 0xFF, (byte) 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
            'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 1, 0x12, 0, 3, 0, 0, 0, 1,
            0, (byte) orientation, 0, 0, 0, 0, 0, 0};
        byte[] out = new byte[jpeg.length + exif.length];
        System.arraycopy(jpeg, 0, out, 0, 2);
        System.arraycopy(exif, 0, out, 2, exif.length);
        System.arraycopy(jpeg, 2, out, 2 + exif.length, jpeg.length - 2);
        return out;
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        try {
            byte[] png = picture(true, Bitmap.CompressFormat.PNG);
            byte[] jpeg = turned(picture(false, Bitmap.CompressFormat.JPEG), 6);
            // Seven bytes ahead of the picture: the descriptor is handed over past them.
            File f = new File(getFilesDir(), "picture");
            try (FileOutputStream out = new FileOutputStream(f)) {
                out.write(new byte[7]);
                out.write(png);
            }
            System.loadLibrary("ndkcalls");
            loadedOnce();
            ownClasses(this);
            traffic();
            publicApi(this);
            run(png, jpeg, f.getPath());
            natives();
            sharedMemory();
            Log.i("acl", "NC: system-library " + (systemLibrary() ? "ok" : "FAIL another one"));
            drm();
            // Green, in each format's bytes; the numbers are ANDROID_BITMAP_FORMAT_*.
            byte[] opaque = picture(false, Bitmap.CompressFormat.PNG);
            draw(Bitmap.Config.ARGB_8888, 1, new byte[] {0, -1, 0, -1}, opaque);
            draw(Bitmap.Config.RGB_565, 4, new byte[] {(byte) 0xE0, 7}, opaque);
            draw(Bitmap.Config.ALPHA_8, 8, new byte[] {-1}, opaque);
            paths(getFilesDir());
        } catch (Exception e) {
            Log.i("acl", "NC: start FAIL " + e);
        }
        try {
            final int[] rate = new int[1];
            final int bad = inflateBounds(rate);
            Log.i("acl", "NC: native-inflate " + (bad == 0 ? "ok " + rate[0] + " MB/s"
                    : "FAIL check " + bad));
        } catch (Throwable e) {
            Log.i("acl", "NC: native-inflate FAIL " + e);
        }
        Log.i("acl", "NC: done");
        System.exit(0);
    }
}
