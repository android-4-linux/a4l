// SPDX-License-Identifier: Apache-2.0
// Provenance: Android SDK android.location.LocationManager / ILocationManager / ILocationListener /
// Location public+@hide surface (AOSP framework-minus-apex classes.jar, Apache-2.0 — signatures
// only). Backed natively by acl::svc::location over host GeoClue2. No AOSP LocationManagerService
// code (that lives in system_server, which a4l has not), no the predecessor. AOSP's
// LocationProviderManager (Apache-2.0) was read for behaviour only: getCurrentLocation answers at
// once with a fix up to 30 s old, else waits for the next one, and answers null when its duration
// (at most 30 s) ends; a PendingIntent request gets each fix as KEY_LOCATION_CHANGED, and a flush
// is answered with KEY_FLUSH_COMPLETE. GNSS status callbacks hear the source start and stop, its
// first fix, and the satellites in view (from gpsd's SKY reports); registering one does not
// start the source.
package org.acl.internal;

import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.location.Geofence;
import android.location.GnssCapabilities;
import android.location.GnssStatus;
import android.location.IGnssNmeaListener;
import android.location.IGnssStatusListener;
import android.location.ILocationCallback;
import android.location.ILocationListener;
import android.location.ILocationManager;
import android.location.Location;
import android.location.LocationManager;
import android.location.LocationRequest;
import android.os.CancellationSignal;
import android.os.ICancellationSignal;
import android.os.IRemoteCallback;
import android.os.SystemClock;

import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executors;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.TimeUnit;

// a4l's LocationManager backing: a4l keeps the REAL android.location.LocationManager (all its API
// surface, request throttling, permission plumbing) and substitutes ONLY its Binder service — the
// ILocationManager that AOSP routes to system_server's LocationManagerService, which a4l has not
// (ADR-2 shim-at-Manager-boundary). This bridging ILocationManager captures the LocationListener
// transports the framework hands it and drives them from a4l's native location hub
// (acl::svc::location, host GeoClue2 over D-Bus). HostBootstrap.getSystemService("location")
// constructs `new LocationManager(context, newService())`.
public final class AclLocationManager {
    private AclLocationManager() {}

    // Registered transports → the provider name each requested (so a delivered Location carries the
    // provider the app asked for). ILocationListener is an in-process Stub here, so calling it
    // directly (no Binder) hands the fix to the app's LocationListener on its own executor.
    private static final Map<ILocationListener, String> sListeners = new ConcurrentHashMap<>();
    // PendingIntent requests → the provider each asked for.
    private static final Map<PendingIntent, String> sIntents = new ConcurrentHashMap<>();
    // getCurrentLocation calls waiting for a fix.
    private static final Map<ILocationCallback, Waiting> sWaiting = new ConcurrentHashMap<>();
    private static volatile Location sLast;
    // GNSS status callbacks, and what they are told on registering.
    private static final Map<IGnssStatusListener, Boolean> sGnss = new ConcurrentHashMap<>();
    private static volatile boolean sRunning;
    private static volatile boolean sFirstFixPending;
    private static volatile long sStartedAtMs;
    private static volatile GnssStatus sStatus;
    // requestGeofence fences (addProximityAlert), by the PendingIntent each one sends.
    private static final Map<PendingIntent, Fence> sFences = new ConcurrentHashMap<>();
    // NMEA callbacks. As with GNSS status, they hear the receiver while an app's location
    // request has it running; they do not start it.
    private static final Map<IGnssNmeaListener, Boolean> sNmea = new ConcurrentHashMap<>();

    // A cached fix this recent answers getCurrentLocation at once; a call waits at most this long
    // for a new one. Both are AOSP's.
    private static final long CURRENT_MAX_AGE_MS = 30_000;
    private static final long CURRENT_MAX_WAIT_MS = 30_000;
    // A new fence is checked against the last fix if it is this recent. AOSP's.
    private static final long FENCE_MAX_FIX_AGE_MS = 5 * 60 * 1000L;

    // Guards the decision to start or stop the host source, so a request that arrives while the
    // last one goes away is not left with the source stopped. Fixes are delivered without it:
    // the source's thread, which delivers them, may be joined by nStop.
    private static final Object sStartStop = new Object();
    private static ScheduledExecutorService sTimer;

    private static final class Waiting {
        final String provider;
        volatile ScheduledFuture<?> timeout;
        Waiting(String provider) { this.provider = provider; }
    }

