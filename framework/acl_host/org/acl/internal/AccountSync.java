// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; Android SDK docs (ContentResolver's sync calls, SyncRequest,
// AbstractThreadedSyncAdapter, the <sync-adapter> element) and the interfaces ISyncAdapter,
// ISyncContext and ISyncStatusObserver as AOSP's frameworks/base declares them (Apache-2.0).
// No GPL-3.0 sources.
package org.acl.internal;

import android.accounts.Account;
import android.accounts.AccountManager;
import android.content.ComponentName;
import android.content.ContentResolver;
import android.content.Context;
import android.content.ISyncAdapter;
import android.content.ISyncAdapterUnsyncableAccountCallback;
import android.content.ISyncContext;
import android.content.ISyncStatusObserver;
import android.content.Intent;
import android.content.PeriodicSync;
import android.content.ServiceConnection;
import android.content.SyncAdapterType;
import android.content.SyncInfo;
import android.content.SyncRequest;
import android.content.SyncResult;
import android.content.SyncStatusInfo;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Process;
import java.io.File;
import java.io.FileOutputStream;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.json.JSONObject;

/**
 * The sync half of the content service: an app's sync adapters (Services with the action
 * android.content.SyncAdapter), run for an account when the app asks (ContentResolver.requestSync).
 * An app keeps its data in step with a server this way, and some wait for the first sync before
 * they show anything.
 *
 * <p>Only the app's own adapters, in the app's processes. A sync runs because the app asked, or
 * turned an authority's sync on, or once to set an adapter up for a new account. Nothing here
 * wakes the machine: periodic syncs are kept and given back, and are not run, and a sync that
 * failed is not tried again until asked for.
 *
 * <p>The settings are kept in a4l_sync.json in the app's data directory. The app's processes
 * share it, so it is read again when it has changed.
 */
final class AccountSync {
    private AccountSync() {}

    private static final String TAG = "acl.sync";
    private static final String FILE = "a4l_sync.json";
    private static final String ACTION = "android.content.SyncAdapter";
    private static final String NS = "http://schemas.android.com/apk/res/android";

    private static final class Adapter {
        final SyncAdapterType type;
        final ComponentName service;
        Adapter(SyncAdapterType type, ComponentName service) {
            this.type = type;
            this.service = service;
        }
    }

    /** One sync of one account and authority, from the bind to onFinished. */
    private static final class Run extends ISyncContext.Stub implements ServiceConnection {
        final Adapter adapter;
        final Account account;
        final Bundle extras;
        final SyncInfo info;
        ISyncAdapter service;
        boolean done;

        Run(Adapter adapter, Account account, Bundle extras) {
            this.adapter = adapter;
            this.account = account;
            this.extras = extras;
            this.info = new SyncInfo(0, account, adapter.type.authority,
                    android.os.SystemClock.elapsedRealtime());
        }

        @Override public void onServiceConnected(ComponentName name, IBinder binder) {
            sWork.execute(() -> {
                final ISyncAdapter s = ISyncAdapter.Stub.asInterface(binder);
                synchronized (sLock) {
                    if (done || service != null) return;
                    service = s;
                }
                try {
                    // The adapter says first whether it can sync the account now.
                    final ISyncAdapterUnsyncableAccountCallback answer =
                            new ISyncAdapterUnsyncableAccountCallback.Stub() {
                                @Override public void onUnsyncableAccountDone(boolean ready) {
                                    sWork.execute(() -> begin(ready));
                                }
                            };
                    asSystem(() -> s.onUnsyncableAccount(answer));
                } catch (Exception e) {
                    end(Run.this, null, e.toString());
                }
            });
        }

        private void begin(boolean ready) {
            synchronized (sLock) {
                if (done) return;
            }
            if (!ready) {
                end(this, null, "the adapter is not ready for the account");
                return;
            }
            try {
                asSystem(() -> service.startSync(this, adapter.type.authority, account, extras));
            } catch (Exception e) {
                end(this, null, e.toString());
            }
        }

        @Override public void onServiceDisconnected(ComponentName name) {
            sWork.execute(() -> end(this, null, "the adapter's process ended"));
        }

