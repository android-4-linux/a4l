// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture (public Android SDK surface).
package com.acl.keyboardsize;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.util.Log;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;

/** Shows and hides the keyboard: at leisure, then with the main thread busy in between. */
public class Main extends Activity {
    private EditText field;
    private InputMethodManager imm;

    private void log(String s) {
        Log.i("acl", "KBSIZE: " + s + ", view " + field.getHeight());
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
            log("done");
            finish();
        }, 5000);
    }
}