    private static native boolean nStart();
    private static native void nStop();
    private static native void nWantNmea(boolean want);
    private static native boolean nAvailable();

    /** Whether the host has a location source: what LocationManager.isLocationEnabled answers. */
    static boolean enabled() {
        try { return nAvailable(); } catch (Throwable t) { return false; }  // natives absent
    }

    // The bridging ILocationManager for `new LocationManager(context, service)`.
    public static ILocationManager newService() {
        return (ILocationManager) Proxy.newProxyInstance(
                ILocationManager.class.getClassLoader(),
                new Class<?>[]{ILocationManager.class},
                new Handler());
    }

    private static final class Handler implements InvocationHandler {
        @Override public Object invoke(Object proxy, Method m, Object[] a) {
            check(m.getName());
            switch (m.getName()) {
                case "registerLocationListener": {
                    // (String provider, LocationRequest, ILocationListener, String pkg, String tag,
                    //  String listenerId) — capture the transport + provider, start the host source.
                    ILocationListener l = (ILocationListener) a[2];
                    String provider = provider(a[0]);
                    synchronized (sStartStop) {
                        sListeners.put(l, provider);
                        start();
                    }
                    Location last = sLast;
                    if (last != null) deliver(l, provider, last);  // prime with the last fix
                    return null;
                }
                case "unregisterLocationListener": {
                    if (a != null && a.length > 0 && a[0] instanceof ILocationListener)
                        sListeners.remove(a[0]);
                    stopIfIdle();
                    return null;
                }
                case "registerLocationPendingIntent": {
                    // (String provider, LocationRequest, PendingIntent, String pkg, String tag)
                    if (!(a[2] instanceof PendingIntent)) return null;
                    PendingIntent pi = (PendingIntent) a[2];
                    String provider = provider(a[0]);
                    synchronized (sStartStop) {
                        sIntents.put(pi, provider);
                        start();
                    }
                    Location last = sLast;
                    if (last != null) send(pi, provider, last);
                    return null;
                }
                case "unregisterLocationPendingIntent": {
                    if (a != null && a.length > 0 && a[0] instanceof PendingIntent)
                        sIntents.remove(a[0]);
                    stopIfIdle();
                    return null;
                }
                case "requestGeofence": {
                    // (Geofence, PendingIntent, String pkg, String tag)
                    if (!(a[0] instanceof Geofence) || !(a[1] instanceof PendingIntent))
                        return null;
                    PendingIntent pi = (PendingIntent) a[1];
                    Fence f = new Fence((Geofence) a[0]);
                    synchronized (sStartStop) {
                        sFences.put(pi, f);
                        start();
                    }
                    Location last = sLast;
                    if (last != null && ageMs(last) <= FENCE_MAX_FIX_AGE_MS)
                        checkFence(pi, f, last);
                    return null;
                }
                case "removeGeofence": {
                    if (a != null && a.length > 0 && a[0] instanceof PendingIntent)
                        sFences.remove(a[0]);
                    stopIfIdle();
                    return null;
                }
                case "getCurrentLocation":
                    // (String provider, LocationRequest, ILocationCallback, String pkg, String tag,
                    //  String listenerId)
                    return currentLocation(provider(a[0]), (LocationRequest) a[1],
                            (ILocationCallback) a[2]);
                case "requestListenerFlush": {
                    // (String provider, ILocationListener, int requestCode): a4l holds no batched
                    // fixes, so the flush is done as soon as it is asked for.
                    try {
                        ((ILocationListener) a[1]).onFlushComplete((Integer) a[2]);
                    } catch (Throwable t) {
                        // A dead transport: nothing to tell.
                    }
                    return null;
                }
                case "requestPendingIntentFlush":
                    // (String provider, PendingIntent, int requestCode)
                    if (a[1] instanceof PendingIntent)
                        sendIntent((PendingIntent) a[1], new Intent()
                                .putExtra(LocationManager.KEY_FLUSH_COMPLETE, (Integer) a[2]));
                    return null;
                case "getGnssCapabilities":
                    // An app reads capabilities off what this returns: none, but not null.
                    return new GnssCapabilities.Builder().build();
                case "getLastLocation":
                    synchronized (sStartStop) {
                        start();
                    }
                    return allowed(sLast);
                case "registerGnssStatusCallback": {
                    // (IGnssStatusListener, String pkg, String tag, String listenerId)
                    if (!(a[0] instanceof IGnssStatusListener)) return null;
                    IGnssStatusListener g = (IGnssStatusListener) a[0];
                    sGnss.put(g, Boolean.TRUE);
                    GnssStatus status = sStatus;
                    try {
                        if (sRunning) g.onGnssStarted();
                        if (status != null) g.onSvStatusChanged(status);
                    } catch (Throwable t) {
                        sGnss.remove(g);
                    }
                    return null;
                }
                case "unregisterGnssStatusCallback":
                    if (a != null && a.length > 0 && a[0] != null) sGnss.remove(a[0]);
                    return null;
                case "registerGnssNmeaCallback":
                    // (IGnssNmeaListener, String pkg, String tag, String listenerId)
                    if (!(a[0] instanceof IGnssNmeaListener)) return null;
                    sNmea.put((IGnssNmeaListener) a[0], Boolean.TRUE);
                    nWantNmea(true);
                    return null;
                case "unregisterGnssNmeaCallback":
                    if (a != null && a.length > 0 && a[0] != null) sNmea.remove(a[0]);
                    nWantNmea(!sNmea.isEmpty());
                    return null;
                case "isProviderEnabled":
                case "isProviderEnabledForUser":
                case "isLocationEnabledForUser":
                case "hasProvider":
                    return nAvailable();
                case "getProviders":
                case "getAllProviders":
                    return providers();
                case "getBestProvider":
                    return nAvailable() ? LocationManager.FUSED_PROVIDER : null;
                default:
                    return defaultValue(m.getReturnType());
            }
        }
    }

