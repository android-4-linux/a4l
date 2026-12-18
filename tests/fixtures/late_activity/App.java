// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app whose Activity is not in classes.dex. Its Application unpacks the dex file that has
// it from the APK's assets, and its AppComponentFactory makes the Activity from there.
package com.acl.late;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.app.Application;
import android.content.Intent;
import android.util.Log;

import dalvik.system.DexClassLoader;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;

public class App extends Application {
    static ClassLoader late;

    @Override public void onCreate() {
        super.onCreate();
        Log.i("acl", "LATE: application");
        final File dex = new File(getCodeCacheDir(), "late.dex");
        try (InputStream in = getAssets().open("late.dex");
                FileOutputStream out = new FileOutputStream(dex)) {
            final byte[] b = new byte[8192];
            for (int n = in.read(b); n > 0; n = in.read(b)) out.write(b, 0, n);
        } catch (java.io.IOException e) {
            Log.i("acl", "LATE: no dex file: " + e);
            return;
        }
        dex.setReadOnly();
        late = new DexClassLoader(dex.getPath(), null, null, getClassLoader());
    }

    public static class Factory extends AppComponentFactory {
        @Override public Activity instantiateActivity(ClassLoader cl, String name, Intent intent)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            Log.i("acl", "LATE: factory " + name + " action=" + intent.getAction() + " component="
                    + intent.getComponent().flattenToShortString());
            return super.instantiateActivity(late != null ? late : cl, name, intent);
        }
    }
}
