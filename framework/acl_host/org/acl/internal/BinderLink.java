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
import java.util.concurrent.atomic.AtomicLong;

/**
 * Binder between two a4l processes over one SOCK_SEQPACKET socket, in place of the kernel
 * driver (#155).
 *
 * <p>A Parcel crosses as its bytes and its object list (binder_link_jni.cpp). Binder handles
 * are per link, as the kernel's are: a process names an object by an id that the link gave
 * it, and the owner refuses any id it has not given out on that link, so a guessed number
 * reaches nothing. Id 0 is the link's root: services by name.
 *
 * <p>A call blocks its thread until the reply. A call the other side makes while it is
 * answering one of ours (a callback in the middle of our call) is run on our waiting thread,
 * as Binder runs it, so a lock that thread holds is still held. Oneway calls run in the order
 * they were sent, one at a time. When the socket closes, every call waiting on it fails with
 * DeadObjectException and each proxy's death recipients run.
 *
 * <p>One thread at a time reads the socket: whichever holds the receive slot, a looper or a
 * caller waiting for its reply. A looper that reads a call lets the slot go and runs the call
 * itself; a caller that reads its own reply returns with it. A message passes to another thread
 * only when it is for another thread: a reply or callback another caller waits for, a oneway
 * call (to keep the order), or a call that a caller reads. Each pass costs a thread wakeup,
 * and a call used to take two on each side.
 *
 * <p>A call from the other side runs with the other side's uid and pid as its calling
 * identity (Binder.getCallingUid, getCallingPid), as it would under Binder. The two sides say
 * who they are in their hellos. Both run as the same host user, so neither can check what the
 * other says; the uid tells apps apart, it does not keep one from another.
 *
 * <p>Not yet: reference counts (an object given out is kept while the link lives), a time
 * limit on calls, more than one link.
 */
public final class BinderLink {
    static final String TAG = "acl.binder";

    // Wire. Every message: u32 type, then the fields of that type, little-endian.
    private static final int VERSION = 2;
    private static final int MSG_HELLO = 1;  // u32 version, u32 uid, u32 pid
    private static final int MSG_CALL = 2;   // u64 call, u64 target, u32 code, u32 flags,
                                             // u64 thread, u64 nestedIn, parcel
    private static final int MSG_REPLY = 3;  // u64 call, u32 status, parcel
    // Reply status.
    private static final int OK = 0;
    private static final int UNKNOWN_TRANSACTION = 1;  // onTransact returned false
    private static final int NO_TARGET = 2;            // the target id was never given out
    private static final int FAILED = 3;               // the call could not be made
    // Object kinds on the wire, in a parcel's object list.
    private static final int OBJ_SENDERS = 1;    // an object of the sender's, by its id
    private static final int OBJ_RECEIVERS = 2;  // an object of the receiver's, by its id
    private static final int OBJ_FD = 3;         // the n-th descriptor sent with the message
    // Kinds from the natives.
    private static final int N_BINDER = 0, N_FD = 1;

    // Root object codes.
    static final int ROOT_LOOKUP = 1;   // string name -> binder or null
    static final int ROOT_PACKAGE = 2;  // -> string: the app's package, or null

    private static final int MAX_FDS_IN = 65;

    private static volatile BinderLink sLink;
    private static final Map<String, IBinder> sPublished = new HashMap<>();

    private final int mSock;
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

    private BinderLink(int sock) {
        mSock = sock;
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
        if (sLink != null) return;
        BinderLink link = new BinderLink(sock);
        ByteBuffer hello = message(MSG_HELLO, 12);
        hello.putInt(VERSION).putInt(android.os.Process.myUid())
                .putInt(android.os.Process.myPid());
        if (nSend(sock, array(hello), null) != 0) {
            android.util.Log.w(TAG, "link: the other side is not there");
            nClose(sock);
            return;
        }
        sLink = link;
        for (int i = 0; i < LOOPERS; i++) daemon(link::looper, "a4l-binder-" + i).start();
        android.util.Log.i(TAG, "link up on fd " + sock);
    }

    static boolean active() {
        BinderLink l = sLink;
        return l != null && !l.mDead;
    }

    /** Publishes a service by name for the other side (ServiceManager.addService). */
    static void publish(String name, IBinder binder) {
        if (name == null || binder == null) return;
        synchronized (sPublished) {
            sPublished.put(name, binder);
        }
    }

    /**
     * The package of the app on the other side when {@code uid} is its uid, else null. Asked of
     * the other side once (PackageManager.getPackagesForUid).
     */
    static String packageForUid(int uid) {
        BinderLink l = sLink;
        if (l == null || l.mDead || !l.mHello || uid != l.mPeerUid) return null;
        String known = l.mPeerPackage;
        if (known != null) return known;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            if (!l.call(0, ROOT_PACKAGE, data, reply, 0)) return null;
            String pkg = reply.readString();
            if (pkg != null) l.mPeerPackage = pkg;
            return pkg;
        } catch (android.os.RemoteException e) {
            return null;
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    /** The other side's service by name, or null (ServiceManager.getService). */
    static IBinder lookup(String name) {
        BinderLink l = sLink;
        if (l == null || l.mDead || name == null) return null;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeString(name);
            if (!l.call(0, ROOT_LOOKUP, data, reply, 0)) return null;
            return reply.readStrongBinder();
        } catch (android.os.RemoteException e) {
            return null;
        } finally {
            data.recycle();
            reply.recycle();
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
        final long nestedIn = answering != null && answering[0] == linkId() ? answering[1] : 0;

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
        if ((in.flags & IBinder.FLAG_ONEWAY) != 0) {
            mOneway.execute(() -> answer(in));
            return null;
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
                mPeerUid = uid;
                mPeerIdentity = ((long) uid << 32) | pid;
                mHello = true;
                return null;
            }
            if (!mHello) {
                closeAll(got);
                return DEAD;
            }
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
        final boolean oneway = (in.flags & IBinder.FLAG_ONEWAY) != 0;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        int status = OK;
        long[] before = sAnswering.get();
        sAnswering.set(new long[] {linkId(), in.callerThread});
        // The call runs as the other side's, as Binder runs it with the caller's identity; a
        // callback into our own call gets the same, as it comes from the other side too.
        final long identity = android.os.Binder.clearCallingIdentity();
        android.os.Binder.restoreCallingIdentity(mPeerIdentity);
        try {
            IBinder target = in.target == 0 ? null : exported(in.target);
            if (in.target != 0 && target == null) {
                closeAll(in.fds);
                status = NO_TARGET;
            } else if (!unflatten(data, in.msg, in.at, in.fds)) {
                status = FAILED;
            } else if (in.target == 0) {
                status = root(in.code, data, reply);
            } else if (in.code == IBinder.PING_TRANSACTION) {
                status = OK;
            } else {
                try {
                    if (!target.transact(in.code, data, reply, in.flags))
                        status = UNKNOWN_TRANSACTION;
                } catch (RuntimeException | android.os.RemoteException e) {
                    // As Binder.execTransact: the exception goes back in the reply.
                    if (oneway) {
                        android.util.Log.w(TAG, "oneway call " + in.code + " threw", e);
                    } else {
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
                    throw new IllegalArgumentException("a binder from another link");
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
        synchronized (mExports) {
            mExports.clear();
            mExportIds.clear();
        }
        android.util.Log.i(TAG, "link down");
        mPool.shutdown();
        mOneway.shutdown();
        // Recipients run on a thread of their own, as Binder runs them on a binder thread.
        daemon(() -> {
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
}