    // What each call needs, as in Android: the receiver itself and fences are for the exact
    // position only.
    private static void check(String call) {
        switch (call) {
            case "registerLocationListener":
            case "registerLocationPendingIntent":
            case "getCurrentLocation":
            case "getLastLocation":
                if (grid() < 0)
                    throw new SecurityException(call + " needs " + HostPermissions.COARSE
                            + " or " + HostPermissions.FINE);
                return;
            case "requestGeofence":
            case "registerGnssStatusCallback":
            case "registerGnssNmeaCallback":
                if (grid() != 0)
                    throw new SecurityException(call + " needs " + HostPermissions.FINE);
                return;
            default:
        }
    }

    // How coarse a position the app may have: the side of the squares it is told, in meters.
    // 0 is the exact position, below 0 none. The manifest counts too: the store's EXACT gives
    // an app that asks for the approximate position no more than that.
    private static double grid() {
        Context c = HostBootstrap.sAppContext;
        if (c == null) return -1;
        String pkg = c.getPackageName();
        List<String> declared =
                java.util.Arrays.asList(HostBootstrap.AppPackageManager.requestedPermissions());
        boolean fine = declared.contains(HostPermissions.FINE);
        if (!fine && !declared.contains(HostPermissions.COARSE)) return -1;
        if (fine && HostPermissions.allowed("location-exact", pkg)) return 0;
        if (HostPermissions.allowed("location-area", pkg)) return 2_000;  // Android's own
        if (HostPermissions.allowed("location-city", pkg)) return 15_000;
        return HostPermissions.allowed("location", pkg) ? 300_000 : -1;
    }

    // An approximate position holds this long, so that an app does not see when a square's edge
    // is crossed. AOSP's.
    private static final long COARSE_HOLD_MS = 10 * 60 * 1000L;
    // Not sStartStop: the source's thread comes here, and nStop may be waiting for it.
    private static final Object sCoarseLock = new Object();
    private static Location sCoarse;
    private static double sCoarseGrid;
    private static long sCoarseAtMs;

    // The fix as the app may have it: null when it may have none.
    private static Location allowed(Location fix) {
        if (fix == null) return null;
        double grid = grid();
        if (grid == 0) return fix;
        if (grid < 0) return null;
        synchronized (sCoarseLock) {
            long now = SystemClock.elapsedRealtime();
            if (sCoarse == null || sCoarseGrid != grid || now - sCoarseAtMs >= COARSE_HOLD_MS) {
                sCoarse = coarse(fix, grid);
                sCoarseGrid = grid;
                sCoarseAtMs = now;
            }
            Location l = new Location(sCoarse);
            l.setTime(fix.getTime());
            l.setElapsedRealtimeNanos(fix.getElapsedRealtimeNanos());
            return l;
        }
    }