        @Override public void onNullBinding(ComponentName name) {
            sWork.execute(() -> end(this, null, "the adapter gave no binder"));
        }

        @Override public void sendHeartbeat() {}

        @Override public void onFinished(SyncResult result) {
            sWork.execute(() -> end(this, result, null));
        }
    }

    private static final Object sLock = new Object();
    // Binds, and waits for the account store: not on the thread an app asks from.
    private static final ExecutorService sWork = Executors.newSingleThreadExecutor(r -> {
        final Thread t = new Thread(r, "a4l-sync");
        t.setDaemon(true);
        return t;
    });
    private static final Map<String, Run> sRunning = new LinkedHashMap<>();
    // At most one per account and authority: asked for while one runs.
    private static final Map<String, Run> sPending = new LinkedHashMap<>();
    private static final Map<String, SyncStatusInfo> sStatus = new LinkedHashMap<>();
    private static final Map<IBinder, Object[]> sObservers = new LinkedHashMap<>();
    private static List<Adapter> sAdapters;
    // Asked by accountsChanged in this run. Used on sWork alone.
    private static final java.util.Set<String> sAsked = new java.util.HashSet<>();
    private static JSONObject sSettings = new JSONObject();
    private static long sReadTime = -1;
    private static long sReadSize = -1;

    // ── The calls ────────────────────────────────────────────────────────────────────────────

    /** Whether `m` is one of the content service's calls about syncs. */
    static boolean handles(String m) {
        return m.contains("Sync") || m.startsWith("sync") || m.equals("cancelRequest")
                || m.endsWith("StatusChangeListener");
    }

    static Object call(Method m, Object[] a) {
        switch (m.getName()) {
            case "requestSync":  // (Account, String authority, Bundle, String callingPackage)
                request((Account) a[0], (String) a[1], (Bundle) a[2]);
                return null;
            case "sync":
            case "syncAsUser": {
                final SyncRequest r = (SyncRequest) a[0];
                if (r.isPeriodic())
                    addPeriodic(r.getAccount(), r.getProvider(), r.getBundle(),
                            r.getSyncRunTime());
                else request(r.getAccount(), r.getProvider(), r.getBundle());
                return null;
            }
            case "cancelSync":
            case "cancelSyncAsUser":
                cancel((Account) a[0], (String) a[1]);
                return null;
            case "cancelRequest": {
                final SyncRequest r = (SyncRequest) a[0];
                if (r.isPeriodic()) removePeriodic(r.getAccount(), r.getProvider(), r.getBundle());
                cancel(r.getAccount(), r.getProvider());
                return null;
            }
            case "getIsSyncable":
            case "getIsSyncableAsUser":
                return syncable((Account) a[0], (String) a[1]);
            case "setIsSyncable":
            case "setIsSyncableAsUser":
                set((Account) a[0], (String) a[1], "syncable", Integer.signum((Integer) a[2]));
                tell(ContentResolver.SYNC_OBSERVER_TYPE_SETTINGS);
                return null;
            case "getSyncAutomatically":
            case "getSyncAutomaticallyAsUser":
                return automatic((Account) a[0], (String) a[1]);
            case "setSyncAutomatically":
            case "setSyncAutomaticallyAsUser": {
                final Account who = (Account) a[0];
                final String authority = (String) a[1];
                final boolean on = (Boolean) a[2];
                if (automatic(who, authority) == on) return null;
                set(who, authority, "automatic", on);
                tell(ContentResolver.SYNC_OBSERVER_TYPE_SETTINGS);
                // Turning it on syncs once, as the SDK has it.
                if (on) request(who, authority, new Bundle());
                return null;
            }
            case "getMasterSyncAutomatically":
            case "getMasterSyncAutomaticallyAsUser":
                return master();
            case "setMasterSyncAutomatically":
            case "setMasterSyncAutomaticallyAsUser":
                change(o -> o.put("master", (boolean) (Boolean) a[0]));
                tell(ContentResolver.SYNC_OBSERVER_TYPE_SETTINGS);
                return null;
            case "addPeriodicSync":
                addPeriodic((Account) a[0], (String) a[1], (Bundle) a[2], (Long) a[3]);
                return null;
            case "removePeriodicSync":
                removePeriodic((Account) a[0], (String) a[1], (Bundle) a[2]);
                return null;
            case "getPeriodicSyncs":
                return periodic((Account) a[0], (String) a[1]);
            case "getCurrentSyncs":
            case "getCurrentSyncsAsUser": {
                final List<SyncInfo> all = new ArrayList<>();
                synchronized (sLock) {
                    for (Run r : sRunning.values()) all.add(new SyncInfo(r.info));
                }
                return all;
            }
            case "getSyncAdapterTypes":
            case "getSyncAdapterTypesAsUser": {
                final List<SyncAdapterType> all = new ArrayList<>();
                for (Adapter d : adapters()) all.add(d.type);
                return all.toArray(new SyncAdapterType[0]);
            }
            case "getSyncAdapterPackagesForAuthorityAsUser": {
                for (Adapter d : adapters())
                    if (d.type.authority.equals(a[0]))
                        return new String[] {d.service.getPackageName()};
                return new String[0];
            }
            case "getSyncAdapterPackageAsUser": {
                final Adapter d = adapter((String) a[0], (String) a[1]);
                return d == null ? null : d.service.getPackageName();
            }
            case "isSyncActive":
                synchronized (sLock) {
                    return sRunning.containsKey(key((Account) a[0], (String) a[1]));
                }
            case "isSyncPending":
            case "isSyncPendingAsUser":
                synchronized (sLock) {
                    return sPending.containsKey(key((Account) a[0], (String) a[1]));
                }
            case "getSyncStatus":
            case "getSyncStatusAsUser":
                synchronized (sLock) {
                    final SyncStatusInfo s = sStatus.get(key((Account) a[0], (String) a[1]));
                    return s == null ? null : new SyncStatusInfo(s);
                }
            case "addStatusChangeListener":
                synchronized (sLock) {
                    sObservers.put(((ISyncStatusObserver) a[1]).asBinder(),
                            new Object[] {a[0], a[1]});
                }
                return null;
            case "removeStatusChangeListener":
                synchronized (sLock) {
                    sObservers.remove(((ISyncStatusObserver) a[0]).asBinder());
                }
                return null;
            default:
                return HostBootstrap.defaultValue(m.getReturnType());
        }
    }

