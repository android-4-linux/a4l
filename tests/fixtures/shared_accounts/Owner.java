// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (AbstractAccountAuthenticator,
// AccountAuthenticatorResponse, PendingIntent). No GPL-3.0 sources.
//
// The app that has the authenticator. Adding an account takes a screen, reached as Play
// services has it: the authenticator answers with the action of an exported Activity (Door),
// which holds a PendingIntent for one that is not (Room), and Room adds the account and tells
// the response it was given.
package com.acl.accts;

import android.accounts.AbstractAccountAuthenticator;
import android.accounts.Account;
import android.accounts.AccountAuthenticatorResponse;
import android.accounts.AccountManager;
import android.app.Activity;
import android.app.PendingIntent;
import android.app.Service;
import android.content.ComponentName;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.IntentSender;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.UserManager;

public class Owner {
    static final String TYPE = "com.acl.accts.type";

    public static class Keeper extends Service {
        @Override public IBinder onBind(Intent intent) {
            return new Authenticator(this).getIBinder();
        }
    }

    /** For accounts whose tokens it keeps itself (customTokens). */
    public static class Teller extends Keeper {}

    static class Authenticator extends AbstractAccountAuthenticator {
        final Context ctx;

        Authenticator(Context ctx) {
            super(ctx);
            this.ctx = ctx;
        }

        @Override public Bundle addAccount(AccountAuthenticatorResponse response, String type,
                String tokenType, String[] features, Bundle options) {
            final String from = options.getString(AccountManager.KEY_ANDROID_PACKAGE_NAME);
            final Bundle b = new Bundle();
            if (options.getBoolean("astray")) {
                // A screen of the caller's that other apps may not start.
                b.putParcelable(AccountManager.KEY_INTENT, new Intent().setComponent(
                        new ComponentName(from, "com.acl.accts.Main$Private")));
                return b;
            }
            // Never null, and empty where nobody manages the device: which accounts may be added.
            if (!ctx.getSystemService(UserManager.class).getApplicationRestrictions(
                    ctx.getPackageName()).isEmpty()) Main.log("FAIL restrictions");
            final Intent room = new Intent(ctx, Room.class)
                    .putExtra(AccountManager.KEY_ACCOUNT_AUTHENTICATOR_RESPONSE, response)
                    .putExtra("from", from)
                    .putExtra("uid", options.getInt(AccountManager.KEY_CALLER_UID));
            b.putParcelable(AccountManager.KEY_INTENT, new Intent("com.acl.accts.DOOR").putExtra(
                    "room", PendingIntent.getActivity(ctx, 0, room, PendingIntent.FLAG_IMMUTABLE
                            | PendingIntent.FLAG_CANCEL_CURRENT)));
            return b;
        }

        @Override public Bundle getAuthToken(AccountAuthenticatorResponse response, Account a,
                String tokenType, Bundle options) {
            final Bundle b = new Bundle();
            b.putString(AccountManager.KEY_ACCOUNT_NAME, a.name);
            b.putString(AccountManager.KEY_ACCOUNT_TYPE, a.type);
            b.putString(AccountManager.KEY_AUTHTOKEN, tokenType + " of " + a.name + " for "
                    + options.getString(AccountManager.KEY_ANDROID_PACKAGE_NAME));
            return b;
        }

        @Override public Bundle hasFeatures(AccountAuthenticatorResponse response, Account a,
                String[] features) {
            final Bundle b = new Bundle();
            b.putBoolean(AccountManager.KEY_BOOLEAN_RESULT,
                    features.length == 1 && a.name.startsWith(features[0]));
            return b;
        }

        @Override public Bundle editProperties(AccountAuthenticatorResponse r, String t) {
            return null;
        }

        @Override public Bundle confirmCredentials(AccountAuthenticatorResponse r, Account a,
                Bundle options) {
            return null;
        }

        @Override public String getAuthTokenLabel(String tokenType) {
            return null;
        }

        @Override public Bundle updateCredentials(AccountAuthenticatorResponse r, Account a,
                String tokenType, Bundle options) {
            return null;
        }
    }

    /** Says who calls it, and the names of the accounts. */
    public static class Open extends ContentProvider {
        @Override public boolean onCreate() {
            return true;
        }

        @Override public Bundle call(String method, String arg, Bundle extras) {
            final String[] of = getContext().getPackageManager().getPackagesForUid(
                    Binder.getCallingUid());
            final Bundle b = new Bundle();
            b.putString("from", of == null ? null : of[0]);
            b.putString("package", getCallingPackage());
            if ("ask".equals(method)) {
                // Its screen is another app's to start, for a result, by this only.
                b.putParcelable("ask", PendingIntent.getActivity(getContext(), arg.hashCode(),
                        new Intent(getContext(), Ask.class).putExtra("then", arg),
                        PendingIntent.FLAG_IMMUTABLE));
            }
            if ("offer".equals(method)) {
                // As Play services does for its chooser: not on the thread that answers.
                final android.accounts.Account[][] all = new android.accounts.Account[1][];
                final String caller = getCallingPackage();
                final Thread t = new Thread(() -> all[0] = AccountManager.get(getContext())
                        .getAccountsByTypeForPackage(TYPE, caller));
                t.start();
                try {
                    t.join();
                } catch (InterruptedException e) {
                    return null;
                }
                b.putParcelableArray("accounts", all[0]);
                return b;
            }
            b.putParcelableArray("accounts",
                    "for".equals(method)
                            // What the app that asks may see, as Play services answers.
                            ? AccountManager.get(getContext()).getAccountsByTypeForPackage(TYPE,
                                    getCallingPackage())
                            : AccountManager.get(getContext()).getAccountsByType(TYPE));
            return b;
        }

