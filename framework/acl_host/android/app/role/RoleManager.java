// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the names are those of the public android.app.role.RoleManager and of
// the calls AOSP's framework makes to it (Apache-2.0). No GPL-3.0 sources.
package android.app.role;

import android.content.Intent;
import android.os.UserHandle;

import java.util.ArrayList;
import java.util.List;

/**
 * Which app is the browser, the dialer, the SMS app. On Android this class is in the permission
 * module, not in the framework a4l builds. The SMS role is the one role here: the user is asked
 * when an app asks for it (HostPermissions), and each process knows of its own app only.
 * This class is on the boot class path and a4l's host classes are not, so the answers come
 * through {@link Host}, which the app's Context gives it.
 */
public final class RoleManager {
    public static final String ROLE_ASSISTANT = "android.app.role.ASSISTANT";
    public static final String ROLE_BROWSER = "android.app.role.BROWSER";
    public static final String ROLE_CALL_REDIRECTION = "android.app.role.CALL_REDIRECTION";
    public static final String ROLE_CALL_SCREENING = "android.app.role.CALL_SCREENING";
    public static final String ROLE_DIALER = "android.app.role.DIALER";
    public static final String ROLE_EMERGENCY = "android.app.role.EMERGENCY";
    public static final String ROLE_HOME = "android.app.role.HOME";
    public static final String ROLE_SMS = "android.app.role.SMS";

    /** a4l's answers. Not public API. */
    public interface Host {
        boolean available(String roleName);

        boolean held(String roleName);

        /** The app that has the role, or null. */
        String holder(String roleName);
    }

    private final Host mHost;

    /** One for each app, made by its Context. Not public API. */
    public RoleManager(Host host) {
        mHost = host;
    }

    public boolean isRoleAvailable(String roleName) {
        return mHost != null && mHost.available(roleName);
    }

    public boolean isRoleHeld(String roleName) {
        return mHost != null && mHost.held(roleName);
    }

    public Intent createRequestRoleIntent(String roleName) {
        return new Intent("android.app.role.action.REQUEST_ROLE")
                .putExtra("android.intent.extra.ROLE_NAME", roleName);
    }

    // Not public API. The framework calls these: Telephony.Sms.getDefaultSmsPackage comes to
    // getSmsRoleHolder. Null and an empty list are its answers for a role nobody has.
    public List<String> getRoleHolders(String roleName) {
        final List<String> holders = new ArrayList<>();
        final String holder = mHost == null ? null : mHost.holder(roleName);
        if (holder != null) holders.add(holder);
        return holders;
    }

    public List<String> getRoleHoldersAsUser(String roleName, UserHandle user) {
        return getRoleHolders(roleName);
    }

    public String getBrowserRoleHolder(int userId) {
        return null;
    }

    public String getSmsRoleHolder(int userId) {
        return mHost == null ? null : mHost.holder(ROLE_SMS);
    }
}