    // The middle of the fix's square. No speed, bearing or altitude: they say more than that.
    static Location coarse(Location fix, double grid) {
        final double metersPerDegree = 111_000;
        double step = grid / metersPerDegree;
        double lat = Math.max(-90, Math.min(90,
                (Math.floor(fix.getLatitude() / step) + 0.5) * step));
        // Squares get wider in degrees toward the poles, where there is one all around.
        double lonStep = Math.min(360, step / Math.max(1e-6, Math.cos(Math.toRadians(lat))));
        double lon = (Math.floor(fix.getLongitude() / lonStep) + 0.5) * lonStep;
        Location l = new Location(fix.getProvider());
        l.setLatitude(lat);
        l.setLongitude(Math.max(-180, Math.min(180, lon)));
        l.setAccuracy((float) Math.max(grid, fix.getAccuracy()));
        return l;
    }

    private static String provider(Object p) {
        return (p instanceof String) ? (String) p : LocationManager.FUSED_PROVIDER;
    }

    // getCurrentLocation: a recent cached fix answers at once and there is nothing to cancel.
    // Otherwise the call waits for the next fix, or answers null when its duration ends, and
    // the CancellationSignal the app holds drops it.
    private static ICancellationSignal currentLocation(String provider, LocationRequest request,
                                                       ILocationCallback cb) {
        if (cb == null) return null;
        Location last = sLast;
        if (last != null && ageMs(last) <= CURRENT_MAX_AGE_MS) {
            answer(cb, provider, last);
            return null;
        }
        long waitMs = CURRENT_MAX_WAIT_MS;
        if (request != null && request.getDurationMillis() > 0)
            waitMs = Math.min(waitMs, request.getDurationMillis());
        Waiting w = new Waiting(provider);
        synchronized (sStartStop) {
            sWaiting.put(cb, w);
            start();
        }
        w.timeout = timer().schedule(() -> {
            if (sWaiting.remove(cb, w)) {
                answer(cb, provider, null);
                stopIfIdle();
            }
        }, waitMs, TimeUnit.MILLISECONDS);
        // A fix that came between the check above and the put is not missed.
        last = sLast;
        if (last != null && ageMs(last) <= CURRENT_MAX_AGE_MS && sWaiting.remove(cb, w)) {
            w.timeout.cancel(false);
            answer(cb, provider, last);
            stopIfIdle();
            return null;
        }
        ICancellationSignal transport = CancellationSignal.createTransport();
        CancellationSignal.fromTransport(transport).setOnCancelListener(() -> {
            if (sWaiting.remove(cb, w)) {
                w.timeout.cancel(false);
                stopIfIdle();
            }
        });
        return transport;
    }

    private static long ageMs(Location l) {
        return (SystemClock.elapsedRealtimeNanos() - l.getElapsedRealtimeNanos()) / 1_000_000;
    }

    private static void answer(ILocationCallback cb, String provider, Location base) {
        Location loc = null;
        base = allowed(base);
        if (base != null) {
            loc = new Location(base);
            loc.setProvider(provider);
        }
        try {
            cb.onLocation(loc);
        } catch (Throwable t) {
            // A dead transport: nothing to tell.
        }
    }

    // Stops the host source once no listener, PendingIntent, getCurrentLocation call or fence is
    // left.
    // It runs on the timer's thread, never the source's: nStop may wait for that thread to end.
    private static void stopIfIdle() {
        timer().execute(() -> {
            synchronized (sStartStop) {
                if (sListeners.isEmpty() && sIntents.isEmpty() && sWaiting.isEmpty()
                        && sFences.isEmpty()) {
                    nStop();
                    if (sRunning) {
                        sRunning = false;
                        sStatus = null;
                        for (IGnssStatusListener g : sGnss.keySet()) {
                            try {
                                g.onGnssStopped();
                            } catch (Throwable t) {
                                sGnss.remove(g);
                            }
                        }
                    }
                }
            }
        });
    }

    // Starts the host source, under sStartStop. GNSS status callbacks hear it start first: a
    // source may give its first fix before nStart returns.
    private static void start() {
        if (!sRunning && nAvailable()) {
            sRunning = true;
            sStartedAtMs = SystemClock.elapsedRealtime();
            sFirstFixPending = true;
            for (IGnssStatusListener g : sGnss.keySet()) {
                try {
                    g.onGnssStarted();
                } catch (Throwable t) {
                    sGnss.remove(g);
                }
            }
        }
        nStart();
    }

