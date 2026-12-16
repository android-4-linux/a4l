// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Activity lifecycle, Intent
// FLAG_ACTIVITY_CLEAR_TOP and FLAG_ACTIVITY_SINGLE_TOP, Activity.onNewIntent). No GPL-3.0
// sources.
//
// A link in the app's own scheme, opened from its main screen, goes to a screen that takes
// links (as Waze's launch screen takes its own waze:// links) and passes it on to the main
// screen that is already there: it starts that one with FLAG_ACTIVITY_CLEAR_TOP, which clears
// itself from the task, and finishes. It does so from onStart for the first link and from
// onResume for the second, which it sends to the main screen's <activity-alias>. The main
// screen gets each link in onNewIntent.
//
// The fixture logs each screen's lifecycle and each link the main screen is given.
package com.acl.linkhop;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    static final String SCHEME = "a4l-test-hop";
    static boolean sAsked;

    static void log(String s) {
        Log.i("acl", "LINKHOP: " + s);
    }

    void open(final String step) {
        getWindow().getDecorView().post(new Runnable() {
            @Override public void run() {
                startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(SCHEME + "://hop/" + step)));
            }
        });
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View plain = new View(this);
        plain.setBackgroundColor(0xFF404040);
        setContentView(plain);
        log("main onCreate");
    }

    @Override
    protected void onResume() {
        super.onResume();
        log("main onResume");
        if (!sAsked) {
            sAsked = true;
            open("start");
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        final Uri data = intent.getData();
        log("main given " + data);
        if (data != null && "start".equals(data.getLastPathSegment())) open("resume");
    }

    public static class Link extends Activity {
        String step;

        void hop() {
            log("link " + step + " passes the link on");
            final Intent on = "resume".equals(step)
                    ? new Intent().setClassName(this, "com.acl.linkhop.Home")
                    : new Intent(this, Main.class);
            startActivity(on.addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP)
                    .setData(getIntent().getData()));
            finish();
        }

        @Override
        protected void onCreate(Bundle b) {
            super.onCreate(b);
            final Uri data = getIntent().getData();
            step = data != null ? data.getLastPathSegment() : "none";
            log("link " + step + " onCreate");
        }

        @Override protected void onStart() {
            super.onStart();
            log("link " + step + " onStart");
            if ("start".equals(step)) hop();
        }

        @Override protected void onResume() {
            super.onResume();
            log("link " + step + " onResume");
            if ("resume".equals(step)) hop();
        }

        @Override protected void onPause() { super.onPause(); log("link " + step + " onPause"); }
        @Override protected void onStop() { super.onStop(); log("link " + step + " onStop"); }
        @Override protected void onDestroy() { super.onDestroy(); log("link " + step + " onDestroy"); }
    }
}
