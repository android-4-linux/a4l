// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; MotionEvent and Choreographer as the Android SDK
// documents them. No GPL-3.0 sources.
//
// What follows a finger, frame by frame. For each frame with a move in it, where the finger was
// when the frame's animations ran. On the last finger's lift logs "TS: frames <time us>,<x> ...",
// then "TS: events <count> late <n>", n being the events older than the one before.
package com.acl.touchscroll;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.view.Choreographer;
import android.view.MotionEvent;
import android.view.View;

public class Main extends Activity implements Choreographer.FrameCallback {
    final StringBuilder frames = new StringBuilder();
    float x;
    boolean down, moved;
    int events, late;
    long last;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        setContentView(new View(this) {
            @Override public boolean onTouchEvent(MotionEvent e) {
                events++;
                if (e.getEventTime() < last) late++;
                last = e.getEventTime();
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        down = true;
                        events = 1;
                        late = 0;
                        frames.setLength(0);
                        Choreographer.getInstance().postFrameCallback(Main.this);
                        break;
                    case MotionEvent.ACTION_MOVE:
                        x = e.getX();
                        moved = true;
                        break;
                    default:
                        down = false;
                        if (events < 10) break;  // the tap before
                        Log.i("acl", "TS: events " + events + " late " + late);
                        for (String s : frames.toString().split("(?<=\\G.{900})"))
                            Log.i("acl", "TS: frames " + s + "|");
                        Log.i("acl", "TS: done");
                }
                return true;
            }
        });
        Log.i("acl", "TS: ready");
    }

    @Override public void doFrame(long ns) {
        if (!down) return;
        if (moved) frames.append(ns / 1000).append(',').append(x).append(' ');
        moved = false;
        getWindow().getDecorView().invalidate();
        Choreographer.getInstance().postFrameCallback(this);
    }
}
