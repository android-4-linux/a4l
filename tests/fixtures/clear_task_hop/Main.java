// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_clear_task_hop_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// A setup screen started with FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK finds it has
// nothing to show: from its own onCreate it starts the home screen and finishes. The task's
// earlier screens must be cleared, and the home screen kept. Teams' setup screen does this
// once an account has been set up.
//
// With List as the launcher instead: a list starts a call screen, declared singleInstance, with
// the same flags. That screen has a task of its own on Android, so the list is not cleared and
// comes back when the call screen finishes; a page the call screen starts with the flags clears
// the list and not the call screen. Conversations' call screen is started this way.
//
// With Again as the launcher: a singleTop screen starts itself with the flags and finishes.
// Android makes a new one and does not give the Intent to the one that is there.
//
// Logs "CLEARHOP:" lines. Home logs "home alive" 1.5 s after it is resumed, then finishes.
package com.acl.clearhop;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "CLEARHOP: " + s);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        log("main onCreate");
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                startActivity(new Intent(Main.this, Setup.class).addFlags(
                        Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK));
            }
        }, 300);
    }

    @Override protected void onDestroy() {
        log("main onDestroy");
        super.onDestroy();
    }

    static final int CLEAR = Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK;

    static void later(Runnable r) {
        new Handler(Looper.getMainLooper()).postDelayed(r, 500);
    }

    /** Starts the call screen twice: one that finishes, then one that starts a page. */
    public static class List extends Activity {
        private int mResumed;

        @Override protected void onResume() {
            super.onResume();
            final int n = ++mResumed;
            log("list onResume " + n);
            later(() -> startActivity(new Intent(this, Call.class).putExtra("page", n == 2)
                    .addFlags(CLEAR)));
        }

        @Override protected void onDestroy() {
            log("list onDestroy after " + mResumed);
            super.onDestroy();
        }
    }

    public static class Call extends Activity {
        private boolean mPage;

        @Override protected void onResume() {
            super.onResume();
            log("call onResume");
            if (getIntent().getBooleanExtra("page", false) && !mPage) {
                mPage = true;
                later(() -> startActivity(new Intent(this, Page.class).addFlags(CLEAR)));
            } else {
                later(this::finish);
            }
        }

        @Override protected void onDestroy() {
            log("call onDestroy");
            super.onDestroy();
        }
    }

    public static class Page extends Activity {
        @Override protected void onResume() {
            super.onResume();
            log("page onResume");
            later(this::finish);
        }
    }

    /** singleTop, and on top when it is started with the flags: made again all the same. */
    public static class Again extends Activity {
        private static int sMade;
        private final int mNumber = ++sMade;

        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            log("again " + mNumber + " onCreate");
        }

        @Override protected void onResume() {
            super.onResume();
            if (mNumber == 1) {
                later(() -> {
                    startActivity(new Intent(this, Again.class).addFlags(
                            CLEAR | Intent.FLAG_ACTIVITY_SINGLE_TOP));
                    finish();
                });
            } else {
                later(() -> {
                    log("again " + mNumber + " alive=" + !isDestroyed());
                    finish();
                });
            }
        }

        @Override protected void onNewIntent(Intent i) {
            super.onNewIntent(i);
            log("again " + mNumber + " onNewIntent");
        }
    }

    public static class Setup extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            log("setup onCreate");
            startActivity(new Intent(this, Home.class));
            finish();
        }

        @Override protected void onDestroy() {
            log("setup onDestroy");
            super.onDestroy();
        }
    }

    public static class Home extends Activity {
        private boolean mAlive;

        @Override protected void onResume() {
            super.onResume();
            log("home onResume");
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    if (isDestroyed()) return;
                    mAlive = true;
                    log("home alive");
                    // A call screen's "Share screen": declined here, and answered.
                    startActivityForResult(getSystemService(
                            android.media.projection.MediaProjectionManager.class)
                            .createScreenCaptureIntent(), CAPTURE);
                }
            }, 1500);
        }

        private static final int CAPTURE = 5;

        @Override protected void onActivityResult(int request, int result, Intent data) {
            log("capture answered request=" + request + " canceled="
                    + (result == RESULT_CANCELED));
            new Thread(this::endTask).start();
        }

        /** The app finds its own task, as a call screen that watches for it does, and ends it. */
        private void endTask() {
            final java.util.List<android.app.ActivityManager.AppTask> tasks =
                    getSystemService(android.app.ActivityManager.class).getAppTasks();
            final android.app.ActivityManager.RecentTaskInfo t =
                    tasks.size() == 1 ? tasks.get(0).getTaskInfo() : null;
            log("task found=" + (t != null && t.taskId > 0 && t.taskId == getTaskId()
                    && t.id == t.taskId && t.isRunning)
                    + " activities=" + (t != null ? t.numActivities : -1)
                    + " top=" + (t != null && getComponentName().equals(t.topActivity)));
            if (t != null) tasks.get(0).finishAndRemoveTask();
            else runOnUiThread(this::finish);
        }

        @Override protected void onDestroy() {
            log(mAlive ? "home onDestroy after alive" : "home onDestroy before alive");
            super.onDestroy();
        }
    }
}
