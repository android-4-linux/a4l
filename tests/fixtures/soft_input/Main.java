// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (InputMethodManager, EditText,
// View.requestFocus). No GPL-3.0 sources.
//
// An app that asks for the keyboard itself, as a search page does: the field gets the focus
// some time after the tap that opened the page, and the app calls showSoftInput for it. No
// touch follows, so nothing but the app's own call can bring the keyboard.
//
// The fixture logs what InputMethodManager answered to showSoftInput before and after the
// field has the focus and to hideSoftInputFromWindow, and that a restartInput returned.
package com.acl.softinput;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.LinearLayout;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "SOFTINPUT: " + s);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackgroundColor(0xFF404040);
        // The focus starts on a view that takes no text.
        final View plain = new View(this);
        plain.setFocusable(true);
        plain.setFocusableInTouchMode(true);
        box.addView(plain, new LinearLayout.LayoutParams(200, 100));
        final EditText field = new EditText(this);
        field.setSingleLine(true);
        box.addView(field, new LinearLayout.LayoutParams(400, 120));
        setContentView(box);
        plain.requestFocus();

        final InputMethodManager imm =
                (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
        log("one manager=" + (imm == getSystemService(Context.INPUT_METHOD_SERVICE)));
        box.postDelayed(new Runnable() {
            @Override public void run() {
                log("before focus: show=" + imm.showSoftInput(field, 0));
                field.requestFocus();
                log("field focused=" + field.isFocused());
                log("show=" + imm.showSoftInput(field, 0));
                imm.restartInput(field);
                log("restarted");
                // A dialer's button from letters to a number pad, and back.
                field.setInputType(android.text.InputType.TYPE_CLASS_PHONE);
                log("phone");
                field.setInputType(android.text.InputType.TYPE_CLASS_TEXT);
                log("text");
            }
        }, 1500);
        box.postDelayed(new Runnable() {
            @Override public void run() {
                log("hide=" + imm.hideSoftInputFromWindow(field.getWindowToken(), 0));
            }
        }, 3000);
        // As Compose asks, for a field that took the focus with no touch: through the
        // window's insets controller. The focus is on the field, so the keyboard comes.
        box.postDelayed(new Runnable() {
            @Override public void run() {
                log("insets show");
                field.getWindowInsetsController().show(android.view.WindowInsets.Type.ime());
            }
        }, 4000);
        // The focus leaves the field with no touch: the keyboard goes.
        box.postDelayed(new Runnable() {
            @Override public void run() {
                plain.requestFocus();
                log("focus left the field=" + !field.isFocused());
            }
        }, 5000);
        // A field that turned the keyboard off for itself, as a calculator's display: the
        // focus on it brings none.
        final EditText quiet = new EditText(this);
        quiet.setShowSoftInputOnFocus(false);
        box.addView(quiet, new LinearLayout.LayoutParams(400, 120));
        box.postDelayed(new Runnable() {
            @Override public void run() {
                quiet.requestFocus();
                log("quiet field focused=" + quiet.isFocused());
            }
        }, 6000);
        box.postDelayed(new Runnable() {
            @Override public void run() {
                log("done");
                finish();
            }
        }, 7000);
    }
}