    // ── Running a sync ───────────────────────────────────────────────────────────────────────

    /** A sync of `authority` for `account`; null for either is every one the app has. */
    private static void request(Account account, String authority, Bundle asked) {
        final Bundle extras = asked == null ? new Bundle() : new Bundle(asked);
        sWork.execute(() -> {
            for (Adapter d : adapters()) {
                if (authority != null && !authority.equals(d.type.authority)) continue;
                if (account != null && !account.type.equals(d.type.accountType)) continue;
                for (Account who : accounts(d.type.accountType)) {
                    if (account == null || account.equals(who)) requestOne(d, who, extras);
                }
            }
        });
    }

    private interface Call {
        void run() throws android.os.RemoteException;
    }

    /** As the caller the framework's adapter answers to: it drops a call that is another's. */
    private static void asSystem(Call call) throws android.os.RemoteException {
        final long identity = Binder.clearCallingIdentity();
        Binder.restoreCallingIdentity(
                (long) Process.SYSTEM_UID << 32 | Process.myPid());
        try {
            call.run();
        } finally {
            Binder.restoreCallingIdentity(identity);
        }
    }

    /**
     * The app has started, or its accounts are others now: an adapter that has not said whether
     * it can sync an account is asked once to set itself up for it, as Android does. From the
     * app's main process alone.
     */
    static void accountsChanged() {
        final Context c = HostBootstrap.sAppContext;
        if (c == null || !HostBootstrap.processName(c.getPackageName())
                .equals(c.getPackageName())) return;
        sWork.execute(() -> {
            for (Adapter d : adapters()) {
                for (Account who : accounts(d.type.accountType)) {
                    if (syncable(who, d.type.authority) >= 0
                            || !sAsked.add(key(who, d.type.authority))) continue;
                    final Bundle first = new Bundle();
                    first.putBoolean(ContentResolver.SYNC_EXTRAS_INITIALIZE, true);
                    first.putBoolean(ContentResolver.SYNC_EXTRAS_IGNORE_SETTINGS, true);
                    requestOne(d, who, first);
                }
            }
        });
    }

