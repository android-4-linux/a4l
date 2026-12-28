// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.app.Activity,
// android.view.Window, android.view.WindowManager.LayoutParams). No GPL-3.0 sources.
//
// An app that hides the system bars. It sets FLAG_FULLSCREEN on its window in onCreate,
// clears it 2.5 s later, and exits after 8 s. Its view's size is logged as `FS: size WxH`.
// When the window's size then changes, a canvas is added, laid out to the old size; the sizes
// its surface is given are logged as `FS: surface WxH`.
package com.acl.fullscreen;

import android.app.Activity;
import android.content.Context;
import android.content.res.Configuration;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final String TAG = "acl";

    final class Sized extends View {
        Sized(Context c) { super(c); }
        @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
            Log.i(TAG, "FS: size " + w + "x" + h);
        }
    }

    static final class Canvas extends SurfaceView implements SurfaceHolder.Callback {
        Canvas(Context c) {
            super(c);
            getHolder().addCallback(this);
        }
        @Override public void surfaceCreated(SurfaceHolder h) {}
        @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
            Log.i(TAG, "FS: surface " + w + "x" + h);
        }
        @Override public void surfaceDestroyed(SurfaceHolder h) {}
    }

    private Canvas mCanvas;
    private FrameLayout mRoot;
    private boolean mBarsShown;

    @Override
    public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        if (!mBarsShown || mCanvas != null) return;
        mCanvas = new Canvas(this);
        mRoot.addView(mCanvas);
        // As a layout just before the change would have left it: at the old size.
        mCanvas.measure(
                View.MeasureSpec.makeMeasureSpec(mRoot.getWidth(), View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(mRoot.getHeight(), View.MeasureSpec.EXACTLY));
        mCanvas.layout(0, 0, mRoot.getWidth(), mRoot.getHeight());
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        final Sized v = new Sized(this);
        v.setBackgroundColor(0xFF2040A0);
        mRoot = new FrameLayout(this);
        mRoot.addView(v);
        setContentView(mRoot);
        final Handler handler = new Handler(getMainLooper());
        handler.postDelayed(new Runnable() {
            public void run() {
                mBarsShown = true;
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
