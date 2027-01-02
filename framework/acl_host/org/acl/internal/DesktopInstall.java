// SPDX-License-Identifier: Apache-2.0
// Provenance: original; the Desktop Entry Specification and the Icon Theme Specification
// (freedesktop.org) for the file formats. No GPL-3.0 sources.
package org.acl.internal;

import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.res.AssetManager;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.List;

/**
 * Writes or removes an APK's desktop entry and icon, so the desktop has a name and an icon for
 * the app's window: tools/desktop-entry.sh runs it as the static main in place of the app. No
 * code from the APK runs; its manifest and resources are read.
 *
 * <p>Environment: ACL_DESKTOP_ACTION (install or remove), ACL_DESKTOP_APK, and for install
 * ACL_DESKTOP_EXEC, the launch command with one argument per line. ACL_ART_FRAMEWORK_RES
 * resolves a reference to an android: resource.
 *
 * <p>An install session writes the same entry for the package it installed, with the broker's
 * {@code a4l open} as the command ({@link #installed}), and an uninstall removes it.
 *
 * <p>The entry is $XDG_DATA_HOME/applications/&lt;package&gt;.desktop and the icon is
 * $XDG_DATA_HOME/icons/hicolor/256x256/apps/&lt;package&gt;.png. The window's app id is the
 * package, which is how the desktop pairs the two. A file at the entry's path that this class
 * did not write is left alone.
 */
public final class DesktopInstall {
    private static final String NS = "http://schemas.android.com/apk/res/android";
    private static final String MARK = "X-A4L-Package=";
    private static final int ICON_EDGE = 256;
    private static final int MAX_LABEL = 128;

    private DesktopInstall() {}

    public static void main(String[] args) {
        int rc;
        try {
            rc = run();
        } catch (Throwable t) {
            System.out.println("DESKTOP: FAIL " + t);
            rc = 1;
        }
        System.out.flush();
        System.exit(rc);
    }

    // `a4l refresh` found these installed apps without a whole entry: each gets the one an
    // install writes. One that has none to get, or fails, does not keep the others from theirs.
    private static int repair(String apks) {
        if (apks == null) return fail("ACL_DESKTOP_APKS names no file");
        for (String apk : apks.split("\n")) {
            // <packages>/<package>/<version code>/base.apk
            final String pkg = new File(apk).getParentFile().getParentFile().getName();
            final String why = installed(apk, pkg, System.getenv("ACL_DESKTOP_BROKER"),
                    System.getenv("ACL_ART_FRAMEWORK_RES"));
            System.out.println("DESKTOP: " + pkg + ": "
                    + (why == null ? "entry written" : "no entry: " + why));
        }
        return 0;
    }

    private static int run() throws Exception {
        final String action = System.getenv("ACL_DESKTOP_ACTION");
        if ("repair".equals(action)) return repair(System.getenv("ACL_DESKTOP_APKS"));
        final String apk = System.getenv("ACL_DESKTOP_APK");
        if (apk == null || !new File(apk).isFile()) return fail("ACL_DESKTOP_APK names no file");

        final App app = load(apk, System.getenv("ACL_ART_FRAMEWORK_RES"));
        if (!validPackage(app.pkg)) return fail("the manifest's package is not a package name");
        final File data = dataHome();
        if (data == null) return fail("neither XDG_DATA_HOME nor HOME gives a data directory");
        if (entry(data, app.pkg).exists() && !ours(entry(data, app.pkg), app.pkg)) {
            return fail(entry(data, app.pkg) + " exists and was not written by a4l");
        }
        if ("remove".equals(action)) {
            System.out.println(remove(data, app.pkg)
                    ? "DESKTOP: removed " + entry(data, app.pkg)
                    : "DESKTOP: nothing to remove for " + app.pkg);
            return 0;
        }
        if (!"install".equals(action)) return fail("ACL_DESKTOP_ACTION is not install or remove");

        final String exec = execLine(System.getenv("ACL_DESKTOP_EXEC"));
        if (exec == null) return fail("ACL_DESKTOP_EXEC is empty or has a control character");
        for (String line : write(data, app, exec)) System.out.println("DESKTOP: " + line);
        return 0;
    }

    /**
     * An install session put {@code apk}, the base APK of {@code pkg}, in the package
     * directory: where the app has an Activity a launcher starts, its entry is written, with
     * {@code a4l open <package>} as the command, so the broker this installer runs under
     * starts it as it does for another app. An installer with no broker writes none.
     * ACL_INSTALL_DESKTOP=0 leaves it. The reason when no entry was written, else null.
     */
    static String installed(String apk, String pkg) {
        return installed(apk, pkg, System.getenv("ACL_BROKER"), HostBootstrap.sFrameworkResPath);
    }

