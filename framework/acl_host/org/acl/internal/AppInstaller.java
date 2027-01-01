// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.content.pm.IPackageInstaller,
// IPackageInstallerSession and IPackageInstallerCallback as AOSP's frameworks/base
// declares them (Apache-2.0), and PackageInstaller's sessions, their results and their
// callbacks as the Android SDK documents them. No GPL-3.0 sources.
package org.acl.internal;

import android.content.Context;
import android.content.Intent;
import android.content.IntentSender;
import android.content.pm.Checksum;
import android.content.pm.DataLoaderParamsParcel;
import android.content.pm.IOnChecksumsReadyListener;
import android.content.pm.IPackageInstaller;
import android.content.pm.IPackageInstallerCallback;
import android.content.pm.IPackageInstallerSession;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageInstaller.SessionInfo;
import android.content.pm.PackageInstaller.SessionParams;
import android.content.pm.ParceledListSlice;
import android.content.pm.SigningDetails;
import android.content.pm.VersionedPackage;
import android.content.pm.parsing.ApkLite;
import android.content.pm.parsing.ApkLiteParseUtils;
import android.content.pm.parsing.result.ParseResult;
import android.content.pm.parsing.result.ParseTypeImpl;
import android.graphics.Bitmap;
import android.os.FileBridge;
import android.os.ParcelFileDescriptor;
import android.system.Os;
import android.system.OsConstants;
import android.util.apk.ApkSignatureVerifier;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Properties;
import java.util.Set;

/**
 * The app's install sessions. a4l answered PackageInstaller with a service that did
 * nothing: createSession gave session 0 and openSession gave nothing, at which an app store
 * stops before it downloads anything. Here a session is real: it has an id, takes the
 * APKs an installer writes into it, reports its details and progress, and on commit checks
 * the set and puts it in a4l's package directory, then tells the installer the result.
 *
 * <p>A session's files are staged in the installing app's own data directory, with the
 * session's details beside them, so a session outlives the process that made it and
 * another process of the app finds it. A session nobody committed is dropped after three
 * days, as on Android.
 *
 * <p>What commit checks: every file is an APK of one package and one version, one of them
 * the base, or the dex metadata (.dm) of one of them, which is kept beside it; each carries a valid APK signature, all by one signer; a package that is in
 * the directory already is replaced only by the same signer and not by a lower version.
 * The files are checked after they have left the session, so what is installed is what
 * was checked. The set then goes to {@code <packages>/<package>/<version code>/} as
 * base.apk and split_<name>.apk with a description beside them, put in place by one
 * rename. {@code <packages>} is $ACL_PACKAGES_DIR, or $XDG_DATA_HOME/a4l/packages; one
 * install is made in it at a time.
 *
 * <p>The package is then installed to every app that runs with the broker, which reads
 * the directory (src/broker/installed.h), and the installing app's own receivers get
 * ACTION_PACKAGE_ADDED (and ACTION_PACKAGE_REPLACED for an update).
 *
 * <p>Uninstalling is the broker's to do, for the app that installed the package
 * ({@link #uninstall}).
 *
 * <p>What is not done yet: other apps' receivers get no package broadcast. Sessions that
 * add splits to an installed package (MODE_INHERIT_EXISTING), staged, multi-package and
 * streamed sessions are refused.
 */
final class AppInstaller extends IPackageInstaller.Stub {
    private static final String TAG = "acl.install";
    private static final String STAGE_DIR = "install_sessions";
    private static final String DETAILS = "session.properties";
    private static final String DM = ".dm";
    private static final long MAX_AGE_MS = 3L * 24 * 60 * 60 * 1000;
    private static final int MAX_SESSIONS = 256;

    private static AppInstaller sInstance;

    /** The app's PackageInstaller, over the one AppInstaller of the process. */
    static synchronized PackageInstaller packageInstaller(String pkg) {
        if (sInstance == null) sInstance = new AppInstaller(pkg);
        return new PackageInstaller(sInstance, pkg, null, 0);
    }

    /** Whether a session is open, being written or being committed: the app is not idle. */
    static boolean busy() {
        final AppInstaller i;
        synchronized (AppInstaller.class) {
            i = sInstance;
        }
        if (i == null) return false;
        synchronized (i) {
            for (Session s : i.sessions.values()) {
                if (s.opens > 0 || s.committing || !s.bridges.isEmpty()) return true;
            }
        }
        return false;
    }

    private final String pkg;
    private final Map<Integer, Session> sessions = new HashMap<>();  // guarded by this
    private final List<IPackageInstallerCallback> callbacks = new ArrayList<>();
    private final SecureRandom random = new SecureRandom();
    private boolean loaded;

    private AppInstaller(String pkg) {
        this.pkg = pkg;
    }

    // ── Where things are ─────────────────────────────────────────────────────────────────

    private static Context context() {
        final Context c = HostBootstrap.sAppContext;
        if (c == null) throw new IllegalStateException("no app context yet");
        return c;
    }

    private static File stageRoot() {
        return new File(context().getDataDir(), STAGE_DIR);
    }

    /** The directory installed packages are put in. */
    static File packagesDir() {
        final String set = System.getenv("ACL_PACKAGES_DIR");
        if (set != null && !set.isEmpty()) return new File(set);
        String base = System.getenv("XDG_DATA_HOME");
        if (base == null || base.isEmpty()) {
            String home = System.getProperty("user.home");
            if (home == null || home.isEmpty()) home = System.getenv("HOME");
            if (home == null || home.isEmpty()) throw new IllegalStateException("no home");
            base = home + "/.local/share";
        }
        return new File(base, "a4l/packages");
    }

    // ── Sessions ─────────────────────────────────────────────────────────────────────────

    /** One session. Its fields are guarded by the AppInstaller. */
    private final class Session extends IPackageInstallerSession.Stub {
        final int id;
        final SessionParams params;
        final String installer;
        final File dir;
        final long created;
        long updated;
        float clientProgress;
        float progress;
        float reportedProgress = -1;
        int opens;
        boolean sealed;
        boolean committing;
        boolean finished;
        boolean replacing;  // the install put a package in place of one that was there
        final List<FileBridge> bridges = new ArrayList<>();

        Session(int id, SessionParams params, String installer, File dir, long created) {
            this.id = id;
            this.params = params;
            this.installer = installer;
            this.dir = dir;
            this.created = created;
            this.updated = created;
        }

        private void assertOpenLocked(String what) {
            if (finished) throw new SecurityException(what + " not allowed after the session ended");
            if (sealed) throw new SecurityException(what + " not allowed after commit");
        }

        private File fileLocked(String name) {
            // A name is one path component: nothing that leaves the session's directory.
            if (name == null || name.isEmpty() || name.length() > 255 || name.equals(".")
                    || name.equals("..") || name.indexOf('/') >= 0 || name.indexOf('\0') >= 0
                    || name.equals(DETAILS))
                throw new IllegalArgumentException("Invalid name: " + name);
            return new File(dir, name);
        }

