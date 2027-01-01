// SPDX-License-Identifier: Apache-2.0
// Provenance: original; the method names and arguments are those of AOSP's
// android.accounts.IAccountManager and IAccountAuthenticator (Apache-2.0); who may call what is
// as android.accounts.AccountManager documents and AOSP's AccountManagerService (Apache-2.0) has
// it.
// No GPL-3.0 sources.
package org.acl.internal;

import android.accounts.Account;
import android.accounts.AccountManager;
import android.accounts.AuthenticatorDescription;
import android.accounts.IAccountAuthenticator;
import android.accounts.IAccountAuthenticatorResponse;
import android.accounts.IAccountManager;
import android.accounts.IAccountManagerResponse;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.os.Parcel;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * AccountManager for the apps of one user. There is no account service: an account is kept by
 * the app that has the authenticator for its type (an {@code android.accounts.AccountAuthenticator}
 * Service with an {@code <account-authenticator>}), in its main process. The app broker knows
 * which app that is ({@link BinderLink#accountTypes}) and starts it when it is not running; the
 * calls other apps make go to it over a Binder link. So "Add account" in one app runs the
 * authenticator of another, and the account it adds is there for both.
 *
 * <p>What another app may do is what Android lets it: one signed as the app with the
 * authenticator is may do all that app may; any other may add an account, and see and use one
 * that has been made visible to it (setAccountVisibility), but not read its password, its user
 * data or a token. Where nothing was set for it, the user is asked, once for an app: when it
 * looks for accounts, there are some, and it is on the screen. On Android a permission to read
 * the contacts shows them as well; a4l grants that one to every app, so it says nothing here.
 *
 * <p>An account of a type that no app has an authenticator for is kept by the app that adds it,
 * and seen by that app alone, as every account is where there is no broker.
 *
 * <p>The accounts are kept in a4l_accounts.json in the app's data directory, readable by the
 * owner alone: it holds the passwords and tokens as the app gave them, as Android's accounts
 * database does.
 */
final class AppAccounts {
    private static final String TAG = "acl.accounts";
    private static final String FILE = "a4l_accounts.json";
    // The accounts other apps last showed this one, by type: names alone.
    private static final String SEEN_FILE = "a4l_accounts_seen.json";

    private static final class Entry {
        final Account account;
        String password;
        final Map<String, String> userData = new HashMap<>();
        final Map<String, String> tokens = new HashMap<>();
        // AccountManager.VISIBILITY_*, by package, where it was set.
        final Map<String, Integer> visibility = new HashMap<>();

        Entry(Account account) {
            this.account = account;
        }
    }

    /** An authenticator this app's manifest declares. */
    private static final class Authenticator {
        final ComponentName service;
        final AuthenticatorDescription description;

        Authenticator(ComponentName service, AuthenticatorDescription description) {
            this.service = service;
            this.description = description;
        }
    }

    /** Who makes a call: this app, or the one at the other end of a link. */
    private static final class Caller {
        final String pkg;
        final int uid, pid;
        final boolean managed;  // this app, or one signed as it is

        Caller(String pkg, int uid, int pid, boolean managed) {
            this.pkg = pkg;
            this.uid = uid;
            this.pid = pid;
            this.managed = managed;
        }
    }

    private static volatile AppAccounts sInstance;

    private final Context mContext;
    private final String mPackage;
    private final File mFile, mSeenFile;
    // Guarded by itself.
    private final Map<Account, Entry> mEntries = new LinkedHashMap<>();
    // By account type; null until the manifest has been read. Guarded by mEntries.
    private Map<String, Authenticator> mAuthenticators;
    // Guarded by itself.
    private final Map<String, List<String>> mSeen = new HashMap<>();

    private AppAccounts(Context context, File dataDir) {
        mContext = context;
        mPackage = context.getPackageName();
        mFile = new File(dataDir, FILE);
        mSeenFile = new File(dataDir, SEEN_FILE);
        load();
        loadSeen();
    }

    /**
     * An AccountManager over these accounts, or null if it cannot be made. The first call makes
     * the store, and every later one is given the same: a link's thread and the app's own may
     * both be the first to ask, and accounts added to one store would not be in another.
     */
    static synchronized AccountManager manager(Context context, File dataDir) {
        try {
            final AppAccounts store = sInstance != null ? sInstance
                    : new AppAccounts(context, dataDir);
            final Object service = java.lang.reflect.Proxy.newProxyInstance(
                    IAccountManager.class.getClassLoader(),
                    new Class<?>[]{IAccountManager.class}, (proxy, m, args) -> {
                        switch (m.getName()) {
                            case "asBinder": return null;
                            case "hashCode": return System.identityHashCode(proxy);
                            case "equals": return proxy == args[0];
                            case "toString": return "a4l IAccountManager";
                            default: return store.call(m, args);
                        }
                    });
            final AccountManager made = new AccountManager(context, (IAccountManager) service);
            sInstance = store;
            return made;
        } catch (Throwable t) {
            android.util.Log.w(TAG, "AccountManager: " + t);
            return null;
        }
    }

    private static AppAccounts instance() {
        final Context c = HostBootstrap.sAppContext;
        if (sInstance == null && c != null) c.getSystemService(Context.ACCOUNT_SERVICE);
        return sInstance;
    }

    /**
     * The app's Application has been made: tells the broker which account types this app has
     * the authenticator for. From the app's main process, where they run.
     */
    static void applicationCreated() {
        final Context c = HostBootstrap.sAppContext;
        if (c == null || !mainProcess(c.getPackageName()) || !BinderLink.hasBroker()) return;
        boolean any = false;
        synchronized (HostBootstrap.sServiceActions) {
            for (List<String> actions : HostBootstrap.sServiceActions.values())
                any |= actions.contains(AccountManager.ACTION_AUTHENTICATOR_INTENT);
        }
        if (!any) return;
        final Thread t = new Thread(() -> {
            final AppAccounts store = instance();
            if (store == null) return;
            for (String type : store.authenticators().keySet()) BinderLink.ownAccountType(type);
        }, "a4l-accounts");
        t.setDaemon(true);
        t.start();
    }

    private static boolean mainProcess(String pkg) {
        return HostBootstrap.processName(pkg).equals(pkg);
    }

    // ── Whose account it is ──────────────────────────────────────────────────────────────────

    /** The authenticators the app's manifest declares, by account type. */
    private Map<String, Authenticator> authenticators() {
        synchronized (mEntries) {
            if (mAuthenticators != null) return mAuthenticators;
        }
        final Map<String, Authenticator> found = new LinkedHashMap<>();
        final List<String> names = new ArrayList<>();
        synchronized (HostBootstrap.sServiceActions) {
            for (Map.Entry<String, List<String>> e : HostBootstrap.sServiceActions.entrySet()) {
                if (e.getValue().contains(AccountManager.ACTION_AUTHENTICATOR_INTENT))
                    names.add(e.getKey());
            }
        }
        for (String name : names) {
            final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
            final Bundle meta = HostBootstrap.sServiceMeta.get(name);
            final int xml = meta == null ? 0
                    : meta.getInt(AccountManager.AUTHENTICATOR_META_DATA_NAME);
            if (d == null || !d.enabled() || xml == 0) continue;
            final AuthenticatorDescription a = describe(xml);
            if (a != null && !found.containsKey(a.type))
                found.put(a.type, new Authenticator(new ComponentName(mPackage, name), a));
        }
        synchronized (mEntries) {
            // Kept only once the manifest has been read; until then there are no Services.
            if (HostBootstrap.sManifestRead) mAuthenticators = found;
        }
        return found;
    }

    private AuthenticatorDescription describe(int resource) {
        final String ns = "http://schemas.android.com/apk/res/android";
        final android.content.res.Resources res = mContext.getResources();
        try (android.content.res.XmlResourceParser x = res.getXml(resource)) {
            for (int ev = x.getEventType(); ev != x.END_DOCUMENT; ev = x.next()) {
                if (ev != x.START_TAG) continue;
                if (!AccountManager.AUTHENTICATOR_ATTRIBUTES_NAME.equals(x.getName())) break;
                final int id = x.getAttributeResourceValue(ns, "accountType", 0);
                final String type = id != 0 ? res.getString(id)
                        : x.getAttributeValue(ns, "accountType");
                if (type == null || type.isEmpty()) break;
                return new AuthenticatorDescription(type, mPackage,
                        x.getAttributeResourceValue(ns, "label", 0),
                        x.getAttributeResourceValue(ns, "icon", 0),
                        x.getAttributeResourceValue(ns, "smallIcon", 0),
                        x.getAttributeResourceValue(ns, "accountPreferences", 0),
                        x.getAttributeBooleanValue(ns, "customTokens", false));
            }
            android.util.Log.w(TAG, "no account type in "
                    + res.getResourceName(resource));
        } catch (Exception e) {
            android.util.Log.w(TAG, "authenticator not read: " + e);
        }
        return null;
    }

    /** The other app that keeps the accounts of {@code type}; null when this one does. */
    private String elsewhere(String type) {
        if (type == null || authenticators().containsKey(type)) return null;
        final String owner = BinderLink.accountTypes().get(type);
        // This app's own by the broker, and not by its manifest: no longer its own.
        return mPackage.equals(owner) ? null : owner;
    }

    /** Whether {@code pkg} is signed as this app is. */
    private boolean sameSigner(String pkg) {
        return pkg != null && (pkg.equals(mPackage) || mContext.getPackageManager()
                .checkSignatures(mPackage, pkg) == PackageManager.SIGNATURE_MATCH);
    }

    // ── This app's calls ─────────────────────────────────────────────────────────────────────

    // IAccountManager's methods, by name; no two have the same.
    private static final Map<String, Method> sMethods = new HashMap<>();
    static {
        for (Method m : IAccountManager.class.getDeclaredMethods()) sMethods.put(m.getName(), m);
    }

    /** The account type a call is about, or null for a call about all of them. */
    private static String typeOf(Method m, Object[] a) {
        if (a == null) return null;
        for (Object arg : a) if (arg instanceof Account) return ((Account) arg).type;
        final Class<?>[] types = m.getParameterTypes();
        switch (m.getName()) {
            case "getAccountsAsUser":
            case "getAccountsByTypeForPackage":
            case "invalidateAuthToken":
                return (String) a[0];
            case "getAccountsAndVisibilityForPackage":
                return (String) a[1];
            default:
                // (response, type, ...)
                return types.length > 1 && types[0] == IAccountManagerResponse.class
                        && types[1] == String.class ? (String) a[1] : null;
        }
    }

    private Object call(Method m, Object[] a) throws Throwable {
        final String type = typeOf(m, a);
        final Caller me = new Caller(mPackage, android.os.Process.myUid(),
                android.os.Process.myPid(), true);
        switch (m.getName()) {
            case "getAccountsAsUser":
            case "getAccountsByTypeForPackage":
            case "getAccountsForPackage": {
                final List<Account> out = new ArrayList<>();
                if (type == null) out.addAll(Arrays.asList((Account[]) here(m, a, me)));
                for (String t : type != null ? Collections.singleton(type)
                        : BinderLink.accountTypes().keySet()) {
                    final String owner = elsewhere(t);
                    if (owner != null) out.addAll(listed(owner, t, type != null));
                    else if (type != null)
                        out.addAll(Arrays.asList((Account[]) here(m, a, me)));
                }
                return out.toArray(new Account[0]);
            }
            case "getAuthenticatorTypes": {
                final Map<String, AuthenticatorDescription> out = new LinkedHashMap<>();
                for (Map.Entry<String, String> e : BinderLink.accountTypes().entrySet())
                    out.put(e.getKey(), new AuthenticatorDescription(e.getKey(), e.getValue(), 0,
                            0, 0, 0, false));
                for (Authenticator own : authenticators().values())
                    out.put(own.description.type, own.description);
                return out.values().toArray(new AuthenticatorDescription[0]);
            }
            default: {
                final String owner = elsewhere(type);
                if (owner == null) return here(m, a, me);
                if (m.getName().startsWith("addAccount") && a != null && a.length > 0
                        && a[0] instanceof IAccountManagerResponse && questionOpen()) {
                    final Thread t = new Thread(() -> addAnswered(owner, type, m, a),
                            "a4l-accounts-add");
                    t.setDaemon(true);
                    t.start();
                    return null;
                }
                return ask(owner, m, a);
            }
        }
    }

    /**
     * A call on the accounts this app keeps. They are in its main process, and there alone: two
     * processes that each wrote the file would undo each other's changes.
     */
    private Object here(Method m, Object[] a, Caller me) throws Throwable {
        return mainProcess(mPackage) || !BinderLink.hasBroker() ? run(m, a, me)
                : ask(mPackage, m, a);
    }

    // ── The accounts kept here ───────────────────────────────────────────────────────────────

    /**
     * Makes a call on the accounts kept here for {@code who}. A caller that may not make it
     * gets the SecurityException Android gives it.
     */
    private Object run(Method m, Object[] a, Caller who) throws Exception {
        final String name = m.getName();
        switch (name) {
            // What any app may call: it is told of the accounts it may see, and no more.
            case "getAccountsAsUser":
                return accounts((String) a[0], who.pkg);
            case "getAccountsByTypeForPackage":
                // The app that keeps the accounts hears also of those the user has not let the
                // package see yet, as on Android: its chooser offers them. Play services found
                // none for LinkedIn and went on to add the account that was there. Not where it
                // is answering the package itself, which would be told their names unasked.
                return accounts((String) a[0], asked(who, (String) a[1]),
                        who.managed && answering((String) a[1]) == null);
            case "getAccountsForPackage":
                return accounts(null, asked(who, (String) a[0]));
            case "getAccountsAndVisibilityForPackage": {
                final String pkg = asked(who, (String) a[0]);
                final Map<Account, Integer> out = new LinkedHashMap<>();
                for (Account acct : accounts((String) a[1], pkg))
                    out.put(acct, visibility(acct, pkg));
                return out;
            }
            case "getAccountVisibility":
                return visibility((Account) a[0], asked(who, (String) a[1]));
            case "hasAccountAccess":
                return visible(visibility((Account) a[0], asked(who, (String) a[1])));
            case "addAccount":
            case "addAccountAsUser": {
                final Bundle options = options(a[5], who);
                authenticate((String) a[1], (IAccountManagerResponse) a[0], (Boolean) a[4], null,
                        (auth, to) -> auth.addAccount(to, (String) a[1], (String) a[2],
                                (String[]) a[3], options));
                return null;
            }
            case "getAuthTokenLabel":
                authenticate((String) a[1], (IAccountManagerResponse) a[0], false, null,
                        (auth, to) -> auth.getAuthTokenLabel(to, (String) a[2]));
                return null;
            case "getAccountsByFeatures":
            case "getAccountByTypeAndFeatures":
                byFeatures((IAccountManagerResponse) a[0], (String) a[1], (String[]) a[2],
                        accounts((String) a[1], who.pkg), name.equals("getAccountsByFeatures"));
                return null;
            case "hasFeatures": {
                final Account acct = seen(a[1], who);
                authenticate(acct.type, (IAccountManagerResponse) a[0], false, null,
                        (auth, to) -> auth.hasFeatures(to, acct, (String[]) a[2]));
                return null;
            }
            case "confirmCredentialsAsUser": {
                final Account acct = seen(a[1], who);
                authenticate(acct.type, (IAccountManagerResponse) a[0], (Boolean) a[3], null,
                        (auth, to) -> auth.confirmCredentials(to, acct, (Bundle) a[2]));
                return null;
            }
            case "registerAccountListener":
            case "unregisterAccountListener":
                return null;
            default:
                break;
        }
        if (!who.managed && !open(name, a, who)) throw new SecurityException(who.pkg + " (uid "
                + who.uid
                + ") may not call " + name + ": it is not signed as " + mPackage + " is");
        final Entry e;
        synchronized (mEntries) {
            e = a != null && a.length > 0 && a[0] instanceof Account ? mEntries.get(a[0]) : null;
        }
        switch (name) {
            case "getPackagesAndVisibilityForAccount":
                synchronized (mEntries) {
                    return e == null ? new HashMap<String, Integer>()
                            : new HashMap<>(e.visibility);
                }
            case "addAccountExplicitly":
                return add((Account) a[0], (String) a[1], (Bundle) a[2], null);
            case "addAccountExplicitlyWithVisibility":
                return add((Account) a[0], (String) a[1], (Bundle) a[2], (Map<?, ?>) a[3]);
            case "setAccountVisibility": {
                if (e == null || a[1] == null) return false;
                synchronized (mEntries) {
                    final Integer was = e.visibility.put((String) a[1], (Integer) a[2]);
                    if (a[2].equals(was)) return true;
                    save();
                }
                changed(e.account.type);
                return true;
            }
            case "removeAccountExplicitly":
                return remove((Account) a[0]);
            case "removeAccountAsUser":
                removeAsked((IAccountManagerResponse) a[0], (Account) a[1], (Boolean) a[2]);
                return null;
            case "getAuthToken":
                token((IAccountManagerResponse) a[0], (Account) a[1], (String) a[2],
                        (Boolean) a[3], (Boolean) a[4], options(a[5], who));
                return null;
            case "updateCredentials":
                authenticate(typeOf(m, a), (IAccountManagerResponse) a[0], (Boolean) a[3], null,
                        (auth, to) -> auth.updateCredentials(to, (Account) a[1], (String) a[2],
                                (Bundle) a[4]));
                return null;
            case "editProperties":
                authenticate((String) a[1], (IAccountManagerResponse) a[0], (Boolean) a[2], null,
                        (auth, to) -> auth.editProperties(to, (String) a[1]));
                return null;
            case "invalidateAuthToken": {
                // (accountType, authToken): the token goes from every account of the type.
                synchronized (mEntries) {
                    boolean gone = false;
                    for (Entry one : mEntries.values()) {
                        if (a[1] != null && one.account.type.equals(a[0]))
                            gone |= one.tokens.values().remove((String) a[1]);
                    }
                    if (gone) save();
                }
                return null;
            }
            default:
                break;
        }
        synchronized (mEntries) {
            switch (name) {
                case "getPassword":
                    return e != null ? e.password : null;
                case "setPassword":
                case "clearPassword":
                    if (e != null) {
                        e.password = a.length > 1 ? (String) a[1] : null;
                        // Android drops an account's tokens when its password changes.
                        e.tokens.clear();
                        save();
                    }
                    return null;
                case "getUserData":
                    return e != null ? e.userData.get((String) a[1]) : null;
                case "setUserData":
                    if (e != null && a[1] != null) {
                        put(e.userData, (String) a[1], (String) a[2]);
                        save();
                    }
                    return null;
                case "peekAuthToken":
                    return e != null ? e.tokens.get((String) a[1]) : null;
                case "setAuthToken":
                    if (e != null && a[1] != null) {
                        put(e.tokens, (String) a[1], (String) a[2]);
                        save();
                    }
                    return null;
                case "accountAuthenticated":
                case "someUserHasAccount":
                    return e != null;
                default:
                    break;
            }
        }
        // The rest that take a response are not done here: the caller's future ends and does
        // not wait forever.
        if (a != null && a.length > 0 && a[0] instanceof IAccountManagerResponse) {
            unsupported((IAccountManagerResponse) a[0], name + " is not supported");
            return null;
        }
        final Class<?> rt = m.getReturnType();
        if (rt == boolean.class) return Boolean.FALSE;
        if (rt == int.class) return 0;
        return null;
    }

    /**
     * Whether an app not signed as this one is may make one of the calls of those that are. A
     * token of an authenticator that keeps its tokens itself (customTokens): that is asked each
     * time, is told who asks, and decides, as on Android. Here the app has to see the account as
     * well. And it may have a token dropped, which it has to know for that.
     */
    private boolean open(String name, Object[] a, Caller who) {
        if (name.equals("invalidateAuthToken")) return true;
        if (!name.equals("getAuthToken")) return false;
        final Account account = seen(a[1], who);
        final Authenticator auth = authenticators().get(account.type);
        return auth != null && auth.description.customTokens;
    }

    /** The package a call asks about: an app that is not managed asks about itself alone. */
    private static String asked(Caller who, String pkg) {
        return who.managed && pkg != null ? pkg : who.pkg;
    }

    /** The account a call names, which the caller has to be able to see. */
    private Account seen(Object account, Caller who) {
        final Account a = (Account) account;
        if (a == null) throw new IllegalArgumentException("account is null");
        if (!who.managed && !visible(visibility(a, who.pkg)))
            throw new SecurityException("no such account for " + who.pkg);
        return a;
    }

    /** A call's options, with who makes it, which an authenticator may rely on. */
    private static Bundle options(Object given, Caller who) {
        final Bundle b = given != null ? new Bundle((Bundle) given) : new Bundle();
        b.putInt(AccountManager.KEY_CALLER_UID, who.uid);
        b.putInt(AccountManager.KEY_CALLER_PID, who.pid);
        b.putString(AccountManager.KEY_ANDROID_PACKAGE_NAME, who.pkg);
        return b;
    }

    private static boolean visible(int visibility) {
        return visibility == AccountManager.VISIBILITY_VISIBLE
                || visibility == AccountManager.VISIBILITY_USER_MANAGED_VISIBLE;
    }

    /**
     * Whether {@code pkg} sees the account, as AccountManager.VISIBILITY_*: what was set for it,
     * else visible to an app signed as this one is, else what was set for apps in general.
     */
    private int visibility(Account account, String pkg) {
        return visibility(account, pkg, true);
    }

    // `asks`: the package itself wants to know, and the user is asked.
    private int visibility(Account account, String pkg, boolean asks) {
        final Integer set, rest;
        synchronized (mEntries) {
            final Entry e = mEntries.get(account);
            if (e == null) return AccountManager.VISIBILITY_NOT_VISIBLE;
            if (mPackage.equals(pkg)) return AccountManager.VISIBILITY_VISIBLE;
            set = e.visibility.get(pkg);
            rest = e.visibility.get(AccountManager.PACKAGE_NAME_KEY_LEGACY_NOT_VISIBLE);
        }
        if (set != null && set != AccountManager.VISIBILITY_UNDEFINED) return set;
        if (sameSigner(pkg)) return AccountManager.VISIBILITY_VISIBLE;
        // An authenticator that hides its accounts from apps in general is not overruled.
        if (rest != null && rest != AccountManager.VISIBILITY_UNDEFINED
                && rest != AccountManager.VISIBILITY_USER_MANAGED_NOT_VISIBLE) return rest;
        if (HostPermissions.allowed(HostPermissions.ACCOUNTS, pkg))
            return AccountManager.VISIBILITY_USER_MANAGED_VISIBLE;
        if (asks) wanted(account.type, pkg);
        return AccountManager.VISIBILITY_USER_MANAGED_NOT_VISIBLE;
    }

    // The link to `pkg` while this thread answers a call of its, else null.
    private static BinderLink answering(String pkg) {
        final BinderLink from = BinderLink.answering();
        return from != null && pkg != null
                && pkg.equals(BinderLink.packageForUid(from.peerUid())) ? from : null;
    }

    // ── Asking the user ──────────────────────────────────────────────────────────────────────

    // In the app that keeps the accounts: the apps told that the user has to be asked, by the
    // link to the process that was told. Each is told once a run of its own; it keeps the
    // question until it is on the screen.
    private final Map<String, BinderLink> mWanting =
            new java.util.concurrent.ConcurrentHashMap<>();

    /**
     * {@code pkg} looked for accounts of {@code type} and was shown none. Its own process asks
     * the user, as with every permission. Only an app whose call is being answered is told: an
     * authenticator that goes through every app there is asks nobody anything.
     */
    private void wanted(String type, String pkg) {
        final BinderLink from = answering(pkg);
        if (from == null || type == null || !authenticators().containsKey(type)) return;
        // The answer goes into the store, and this app hears of it from there.
        HostPermissions.watchStore();
        if (mWanting.put(pkg, from) != from) from.tell(BinderLink.ROOT_ACCOUNTS_WANTED, type);
    }

    /** The store's answer for {@code pkg} is another now, in the app that keeps the accounts. */
    static void storeChanged(String pkg) {
        final AppAccounts store = sInstance;
        if (store == null || store.mWanting.remove(pkg) == null) return;
        final Thread t = new Thread(() -> {
            for (String type : store.authenticators().keySet()) store.changed(type);
        }, "a4l-accounts-answer");
        t.setDaemon(true);
        t.start();
    }

    // In the app that looked: 0 nothing to ask, 1 the user is to be asked, 2 is being asked, 3 has
    // been.
    private static final java.util.concurrent.atomic.AtomicInteger sQuestion =
            new java.util.concurrent.atomic.AtomicInteger();

    /** ROOT_ACCOUNTS_WANTED, from the app that keeps the accounts of {@code type}. */
    static void serveWanted(BinderLink link, String type) {
        // An app may have asked by a ContentProvider alone, and have no AccountManager yet.
        final AppAccounts store = AppServices.awaitApplication() ? instance() : null;
        final String owner = store == null ? null : store.elsewhere(type);
        if (owner == null || !owner.equals(BinderLink.packageForUid(link.peerUid()))) return;
        if (sQuestion.compareAndSet(0, 1))
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                if (HostBootstrap.onScreen()) resumed();
            });
    }

    /** An Activity of this app has been resumed: the user is there to be asked. Main thread. */
    static void resumed() {
        if (sQuestion.get() != 1 || !sQuestion.compareAndSet(1, 2)) return;
        final Context app = HostBootstrap.sAppContext;
        final Thread t = new Thread(() -> {
            try {
                HostPermissions.askAccounts(app, app.getPackageName());
            } finally {
                synchronized (sQuestion) {
                    sAnsweredAt = android.os.SystemClock.elapsedRealtime();
                    sQuestion.set(3);
                    sQuestion.notifyAll();
                }
            }
        }, "a4l-permission");
        t.setDaemon(true);
        t.start();
    }

    // When the user answered, and how long after it an app may still go by what it saw before.
    // Guarded by sQuestion; 0 once an addAccount has been measured by it.
    private static long sAnsweredAt;
    private static final long ANSWER_IS_NEWS_MS = 5000;
    // How long an app that is not on the screen, where nobody is asked, is kept waiting.
    private static final long UNASKED_MS = 5000;

    /** Whether this app has looked for accounts and may not know yet what the user says to it. */
    private static boolean questionOpen() {
        synchronized (sQuestion) {
            if (sQuestion.get() != 3) return sQuestion.get() != 0;
            final long at = sAnsweredAt;
            sAnsweredAt = 0;
            return at != 0
                    && android.os.SystemClock.elapsedRealtime() - at < ANSWER_IS_NEWS_MS;
        }
    }

    /**
     * An addAccount made while the user is asked whether this app may see the accounts there are.
     * It was shown none, and so wants one. If the user lets it see them, it gets the first of
     * those, and no sign-in for an account that is there already. Else one is added.
     */
    private void addAnswered(String owner, String type, Method m, Object[] a) {
        final IAccountManagerResponse to = (IAccountManagerResponse) a[0];
        try {
            synchronized (sQuestion) {
                final long until = android.os.SystemClock.elapsedRealtime() + UNASKED_MS;
                while (sQuestion.get() != 3) {
                    final long left = until - android.os.SystemClock.elapsedRealtime();
                    if (sQuestion.get() == 1 && left <= 0) break;
                    // The user takes the time they need.
                    sQuestion.wait(sQuestion.get() == 1 ? Math.min(left, 200) : 0);
                }
                sAnsweredAt = 0;
            }
            // The owner hears of the answer from the store, a moment later than this app.
            for (int i = 0; i < 15 && HostPermissions.allowed(HostPermissions.ACCOUNTS, mPackage);
                    i++) {
                final List<Account> now = fetch(BinderLink.accountsLink(type, owner), owner, type);
                if (now != null && !now.isEmpty()) {
                    tell(type, remember(type, now), now);
                    final Bundle b = new Bundle();
                    b.putString(AccountManager.KEY_ACCOUNT_NAME, now.get(0).name);
                    b.putString(AccountManager.KEY_ACCOUNT_TYPE, type);
                    result(to, b);
                    return;
                }
                Thread.sleep(200);
            }
            ask(owner, m, a);
        } catch (Throwable t) {
            error(to, AccountManager.ERROR_CODE_REMOTE_EXCEPTION, String.valueOf(t));
        }
    }

    /** An app is gone: which accounts kept here it was let see is forgotten, as on Android. */
    static void uninstalled(String pkg) {
        final AppAccounts store = mainProcess(HostBootstrap.sAppContext.getPackageName())
                ? instance() : null;
        if (store == null) return;
        synchronized (store.mEntries) {
            boolean had = false;
            for (Entry e : store.mEntries.values()) had |= e.visibility.remove(pkg) != null;
            if (had) store.save();
        }
    }

    private Account[] accounts(String type, String pkg) {
        return accounts(type, pkg, false);
    }

    private Account[] accounts(String type, String pkg, boolean unasked) {
        final List<Account> all = new ArrayList<>();
        synchronized (mEntries) {
            for (Account acct : mEntries.keySet())
                if (type == null || type.equals(acct.type)) all.add(acct);
        }
        all.removeIf(acct -> {
            final int v = visibility(acct, pkg, !unasked);
            return !visible(v)
                    && !(unasked && v == AccountManager.VISIBILITY_USER_MANAGED_NOT_VISIBLE);
        });
        return all.toArray(new Account[0]);
    }

    private boolean add(Account account, String password, Bundle extras, Map<?, ?> visibility) {
        if (account == null) return false;
        final Entry e = new Entry(account);
        e.password = password;
        if (extras != null) {
            for (String key : extras.keySet()) {
                // AccountManager documents the values as strings.
                final String value = extras.getString(key);
                if (value != null) e.userData.put(key, value);
            }
        }
        if (visibility != null) {
            for (Map.Entry<?, ?> v : visibility.entrySet())
                if (v.getKey() instanceof String && v.getValue() instanceof Integer)
                    e.visibility.put((String) v.getKey(), (Integer) v.getValue());
        }
        synchronized (mEntries) {
            if (mEntries.putIfAbsent(account, e) != null) return false;
            save();
        }
        changed(account.type);
        return true;
    }

    private boolean remove(Account account) {
        synchronized (mEntries) {
            if (account == null || mEntries.remove(account) == null) return false;
            save();
        }
        tellRemoved(account);
        changed(account.type);
        return true;
    }

    // What a receiver of android.accounts.action.ACCOUNT_REMOVED in this app is sent.
    private void tellRemoved(Account account) {
        broadcast(new Intent(AccountManager.ACTION_ACCOUNT_REMOVED)
                .putExtra(AccountManager.KEY_ACCOUNT_NAME, account.name)
                .putExtra(AccountManager.KEY_ACCOUNT_TYPE, account.type));
    }

    // In this app alone: the first is for AccountManager's listeners
    // (addOnAccountsUpdatedListener), the second for receivers of the app's own.
    private void tellChanged() {
        broadcast(new Intent(AccountManager.ACTION_VISIBLE_ACCOUNTS_CHANGED));
        broadcast(new Intent(AccountManager.LOGIN_ACCOUNTS_CHANGED_ACTION));
        AccountSync.accountsChanged();
    }

    private void broadcast(Intent intent) {
        try {
            mContext.sendBroadcast(intent.setPackage(mPackage));
        } catch (RuntimeException ex) {
            android.util.Log.w(TAG, intent.getAction() + " not sent: " + ex);
        }
    }

    /** The accounts of {@code type} kept here are others now: tells this app and the others. */
    private void changed(String type) {
        tellChanged();
        if (!authenticators().containsKey(type)) return;
        BinderLink.tellAll(BinderLink.ROOT_ACCOUNTS_CHANGED, type);
    }

    // ── Running an authenticator ─────────────────────────────────────────────────────────────

    private interface Ask {
        void of(IAccountAuthenticator auth, IAccountAuthenticatorResponse to)
                throws android.os.RemoteException;
    }

    /** What is done with an authenticator's result before its caller has it; null: nothing. */
    private interface Result {
        Bundle of(Bundle result);
    }

    private static void unsupported(IAccountManagerResponse to, String why) {
        error(to, AccountManager.ERROR_CODE_UNSUPPORTED_OPERATION, why);
    }

    private static void error(IAccountManagerResponse to, int code, String why) {
        if (to == null) return;
        try {
            to.onError(code, why);
        } catch (android.os.RemoteException e) {
            // The caller has ended.
        }
    }

    private static void result(IAccountManagerResponse to, Bundle result) {
        if (to == null) return;
        try {
            to.onResult(result);
        } catch (android.os.RemoteException e) {
            // The caller has ended.
        }
    }

    /**
     * Binds the authenticator for {@code type} and asks it, as AccountManagerService does. Its
     * answer goes to {@code to}. An answer that is an Intent to start (the sign-in's screen)
     * leaves it bound where the caller starts it ({@code launches}): what the user did there
     * is a second answer.
     */
    private void authenticate(String type, IAccountManagerResponse to, boolean launches,
            Result then, Ask ask) {
        final Authenticator a = type == null ? null : authenticators().get(type);
        if (a == null) {
            unsupported(to, "no authenticator for " + type);
            return;
        }
        final Session s = new Session(to, launches, then, ask);
        if (!s.watch()) return;
        // On a thread of its own: the authenticator is asked by this app, not by the app whose
        // call is being answered on this one.
        if (!mContext.bindService(new Intent(AccountManager.ACTION_AUTHENTICATOR_INTENT)
                .setComponent(a.service), Context.BIND_AUTO_CREATE, s.thread, s))
            s.onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, "cannot bind " + a.service);
    }

    private final class Session extends IAccountAuthenticatorResponse.Stub
            implements android.content.ServiceConnection {
        final IAccountManagerResponse to;
        final boolean launches;
        final Result then;
        final Ask ask;
        private boolean mDone;  // guarded by this
        final java.util.concurrent.Executor thread = r -> {
            final Thread t = new Thread(r, "a4l-authenticator");
            t.setDaemon(true);
            t.start();
        };

        Session(IAccountManagerResponse to, boolean launches, Result then, Ask ask) {
            this.to = to;
            this.launches = launches;
            this.then = then;
            this.ask = ask;
        }

        // Who asked has ended, and no answer is wanted: an authenticator whose screen was left
        // open would stay bound.
        private final android.os.IBinder.DeathRecipient mDied = this::close;

        /** Ends this when the caller does; false when it has. */
        boolean watch() {
            try {
                if (to != null) to.asBinder().linkToDeath(mDied, 0);
                return true;
            } catch (android.os.RemoteException e) {
                return false;
            }
        }

        /** Whether this is the answer that ends it. */
        private boolean close() {
            synchronized (this) {
                if (mDone) return false;
                mDone = true;
            }
            if (to != null) to.asBinder().unlinkToDeath(mDied, 0);
            try {
                mContext.unbindService(this);
            } catch (RuntimeException e) {
                android.util.Log.w(TAG, "authenticator not unbound: " + e);
            }
            return true;
        }

        @Override public void onServiceConnected(ComponentName name, android.os.IBinder binder) {
            try {
                ask.of(IAccountAuthenticator.Stub.asInterface(binder), this);
            } catch (android.os.RemoteException | RuntimeException e) {
                android.util.Log.w(TAG, name + ": " + e);
                onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, String.valueOf(e));
            }
        }

        @Override public void onNullBinding(ComponentName name) {
            onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, name + " gives no binder");
        }

        @Override public void onServiceDisconnected(ComponentName name) {
            onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, "disconnected");
        }

        @Override public void onResult(Bundle given) {
            final boolean screen = launches && given != null
                    && given.containsKey(AccountManager.KEY_INTENT);
            synchronized (this) {
                if (mDone) return;
            }
            if (!screen && !close()) return;
            if (given == null) {
                error(to, AccountManager.ERROR_CODE_INVALID_RESPONSE, "null bundle returned");
                return;
            }
            // An authenticator says what went wrong in the bundle, and that is an error.
            if (given.getInt(AccountManager.KEY_ERROR_CODE, -1) > 0
                    && !given.containsKey(AccountManager.KEY_INTENT)) {
                error(to, given.getInt(AccountManager.KEY_ERROR_CODE),
                        given.getString(AccountManager.KEY_ERROR_MESSAGE));
                return;
            }
            if (given.containsKey(AccountManager.KEY_INTENT)) nameScreen(given);
            final Bundle b = then == null || screen ? given : then.of(given);
            if (b != null) result(to, b);
        }

        // An authenticator may name its screen by an action alone (Play services does). Which
        // Activity takes it is known here, from this app's manifest, and not to the app that
        // is to start it.
        private void nameScreen(Bundle given) {
            final Intent screen = given.getParcelable(AccountManager.KEY_INTENT, Intent.class);
            final ComponentName takes = HostBootstrap.ownActivityFor(screen, false);
            if (takes != null) given.putParcelable(AccountManager.KEY_INTENT,
                    new Intent(screen).setComponent(takes));
        }

        @Override public void onRequestContinued() {}

        @Override public void onError(int code, String message) {
            if (close()) error(to, code, message);
        }
    }

    private void token(IAccountManagerResponse to, Account account, String tokenType,
            boolean notify, boolean launches, Bundle options) {
        final Authenticator a = authenticators().get(account.type);
        final Entry e;
        synchronized (mEntries) {
            e = mEntries.get(account);
            // One that keeps its tokens itself (customTokens) is asked each time.
            final String kept = e == null || (a != null && a.description.customTokens) ? null
                    : e.tokens.get(tokenType);
            if (kept != null) {
                final Bundle b = new Bundle();
                b.putString(AccountManager.KEY_AUTHTOKEN, kept);
                b.putString(AccountManager.KEY_ACCOUNT_NAME, account.name);
                b.putString(AccountManager.KEY_ACCOUNT_TYPE, account.type);
                result(to, b);
                return;
            }
        }
        if (notify) options.putBoolean(AccountManager.KEY_NOTIFY_ON_FAILURE, true);
        authenticate(account.type, to, launches, given -> {
            final String token = given.getString(AccountManager.KEY_AUTHTOKEN);
            if (token != null && e != null && !a.description.customTokens) {
                synchronized (mEntries) {
                    e.tokens.put(tokenType, token);
                    save();
                }
            }
            return given;
        }, (auth, r) -> auth.getAuthToken(r, account, tokenType, options));
    }

    /** removeAccount: gone once the authenticator allows it. */
    private void removeAsked(IAccountManagerResponse to, Account account, boolean launches) {
        final Result gone = given -> {
            if (given.containsKey(AccountManager.KEY_BOOLEAN_RESULT)
                    && !given.containsKey(AccountManager.KEY_INTENT)
                    && given.getBoolean(AccountManager.KEY_BOOLEAN_RESULT)) {
                final Bundle b = new Bundle();
                b.putBoolean(AccountManager.KEY_BOOLEAN_RESULT, remove(account));
                return b;
            }
            return given;
        };
        if (account == null || !authenticators().containsKey(account.type)) {
            final Bundle b = new Bundle();
            b.putBoolean(AccountManager.KEY_BOOLEAN_RESULT, remove(account));
            result(to, b);
            return;
        }
        authenticate(account.type, to, launches, gone,
                (auth, r) -> auth.getAccountRemovalAllowed(r, account));
    }

    /** The accounts that have all of {@code features}: each is asked about, one after another. */
    private void byFeatures(IAccountManagerResponse to, String type, String[] features,
            Account[] accounts, boolean all) {
        if (features == null || features.length == 0 || accounts.length == 0) {
            answer(to, Arrays.asList(accounts), all);
            return;
        }
        next(to, type, features, accounts, 0, new ArrayList<>(), all);
    }

    private void next(IAccountManagerResponse to, String type, String[] features,
            Account[] accounts, int at, List<Account> found, boolean all) {
        if (at == accounts.length) {
            answer(to, found, all);
            return;
        }
        authenticate(type, to, false, given -> {
            if (given.getBoolean(AccountManager.KEY_BOOLEAN_RESULT)) found.add(accounts[at]);
            next(to, type, features, accounts, at + 1, found, all);
            return null;
        }, (auth, r) -> auth.hasFeatures(r, accounts[at], features));
    }

    private static void answer(IAccountManagerResponse to, List<Account> found, boolean all) {
        final Bundle b = new Bundle();
        if (all) {
            b.putParcelableArray(AccountManager.KEY_ACCOUNTS, found.toArray(new Account[0]));
        } else if (found.size() == 1) {
            b.putString(AccountManager.KEY_ACCOUNT_NAME, found.get(0).name);
            b.putString(AccountManager.KEY_ACCOUNT_TYPE, found.get(0).type);
        }
        result(to, b);
    }

    // ── Over a link ──────────────────────────────────────────────────────────────────────────

    // ROOT_ACCOUNTS's answer: DONE is followed by what the call returns, DENIED by why.
    private static final int DONE = 0, DENIED = 1;

    /** Asks the app {@code owner}, which keeps the accounts, to make a call for this one. */
    private Object ask(String owner, Method m, Object[] a) throws Throwable {
        final BinderLink.AppLink app = BinderLink.appLink(owner);
        final IAccountManagerResponse to = a != null && a.length > 0
                && a[0] instanceof IAccountManagerResponse ? (IAccountManagerResponse) a[0] : null;
        if (to == null) {
            return send(app == null ? null : app.await(), owner, m, a);
        }
        final Relay relay = new Relay(to, owner);
        final Object[] sent = a.clone();
        sent[0] = relay;
        final Runnable ask = () -> {
            try {
                final BinderLink link = app == null ? null : app.await();
                if (link == null) relay.onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION,
                        owner + " is not running and cannot be started");
                else send(link, owner, m, sent);
            } catch (Throwable t) {
                relay.onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, String.valueOf(t));
            }
        };
        if (app != null && app.starting()) {
            final Thread t = new Thread(ask, "a4l-accounts-" + owner);
            t.setDaemon(true);
            t.start();
        } else {
            ask.run();
        }
        return null;
    }

    private Object send(BinderLink link, String owner, Method m, Object[] a) throws Throwable {
        final Class<?> rt = m.getReturnType();
        final Object none = rt == boolean.class ? (Object) false : rt == int.class ? (Object) 0
                : rt == Account[].class ? new Account[0] : rt == Map.class ? new HashMap<>()
                : null;
        if (link == null) return none;
        final Parcel d = Parcel.obtain();
        final Parcel r = Parcel.obtain();
        try {
            d.writeString(m.getName());
            final Class<?>[] types = m.getParameterTypes();
            for (int i = 0; i < types.length; i++) write(d, types[i], a[i]);
            if (!link.rootCall(BinderLink.ROOT_ACCOUNTS, d, r)) {
                if (a.length > 0 && a[0] instanceof Relay)
                    ((Relay) a[0]).onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION,
                            owner + " did not take " + m.getName());
                return none;
            }
            if (r.readInt() == DENIED) throw new SecurityException(r.readString());
            if (a.length > 0 && a[0] instanceof Relay) {
                ((Relay) a[0]).watch(r.readStrongBinder());
                return none;
            }
            return rt == void.class ? null : read(r, rt);
        } catch (android.os.RemoteException e) {
            if (a.length > 0 && a[0] instanceof Relay)
                ((Relay) a[0]).onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, owner
                        + " ended");
            return none;
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    /** ROOT_ACCOUNTS: a call on the accounts kept here, from another app or process. */
    static void serve(BinderLink link, Parcel data, Parcel reply) {
        final Method m = sMethods.get(data.readString());
        final AppAccounts store = AppServices.awaitApplication() ? instance() : null;
        if (m == null || store == null) {
            reply.writeInt(DENIED);
            reply.writeString("no such call");
            return;
        }
        final boolean own = link.peerUid() == android.os.Process.myUid();
        final String pkg = own ? store.mPackage : BinderLink.packageForUid(link.peerUid());
        try {
            if (pkg == null) throw new SecurityException("uid " + link.peerUid()
                    + " is no app known here");
            final Class<?>[] types = m.getParameterTypes();
            final Object[] a = new Object[types.length];
            for (int i = 0; i < a.length; i++) a[i] = store.read(data, types[i]);
            final String type = typeOf(m, a);
            // Only of the types this app has the authenticator for. What else it keeps is its own.
            if (!own && !store.authenticators().containsKey(type))
                throw new SecurityException(store.mPackage + " keeps no accounts of " + type
                        + " for other apps");
            final Object result = store.run(m, a, new Caller(pkg, link.peerUid(),
                    android.os.Binder.getCallingPid(), own || store.sameSigner(pkg)));
            reply.writeInt(DONE);
            // With a response, the answer comes later: what the caller is given here dies with
            // this app, and tells it that none will.
            if (a.length > 0 && a[0] instanceof IAccountManagerResponse)
                reply.writeStrongBinder(sAlive);
            else if (m.getReturnType() != void.class)
                write(reply, m.getReturnType(), result);
        } catch (Exception e) {
            android.util.Log.w(TAG, m.getName() + " for " + pkg + ": " + e);
            reply.setDataPosition(0);
            reply.setDataSize(0);
            reply.writeInt(DENIED);
            reply.writeString(e.getMessage());
        }
    }

    private static final android.os.IBinder sAlive = new android.os.Binder();

    // A value by the type IAccountManager declares for it. Nothing else is read: what comes
    // from another app does not say what it is.
    @SuppressWarnings("unchecked")
    private static void write(Parcel p, Class<?> type, Object v) {
        if (type == String.class) p.writeString((String) v);
        else if (type == String[].class) p.writeStringArray((String[]) v);
        else if (type == boolean.class) p.writeInt((Boolean) v ? 1 : 0);
        else if (type == int.class) p.writeInt((Integer) v);
        else if (type == Account.class) p.writeTypedObject((Account) v, 0);
        else if (type == Account[].class) p.writeTypedArray((Account[]) v, 0);
        else if (type == Bundle.class) p.writeBundle((Bundle) v);
        else if (type == IAccountManagerResponse.class)
            p.writeStrongBinder(v == null ? null : ((IAccountManagerResponse) v).asBinder());
        else if (type == android.os.UserHandle.class) return;  // there is one user
        else if (type == Map.class) {
            // By account, or by package.
            final Map<Object, Integer> m = v == null ? new HashMap<>() : (Map<Object, Integer>) v;
            p.writeInt(m.size());
            for (Map.Entry<Object, Integer> e : m.entrySet()) {
                final boolean account = e.getKey() instanceof Account;
                p.writeInt(account ? 1 : 0);
                if (account) p.writeTypedObject((Account) e.getKey(), 0);
                else p.writeString((String) e.getKey());
                p.writeInt(e.getValue());
            }
        } else throw new IllegalArgumentException("no " + type + " over a link");
    }

    private Object read(Parcel p, Class<?> type) {
        if (type == String.class) return p.readString();
        if (type == String[].class) return p.createStringArray();
        if (type == boolean.class) return p.readInt() != 0;
        if (type == int.class) return p.readInt();
        if (type == Account.class) return p.readTypedObject(Account.CREATOR);
        if (type == Account[].class) return p.createTypedArray(Account.CREATOR);
        if (type == Bundle.class) return p.readBundle(mContext.getClassLoader());
        if (type == IAccountManagerResponse.class)
            return IAccountManagerResponse.Stub.asInterface(p.readStrongBinder());
        if (type == android.os.UserHandle.class) return null;
        if (type == Map.class) {
            final int n = p.readInt();
            final Map<Object, Integer> m = new LinkedHashMap<>();
            for (int i = 0; i < n && p.dataAvail() > 0; i++) {
                final Object key = p.readInt() == 1 ? p.readTypedObject(Account.CREATOR)
                        : p.readString();
                m.put(key, p.readInt());
            }
            return m;
        }
        throw new IllegalArgumentException("no " + type + " over a link");
    }

    /** The owner's answer on its way to this app's caller. */
    private final class Relay extends IAccountManagerResponse.Stub {
        private IAccountManagerResponse mTo;  // null once ended; guarded by this
        private final String mOwner;
        private android.os.IBinder mAlive;
        private final android.os.IBinder.DeathRecipient mDied = () -> onError(
                AccountManager.ERROR_CODE_REMOTE_EXCEPTION, "the authenticator's app ended");

        Relay(IAccountManagerResponse to, String owner) {
            mTo = to;
            mOwner = owner;
        }

        synchronized void watch(android.os.IBinder alive) {
            if (mTo == null || alive == null) return;
            mAlive = alive;
            try {
                alive.linkToDeath(mDied, 0);
            } catch (android.os.RemoteException e) {
                onError(AccountManager.ERROR_CODE_REMOTE_EXCEPTION, mOwner + " ended");
            }
        }

        private synchronized IAccountManagerResponse end() {
            final IAccountManagerResponse to = mTo;
            mTo = null;
            if (mAlive != null) mAlive.unlinkToDeath(mDied, 0);
            mAlive = null;
            return to;
        }

        @Override public void onResult(Bundle given) {
            if (given == null) {
                onError(AccountManager.ERROR_CODE_INVALID_RESPONSE, "null bundle returned");
                return;
            }
            given.setClassLoader(mContext.getClassLoader());
            if (!given.containsKey(AccountManager.KEY_INTENT)) {
                result(end(), given);
                return;
            }
            // A screen of the owner's, which this app's AccountManager starts as this app. It
            // may be the owner's only: one that named this app would start a screen here that
            // other apps may not (AccountManagerService.checkKeyIntent).
            final Intent screen;
            try {
                screen = given.getParcelable(AccountManager.KEY_INTENT, Intent.class);
            } catch (RuntimeException e) {
                onError(AccountManager.ERROR_CODE_INVALID_RESPONSE, "no Intent in the result");
                return;
            }
            final ComponentName cn = screen == null ? null : screen.getComponent();
            if (cn == null || !mOwner.equals(cn.getPackageName())) {
                android.util.Log.w(TAG, mOwner + " asks to start " + cn + "; refused");
                onError(AccountManager.ERROR_CODE_INVALID_RESPONSE, "not a screen of "
                        + mOwner + "'s");
                return;
            }
            screen.removeFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION
                    | Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                    | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
                    | Intent.FLAG_GRANT_PREFIX_URI_PERMISSION);
            given.putParcelable(AccountManager.KEY_INTENT, screen);
            final IAccountManagerResponse to;
            synchronized (this) {
                to = mTo;  // what comes of the screen is another result
            }
            result(to, given);
        }

        @Override public void onError(int code, String message) {
            error(end(), code, message);
        }
    }

    // ── What other apps' accounts this app has seen ──────────────────────────────────────────

    /**
     * The accounts of {@code type} that {@code owner} shows this app. Where it has to be
     * started first, what it showed last, so that an app is not told it is signed out while
     * that takes place; it is told should they prove to be others.
     *
     * Without {@code start} an owner is asked only if it runs. A call for every account there is,
     * which the Play Store and Google Drive make when they start, would else start each app that
     * has an account type. One signed as this app is, whose accounts this app sees without
     * anybody having been asked, is started if it never answered.
     */
    private List<Account> listed(String owner, String type, boolean start) {
        if (!start) {
            final BinderLink link = BinderLink.accountsLink(type, owner);
            final List<Account> now = fetch(link, owner, type);
            if (now != null) {
                tell(type, remember(type, now), now);
                return now;
            }
            final List<Account> before = seen(type);
            if (before != null) return before;
            if (!sameSigner(owner)) return new ArrayList<>();
        }
        final BinderLink.AppLink app = BinderLink.appLink(owner);
        if (app != null && !app.starting()) {
            final List<Account> now = fetch(app.link, owner, type);
            if (now != null) {
                // The app may ask before it is told of a change: its listeners are told all
                // the same, since the notice that follows will find nothing new.
                tell(type, remember(type, now), now);
                return now;
            }
        }
        if (app != null && app.starting()) {
            final Thread t = new Thread(() -> refresh(app.await(), owner, type),
                    "a4l-accounts-" + owner);
            t.setDaemon(true);
            t.start();
        }
        final List<Account> before = seen(type);
        return before != null ? before : new ArrayList<>();
    }

    /** The accounts of {@code type} this app was last shown; null: it never was. */
    private List<Account> seen(String type) {
        synchronized (mSeen) {
            final List<String> names = mSeen.get(type);
            if (names == null) return null;
            final List<Account> out = new ArrayList<>();
            for (String name : names) out.add(new Account(name, type));
            return out;
        }
    }

    private List<Account> fetch(BinderLink link, String owner, String type) {
        if (link == null) return null;
        try {
            final Account[] got = (Account[]) send(link, owner,
                    sMethods.get("getAccountsAsUser"), new Object[]{type, 0, mPackage});
            // The owner answers for the one type it was asked for.
            final List<Account> out = new ArrayList<>();
            if (got != null)
                for (Account a : got) if (a != null && type.equals(a.type)) out.add(a);
            return out;
        } catch (Throwable t) {
            android.util.Log.w(TAG, owner + ": no accounts of " + type + ": " + t);
            return null;
        }
    }

    private void refresh(BinderLink link, String owner, String type) {
        final List<Account> now = fetch(link, owner, type);
        if (now == null) return;
        tell(type, remember(type, now), now);
    }

    /** Tells this app that {@code was} (names; null: nothing changed) has become {@code now}. */
    private void tell(String type, List<String> was, List<Account> now) {
        if (was == null) return;
        for (String name : was) {
            final Account gone = new Account(name, type);
            if (!now.contains(gone)) tellRemoved(gone);
        }
        tellChanged();
    }

    /** Keeps what was shown: the names kept before, where they were others, else null. */
    private List<String> remember(String type, List<Account> now) {
        final List<String> names = new ArrayList<>();
        for (Account a : now) names.add(a.name);
        synchronized (mSeen) {
            final List<String> had = mSeen.get(type);
            if (names.equals(had)) return null;
            final List<String> was = had != null ? had : Collections.emptyList();
            mSeen.put(type, names);
            final JSONObject o = new JSONObject();
            try {
                for (Map.Entry<String, List<String>> e : mSeen.entrySet())
                    o.put(e.getKey(), new JSONArray(e.getValue()));
                write(mSeenFile, o.toString());
            } catch (Exception ex) {
                android.util.Log.w(TAG, "not saved to " + mSeenFile + ": " + ex);
            }
            return was.equals(names) ? null : was;  // the first answer may be "none"
        }
    }

    /** ROOT_ACCOUNTS_CHANGED: another app's accounts of {@code type} are others now. */
    static void othersChanged(String type) {
        // Not asked for by this app yet: it has nothing to be told of.
        final AppAccounts store = sInstance;
        if (store == null || type == null) return;
        final Thread t = new Thread(() -> {
            final String owner = store.elsewhere(type);
            final BinderLink.AppLink app = owner == null ? null : BinderLink.appLink(owner);
            if (app != null) store.refresh(app.await(), owner, type);
        }, "a4l-accounts-changed");
        t.setDaemon(true);
        t.start();
    }

    private static void put(Map<String, String> map, String key, String value) {
        if (value == null) map.remove(key);
        else map.put(key, value);
    }

    private void load() {
        if (!mFile.isFile()) return;
        try {
            final JSONArray all = new JSONArray(new String(Files.readAllBytes(mFile.toPath()),
                    StandardCharsets.UTF_8));
            for (int i = 0; i < all.length(); i++) {
                final JSONObject o = all.getJSONObject(i);
                final Entry e = new Entry(new Account(o.getString("name"), o.getString("type")));
                e.password = o.isNull("password") ? null : o.getString("password");
                read(o.optJSONObject("userData"), e.userData);
                read(o.optJSONObject("tokens"), e.tokens);
                final JSONObject v = o.optJSONObject("visibility");
                if (v != null) {
                    for (java.util.Iterator<String> it = v.keys(); it.hasNext(); ) {
                        final String pkg = it.next();
                        e.visibility.put(pkg, v.getInt(pkg));
                    }
                }
                mEntries.put(e.account, e);
            }
        } catch (Exception ex) {
            // A file that does not parse is the same as no accounts: the app signs in again.
            mEntries.clear();
            android.util.Log.w(TAG, "accounts not read from " + mFile + ": " + ex);
        }
    }

    private void loadSeen() {
        if (!mSeenFile.isFile()) return;
        try {
            final JSONObject o = new JSONObject(new String(Files.readAllBytes(mSeenFile.toPath()),
                    StandardCharsets.UTF_8));
            for (java.util.Iterator<String> it = o.keys(); it.hasNext(); ) {
                final String type = it.next();
                final JSONArray names = o.getJSONArray(type);
                final List<String> list = new ArrayList<>();
                for (int i = 0; i < names.length(); i++) list.add(names.getString(i));
                mSeen.put(type, list);
            }
        } catch (Exception ex) {
            mSeen.clear();  // asked for again
            android.util.Log.w(TAG, "not read from " + mSeenFile + ": " + ex);
        }
    }

    private static void read(JSONObject from, Map<String, String> into) throws Exception {
        if (from == null) return;
        for (java.util.Iterator<String> it = from.keys(); it.hasNext(); ) {
            final String key = it.next();
            into.put(key, from.getString(key));
        }
    }

    // Called with mEntries held.
    private void save() {
        try {
            final JSONArray all = new JSONArray();
            for (Entry e : mEntries.values()) {
                final JSONObject o = new JSONObject();
                o.put("name", e.account.name);
                o.put("type", e.account.type);
                o.put("password", e.password != null ? e.password : JSONObject.NULL);
                o.put("userData", new JSONObject(e.userData));
                o.put("tokens", new JSONObject(e.tokens));
                o.put("visibility", new JSONObject(e.visibility));
                all.put(o);
            }
            write(mFile, all.toString());
        } catch (Exception ex) {
            android.util.Log.w(TAG, "accounts not saved to " + mFile + ": " + ex);
        }
    }

    // Written beside the file and renamed over it. The temporary file is made readable by the
    // owner alone before anything is written to it.
    private static void write(File file, String text) throws java.io.IOException {
        File tmp = null;
        try {
            tmp = File.createTempFile(".a4l_accounts", ".tmp", file.getParentFile());
            tmp.setReadable(false, false);
            tmp.setReadable(true, true);
            tmp.setWritable(false, false);
            tmp.setWritable(true, true);
            try (FileOutputStream os = new FileOutputStream(tmp)) {
                os.write(text.getBytes(StandardCharsets.UTF_8));
            }
            Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING,
                    StandardCopyOption.ATOMIC_MOVE);
            tmp = null;
        } finally {
            if (tmp != null) tmp.delete();
        }
    }
}