    private static String installed(String apk, String pkg, String broker, String frameworkRes) {
        if ("0".equals(System.getenv("ACL_INSTALL_DESKTOP"))) return "ACL_INSTALL_DESKTOP=0";
        if (broker == null || broker.isEmpty()) return "no broker";
        try {
            final App app = load(apk, frameworkRes);
            if (!validPackage(app.pkg) || !app.pkg.equals(pkg)) return "not the package's APK";
            if (!app.launcher) return "no Activity a launcher starts";
            final File data = dataHome();
            if (data == null) return "no data directory";
            if (entry(data, pkg).exists() && !ours(entry(data, pkg), pkg)) {
                return entry(data, pkg) + " was not written by a4l";
            }
            // --notify: a launcher shows no one what the command says when it fails.
            String args = stablePath(android.system.Os.readlink("/proc/self/exe"),
                    System.getenv("PATH")) + "\nopen\n" + pkg + "\n--notify";
            // "1" is the default socket, which a4l open finds by itself.
            if (!"1".equals(broker)) args += "\n--socket=" + broker;
            final String exec = execLine(args);
            if (exec == null) return "the command has a control character";
            write(data, app, exec);
            return null;
        } catch (Throwable t) {
            return t.toString();
        }
    }

    /**
     * The path a launcher entry names {@code exe} by: the {@code a4l} of the first directory
     * in {@code path} where that is this same program, else {@code exe} itself. An update that
     * puts the program elsewhere and moves the link leaves such an entry working. The first
     * a4l decides: one that is another program is what the user has, and is not passed over.
     */
    static String stablePath(String exe, String path) {
        if (path == null) return exe;
        for (String dir : path.split(":")) {
            if (!dir.startsWith("/")) continue;
            final File f = new File(dir, "a4l");
            if (!f.canExecute()) continue;
            try {
                return f.getCanonicalPath().equals(new File(exe).getCanonicalPath())
                        ? f.getPath() : exe;
            } catch (IOException e) {
                return exe;
            }
        }
        return exe;
    }

    /** {@code pkg} was uninstalled: the entry and icon an install wrote are removed. */
    static void uninstalled(String pkg) {
        try {
            final File data = dataHome();
            if (data == null || !validPackage(pkg)) return;
            if (entry(data, pkg).exists() && ours(entry(data, pkg), pkg)) remove(data, pkg);
        } catch (Throwable t) {
            android.util.Log.w("acl.install", "desktop entry of " + pkg + " not removed: " + t);
        }
    }

    private static File entry(File data, String pkg) {
        return new File(data, "applications/" + pkg + ".desktop");
    }

    private static File icon(File data, String pkg) {
        return new File(data, "icons/hicolor/" + ICON_EDGE + "x" + ICON_EDGE + "/apps/" + pkg
                + ".png");
    }

    // The splits beside an installed app's base.apk. A store delivers the pictures of the device's
    // density in one (split_config.xhdpi.apk), and the icon may be made of them. A feature's split
    // (split_chrome.apk) has Activities, with the one a launcher starts among them in Chrome. Any
    // other APK is taken alone: what lies beside it is not known to be the same app's.
    private static List<String> splits(File apk) {
        final List<String> found = new java.util.ArrayList<>();
        final File[] beside = "base.apk".equals(apk.getName())
                ? apk.getAbsoluteFile().getParentFile().listFiles() : null;
        if (beside == null) return found;
        for (File f : beside) {
            final String n = f.getName();
            if (n.startsWith("split_") && n.endsWith(".apk")) found.add(f.getPath());
        }
        java.util.Collections.sort(found);
        return found;
    }

    // The APK's manifest and resources, read with an AssetManager of its own: none of its
    // code runs, and the process's own resources are not touched.
    private static App load(String apk, String frameworkRes) throws Exception {
        final AssetManager am = AssetManager.class.getDeclaredConstructor().newInstance();
        final java.lang.reflect.Method add =
                AssetManager.class.getMethod("addAssetPath", String.class);
        if (frameworkRes != null && !frameworkRes.isEmpty()) add.invoke(am, frameworkRes);
        add.invoke(am, apk);
        for (String split : splits(new File(apk))) add.invoke(am, split);
        final Resources sys = Resources.getSystem();
        final Resources res = new Resources(am, sys.getDisplayMetrics(), sys.getConfiguration());
        final App app = readManifest(am, apk, res);
        app.res = res;
        return app;
    }