    private static synchronized ScheduledExecutorService timer() {
        if (sTimer == null) {
            sTimer = Executors.newSingleThreadScheduledExecutor(r -> {
                Thread t = new Thread(r, "acl-location");
                t.setDaemon(true);
                return t;
            });
        }
        return sTimer;
    }

    // a4l reports the standard providers as enabled when the host source is available — apps request
    // GPS/NETWORK/FUSED interchangeably and GeoClue is a fused source. PASSIVE included so passive
    // listeners also see fixes.
    private static List<String> providers() {
        if (!nAvailable()) return Collections.emptyList();
        List<String> p = new ArrayList<>(4);
        p.add(LocationManager.GPS_PROVIDER);
        p.add(LocationManager.NETWORK_PROVIDER);
        p.add(LocationManager.FUSED_PROVIDER);
        p.add(LocationManager.PASSIVE_PROVIDER);
        return p;
    }

    // Native up-call (acl::svc::location hub thread): a fix arrived. Build a Location, cache it as
    // last-known, and hand it to every registered transport tagged with the provider it asked for.
    static void onLocationChanged(double lat, double lon, double accuracy, double altitude,
                                  double speed, double bearing, long timeMs, boolean hasAltitude,
                                  boolean hasSpeed, boolean hasBearing) {
        Location base = new Location(LocationManager.FUSED_PROVIDER);
        base.setLatitude(lat);
        base.setLongitude(lon);
        base.setAccuracy((float) accuracy);
        if (hasAltitude) base.setAltitude(altitude);
        if (hasSpeed) base.setSpeed((float) speed);
        if (hasBearing) base.setBearing((float) bearing);
        base.setTime(timeMs);
        base.setElapsedRealtimeNanos(SystemClock.elapsedRealtimeNanos());
        sLast = base;
        if (sFirstFixPending) {
            sFirstFixPending = false;
            int ttff = (int) Math.min(Integer.MAX_VALUE,
                    SystemClock.elapsedRealtime() - sStartedAtMs);
            for (IGnssStatusListener g : sGnss.keySet()) {
                try {
                    g.onFirstFix(ttff);
                } catch (Throwable t) {
                    sGnss.remove(g);
                }
            }
        }
        for (Map.Entry<ILocationListener, String> e : sListeners.entrySet())
            deliver(e.getKey(), e.getValue(), base);
        for (Map.Entry<PendingIntent, String> e : sIntents.entrySet())
            send(e.getKey(), e.getValue(), base);
        for (Map.Entry<PendingIntent, Fence> e : sFences.entrySet())
            checkFence(e.getKey(), e.getValue(), base);
        boolean answered = false;
        for (Map.Entry<ILocationCallback, Waiting> e : sWaiting.entrySet()) {
            Waiting w = e.getValue();
            if (!sWaiting.remove(e.getKey(), w)) continue;  // timed out or cancelled meanwhile
            ScheduledFuture<?> timeout = w.timeout;
            if (timeout != null) timeout.cancel(false);
            answer(e.getKey(), w.provider, base);
            answered = true;
        }
        if (answered) stopIfIdle();
    }

    // Native up-call (the source's thread): the satellites in view, one array per field.
    // A carrier of 0 is not known.
    static void onSatellites(int[] constellation, int[] svid, float[] cn0, float[] elevation,
                             float[] azimuth, boolean[] used, float[] carrierHz) {
        GnssStatus.Builder b = new GnssStatus.Builder();
        for (int i = 0; i < svid.length; i++) {
            b.addSatellite(constellation[i], svid[i], cn0[i], elevation[i], azimuth[i],
                    /* hasEphemeris */ false, /* hasAlmanac */ false, used[i],
                    /* hasCarrierFrequency */ carrierHz[i] > 0f, carrierHz[i],
                    /* hasBasebandCn0DbHz */ false, 0f);
        }
        GnssStatus status = b.build();
        sStatus = status;
        for (IGnssStatusListener g : sGnss.keySet()) {
            try {
                g.onSvStatusChanged(status);
            } catch (Throwable t) {
                sGnss.remove(g);
            }
        }
    }

    // A fence and whether the last fix was inside it, as AOSP's GeofenceManager keeps them,
    // and that fix's time, so an older fix checked late cannot undo a newer one.
    private static final class Fence {
        static final int UNKNOWN = 0, INSIDE = 1, OUTSIDE = 2;
        final Geofence geofence;
        int state = UNKNOWN;
        long fixNanos = Long.MIN_VALUE;