    private static void requestOne(Adapter d, Account who, Bundle extras) {
        final String authority = d.type.authority;
        final boolean manual = extras.getBoolean(ContentResolver.SYNC_EXTRAS_MANUAL)
                || extras.getBoolean(ContentResolver.SYNC_EXTRAS_IGNORE_SETTINGS);
        int syncable = syncable(who, authority);
        if (syncable < 0 && d.type.isAlwaysSyncable()) {
            set(who, authority, "syncable", 1);
            syncable = 1;
            if (extras.getBoolean(ContentResolver.SYNC_EXTRAS_INITIALIZE)) return;
        }
        if (syncable == 0) return;
        if (!manual && !(master() && automatic(who, authority))) return;
        if (syncable < 0 && !extras.getBoolean(ContentResolver.SYNC_EXTRAS_INITIALIZE)) {
            // Not yet known to be syncable: the adapter is asked to set itself up first.
            final Bundle first = new Bundle();
            first.putBoolean(ContentResolver.SYNC_EXTRAS_INITIALIZE, true);
            start(new Run(d, who, first));
        }
        start(new Run(d, who, extras));
    }

    private static void start(Run run) {
        final String key = key(run.account, run.adapter.type.authority);
        synchronized (sLock) {
            if (sRunning.containsKey(key)) {
                sPending.put(key, run);
                run = null;
            } else {
                sRunning.put(key, run);
            }
        }
        if (run == null) {
            tell(ContentResolver.SYNC_OBSERVER_TYPE_PENDING);
            return;
        }
        tell(ContentResolver.SYNC_OBSERVER_TYPE_ACTIVE);
        android.util.Log.i(TAG, "sync of " + run.adapter.type.authority + " started");
        final Context c = HostBootstrap.sAppContext;
        boolean bound = false;
        String why = "the adapter's service does not bind";
        try {
            bound = c.bindService(new Intent(ACTION).setComponent(run.adapter.service), run,
                    Context.BIND_AUTO_CREATE);
        } catch (RuntimeException e) {
            why = e.toString();
        }
        if (!bound) end(run, null, why);
    }

    private static void end(Run run, SyncResult result, String why) {
        final String key = key(run.account, run.adapter.type.authority);
        final Run next;
        synchronized (sLock) {
            if (run.done) return;
            run.done = true;
            sRunning.remove(key);
            next = sPending.remove(key);
            SyncStatusInfo s = sStatus.get(key);
            if (s == null) sStatus.put(key, s = new SyncStatusInfo(0));
            final long now = System.currentTimeMillis();
            if (why == null && (result == null || !result.hasError())) {
                s.lastSuccessTime = now;
                s.lastFailureTime = 0;
                s.lastFailureMesg = null;
            } else {
                s.lastFailureTime = now;
                s.lastFailureMesg = String.valueOf(ContentResolver.SYNC_ERROR_INTERNAL);
            }
        }
        try {
            HostBootstrap.sAppContext.unbindService(run);
        } catch (RuntimeException e) {
            // It never bound.
        }
        // The result's counts, and nothing of the account's.
        android.util.Log.i(TAG, "sync of " + run.adapter.type.authority + " ended: "
                + (why != null ? why : result == null || !result.hasError() ? "ok"
                        : (result.hasHardError() ? "error" : "to be tried again")));
        tell(ContentResolver.SYNC_OBSERVER_TYPE_ACTIVE
                | ContentResolver.SYNC_OBSERVER_TYPE_STATUS
                | (next != null ? ContentResolver.SYNC_OBSERVER_TYPE_PENDING : 0));
        if (next != null && syncable(next.account, next.adapter.type.authority) != 0) start(next);
    }

    private static void cancel(Account account, String authority) {
        sWork.execute(() -> {
            final List<Run> found = new ArrayList<>();
            synchronized (sLock) {
                sPending.values().removeIf(r -> matches(r, account, authority));
                for (Run r : sRunning.values()) if (matches(r, account, authority)) found.add(r);
            }
            for (Run r : found) {
                final ISyncAdapter s;
                synchronized (sLock) {
                    s = r.service;
                }
                try {
                    if (s != null) asSystem(() -> s.cancelSync(r));
                } catch (Exception e) {
                    android.util.Log.w(TAG, "cancelSync: " + e);
                }
                end(r, null, "cancelled");
            }
        });
    }