        private void progressLocked() {
            progress = Math.max(0f, Math.min(clientProgress * 0.8f, 0.8f));
            updated = System.currentTimeMillis();
        }

        @Override public void setClientProgress(float p) {
            synchronized (AppInstaller.this) {
                clientProgress = p;
                progressLocked();
            }
            tellProgress(this);
        }

        @Override public void addClientProgress(float p) {
            synchronized (AppInstaller.this) {
                clientProgress += p;
                progressLocked();
            }
            tellProgress(this);
        }

        @Override public String[] getNames() {
            synchronized (AppInstaller.this) {
                return stagedNames(dir);
            }
        }

        @Override public ParcelFileDescriptor openWrite(String name, long offsetBytes,
                long lengthBytes) {
            try {
                final FileBridge bridge;
                synchronized (AppInstaller.this) {
                    assertOpenLocked("openWrite");
                    final File target = fileLocked(name);
                    // Room for what is to come, and as much again for the move at commit
                    // should the package directory be on another file system.
                    if (lengthBytes > 0 && dir.getUsableSpace() < lengthBytes)
                        throw new IOException("Not enough space for " + lengthBytes + " bytes");
                    final ParcelFileDescriptor pfd = ParcelFileDescriptor.open(target,
                            ParcelFileDescriptor.MODE_CREATE | ParcelFileDescriptor.MODE_READ_WRITE);
                    try {
                        Os.chmod(target.getAbsolutePath(), 0600);
                        if (offsetBytes > 0)
                            Os.lseek(pfd.getFileDescriptor(), offsetBytes, OsConstants.SEEK_SET);
                    } catch (Exception e) {
                        pfd.close();
                        throw new IOException("openWrite " + name + ": " + e);
                    }
                    bridge = new FileBridge();
                    bridge.setTargetFile(pfd);
                    bridge.start();
                    bridges.add(bridge);
                    updated = System.currentTimeMillis();
                }
                return bridge.getClientSocket();
            } catch (IOException e) {
                throw android.util.ExceptionUtils.wrap(e);
            }
        }

        @Override public ParcelFileDescriptor openRead(String name) {
            try {
                synchronized (AppInstaller.this) {
                    if (finished) throw new SecurityException("openRead after the session ended");
                    return ParcelFileDescriptor.open(fileLocked(name),
                            ParcelFileDescriptor.MODE_READ_ONLY);
                }
            } catch (IOException e) {
                throw android.util.ExceptionUtils.wrap(e);
            }
        }

        @Override public void write(String name, long offsetBytes, long lengthBytes,
                ParcelFileDescriptor fd) {
            if (fd == null) throw new IllegalArgumentException("fd is null");
            final File target;
            synchronized (AppInstaller.this) {
                assertOpenLocked("write");
                target = fileLocked(name);
            }
            try (ParcelFileDescriptor in = fd;
                    InputStream src = new FileInputStream(in.getFileDescriptor());
                    java.io.RandomAccessFile dst = new java.io.RandomAccessFile(target, "rw")) {
                Os.chmod(target.getAbsolutePath(), 0600);
                dst.seek(Math.max(0, offsetBytes));
                final byte[] buf = new byte[64 * 1024];
                long left = lengthBytes > 0 ? lengthBytes : Long.MAX_VALUE;
                while (left > 0) {
                    final int n = src.read(buf, 0, (int) Math.min(buf.length, left));
                    if (n < 0) break;
                    dst.write(buf, 0, n);
                    left -= n;
                }
                dst.getFD().sync();
            } catch (IOException e) {
                throw android.util.ExceptionUtils.wrap(e);
            } catch (android.system.ErrnoException e) {
                throw android.util.ExceptionUtils.wrap(new IOException(e.toString()));
            }
        }

        @Override public void removeSplit(String splitName) {
            throw new IllegalStateException("a4l: sessions that change an installed package"
                    + " are not supported");
        }

        @Override public void stageViaHardLink(String target) {
            throw new SecurityException("link-based installs are not allowed");
        }

        @Override public void setChecksums(String name, Checksum[] checksums, byte[] signature) {
            // Checked by nothing: a4l verifies the APK signature itself at commit.
        }

        @Override public void requestChecksums(String name, int optional, int required,
                List trustedInstallers, IOnChecksumsReadyListener listener) {
            throw new IllegalStateException("a4l: checksums of a staged file are not supported");
        }

        @Override public void close() {
            final boolean idle;
            synchronized (AppInstaller.this) {
                if (opens > 0) opens--;
                idle = opens == 0 && !finished;
            }
            if (idle) event(ACTIVE, id, 0);
        }

        @Override public void commit(IntentSender statusReceiver, boolean forTransfer) {
            if (statusReceiver == null) throw new IllegalArgumentException("no status receiver");
            synchronized (AppInstaller.this) {
                if (finished) throw new SecurityException("commit after the session ended");
                if (committing) throw new IllegalStateException("Session already committed");
                for (FileBridge b : bridges) {
                    if (!b.isClosed()) throw new SecurityException("Files still open");
                }
                bridges.clear();
                sealed = true;
                committing = true;
                updated = System.currentTimeMillis();
            }
            final Thread t = new Thread(() -> install(this, statusReceiver),
                    "a4l-install-" + id);
            t.setDaemon(true);
            t.start();
        }

        @Override public void transfer(String packageName) {
            throw new SecurityException("a4l: a session cannot be given to another installer");
        }

        @Override public void abandon() {
            abandonSession(id);
        }

        @Override public DataLoaderParamsParcel getDataLoaderParams() { return null; }

        @Override public void addFile(int location, String name, long lengthBytes,
                byte[] metadata, byte[] signature) {
            throw new IllegalStateException("a4l: streamed installs are not supported");
        }

        @Override public void removeFile(int location, String name) {
            throw new IllegalStateException("a4l: streamed installs are not supported");
        }

        @Override public boolean isMultiPackage() { return false; }
        @Override public int[] getChildSessionIds() { return new int[0]; }

        @Override public void addChildSessionId(int sessionId) {
            throw new IllegalStateException("a4l: multi-package sessions are not supported");
        }

        @Override public void removeChildSessionId(int sessionId) {
            throw new IllegalStateException("a4l: multi-package sessions are not supported");
        }

        @Override public int getParentSessionId() { return SessionInfo.INVALID_ID; }
        @Override public boolean isStaged() { return false; }
        @Override public int getInstallFlags() { return params.installFlags; }