        Fence(Geofence g) {
            geofence = g;
        }
    }

    // AOSP's rule: inside is within the larger of the radius and the fix's accuracy. Coming
    // inside sends KEY_PROXIMITY_ENTERING true; going outside sends false, only after an
    // enter. An expired fence, or one whose PendingIntent is cancelled, is removed.
    //
    // Two threads can check one fence at once: the app's, registering it against the last
    // fix, and the source's, with a new fix. A fix no newer than the fence's last is skipped,
    // and the intent is sent under the fence's lock, so the app hears the changes in the
    // order they happened. AOSP gets the same order by checking fences on one thread.
    // stopIfIdle only queues work on the timer thread, so it is safe under the lock.
    private static void checkFence(PendingIntent pi, Fence f, Location loc) {
        synchronized (f) {
            if (f.geofence.isExpired()) {
                if (sFences.remove(pi, f)) stopIfIdle();
                return;
            }
            if (grid() != 0) return;  // taken back since it was set
            long nanos = loc.getElapsedRealtimeNanos();
            if (nanos <= f.fixNanos) return;
            f.fixNanos = nanos;
            Boolean entering = null;
            float[] d = new float[1];
            Location.distanceBetween(f.geofence.getLatitude(), f.geofence.getLongitude(),
                    loc.getLatitude(), loc.getLongitude(), d);
            int old = f.state;
            if (d[0] <= Math.max(f.geofence.getRadius(), loc.getAccuracy())) {
                f.state = Fence.INSIDE;
                if (old != Fence.INSIDE) entering = Boolean.TRUE;
            } else {
                f.state = Fence.OUTSIDE;
                if (old == Fence.INSIDE) entering = Boolean.FALSE;
            }
            if (entering != null && !sendIntent(pi, new Intent()
                    .putExtra(LocationManager.KEY_PROXIMITY_ENTERING, entering.booleanValue()))) {
                if (sFences.remove(pi, f)) stopIfIdle();
            }
        }
    }

    // Native up-call (the source's thread): one NMEA sentence and when it came.
    static void onNmea(long timeMs, String sentence) {
        for (IGnssNmeaListener l : sNmea.keySet()) {
            try {
                l.onNmeaReceived(timeMs, sentence);
            } catch (Throwable t) {
                sNmea.remove(l);
            }
        }
        if (sNmea.isEmpty()) nWantNmea(false);
    }

    // A fix to a PendingIntent request, as AOSP sends it: the Location as KEY_LOCATION_CHANGED.
    private static void send(PendingIntent pi, String provider, Location base) {
        base = allowed(base);
        if (base == null) return;
        Location loc = new Location(base);
        loc.setProvider(provider);
        if (!sendIntent(pi, new Intent().putExtra(LocationManager.KEY_LOCATION_CHANGED, loc))) {
            sIntents.remove(pi);  // cancelled: stop sending to it
            stopIfIdle();
        }
    }

    // Returns false when the PendingIntent is cancelled. a4l's PendingIntent.send merges the
    // extras and broadcasts on the main thread, so this does not wait for the receiver.
    private static boolean sendIntent(PendingIntent pi, Intent extras) {
        Context ctx = HostBootstrap.sAppContext;
        if (ctx == null) return true;  // no app yet: keep the request
        try {
            pi.send(ctx, 0, extras);
            return true;
        } catch (PendingIntent.CanceledException e) {
            return false;
        } catch (RuntimeException e) {
            return true;
        }
    }

    private static void deliver(ILocationListener l, String provider, Location base) {
        base = allowed(base);
        if (base == null) return;
        try {
            Location loc = new Location(base);
            loc.setProvider(provider);
            // ILocationListener.onLocationChanged(List<Location>, IRemoteCallback) — no completion
            // callback needed (the transport skips it when null).
            List<Location> one = new ArrayList<>(1);
            one.add(loc);
            l.onLocationChanged(one, (IRemoteCallback) null);
        } catch (Throwable t) {
            // A dead/removed transport throws; drop it so we stop pushing to it.
            sListeners.remove(l);
        }
    }

    private static Object defaultValue(Class<?> t) {
        if (!t.isPrimitive()) return null;
        if (t == boolean.class) return Boolean.FALSE;
        if (t == void.class) return null;
        if (t == char.class) return (char) 0;
        return 0;  // byte/short/int/long/float/double auto-box+widen
    }
}
