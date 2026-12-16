// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; PackageManager.setComponentEnabledSetting as the Android SDK
// documents it. No GPL-3.0 sources.
package org.acl.internal;

import android.content.ComponentName;
import android.content.pm.PackageManager;

import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.Collections;
import java.util.Map;
import java.util.TreeMap;

/**
 * Which of its components the app has turned on or off (setComponentEnabledSetting), over what
 * its manifest says. The setting used to be dropped. An app ships a component off and turns it
 * on once it can be used: Play services does so with most of its screens, and another app that
 * asked for one found nothing.
 *
 * <p>Kept in a4l_components in the app's data directory, one "state class" line each, so a
 * setting lasts and the app's other processes see it.
 */
final class ComponentStates {
    private static final String TAG = "acl";
    private static final String FILE = "a4l_components";
    private static final int MAX_BYTES = 1 << 20;
    // How long what was read is used before the file is looked at again.
    private static final long LOOK_MS = 100;

    private static Map<String, Integer> sStates = Collections.emptyMap();
    private static long sLookedAt = -LOOK_MS, sModified = -1, sLength = -1;

    private ComponentStates() {}

    /** Whether the component of this app is on; {@code declared} is what the manifest says. */
    static boolean enabled(String name, boolean declared) {
        final int state = get(name);
        return state == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT ? declared
                : state == PackageManager.COMPONENT_ENABLED_STATE_ENABLED;
    }

    static synchronized int get(String name) {
        final File file = file();
        if (file == null || name == null) return PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;
        final long now = android.os.SystemClock.uptimeMillis();
        if (now - sLookedAt >= LOOK_MS) {
            sLookedAt = now;
            final long modified = file.lastModified(), length = file.length();
            if (modified != sModified || length != sLength) read(file);
        }
        final Integer state = sStates.get(name);
        return state == null ? PackageManager.COMPONENT_ENABLED_STATE_DEFAULT : state;
    }

    /** Sets one of this app's; another app's is not its to set. */
    static synchronized void set(ComponentName component, int state, String pkg) {
        if (component == null) return;
        if (state < PackageManager.COMPONENT_ENABLED_STATE_DEFAULT
                || state > PackageManager.COMPONENT_ENABLED_STATE_DISABLED_UNTIL_USED) {
            throw new IllegalArgumentException("Invalid new component state: " + state);
        }
        final String name = component.getClassName();
        final File file = file();
        if (file == null || !pkg.equals(component.getPackageName())
                || name.isEmpty() || name.indexOf('\n') >= 0) {
            android.util.Log.w(TAG, "setComponentEnabledSetting: "
                    + component.flattenToShortString() + " left as it is");
            return;
        }
        // Read again under the lock: another process of the app may have set one since.
        try (RandomAccessFile lock = new RandomAccessFile(
                     new File(file.getParentFile(), "." + FILE + ".lock"), "rw");
             java.nio.channels.FileLock held = lock.getChannel().lock()) {
            read(file);
            final Integer had = sStates.get(name);
            if ((had == null ? 0 : had) == state) return;
            final Map<String, Integer> next = new TreeMap<>(sStates);
            if (state == PackageManager.COMPONENT_ENABLED_STATE_DEFAULT) next.remove(name);
            else next.put(name, state);
            write(file, next);
            sStates = next;
            sModified = file.lastModified();
            sLength = file.length();
        } catch (IOException e) {
            android.util.Log.w(TAG, "setComponentEnabledSetting: " + name + " not kept: " + e);
        }
    }

    private static File file() {
        final HostBootstrap.AppContext c = HostBootstrap.sAppContext;
        return c == null ? null : new File(c.getDataDir(), FILE);
    }

    private static void read(File file) {
        // Taken before the read: one replaced meanwhile is read again.
        final long modified = file.lastModified(), length = file.length();
        final Map<String, Integer> out = new TreeMap<>();
        if (length > 0 && length <= MAX_BYTES) {
            try {
                for (String line : new String(Files.readAllBytes(file.toPath()),
                        StandardCharsets.UTF_8).split("\n")) {
                    if (line.length() > 2 && line.charAt(1) == ' '
                            && line.charAt(0) >= '1' && line.charAt(0) <= '4') {
                        out.put(line.substring(2), line.charAt(0) - '0');
                    }
                }
            } catch (IOException e) {
                android.util.Log.w(TAG, "component settings not read from " + file + ": " + e);
                return;
            }
        }
        sStates = out;
        sModified = modified;
        sLength = length;
    }

    // Written beside the file and renamed over it, so it is always whole.
    private static void write(File file, Map<String, Integer> states) throws IOException {
        final StringBuilder text = new StringBuilder();
        for (Map.Entry<String, Integer> e : states.entrySet())
            text.append(e.getValue()).append(' ').append(e.getKey()).append('\n');
        final File tmp = new File(file.getParentFile(), "." + FILE + ".tmp");
        Files.write(tmp.toPath(), text.toString().getBytes(StandardCharsets.UTF_8));
        Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING,
                StandardCopyOption.ATOMIC_MOVE);
    }
}