    // Only what an install wrote: the icon goes with an entry that is ours, which the caller
    // has checked. False when there was no entry.
    private static boolean remove(File data, String pkg) throws IOException {
        if (!entry(data, pkg).exists()) return false;
        Files.deleteIfExists(icon(data, pkg).toPath());
        Files.delete(entry(data, pkg).toPath());
        return true;
    }

    // Writes the icon, where the app has one that draws, and the entry. What was done, a
    // line each.
    private static List<String> write(File data, App app, String exec) throws IOException {
        final List<String> did = new java.util.ArrayList<>();
        boolean haveIcon = false;
        if (app.icon != 0) {
            try {
                writeIcon(app.res, app.icon, icon(data, app.pkg));
                haveIcon = true;
                // A desktop that has looked for the icon keeps that there is none until the
                // theme's directory changes (the icon theme spec, "Implementation Notes").
                new File(data, "icons/hicolor").setLastModified(System.currentTimeMillis());
                did.add("wrote " + icon(data, app.pkg));
            } catch (Throwable t) {
                // An entry with a name and no icon is still better than none.
                did.add("no icon (" + t + ")");
            }
        }
        final StringBuilder sb = new StringBuilder();
        sb.append("[Desktop Entry]\n");
        sb.append("Type=Application\n");
        sb.append("Name=").append(value(app.label != null ? app.label : app.pkg, app.pkg))
                .append('\n');
        sb.append("Exec=").append(exec).append('\n');
        if (haveIcon) sb.append("Icon=").append(app.pkg).append('\n');
        sb.append("StartupWMClass=").append(app.pkg).append('\n');
        // A menu made of categories has no place for an entry without one: Plasma lists it
        // under Lost & Found.
        sb.append("Categories=").append(app.categories).append('\n');
        sb.append("Terminal=false\n");
        sb.append(MARK).append(app.pkg).append('\n');
        writeAtomically(entry(data, app.pkg), sb.toString().getBytes(StandardCharsets.UTF_8));
        did.add("wrote " + entry(data, app.pkg));
        return did;
    }

    private static int fail(String why) {
        System.out.println("DESKTOP: FAIL " + why);
        return 1;
    }

    private static final class App {
        String pkg;
        String label;
        int icon;
        boolean launcher;  // it has an enabled MAIN/LAUNCHER activity
        String categories = "Utility;";  // for an app that does not say what it is
        Resources res;
    }

    // The package, and the label and icon a launcher would show: those of the first
    // MAIN/LAUNCHER activity where it gives them, else the application's.
    private static App readManifest(AssetManager am, String apk, Resources res) throws Exception {
        final App app = new App();
        readManifest(am, apk, res, app);
        final String categories = categoriesOf(am, apk);
        if (categories != null) app.categories = categories;
        final String pkg = app.pkg;
        for (String split : splits(new File(apk))) {
            if (app.launcher) break;
            if (new File(split).getName().startsWith("split_config.")) continue;
            final App part = new App();
            readManifest(am, split, res, part);
            if (!part.launcher || pkg == null || !pkg.equals(part.pkg)) continue;
            app.launcher = true;
            if (part.label != null) app.label = part.label;
            if (part.icon != 0) app.icon = part.icon;
        }
        return app;
    }

