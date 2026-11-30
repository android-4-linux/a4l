// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Dialog, EditText, TextWatcher,
// Dialog.OnCancelListener). No GPL-3.0 sources.
//
// A Dialog with a text field over an Activity that has none, as a date dialog over a sign-up
// screen: the dialog's field has the focus. The keyboard goes to the dialog, as Android gives
// keys to the focused window. Typing fills its field, and Back cancels the dialog and leaves
// the Activity.
//
// The fixture logs each change to the field (as its length and its text, which is the test's
// own), the dialog's cancel, and the Activity's finish.
package com.acl.dialogkeys;

import android.app.Activity;
import android.app.Dialog;
import android.content.DialogInterface;
import android.os.Bundle;
import android.text.Editable;
import android.text.TextWatcher;
import android.util.Log;
import android.view.View;
import android.widget.EditText;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "DIALOGKEYS: " + s);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View plain = new View(this);
        plain.setBackgroundColor(0xFF404040);
        setContentView(plain);
        plain.post(new Runnable() {
            @Override public void run() {
                showDialog();
            }
        });
    }

    void showDialog() {
        final Dialog dialog = new Dialog(this);
        final EditText field = new EditText(this);
        field.setSingleLine(true);
        field.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void afterTextChanged(Editable s) {
                log("field is \"" + s + "\"");
            }
        });
        dialog.setContentView(field);
        dialog.setOnCancelListener(new DialogInterface.OnCancelListener() {
            @Override public void onCancel(DialogInterface d) {
                log("dialog cancelled, field \"" + field.getText() + "\"");
            }
        });
        dialog.show();
        field.requestFocus();
        log("dialog shown, field focused=" + field.isFocused());
    }

    @Override
    public void finish() {
        log("activity finishing");
        super.finish();
    }
}
