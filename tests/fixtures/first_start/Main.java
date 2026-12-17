// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_first_start_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// How an app's first Activity starts. Main starts Next from onCreate and finishes, as a router
// screen does; Late, named with --main, does the same from onStart. Next then checks what an
// app met when it started under a4l: a lifecycle whose enums a code shrinker has changed, a
// window that asks for hardware acceleration, and the list of hosts a proxy is not used for.
//
// Logs "FIRST:" lines, the last one "next done".
package com.acl.first;

import android.app.Activity;
import android.content.Intent;
import android.graphics.PixelFormat;
import android.net.ProxyInfo;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;

import java.util.Arrays;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "FIRST: " + s);
    }

    // Logs every step under the name of the class.
    public static class Logged extends Activity {
        private final String mName = getClass().getSimpleName().toLowerCase(java.util.Locale.ROOT);

        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            log(mName + " onCreate newTask="
                    + ((getIntent().getFlags() & Intent.FLAG_ACTIVITY_NEW_TASK) != 0));
        }

        @Override protected void onStart() { super.onStart(); log(mName + " onStart"); }
        @Override protected void onResume() { super.onResume(); log(mName + " onResume"); }
        @Override protected void onPause() { log(mName + " onPause"); super.onPause(); }
        @Override protected void onStop() { log(mName + " onStop"); super.onStop(); }
        @Override protected void onDestroy() { log(mName + " onDestroy"); super.onDestroy(); }
    }

    public static class Router extends Logged {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            startActivity(new Intent(this, Next.class));
            finish();
        }
    }

    public static class Late extends Logged {
        @Override protected void onStart() {
            super.onStart();
            startActivity(new Intent(this, Next.class));
            finish();
        }
    }

    // The shape of androidx.lifecycle.LifecycleRegistry, which a4l tells by its enums: 7 events
    // and 5 states. The test takes values() out of both, as a shrinker does.
    public enum Event { CREATE, START, RESUME, PAUSE, STOP, DESTROY, ANY }
    public enum State { DESTROYED, INITIALIZED, CREATED, STARTED, RESUMED }

    public static class Registry {
        private State mState = State.CREATED;

        public State getCurrentState() { return mState; }

        public void handle(Event e) {
            if (e == Event.START) mState = State.STARTED;
            if (e == Event.RESUME) mState = State.RESUMED;
        }
    }

    public static class Next extends Logged {
        private final Registry mRegistry = new Registry();

        public Registry getLifecycle() { return mRegistry; }

        @Override protected void onResume() {
            super.onResume();
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() { check(); }
            }, 1000);
        }

        private void check() {
            log("registry " + mRegistry.getCurrentState().name());
            try {
                Event.class.getEnumConstants();
                log("values present");
            } catch (RuntimeException e) {
                log("values absent");
            }
            try {
                View v = new View(this);
                getWindowManager().addView(v, new WindowManager.LayoutParams(40, 40,
                        WindowManager.LayoutParams.TYPE_APPLICATION,
                        WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED
                                | WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE,
                        PixelFormat.TRANSLUCENT));
                log("window added");
                getWindowManager().removeViewImmediate(v);
            } catch (Throwable t) {
                log("window " + t);
            }
            try {
                log("proxy " + Arrays.toString(ProxyInfo.buildDirectProxy("proxy.example", 8080,
                        Arrays.asList("a.example", "b.example")).getExclusionList())
                        + " " + ProxyInfo.buildDirectProxy("proxy.example", 8080)
                                .getExclusionList().length);
            } catch (Throwable t) {
                log("proxy " + t);
            }
            log("next done");
            finish();
        }
    }
}