        SessionInfo infoLocked() {
            final SessionInfo info = new SessionInfo();
            info.sessionId = id;
            info.userId = 0;
            info.installerPackageName = installer;
            info.installerUid = android.os.Process.myUid();
            info.progress = progress;
            info.sealed = sealed;
            info.isCommitted = committing;
            info.active = opens > 0;
            info.mode = params.mode;
            info.installReason = params.installReason;
            info.installScenario = params.installScenario;
            info.sizeBytes = params.sizeBytes;
            info.appPackageName = params.appPackageName;
            info.appIcon = params.appIcon;
            info.appLabel = params.appLabel;
            info.installLocation = params.installLocation;
            info.originatingUri = params.originatingUri;
            info.originatingUid = params.originatingUid;
            info.referrerUri = params.referrerUri;
            info.installFlags = params.installFlags;
            info.requireUserAction = params.requireUserAction;
            info.packageSource = params.packageSource;
            info.createdMillis = created;
            info.updatedMillis = updated;
            return info;
        }
    }

    private static String[] stagedNames(File dir) {
        final String[] all = dir.list();
        if (all == null) return new String[0];
        final List<String> names = new ArrayList<>();
        for (String n : all) {
            if (!n.equals(DETAILS)) names.add(n);
        }
        final String[] out = names.toArray(new String[0]);
        Arrays.sort(out);
        return out;
    }

    // Sessions an earlier run of the app, or another of its processes, left staged.
    private synchronized void loadLocked() {
        if (loaded) return;
        loaded = true;
        final File[] dirs;
        try {
            dirs = stageRoot().listFiles();
        } catch (RuntimeException e) {
            loaded = false;  // no context yet: look again later
            return;
        }
        if (dirs == null) return;
        final long now = System.currentTimeMillis();
        for (File d : dirs) {
            final Session s = read(d);
            if (s == null || now - s.created > MAX_AGE_MS || now < s.created) {
                android.util.Log.i(TAG, "dropping stale session " + d.getName());
                delete(d);
            } else if (!sessions.containsKey(s.id)) {
                sessions.put(s.id, s);
            }
        }
    }

    private synchronized Session find(int id) {
        loadLocked();
        Session s = sessions.get(id);
        if (s == null && id > 0) {
            // One another process of the app made since this one looked.
            s = read(new File(stageRoot(), Integer.toString(id)));
            if (s != null) sessions.put(id, s);
        }
        return s;
    }

    private Session read(File dir) {
        final int id;
        try {
            id = Integer.parseInt(dir.getName());
        } catch (NumberFormatException e) {
            return null;
        }
        final File details = new File(dir, DETAILS);
        if (id <= 0 || !details.isFile()) return null;
        final Properties p = new Properties();
        try (InputStream in = new FileInputStream(details)) {
            p.load(in);
            final SessionParams params = new SessionParams(Integer.parseInt(p.getProperty("mode")));
            params.installFlags = Integer.parseInt(p.getProperty("installFlags"));
            params.installReason = Integer.parseInt(p.getProperty("installReason", "0"));
            params.sizeBytes = Long.parseLong(p.getProperty("sizeBytes", "-1"));
            params.packageSource = Integer.parseInt(p.getProperty("packageSource", "0"));
            params.requireUserAction = Integer.parseInt(p.getProperty("requireUserAction", "0"));
            params.appPackageName = p.getProperty("appPackageName");
            params.appLabel = p.getProperty("appLabel");
            return new Session(id, params, p.getProperty("installer"), dir,
                    Long.parseLong(p.getProperty("created")));
        } catch (IOException | RuntimeException e) {
            android.util.Log.w(TAG, "session " + id + ": unreadable details: " + e);
            return null;
        }
    }

    private static void write(Session s) throws IOException {
        final Properties p = new Properties();
        p.setProperty("mode", Integer.toString(s.params.mode));
        p.setProperty("installFlags", Integer.toString(s.params.installFlags));
        p.setProperty("installReason", Integer.toString(s.params.installReason));
        p.setProperty("sizeBytes", Long.toString(s.params.sizeBytes));
        p.setProperty("packageSource", Integer.toString(s.params.packageSource));
        p.setProperty("requireUserAction", Integer.toString(s.params.requireUserAction));
        if (s.params.appPackageName != null)
            p.setProperty("appPackageName", s.params.appPackageName);
        if (s.params.appLabel != null) p.setProperty("appLabel", s.params.appLabel);
        if (s.installer != null) p.setProperty("installer", s.installer);
        p.setProperty("created", Long.toString(s.created));
        store(p, new File(s.dir, DETAILS));
    }

    private static void store(Properties p, File to) throws IOException {
        try (FileOutputStream out = new FileOutputStream(to)) {
            p.store(out, null);
            out.getFD().sync();
        }
    }

    private static void delete(File f) {
        // Not through a link: a staged name is the installer's to choose.
        if (!java.nio.file.Files.isSymbolicLink(f.toPath())) {
            final File[] in = f.listFiles();
            if (in != null) for (File c : in) delete(c);
        }
        f.delete();
    }

    // ── IPackageInstaller ────────────────────────────────────────────────────────────────

    @Override public int createSession(SessionParams params, String installerPackageName,
            String installerAttributionTag, int userId) {
        if (params == null) throw new IllegalArgumentException("params is null");
        if (params.mode != SessionParams.MODE_FULL_INSTALL
                && params.mode != SessionParams.MODE_INHERIT_EXISTING)
            throw new IllegalArgumentException("Invalid install mode: " + params.mode);
        if (params.isStaged || params.isMultiPackage || params.dataLoaderParams != null)
            throw new IllegalArgumentException(
                    "a4l: staged, multi-package and streamed sessions are not supported");
        // As Android: an app names itself as the installer, or no one. (Android lets a
        // holder of INSTALL_PACKAGES name another; no app here holds it.)
        if (installerPackageName != null && !installerPackageName.equals(pkg)) {
            android.util.Log.w(TAG, "createSession refused: " + pkg + " named "
                    + installerPackageName + " as the installer");
            throw new SecurityException("Package " + installerPackageName
                    + " does not belong to the caller, " + pkg);
        }
        final Session s;
        try {
            synchronized (this) {
                loadLocked();
                if (sessions.size() >= MAX_SESSIONS)
                    throw new IllegalStateException("Too many active sessions");
                final File root = stageRoot();
                if (!root.isDirectory() && !root.mkdirs())
                    throw new IOException("cannot make " + root);
                Os.chmod(root.getAbsolutePath(), 0700);
                int id;
                File dir;
                do {
                    id = random.nextInt(Integer.MAX_VALUE - 1) + 1;
                    dir = new File(root, Integer.toString(id));
                } while (sessions.containsKey(id) || dir.exists());
                if (!dir.mkdir()) throw new IOException("cannot make " + dir);
                Os.chmod(dir.getAbsolutePath(), 0700);
                s = new Session(id, params.copy(), installerPackageName != null
                        ? installerPackageName : pkg, dir, System.currentTimeMillis());
                write(s);
                sessions.put(id, s);
            }
        } catch (IOException e) {
            throw android.util.ExceptionUtils.wrap(e);
        } catch (android.system.ErrnoException e) {
            throw android.util.ExceptionUtils.wrap(new IOException(e.toString()));
        }
        android.util.Log.i(TAG, "session " + s.id + " created for "
                + s.params.appPackageName + ", " + s.params.sizeBytes + " bytes");
        event(CREATED, s.id, 0);
        return s.id;
    }

