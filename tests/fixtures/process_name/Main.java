// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_process_name_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// An app with a provider in its main process and one in a process of its own (":two"). The
// Application logs the process name three ways an app reads it, and two seconds later the
// app's running processes; each provider logs that it was made. Zoom asks
// Application.getProcessName() whether it is its ":conf" process, and looks for that process
// among the running ones, before it starts a meeting there.
//
// Logs "PROC:" lines.
package com.acl.proc;

import android.app.Activity;
import android.app.Application;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "PROC: " + s);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        finish();
    }

    public static class App extends Application {
        @Override public void onCreate() {
            super.onCreate();
            log("app process=" + Application.getProcessName()
                    + " argv0=" + android.os.Process.myProcessName()
                    + " info=" + getApplicationInfo().processName);
            new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(
                    new Runnable() {
                        @Override public void run() {
                            logProcesses();
                        }
                    }, 2000);
        }

        void logProcesses() {
            java.util.List<android.app.ActivityManager.RunningAppProcessInfo> list =
                    ((android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE))
                            .getRunningAppProcesses();
            java.util.TreeSet<String> names = new java.util.TreeSet<>();
            if (list != null) {
                for (android.app.ActivityManager.RunningAppProcessInfo i : list) {
                    names.add(i.processName);
                }
            }
            log("processes in " + Application.getProcessName() + "=" + names);
        }
    }

    abstract static class Logged extends ContentProvider {
        abstract String which();

        @Override public boolean onCreate() {
            log("provider " + which());
            return true;
        }

        @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) {
            return null;
        }

        @Override public String getType(Uri u) {
            return null;
        }

        @Override public Uri insert(Uri u, ContentValues v) {
            return null;
        }

        @Override public int delete(Uri u, String s, String[] a) {
            return 0;
        }

        @Override public int update(Uri u, ContentValues v, String s, String[] a) {
            return 0;
        }
    }

    public static class MainProvider extends Logged {
        @Override String which() {
            return "main";
        }
    }

    public static class TwoProvider extends Logged {
        @Override String which() {
            return "two";
        }
    }
}
