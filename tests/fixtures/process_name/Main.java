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
// The main process also binds TwoService and starts StartedService, both of which the
// manifest puts in ":two", and logs which process answered. With the processes running apart
// (ACL_PROCESSES=split and the app broker) that is ":two"; otherwise the main process hosts
// them, as a4l did. It starts TwoActivity, also of ":two", the same way, and calls
// TwoProvider, which the manifest puts in ":two" too. Its broadcast reaches ":two"'s
// receiver.
//
// Logs "PROC:" lines.
package com.acl.proc;

import android.app.Activity;
import android.app.Application;
import android.app.Service;
import android.content.ComponentName;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Intent;
import android.content.ServiceConnection;
import android.database.Cursor;
import android.net.Uri;
import android.os.Binder;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.util.Log;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "PROC: " + s);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        finish();
    }

    /** All of /proc/self/cmdline without the NULs after it: the process name, as on Android. */
    static String commandLine() {
        try {
            return new String(java.nio.file.Files.readAllBytes(
                    java.nio.file.Paths.get("/proc/self/cmdline")),
                    java.nio.charset.StandardCharsets.UTF_8).replaceAll("\0+$", "");
        } catch (java.io.IOException e) {
            return e.toString();
        }
    }

    public static class App extends Application {
        // Asked for as the class is set up, before there is an Application. Prime Video did
        // not start where this threw.
        static final java.io.File EARLY = shared();

        static java.io.File shared() {
            return android.os.Environment.getExternalStoragePublicDirectory(
                    android.os.Environment.DIRECTORY_DOWNLOADS);
        }

        @Override public void onCreate() {
            super.onCreate();
            log("shared directory, early: " + (EARLY != null && EARLY.equals(shared())));
            log("app process=" + Application.getProcessName()
                    + " argv0=" + android.os.Process.myProcessName()
                    + " info=" + getApplicationInfo().processName
                    + " cmdline=" + commandLine());
            log("ids inet=" + android.os.Process.getGidForName("inet")
                    + " app=" + android.os.Process.getUidForName("u0_a7")
                    + " none=" + android.os.Process.getGidForName("no such group"));
            new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(
                    new Runnable() {
                        @Override public void run() {
                            logProcesses();
                        }
                    }, 2000);
            if (getPackageName().equals(Application.getProcessName())) {
                useTwo();
            } else {
                // A broadcast the main process sends reaches this one's receivers too.
                registerReceiver(new android.content.BroadcastReceiver() {
                    @Override public void onReceive(android.content.Context c, Intent i) {
                        log("ping in " + Application.getProcessName()
                                + " code " + getResultCode());
                    }
                }, new android.content.IntentFilter(getPackageName() + ".PING"));
            }
        }

        // Binds TwoService and asks it which process it is in; starts StartedService, and
        // stops it 1.5 s later.
        void useTwo() {
            bindService(new Intent(this, TwoService.class), new ServiceConnection() {
                @Override public void onServiceConnected(ComponentName n, IBinder b) {
                    Parcel d = Parcel.obtain();
                    Parcel r = Parcel.obtain();
                    try {
                        b.transact(IBinder.FIRST_CALL_TRANSACTION, d, r, 0);
                        log("bound: two said " + r.readString());
                    } catch (Exception e) {
                        log("bound: the call failed: " + e);
                    } finally {
                        d.recycle();
                        r.recycle();
                    }
                }

                @Override public void onServiceDisconnected(ComponentName n) {}
            }, BIND_AUTO_CREATE);
            startService(new Intent(this, StartedService.class));
            startActivity(new Intent(this, TwoActivity.class)
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            // A broadcast for the app's receivers, once ":two" has had time to start.
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    // By a PendingIntent, whose result code the receivers get.
                    try {
                        android.app.PendingIntent.getBroadcast(App.this, 0,
                                new Intent(getPackageName() + ".PING")
                                        .setPackage(getPackageName()),
                                android.app.PendingIntent.FLAG_IMMUTABLE).send(7);
                    } catch (android.app.PendingIntent.CanceledException e) {
                        log("ping: " + e);
                    }
                }
            }, 3000);
            // TwoProvider's call, off the main thread: reaching another process waits for it.
            new Thread(new Runnable() {
                @Override public void run() {
                    try {
                        Bundle b = getContentResolver().call(
                                Uri.parse("content://" + getPackageName() + ".two"), "where",
                                null, null);
                        log("provider call: two answered from "
                                + (b == null ? "nowhere" : b.getString("process")));
                    } catch (RuntimeException e) {
                        log("provider call: failed: " + e);
                    }
                }
            }).start();
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    stopService(new Intent(App.this, StartedService.class));
                }
            }, 1500);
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

    public static class TwoService extends Service {
        @Override public void onCreate() {
            super.onCreate();
            log("service two created in " + Application.getProcessName());
        }

        @Override public IBinder onBind(Intent i) {
            return new Binder() {
                @Override protected boolean onTransact(int code, Parcel data, Parcel reply,
                        int flags) {
                    if (code != FIRST_CALL_TRANSACTION) return false;
                    reply.writeString(Application.getProcessName());
                    return true;
                }
            };
        }
    }

    public static class TwoActivity extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            log("activity two created in " + Application.getProcessName());
        }
    }

    public static class StartedService extends Service {
        @Override public int onStartCommand(Intent i, int flags, int id) {
            log("started in " + Application.getProcessName());
            return START_NOT_STICKY;
        }

        @Override public IBinder onBind(Intent i) {
            return null;
        }

        @Override public void onDestroy() {
            log("started stopped in " + Application.getProcessName());
            super.onDestroy();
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

        // "where": the process the provider runs in.
        @Override public Bundle call(String method, String arg, Bundle extras) {
            if (!"where".equals(method)) return null;
            Bundle b = new Bundle();
            b.putString("process", Application.getProcessName());
            return b;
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
