// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture; Android SDK public API (android.app.job.JobScheduler,
// JobInfo, JobService, JobWorkItem, android.content.pm.PackageInstaller). No GPL-3.0 sources.
//
// An installer app: it schedules jobs, which a4l runs in its process, and installs APKs through
// PackageInstaller sessions. The APKs are the test's, in the directory ACL_TEST_APKS names. A
// thread walks through the cases and logs an "INSTALL:" line for each; the test reads them. The
// last is "INSTALL: PASS", after which the process exits 0. A case that throws logs
// "INSTALL: FAIL <why>" and exits 1. With ACL_TEST_PHASE=leave it makes one session, writes a
// file into it and exits, and with ACL_TEST_PHASE=find it looks for that session. With
// ACL_TEST_PHASE=watch it binds Watcher, which the manifest puts in the ":watch" process,
// installs once and asks Watcher what its session callback was told.
// With ACL_TEST_PHASE=open it asks for the launch intent of the package that run installed
// and starts it, and with ACL_TEST_PHASE=uninstall it uninstalls it, and tries a package
// another app installed. With ACL_TEST_PHASE=delete it installs the package again and
// removes it with PackageManager.deletePackage, as the Play Store does.
package com.acl.inst;

import android.app.Activity;
import android.app.Application;
import android.app.Service;
import android.app.PendingIntent;
import android.app.job.JobInfo;
import android.app.job.JobParameters;
import android.app.job.JobScheduler;
import android.app.job.JobService;
import android.app.job.JobWorkItem;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.content.pm.PackageInstaller;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.PersistableBundle;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    static final String TAG = "acl";
    static final String RESULT = "com.acl.inst.RESULT";
    static final String TARGET = "com.acl.target";
    // What the job services saw, for the thread that waits on it.
    static final LinkedBlockingQueue<String> sEvents = new LinkedBlockingQueue<>();
    static final Handler sMain = new Handler(Looper.getMainLooper());

    static void say(String line) {
        Log.i(TAG, "INSTALL: " + line);
    }

    static String next() throws InterruptedException {
        final String e = sEvents.poll(25, TimeUnit.SECONDS);
        return e != null ? e : "nothing";
    }

    /** Runs each job as its "how" extra says. */
    public static class Jobs extends JobService {
        static int starts;

        @Override public boolean onStartJob(final JobParameters params) {
            final String how = params.getExtras().getString("how", "");
            starts++;
            sEvents.add("start " + params.getJobId() + " " + how + " main="
                    + (Looper.myLooper() == Looper.getMainLooper())
                    + " expedited=" + params.isExpeditedJob());
            if (how.equals("now")) return false;
            if (how.equals("later")) {
                sMain.postDelayed(() -> jobFinished(params, false), 100);
            } else if (how.equals("again")) {
                // The first run asks for another; the second is the last.
                final boolean first = starts == 1;
                sMain.postDelayed(() -> jobFinished(params, first), 50);
            } else if (how.equals("work")) {
                new Thread(() -> {
                    final StringBuilder got = new StringBuilder();
                    for (JobWorkItem w; (w = params.dequeueWork()) != null; ) {
                        got.append(w.getIntent().getAction()).append('/')
                                .append(w.getDeliveryCount()).append(' ');
                        params.completeWork(w);
                    }
                    sEvents.add("work " + got.toString().trim());
                }).start();
            }
            // "hold": runs until it is stopped.
            return true;
        }

        @Override public boolean onStopJob(JobParameters params) {
            sEvents.add("stop " + params.getJobId());
            return false;
        }

        @Override public void onDestroy() {
            super.onDestroy();
            sEvents.add("destroyed");
        }
    }

    private JobInfo.Builder job(int id, String how) {
        final PersistableBundle extras = new PersistableBundle();
        extras.putString("how", how);
        return new JobInfo.Builder(id, new ComponentName(this, Jobs.class)).setExtras(extras);
    }

    private void jobs() throws Exception {
        final JobScheduler js = getSystemService(JobScheduler.class);
        say("jobs none at first=" + js.getAllPendingJobs().isEmpty());

        int r = js.schedule(job(1, "now").build());
        say("job now scheduled=" + r + " " + next() + " then " + next() + " pending="
                + (js.getPendingJob(1) != null));

        final long t0 = android.os.SystemClock.elapsedRealtime();
        r = js.schedule(job(2, "later").setMinimumLatency(400).build());
        final boolean listed = js.getPendingJob(2) != null && js.getAllPendingJobs().size() == 1;
        final String started = next();
        final boolean waited = android.os.SystemClock.elapsedRealtime() - t0 >= 400;
        say("job later scheduled=" + r + " listed=" + listed + " " + started + " waited="
                + waited + " then " + next() + " pending=" + (js.getPendingJob(2) != null));

        js.schedule(job(3, "hold").build());
        final String held = next();
        final boolean running = js.getPendingJob(3) != null;
        js.cancel(3);
        say("job held " + held + " listed while running=" + running + " cancelled " + next()
                + " then " + next() + " pending=" + (js.getPendingJob(3) != null));

        // Replaced before it is due: the first one never runs.
        js.schedule(job(4, "hold").setMinimumLatency(60000).build());
        js.schedule(job(4, "now").build());
        say("job replaced " + next() + " then " + next() + " left="
                + js.getAllPendingJobs().size());

        final JobInfo work = job(5, "work").build();
        js.enqueue(work, new JobWorkItem(new Intent("one")));
        js.enqueue(work, new JobWorkItem(new Intent("two")));
        // The work is done on a thread of the service's: its line and the service's end
        // come in either order.
        final String begun = next();
        String did = next();
        String after = next();
        if (did.equals("destroyed")) {
            did = after;
            after = "destroyed";
        }
        say("job work " + begun + " " + did + " then " + after + " pending="
                + (js.getPendingJob(5) != null));

        r = js.schedule(new JobInfo.Builder(6,
                new ComponentName(this, "com.acl.inst.NoSuchService")).build());
        say("job for an undeclared service=" + r);

        js.schedule(job(7, "hold").setMinimumLatency(60000).build());
        js.schedule(job(8, "hold").setMinimumLatency(60000).build());
        final int before = js.getAllPendingJobs().size();
        js.cancelAll();
        say("jobs cancelled all " + before + "->" + js.getAllPendingJobs().size());

        // A periodic job does not run when it is scheduled, and one due far off does not
        // keep a background app from ending, where a job to run once within the hour does. In a
        // process the broker lost, none that only waits does.
        sEvents.clear();
        final java.lang.reflect.Method keeps =
                Class.forName("org.acl.internal.AppJobs").getDeclaredMethod("keep",
                        boolean.class);
        keeps.setAccessible(true);
        js.schedule(job(10, "now").setPeriodic(60 * 60 * 1000L, 15 * 60 * 1000L).build());
        final String early = sEvents.poll(1500, TimeUnit.MILLISECONDS);
        final Object far = keeps.invoke(null, false);
        js.schedule(job(11, "hold").setMinimumLatency(60 * 60 * 1000L).build());
        final Object once = keeps.invoke(null, false);
        final Object lost = keeps.invoke(null, true);
        js.cancelAll();
        js.schedule(job(12, "hold").setMinimumLatency(2 * 60 * 60 * 1000L).build());
        final Object later = keeps.invoke(null, false);
        js.cancelAll();
        say("job periodic ran at once=" + (early != null) + " keeps the app=" + far
                + " one to run once in an hour keeps it=" + once + " without a broker=" + lost
                + " in two=" + later + " none=" + keeps.invoke(null, false));

        // Asks to run again: a second run after the backoff, ten seconds at the least.
        Jobs.starts = 0;
        sEvents.clear();
        final long t1 = android.os.SystemClock.elapsedRealtime();
        js.schedule(job(9, "again")
                .setBackoffCriteria(10000, JobInfo.BACKOFF_POLICY_LINEAR).build());
        final String one = next();
        final boolean kept = js.getPendingJob(9) != null;
        String two = next();
        if (two.equals("destroyed")) two = next();
        final long gap = android.os.SystemClock.elapsedRealtime() - t1;
        String end = next();
        say("job again " + one + " kept=" + kept + " " + two + " backoff="
                + (gap >= 10000 && gap < 20000) + " then " + end + " pending="
                + (js.getPendingJob(9) != null));
    }

    // ── Install sessions ─────────────────────────────────────────────────────────────────

    private final LinkedBlockingQueue<Intent> results = new LinkedBlockingQueue<>();
    private final StringBuffer told = new StringBuffer();
    private int codes = 100;

    private File apk(String name) {
        return new File(System.getenv("ACL_TEST_APKS"), name);
    }

    private void put(PackageInstaller.Session s, String as, File from) throws Exception {
        try (InputStream in = new FileInputStream(from);
                OutputStream out = s.openWrite(as, 0, from.length())) {
            final byte[] buf = new byte[4096];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            s.fsync(out);
        }
    }

    private PackageInstaller.SessionParams params(String pkg) {
        final PackageInstaller.SessionParams p = new PackageInstaller.SessionParams(
                PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        if (pkg != null) p.setAppPackageName(pkg);
        return p;
    }

    /** Commits and waits for the result: "status/package/session ok". */
    private String commit(PackageInstaller.Session s, int id) throws Exception {
        final PendingIntent pi = PendingIntent.getBroadcast(this, codes++,
                new Intent(RESULT).setPackage(getPackageName()),
                PendingIntent.FLAG_UPDATE_CURRENT | 0x02000000 /* FLAG_MUTABLE */);
        s.commit(pi.getIntentSender());
        s.close();
        final Intent i = results.poll(25, TimeUnit.SECONDS);
        if (i == null) return "no result";
        return i.getIntExtra(PackageInstaller.EXTRA_STATUS, -99) + "/"
                + i.getStringExtra(PackageInstaller.EXTRA_PACKAGE_NAME) + "/"
                + (i.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, -1) == id);
    }

    /** One session with the files given (stored name, file), committed. */
    private String install(String pkg, String... files) throws Exception {
        final PackageInstaller pi = getPackageManager().getPackageInstaller();
        final int id = pi.createSession(params(pkg));
        final PackageInstaller.Session s = pi.openSession(id);
        for (int i = 0; i < files.length; i += 2) put(s, files[i], apk(files[i + 1]));
        return commit(s, id);
    }

    private void sessions() throws Exception {
        final PackageInstaller pi = getPackageManager().getPackageInstaller();
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { results.add(i); }
        }, new IntentFilter(RESULT));
        pi.registerSessionCallback(new PackageInstaller.SessionCallback() {
            @Override public void onCreated(int id) { told.append('c'); }
            @Override public void onBadgingChanged(int id) { told.append('b'); }
            @Override public void onActiveChanged(int id, boolean active) {
                told.append(active ? 'A' : 'a');
            }
            @Override public void onProgressChanged(int id, float progress) {
                told.append('p');
            }
            @Override public void onFinished(int id, boolean success) {
                told.append(success ? 'F' : 'f');
            }
        }, sMain);

        // Two services the Play Store asks for after an install; neither is public API.
        String services;
        try {
            final Object rollbacks = getSystemService("rollback");
            final Object art = getPackageManager().getClass().getMethod("getArtManager")
                    .invoke(getPackageManager());
            services = "rollbacks=" + ((java.util.List<?>) rollbacks.getClass()
                    .getMethod("getAvailableRollbacks").invoke(rollbacks)).size()
                    + " profiling=" + art.getClass()
                            .getMethod("isRuntimeProfilingEnabled", int.class).invoke(art, 0);
        } catch (Exception | LinkageError e) {
            services = String.valueOf(e);
        }
        say("services " + services);
        say("sessions none at first=" + pi.getMySessions().isEmpty() + " unknown="
                + (pi.getSessionInfo(12345) == null));

        // With a broker (ACL_BROKER) a package the sessions install is installed to this
        // app's package manager too, and its receivers are told.
        final android.content.pm.PackageManager pm = getPackageManager();
        final boolean broker = System.getenv("ACL_BROKER") != null;
        final StringBuffer packages = new StringBuffer();
        final int[] firstUid = {-2};
        final IntentFilter changes = new IntentFilter(Intent.ACTION_PACKAGE_ADDED);
        changes.addAction(Intent.ACTION_PACKAGE_REPLACED);
        changes.addDataScheme("package");
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                if (!TARGET.equals(i.getData().getSchemeSpecificPart())) return;
                final boolean added = Intent.ACTION_PACKAGE_ADDED.equals(i.getAction());
                if (firstUid[0] == -2) firstUid[0] = i.getIntExtra(Intent.EXTRA_UID, -1);
                packages.append(added ? 'a' : 'r')
                        .append(i.getBooleanExtra(Intent.EXTRA_REPLACING, false) ? '+' : '-');
            }
        }, changes);
        if (broker) {
            boolean there = true;
            try {
                pm.getPackageInfo(TARGET, 0);
            } catch (android.content.pm.PackageManager.NameNotFoundException e) {
                there = false;
            }
            say("package before installed=" + there + " installer="
                    + pm.getInstallerPackageName(TARGET) + " listed="
                    + pm.getInstalledPackages(0).size());
        }

        final PackageInstaller.SessionParams p = params(TARGET);
        p.setSize(apk("base.apk").length());
        p.setAppLabel("Target");
        p.setInstallReason(4 /* INSTALL_REASON_USER */);
        final int id = pi.createSession(p);
        PackageInstaller.SessionInfo info = pi.getSessionInfo(id);
        say("session made id>0=" + (id > 0) + " info=" + info.getAppPackageName() + "/"
                + info.getAppLabel() + "/" + (info.getSize() == apk("base.apk").length()) + "/"
                + info.getInstallReason() + "/" + info.getInstallerPackageName() + " mine="
                + pi.getMySessions().size() + " all=" + pi.getAllSessions().size()
                + " active=" + info.isActive());

        final PackageInstaller.Session s = pi.openSession(id);
        String refused = "";
        for (String bad : new String[] {"../x.apk", "a/b.apk", "", ".."}) {
            try {
                s.openWrite(bad, 0, -1).close();
                refused += "taken ";
            } catch (IllegalArgumentException e) {
                refused += "refused ";
            }
        }
        say("session bad names " + refused.trim());

        final OutputStream open = s.openWrite("base.apk", 0, -1);
        String early;
        try {
            s.commit(PendingIntent.getBroadcast(this, codes++, new Intent(RESULT)
                    .setPackage(getPackageName()), 0x02000000).getIntentSender());
            early = "taken";
        } catch (SecurityException e) {
            early = "refused";
        }
        open.close();
        put(s, "base.apk", apk("base.apk"));
        put(s, "feature", apk("split.apk"));
        put(s, "base.dm", apk("base.dm"));
        s.setStagingProgress(0.5f);
        s.setStagingProgress(1f);
        info = pi.getSessionInfo(id);
        say("session staged names=" + Arrays.toString(s.getNames()) + " commit while open="
                + early + " progress=" + info.getProgress() + " active=" + info.isActive());
        say("session committed " + commit(s, id) + " gone="
                + (pi.getSessionInfo(id) == null));
        int uid = -1;
        if (broker) {
            final android.content.pm.PackageInfo got = pm.getPackageInfo(TARGET,
                    android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES);
            uid = pm.getPackageUid(TARGET, 0);
            boolean listed = false, apps = false;
            for (android.content.pm.PackageInfo p2 : pm.getInstalledPackages(0))
                listed |= TARGET.equals(p2.packageName);
            for (android.content.pm.ApplicationInfo a : pm.getInstalledApplications(0))
                apps |= TARGET.equals(a.packageName);
            say("package installed version=" + got.getLongVersionCode() + " uid="
                    + (uid > 10000 && uid == got.applicationInfo.uid) + " signers="
                    + got.signingInfo.getApkContentsSigners().length + " installer="
                    + pm.getInstallerPackageName(TARGET) + " source="
                    + pm.getInstallSourceInfo(TARGET).getInstallingPackageName() + " listed="
                    + listed + " apps=" + apps + " own installer="
                    + pm.getInstallerPackageName(getPackageName()));
            // The installed APK's digests, as Play services asks for each added package.
            final java.util.concurrent.LinkedBlockingQueue<java.util.List<
                    android.content.pm.ApkChecksum>> sums =
                    new java.util.concurrent.LinkedBlockingQueue<>();
            pm.requestChecksums(TARGET, false, android.content.pm.Checksum.TYPE_WHOLE_MD5
                    | android.content.pm.Checksum.TYPE_WHOLE_SHA256,
                    android.content.pm.PackageManager.TRUST_NONE, sums::add);
            final java.util.List<android.content.pm.ApkChecksum> had =
                    sums.poll(20, java.util.concurrent.TimeUnit.SECONDS);
            final java.security.MessageDigest sha =
                    java.security.MessageDigest.getInstance("SHA-256");
            sha.update(java.nio.file.Files.readAllBytes(
                    java.nio.file.Paths.get(got.applicationInfo.sourceDir)));
            final java.util.List<Integer> kinds = new java.util.ArrayList<>();
            boolean same = false;
            if (had != null) {
                for (android.content.pm.ApkChecksum c : had) {
                    kinds.add(c.getType());
                    if (c.getType() == android.content.pm.Checksum.TYPE_WHOLE_SHA256)
                        same = java.util.Arrays.equals(c.getValue(), sha.digest())
                                && c.getSplitName() == null;
                }
            }
            String unknown;
            try {
                pm.requestChecksums("com.acl.nosuch", false,
                        android.content.pm.Checksum.TYPE_WHOLE_MD5,
                        android.content.pm.PackageManager.TRUST_NONE, sums::add);
                unknown = "taken";
            } catch (android.content.pm.PackageManager.NameNotFoundException e) {
                unknown = "not found";
            }
            say("package checksums kinds=" + kinds + " sha256 same=" + same + " unknown="
                    + unknown);
        }
        String late;
        try {
            pi.openSession(id);
            late = "opened";
        } catch (SecurityException e) {
            late = "refused";
        }
        say("session after the install " + late);

        say("install unsigned " + install(TARGET, "base.apk", "unsigned.apk"));
        say("install not an apk " + install(TARGET, "base.apk", "junk.apk"));
        say("install of another package " + install("com.acl.other", "base.apk", "base.apk"));
        say("install two bases " + install(TARGET, "a.apk", "base.apk", "b.apk", "base.apk"));
        say("install a split alone " + install(TARGET, "s.apk", "split.apk"));
        say("install mixed signers " + install(TARGET, "a.apk", "base.apk", "s.apk",
                "split-other-signer.apk"));
        say("install a profile of no apk " + install(TARGET, "base.apk", "base.apk",
                "other.dm", "base.dm"));
        say("install a profile that is none " + install(TARGET, "base.apk", "base.apk",
                "base.dm", "junk.apk"));
        say("install nothing " + install(TARGET));
        say("install by another signer " + install(TARGET, "base.apk", "other-signer.apk"));
        say("install a lower version " + install(TARGET, "base.apk", "older.apk"));
        say("install a higher version " + install(null, "base.apk", "newer.apk"));
        say("install the same version again " + install(TARGET, "base.apk", "newer.apk"));

        if (broker) {
            say("package updated version=" + pm.getPackageInfo(TARGET, 0).getLongVersionCode()
                    + " same uid=" + (pm.getPackageUid(TARGET, 0) == uid));
        }
        // One version is installed: the update removed the one before it. A downgrade that
        // is asked for puts the lower version there alone, and the broker has that one.
        say("package versions " + versions());
        final PackageInstaller.SessionParams down = params(TARGET);
        final java.lang.reflect.Field flags = down.getClass().getField("installFlags");
        flags.setInt(down, flags.getInt(down) | 0x00000080 /* INSTALL_REQUEST_DOWNGRADE */);
        final int downId = pi.createSession(down);
        final PackageInstaller.Session ds = pi.openSession(downId);
        put(ds, "base.apk", apk("older.apk"));
        say("install a requested downgrade " + commit(ds, downId) + " versions=" + versions()
                + (broker ? " version=" + pm.getPackageInfo(TARGET, 0).getLongVersionCode()
                        : ""));
        // Two commits at once, each on a thread of the installer's: both are installed.
        final int[] ids = {pi.createSession(params(TARGET)), pi.createSession(params(TARGET))};
        final PackageInstaller.Session[] both = {pi.openSession(ids[0]), pi.openSession(ids[1])};
        for (PackageInstaller.Session b : both) put(b, "base.apk", apk("newer.apk"));
        for (PackageInstaller.Session b : both) {
            b.commit(PendingIntent.getBroadcast(this, codes++, new Intent(RESULT)
                    .setPackage(getPackageName()), 0x02000000).getIntentSender());
        }
        String together = "";
        for (int n = 0; n < 2; n++) {
            final Intent i = results.poll(25, TimeUnit.SECONDS);
            together += (i == null ? "none"
                    : String.valueOf(i.getIntExtra(PackageInstaller.EXTRA_STATUS, -99))) + " ";
        }
        for (PackageInstaller.Session b : both) b.close();
        say("install two at once " + together.trim() + " versions=" + versions());
        // Signers: one more signer than the installed version has is another signer, and a
        // key the installed one rotated to (APK Signature Scheme v3) is the same one.
        say("install by two signers " + install(TARGET, "base.apk", "two-signers.apk"));
        say("install by a rotated key " + install(TARGET, "base.apk", "rotated.apk")
                + " versions=" + versions());
        say("install by the key before it " + install(TARGET, "base.apk", "newest.apk"));
        // An installer names itself, as on Android: the hidden call the public one makes.
        String named;
        try {
            final java.lang.reflect.Field f = PackageInstaller.class.getDeclaredField("mInstaller");
            f.setAccessible(true);
            final Object raw = f.get(pi);
            raw.getClass().getMethod("createSession", PackageInstaller.SessionParams.class,
                    String.class, String.class, int.class)
                    .invoke(raw, params(TARGET), "com.android.vending", null, 0);
            named = "taken";
        } catch (java.lang.reflect.InvocationTargetException e) {
            named = e.getCause() instanceof SecurityException ? "refused"
                    : String.valueOf(e.getCause());
        }
        say("session in another installer's name " + named);
        final int dropped = pi.createSession(params(TARGET));
        final PackageInstaller.Session d = pi.openSession(dropped);
        put(d, "base.apk", apk("base.apk"));
        d.abandon();
        d.close();
        say("session abandoned gone=" + (pi.getSessionInfo(dropped) == null) + " left="
                + pi.getMySessions().size());
        // The callbacks come by the main thread: let what is queued there run.
        final CountDownLatch drained = new CountDownLatch(1);
        sMain.postDelayed(drained::countDown, 200);
        drained.await(5, TimeUnit.SECONDS);
        say("package broadcasts " + packages + " first uid="
                + (broker ? firstUid[0] == uid : firstUid[0] == -1));
        final String t = told.toString();
        say("session callbacks first=" + t.substring(0, Math.min(2, t.length())) + " progress="
                + (t.indexOf('p') > 0) + " succeeded=" + count(t, 'F') + " failed="
                + count(t, 'f') + " made=" + count(t, 'c'));
    }

    // The versions of the target in the package directory, sorted.
    private static String versions() {
        final String[] names = new File(System.getenv("ACL_PACKAGES_DIR"), TARGET).list();
        final java.util.List<String> out = new java.util.ArrayList<>();
        if (names != null) {
            for (String n : names) {
                if (!n.startsWith(".")) out.add(n);
            }
        }
        java.util.Collections.sort(out);
        return out.toString();
    }

    private static int count(String s, char c) {
        int n = 0;
        for (int i = 0; i < s.length(); i++) if (s.charAt(i) == c) n++;
        return n;
    }

    private void leave() throws Exception {
        final PackageInstaller pi = getPackageManager().getPackageInstaller();
        final PackageInstaller.SessionParams p = params(TARGET);
        p.setAppLabel("Left");
        final int id = pi.createSession(p);
        final PackageInstaller.Session s = pi.openSession(id);
        put(s, "base.apk", apk("base.apk"));
        s.close();
        say("left session " + id);
    }

    /**
     * Listens for session events in its own process. A call answers with the process name
     * and what it was told: c created, p progress, f+ or f- finished.
     */
    public static class Watcher extends Service {
        private final StringBuffer seen = new StringBuffer();

        @Override public void onCreate() {
            super.onCreate();
            getPackageManager().getPackageInstaller().registerSessionCallback(
                    new PackageInstaller.SessionCallback() {
                        @Override public void onCreated(int id) { seen.append('c'); }
                        @Override public void onBadgingChanged(int id) {}
                        @Override public void onActiveChanged(int id, boolean active) {}
                        @Override public void onProgressChanged(int id, float progress) {
                            seen.append('p');
                        }
                        @Override public void onFinished(int id, boolean success) {
                            seen.append(success ? "f+" : "f-");
                        }
                    }, sMain);
        }

        @Override public IBinder onBind(Intent i) {
            return new Binder() {
                @Override protected boolean onTransact(int code, Parcel data, Parcel reply,
                        int flags) {
                    if (code != FIRST_CALL_TRANSACTION) return false;
                    reply.writeString(Application.getProcessName());
                    reply.writeString(seen.toString());
                    return true;
                }
            };
        }
    }

    private void watch() throws Exception {
        final LinkedBlockingQueue<IBinder> bound = new LinkedBlockingQueue<>();
        sMain.post(() -> bindService(new Intent(this, Watcher.class), new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName n, IBinder b) {
                bound.add(b);
            }

            @Override public void onServiceDisconnected(ComponentName n) {}
        }, BIND_AUTO_CREATE));
        final IBinder watcher = bound.poll(60, TimeUnit.SECONDS);
        if (watcher == null) {
            say("watch: not bound");
            return;
        }
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { results.add(i); }
        }, new IntentFilter(RESULT));
        final PackageInstaller pi = getPackageManager().getPackageInstaller();
        final int id = pi.createSession(params(TARGET));
        final PackageInstaller.Session s = pi.openSession(id);
        put(s, "base.apk", apk("base.apk"));
        put(s, "base.dm", apk("base.dm"));
        s.setStagingProgress(0.5f);
        final String result = commit(s, id);
        // The events cross to the other process after the result is sent here.
        String where = "", seen = "";
        for (int n = 0; n < 100 && !seen.contains("f"); n++) {
            Thread.sleep(100);
            final Parcel d = Parcel.obtain();
            final Parcel r = Parcel.obtain();
            try {
                watcher.transact(IBinder.FIRST_CALL_TRANSACTION, d, r, 0);
                where = r.readString();
                seen = r.readString();
            } finally {
                d.recycle();
                r.recycle();
            }
        }
        say("watch " + result + " in " + where + " created=" + seen.startsWith("c")
                + " progress=" + seen.contains("p") + " finished="
                + seen.substring(seen.indexOf('f') < 0 ? seen.length() : seen.indexOf('f'))
                + " here=" + Application.getProcessName());
    }

    private void open() throws Exception {
        final Intent launch = getPackageManager().getLaunchIntentForPackage(TARGET);
        say("open intent " + (launch == null ? null : launch.getComponent().flattenToString())
                + " none for another="
                + (getPackageManager().getLaunchIntentForPackage("com.acl.none") == null));
        if (launch == null) return;
        final android.content.pm.ResolveInfo ri = getPackageManager().resolveActivity(launch, 0);
        final Intent other = new Intent(launch).setClassName(TARGET, TARGET + ".Other");
        say("open resolves " + (ri == null ? null : ri.activityInfo.packageName + "/"
                + ri.activityInfo.name + " exported=" + ri.activityInfo.exported)
                + " listed=" + getPackageManager().queryIntentActivities(launch, 0).size()
                + " by package=" + (getPackageManager().resolveActivity(new Intent(
                        Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER)
                        .setPackage(TARGET), 0) != null)
                + " another class=" + (getPackageManager().resolveActivity(other, 0) != null));
        // The target's services, as a client library looks one up before it binds.
        say("open services " + services(new Intent(TARGET + ".BIND").setPackage(TARGET))
                + " by class=" + services(new Intent().setClassName(TARGET, TARGET + ".Named"))
                + " resolved=" + (getPackageManager().resolveService(
                        new Intent(TARGET + ".BIND").setPackage(TARGET), 0) != null)
                + " hidden=" + services(new Intent(TARGET + ".HIDDEN").setPackage(TARGET))
                + " unfiltered=" + services(
                        new Intent().setClassName(TARGET, TARGET + ".Plain"))
                + " no action=" + services(new Intent(TARGET + ".NONE").setPackage(TARGET))
                + " not installed=" + services(
                        new Intent(TARGET + ".BIND").setPackage("com.acl.none")));
        say("open bind gone=" + bind("com.acl.gone") + " junk=" + bind("com.acl.junk"));
        final CountDownLatch started = new CountDownLatch(1);
        sMain.post(() -> {
            startActivity(launch);
            started.countDown();
        });
        say("open started=" + started.await(30, TimeUnit.SECONDS));
        // The broker starts the app; its Activity logs from there.
        Thread.sleep(2000);
    }

    /** Asks for an uninstall and waits for the result: "status/package". */
    private String uninstallOf(String pkg) throws Exception {
        final PendingIntent pi = PendingIntent.getBroadcast(this, codes++,
                new Intent(RESULT).setPackage(getPackageName()),
                PendingIntent.FLAG_UPDATE_CURRENT | 0x02000000 /* FLAG_MUTABLE */);
        getPackageManager().getPackageInstaller().uninstall(pkg, pi.getIntentSender());
        final Intent i = results.poll(40, TimeUnit.SECONDS);
        if (i == null) return "no result";
        return i.getIntExtra(PackageInstaller.EXTRA_STATUS, -99) + "/"
                + i.getStringExtra(PackageInstaller.EXTRA_PACKAGE_NAME);
    }

    private boolean installed(String pkg) {
        try {
            return getPackageManager().getPackageInfo(pkg, 0) != null;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    /** As installed(), by PackageManager.getApplicationInfo. */
    private boolean known(String pkg) {
        try {
            return getPackageManager().getApplicationInfo(pkg, 0) != null;
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            return false;
        }
    }

    private void uninstall() throws Exception {
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { results.add(i); }
        }, new IntentFilter(RESULT));
        final LinkedBlockingQueue<Intent> gone = new LinkedBlockingQueue<>();
        final IntentFilter removed = new IntentFilter(Intent.ACTION_PACKAGE_REMOVED);
        removed.addDataScheme("package");
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { gone.add(i); }
        }, removed);
        final boolean before = installed(TARGET) && known(TARGET);
        say("uninstall of another's " + uninstallOf("com.acl.byother"));
        final String result = uninstallOf(TARGET);
        final Intent g = gone.poll(10, TimeUnit.SECONDS);
        say("uninstall " + result + " before=" + before + " after=" + installed(TARGET)
                + " known=" + known(TARGET) + " intent=" + (getPackageManager().getLaunchIntentForPackage(TARGET) != null)
                + " removed=" + (g != null && g.getData() != null
                        && TARGET.equals(g.getData().getSchemeSpecificPart())
                        && g.getBooleanExtra(Intent.EXTRA_DATA_REMOVED, false))
                + " again " + uninstallOf(TARGET));
    }

    /** PackageManager.deletePackage, which is hidden: "code" from its observer. */
    private String deleteOf(String pkg) throws Exception {
        final LinkedBlockingQueue<String> told = new LinkedBlockingQueue<>();
        final Class<?> iface = Class.forName("android.content.pm.IPackageDeleteObserver");
        final Object observer = java.lang.reflect.Proxy.newProxyInstance(
                getClassLoader(), new Class<?>[] {iface}, (proxy, method, args) -> {
                    if (method.getName().equals("packageDeleted")) told.add(args[0] + "/" + args[1]);
                    return null;
                });
        getPackageManager().getClass().getMethod("deletePackage", String.class, iface, int.class)
                .invoke(getPackageManager(), pkg, observer, 0);
        final String got = told.poll(40, TimeUnit.SECONDS);
        return got == null ? "no result" : got;
    }

    private void delete() throws Exception {
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { results.add(i); }
        }, new IntentFilter(RESULT));
        final String put = install(TARGET, "base.apk", "base.apk");
        final boolean before = installed(TARGET);
        say("delete after install " + put + ": " + deleteOf(TARGET) + " before=" + before + " after=" + installed(TARGET)
                + " again " + deleteOf(TARGET));
    }

    /** Binds to a Service of {@code pkg}: "false", or "true/" and what the connection heard. */
    private String bind(String pkg) throws Exception {
        final CountDownLatch heard = new CountDownLatch(1);
        final String[] what = { "silent" };
        final android.content.ServiceConnection conn = new android.content.ServiceConnection() {
            @Override public void onServiceConnected(android.content.ComponentName n,
                    android.os.IBinder b) {
                what[0] = "connected";
                heard.countDown();
            }
            @Override public void onServiceDisconnected(android.content.ComponentName n) {}
            @Override public void onBindingDied(android.content.ComponentName n) {
                what[0] = "died";
                heard.countDown();
            }
        };
        if (!bindService(new Intent(pkg + ".BIND").setPackage(pkg), conn, BIND_AUTO_CREATE))
            return "false";
        heard.await(60, TimeUnit.SECONDS);
        return "true/" + what[0];
    }

    private String services(Intent intent) {
        final StringBuilder sb = new StringBuilder("[");
        for (android.content.pm.ResolveInfo ri
                : getPackageManager().queryIntentServices(intent, 0)) {
            if (sb.length() > 1) sb.append(',');
            sb.append(ri.serviceInfo.packageName).append('/').append(ri.serviceInfo.name)
                    .append(ri.serviceInfo.exported ? "" : " unexported");
        }
        return sb.append(']').toString();
    }

    private void find() throws Exception {
        final PackageInstaller pi = getPackageManager().getPackageInstaller();
        final java.util.List<PackageInstaller.SessionInfo> mine = pi.getMySessions();
        if (mine.size() != 1) {
            say("found sessions " + mine.size());
            return;
        }
        final PackageInstaller.SessionInfo info = mine.get(0);
        final PackageInstaller.Session s = pi.openSession(info.getSessionId());
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { results.add(i); }
        }, new IntentFilter(RESULT));
        say("found session " + info.getSessionId() + " " + info.getAppPackageName() + "/"
                + info.getAppLabel() + " names=" + Arrays.toString(s.getNames())
                + " committed " + commit(s, info.getSessionId()));
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final String phase = System.getenv("ACL_TEST_PHASE");
        new Thread(() -> {
            try {
                if ("leave".equals(phase)) {
                    leave();
                } else if ("find".equals(phase)) {
                    find();
                } else if ("watch".equals(phase)) {
                    watch();
                } else if ("open".equals(phase)) {
                    open();
                } else if ("uninstall".equals(phase)) {
                    uninstall();
                } else if ("delete".equals(phase)) {
                    delete();
                } else if ("refused".equals(phase)) {
                    registerReceiver(new BroadcastReceiver() {
                        @Override public void onReceive(Context c, Intent i) { results.add(i); }
                    }, new IntentFilter(RESULT));
                    say("install not allowed " + install(TARGET, "base.apk", "base.apk")
                            + " uninstall not allowed " + uninstallOf(TARGET));
                } else if ("update".equals(phase)) {
                    registerReceiver(new BroadcastReceiver() {
                        @Override public void onReceive(Context c, Intent i) { results.add(i); }
                    }, new IntentFilter(RESULT));
                    say("update " + install(TARGET, "base.apk", "update.apk"));
                } else {
                    jobs();
                    sessions();
                }
                say("PASS");
                System.exit(0);
            } catch (Throwable t) {
                Log.e(TAG, "INSTALL: FAIL " + t, t);
                System.exit(1);
            }
        }, "cases").start();
    }
}
