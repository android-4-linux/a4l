// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Dialog, View.onAttachedToWindow,
// View.isAttachedToWindow). No GPL-3.0 sources.
//
// A Dialog shown, dismissed and shown again, as an app shows one dialog object for each of
// its messages. Android attaches the dialog's views to a window on each show and detaches
// them on each dismiss. The fixture logs both calls on a view of the dialog, and whether the
// view is attached a second after each show.
package com.acl.dialogreshow;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "RESHOW: " + s);
    }

    static final class Probe extends View {
        Probe(Context c) {
            super(c);
            setBackgroundColor(0xFF2060A0);
            setMinimumWidth(300);
            setMinimumHeight(200);
        }

        @Override protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            log("attached");
        }

        @Override protected void onDetachedFromWindow() {
            super.onDetachedFromWindow();
            log("detached");
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View plain = new View(this);
        plain.setBackgroundColor(0xFF404040);
        setContentView(plain);
        final Dialog dialog = new Dialog(this);
        final Probe probe = new Probe(this);
        dialog.setContentView(probe);
        plain.postDelayed(new Runnable() {
            @Override public void run() {
                dialog.show();
            }
        }, 500);
        plain.postDelayed(new Runnable() {
            @Override public void run() {
                log("first show: attached=" + probe.isAttachedToWindow());
                dialog.dismiss();
            }
        }, 1500);
        plain.postDelayed(new Runnable() {
            @Override public void run() {
                log("dismissed: attached=" + probe.isAttachedToWindow());
                dialog.show();
            }
        }, 2500);
        plain.postDelayed(new Runnable() {
            @Override public void run() {
                log("second show: attached=" + probe.isAttachedToWindow());
                log("done");
                finish();
            }
        }, 3500);
    }
}
