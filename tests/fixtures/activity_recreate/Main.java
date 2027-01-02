// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; public Android API only. No GPL-3.0 sources.
//
// Activity.recreate(). The app's AppComponentFactory makes a splash screen for the main
// Activity, which calls recreate() to be replaced by the real one, as Messenger's does. The
// real one then calls it with state to keep, and once more while another Activity it waits for
// a result from is over it.
package com.acl.recreate;

import android.app.Activity;
import android.app.AppComponentFactory;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.widget.EditText;

public class Main extends Activity {
    private static final int FIELD = 7;
    private static final Handler sMain = new Handler(Looper.getMainLooper());
    private static boolean sReady;
    private static int sMade;
    private static Main sLast;

    private final int mNumber = ++sMade;
    private int mSaved;
    private Object mKept = new Object();
    private EditText mField;

    static void say(String what) {
        Log.i("acl", "RECREATE: " + what);
    }

    public static class Factory extends AppComponentFactory {
        @Override public Activity instantiateActivity(ClassLoader cl, String name, Intent intent)
                throws InstantiationException, IllegalAccessException, ClassNotFoundException {
            say("factory " + name + " ready=" + sReady);
            if (!sReady && name.equals(Main.class.getName())) return new Splash();
            return super.instantiateActivity(cl, name, intent);
        }
    }

    public static class Splash extends Activity {
        @Override protected void onCreate(Bundle state) {
            super.onCreate(state);
            say("splash is " + getComponentName().getShortClassName() + ", " + getTitle());
            getWindow().getDecorView().setBackgroundColor(Color.RED);
            sMain.postDelayed(() -> {
                sReady = true;
                recreate();
                say("splash goes on after recreate()");
            }, 500);
        }
        @Override protected void onDestroy() {
            super.onDestroy();
            say("splash destroyed changing=" + isChangingConfigurations());
        }
    }

    public static class Child extends Activity {
        @Override protected void onResume() {
            super.onResume();
            // Under this one, and stopped.
            sMain.postDelayed(() -> {
                sLast.recreate();
                sMain.postDelayed(() -> {
                    setResult(RESULT_OK, new Intent("done"));
                    finish();
                }, 500);
            }, 500);
        }
    }

    private void log(String what) {
        say(mNumber + " " + what);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        sLast = this;
        mSaved = state != null ? state.getInt("saved") : 0;
        final Object kept = getLastNonConfigurationInstance();
        log("created saved=" + mSaved + " kept=" + (kept != null) + " state=" + (state != null)
                + " action=" + getIntent().getAction());
        if (kept != null) mKept = kept;
        mField = new EditText(this);
        mField.setId(FIELD);
        mField.setBackgroundColor(mNumber == 1 ? Color.BLUE : Color.GREEN);
        setContentView(mField);
    }
    @Override protected void onStart() { super.onStart(); log("started"); }
    @Override protected void onRestoreInstanceState(Bundle state) {
        super.onRestoreInstanceState(state);
        log("restored field='" + mField.getText() + "'");
    }
    @Override protected void onResume() {
        super.onResume();
        log("resumed");
        if (mNumber == 1) {
            mField.setText("typed");
            sMain.postDelayed(this::recreate, 500);
        } else if (mNumber == 2) {
            sMain.postDelayed(() -> startActivityForResult(new Intent(this, Child.class), 5), 500);
        }
    }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        log("result " + request + " " + result + " " + data.getAction());
    }
    @Override protected void onPause() { super.onPause(); log("paused"); }
    @Override protected void onStop() { super.onStop(); log("stopped"); }
    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putInt("saved", mSaved + 1);
        log("saved");
    }
    @Override public Object onRetainNonConfigurationInstance() { return mKept; }
    @Override protected void onDestroy() {
        super.onDestroy();
        log("destroyed changing=" + isChangingConfigurations());
    }
}
