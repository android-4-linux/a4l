// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (View.isInTouchMode,
// ViewTreeObserver.OnTouchModeChangeListener, View.requestFocus). No GPL-3.0 sources.
//
// Touch mode as an app sees it. A phone starts in touch mode; a key that moves the focus
// leaves it, and a touch enters it again. A Button takes the focus only outside touch mode,
// and loses it when touch mode is entered. The fixture logs the mode at the start, each
// change its window is told of, and what the Button's focus did.
package com.acl.touchmode;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.ViewTreeObserver;
import android.widget.Button;
import android.widget.LinearLayout;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "TOUCHMODE: " + s);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        final Button button = new Button(this);
        button.setText("button");
        col.addView(button, new LinearLayout.LayoutParams(400, 150));
        final View plain = new View(this);
        plain.setBackgroundColor(0xFF404040);
        col.addView(plain, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.MATCH_PARENT));
        setContentView(col);
        col.getViewTreeObserver().addOnTouchModeChangeListener(
                new ViewTreeObserver.OnTouchModeChangeListener() {
                    @Override public void onTouchModeChanged(boolean inTouchMode) {
                        log("changed=" + inTouchMode + " view says " + col.isInTouchMode()
                                + " buttonFocused=" + button.isFocused());
                        if (!inTouchMode) {
                            log("key mode: button takes focus=" + button.requestFocus());
                            return;
                        }
                        col.postDelayed(new Runnable() {
                            @Override public void run() {
                                log("after touch: buttonFocused=" + button.isFocused());
                                log("done");
                                finish();
                            }
                        }, 500);
                    }
                });
        col.postDelayed(new Runnable() {
            @Override public void run() {
                log("start=" + col.isInTouchMode()
                        + " button takes focus=" + button.requestFocus());
            }
        }, 500);
    }
}
