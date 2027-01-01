// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_feature_split_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// The classes in the feature split: the app's launcher Activity, a second Activity, a Service,
// a receiver and a provider, all declared in the split's manifest only, as Chrome declares its
// own. The launcher reaches each of them, and the split's asset, and asks for the split's
// Context and for that of a split that is not installed.
//
// Logs "FEATURE:" lines.
package com.acl.feature;

import android.app.Activity;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager.NameNotFoundException;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.IBinder;
import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.util.Arrays;

public class Feature extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        Main.log("launcher onCreate");
        try (BufferedReader r = new BufferedReader(
                new InputStreamReader(getAssets().open("feature.txt")))) {
            Main.log(r.readLine());
        } catch (IOException e) {
            Main.log("no asset: " + e);
        }
        // Isolated: the split's own loader, over the base's, and the same in its context.
        final ClassLoader own = Feature.class.getClassLoader();
        Main.log("loader " + (own != Main.class.getClassLoader()) + " over the base's "
                + (own.getParent() == Main.class.getClassLoader()) + " in the context "
                + (getBaseContext().getClassLoader() == own && getClassLoader() == own));
        try {
            Main.log("splits " + Arrays.toString(
                    getPackageManager().getPackageInfo(getPackageName(), 0).splitNames));
            final Context c = createContextForSplit("feature");
            Main.log("context loads " + c.getClassLoader()
                    .loadClass("com.acl.feature.Feature$Data").getSimpleName() + " "
                    + (c.getClassLoader() == own));
        } catch (NameNotFoundException | ClassNotFoundException e) {
            Main.log("the split's context: " + e);
        }
        // An app may put its own class loader on the context under every wrapper, by the name
        // ContextImpl has for it (Chrome does, for a split).
        try {
            Context base = getApplication();
            while (base instanceof android.content.ContextWrapper)
                base = ((android.content.ContextWrapper) base).getBaseContext();
            final ClassLoader mine = new ClassLoader(getClassLoader()) {};
            final java.lang.reflect.Field f = base.getClass().getDeclaredField("mClassLoader");
            f.setAccessible(true);
            f.set(base, mine);
            Main.log("own class loader " + (getApplication().getClassLoader() == mine
                    && base.getClassLoader() == mine ? "used" : "not used"));
            f.set(base, null);
        } catch (ReflectiveOperationException e) {
            Main.log("own class loader: " + e);
        }
        try {
            createContextForSplit("absent");
            Main.log("absent split given");
        } catch (NameNotFoundException e) {
            Main.log("absent split refused");
        }
        Main.log("provider " + getContentResolver().getType(
                Uri.parse("content://com.acl.feature.data/x")));
        startService(new Intent(this, Work.class));
    }

    static boolean loaderIsContexts(Context c, Class<?> of) {
        return c.getClassLoader() == of.getClassLoader();
    }

    public static class Work extends Service {
        @Override public int onStartCommand(Intent intent, int flags, int startId) {
            Main.log("service started " + loaderIsContexts(this, Work.class));
            sendBroadcast(new Intent("com.acl.feature.HEARD").setPackage(getPackageName()));
            stopSelf();
            return START_NOT_STICKY;
        }

        @Override public IBinder onBind(Intent intent) {
            return null;
        }
    }

    public static class Heard extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            Main.log("receiver heard " + loaderIsContexts(context, Heard.class));
            context.startActivity(new Intent(context, Second.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK));
        }
    }

    public static class Second extends Activity {
        @Override protected void onResume() {
            super.onResume();
            Main.log("second onResume");
            finish();
        }
    }

    public static class Data extends ContentProvider {
        @Override public boolean onCreate() {
            return true;
        }

        @Override public String getType(Uri uri) {
            return "feature/type " + loaderIsContexts(getContext(), Data.class);
        }

        @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) {
            return null;
        }

        @Override public Uri insert(Uri uri, ContentValues values) {
            return null;
        }

        @Override public int delete(Uri uri, String selection, String[] args) {
            return 0;
        }

        @Override public int update(Uri u, ContentValues v, String s, String[] a) {
            return 0;
        }
    }
}
