// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l (#155). The call semantics kept are those android.os.IBinder
// documents (AOSP, Apache-2.0): synchronous and oneway transactions, nested calls answered on
// the waiting thread, death notification. No kernel Binder; no GPL-3.0 sources.
package org.acl.internal;

import android.os.IBinder;
import android.os.Parcel;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.ThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Binder between a4l processes over SOCK_SEQPACKET sockets, in place of the kernel driver
 * (#155). A process has a link, one socket, to each process it talks to: one it inherited
 * (ACL_BINDER_LINK_FD), or ones the app broker made (ACL_BROKER_FD; src/broker/broker.h). A
 * service is looked up in this app first, then over the inherited link, then at the broker,
 * which makes a link to the app that published the name if the two have none.
 *
 * <p>A Parcel crosses as its bytes and its object list (binder_link_jni.cpp). Binder handles
 * are per link, as the kernel's are: a process names an object by an id that the link gave
 * it, and the owner refuses any id it has not given out on that link, so a guessed number
 * reaches nothing. Id 0 is the link's root: services by name.
 *
 * <p>A call blocks its thread until the reply. A call the other side makes while it is
 * answering one of ours (a callback in the middle of our call) is run on our waiting thread,
 * as Binder runs it, so a lock that thread holds is still held. Oneway calls run in the order
 * they were sent, one at a time, and never on a waiting thread. When the socket closes, every
 * call waiting on it fails with DeadObjectException and each proxy's death recipients run.
 *
 * <p>One thread at a time reads the socket: whichever holds the receive slot, a looper or a
 * caller waiting for its reply. A looper that reads a call lets the slot go and runs the call
 * itself; a caller that reads its own reply returns with it. A message passes to another thread
 * only when it is for another thread: a reply or callback another caller waits for, a oneway
 * call (to keep the order), or a call that a caller reads. Each pass costs a thread wakeup,
 * and a call used to take two on each side.
 *
 * <p>A call from the other side runs with the other side's uid and pid as its calling
 * identity (Binder.getCallingUid, getCallingPid), as it would under Binder. On a link the
 * broker made, the broker says who the other side is: the uid it gave the other app's package
 * and the pid it read from that app's socket. On an inherited link the two sides say who they
 * are in their hellos. All run as the same host user, so the uid tells apps apart; it does not
 * keep one from another.
 *
 * <p>An object of another process is passed on to a third one only among the processes of one
 * app: this process gives it out as its own and forwards the calls, which then carry this
 * process's pid, and tells the third one when the object's process ends. Between apps it is
 * refused: the calls would carry this app's uid in place of the caller's.
 *
 * <p>Not yet: reference counts (an object given out is kept while the link lives), a time
 * limit on calls.
 */
public final class BinderLink {
    static final String TAG = "acl.binder";

    // Wire. Every message: u32 type, then the fields of that type, little-endian.
    private static final int VERSION = 3;
    private static final int MSG_HELLO = 1;  // u32 version, u32 uid, u32 pid
    private static final int MSG_CALL = 2;   // u64 call, u64 target, u32 code, u32 flags,
                                             // u64 thread, u64 nestedIn, parcel
    private static final int MSG_REPLY = 3;  // u64 call, u32 status, parcel
    private static final int MSG_GONE = 4;   // u64 id: an object of the sender's that it had
                                             // passed on, whose process has ended
    // Reply status.
    private static final int OK = 0;
    private static final int UNKNOWN_TRANSACTION = 1;  // onTransact returned false
    private static final int NO_TARGET = 2;            // the target id was never given out
    private static final int FAILED = 3;               // the call could not be made
    private static final int GONE = 4;                 // the target's own process has ended
    // Object kinds on the wire, in a parcel's object list.
    private static final int OBJ_SENDERS = 1;    // an object of the sender's, by its id
    private static final int OBJ_RECEIVERS = 2;  // an object of the receiver's, by its id
    private static final int OBJ_FD = 3;         // the n-th descriptor sent with the message
    // Kinds from the natives.
    private static final int N_BINDER = 0, N_FD = 1;

    // Root object codes.
    static final int ROOT_LOOKUP = 1;   // string name -> binder or null
    static final int ROOT_PACKAGE = 2;  // -> string: the app's package, or null
    // bindService to the other app's service (AppServices.serveBind): intent, int flags,
    // binder connection -> int status, string component.
    static final int ROOT_BIND = 3;
    static final int ROOT_UNBIND = 4;   // binder connection
    // Whether this app's manifest asks for a permission: string -> int 1 or 0.
    static final int ROOT_REQUESTS = 5;
    // startService and stopService to a Service in this process, from another process of the
    // same app or from another app (AppServices.serveStart, serveStop): intent -> int status,
    // then the component (started) or the permission not asked for.
    static final int ROOT_START_SERVICE = 6;
    static final int ROOT_STOP_SERVICE = 7;
    // startActivity to an Activity of this app, from another process of it or from another
    // app (AppServices.serveStartActivity): intent, then for a result the binder it goes to,
    // string package, string class -> int status, then for a result a binder of this process's.
    static final int ROOT_START_ACTIVITY = 8;
    // A ContentProvider of this process, for another process of the same app or for another
    // app (HostBootstrap.serveProvider): string authority -> binder (its transport) or null.
    static final int ROOT_GET_PROVIDER = 9;
    // A broadcast another process of the same app sent (HostBootstrap.serveBroadcast):
    // intent -> nothing.
    static final int ROOT_BROADCAST = 10;
    // A broadcast another app sent to this one (AppBroadcasts.serve): intent, int ordered,
    // string permission, int code, string data, bundle extras -> int receivers, then for an
    // ordered one the result: int code, string data, bundle extras.
    static final int ROOT_APP_BROADCAST = 11;
    // A call on the accounts this app keeps, from another app or another process of this one
    // (AppAccounts.serve): string IAccountManager method, its arguments -> int status, result.
    static final int ROOT_ACCOUNTS = 12;
    // This app's accounts of a type are others now (AppAccounts.othersChanged): string type ->
    // nothing.
    static final int ROOT_ACCOUNTS_CHANGED = 13;
    // This app asked for accounts of a type, and the user has not said whether it may see them
    // (AppAccounts.serveWanted): string type -> nothing.
    static final int ROOT_ACCOUNTS_WANTED = 14;

    private static final int MAX_FDS_IN = 65;
    private static final long DRAIN_MS = 2000;

    // ACL_BINDER_TRACE=1: each call a link brings in is logged, by the interface it is for
    // and its code, to see what an app's processes ask of each other, and so is what it threw:
    // the caller gets the exception without the stack it came from.
    static final boolean TRACE = "1".equals(System.getenv("ACL_BINDER_TRACE"));

    private void trace(IBinder target, int code, boolean oneway) {
        String what;
        try {
            what = target.getInterfaceDescriptor();
        } catch (android.os.RemoteException | RuntimeException e) {
            what = null;
        }
        android.util.Log.i(TAG, "call in from uid " + mPeerUid + ": "
                + (what == null || what.isEmpty() ? target.getClass().getName() : what)
                + " code " + code + (oneway ? " (oneway)" : ""));
    }

    // The link on an inherited socket (ACL_BINDER_LINK_FD), and the links the app broker made,
    // by the other app's id there (ACL_BROKER_FD). Links are taken out of sByApp as they die.
    private static volatile BinderLink sDirect;
    private static final Map<Integer, BinderLink> sByApp = new HashMap<>();
    private static volatile Broker sBroker;
    private static final Map<String, IBinder> sPublished = new HashMap<>();

    private final int mSock;
    // The other app's id at the broker, or -1 for the direct link.
    private final int mPeerApp;
    private volatile boolean mDead;
    private static final int LOOPERS = 4;
    // The receive slot (see the class comment), guarded by mRecvLock. Loopers wait on the
    // lock; a caller that wants the slot parks on its own queue and is sent SLOT.
    private final Object mRecvLock = new Object();
    private boolean mReading;
    private final java.util.ArrayDeque<Waiter> mParked = new java.util.ArrayDeque<>();
    private volatile boolean mHello;
    // The other side, from its hello: uid and pid, and its calling identity as
    // Binder.clearCallingIdentity gives one (uid << 32 | pid). Set before mHello.
    private volatile int mPeerUid = -1;
    private volatile long mPeerIdentity = -1;
    private volatile String mPeerPackage;
    private static final ThreadLocal<int[]> sFdsIn = ThreadLocal.withInitial(() -> new int[MAX_FDS_IN]);
    // Objects this side gave out, by id, and back; guarded by mExports.
    private final Map<Long, IBinder> mExports = new HashMap<>();
    private final IdentityHashMap<IBinder, Long> mExportIds = new IdentityHashMap<>();
    private long mNextExport = 1;
    // Proxies for the other side's objects, by its id; guarded by itself.
    private final Map<Long, RemoteBinder> mProxies = new HashMap<>();
    // Calls waiting for a reply, by call id; and threads waiting, by thread token.
    private final Map<Long, Waiter> mCalls = new HashMap<>();
    private final Map<Long, Waiter> mWaiting = new HashMap<>();
    private final AtomicLong mNextCall = new AtomicLong(1);
    private final ExecutorService mPool;
    private final ExecutorService mOneway;

    private static final AtomicLong sNextThread = new AtomicLong(1);
    private static final ThreadLocal<Long> sThread =
            ThreadLocal.withInitial(sNextThread::getAndIncrement);
    // The call being answered on this thread: whose, and which of the caller's threads waits.
    private static final ThreadLocal<long[]> sAnswering = new ThreadLocal<>();

    private BinderLink(int sock, int peerApp, int peerUid, int peerPid) {
        mSock = sock;
        mPeerApp = peerApp;
        if (peerApp >= 0) {
            // The broker said who the other side is; its hello is not asked.
            mPeerUid = peerUid;
            mPeerIdentity = ((long) peerUid << 32) | (peerPid & 0xffffffffL);
        }
        // For a call that a caller reads while it waits for its reply: the caller does not run
        // it, so it goes here. The loopers run every other call.
        ThreadPoolExecutor pool = new ThreadPoolExecutor(4, 4, 30, TimeUnit.SECONDS,
                new LinkedBlockingQueue<Runnable>(), r -> daemon(r, "a4l-binder-pool"));
        pool.allowCoreThreadTimeOut(true);
        mPool = pool;
        mOneway = Executors.newSingleThreadExecutor(r -> daemon(r, "a4l-binder-oneway"));
    }

    private static Thread daemon(Runnable r, String name) {
        Thread t = new Thread(r, name);
        t.setDaemon(true);
        return t;
    }

    /** Starts the link on an inherited socket (ACL_BINDER_LINK_FD). Once per process. */
    static synchronized void start(int sock) {
        if (sDirect != null) return;
        BinderLink link = new BinderLink(sock, -1, -1, -1);
        if (link.open()) sDirect = link;
    }

    /** Sends the hello and starts the loopers. False, with the socket closed, if it fails. */
    private boolean open() {
        ByteBuffer hello = message(MSG_HELLO, 12);
        hello.putInt(VERSION).putInt(android.os.Process.myUid())
                .putInt(android.os.Process.myPid());
        if (nSend(mSock, array(hello), null) != 0) {
            android.util.Log.w(TAG, "link: the other side is not there");
            mDead = true;
            nClose(mSock);
            return false;
        }
        for (int i = 0; i < LOOPERS; i++) daemon(this::looper, "a4l-binder-" + i).start();
        android.util.Log.i(TAG, "link up on fd " + mSock
                + (mPeerApp >= 0 ? " to app " + mPeerApp + " uid " + mPeerUid : ""));
        return true;
    }

    /** Starts talking to the app broker on the connection a4l registered on (ACL_BROKER_FD). */
    static synchronized void startBroker(int sock) {
        if (sBroker != null) return;
        Broker b = new Broker(sock);
        sBroker = b;
        daemon(b::readLoop, "a4l-broker").start();
        android.util.Log.i(TAG, "broker connection on fd " + sock);
    }

    /**
     * The app's processes that have registered with the broker, as {name, pid} pairs, this
     * one's among them; null with no broker, or when it does not answer.
     */
    static Object[] processes() {
        Broker b = sBroker;
        return b == null ? null : b.processes();
    }

    /** Another package, as the broker knows it from the APK it last registered with. */
    static final class Package {
        final int uid;
        final long versionCode;
        final String versionName;
        final int minSdk, targetSdk;  // 0: the manifest states none
        // The package's APK, opened read-only, for the one who asked to read and close
        // (closeApk); -1 once closed.
        int apkFd;

        Package(int uid, long versionCode, String versionName, int minSdk, int targetSdk,
                int apkFd) {
            this.uid = uid;
            this.versionCode = versionCode;
            this.versionName = versionName;
            this.minSdk = minSdk;
            this.targetSdk = targetSdk;
            this.apkFd = apkFd;
        }

        void closeApk() {
            if (apkFd >= 0) nClose(apkFd);
            apkFd = -1;
        }
    }

    /**
     * {@code pkg} as the broker knows it: null with no broker, for a package that has not
     * registered, or when the broker does not answer. The caller closes its APK (closeApk).
     */
    static Package findPackage(String pkg) {
        Broker b = sBroker;
        return b == null || pkg == null ? null : b.findPackage(pkg);
    }

    /**
     * The packages the broker says are installed: those in the package directory and those
     * with a process running. Empty with no broker, or when it does not answer.
     */
    static java.util.List<String> packages() {
        Broker b = sBroker;
        Object[] list = b == null ? null : b.packages();
        java.util.List<String> out = new java.util.ArrayList<>();
        if (list != null) for (Object name : list) out.add((String) name);
        return out;
    }

    // The broker's answers to an uninstall (src/broker/broker.h UninstallStatus).
    static final int UNINSTALLED_OK = 0, UNINSTALL_NOT_INSTALLED = 1,
            UNINSTALL_NOT_INSTALLER = 2, UNINSTALL_FAILED = 3;

    /**
     * Has the broker uninstall {@code pkg}, which this app installed: {status, the uid the
     * package had}. Null with no broker, or when it does not answer.
     */
    static int[] uninstall(String pkg) {
        Broker b = sBroker;
        return b == null || pkg == null ? null : b.uninstall(pkg);
    }

    /**
     * Tells the broker that this app installed {@code pkg}, over a version there was where
     * {@code replacing}: the other apps are told, and the package's processes, which run
     * code that is no longer the package's, are stopped. This process too, where it replaced
     * itself.
     */
    static void installed(String pkg, boolean replacing) {
        Broker b = sBroker;
        if (b != null && pkg != null) b.installed(pkg, replacing);
    }

    static boolean hasBroker() {
        return sBroker != null;
    }

    /** Tells the broker that this app has the authenticator for an account type. */
    static void ownAccountType(String type) {
        Broker b = sBroker;
        if (b == null) return;
        b.ownAccountType(type);
        b.publish(Broker.ACCOUNTS_PREFIX + type);
    }

    /** The link to {@code owner}, which keeps the accounts of {@code type}, if it runs. */
    static BinderLink accountsLink(String type, String owner) {
        final Broker b = sBroker;
        final BinderLink l = b == null ? null : b.linkFor(Broker.ACCOUNTS_PREFIX + type);
        // Any app may publish a name: only the owner's answer counts.
        return l != null && owner.equals(packageForUid(l.mPeerUid)) ? l : null;
    }

    /**
     * The account types apps have an authenticator for, and the package that has each; empty
     * with no broker, or when it does not answer.
     */
    static Map<String, String> accountTypes() {
        Broker b = sBroker;
        Object[] list = b == null ? null : b.accountTypes();
        if (list == null) return java.util.Collections.emptyMap();
        Map<String, String> out = new java.util.LinkedHashMap<>();
        for (int i = 0; i + 1 < list.length; i += 2)
            out.put((String) list[i], (String) list[i + 1]);
        return out;
    }

    /**
     * Makes the root call {@code code} with {@code text} to every app this one has a link to,
     * from a thread of its own, and leaves the answers.
     */
    static void tellAll(int code, String text) {
        List<BinderLink> to = links();
        if (to.isEmpty()) return;
        daemon(() -> {
            for (BinderLink l : to) {
                Parcel data = Parcel.obtain();
                Parcel reply = Parcel.obtain();
                try {
                    data.writeString(text);
                    l.rootCall(code, data, reply);
                } catch (android.os.RemoteException e) {
                    // That app has ended.
                } finally {
                    data.recycle();
                    reply.recycle();
                }
            }
        }, "a4l-tell-all").start();
    }

    /**
     * The link whose call this thread is answering, or null: also where the app's own code
     * has cleared the caller's identity since.
     */
    static BinderLink answering() {
        final long[] a = sAnswering.get();
        if (a == null) return null;
        for (BinderLink l : links()) if (l.linkId() == a[0]) return l;
        return null;
    }

    /** Makes the root call {@code code} with {@code text} to this app, and leaves the answer. */
    void tell(int code, String text) {
        daemon(() -> {
            final Parcel data = Parcel.obtain();
            final Parcel reply = Parcel.obtain();
            try {
                data.writeString(text);
                rootCall(code, data, reply);
            } catch (android.os.RemoteException e) {
                // That app has ended.
            } finally {
                data.recycle();
                reply.recycle();
            }
        }, "a4l-tell").start();
    }

    /** The uid of the app on the other side, or -1 before it is known. */
    int peerUid() {
        return mPeerUid;
    }

    static boolean active() {
        BinderLink l = sDirect;
        return (l != null && !l.mDead) || sBroker != null;
    }

    /** Publishes a service by name for other apps (ServiceManager.addService). */
    static void publish(String name, IBinder binder) {
        if (name == null || binder == null) return;
        synchronized (sPublished) {
            sPublished.put(name, binder);
        }
        Broker b = sBroker;
        if (b != null) b.publish(name);
    }

    /**
     * Tells the broker that this process has the ContentProvider of {@code authority} for other
     * apps. They are given it by ROOT_GET_PROVIDER, which checks the caller.
     */
    static void publishProvider(String authority) {
        Broker b = sBroker;
        if (b != null) b.publish(Broker.PROVIDER_PREFIX + authority);
    }

    /** The link to the running app that has the provider of {@code authority}, or null. */
    static BinderLink providerLink(String authority) {
        Broker b = sBroker;
        return b == null ? null : b.linkFor(Broker.PROVIDER_PREFIX + authority);
    }

    /** The live links: the direct one and the broker's. */
    private static List<BinderLink> links() {
        List<BinderLink> out = new ArrayList<>();
        BinderLink d = sDirect;
        if (d != null && !d.mDead) out.add(d);
        synchronized (sByApp) {
            for (BinderLink l : sByApp.values()) if (!l.mDead) out.add(l);
        }
        return out;
    }

    private static volatile boolean sBrokerLost;

    /**
     * Whether this process had a connection to the app broker and lost it. No other app gets
     * to it any more: one that asks for the app is given a new process.
     */
    static boolean brokerLost() {
        return sBrokerLost;
    }

    // When a link last went down, SystemClock.uptimeMillis(); 0 for never.
    private static volatile long sLastDown;

    static long lastLinkDown() {
        return sLastDown;
    }

    // When a call or a reply last crossed a link, SystemClock.uptimeMillis(); 0 for never.
    private static volatile long sLastUse;
    // The other sides' calls that run now.
    private static final AtomicInteger sAnsweringNow = new AtomicInteger();

    static long lastUse() {
        return sLastUse;
    }

    /**
     * Whether a link holds this app now: a call crosses one, or the link is the one the
     * process inherited, whose other side has no broker to start this app again. An open link
     * alone does not: it stays until one side ends, and two idle apps would keep each other.
     */
    static boolean inCall() {
        BinderLink d = sDirect;
        if (d != null && !d.mDead) return true;
        if (sAnsweringNow.get() > 0) return true;
        for (BinderLink l : links()) {
            synchronized (l.mCalls) {
                if (!l.mWaiting.isEmpty()) return true;
            }
        }
        return false;
    }

    /**
     * The package of the app on the other side of a link when {@code uid} is that app's uid,
     * else null. Asked of that app once (PackageManager.getPackagesForUid).
     */
    static String packageForUid(int uid) {
        for (BinderLink l : links()) {
            if (uid != l.mPeerUid || (l.mPeerApp < 0 && !l.mHello)) continue;
            String known = l.mPeerPackage;
            if (known != null) return known;
            Parcel data = Parcel.obtain();
            Parcel reply = Parcel.obtain();
            try {
                if (!l.call(0, ROOT_PACKAGE, data, reply, 0)) continue;
                String pkg = reply.readString();
                if (pkg == null) continue;
                l.mPeerPackage = pkg;
                return pkg;
            } catch (android.os.RemoteException e) {
                // that link died; try the others
            } finally {
                data.recycle();
                reply.recycle();
            }
        }
        return null;
    }

    /**
     * A service by name, or null (ServiceManager.getService): this app's own, else the direct
     * link's, else the app's that published it at the broker.
     */
    static IBinder lookup(String name) {
        if (name == null) return null;
        synchronized (sPublished) {
            IBinder own = sPublished.get(name);
            if (own != null) return own;
        }
        BinderLink d = sDirect;
        if (d != null && !d.mDead) {
            IBinder b = d.rootLookup(name);
            if (b != null) return b;
        }
        Broker br = sBroker;
        BinderLink l = br == null ? null : br.linkFor(name);
        return l == null ? null : l.rootLookup(name);
    }

    /**
     * The link to the running app of {@code pkg}, or null: the inherited link's, if that is
     * the package on its other side, else one the broker makes or has.
     */
    static AppLink appLink(String pkg) {
        if (pkg == null) return null;
        BinderLink d = sDirect;
        if (d != null && !d.mDead && pkg.equals(packageForUid(d.mPeerUid)))
            return new AppLink(d, null, 0, null);
        Broker br = sBroker;
        return br == null ? null : br.ask(Broker.APP_PREFIX + pkg);
    }

    /**
     * The link to another app: there at once when the app runs, or, when the app broker starts
     * it, to be waited for with {@link #await}.
     */
    static final class AppLink {
        final BinderLink link;  // null while the app starts
        private final Broker broker;
        private final long request;
        private final LinkedBlockingQueue<BinderLink[]> later;

        AppLink(BinderLink link, Broker broker, long request,
                LinkedBlockingQueue<BinderLink[]> later) {
            this.link = link;
            this.broker = broker;
            this.request = request;
            this.later = later;
        }

        boolean starting() {
            return later != null;
        }

        /** The started app's link, or null if it did not register (the broker waits 50 s). */
        BinderLink await() {
            if (later == null) return link;
            try {
                BinderLink[] got = later.poll(60, TimeUnit.SECONDS);
                return got == null || got.length == 0 ? null : got[0];
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return null;
            } finally {
                broker.forget(request);
            }
        }
    }

    /** A call to the other side's root object. False: it did not answer. */
    boolean rootCall(int code, Parcel data, Parcel reply) throws android.os.RemoteException {
        return call(0, code, data, reply, 0);
    }

    private IBinder rootLookup(String name) {
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeString(name);
            if (!call(0, ROOT_LOOKUP, data, reply, 0)) return null;
            return reply.readStrongBinder();
        } catch (android.os.RemoteException e) {
            return null;
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    // ── The app broker ─────────────────────────────────────────────────────────────────────

    /**
     * This app's connection to the app broker (src/broker/broker.h has the wire). It publishes
     * names there, and asks for the app that published one; the broker answers with a link to
     * that app, made for the two, or with the link they have. The other app is told of a new
     * link on its own connection, before the asking app is answered.
     */
    private static final class Broker {
        // Wire, after the frame word: u32 type, fields.
        static final int PUBLISH = 3, LOOKUP = 4, LOOKED_UP = 5, CONNECT = 6;
        static final int LIST_PROCESSES = 7, PROCESSES = 8;
        static final int FIND_PACKAGE = 9, PACKAGE = 10, FOUND = 0;
        static final int OWN_ACCOUNT_TYPE = 11, LIST_ACCOUNT_TYPES = 12, ACCOUNT_TYPES = 13;
        static final int LIST_PACKAGES = 14, PACKAGES = 15;
        static final int UNINSTALL = 16, UNINSTALLED = 17;
        static final int SHOW = 20;
        static final int INSTALLED = 21;
        static final int PACKAGE_CHANGED = 22;
        static final int MAX_VERSION_NAME = 1024;
        // What a PACKAGE answer of "not found" puts on its queue.
        static final Package NO_PACKAGE = new Package(0, 0, "", 0, 0, -1);
        static final int LINK_NEW = 0, LINK_EXISTING = 1, NOT_FOUND = 2, SELF = 3, STARTING = 4;
        // What a STARTING answer puts on a lookup's queue; the link comes after it.
        static final BinderLink[] STARTING_MARK = new BinderLink[0];
        // The link there was is down, which the broker does not know of yet.
        static final BinderLink[] DOWN_MARK = new BinderLink[0];
        static final int DOWN_TRIES = 50, DOWN_WAIT_MS = 20;
        static final int MAX_NAME = 255;
        static final int MAX_LINK = 4096;  // kMaxLink
        static final String APP_PREFIX = "a4l.app:";  // + package: that app (broker.h)
        static final String PROVIDER_PREFIX = "a4l.provider:";  // + authority (broker.h)
        static final String ACCOUNTS_PREFIX = "a4l.accounts:";  // + type: its running owner

        final int sock;
        final Object sendLock = new Object();
        final AtomicLong nextRequest = new AtomicLong(1);
        // Answers waited for, by request; guarded by itself.
        final Map<Long, LinkedBlockingQueue<BinderLink[]>> pending = new HashMap<>();
        // Process and account type lists waited for, by request; guarded by pending. An empty
        // array: none.
        final Map<Long, LinkedBlockingQueue<Object[]>> pendingLists = new HashMap<>();
        // Package answers waited for, by request; guarded by pending.
        final Map<Long, LinkedBlockingQueue<Package>> pendingPackages = new HashMap<>();

        Broker(int sock) {
            this.sock = sock;
        }

        void publish(String name) {
            byte[] n = name.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (n.length == 0 || n.length > MAX_NAME) return;
            ByteBuffer m = message(PUBLISH, 4 + n.length);
            m.putInt(n.length).put(n);
            send(array(m));
        }

        /** The link to the app that published {@code name}, or null; waits for a start. */
        BinderLink linkFor(String name) {
            AppLink a = ask(name);
            return a == null ? null : a.await();
        }

        /**
         * The broker's answer for {@code name}: a link, or for an app it starts, STARTING at
         * once and the link when the app registers (AppLink.await). Null: none.
         *
         * A process that ends closes its link to this one before its connection to the broker,
         * and an app may bind again in between: asked again until the broker has seen the end
         * too, and starts the process anew. For a second at most: this may be the main thread.
         */
        AppLink ask(String name) {
            for (int i = 0; i < DOWN_TRIES; i++) {
                final boolean[] again = new boolean[1];
                final AppLink a = askOnce(name, again);
                if (!again[0]) return a;
                android.os.SystemClock.sleep(DOWN_WAIT_MS);
            }
            android.util.Log.w(TAG, "broker: the link to " + name + " is down");
            return null;
        }

        private AppLink askOnce(String name, boolean[] down) {
            byte[] n = name.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (n.length == 0 || n.length > MAX_NAME) return null;
            long request = nextRequest.getAndIncrement();
            LinkedBlockingQueue<BinderLink[]> answer = new LinkedBlockingQueue<>();
            synchronized (pending) {
                pending.put(request, answer);
            }
            boolean later = false;
            try {
                ByteBuffer m = message(LOOKUP, 8 + 4 + n.length);
                m.putLong(request).putInt(n.length).put(n);
                if (!send(array(m))) return null;
                // The broker answers at once; one that does not is not waited on for long.
                BinderLink[] got = answer.poll(10, TimeUnit.SECONDS);
                if (got == null) return null;
                if (got == DOWN_MARK) {
                    down[0] = true;
                    return null;
                }
                if (got == STARTING_MARK) {
                    later = true;
                    return new AppLink(null, this, request, answer);
                }
                return got.length == 0 || got[0] == null ? null
                        : new AppLink(got[0], null, 0, null);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return null;
            } finally {
                if (!later) forget(request);
            }
        }

        void forget(long request) {
            synchronized (pending) {
                pending.remove(request);
            }
        }

        /**
         * This app's processes that have registered, as {name, pid} pairs ({String,
         * Integer}), its own among them; null when the broker does not answer.
         */
        Object[] processes() {
            return list(LIST_PROCESSES);
        }

        void ownAccountType(String type) {
            byte[] n = type.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (n.length == 0 || n.length > MAX_NAME) return;
            ByteBuffer m = message(OWN_ACCOUNT_TYPE, 4 + n.length);
            m.putInt(n.length).put(n);
            send(array(m));
        }

        /** {type, package} pairs (Strings); null when there are none or no answer. */
        Object[] accountTypes() {
            return list(LIST_ACCOUNT_TYPES);
        }

        Object[] packages() {
            return list(LIST_PACKAGES);
        }

        /** Asks the broker to uninstall: {status, uid}, or null when it does not answer. */
        int[] uninstall(String pkg) {
            byte[] n = pkg.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (n.length == 0 || n.length > MAX_NAME) return null;
            long request = nextRequest.getAndIncrement();
            LinkedBlockingQueue<Object[]> answer = new LinkedBlockingQueue<>();
            synchronized (pending) {
                pendingLists.put(request, answer);
            }
            try {
                ByteBuffer m = message(UNINSTALL, 8 + 4 + n.length);
                m.putLong(request).putInt(n.length).put(n);
                if (!send(array(m))) return null;
                // It stops the package's processes and deletes its files before it answers.
                Object[] got = answer.poll(30, TimeUnit.SECONDS);
                return got == null ? null : new int[] {(Integer) got[0], (Integer) got[1]};
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return null;
            } finally {
                synchronized (pending) {
                    pendingLists.remove(request);
                }
            }
        }

        /** Tells the broker {@code pkg} was installed, over the one that ran or new. */
        boolean installed(String pkg, boolean replacing) {
            byte[] n = pkg.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (n.length == 0 || n.length > MAX_NAME) return false;
            ByteBuffer m = message(INSTALLED, 4 + n.length + 4);
            m.putInt(n.length).put(n).putInt(replacing ? 1 : 0);
            return send(array(m));
        }

        private Object[] list(int what) {
            long request = nextRequest.getAndIncrement();
            LinkedBlockingQueue<Object[]> answer = new LinkedBlockingQueue<>();
            synchronized (pending) {
                pendingLists.put(request, answer);
            }
            try {
                ByteBuffer m = message(what, 8);
                m.putLong(request);
                if (!send(array(m))) return null;
                Object[] got = answer.poll(5, TimeUnit.SECONDS);
                return got == null || got.length == 0 ? null : got;
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return null;
            } finally {
                synchronized (pending) {
                    pendingLists.remove(request);
                }
            }
        }

        /** The broker's answer for {@code pkg}; null: not found, or no answer. */
        Package findPackage(String pkg) {
            byte[] n = pkg.getBytes(java.nio.charset.StandardCharsets.UTF_8);
            if (n.length == 0 || n.length > MAX_NAME) return null;
            long request = nextRequest.getAndIncrement();
            LinkedBlockingQueue<Package> answer = new LinkedBlockingQueue<>();
            synchronized (pending) {
                pendingPackages.put(request, answer);
            }
            try {
                ByteBuffer m = message(FIND_PACKAGE, 8 + 4 + n.length);
                m.putLong(request).putInt(n.length).put(n);
                if (!send(array(m))) return null;
                Package got = answer.poll(10, TimeUnit.SECONDS);
                return got == null || got == NO_PACKAGE ? null : got;
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return null;
            } finally {
                synchronized (pending) {
                    pendingPackages.remove(request);
                }
                // An answer that came after the wait ended: its APK is closed here.
                for (Package late; (late = answer.poll()) != null; ) late.closeApk();
            }
        }

        boolean send(byte[] msg) {
            synchronized (sendLock) {
                return sBroker == this && nSend(sock, msg, null) == 0;
            }
        }

        void readLoop() {
            int[] fds = new int[MAX_FDS_IN];
            for (;;) {
                byte[] msg = nRecv(sock, fds);
                if (msg == null) break;
                int[] got = new int[fds[0]];
                System.arraycopy(fds, 1, got, 0, got.length);
                if (!handle(msg, got)) {
                    closeAll(got);
                    android.util.Log.w(TAG, "broker: a message not understood");
                    break;
                }
            }
            // Links made already go on; no new ones are made.
            android.util.Log.i(TAG, "broker connection closed");
            synchronized (sendLock) {
                sBroker = null;
                sBrokerLost = true;
            }
            nClose(sock);
            synchronized (pending) {
                for (LinkedBlockingQueue<BinderLink[]> q : pending.values())
                    q.add(new BinderLink[] {null});
                for (LinkedBlockingQueue<Object[]> q : pendingLists.values())
                    q.add(new Object[0]);
                for (LinkedBlockingQueue<Package> q : pendingPackages.values())
                    q.add(NO_PACKAGE);
            }
        }

        /** False: the message did not parse; its descriptors are the caller's to close. */
        boolean handle(byte[] msg, int[] fds) {
            ByteBuffer b = ByteBuffer.wrap(msg).order(ByteOrder.LITTLE_ENDIAN);
            try {
                int type = b.getInt();
                if (type == CONNECT) {
                    int app = b.getInt(), uid = b.getInt(), pid = b.getInt();
                    if (b.hasRemaining() || fds.length != 1) return false;
                    adopt(fds[0], app, uid, pid);
                    return true;
                }
                if (type == SHOW) {
                    int len = b.getInt();
                    if (len < 0 || len > MAX_LINK || len != b.remaining() || fds.length != 0)
                        return false;
                    byte[] l = new byte[len];
                    b.get(l);
                    AppServices.show(new String(l, java.nio.charset.StandardCharsets.UTF_8));
                    return true;
                }
                if (type == PACKAGE_CHANGED) {
                    int change = b.getInt();
                    int len = b.getInt();
                    if (len <= 0 || len > MAX_NAME || len > b.remaining()) return false;
                    byte[] n = new byte[len];
                    b.get(n);
                    int uid = b.getInt();
                    if (b.hasRemaining() || fds.length != 0 || change < 0 || change > 2)
                        return false;
                    HostBootstrap.packageChanged(change,
                            new String(n, java.nio.charset.StandardCharsets.UTF_8), uid);
                    return true;
                }
                if (type == UNINSTALLED) {
                    long request = b.getLong();
                    int status = b.getInt();
                    int uid = b.getInt();
                    if (b.hasRemaining() || fds.length != 0) return false;
                    LinkedBlockingQueue<Object[]> q;
                    synchronized (pending) {
                        q = pendingLists.get(request);
                    }
                    if (q != null) q.add(new Object[] {status, uid});
                    return true;
                }
                if (type == PACKAGES) {
                    long request = b.getLong();
                    int count = b.getInt();
                    if (count < 0 || count > 4096 || fds.length != 0) return false;
                    Object[] list = new Object[count];
                    for (int i = 0; i < count; i++) {
                        byte[] s = bytes(b, MAX_NAME);
                        if (s == null) return false;
                        list[i] = new String(s, java.nio.charset.StandardCharsets.UTF_8);
                    }
                    if (b.hasRemaining()) return false;
                    LinkedBlockingQueue<Object[]> q;
                    synchronized (pending) {
                        q = pendingLists.get(request);
                    }
                    if (q != null) q.add(list);
                    return true;
                }
                if (type == PROCESSES || type == ACCOUNT_TYPES) {
                    long request = b.getLong();
                    int count = b.getInt();
                    if (count < 0 || count > 1024 || fds.length != 0) return false;
                    Object[] list = new Object[2 * count];
                    for (int i = 0; i < count; i++) {
                        byte[] s = bytes(b, MAX_NAME);
                        if (s == null) return false;
                        list[2 * i] = new String(s, java.nio.charset.StandardCharsets.UTF_8);
                        if (type == PROCESSES) {
                            list[2 * i + 1] = b.getInt();
                            continue;
                        }
                        byte[] of = bytes(b, MAX_NAME);
                        if (of == null) return false;
                        list[2 * i + 1] = new String(of, java.nio.charset.StandardCharsets.UTF_8);
                    }
                    if (b.hasRemaining()) return false;
                    LinkedBlockingQueue<Object[]> q;
                    synchronized (pending) {
                        q = pendingLists.get(request);
                    }
                    if (q != null) q.add(list);
                    return true;
                }
                if (type == PACKAGE) {
                    long request = b.getLong();
                    int status = b.getInt();
                    Package p = NO_PACKAGE;
                    if (status == FOUND) {
                        if (fds.length != 1) return false;
                        int uid = b.getInt();
                        long code = b.getInt() & 0xffffffffL;
                        byte[] name = bytes(b, MAX_VERSION_NAME);
                        int minSdk = b.getInt(), targetSdk = b.getInt();
                        if (name == null || b.hasRemaining()) return false;
                        p = new Package(uid, code,
                                new String(name, java.nio.charset.StandardCharsets.UTF_8),
                                minSdk, targetSdk, fds[0]);
                    } else if (status != NOT_FOUND || fds.length != 0 || b.hasRemaining()) {
                        return false;
                    }
                    LinkedBlockingQueue<Package> q;
                    synchronized (pending) {
                        q = pendingPackages.get(request);
                        // Put while the asker's entry is there, so its finally sees it.
                        if (q != null) q.add(p);
                    }
                    if (q == null) p.closeApk();
                    return true;
                }
                if (type == LOOKED_UP) {
                    long request = b.getLong();
                    int status = b.getInt(), app = b.getInt(), uid = b.getInt(),
                            pid = b.getInt();
                    if (b.hasRemaining() || fds.length != (status == LINK_NEW ? 1 : 0))
                        return false;
                    if (status == STARTING) {
                        LinkedBlockingQueue<BinderLink[]> q;
                        synchronized (pending) {
                            q = pending.get(request);
                        }
                        if (q != null) q.add(STARTING_MARK);
                        return true;
                    }
                    BinderLink link = null;
                    if (status == LINK_NEW) {
                        // Taken even when no one waits any more, so the broker's record of
                        // the pair and this side's links agree.
                        link = adopt(fds[0], app, uid, pid);
                    } else if (status == LINK_EXISTING) {
                        synchronized (sByApp) {
                            link = sByApp.get(app);
                        }
                    }
                    LinkedBlockingQueue<BinderLink[]> q;
                    synchronized (pending) {
                        q = pending.get(request);
                    }
                    final boolean down = status == LINK_EXISTING && (link == null || link.mDead);
                    if (q != null) q.add(down ? DOWN_MARK : new BinderLink[] {link});
                    return true;
                }
                // Not one this a4l knows: a newer broker's. It is passed over. To hang up here
                // left a process no other app could reach, and the broker started another.
                closeAll(fds);
                android.util.Log.w(TAG, "broker: message type " + type + " is not known here");
                return true;
            } catch (java.nio.BufferUnderflowException e) {
                return false;
            }
        }

        /** A u32 length and that many bytes, at most {@code max}; null past either bound. */
        static byte[] bytes(ByteBuffer b, int max) {
            int n = b.getInt();
            if (n < 0 || n > max || n > b.remaining()) return null;
            byte[] out = new byte[n];
            b.get(out);
            return out;
        }

        /** A link the broker made with another app: started and kept by that app's id. */
        static BinderLink adopt(int sock, int app, int uid, int pid) {
            BinderLink link = new BinderLink(sock, app, uid, pid);
            synchronized (sByApp) {
                BinderLink old = sByApp.get(app);
                if (old != null && !old.mDead)
                    android.util.Log.w(TAG, "broker: a second link to app " + app);
                sByApp.put(app, link);
            }
            if (!link.open()) {
                synchronized (sByApp) {
                    sByApp.remove(app, link);
                }
                return null;
            }
            return link;
        }
    }

    // ── Calls out ──────────────────────────────────────────────────────────────────────────

    private static final class Waiter {
        final LinkedBlockingQueue<Object> queue = new LinkedBlockingQueue<>();
    }

    private static final class Reply {
        long callId;
        int status;
        byte[] msg;
        int at;
        int[] fds;
    }

    private static final Object DEAD = new Object();
    private static final Object SLOT = new Object();  // the receive slot is free: try for it

    /** One call to the other side's object {@code target}. False: it did not take the code. */
    boolean call(long target, int code, Parcel data, Parcel reply, int flags)
            throws android.os.RemoteException {
        if (mDead) throw new android.os.DeadObjectException();
        final boolean oneway = (flags & IBinder.FLAG_ONEWAY) != 0;
        final long callId = mNextCall.getAndIncrement();
        final long me = sThread.get();
        final long[] answering = sAnswering.get();
        // A oneway call is inside no other: the waiting thread may hold locks it needs.
        final long nestedIn = !oneway && answering != null && answering[0] == linkId()
                ? answering[1] : 0;

        List<Integer> fds = new ArrayList<>();
        byte[] msg = flatten(data, fds, CALL_HEAD);
        ByteBuffer.wrap(msg).order(ByteOrder.LITTLE_ENDIAN).putInt(MSG_CALL).putLong(callId)
                .putLong(target).putInt(code).putInt(flags).putLong(me).putLong(nestedIn);

        Waiter w = null;
        if (!oneway) {
            synchronized (mCalls) {
                w = mWaiting.get(me);
                if (w == null) {
                    w = new Waiter();
                    mWaiting.put(me, w);
                }
                mCalls.put(callId, w);
            }
            // The link may have died between the first check and here; linkDied has then
            // already woken every waiter, so this one would wait for ever.
            if (mDead) {
                synchronized (mCalls) {
                    mCalls.remove(callId);
                }
                throw new android.os.DeadObjectException();
            }
        }
        try {
            if (!send(msg, toArray(fds))) {
                linkDied();
                throw new android.os.DeadObjectException();
            }
            if (oneway) return true;
            for (;;) {
                Object next = w.queue.poll();
                if (next == null) {
                    // Read the socket ourselves if no one is; else wait to be given something.
                    if (takeSlot(w)) {
                        // The holder before us may have queued our reply just before it let
                        // the slot go; then there is nothing on the socket for us.
                        next = w.queue.poll();
                        if (next != null) releaseSlot();
                        else next = readAsCaller(w);
                    } else {
                        next = takeFrom(w);
                    }
                    if (next == null || next == SLOT) continue;
                }
                if (next == SLOT) continue;
                if (next == DEAD) throw new android.os.DeadObjectException();
                if (next instanceof Incoming) {
                    // The other side calls back into us in the middle of our call.
                    answer((Incoming) next);
                    continue;
                }
                Reply r = (Reply) next;
                if (r.status != OK) closeAll(r.fds);
                if (r.status == UNKNOWN_TRANSACTION) return false;
                if (r.status == GONE) throw new android.os.DeadObjectException();
                if (r.status != OK)
                    throw new android.os.RemoteException("a4l binder: call failed (" + r.status + ")");
                if (reply != null) unflatten(reply, r.msg, r.at, r.fds);
                else closeAll(r.fds);
                return true;
            }
        } finally {
            if (w != null) {
                synchronized (mCalls) {
                    mCalls.remove(callId);
                    if (w.queue.isEmpty() && !mCalls.containsValue(w)) mWaiting.remove(me);
                }
                unpark(w);
            }
        }
    }

    private static Object takeFrom(Waiter w) {
        for (;;) {
            try {
                return w.queue.take();
            } catch (InterruptedException e) {
                // Binder calls are not interruptible; keep waiting, keep the flag.
                Thread.currentThread().interrupt();
            }
        }
    }

    private static final AtomicLong sNextLink = new AtomicLong(1);
    private final long mId = sNextLink.getAndIncrement();

    private long linkId() {
        return mId;
    }

    // ── Calls in ───────────────────────────────────────────────────────────────────────────

    private static final class Incoming {
        long callId, target, callerThread, nestedIn;
        int code, flags;
        byte[] msg;
        int at;
        int[] fds;
    }

    // ── The receive slot ───────────────────────────────────────────────────────────────────

    /** Takes the slot if it is free; else, for a caller, parks it to be sent SLOT. */
    private boolean takeSlot(Waiter parkAs) {
        synchronized (mRecvLock) {
            if (mDead) return false;
            if (!mReading) {
                mReading = true;
                return true;
            }
            if (parkAs != null && !mParked.contains(parkAs)) mParked.add(parkAs);
            return false;
        }
    }

    /**
     * Lets the slot go, and wakes a parked caller and one looper to take it: whoever is first.
     * Waking both means a token sent to a caller that has just finished is never the only one.
     * One looper is enough, as any of them will do; waking all four cost about 20 us on a Pi 4
     * each time a caller got its reply, as they woke only to wait again.
     */
    private void releaseSlot() {
        synchronized (mRecvLock) {
            mReading = false;
            Waiter w = mParked.poll();
            if (w != null) w.queue.add(SLOT);
            mRecvLock.notify();
            if (mDead) closeSocket();  // no one reads any more
        }
    }

    private void unpark(Waiter w) {
        synchronized (mRecvLock) {
            mParked.remove(w);
        }
    }

    /** A looper: holds the slot while what it reads is for others, and runs a call it reads. */
    private void looper() {
        for (;;) {
            synchronized (mRecvLock) {
                while (!mDead && mReading) {
                    try {
                        mRecvLock.wait();
                    } catch (InterruptedException ignored) {
                        // a binder thread is not interrupted; carry on
                    }
                }
                if (mDead) return;
                mReading = true;
            }
            for (;;) {
                Object m = receive();
                if (m == DEAD) {
                    linkDied();
                    releaseSlot();
                    return;
                }
                Object mine = route(m, null);
                if (mine == null) continue;
                releaseSlot();
                answer((Incoming) mine);
                break;
            }
        }
    }

    /** A caller holding the slot: reads until something is its own. */
    private Object readAsCaller(Waiter self) {
        for (;;) {
            Object m = receive();
            if (m == DEAD) {
                linkDied();
                releaseSlot();
                return DEAD;
            }
            Object mine = route(m, self);
            if (mine != null) {
                releaseSlot();
                return mine;
            }
        }
    }

    /**
     * What the slot holder does with a message. Returns it when it is the holder's to handle:
     * its own reply or a call back into it, or, for a looper ({@code self} null), a call made
     * outside any other. Anything else goes to its thread and null is returned.
     */
    private Object route(Object m, Waiter self) {
        if (m == null) return null;
        if (m instanceof Reply) {
            Reply r = (Reply) m;
            Waiter w;
            synchronized (mCalls) {
                w = mCalls.get(r.callId);
            }
            if (w == null) closeAll(r.fds);  // a reply to no call: dropped
            else if (w == self) return r;
            else w.queue.add(r);
            return null;
        }
        Incoming in = (Incoming) m;
        if ((in.flags & IBinder.FLAG_ONEWAY) != 0) {
            mOneway.execute(() -> answer(in));
            return null;
        }
        if (in.nestedIn != 0) {
            // A callback: ours is the thread waiting on the call it is made inside.
            Waiter w;
            synchronized (mCalls) {
                w = mWaiting.get(in.nestedIn);
            }
            if (w != null && w == self) return in;
            if (w != null) {
                w.queue.add(in);
                return null;
            }
        }
        if (self == null) return in;
        mPool.execute(() -> answer(in));  // a caller does not run others' calls
        return null;
    }

    /** One message, read by the slot holder. DEAD: the link is over. Null: nothing to do. */
    private Object receive() {
        int[] fds = sFdsIn.get();
        byte[] msg = mDead ? null : nRecv(mSock, fds);
        if (msg == null) {
            if (!mDead && fds[0] < 0)
                android.util.Log.w(TAG, "link: message refused, errno " + -fds[0]);
            return DEAD;
        }
        int[] got = new int[fds[0]];
        System.arraycopy(fds, 1, got, 0, got.length);
        try {
            ByteBuffer b = ByteBuffer.wrap(msg).order(ByteOrder.LITTLE_ENDIAN);
            int type = b.getInt();
            if (type == MSG_HELLO) {
                closeAll(got);
                int v = b.getInt();
                if (v != VERSION) {
                    android.util.Log.w(TAG, "link: other side speaks version " + v);
                    return DEAD;
                }
                int uid = b.getInt(), pid = b.getInt();
                if (uid < 0 || pid <= 0) {
                    android.util.Log.w(TAG, "link: other side says uid " + uid + " pid " + pid);
                    return DEAD;
                }
                // On a link the broker made, the broker said who the other side is.
                if (mPeerApp < 0) {
                    mPeerUid = uid;
                    mPeerIdentity = ((long) uid << 32) | pid;
                }
                mHello = true;
                return null;
            }
            if (!mHello) {
                closeAll(got);
                return DEAD;
            }
            if (type == MSG_CALL || type == MSG_REPLY)
                sLastUse = android.os.SystemClock.uptimeMillis();
            if (type == MSG_CALL) {
                Incoming in = new Incoming();
                in.callId = b.getLong();
                in.target = b.getLong();
                in.code = b.getInt();
                in.flags = b.getInt();
                in.callerThread = b.getLong();
                in.nestedIn = b.getLong();
                in.msg = msg;
                in.at = b.position();
                in.fds = got;
                return in;
            }
            if (type == MSG_REPLY) {
                Reply r = new Reply();
                r.callId = b.getLong();
                r.status = b.getInt();
                r.msg = msg;
                r.at = b.position();
                r.fds = got;
                return r;
            }
            if (type == MSG_GONE) {
                closeAll(got);
                final RemoteBinder r = proxy(b.getLong());
                // After the oneway calls that came before it, as at the end of a link.
                mOneway.execute(r::died);
                return null;
            }
            android.util.Log.w(TAG, "link: unknown message " + type);
        } catch (RuntimeException | OutOfMemoryError e) {
            android.util.Log.w(TAG, "link: bad message", e);
        }
        closeAll(got);
        return DEAD;
    }

    // Sends and the close take this lock, so a send never reaches a descriptor number that the
    // close has freed and something else has since been given.
    private final Object mSendLock = new Object();
    private boolean mClosed;

    private boolean send(byte[] msg, int[] fds) {
        sLastUse = android.os.SystemClock.uptimeMillis();
        synchronized (mSendLock) {
            return !mClosed && nSend(mSock, msg, fds) == 0;
        }
    }

    private void closeSocket() {
        synchronized (mSendLock) {
            if (mClosed) return;
            mClosed = true;
            nClose(mSock);
        }
    }

    private void answer(Incoming in) {
        sAnsweringNow.incrementAndGet();
        try {
            answerIt(in);
        } finally {
            sAnsweringNow.decrementAndGet();
        }
    }

    private void answerIt(Incoming in) {
        final boolean oneway = (in.flags & IBinder.FLAG_ONEWAY) != 0;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        int status = OK;
        long[] before = sAnswering.get();
        // The sender of a oneway call does not wait for it, so a call made while answering one
        // is no callback into that thread, whatever it waits for by then.
        sAnswering.set(oneway ? null : new long[] {linkId(), in.callerThread});
        // The call runs as the other side's, as Binder runs it with the caller's identity; a
        // callback into our own call gets the same, as it comes from the other side too.
        final long identity = android.os.Binder.clearCallingIdentity();
        android.os.Binder.restoreCallingIdentity(mPeerIdentity);
        nAnswering(true);
        try {
            IBinder target = in.target == 0 ? null : exported(in.target);
            if (in.target != 0 && target == null) {
                closeAll(in.fds);
                status = NO_TARGET;
            } else if (!unflatten(data, in.msg, in.at, in.fds)) {
                status = FAILED;
            } else if (in.target == 0) {
                status = root(in.code, data, reply);
            } else if (in.code == IBinder.PING_TRANSACTION && !(target instanceof RemoteBinder)) {
                status = OK;
            } else {
                try {
                    if (TRACE) trace(target, in.code, oneway);
                    if (!target.transact(in.code, data, reply, in.flags))
                        status = UNKNOWN_TRANSACTION;
                } catch (RuntimeException | android.os.RemoteException e) {
                    // As Binder.execTransact: the exception goes back in the reply.
                    if (target instanceof RemoteBinder && e instanceof android.os.RemoteException) {
                        // Passed on, and the call did not reach it or failed there.
                        status = e instanceof android.os.DeadObjectException ? GONE : FAILED;
                    } else if (oneway) {
                        android.util.Log.w(TAG, "oneway call " + in.code + " threw", e);
                    } else {
                        if (TRACE) android.util.Log.w(TAG, "call " + in.code + " threw", e);
                        reply.setDataSize(0);
                        reply.setDataPosition(0);
                        try {
                            reply.writeException((Exception) e);
                        } catch (RuntimeException notParcelable) {
                            // Parcel.writeException takes only the types it has a code for;
                            // Binder answers any other with an error, and so does this.
                            android.util.Log.w(TAG, "call " + in.code + " threw", e);
                            status = FAILED;
                        }
                    }
                }
            }
        } catch (RuntimeException e) {
            android.util.Log.w(TAG, "answering call " + in.code, e);
            status = FAILED;
        } finally {
            nAnswering(false);
            android.os.Binder.restoreCallingIdentity(identity);
            sAnswering.set(before);
        }
        try {
            if (oneway) return;
            // Every call gets a reply, or its caller waits for ever.
            List<Integer> fds = new ArrayList<>();
            byte[] msg;
            try {
                msg = status == OK ? flatten(reply, fds, REPLY_HEAD) : flattenEmpty(REPLY_HEAD);
            } catch (RuntimeException e) {
                android.util.Log.w(TAG, "reply to call " + in.code + " cannot be sent", e);
                fds.clear();
                status = FAILED;
                msg = flattenEmpty(REPLY_HEAD);
            }
            ByteBuffer.wrap(msg).order(ByteOrder.LITTLE_ENDIAN).putInt(MSG_REPLY)
                    .putLong(in.callId).putInt(status);
            if (!send(msg, toArray(fds))) linkDied();
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    private int root(int code, Parcel data, Parcel reply) {
        if (code == ROOT_BIND) return AppServices.serveBind(this, data, reply) ? OK : FAILED;
        if (code == ROOT_UNBIND) {
            AppServices.serveUnbind(data.readStrongBinder());
            return OK;
        }
        if (code == ROOT_START_SERVICE) {
            AppServices.serveStart(this, data, reply);
            return OK;
        }
        if (code == ROOT_STOP_SERVICE) {
            AppServices.serveStop(this, data, reply);
            return OK;
        }
        if (code == ROOT_BROADCAST) {
            HostBootstrap.serveBroadcast(this, data);
            return OK;
        }
        if (code == ROOT_APP_BROADCAST) {
            AppBroadcasts.serve(this, data, reply);
            return OK;
        }
        if (code == ROOT_GET_PROVIDER) {
            HostBootstrap.serveProvider(this, data, reply);
            return OK;
        }
        if (code == ROOT_START_ACTIVITY) {
            AppServices.serveStartActivity(this, data, reply);
            return OK;
        }
        if (code == ROOT_ACCOUNTS) {
            AppAccounts.serve(this, data, reply);
            return OK;
        }
        if (code == ROOT_ACCOUNTS_CHANGED) {
            AppAccounts.othersChanged(data.readString());
            return OK;
        }
        if (code == ROOT_ACCOUNTS_WANTED) {
            AppAccounts.serveWanted(this, data.readString());
            return OK;
        }
        if (code == ROOT_REQUESTS) {
            String perm = data.readString();
            boolean asked = false;
            for (String p : HostBootstrap.AppPackageManager.requestedPermissions())
                asked |= p.equals(perm);
            reply.writeInt(asked ? 1 : 0);
            return OK;
        }
        if (code == ROOT_PACKAGE) {
            HostBootstrap.AppContext app = HostBootstrap.sAppContext;
            reply.writeString(app == null ? null : app.getPackageName());
            return OK;
        }
        if (code != ROOT_LOOKUP) return UNKNOWN_TRANSACTION;
        String name = data.readString();
        IBinder b;
        synchronized (sPublished) {
            b = name == null ? null : sPublished.get(name);
        }
        reply.writeStrongBinder(b);
        return OK;
    }

    // ── Parcels ────────────────────────────────────────────────────────────────────────────

    private static java.lang.reflect.Field sNativePtr;

    private static long ptr(Parcel p) {
        try {
            if (sNativePtr == null) {
                java.lang.reflect.Field f = Parcel.class.getDeclaredField("mNativePtr");
                f.setAccessible(true);
                sNativePtr = f;
            }
            return sNativePtr.getLong(p);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("Parcel.mNativePtr", e);
        }
    }

    // Message heads, before the parcel: type and the fields of MSG_CALL / MSG_REPLY.
    private static final int CALL_HEAD = 4 + 8 + 8 + 4 + 4 + 8 + 8;
    private static final int REPLY_HEAD = 4 + 8 + 4;

    private static byte[] flattenEmpty(int head) {
        return new byte[head + 8];  // no bytes, no objects
    }

    /**
     * A message with {@code head} bytes for its head, then the parcel for the wire: u32 size,
     * bytes, u32 objects, {u32 offset, u32 kind, u64} each. The native writes it in one array
     * with the objects as it lists them; their kinds and values are turned into the link's
     * here, in place.
     */
    private byte[] flatten(Parcel p, List<Integer> fds, int head) {
        byte[] msg = nParcelFlat(ptr(p), head);
        if (msg == null) throw new IllegalArgumentException("parcel too large");
        ByteBuffer b = ByteBuffer.wrap(msg).order(ByteOrder.LITTLE_ENDIAN);
        int size = b.getInt(head);
        int at = head + 4 + size;
        int n = b.getInt(at);
        for (int i = 0; i < n; i++) {
            int e = at + 4 + i * 16;
            int kind = b.getInt(e + 4);
            long value = b.getLong(e + 8);
            if (kind == N_FD) {
                b.putInt(e + 4, OBJ_FD).putLong(e + 8, fds.size());
                fds.add((int) value);
            } else if (kind == N_BINDER) {
                IBinder obj = HostBootstrap.binderForHandle(value);
                if (obj instanceof RemoteBinder && ((RemoteBinder) obj).link == this) {
                    b.putInt(e + 4, OBJ_RECEIVERS).putLong(e + 8, ((RemoteBinder) obj).id);
                } else if (obj instanceof RemoteBinder) {
                    b.putInt(e + 4, OBJ_SENDERS).putLong(e + 8, passOn((RemoteBinder) obj));
                } else if (obj != null) {
                    b.putInt(e + 4, OBJ_SENDERS).putLong(e + 8, export(obj));
                } else {
                    throw new IllegalArgumentException("unknown binder handle " + value);
                }
            } else {
                throw new IllegalArgumentException("parcel object of type " + value);
            }
        }
        return msg;
    }

    /** Builds {@code p} from a wire parcel at {@code msg[at]}. Takes every descriptor. */
    private boolean unflatten(Parcel p, byte[] msg, int at, int[] fds) {
        boolean[] used = new boolean[fds.length];
        boolean handedOver = false;
        try {
            ByteBuffer b = ByteBuffer.wrap(msg, at, msg.length - at).order(ByteOrder.LITTLE_ENDIAN);
            int size = b.getInt();
            if (size < 0 || size > b.remaining()) return false;
            int dataAt = b.position();
            b.position(dataAt + size);
            int n = b.getInt();
            if (n < 0 || n > 1024 || n * 16 != b.remaining()) return false;
            long[] objs = new long[3 * n];
            for (int i = 0; i < n; i++) {
                objs[3 * i] = b.getInt() & 0xffffffffL;
                int kind = b.getInt();
                long value = b.getLong();
                if (kind == OBJ_FD) {
                    if (value < 0 || value >= fds.length || used[(int) value]) return false;
                    used[(int) value] = true;
                    objs[3 * i + 1] = N_FD;
                    objs[3 * i + 2] = fds[(int) value];
                } else if (kind == OBJ_SENDERS) {
                    objs[3 * i + 1] = N_BINDER;
                    objs[3 * i + 2] = HostBootstrap.binderHandle(proxy(value));
                } else if (kind == OBJ_RECEIVERS) {
                    IBinder mine = exported(value);
                    if (mine == null) return false;  // an id this link never gave out
                    objs[3 * i + 1] = N_BINDER;
                    objs[3 * i + 2] = HostBootstrap.binderHandle(mine);
                } else {
                    return false;
                }
            }
            for (boolean u : used) if (!u) return false;  // a descriptor nothing names
            // From here every descriptor is the native's: in the Parcel, or closed.
            handedOver = true;
            return nParcelFill(ptr(p), msg, dataAt, size, objs);
        } catch (RuntimeException e) {
            return false;
        } finally {
            if (!handedOver) closeAll(fds);
        }
    }

    /** The id here for an object of a third process; see the class comment. */
    private long passOn(RemoteBinder r) {
        final int me = android.os.Process.myUid();
        if (r.link.mPeerUid != me || mPeerUid != me)
            throw new IllegalArgumentException("a binder of another app's, or for one");
        final boolean known;
        final long id;
        synchronized (mExports) {
            known = mExportIds.containsKey(r);
            id = export(r);
        }
        if (!known) {
            try {
                r.linkToDeath(() -> sayGone(id), 0);
            } catch (android.os.RemoteException e) {
                sayGone(id);  // gone already: the other side gets it so
            }
        }
        return id;
    }

    private void sayGone(long id) {
        // If it cannot be sent the link is at its end, and takes every object with it.
        send(array(message(MSG_GONE, 8).putLong(id)), null);
    }

    private long export(IBinder b) {
        synchronized (mExports) {
            Long id = mExportIds.get(b);
            if (id == null) {
                id = mNextExport++;
                mExportIds.put(b, id);
                mExports.put(id, b);
            }
            return id;
        }
    }

    private IBinder exported(long id) {
        synchronized (mExports) {
            return mExports.get(id);
        }
    }

    private RemoteBinder proxy(long id) {
        if (id <= 0) throw new IllegalArgumentException("object id " + id);
        synchronized (mProxies) {
            RemoteBinder r = mProxies.get(id);
            if (r == null) {
                r = new RemoteBinder(this, id);
                mProxies.put(id, r);
            }
            return r;
        }
    }

    // ── Death ──────────────────────────────────────────────────────────────────────────────

    boolean dead() {
        return mDead;
    }

    private void linkDied() {
        List<RemoteBinder> proxies;
        synchronized (this) {
            if (mDead) return;
            sLastDown = android.os.SystemClock.uptimeMillis();
            mDead = true;
        }
        nShutdown(mSock);
        synchronized (mCalls) {
            for (Waiter w : mWaiting.values()) w.queue.add(DEAD);
        }
        synchronized (mRecvLock) {
            mRecvLock.notifyAll();  // loopers waiting for the slot end
            if (!mReading) closeSocket();  // else the holder closes it as it lets go
        }
        synchronized (mProxies) {
            proxies = new ArrayList<>(mProxies.values());
        }
        if (mPeerApp >= 0) {
            synchronized (sByApp) {
                sByApp.remove(mPeerApp, this);
            }
        }
        android.util.Log.i(TAG, "link down");
        mPool.shutdown();
        mOneway.shutdown();
        // Recipients run on a thread of their own, as Binder runs them on a binder thread. The
        // oneway calls that came before the link closed are answered first: an app can send a
        // result and end.
        daemon(() -> {
            try {
                if (!mOneway.awaitTermination(DRAIN_MS, TimeUnit.MILLISECONDS))
                    android.util.Log.w(TAG, "link: a oneway call is still running");
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            synchronized (mExports) {
                mExports.clear();
                mExportIds.clear();
            }
            for (RemoteBinder r : proxies) r.died();
        }, "a4l-binder-death").start();
    }

    // ── Helpers ────────────────────────────────────────────────────────────────────────────

    private static ByteBuffer message(int type, int bodyLength) {
        ByteBuffer b = ByteBuffer.allocate(4 + bodyLength).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(type);
        return b;
    }

    private static byte[] array(ByteBuffer b) {
        return b.array();
    }

    private static int[] toArray(List<Integer> l) {
        if (l.isEmpty()) return null;
        int[] a = new int[l.size()];
        for (int i = 0; i < a.length; i++) a[i] = l.get(i);
        return a;
    }

    private static void closeAll(int[] fds) {
        if (fds == null) return;
        for (int fd : fds) nClose(fd);
    }

    static native byte[] nParcelFlat(long parcel, int head);
    static native boolean nParcelFill(long parcel, byte[] msg, int at, int size, long[] objects);
    static native int nSend(int sock, byte[] msg, int[] fds);
    static native byte[] nRecv(int sock, int[] fdsOut);
    static native void nClose(int fd);
    static native void nShutdown(int fd);
    // This thread starts or ends answering a call: Binder.isDirectlyHandlingTransaction.
    static native void nAnswering(boolean on);
}