    @Override public void updateSessionAppIcon(int sessionId, Bitmap appIcon) {
        final Session s = find(sessionId);
        if (s == null) throw new SecurityException("Caller has no access to session " + sessionId);
        synchronized (this) {
            s.params.appIcon = appIcon;
        }
        event(BADGING, sessionId, 0);
    }

    @Override public void updateSessionAppLabel(int sessionId, String appLabel) {
        final Session s = find(sessionId);
        if (s == null) throw new SecurityException("Caller has no access to session " + sessionId);
        synchronized (this) {
            s.params.appLabel = appLabel;
            try {
                write(s);
            } catch (IOException e) {
                android.util.Log.w(TAG, "session " + sessionId + ": label not kept: " + e);
            }
        }
        event(BADGING, sessionId, 0);
    }

    @Override public void abandonSession(int sessionId) {
        final Session s = find(sessionId);
        if (s == null) throw new SecurityException("Caller has no access to session " + sessionId);
        synchronized (this) {
            if (s.finished) return;
            // Android lets a committed session be abandoned only before it is installed;
            // here the install is under way and its result is what the installer gets.
            if (s.committing) return;
            end(s);
        }
        android.util.Log.i(TAG, "session " + sessionId + " abandoned");
        event(FINISHED, sessionId, 0);
    }

    // Under this. The session is over: its bridges closed, its files gone.
    private void end(Session s) {
        s.finished = true;
        s.committing = false;
        for (FileBridge b : s.bridges) b.forceClose();
        s.bridges.clear();
        sessions.remove(s.id);
        delete(s.dir);
    }

    @Override public IPackageInstallerSession openSession(int sessionId) {
        final Session s = find(sessionId);
        // As Android: a caller is told the same of a session that is not its own and one
        // that does not exist.
        if (s == null) throw new SecurityException("Caller has no access to session " + sessionId);
        final boolean first;
        synchronized (this) {
            first = s.opens++ == 0;
        }
        if (first) event(ACTIVE, sessionId, 1);
        return s;
    }

    @Override public SessionInfo getSessionInfo(int sessionId) {
        final Session s = find(sessionId);
        if (s == null) return null;
        synchronized (this) {
            return s.infoLocked();
        }
    }

    private synchronized ParceledListSlice<SessionInfo> list() {
        loadLocked();
        final List<SessionInfo> out = new ArrayList<>();
        for (Session s : sessions.values()) out.add(s.infoLocked());
        return new ParceledListSlice<>(out);
    }

    // One package in a process: every session here is the caller's own.
    @Override public ParceledListSlice getAllSessions(int userId) { return list(); }
    @Override public ParceledListSlice getMySessions(String installer, int userId) {
        return list();
    }
    @Override public ParceledListSlice getStagedSessions() {
        return ParceledListSlice.emptyList();
    }

    @Override public void registerCallback(IPackageInstallerCallback callback, int userId) {
        if (callback == null) return;
        synchronized (callbacks) {
            callbacks.add(callback);
        }
    }

    @Override public void unregisterCallback(IPackageInstallerCallback callback) {
        if (callback == null) return;
        synchronized (callbacks) {
            for (int i = callbacks.size() - 1; i >= 0; i--) {
                if (callbacks.get(i).asBinder() == callback.asBinder()) callbacks.remove(i);
            }
        }
    }

    // The broker removes the package, for the app that installed it only: it stops the
    // package's processes and deletes its data with it, as Android does. On another thread,
    // as the broker answers when that is done.
    @Override public void uninstall(VersionedPackage versionedPackage, String callerPackageName,
            int flags, IntentSender statusReceiver, int userId) {
        final String name = versionedPackage == null ? null : versionedPackage.getPackageName();
        final Thread t = new Thread(() -> removed(name, statusReceiver, null),
                "a4l-uninstall");
        t.setDaemon(true);
        t.start();
    }

    /**
     * PackageManager.deletePackage: the same removal, its result to the observer
     * (PackageManager.DELETE_SUCCEEDED or DELETE_FAILED_INTERNAL_ERROR). The Play Store
     * uninstalls with this.
     */
    static void delete(String name, android.content.pm.IPackageDeleteObserver observer) {
        final Thread t = new Thread(() -> removed(name, null, observer), "a4l-uninstall");
        t.setDaemon(true);
        t.start();
    }
    @Override public void uninstallExistingPackage(VersionedPackage versionedPackage,
            String callerPackageName, IntentSender statusReceiver, int userId) {
        uninstall(versionedPackage, callerPackageName, 0, statusReceiver, userId);
    }

