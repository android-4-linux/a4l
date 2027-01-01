// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (AccountManager, Settings). No
// GPL-3.0 sources.
//
// An app that uses another's accounts. Which part it plays is in ACCTS_PART, and what it finds
// is logged: "ACCTS: <part> ok", or "ACCTS: FAIL <what>".
package com.acl.accts;

import android.accounts.Account;
import android.accounts.AccountManager;
import android.accounts.AuthenticatorDescription;
import android.accounts.AuthenticatorException;
import android.app.Activity;
import android.app.PendingIntent;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.provider.Settings;
import android.util.Log;

import java.util.Arrays;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    static final String TOKENS = "com.acl.accts.tokens";
    static final String TYPE = Owner.TYPE, OWNER = "com.acl.accts.owner",
            FRIEND = "com.acl.accts.friend", STRANGER = "com.acl.accts.stranger";
    static volatile boolean sPrivate;
    final LinkedBlockingQueue<Integer> results = new LinkedBlockingQueue<>();
    volatile Intent answer;  // of the last result
    AccountManager am;

    static void log(String s) {
        Log.i("acl", "ACCTS: " + s);
    }

    public static class Private extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            sPrivate = true;
            finish();
        }
    }

    public static class Answer extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setResult(RESULT_FIRST_USER);
            finish();
        }
    }

    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        setContentView(new android.view.View(this));
        am = AccountManager.get(this);
        final String part = System.getenv("ACCTS_PART");
        if (part == null) return;
        new Thread(() -> {
            try {
                switch (part) {
                    case "add": add(); break;
                    case "look": look(); break;
                    case "hidden": hidden(); break;
                    case "all": all(); break;
                    case "show": show(); break;
                    case "shown": shown(); break;
                    case "remove": remove(); break;
                    case "no": no(); break;
                    case "never": never(); break;
                    case "yes": yes(); break;
                    case "kept": kept(); break;
                    case "held": held(); break;
                    default: throw new AssertionError("no part " + part);
                }
                log(part + " ok");
            } catch (Throwable t) {
                log("FAIL " + part + ": " + Log.getStackTraceString(t).replace('\n', ' '));
            }
            System.exit(0);
        }).start();
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        answer = data;
        results.add(result);
    }

    String names() {
        return names(am.getAccountsByType(TYPE));
    }

    static String names(Account[] accounts) {
        final StringBuilder s = new StringBuilder();
        for (Account a : accounts) s.append(a.name).append(' ');
        return s.toString().trim();
    }

    // Signed as the owner is. Adds one account with AccountManager, and one through Settings'
    // screen.
    void add() throws Exception {
        check(getPackageManager().checkSignatures(FRIEND, OWNER)
                == PackageManager.SIGNATURE_MATCH, "not signed alike");
        check("user".contentEquals(getApplicationInfo().nonLocalizedLabel), "label "
                + getApplicationInfo().nonLocalizedLabel);
        final PackageManager pm = getPackageManager();
        final int wide = pm.getApplicationIcon(OWNER).getIntrinsicWidth();
        check(wide == 37, "the owner's icon is " + wide + " wide");
        check("The owner".contentEquals(pm.getApplicationLabel(
                pm.getApplicationInfo(OWNER, 0))), "the owner's label");
        // An app without an icon has the system's.
        check(pm.getApplicationIcon(getPackageName()).getIntrinsicWidth() > 0, "own icon");
        String of = null;
        for (AuthenticatorDescription d : am.getAuthenticatorTypes())
            if (TYPE.equals(d.type)) of = d.packageName;
        check(OWNER.equals(of), "authenticator of " + of);
        check(names().isEmpty(), "before: " + names());
        final CountDownLatch told = new CountDownLatch(1);
        am.addOnAccountsUpdatedListener(all -> {
            if (names(all).contains("user1")) told.countDown();
        }, new android.os.Handler(getMainLooper()), false);
        final Bundle r = am.addAccount(TYPE, null, null, null, this, null, null)
                .getResult(40, TimeUnit.SECONDS);
        check("user1".equals(r.getString(AccountManager.KEY_ACCOUNT_NAME)), "added " + r);
        check(told.await(10, TimeUnit.SECONDS), "the listener was not told");
        startActivityForResult(new Intent(Settings.ACTION_ADD_ACCOUNT)
                .putExtra(Settings.EXTRA_ACCOUNT_TYPES, new String[] {"com.acl.none", TYPE}), 5);
        final Integer result = results.poll(40, TimeUnit.SECONDS);
        check(result != null && result == RESULT_OK, "Settings' result " + result);
        check(names().equals("user1 user2"), "after: " + names());
        check(am.getAccounts().length == 2, "all: " + names(am.getAccounts()));
        // Its provider is known here by the authority, though nothing of it runs in this app.
        final android.content.pm.ProviderInfo files =
                pm.resolveContentProvider(OWNER + ".files", 0);
        check(files != null && OWNER.equals(files.packageName)
                && OWNER.equals(files.applicationInfo.packageName) && files.exported,
                "the owner's provider: " + files);
        check(pm.resolveContentProvider(OWNER + ".private", 0) == null, "a private provider");
        final long since = System.currentTimeMillis()
                - pm.getPackageInfo(OWNER, 0).firstInstallTime;
        check(since > 0 && since < 3600000, "the owner was installed " + since + " ms ago");
        final Account a = new Account("user1", TYPE);
        check("secret".equals(am.getPassword(a)), "password " + am.getPassword(a));
        check(FRIEND.equals(am.getUserData(a, "from")), "from " + am.getUserData(a, "from"));
        check(FRIEND.equals(am.getUserData(a, "uid of")), "uid " + am.getUserData(a, "uid of"));
        final String token = am.blockingGetAuthToken(a, "api", true);
        check(("api of user1 for " + FRIEND).equals(token), "token " + token);
        check(token.equals(am.peekAuthToken(a, "api")), "kept " + am.peekAuthToken(a, "api"));
        am.invalidateAuthToken(TYPE, token);
        check(am.peekAuthToken(a, "api") == null, "token kept");
        check(am.hasFeatures(a, new String[] {"user1"}, null, null).getResult(), "no feature");
        final Account[] two = am.getAccountsByTypeAndFeatures(TYPE, new String[] {"user2"}, null,
                null).getResult();
        check("user2".equals(names(two)), "with the feature: " + names(two));
        providers(FRIEND, "user1 user2");
        // A PendingIntent for an Activity, sent for its result.
        startIntentSenderForResult(PendingIntent.getActivity(this, 0, new Intent(this,
                Answer.class), PendingIntent.FLAG_IMMUTABLE).getIntentSender(), 6, null, 0, 0, 0);
        final Integer answer = results.poll(20, TimeUnit.SECONDS);
        check(answer != null && answer == RESULT_FIRST_USER, "the PendingIntent's " + answer);
        // An authenticator that answers with a screen of this app's own.
        final Bundle astray = new Bundle();
        astray.putBoolean("astray", true);
        try {
            final Bundle got = am.addAccount(TYPE, null, null, astray, this, null, null)
                    .getResult(20, TimeUnit.SECONDS);
            throw new AssertionError("a screen of this app's: " + got);
        } catch (AuthenticatorException e) {
            Thread.sleep(500);
            check(!sPrivate, "this app's private screen was started");
        }
    }

    // Not signed as the owner is, and shown nothing.
    void hidden() throws Exception {
        check(getPackageManager().checkSignatures(STRANGER, OWNER)
                == PackageManager.SIGNATURE_NO_MATCH, "signed alike");
        check(getPackageManager().checkSignatures(STRANGER, "com.acl.none")
                == PackageManager.SIGNATURE_UNKNOWN_PACKAGE, "a package that is not there");
        Thread.sleep(3000);  // past what is answered while the owner starts
        check(names().isEmpty(), "sees " + names());
        refused();
        providers(STRANGER, "user1 user2");
        // The owner hears of them for this app where it asks for itself, to offer them in a
        // chooser, and not where it passes them on.
        check(byOwner("for").isEmpty(), "passed on: " + byOwner("for"));
        check("user1 user2".equals(byOwner("offer")), "to offer: " + byOwner("offer"));
        final Account a = new Account("user1", TYPE);
        check(am.getAccountVisibility(a, FRIEND) == AccountManager.VISIBILITY_USER_MANAGED_NOT_VISIBLE,
                "told of another app: " + am.getAccountVisibility(a, FRIEND));
        try {
            am.hasFeatures(a, new String[] {"user1"}, null, null).getResult();
            throw new AssertionError("an account it does not see was asked about");
        } catch (AuthenticatorException | SecurityException
                | android.accounts.OperationCanceledException e) {
            // As it should be.
        }
    }

    // The owner's ContentProviders: the one that is open answers, and knows who calls; the one
    // with a permission this app does not ask for, and the one not exported, do not.
    void providers(String self, String names) {
        final android.content.ContentResolver cr = getContentResolver();
        final Bundle b = cr.call("com.acl.accts.open", "who", null, null);
        check(b != null, "the open provider did not answer");
        b.setClassLoader(getClassLoader());
        check(self.equals(b.getString("from")) && self.equals(b.getString("package")),
                "called by " + b.getString("from") + ", " + b.getString("package"));
        final android.os.Parcelable[] got = b.getParcelableArray("accounts");
        final Account[] accounts = Arrays.copyOf(got, got.length, Account[].class);
        check(names.equals(names(accounts)), "the provider's " + names(accounts));
        try (android.database.Cursor c = cr.query(
                android.net.Uri.parse("content://com.acl.accts.open/row"), null, null, null)) {
            check(c != null && c.moveToFirst() && "/row".equals(c.getString(0)), "no row");
        }
        for (String not : new String[] {"guarded", "closed"}) {
            Bundle no = null;
            try {
                no = cr.call("com.acl.accts." + not, "who", null, null);
            } catch (SecurityException | IllegalArgumentException e) {
                // As it should be.
            }
            check(no == null || no.getString("from") == null, "the " + not + " provider answered");
        }
    }

    void refused() throws Exception {
        final Account a = new Account("user1", TYPE);
        final Runnable[] no = {
            () -> am.getPassword(a),
            () -> am.getUserData(a, "from"),
            () -> am.setPassword(a, "mine"),
            () -> am.peekAuthToken(a, "api"),
            () -> am.setAccountVisibility(a, STRANGER, AccountManager.VISIBILITY_VISIBLE),
            () -> am.removeAccountExplicitly(a),
            () -> am.addAccountExplicitly(new Account("mine", TYPE), "", null),
        };
        for (int i = 0; i < no.length; i++) {
            try {
                no[i].run();
            } catch (SecurityException e) {
                continue;
            }
            throw new AssertionError("call " + i + " was not refused");
        }
        String token = null;
        try {
            token = am.blockingGetAuthToken(a, "api", false);
        } catch (Exception e) {
            // As it should be.
        }
        check(token == null, "got a token");
    }

    // The owner has ended by now, and is started again for this.
    // Every account there is, with the owner not running: what it last showed.
    void all() throws Exception {
        check(am.getAccounts().length == 2, "all: " + names(am.getAccounts()));
    }

    void show() throws Exception {
        check(names().equals("user1 user2"), "at the start: " + names());
        final Account a = new Account("user1", TYPE);
        check(am.setAccountVisibility(a, STRANGER, AccountManager.VISIBILITY_VISIBLE), "not set");
        check(am.getAccountVisibility(a, STRANGER) == AccountManager.VISIBILITY_VISIBLE,
                "set to " + am.getAccountVisibility(a, STRANGER));
        final Account shown = new Account("user3", TOKENS);
        check(am.addAccountExplicitly(shown, "", null)
                && am.addAccountExplicitly(new Account("user4", TOKENS), "", null), "not added");
        check(am.setAccountVisibility(shown, STRANGER, AccountManager.VISIBILITY_VISIBLE),
                "user3 not shown");
        screens();
    }

    // Activities of the owner's, found by their action with only its package named. Late is off
    // in the manifest and the owner turned it on in an earlier run; it sends what it is given.
    // Never is off, and Hidden is not exported: either logs a failure if it is started.
    void screens() throws Exception {
        for (String no : new String[] {"NEVER", "HIDDEN"})
            startActivity(new Intent("com.acl.accts." + no).setPackage(OWNER));
        startActivity(new Intent("com.acl.accts.LATE").setPackage(OWNER).putExtra("then",
                PendingIntent.getActivity(this, 0, new Intent(this, Private.class),
                        PendingIntent.FLAG_IMMUTABLE)));
        for (int i = 0; i < 100 && !sPrivate; i++) Thread.sleep(200);
        check(sPrivate, "the screen the owner turned on was not started");
        // Asked for a result: Ask passes that on to Told, which is told who asked.
        check(asked("ASK", null) == RESULT_OK, "Ask's result");
        check(answer != null && (FRIEND + " " + Main.class.getName()).equals(
                answer.getStringExtra("by")), "Ask's answer " + answer);
        // The same by a PendingIntent of the owner's, as a sign-in library asks Play services.
        check(sent("on") == RESULT_OK, "the result of the owner's PendingIntent");
        check(answer != null && (FRIEND + " " + Main.class.getName()).equals(
                answer.getStringExtra("by")), "the PendingIntent's answer " + answer);
        check(sent("end") == RESULT_CANCELED, "a PendingIntent's, of an app that ended");
        // One that may not be started, and one whose app ends with no answer.
        check(asked("HIDDEN", null) == RESULT_CANCELED, "Hidden's result");
        check(asked("ASK", "end") == RESULT_CANCELED, "the result of an app that ended");
        // Within this app.
        startActivityForResult(new Intent(this, Within.class), 7);
        check(Integer.valueOf(RESULT_OK).equals(results.poll(20, TimeUnit.SECONDS))
                && (FRIEND + " " + Main.class.getName()).equals(answer.getStringExtra("by")),
                "Within's answer " + answer);
    }

    private int asked(String action, String then) throws Exception {
        startActivityForResult(new Intent("com.acl.accts." + action).setPackage(OWNER)
                .putExtra("then", then), 6);
        final Integer result = results.poll(40, TimeUnit.SECONDS);
        check(result != null, "no result of " + action);
        return result;
    }

    private int sent(String then) throws Exception {
        final PendingIntent ask = getContentResolver().call("com.acl.accts.open", "ask", then,
                null).getParcelable("ask");
        answer = null;
        startIntentSenderForResult(ask.getIntentSender(), 8, null, 0, 0, 0);
        final Integer result = results.poll(20, TimeUnit.SECONDS);
        check(result != null, "no result of the owner's PendingIntent");
        return result;
    }

    // Answers with the Activity that asked.
    public static class Within extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            setResult(RESULT_OK, new Intent().putExtra("by", String.valueOf(getCallingPackage())
                    + " " + (getCallingActivity() == null ? null
                    : getCallingActivity().getClassName())));
            finish();
        }
    }

    // Shown one of the two accounts, and nothing that is in it.
    void shown() throws Exception {
        for (int i = 0; i < 100 && names().isEmpty(); i++) Thread.sleep(200);
        check(names().equals("user1"), "sees " + names());
        refused();
        check(am.hasFeatures(new Account("user1", TYPE), new String[] {"user1"}, null, null)
                .getResult(), "no feature");
        // An authenticator that keeps its tokens itself is asked, and told who asks, for an
        // account this app sees and for no other.
        final Account seen = new Account("user3", TOKENS);
        for (int i = 0; i < 100 && am.getAccountsByType(TOKENS).length == 0; i++)
            Thread.sleep(200);
        check("user3".equals(names(am.getAccountsByType(TOKENS))), "sees "
                + names(am.getAccountsByType(TOKENS)));
        final String token = am.blockingGetAuthToken(seen, "api", false);
        check(("api of user3 for " + STRANGER).equals(token), "token " + token);
        am.invalidateAuthToken(TOKENS, token);
        String other = null;
        try {
            other = am.blockingGetAuthToken(new Account("user4", TOKENS), "api", false);
        } catch (Exception e) {
            // As it should be.
        }
        check(other == null, "got a token of an account it does not see");
    }

    // The user is asked whether this app may see the accounts, and says no.
    void no() throws Exception {
        check(names().isEmpty(), "sees " + names());
        // Past the answer; each look would bring another question.
        for (int i = 0; i < 30; i++) {
            Thread.sleep(200);
            check(names().isEmpty() && byOwner().isEmpty(), "sees " + names() + byOwner());
        }
        refused();
    }

    // In another run.
    void never() throws Exception {
        no();
    }

    // Asked by the owner's ContentProvider, as an app asks Play services, and by nothing else.
    // The user says yes.
    void yes() throws Exception {
        check(byOwner().isEmpty(), "sees " + byOwner());
        for (int i = 0; i < 100 && byOwner().isEmpty(); i++) Thread.sleep(200);
        check(byOwner().equals("user1 user2"), "after the answer: " + byOwner());
        check(names().equals("user1 user2"), "its own look: " + names());
        // Their names, and nothing that is in them.
        refused();
        check(am.hasFeatures(new Account("user1", TYPE), new String[] {"user1"}, null, null)
                .getResult(), "no feature");
    }

    // Seen at once, or as soon as the owner has started.
    void kept() throws Exception {
        for (int i = 0; i < 100 && names().isEmpty(); i++) Thread.sleep(200);
        check(names().equals("user1 user2"), "sees " + names());
    }

    // Every account there is, from an app no owner of any has ever answered.
    void look() throws Exception {
        check(am.getAccounts().length == 0, "all: " + names(am.getAccounts()));
        Thread.sleep(3000);  // an owner would be started meanwhile
    }

    // Shown no account, it asks for one to be added, with the user still being asked. The user
    // says yes: it gets the one there is, and the owner opens no screen. The next is added.
    void held() throws Exception {
        check(names().isEmpty(), "sees " + names());
        Thread.sleep(200);
        final Bundle r = am.addAccount(TYPE, null, null, null, this, null, null)
                .getResult(40, TimeUnit.SECONDS);
        check("user1".equals(r.getString(AccountManager.KEY_ACCOUNT_NAME)), "given " + r);
        check(names().equals("user1 user2"), "after: " + names());
        final Bundle more = am.addAccount(TYPE, null, null, null, this, null, null)
                .getResult(40, TimeUnit.SECONDS);
        check("user3".equals(more.getString(AccountManager.KEY_ACCOUNT_NAME)), "added " + more);
    }

    private String byOwner() {
        return byOwner("for");
    }

    private String byOwner(String how) {
        final Bundle b = getContentResolver().call("com.acl.accts.open", how, null, null);
        check(b != null, "the open provider did not answer");
        b.setClassLoader(getClassLoader());
        final android.os.Parcelable[] got = b.getParcelableArray("accounts");
        return names(Arrays.copyOf(got, got.length, Account[].class));
    }

    void remove() throws Exception {
        final Bundle r = am.removeAccount(new Account("user1", TYPE), this, null, null)
                .getResult(40, TimeUnit.SECONDS);
        check(r.getBoolean(AccountManager.KEY_BOOLEAN_RESULT), "removed " + r);
        check(names().equals("user2"), "after: " + names());
    }
}
