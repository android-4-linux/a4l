// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture (public Android SDK surface).
package com.acl.keyboardsize;

import android.app.Activity;
import android.content.Context;
import android.content.res.Configuration;
import android.os.Bundle;
import android.util.Log;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;

/**
 * Shows and hides the keyboard: at leisure, then with the main thread busy in between, then
 * where the window stays small after. It hides the keyboard when its configuration changes, as
 * Google Meet does.
 */
public class Main extends Activity {
    private EditText field;
    private InputMethodManager imm;
    private int told;

    private void log(String s) {
        Log.i("acl", "KBSIZE: " + s + ", view " + field.getHeight() + ", metrics "
                + getResources().getDisplayMetrics().heightPixels + ", told " + told);
    }

    @Override
    public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        told++;
        hide();
    }

    private void hide() {
        imm.hideSoftInputFromWindow(field.getWindowToken(), 0);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        field = new EditText(this);
        setContentView(field);
        field.requestFocus();
        imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        field.postDelayed(() -> {
            log("before");
            imm.showSoftInput(field, 0);
        }, 1500);
        // What a tap on the field does.
        field.postDelayed(() -> imm.showSoftInput(field, 0), 2000);
        field.postDelayed(() -> {
            log("up");
            hide();
        }, 2500);
        field.postDelayed(() -> {
            log("away");
            // As Google Meet does: the compositor's smaller size arrives while this runs.
            imm.showSoftInput(field, 0);
            try {
                Thread.sleep(300);
            } catch (InterruptedException e) {
                log("interrupted");
            }
            hide();
        }, 3500);
        field.postDelayed(() -> {
            log("after busy");
            imm.showSoftInput(field, 0);
        }, 5000);
        field.postDelayed(this::hide, 6000);
        field.postDelayed(() -> {
            log("small");
            log("done");
            finish();
        }, 8000);
    }
}
