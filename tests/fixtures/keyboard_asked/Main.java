// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture (public Android SDK surface).
package com.acl.keyboardasked;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

/**
 * One view that draws its own text fields, as Flutter's does: it takes text, does not say it is
 * a text editor, and the app shows and hides the keyboard itself.
 */
public class Main extends Activity {
    private int type = 0x21;
    private InputMethodManager imm;

    private class Fields extends View {
        Fields(Context c) {
            super(c);
            setFocusable(true);
            setFocusableInTouchMode(true);
        }

        @Override
        public InputConnection onCreateInputConnection(EditorInfo info) {
            info.inputType = type;
            return type == 0 ? null : new BaseInputConnection(this, true);
        }
    }

    private void field(View v, int inputType) {
        type = inputType;
        imm.restartInput(v);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final Fields v = new Fields(this);
        setContentView(v);
        v.requestFocus();
        imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        // An address, then a password, with the keyboard up all along; then no field.
        v.postDelayed(() -> {
            Log.i("acl", "KBASK: shown");
            imm.showSoftInput(v, 0);
            field(v, 0x21);
        }, 1500);
        v.postDelayed(() -> field(v, 0x81), 2500);
        v.postDelayed(() -> {
            Log.i("acl", "KBASK: no field");
            field(v, 0);
        }, 3500);
        v.postDelayed(() -> {
            Log.i("acl", "KBASK: shown again");
            field(v, 0x21);
            imm.showSoftInput(v, 0);
        }, 4500);
        v.postDelayed(() -> {
            Log.i("acl", "KBASK: hidden");
            imm.hideSoftInputFromWindow(v.getWindowToken(), 0);
        }, 5500);
        v.postDelayed(() -> {
            Log.i("acl", "KBASK: done");
            finish();
        }, 6500);
    }
}