    private static void readManifest(AssetManager am, String apk, Resources res, App app)
            throws Exception {
        String appLabel = null, actLabel = null;
        int appIcon = 0, actIcon = 0;
        boolean inActivity = false, main = false, launcher = false, found = false;
        final XmlResourceParser xml = HostBootstrap.openBaseManifest(am, apk);
        try {
            for (int ev = xml.getEventType(); ev != XmlResourceParser.END_DOCUMENT && !found;
                 ev = xml.next()) {
                if (ev != XmlResourceParser.START_TAG) continue;
                final String tag = xml.getName();
                if ("manifest".equals(tag)) {
                    app.pkg = xml.getAttributeValue(null, "package");
                } else if ("application".equals(tag)) {
                    appLabel = label(xml, res);
                    appIcon = xml.getAttributeResourceValue(NS, "icon", 0);
                } else if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                    inActivity = xml.getAttributeBooleanValue(NS, "enabled", true);
                    actLabel = label(xml, res);
                    actIcon = xml.getAttributeResourceValue(NS, "icon", 0);
                } else if ("service".equals(tag) || "receiver".equals(tag)
                        || "provider".equals(tag)) {
                    inActivity = false;
                } else if ("intent-filter".equals(tag)) {
                    main = launcher = false;
                } else if ("action".equals(tag)) {
                    main |= Intent.ACTION_MAIN.equals(xml.getAttributeValue(NS, "name"));
                } else if ("category".equals(tag)) {
                    launcher |= Intent.CATEGORY_LAUNCHER.equals(xml.getAttributeValue(NS, "name"));
                }
                found = inActivity && main && launcher;
            }
        } finally {
            xml.close();
        }
        app.launcher = found;
        app.label = found && actLabel != null ? actLabel : appLabel;
        app.icon = found && actIcon != 0 ? actIcon : appIcon;
    }

    // What the app says it is, as the Desktop Menu Specification's categories, or null: by
    // android:appCategory or android:isGame, else by the kind of app it can be started as
    // (Intent.CATEGORY_APP_*, in a filter for ACTION_MAIN).
    private static String categoriesOf(AssetManager am, String apk) throws Exception {
        String kind = null;
        boolean enabled = false, main = false;
        final XmlResourceParser xml = HostBootstrap.openBaseManifest(am, apk);
        try {
            for (int ev = xml.getEventType(); ev != XmlResourceParser.END_DOCUMENT;
                 ev = xml.next()) {
                final String tag = xml.getName();
                if (ev == XmlResourceParser.END_TAG && "intent-filter".equals(tag)) {
                    if (enabled && main && kind != null) return kind;
                    continue;
                }
                if (ev != XmlResourceParser.START_TAG) continue;
                if ("application".equals(tag)) {
                    final String c = ofAppCategory(
                            xml.getAttributeIntValue(NS, "appCategory", -1));
                    if (c != null) return c;
                    if (xml.getAttributeBooleanValue(NS, "isGame", false)) return "Game;";
                } else if ("activity".equals(tag) || "activity-alias".equals(tag)) {
                    enabled = xml.getAttributeBooleanValue(NS, "enabled", true);
                } else if ("service".equals(tag) || "receiver".equals(tag)
                        || "provider".equals(tag)) {
                    enabled = false;
                } else if ("intent-filter".equals(tag)) {
                    main = false;
                    kind = null;
                } else if ("action".equals(tag)) {
                    main |= Intent.ACTION_MAIN.equals(xml.getAttributeValue(NS, "name"));
                } else if ("category".equals(tag)) {
                    final String k = ofIntentCategory(xml.getAttributeValue(NS, "name"));
                    if (k != null) kind = k;
                }
            }
        } finally {
            xml.close();
        }
        return null;
    }

    private static String ofAppCategory(int c) {
        switch (c) {
            case ApplicationInfo.CATEGORY_GAME: return "Game;";
            case ApplicationInfo.CATEGORY_AUDIO: return "AudioVideo;Audio;";
            case ApplicationInfo.CATEGORY_VIDEO: return "AudioVideo;Video;";
            case ApplicationInfo.CATEGORY_IMAGE: return "Graphics;";
            case ApplicationInfo.CATEGORY_SOCIAL: return "Network;";
            case ApplicationInfo.CATEGORY_NEWS: return "Network;News;";
            case ApplicationInfo.CATEGORY_MAPS: return "Utility;Maps;";
            case ApplicationInfo.CATEGORY_PRODUCTIVITY: return "Office;";
            case ApplicationInfo.CATEGORY_ACCESSIBILITY: return "Utility;Accessibility;";
            default: return null;
        }
    }

    private static String ofIntentCategory(String c) {
        if (c == null) return null;
        switch (c) {
            case Intent.CATEGORY_APP_BROWSER: return "Network;WebBrowser;";
            case Intent.CATEGORY_APP_CALCULATOR: return "Utility;Calculator;";
            case Intent.CATEGORY_APP_CALENDAR: return "Office;Calendar;";
            case Intent.CATEGORY_APP_CONTACTS: return "Office;ContactManagement;";
            case Intent.CATEGORY_APP_EMAIL: return "Network;Email;";
            case Intent.CATEGORY_APP_FILES: return "System;FileManager;";
            case Intent.CATEGORY_APP_GALLERY: return "Graphics;Viewer;";
            case Intent.CATEGORY_APP_MAPS: return "Utility;Maps;";
            case Intent.CATEGORY_APP_MARKET: return "System;PackageManager;";
            case Intent.CATEGORY_APP_MESSAGING: return "Network;InstantMessaging;";
            case Intent.CATEGORY_APP_MUSIC: return "AudioVideo;Audio;Player;";
            default: return null;
        }
    }

    private static String label(XmlResourceParser xml, Resources res) {
        try {
            final int id = xml.getAttributeResourceValue(NS, "label", 0);
            final CharSequence cs = id != 0 ? res.getText(id) : xml.getAttributeValue(NS, "label");
            return cs != null && cs.length() > 0 ? cs.toString() : null;
        } catch (RuntimeException e) {
            return null;  // a reference that does not resolve
        }
    }

    // A Java package name: the file names are made from it, so nothing else gets through.
    private static boolean validPackage(String pkg) {
        return pkg != null && pkg.length() <= 255
                && pkg.matches("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z][A-Za-z0-9_]*)+");
    }

    // ACL_DESKTOP_DATA_HOME is for a run whose XDG_DATA_HOME is the app's own and not the
    // desktop's.
    private static File dataHome() {
        final String own = System.getenv("ACL_DESKTOP_DATA_HOME");
        if (own != null && own.startsWith("/")) return new File(own);
        final String xdg = System.getenv("XDG_DATA_HOME");
        if (xdg != null && xdg.startsWith("/")) return new File(xdg);
        final String home = System.getenv("HOME");
        return home != null && home.startsWith("/") ? new File(home, ".local/share") : null;
    }

    private static boolean ours(File entry, String pkg) throws IOException {
        if (entry.length() > 64 * 1024) return false;
        final List<String> lines = Files.readAllLines(entry.toPath(), StandardCharsets.UTF_8);
        return lines.contains(MARK + pkg);
    }

    // A desktop entry string value: one line, with a backslash escaped. The label is the
    // APK's, so a newline in it must not start a key of its own.
    private static String value(String s, String fallback) {
        final StringBuilder sb = new StringBuilder();
        for (int i = 0; i < s.length() && sb.length() < MAX_LABEL; ) {
            final int cp = s.codePointAt(i);
            i += Character.charCount(cp);
            if (Character.isISOControl(cp) || cp == 0x2028 || cp == 0x2029) sb.append(' ');
            else if (cp == '\\') sb.append("\\\\");
            else sb.appendCodePoint(cp);
        }
        final String out = sb.toString().trim();
        return out.isEmpty() ? fallback : out;
    }

    // The Exec key from one argument per line. Each argument is quoted, with the characters
    // the specification reserves inside quotes escaped; then the backslash is escaped again as
    // in any string value, and a percent sign is doubled so it is not a field code.
    private static String execLine(String args) {
        if (args == null) return null;
        final StringBuilder sb = new StringBuilder();
        for (String arg : args.split("\n")) {
            if (arg.isEmpty()) continue;
            final StringBuilder q = new StringBuilder("\"");
            for (int i = 0; i < arg.length(); i++) {
                final char c = arg.charAt(i);
                if (Character.isISOControl(c)) return null;
                if (c == '"' || c == '`' || c == '$' || c == '\\') q.append('\\');
                q.append(c);
            }
            q.append('"');
            if (sb.length() > 0) sb.append(' ');
            sb.append(q.toString().replace("\\", "\\\\").replace("%", "%%"));
        }
        return sb.length() > 0 ? sb.toString() : null;
    }

    private static void writeIcon(Resources res, int id, File out) throws IOException {
        // The densest variant the APK has; it is drawn at the icon's size either way.
        final Drawable d = res.getDrawableForDensity(id, 640, null);
        if (d == null) throw new IOException("the icon resource has no drawable");
        final Bitmap bmp = Bitmap.createBitmap(ICON_EDGE, ICON_EDGE, Bitmap.Config.ARGB_8888);
        try {
            d.setBounds(0, 0, ICON_EDGE, ICON_EDGE);
            d.draw(new Canvas(bmp));
            final java.io.ByteArrayOutputStream png = new java.io.ByteArrayOutputStream();
            if (!bmp.compress(Bitmap.CompressFormat.PNG, 100, png)) {
                throw new IOException("PNG encoding failed");
            }
            writeAtomically(out, png.toByteArray());
        } finally {
            bmp.recycle();
        }
    }

    // Written beside the target and renamed over it, so a reader never sees half a file.
    private static void writeAtomically(File out, byte[] bytes) throws IOException {
        final File dir = out.getParentFile();
        Files.createDirectories(dir.toPath());
        final File tmp = File.createTempFile(".a4l-", ".tmp", dir);
        try {
            try (FileOutputStream os = new FileOutputStream(tmp)) {
                os.write(bytes);
            }
            // createTempFile makes it private to the owner; the desktop only needs to read it.
            tmp.setReadable(true, false);
            Files.move(tmp.toPath(), out.toPath(), StandardCopyOption.REPLACE_EXISTING,
                    StandardCopyOption.ATOMIC_MOVE);
        } finally {
            Files.deleteIfExists(tmp.toPath());
        }
    }
}
