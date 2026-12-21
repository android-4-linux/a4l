// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.app.Activity,
// android.view.Window, android.view.WindowManager.LayoutParams). No GPL-3.0 sources.
//
// An app that hides the system bars. It sets FLAG_FULLSCREEN on its window in onCreate,
// clears it 2.5 s later, and exits after 8 s. Its view's size is logged as `FS: size WxH`.
package com.acl.fullscreen;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;

public class Main extends Activity {
    static final String TAG = "acl";

    final class Sized extends View {
        Sized(Context c) { super(c); }
        @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
            Log.i(TAG, "FS: size " + w + "x" + h);
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        final Sized v = new Sized(this);
        v.setBackgroundColor(0xFF2040A0);
        setContentView(v);
        final Handler handler = new Handler(getMainLooper());
        handler.postDelayed(new Runnable() {
            public void run() {
                getWindow().clearFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
                Log.i(TAG, "FS: bars shown again");
            }
        }, 2500);
        handler.postDelayed(new Runnable() {
            public void run() {
                Log.i(TAG, "FS: done");
                System.exit(0);
            }
        }, 8000);
    }
}
