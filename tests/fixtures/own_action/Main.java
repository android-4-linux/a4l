// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Intent resolution,
// PackageManager.resolveActivity). No GPL-3.0 sources.
//
// An app starts a screen of its own by an action it made up, with no component and no data, as
// Play services does between the screens of its sign-in. The screen holds an object with a
// method of a later Android, whose return type this one does not have. The fixture logs what resolves
// and which screens open.
package com.acl.ownaction;

import android.app.Activity;
import android.app.ComponentCaller;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    static final String NEXT = "com.acl.ownaction.NEXT";
    static final String BARE = "com.acl.ownaction.BARE";

    static void log(String s) {
        Log.i("acl", "OWNACTION: " + s);
    }

    private void resolves(String what, Intent intent, int flags) {
        final ResolveInfo r = getPackageManager().resolveActivity(intent, flags);
        log(what + " resolves to " + (r == null ? "nothing" : r.activityInfo.name));
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View plain = new View(this);
        setContentView(plain);
        resolves("next", new Intent(NEXT), 0);
        resolves("unknown", new Intent("com.acl.ownaction.UNKNOWN"), 0);
        // Its filter has no CATEGORY_DEFAULT: a query finds it, a start does not.
        resolves("bare", new Intent(BARE), 0);
        resolves("bare for a start", new Intent(BARE), PackageManager.MATCH_DEFAULT_ONLY);
        // One of Android's actions is for any app that takes it, unless the app names itself.
        resolves("send", new Intent(Intent.ACTION_SEND), 0);
        resolves("send to itself", new Intent(Intent.ACTION_SEND).setPackage(getPackageName()), 0);
        resolves("next of another app", new Intent(NEXT).setPackage("com.acl.other"), 0);
        plain.post(new Runnable() {
            @Override public void run() {
                startActivity(new Intent(NEXT));
            }
        });
    }

    // getCaller() is a later Android's. Declared twice, it makes Class.getMethods() compare the
    // two return types, and so look for ComponentCaller.
    static class Holder {
        public ComponentCaller getCaller() { return null; }
    }

    static class NextHolder extends Holder {
        @Override public ComponentCaller getCaller() { return null; }
    }

    public static class Next extends Activity {
        final NextHolder holder = new NextHolder();

        @Override protected void onResume() {
            super.onResume();
            log("next is open");
        }

    }

    public static class Bare extends Activity {}

    public static class Send extends Activity {}
}
