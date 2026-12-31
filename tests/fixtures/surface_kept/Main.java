// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.view.SurfaceView,
// SurfaceHolder.Callback, ViewGroup). No GPL-3.0 sources.
//
// A SurfaceView in a container that lays its children out itself, while it draws, and asks
// the window for no layout: what Jetpack Compose does with a view it hosts (AndroidView).
// The view is added once the window is on screen, and laid out again at another size after
// it has its surface, as a player does when it learns the picture's size. On Android the
// surface stays through that: one surfaceCreated, a surfaceChanged with the new size, and
// surfaceDestroyed only when the view is taken out.
//
// Twice: with a class of its own, which a4l takes for an engine's view, and with the
// platform's, which it takes for a video's.
package com.acl.kept;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final int W = 640, H = 360, W2 = 560, H2 = 315;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private Host mHost;

    static void log(String s) {
        Log.i("acl", "KEPT: " + s);
    }

    /** Lays its child out in its own draw, and passes no layout request on. */
    static final class Host extends ViewGroup {
        int childW = W, childH = H;

        Host(Context c) {
            super(c);
            setWillNotDraw(false);
        }

        @Override public void requestLayout() {
            invalidate();
        }

        @Override protected void onMeasure(int w, int h) {
            setMeasuredDimension(MeasureSpec.getSize(w), MeasureSpec.getSize(h));
        }

        @Override protected void onLayout(boolean changed, int l, int t, int r, int b) {
        }

        @Override protected void dispatchDraw(android.graphics.Canvas canvas) {
            for (int i = 0; i < getChildCount(); i++) {
                final View v = getChildAt(i);
                v.measure(MeasureSpec.makeMeasureSpec(childW, MeasureSpec.EXACTLY),
                        MeasureSpec.makeMeasureSpec(childH, MeasureSpec.EXACTLY));
                v.layout(0, 0, childW, childH);
            }
            super.dispatchDraw(canvas);
        }
    }

    static final class EngineView extends SurfaceView {
        EngineView(Context c) {
            super(c);
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xFF203040);
        mHost = new Host(this);
        root.addView(mHost);
        setContentView(root);
        mHandler.postDelayed(new Runnable() {
            @Override public void run() {
                show("engine", new EngineView(Main.this), new Runnable() {
                    @Override public void run() {
                        show("video", new SurfaceView(Main.this), new Runnable() {
                            @Override public void run() {
                                log("done");
                            }
                        });
                    }
                });
            }
        }, 700);
    }

    private void show(final String name, final SurfaceView view, final Runnable then) {
        final int[] created = new int[1], destroyed = new int[1];
        final String[] size = {"none"};
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder holder) {
                created[0]++;
            }

            @Override public void surfaceChanged(SurfaceHolder holder, int f, int w, int h) {
                size[0] = w + "x" + h;
            }

            @Override public void surfaceDestroyed(SurfaceHolder holder) {
                destroyed[0]++;
            }
        });
        mHost.childW = W;
        mHost.childH = H;
        mHost.addView(view);
        mHandler.postDelayed(new Runnable() {
            @Override public void run() {
                log(name + " shown: created " + created[0] + " destroyed " + destroyed[0]
                        + " size " + size[0]);
                mHost.childW = W2;
                mHost.childH = H2;
                view.requestLayout();
                // The window lays itself out as well: with it a4l looks at the views again.
                mHost.getRootView().requestLayout();
            }
        }, 700);
        mHandler.postDelayed(new Runnable() {
            @Override public void run() {
                log(name + " resized: created " + created[0] + " destroyed " + destroyed[0]
                        + " size " + size[0] + " valid "
                        + view.getHolder().getSurface().isValid());
                mHost.removeView(view);
            }
        }, 1400);
        mHandler.postDelayed(new Runnable() {
            @Override public void run() {
                log(name + " removed: created " + created[0] + " destroyed " + destroyed[0]);
                then.run();
            }
        }, 2100);
    }
}
