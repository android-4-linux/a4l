// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (SurfaceView, ImageReader,
// Bitmap.wrapHardwareBuffer). No GPL-3.0 sources.
//
// What a Flutter app does to show a web page or a map, a view of Android's, in its own
// picture. The engine (engine.c) draws to a SurfaceView that is the whole window. When the
// other view comes up, it draws into two ImageReaders instead, and two views draw their
// images as hardware Bitmaps: one under the red view that stands in for the page, and one
// over it that is clear but for a band. The test reads the colors off a screenshot.
package com.acl.platformview;

import android.app.Activity;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.ColorSpace;
import android.graphics.PixelFormat;
import android.hardware.HardwareBuffer;
import android.media.Image;
import android.media.ImageReader;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;

public class Main extends Activity {
    static {
        System.loadLibrary("flutter");
    }

    static native void early();
    static native void start(Surface window);
    static native void readers(Surface back, Surface over);

    static void log(String s) {
        Log.i("acl", "PLATFORMVIEW: " + s);
    }

    private FrameLayout mRoot;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        early();
        mRoot = new FrameLayout(this);
        mRoot.addView(new EngineView(this));
        setContentView(mRoot);
    }

    void showPlatformView(int w, int h) {
        final PictureView back = new PictureView(this, w, h);
        final PictureView over = new PictureView(this, w, h);
        final View page = new View(this);
        page.setBackgroundColor(0xFFC02020);
        mRoot.addView(back);
        mRoot.addView(page, new FrameLayout.LayoutParams(w / 2, h / 2, Gravity.CENTER));
        mRoot.addView(over);
        readers(back.mReader.getSurface(), over.mReader.getSurface());
    }

    class EngineView extends SurfaceView implements SurfaceHolder.Callback {
        private boolean mStarted;

        EngineView(Context c) {
            super(c);
            getHolder().addCallback(this);
        }

        @Override public void surfaceCreated(SurfaceHolder holder) {}

        @Override public void surfaceChanged(SurfaceHolder holder, int f, final int w, final int h) {
            if (mStarted) return;
            mStarted = true;
            start(holder.getSurface());
            postDelayed(new Runnable() {
                @Override public void run() {
                    showPlatformView(w, h);
                }
            }, 1000);
        }

        @Override public void surfaceDestroyed(SurfaceHolder holder) {}
    }

    /** Draws its reader's newest image, and closes the one before. */
    static class PictureView extends View implements ImageReader.OnImageAvailableListener {
        final ImageReader mReader;
        private Image mImage;
        private Bitmap mBitmap;
        private int mDrawn;

        PictureView(Context c, int w, int h) {
            super(c);
            mReader = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 3,
                    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE
                            | HardwareBuffer.USAGE_GPU_COLOR_OUTPUT);
            mReader.setOnImageAvailableListener(this, new Handler(Looper.getMainLooper()));
        }

        @Override public void onImageAvailable(ImageReader reader) {
            final Image next = reader.acquireLatestImage();
            if (next == null) return;
            if (mImage != null) mImage.close();
            mImage = next;
            final HardwareBuffer buffer = next.getHardwareBuffer();
            mBitmap = Bitmap.wrapHardwareBuffer(buffer, ColorSpace.get(ColorSpace.Named.SRGB));
            buffer.close();
            if (mBitmap == null) {
                log("FAILED at wrapHardwareBuffer");
                return;
            }
            if (mBitmap.getConfig() != Bitmap.Config.HARDWARE) log("FAILED at the config");
            invalidate();
        }

        @Override protected void onDraw(Canvas c) {
            if (mBitmap == null) return;
            c.drawBitmap(mBitmap, 0, 0, null);
            if (++mDrawn == 60) log("60 pictures drawn");
        }
    }
}