    private static boolean matches(Run r, Account account, String authority) {
        return (account == null || account.equals(r.account))
                && (authority == null || authority.equals(r.adapter.type.authority));
    }

    private static void tell(int what) {
        final List<ISyncStatusObserver> to = new ArrayList<>();
        synchronized (sLock) {
            for (Object[] o : sObservers.values())
                if (((Integer) o[0] & what) != 0) to.add((ISyncStatusObserver) o[1]);
        }
        for (ISyncStatusObserver o : to) {
            try {
                o.onStatusChanged(what);
            } catch (Exception e) {
                android.util.Log.w(TAG, "a status observer: " + e);
            }
        }
    }

    // ── The app's adapters and accounts ──────────────────────────────────────────────────────

    private static Account[] accounts(String type) {
        try {
            return AccountManager.get(HostBootstrap.sAppContext).getAccountsByType(type);
        } catch (RuntimeException e) {
            android.util.Log.w(TAG, "the accounts: " + e);
            return new Account[0];
        }
    }

    private static Adapter adapter(String accountType, String authority) {
        for (Adapter d : adapters())
            if (d.type.accountType.equals(accountType) && d.type.authority.equals(authority))
                return d;
        return null;
    }

    private static List<Adapter> adapters() {
        final Context c = HostBootstrap.sAppContext;
        synchronized (sLock) {
            if (sAdapters != null) return sAdapters;
        }
        final List<Adapter> found = new ArrayList<>();
        if (c == null) return found;
        final List<String> names = new ArrayList<>();
        synchronized (HostBootstrap.sServiceActions) {
            for (Map.Entry<String, List<String>> e : HostBootstrap.sServiceActions.entrySet())
                if (e.getValue().contains(ACTION)) names.add(e.getKey());
        }
        for (String name : names) {
            final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
            final Bundle meta = HostBootstrap.sServiceMeta.get(name);
            final int xml = meta == null ? 0 : meta.getInt(ACTION);
            if (d == null || !d.enabled() || xml == 0) continue;
            final SyncAdapterType t = describe(c, xml);
            if (t != null) found.add(new Adapter(t, new ComponentName(c.getPackageName(), name)));
        }
        synchronized (sLock) {
            // Kept only once the manifest has been read; until then there are no Services.
            if (HostBootstrap.sManifestRead) sAdapters = found;
        }
        return found;
    }

    private static SyncAdapterType describe(Context c, int resource) {
        final android.content.res.Resources res = c.getResources();
        try (android.content.res.XmlResourceParser x = res.getXml(resource)) {
            for (int ev = x.getEventType(); ev != x.END_DOCUMENT; ev = x.next()) {
                if (ev != x.START_TAG) continue;
                if (!"sync-adapter".equals(x.getName())) break;
                final String authority = text(res, x, "contentAuthority");
                final String type = text(res, x, "accountType");
                if (authority == null || type == null) break;
                return new SyncAdapterType(authority, type,
                        x.getAttributeBooleanValue(NS, "userVisible", true),
                        x.getAttributeBooleanValue(NS, "supportsUploading", true),
                        x.getAttributeBooleanValue(NS, "isAlwaysSyncable", false),
                        x.getAttributeBooleanValue(NS, "allowParallelSyncs", false),
                        text(res, x, "settingsActivity"), c.getPackageName());
            }
            android.util.Log.w(TAG, "no sync adapter in " + res.getResourceName(resource));
        } catch (Exception e) {
            android.util.Log.w(TAG, "a sync adapter's description: " + e);
        }
        return null;
    }

    private static String text(android.content.res.Resources res,
            android.content.res.XmlResourceParser x, String name) {
        final int id = x.getAttributeResourceValue(NS, name, 0);
        final String s = id != 0 ? res.getString(id) : x.getAttributeValue(NS, name);
        return s == null || s.isEmpty() ? null : s;
    }

    // ── The settings ─────────────────────────────────────────────────────────────────────────