        @Override public Cursor query(Uri uri, String[] columns, String where, String[] args,
                String order) {
            final MatrixCursor c = new MatrixCursor(new String[] {"path"});
            c.addRow(new Object[] {uri.getPath()});
            return c;
        }

        @Override public String getType(Uri uri) {
            return null;
        }

        @Override public Uri insert(Uri uri, ContentValues values) {
            return null;
        }

        @Override public int delete(Uri uri, String where, String[] args) {
            return 0;
        }

        @Override public int update(Uri uri, ContentValues values, String where, String[] args) {
            return 0;
        }
    }

    /** Runs as the app starts: the first run turns Late on, and later ones find it so. */
    public static class Guarded extends Open {
        @Override public boolean onCreate() {
            final Context c = getContext();
            final PackageManager pm = c.getPackageManager();
            final ComponentName late = new ComponentName(c, Late.class);
            final boolean first = new java.io.File(c.getFilesDir(), "ran").mkdir();
            final int want = first ? PackageManager.COMPONENT_ENABLED_STATE_DEFAULT
                    : PackageManager.COMPONENT_ENABLED_STATE_ENABLED;
            final int state = pm.getComponentEnabledSetting(late);
            if (state != want) Main.log("FAIL Late is " + state + ", not " + want);
            final Intent intent = new Intent().setComponent(late);
            if (first && pm.resolveActivity(intent, 0) != null) Main.log("FAIL Late is on");
            pm.setComponentEnabledSetting(late, PackageManager.COMPONENT_ENABLED_STATE_ENABLED,
                    PackageManager.DONT_KILL_APP);
            if (pm.resolveActivity(intent, 0) == null) Main.log("FAIL Late is not on");
            // This app's label is a resource; the other apps' is text.
            final ApplicationInfo app = c.getApplicationInfo();
            if (app.labelRes == 0 || app.nonLocalizedLabel != null
                    || !"The owner".equals(c.getString(app.labelRes))
                    || !"The owner".contentEquals(app.loadLabel(pm))) {
                Main.log("FAIL the label is " + app.labelRes + ", " + app.loadLabel(pm));
            }
            return true;
        }
    }

    public static class Late extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            try {
                ((PendingIntent) getIntent().getParcelableExtra("then")).send();
            } catch (PendingIntent.CanceledException | RuntimeException e) {
                Main.log("FAIL late: " + e);
            }
            finish();
        }
    }

    public static class Never extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            Main.log("FAIL " + getIntent().getAction() + " was started");
            finish();
        }
    }

    public static class Hidden extends Never {}

    // Passes what it was asked on, as Play services' settings screen does.
    public static class Ask extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            if (getCallingPackage() == null) Main.log("FAIL ask: no calling package");
            if ("end".equals(getIntent().getStringExtra("then")))
                android.os.Process.killProcess(android.os.Process.myPid());
            startActivity(new Intent(this, Told.class)
                    .addFlags(Intent.FLAG_ACTIVITY_FORWARD_RESULT));
            finish();
            if (getCallingPackage() != null) Main.log("FAIL ask: the result was not passed on");
        }

        @Override protected void onStart() {
            super.onStart();
            Main.log("FAIL ask: started after it finished in onCreate");
        }
    }

    public static class Told extends Main.Within {}

    public static class Closed extends Open {}

    // Started by another app, which it is told of; the Room it starts is started by this one.
    public static class Door extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            final Uri by = getReferrer();
            if (by == null || !Main.FRIEND.equals(by.getHost())) Main.log("FAIL door from " + by);
            try {
                startIntentSender(((PendingIntent) getIntent().getParcelableExtra("room"))
                        .getIntentSender(), new Intent(), 0, 0, 0);
            } catch (IntentSender.SendIntentException | RuntimeException e) {
                Main.log("FAIL door: " + e);
            }
            finish();
        }
    }

    public static class Room extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            final Uri by = getReferrer();
            if (by == null || !getPackageName().equals(by.getHost()))
                Main.log("FAIL room from " + by);
            final android.view.View v = new android.view.View(this);
            v.setBackgroundColor(0xFF206040);
            setContentView(v);
            // Once it draws: the screen is there to be used.
            v.getViewTreeObserver().addOnDrawListener(() -> v.post(this::add));
        }

        private void add() {
            if (isFinishing()) return;
            final AccountManager am = AccountManager.get(this);
            final Account a = new Account("user" + (am.getAccountsByType(TYPE).length + 1), TYPE);
            final Bundle data = new Bundle();
            data.putString("from", getIntent().getStringExtra("from"));
            final String[] of = getPackageManager().getPackagesForUid(
                    getIntent().getIntExtra("uid", -1));
            data.putString("uid of", of == null ? null : of[0]);
            final boolean added = am.addAccountExplicitly(a, "secret", data);
            final Bundle done = new Bundle();
            done.putString(AccountManager.KEY_ACCOUNT_NAME, added ? a.name : "not added");
            done.putString(AccountManager.KEY_ACCOUNT_TYPE, a.type);
            ((AccountAuthenticatorResponse) getIntent().getParcelableExtra(
                    AccountManager.KEY_ACCOUNT_AUTHENTICATOR_RESPONSE)).onResult(done);
            finish();
        }
    }
}