    private static void removed(String name, IntentSender statusReceiver,
            android.content.pm.IPackageDeleteObserver observer) {
        int status = PackageInstaller.STATUS_FAILURE;
        String message;
        int uid = 0;
        if (name == null || !validPackageName(name)) {
            message = "Invalid package name";
        } else if (!HostPermissions.mayInstall(context(), context().getPackageName())) {
            status = PackageInstaller.STATUS_FAILURE_ABORTED;
            message = "DELETE_FAILED_ABORTED: User rejected";
        } else {
            final int[] answer = BinderLink.uninstall(name);
            if (answer == null) {
                message = "a4l: uninstalling needs the app broker";
            } else if (answer[0] == BinderLink.UNINSTALLED_OK) {
                status = PackageInstaller.STATUS_SUCCESS;
                message = "DELETE_SUCCEEDED";
                uid = answer[1];
            } else if (answer[0] == BinderLink.UNINSTALL_NOT_INSTALLED) {
                message = "Package " + name + " is not installed";
            } else if (answer[0] == BinderLink.UNINSTALL_NOT_INSTALLER) {
                status = PackageInstaller.STATUS_FAILURE_BLOCKED;
                message = "a4l: only the app that installed " + name + " can uninstall it";
            } else {
                message = "a4l: " + name + " could not be removed";
            }
        }
        final boolean ok = status == PackageInstaller.STATUS_SUCCESS;
        android.util.Log.i(TAG, "uninstall of " + name + (ok ? ": done" : " failed (" + status
                + "): " + message));
        if (ok) DesktopInstall.uninstalled(name);
        if (ok) HostPermissions.uninstalled(name);
        if (ok) {
            // Told as Android tells it, before the installer has its result.
            try {
                HostBootstrap.AppPackageManager.forgetOther(name);
                final Intent gone = new Intent(Intent.ACTION_PACKAGE_REMOVED,
                        android.net.Uri.fromParts("package", name, null));
                if (uid > 0) gone.putExtra(Intent.EXTRA_UID, uid);
                gone.putExtra(Intent.EXTRA_DATA_REMOVED, true);
                context().sendBroadcast(gone);
                final Intent fully = new Intent(Intent.ACTION_PACKAGE_FULLY_REMOVED,
                        android.net.Uri.fromParts("package", name, null));
                if (uid > 0) fully.putExtra(Intent.EXTRA_UID, uid);
                context().sendBroadcast(fully);
            } catch (Throwable t) {
                android.util.Log.w(TAG, "package " + name + ": removal not announced: " + t);
            }
        }
        if (observer != null) {
            try {
                observer.packageDeleted(name, ok ? 1 : -1);
            } catch (Throwable t) {
                android.util.Log.w(TAG, "uninstall of " + name + ": observer not told: " + t);
            }
        }
        if (statusReceiver == null) return;
        final Intent result = new Intent();
        result.putExtra(PackageInstaller.EXTRA_STATUS, status);
        result.putExtra(PackageInstaller.EXTRA_STATUS_MESSAGE, message);
        if (name != null) result.putExtra(PackageInstaller.EXTRA_PACKAGE_NAME, name);
        // PackageManager.DELETE_SUCCEEDED, or DELETE_FAILED_INTERNAL_ERROR.
        result.putExtra(PackageInstaller.EXTRA_LEGACY_STATUS, ok ? 1 : -1);
        try {
            statusReceiver.sendIntent(context(), 0, result, null, null);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "uninstall of " + name + ": result not delivered: " + t);
        }
    }
    @Override public void installExistingPackage(String packageName, int installFlags,
            int installReason, IntentSender statusReceiver, int userId,
            List<String> whiteListedPermissions) {}
    @Override public void setPermissionsResult(int sessionId, boolean accepted) {}
    @Override public void bypassNextStagedInstallerCheck(boolean value) {}
    @Override public void bypassNextAllowedApexUpdateCheck(boolean value) {}
    @Override public void setAllowUnlimitedSilentUpdates(String installerPackageName) {}
    @Override public void setSilentUpdatesThrottleTime(long throttleTimeInSeconds) {}

    // ── Callbacks ────────────────────────────────────────────────────────────────────────

    private interface Told {
        void to(IPackageInstallerCallback cb) throws android.os.RemoteException;
    }

    // What a session callback is told. On Android the callbacks of every process hear of
    // every session; here each process of an app has its own AppInstaller, so the one
    // where it happens passes it to the app's other processes (HostBootstrap
    // .forwardBroadcast), which tell their own callbacks. The Play Store runs a session in
    // one process and shows its progress in another.
    static final String ACTION_SESSION_EVENT = "org.acl.internal.INSTALL_SESSION_EVENT";
    private static final int CREATED = 0, BADGING = 1, ACTIVE = 2, PROGRESS = 3, FINISHED = 4;

    private void event(int kind, int id, float value) {
        tellEvent(kind, id, value);
        try {
            final Context ctx = context();
            HostBootstrap.forwardBroadcast(new Intent(ACTION_SESSION_EVENT)
                    .setPackage(ctx.getPackageName())
                    .putExtra("kind", kind).putExtra("id", id).putExtra("value", value), 0);
        } catch (RuntimeException e) {
            android.util.Log.w(TAG, "session " + id + ": other processes not told: " + e);
        }
    }

    private void tellEvent(int kind, int id, float value) {
        switch (kind) {
            case CREATED: tell(cb -> cb.onSessionCreated(id)); break;
            case BADGING: tell(cb -> cb.onSessionBadgingChanged(id)); break;
            case ACTIVE: tell(cb -> cb.onSessionActiveChanged(id, value != 0)); break;
            case PROGRESS: tell(cb -> cb.onSessionProgressChanged(id, value)); break;
            case FINISHED: tell(cb -> cb.onSessionFinished(id, value != 0)); break;
            default: break;
        }
    }

    /**
     * A session event another process of the app passed on: this process's view of the
     * session is brought up to date, and its callbacks are told. A process that never
     * asked for the installer has no callbacks and is told nothing.
     */
    static void served(Intent event) {
        final AppInstaller self;
        synchronized (AppInstaller.class) {
            self = sInstance;
        }
        if (self == null) return;
        final int kind = event.getIntExtra("kind", -1);
        final int id = event.getIntExtra("id", 0);
        final float value = event.getFloatExtra("value", 0);
        if (id <= 0 || kind < CREATED || kind > FINISHED || Float.isNaN(value)) return;
        synchronized (self) {
            if (kind == FINISHED) {
                self.sessions.remove(id);
            } else if (kind == BADGING) {
                self.sessions.remove(id);  // read again, with its new label, when asked for
            } else if (kind == PROGRESS) {
                final Session s = self.sessions.get(id);
                if (s != null) s.progress = Math.max(0f, Math.min(1f, value));
            }
        }
        self.tellEvent(kind, id, value);
    }

    private void tell(Told what) {
        final List<IPackageInstallerCallback> to;
        synchronized (callbacks) {
            to = new ArrayList<>(callbacks);
        }
        for (IPackageInstallerCallback cb : to) {
            try {
                what.to(cb);
            } catch (android.os.RemoteException | RuntimeException e) {
                android.util.Log.w(TAG, "session callback failed: " + e);
            }
        }
    }

    // A change of a hundredth or more is told, as Android tells it.
    private void tellProgress(Session s) {
        final float p;
        synchronized (this) {
            if (s.finished) return;
            if (s.reportedProgress >= 0 && Math.abs(s.progress - s.reportedProgress) < 0.01f)
                return;
            s.reportedProgress = p = s.progress;
        }
        event(PROGRESS, s.id, p);
    }

    // ── Commit ───────────────────────────────────────────────────────────────────────────

    /** Why a commit was refused: one of PackageInstaller's STATUS_FAILURE values. */
    private static final class Refused extends Exception {
        final int status;
        Refused(int status, String why) {
            super(why);
            this.status = status;
        }
    }

    /** What one staged file turned out to be. */
    private static final class Apk {
        final String staged;  // the name the installer gave it
        final File file;
        final ApkLite lite;
        final SigningDetails signing;
        Apk(String staged, File file, ApkLite lite, SigningDetails signing) {
            this.staged = staged;
            this.file = file;
            this.lite = lite;
            this.signing = signing;
        }
    }

    // On the session's own thread: checks the staged set, puts it in place, and reports.
    private void install(Session s, IntentSender statusReceiver) {
        int status = PackageInstaller.STATUS_SUCCESS;
        String message = "INSTALL_SUCCEEDED";
        String installed = s.params.appPackageName;
        try {
            // As Android asks before an app without the install permission installs
            // (STATUS_PENDING_USER_ACTION, then its dialog): here the dialog is the
            // host's, and its answer is kept for the app.
            if (!HostPermissions.mayInstall(context(), context().getPackageName()))
                throw new Refused(PackageInstaller.STATUS_FAILURE_ABORTED,
                        "INSTALL_FAILED_ABORTED: User rejected permissions");
            installed = place(s);
        } catch (Refused r) {
            status = r.status;
            message = r.getMessage();
        } catch (Throwable t) {
            status = t instanceof IOException ? PackageInstaller.STATUS_FAILURE_STORAGE
                    : PackageInstaller.STATUS_FAILURE;
            message = String.valueOf(t);
        }
        final boolean ok = status == PackageInstaller.STATUS_SUCCESS;
        android.util.Log.i(TAG, "session " + s.id + " " + (ok ? "installed " + installed
                : "failed (" + status + "): " + message));
        synchronized (this) {
            s.progress = 1f;
            end(s);
        }
        final Intent result = new Intent();
        result.putExtra(PackageInstaller.EXTRA_SESSION_ID, s.id);
        result.putExtra(PackageInstaller.EXTRA_STATUS, status);
        result.putExtra(PackageInstaller.EXTRA_STATUS_MESSAGE, message);
        if (installed != null) result.putExtra(PackageInstaller.EXTRA_PACKAGE_NAME, installed);
        // PackageManager.INSTALL_SUCCEEDED, or INSTALL_FAILED_INTERNAL_ERROR.
        result.putExtra(PackageInstaller.EXTRA_LEGACY_STATUS, ok ? 1 : -110);
        if (ok) announce(installed, s.replacing);
        if (ok) compile(installed);
        if (ok) desktopEntry(installed);
        try {
            statusReceiver.sendIntent(context(), 0, result, null, null);
        } catch (Throwable t) {
            android.util.Log.w(TAG, "session " + s.id + ": result not delivered: " + t);
        }
        event(FINISHED, s.id, ok ? 1 : 0);
        // Last: the other apps are told by the broker, and what ran of the package is
        // stopped, as Android stops a package it updates.
        // This process is, where the installer updated itself, with its result sent and
        // the session over; the broker starts it again from what is installed now.
        if (ok) BinderLink.installed(installed, s.replacing);
    }

    // The desktop gets an entry for the package, as a launcher gets an icon on Android: where
    // it has an Activity a launcher starts, and this installer runs under a broker, which
    // the entry's command asks to start the app. Before the installer has its result, so
    // an installer that ends on it leaves the entry behind.
    private static void desktopEntry(String name) {
        final File base = newestBase(name);
        if (base == null) return;
        final String why = DesktopInstall.installed(base.getAbsolutePath(), name);
        android.util.Log.i(TAG, "package " + name + ": "
                + (why == null ? "desktop entry written" : "no desktop entry: " + why));
    }

    // The base APK of the package's newest version, by its version code as the broker
    // takes it (installed.h): one install ending as another starts may leave two.
    static File newestBase(String name) {
        File apk = null;
        long newest = -1;
        final File[] versions = new File(packagesDir(), name).listFiles();
        if (versions != null) {
            for (File v : versions) {
                final Properties p = described(v);
                final File base = new File(v, "base.apk");
                if (p == null || !base.isFile()) continue;
                final long code = Long.parseLong(p.getProperty("versionCode", "0"));
                if (code > newest) {
                    newest = code;
                    apk = base;
                }
            }
        }
        return apk;
    }

    // The package's code is compiled ahead of time, as Android does after an install, with
    // the profile that came with it (base.dm) or the APK's own. `a4l dexopt` does it in a
    // process of its own, at low priority, and the installer has its result meanwhile: an
    // app started before it ends runs from the JIT that once. ACL_INSTALL_AOT=0 leaves it.
    private static void compile(String name) {
        if ("0".equals(System.getenv("ACL_INSTALL_AOT"))) return;
        final File base = newestBase(name);
        if (base == null) return;
        final Thread t = new Thread(() -> {
            try {
                final List<String> cmd = new ArrayList<>();
                cmd.add(android.system.Os.readlink("/proc/self/exe"));
                cmd.add("dexopt");
                cmd.add(base.getAbsolutePath());
                final File dm = new File(base.getParentFile(), "base.dm");
                if (dm.isFile()) cmd.add("--dm=" + dm.getAbsolutePath());
                final Process p = new ProcessBuilder(cmd).redirectErrorStream(true)
                        .redirectInput(new File("/dev/null")).start();
                String last = "";
                try (java.io.BufferedReader r = new java.io.BufferedReader(
                        new java.io.InputStreamReader(p.getInputStream()))) {
                    for (String line; (line = r.readLine()) != null; ) last = line;
                }
                final int rc = p.waitFor();
                android.util.Log.i(TAG, "package " + name + ": "
                        + (rc == 0 ? "compiled" : "not compiled (" + rc + ")") + ": " + last);
            } catch (Throwable e) {
                android.util.Log.w(TAG, "package " + name + ": not compiled: " + e);
            }
        }, "a4l-dexopt-" + name);
        t.setDaemon(true);
        t.start();
    }

    // The package is there now: what this process kept of an older version is dropped,
    // and the app's receivers are told as Android tells them, before the installer has
    // its result. Receivers in other apps are told by the broker (BinderLink.installed).
    private static void announce(String name, boolean replacing) {
        try {
            HostBootstrap.AppPackageManager.forgetOther(name);
            final Context ctx = context();
            int uid = -1;
            try {
                uid = ctx.getPackageManager().getPackageUid(name, 0);
            } catch (Throwable t) {
                // No broker to give it one: the broadcast goes without.
            }
            final android.net.Uri data = android.net.Uri.fromParts("package", name, null);
            final Intent added = new Intent(Intent.ACTION_PACKAGE_ADDED, data);
            if (uid >= 0) added.putExtra(Intent.EXTRA_UID, uid);
            if (replacing) added.putExtra(Intent.EXTRA_REPLACING, true);
            ctx.sendBroadcast(added);
            if (replacing) {
                final Intent replaced = new Intent(Intent.ACTION_PACKAGE_REPLACED, data);
                if (uid >= 0) replaced.putExtra(Intent.EXTRA_UID, uid);
                replaced.putExtra(Intent.EXTRA_REPLACING, true);
                ctx.sendBroadcast(replaced);
            }
        } catch (Throwable t) {
            android.util.Log.w(TAG, "package " + name + ": not announced: " + t);
        }
    }

    private static Refused invalid(String why) {
        return new Refused(PackageInstaller.STATUS_FAILURE_INVALID, why);
    }

    /**
     * Checks the staged set and puts it in the package directory. The package's name.
     *
     * <p>The files are first moved out of the session, into a directory of the package
     * directory's own, and checked there: what is installed is what was checked, not a
     * file the installer can still write through its session.
     */
    private String place(Session s) throws Refused, IOException {
        final String had = s.params.appPackageName;
        if (s.params.mode != SessionParams.MODE_FULL_INSTALL && had != null
                && !new File(packagesDir(), had).isDirectory())
            throw invalid("Missing existing base package for " + had);
        if (s.params.mode != SessionParams.MODE_FULL_INSTALL)
            throw invalid("a4l: sessions that change an installed package are not supported");
        final String[] names = stagedNames(s.dir);
        if (names.length == 0) throw invalid("No packages staged");
        final File root = packagesDir();
        if (!root.isDirectory() && !root.mkdirs()) throw new IOException("cannot make " + root);
        chmod(root, 0700);
        final File hold = new File(root, ".incoming." + s.id);
        // One install at a time in the directory: across the apps that install into it by
        // the file lock, and across this process's commits, each on a thread of its own, by
        // the monitor. The file lock is the process's, not the thread's: a second one here
        // is refused, and closing its file would release the first.
        synchronized (PLACING) {
            try (FileOutputStream lockFile = new FileOutputStream(new File(root, ".lock"));
                    java.nio.channels.FileLock lock = lockFile.getChannel().lock()) {
                sweep(root);
                delete(hold);
                if (!hold.mkdir()) throw new IOException("cannot make " + hold);
                chmod(hold, 0700);
                return placeLocked(s, names, root, hold);
            } finally {
                delete(hold);
            }
        }
    }

    private static final Object PLACING = new Object();

    // What an install that did not end left behind, a day on: a directory of files being
    // checked, or a version on its way in or out.
    private static void sweep(File root) {
        final long old = System.currentTimeMillis() - 24L * 60 * 60 * 1000;
        final File[] in = root.listFiles();
        if (in == null) return;
        for (File f : in) {
            if (f.getName().startsWith(".incoming.")) {
                if (f.lastModified() < old) delete(f);
            } else if (f.isDirectory()) {
                final File[] versions = f.listFiles();
                if (versions == null) continue;
                for (File v : versions) {
                    // A replace of a version by itself that stopped between its two renames:
                    // what was set aside goes back, whatever its age.
                    final java.util.regex.Matcher m = ASIDE.matcher(v.getName());
                    if (m.matches() && !new File(f, m.group(1)).exists()
                            && v.renameTo(new File(f, m.group(1)))) {
                        continue;
                    }
                    if (v.getName().startsWith(".") && v.lastModified() < old) delete(v);
                }
            }
        }
    }

    // A version set aside while the same version takes its place: ".<version>.<session>.old".
    private static final java.util.regex.Pattern ASIDE =
            java.util.regex.Pattern.compile("\\.(\\d+)\\.\\d+\\.old");

    private String placeLocked(Session s, String[] names, File root, File hold)
            throws Refused, IOException {
        final ParseTypeImpl input = ParseTypeImpl.forParsingWithoutPlatformCompat();
        final List<Apk> apks = new ArrayList<>();
        Apk base = null;
        final Set<String> splits = new HashSet<>();
        final Map<String, File> profiles = new HashMap<>();  // by the name less ".dm"
        for (int i = 0; i < names.length; i++) {
            final String name = names[i];
            final File staged = new File(s.dir, name);
            // A regular file of the session's own, not a link to something else.
            if (java.nio.file.Files.isSymbolicLink(staged.toPath()) || !staged.isFile())
                throw invalid(name + " is not a file");
            if (name.endsWith(DM)) {
                // A dex metadata file: a compile profile that goes beside its APK.
                final File f = new File(hold, i + DM);
                move(staged, f);
                if (!zip(f)) throw invalid(name + " is not a dex metadata file");
                profiles.put(name.substring(0, name.length() - DM.length()), f);
                continue;
            }
            final File f = new File(hold, i + ".apk");
            move(staged, f);
            final ParseResult<ApkLite> parsed =
                    ApkLiteParseUtils.parseApkLite(input.reset(), f, 0);
            if (parsed.isError()) throw invalid(name + ": " + parsed.getErrorMessage());
            final ApkLite lite = parsed.getResult();
            final ParseResult<SigningDetails> signed = ApkSignatureVerifier.verify(input.reset(),
                    f.getAbsolutePath(),
                    ApkSignatureVerifier.getMinimumSignatureSchemeVersionForTargetSdk(
                            lite.getTargetSdkVersion()));
            if (signed.isError() || !signed.getResult().hasSignatures())
                throw invalid(name + ": no valid signature"
                        + (signed.isError() ? ": " + signed.getErrorMessage() : ""));
            final Apk apk = new Apk(name, f, lite, signed.getResult());
            if (lite.getSplitName() == null) {
                if (base != null) throw invalid("More than one base APK");
                base = apk;
            } else if (!splits.add(lite.getSplitName())) {
                throw invalid("Split " + lite.getSplitName() + " was given twice");
            }
            apks.add(apk);
        }
        if (base == null) throw invalid("Full install must include a base package");
        final String name = base.lite.getPackageName();
        final long version = base.lite.getLongVersionCode();
        if (!validPackageName(name)) throw invalid("Invalid package name");
        if (s.params.appPackageName != null && !s.params.appPackageName.equals(name))
            throw invalid("The session is for " + s.params.appPackageName + ", the APK is "
                    + name);
        for (Apk a : apks) {
            if (!name.equals(a.lite.getPackageName())
                    || version != a.lite.getLongVersionCode())
                throw invalid(a.staged + " is of another package or version");
            if (!a.signing.signaturesMatchExactly(base.signing))
                throw invalid(a.staged + " has another signer than the base");
        }
        final String signer = sha256(base.signing.getSignatures()[0].toByteArray());
        final String signers = signersOf(base.signing);

        final File home = new File(root, name);
        if (!home.isDirectory() && !home.mkdir()) throw new IOException("cannot make " + home);
        // What is there of this package: the same signer, and no lower version.
        final File[] have = home.listFiles();
        boolean existed = false;
        if (have != null) {
            for (File d : have) {
                final Properties p = described(d);
                if (p == null) continue;
                existed = true;
                if (!sameSigners(base.signing, signers, p))
                    throw new Refused(PackageInstaller.STATUS_FAILURE_CONFLICT,
                            "Existing package " + name + " has another signer");
                if (Long.parseLong(p.getProperty("versionCode", "0")) > version
                        && (s.params.installFlags & 0x00000080 /* INSTALL_REQUEST_DOWNGRADE */) == 0)
                    throw invalid("Downgrade of " + name + " to " + version + " refused");
            }
        }

        final StringBuilder files = new StringBuilder();
        for (Apk a : apks) {
            final String as = a.lite.getSplitName() == null ? "base.apk"
                    : "split_" + a.lite.getSplitName() + ".apk";
            if (!as.equals(new File(as).getName()) || as.length() > 255)
                throw invalid("Invalid split name");
            if (!a.file.renameTo(new File(hold, as))) throw new IOException("cannot name " + as);
            files.append(files.length() > 0 ? " " : "").append(as);
            // Its profile, staged under the APK's name with .dm for the extension, takes
            // the name the APK got.
            final int dot = a.staged.lastIndexOf('.');
            final File profile = profiles.remove(dot > 0 ? a.staged.substring(0, dot) : a.staged);
            if (profile != null) {
                final String pas = as.substring(0, as.length() - ".apk".length()) + DM;
                if (!profile.renameTo(new File(hold, pas)))
                    throw new IOException("cannot name " + pas);
                files.append(' ').append(pas);
            }
        }
        if (!profiles.isEmpty())
            throw invalid(profiles.keySet().iterator().next() + DM + " has no APK of its name");
        final Properties p = new Properties();
        p.setProperty("package", name);
        p.setProperty("versionCode", Long.toString(version));
        p.setProperty("signer", signer);
        if (base.signing.getSignatures().length > 1) p.setProperty("signers", signers);
        p.setProperty("installer", s.installer != null ? s.installer : "");
        p.setProperty("files", files.toString());
        p.setProperty("installed", Long.toString(System.currentTimeMillis()));
        store(p, new File(hold, "package.properties"));
        sync(hold);
        // The same version again takes the place of what is there.
        final File to = new File(home, Long.toString(version));
        final File old = new File(home, "." + version + "." + s.id + ".old");
        final boolean replaced = to.exists();
        if (replaced && !to.renameTo(old)) throw new IOException("cannot replace " + to);
        if (!hold.renameTo(to)) {
            if (replaced) old.renameTo(to);
            throw new IOException("cannot put " + to + " in place");
        }
        sync(home);
        if (replaced) delete(old);
        // One version of a package is installed, as on Android: the others go now that
        // this one is in place, the higher one too where a downgrade was asked for. Set
        // aside first, so the broker never reads half of one. An app that still runs from
        // one has only the files it has open: the broker stops it when the install ends
        // (BinderLink.installed), as Android stops a package it updates.
        if (have != null) {
            for (File d : have) {
                if (described(d) == null || d.getName().equals(to.getName())) continue;
                final File gone = new File(home, "." + d.getName() + "." + s.id + ".gone");
                if (d.renameTo(gone)) delete(gone);
                else android.util.Log.w(TAG, "package " + name + ": version " + d.getName()
                        + " could not be removed");
            }
            sync(home);
        }
        s.replacing = existed;
        return name;
    }

    // Every signer's certificate digest, sorted and joined: a set to compare.
    private static String signersOf(SigningDetails signing) throws IOException {
        final List<String> all = new ArrayList<>();
        for (android.content.pm.Signature sig : signing.getSignatures())
            all.add(sha256(sig.toByteArray()));
        java.util.Collections.sort(all);
        return String.join(" ", all);
    }

    // Whether an update signed as `now` may replace the version `p` describes: by the same
    // set of signers, or, both having one signer, by a signer whose proof of rotation (APK
    // Signature Scheme v3) has the old one in it, as Android takes a rotated key.
    private static boolean sameSigners(SigningDetails now, String signers, Properties p) {
        final String was = p.getProperty("signers", p.getProperty("signer", ""));
        if (signers.equals(was)) return true;
        if (now.getSignatures().length != 1 || was.length() != 64) return false;
        final byte[] digest = new byte[32];
        try {
            for (int i = 0; i < 32; i++)
                digest[i] = (byte) Integer.parseInt(was.substring(2 * i, 2 * i + 2), 16);
        } catch (NumberFormatException e) {
            return false;
        }
        return now.hasSha256Certificate(digest);
    }

    private static boolean zip(File f) {
        try (InputStream in = new FileInputStream(f)) {
            final byte[] magic = new byte[4];
            return in.read(magic) == 4 && magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3
                    && magic[3] == 4;
        } catch (IOException e) {
            return false;
        }
    }

    /**
     * The package that installed {@code name}, as its newest version in the package
     * directory has it on record; null for a package that is not there.
     */
    static String installerOf(String name) {
        if (!validPackageName(name)) return null;
        final File[] versions;
        try {
            versions = new File(packagesDir(), name).listFiles();
        } catch (RuntimeException e) {
            return null;
        }
        if (versions == null) return null;
        long newest = -1;
        String installer = null;
        for (File d : versions) {
            final Properties p = described(d);
            if (p == null) continue;
            final long v = Long.parseLong(p.getProperty("versionCode", "0"));
            if (v > newest) {
                newest = v;
                installer = p.getProperty("installer");
            }
        }
        return installer == null || installer.isEmpty() ? null : installer;
    }

    // What a version directory says of itself, or null for one that is not a version.
    private static Properties described(File dir) {
        final File f = new File(dir, "package.properties");
        if (dir.getName().startsWith(".") || !f.isFile()) return null;
        final Properties p = new Properties();
        try (InputStream in = new FileInputStream(f)) {
            p.load(in);
            Long.parseLong(p.getProperty("versionCode", "0"));
            return p;
        } catch (IOException | RuntimeException e) {
            return null;
        }
    }

    // Android's rule for a package name: segments of letters, digits and underscores, each
    // starting with a letter, at least two of them. It is used as a directory name here.
    private static boolean validPackageName(String name) {
        if (name == null || name.length() > 223) return false;
        boolean start = true;
        boolean dot = false;
        for (int i = 0; i < name.length(); i++) {
            final char c = name.charAt(i);
            final boolean letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
            if (letter || (!start && ((c >= '0' && c <= '9') || c == '_'))) {
                start = false;
            } else if (c == '.' && !start) {
                start = true;
                dot = true;
            } else {
                return false;
            }
        }
        return dot && !start;
    }

    private static String sha256(byte[] bytes) throws IOException {
        try {
            final byte[] d = MessageDigest.getInstance("SHA-256").digest(bytes);
            final StringBuilder sb = new StringBuilder(d.length * 2);
            for (byte b : d) sb.append(String.format("%02x", b & 0xff));
            return sb.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    private static void chmod(File f, int mode) {
        try {
            Os.chmod(f.getAbsolutePath(), mode);
        } catch (android.system.ErrnoException e) {
            android.util.Log.w(TAG, "chmod " + f + ": " + e);
        }
    }

    // A rename where the two are on one file system, a copy where they are not.
    private static void move(File from, File to) throws IOException {
        if (!from.renameTo(to)) {
            try (InputStream in = new FileInputStream(from);
                    OutputStream out = new FileOutputStream(to)) {
                final byte[] buf = new byte[64 * 1024];
                for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            }
            from.delete();
        }
        chmod(to, 0644);
        try (FileInputStream in = new FileInputStream(to)) {
            in.getFD().sync();
        }
    }

    private static void sync(File dir) {
        try {
            final FileDescriptor fd = Os.open(dir.getAbsolutePath(), OsConstants.O_RDONLY, 0);
            try {
                Os.fsync(fd);
            } finally {
                Os.close(fd);
            }
        } catch (android.system.ErrnoException e) {
            android.util.Log.w(TAG, "fsync " + dir + ": " + e);
        }
    }
}