    private interface Edit {
        void apply(JSONObject all) throws Exception;
    }

    private static String key(Account a, String authority) {
        return a == null ? "" : a.type + "\n" + a.name + "\n" + authority;
    }

    private static boolean master() {
        synchronized (sLock) {
            return read().optBoolean("master", true);
        }
    }

    /** More than 0: syncable; 0: not; less: not known yet. */
    private static int syncable(Account a, String authority) {
        final JSONObject o = entry(a, authority);
        if (o != null && o.has("syncable")) return o.optInt("syncable");
        return -1;
    }

    private static boolean automatic(Account a, String authority) {
        final JSONObject o = entry(a, authority);
        return o != null && o.optBoolean("automatic");
    }

    private static JSONObject entry(Account a, String authority) {
        synchronized (sLock) {
            return read().optJSONObject(key(a, authority));
        }
    }

    private static void set(Account a, String authority, String what, Object value) {
        if (a == null || authority == null) return;
        change(all -> {
            final String k = key(a, authority);
            JSONObject o = all.optJSONObject(k);
            if (o == null) all.put(k, o = new JSONObject());
            o.put(what, value);
        });
    }

    private static List<PeriodicSync> periodic(Account a, String authority) {
        final List<PeriodicSync> all = new ArrayList<>();
        final JSONObject o = entry(a, authority);
        final long every = o == null ? 0 : o.optLong("period");
        // One per account and authority, without its extras: it is only told, never run.
        if (every > 0) all.add(new PeriodicSync(a, authority, new Bundle(), every));
        return all;
    }

    private static void addPeriodic(Account a, String authority, Bundle extras, long seconds) {
        set(a, authority, "period", Math.max(0, seconds));
        tell(ContentResolver.SYNC_OBSERVER_TYPE_SETTINGS);
    }

    private static void removePeriodic(Account a, String authority, Bundle extras) {
        set(a, authority, "period", 0L);
        tell(ContentResolver.SYNC_OBSERVER_TYPE_SETTINGS);
    }

    private static File file() {
        final Context c = HostBootstrap.sAppContext;
        return c == null ? null : new File(c.getDataDir(), FILE);
    }

    // Called with sLock held.
    private static JSONObject read() {
        final File f = file();
        if (f == null) return sSettings;
        final long time = f.lastModified();
        final long size = f.length();
        if (time == sReadTime && size == sReadSize) return sSettings;
        JSONObject o = new JSONObject();
        if (f.isFile()) {
            try {
                o = new JSONObject(new String(Files.readAllBytes(f.toPath()),
                        StandardCharsets.UTF_8));
            } catch (Exception e) {
                android.util.Log.w(TAG, "not read from " + f + ": " + e.getClass().getName());
            }
        }
        sReadTime = time;
        sReadSize = size;
        return sSettings = o;
    }

    private static void change(Edit edit) {
        synchronized (sLock) {
            final File f = file();
            if (f == null) return;
            // Another of the app's processes may be changing it.
            try (FileOutputStream l = new FileOutputStream(new File(f.getParentFile(),
                         "." + FILE + ".lock"));
                    java.nio.channels.FileLock held = l.getChannel().lock()) {
                sReadTime = -1;
                final JSONObject o = read();
                final String before = o.toString();
                edit.apply(o);
                final String after = o.toString();
                if (after.equals(before)) return;
                write(f, after);
                sReadTime = f.lastModified();
                sReadSize = f.length();
            } catch (Exception e) {
                android.util.Log.w(TAG, "not saved to " + f + ": " + e);
            }
        }
    }

    // Beside the file and renamed over it. It names accounts: createTempFile makes the file
    // readable by its owner alone.
    private static void write(File f, String text) throws java.io.IOException {
        final java.nio.file.Path tmp = Files.createTempFile(f.getParentFile().toPath(),
                ".a4l_sync", ".tmp");
        try {
            Files.write(tmp, text.getBytes(StandardCharsets.UTF_8));
            Files.move(tmp, f.toPath(), StandardCopyOption.REPLACE_EXISTING,
                    StandardCopyOption.ATOMIC_MOVE);
        } finally {
            Files.deleteIfExists(tmp);
        }
    }
}
