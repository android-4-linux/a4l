// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (AbstractThreadedSyncAdapter,
// ContentResolver, SyncRequest, AbstractAccountAuthenticator). No GPL-3.0 sources.
//
// An app that keeps an account's data in step through its sync adapter. SYNC_PART says which
// run it is: "first" adds the account and syncs it, "again" finds the settings it left.
package com.acl.sync;

import android.accounts.AbstractAccountAuthenticator;
import android.accounts.Account;
import android.accounts.AccountAuthenticatorResponse;
import android.accounts.AccountManager;
import android.app.Activity;
import android.app.Service;
import android.content.AbstractThreadedSyncAdapter;
import android.content.ContentProvider;
import android.content.ContentProviderClient;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.PeriodicSync;
import android.content.SyncAdapterType;
import android.content.SyncRequest;
import android.content.SyncResult;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.IBinder;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public class Main extends Activity {
    static final String AUTHORITY = "com.acl.sync.store";
    static final Account ME = new Account("me", "com.acl.sync.type");
    static final LinkedBlockingQueue<String> RAN = new LinkedBlockingQueue<>();
    static volatile CountDownLatch sStopped;

    static void log(String s) {
        // In one write: println's newline is another, and a log line can come between.
        System.err.print("SYNC: " + s + "\n");
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final boolean again = "again".equals(System.getenv("SYNC_PART"));
        new Thread(() -> {
            try {
                final String wrong = again ? again() : first();
                log(wrong == null ? (again ? "again ok" : "first ok") : "FAIL " + wrong);
            } catch (Throwable t) {
                log("FAIL " + t);
            }
            runOnUiThread(this::finish);
        }).start();
    }

    static String next() throws Exception {
        final String s = RAN.poll(20, TimeUnit.SECONDS);
        return s == null ? "nothing" : s;
    }

    /** That no sync starts: long enough for one that would, as the others take far less. */
    static boolean quiet() throws Exception {
        return RAN.poll(1500, TimeUnit.MILLISECONDS) == null;
    }

    static void ended() throws Exception {
        for (int i = 0; i < 200 && ContentResolver.isSyncActive(ME, AUTHORITY); i++)
            Thread.sleep(50);
    }

    static Bundle manual(String what) {
        final Bundle b = new Bundle();
        b.putBoolean(ContentResolver.SYNC_EXTRAS_MANUAL, true);
        b.putString("what", what);
        return b;
    }

    String first() throws Exception {
        final SyncAdapterType[] types = ContentResolver.getSyncAdapterTypes();
        if (types.length != 1 || !types[0].authority.equals(AUTHORITY)
                || !types[0].accountType.equals(ME.type) || types[0].supportsUploading())
            return "types " + java.util.Arrays.toString(types);
        if (!ContentResolver.getMasterSyncAutomatically()) return "master";
        if (!getSystemService(AccountManager.class).addAccountExplicitly(ME, null, null))
            return "addAccountExplicitly";
        // The adapter is asked to set itself up for a new account, and nothing is synced.
        for (int i = 0; i < 200 && ContentResolver.getIsSyncable(ME, AUTHORITY) < 0; i++)
            Thread.sleep(50);
        if (ContentResolver.getIsSyncable(ME, AUTHORITY) <= 0) return "not set up";
        if (!RAN.isEmpty()) return "synced unasked";
        ended();
        final AtomicInteger heard = new AtomicInteger();
        final Object token = ContentResolver.addStatusChangeListener(
                ContentResolver.SYNC_OBSERVER_TYPE_ACTIVE, w -> heard.addAndGet(1));

        ContentResolver.requestSync(ME, AUTHORITY, manual("one"));
        String s = next();
        if (!s.equals("one true")) return "the first sync: " + s;
        ended();
        // Listeners are told once the sync is no longer active, so a little later.
        for (int i = 0; i < 200 && heard.get() < 2; i++) Thread.sleep(50);
        if (heard.get() < 2) return "the listener heard " + heard.get();
        ContentResolver.removeStatusChangeListener(token);
        if (ContentResolver.isSyncActive(ME, AUTHORITY)) return "still active";

        // Not by hand, and automatic syncs are off: none. Turned on: one, and those asked for.
        final Bundle plain = new Bundle();
        plain.putString("what", "plain");
        ContentResolver.requestSync(ME, AUTHORITY, plain);
        if (!quiet()) return "a sync while automatic is off";
        ContentResolver.setSyncAutomatically(ME, AUTHORITY, true);
        if (!ContentResolver.getSyncAutomatically(ME, AUTHORITY)) return "not automatic";
        if (!(s = next()).equals("null true")) return "turned on: " + s;
        ended();
        ContentResolver.requestSync(new SyncRequest.Builder().setSyncAdapter(ME, AUTHORITY)
                .setExtras(plain).syncOnce().build());
        if (!(s = next()).equals("plain true")) return "a request: " + s;
        ended();

        // A second one waits for the first; cancelled, neither goes on.
        sStopped = new CountDownLatch(1);
        ContentResolver.requestSync(ME, AUTHORITY, manual("long"));
        if (!(s = next()).equals("long true")) return "the long one: " + s;
        ContentResolver.requestSync(ME, AUTHORITY, manual("waits"));
        for (int i = 0; i < 100 && !ContentResolver.isSyncPending(ME, AUTHORITY); i++)
            Thread.sleep(50);
        if (!ContentResolver.isSyncPending(ME, AUTHORITY)) return "not pending";
        if (ContentResolver.getCurrentSyncs().size() != 1) return "current syncs";
        ContentResolver.cancelSync(ME, AUTHORITY);
        if (!sStopped.await(20, TimeUnit.SECONDS)) return "not stopped";
        sStopped = null;
        if (!quiet()) return "the waiting one ran";

        // Kept and told, not run.
        ContentResolver.addPeriodicSync(ME, AUTHORITY, new Bundle(), 3600);
        final List<PeriodicSync> every = ContentResolver.getPeriodicSyncs(ME, AUTHORITY);
        if (every.size() != 1 || every.get(0).period != 3600) return "periodic " + every.size();

        ContentResolver.setIsSyncable(ME, AUTHORITY, 0);
        ContentResolver.requestSync(ME, AUTHORITY, manual("off"));
        // An account that does not exist is not synced either.
        ContentResolver.requestSync(new Account("other", ME.type), AUTHORITY, manual("other"));
        if (!quiet()) return "a sync of what is not syncable";
        return null;
    }

    String again() throws Exception {
        if (ContentResolver.getIsSyncable(ME, AUTHORITY) != 0) return "syncable";
        if (!ContentResolver.getSyncAutomatically(ME, AUTHORITY)) return "not automatic";
        if (ContentResolver.getPeriodicSyncs(ME, AUTHORITY).size() != 1) return "periodic";
        ContentResolver.setIsSyncable(ME, AUTHORITY, 1);
        // For every account and authority. One not known to be syncable is set up first.
        ContentResolver.setIsSyncable(ME, AUTHORITY, -1);
        ContentResolver.requestSync(null, null, manual("all"));
        final String s = next();
        if (!s.equals("all true")) return "a sync of all: " + s;
        return ContentResolver.getIsSyncable(ME, AUTHORITY) > 0 ? null : "not set up again";
    }

    public static class Syncer extends Service {
        private AbstractThreadedSyncAdapter mAdapter;

        @Override public void onCreate() {
            // autoInitialize: marks the account syncable at SYNC_EXTRAS_INITIALIZE.
            mAdapter = new AbstractThreadedSyncAdapter(getApplicationContext(), true) {
                @Override public void onPerformSync(Account account, Bundle extras,
                        String authority, ContentProviderClient provider, SyncResult result) {
                    final String what = extras.getString("what");
                    final CountDownLatch stopped = sStopped;
                    RAN.add(what + " " + (ME.equals(account) && AUTHORITY.equals(authority)
                            && provider != null));
                    if (!"long".equals(what)) return;
                    try {
                        Thread.sleep(60000);
                    } catch (InterruptedException e) {
                        stopped.countDown();
                    }
                }
            };
        }

        @Override public IBinder onBind(Intent intent) {
            return mAdapter.getSyncAdapterBinder();
        }
    }

    public static class Keeper extends Service {
        @Override public IBinder onBind(Intent intent) {
            return new Authenticator(this).getIBinder();
        }
    }

    static class Authenticator extends AbstractAccountAuthenticator {
        Authenticator(Context ctx) { super(ctx); }
        @Override public Bundle editProperties(AccountAuthenticatorResponse r, String t) {
            return null;
        }
        @Override public Bundle addAccount(AccountAuthenticatorResponse r, String t, String tt,
                String[] f, Bundle o) {
            return null;
        }
        @Override public Bundle confirmCredentials(AccountAuthenticatorResponse r, Account a,
                Bundle o) {
            return null;
        }
        @Override public Bundle getAuthToken(AccountAuthenticatorResponse r, Account a, String t,
                Bundle o) {
            return null;
        }
        @Override public String getAuthTokenLabel(String t) { return null; }
        @Override public Bundle updateCredentials(AccountAuthenticatorResponse r, Account a,
                String t, Bundle o) {
            return null;
        }
        @Override public Bundle hasFeatures(AccountAuthenticatorResponse r, Account a,
                String[] f) {
            return null;
        }
    }

    public static class Store extends ContentProvider {
        @Override public boolean onCreate() { return true; }
        @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) {
            return null;
        }
        @Override public String getType(Uri u) { return null; }
        @Override public Uri insert(Uri u, ContentValues v) { return null; }
        @Override public int delete(Uri u, String s, String[] a) { return 0; }
        @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
    }
}
