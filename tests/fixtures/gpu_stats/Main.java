// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.Bitmap, Canvas, Paint and
// LinearGradient, and android.view.View, as the Android SDK documents them. No GPL-3.0
// sources.
//
// A view redrawn every frame, for the gpu-stats test: an immutable bitmap, which a4l used to
// copy into a new image at every draw and now shares; a mutable one repainted every frame,
// which must still show its latest pixels; five mutable ones drawn unchanged, which a4l used
// to copy at every draw and now copies once, each then changed once, near the end, by one of
// the ways a Bitmap's pixels are written; and a gradient, a rounded rect and text, so Skia
// compiles a few GPU programs for the shader cache to keep. It ends on known colors (the
// immutable bitmap green, the mutable one blue, each of the five its own new color), logs
// "GS: done", then asks for one more frame after an idle second and a half, logs "GS: woke"
// when it is drawn; throws in the frame after that, so it is dropped, asks for one more after
// another idle while, logs "GS: woke after a dropped frame" when it is drawn, and exits.
package com.acl.gpustats;

import android.app.Activity;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Rect;
import android.graphics.Shader;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import java.nio.ByteBuffer;

public class Main extends Activity {
    static final int FRAMES = 360, TAIL = 30, CHANGE = 300, SIDE = 32;
    static final Rect STILL = new Rect(20, 20, 148, 148), MOVING = new Rect(200, 20, 328, 148);
    // The five unchanged bitmaps start this color, and at frame CHANGE each is written its own
    // color (the test looks for each), by: a Canvas kept on it, eraseColor, setPixels,
    // setPixel, and copyPixelsFromBuffer.
    static final int BEFORE = Color.rgb(16, 32, 48);
    static final int[] AFTER = {Color.rgb(0, 255, 255), Color.rgb(0, 128, 255),
            Color.rgb(128, 0, 255), Color.rgb(0, 64, 128), Color.rgb(64, 0, 128)};

    static class Board extends View {
        final Bitmap still;
        final Bitmap moving = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888);
        final Paint paint = new Paint();
        final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
        final Bitmap[] steady = new Bitmap[AFTER.length];
        Canvas steadyCanvas;
        int frame;

        Board(Context c) {
            super(c);
            Bitmap s = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888);
            s.eraseColor(Color.GREEN);
            still = s.copy(Bitmap.Config.ARGB_8888, false);  // an immutable copy
            paint.setShader(new LinearGradient(0, 0, 400, 0, Color.RED, Color.YELLOW,
                    Shader.TileMode.CLAMP));
            text.setColor(Color.BLACK);
            text.setTextSize(32);
            for (int i = 0; i < steady.length; i++) {
                steady[i] = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ARGB_8888);
            }
            steadyCanvas = new Canvas(steady[0]);
            steadyCanvas.drawColor(BEFORE);
            for (int i = 1; i < steady.length; i++) {
                steady[i].eraseColor(BEFORE);
            }
        }

        // Each unchanged bitmap written its new color, a different way each.
        void change() {
            steadyCanvas.drawColor(AFTER[0]);
            steady[1].eraseColor(AFTER[1]);
            int[] all = new int[SIDE * SIDE];
            java.util.Arrays.fill(all, AFTER[2]);
            steady[2].setPixels(all, 0, SIDE, 0, 0, SIDE, SIDE);
            for (int y = 0; y < SIDE; y++) {
                for (int x = 0; x < SIDE; x++) {
                    steady[3].setPixel(x, y, AFTER[3]);
                }
            }
            // An ARGB_8888 buffer holds each pixel as R, G, B, A bytes.
            ByteBuffer buf = ByteBuffer.allocate(SIDE * SIDE * 4);
            for (int i = 0; i < SIDE * SIDE; i++) {
                buf.put((byte) Color.red(AFTER[4])).put((byte) Color.green(AFTER[4]))
                        .put((byte) Color.blue(AFTER[4])).put((byte) 0xff);
            }
            buf.rewind();
            steady[4].copyPixelsFromBuffer(buf);
        }

        boolean idle, drop, again;

        @Override
        protected void onDraw(Canvas c) {
            c.drawColor(Color.WHITE);
            c.drawRoundRect(20, 300, 420, 380, 24, 24, paint);
            c.drawText("frame " + frame, 20, 440, text);
            c.drawBitmap(still, null, STILL, null);
            moving.eraseColor(frame >= FRAMES ? Color.BLUE
                    : frame % 2 == 0 ? Color.RED : Color.MAGENTA);
            c.drawBitmap(moving, null, MOVING, null);
            if (frame == CHANGE) {
                change();
            }
            for (int i = 0; i < steady.length; i++) {
                int x = 20 + i * 80;
                c.drawBitmap(steady[i], null, new Rect(x, 180, x + 64, 244), null);
            }
            if (++frame < FRAMES + TAIL) {
                postInvalidateOnAnimation();
            } else if (frame == FRAMES + TAIL) {
                Log.i("acl", "GS: done after " + frame + " frames, still mutable="
                        + still.isMutable());
                // Idle for a while, then one more frame: the loop must still be ticking
                // when nothing was presented in between.
                postDelayed(() -> { idle = true; invalidate(); }, 1500);
                postDelayed(() -> System.exit(0), 8000);
            } else if (idle) {
                idle = false;
                Log.i("acl", "GS: woke");
                postDelayed(() -> { drop = true; invalidate(); }, 300);
            } else if (drop) {
                // A frame that throws is dropped: nothing is presented for it. One asked for
                // after another idle while must still be drawn.
                drop = false;
                postDelayed(() -> { again = true; invalidate(); }, 1500);
                throw new IllegalStateException("GS: a dropped frame, on purpose");
            } else if (again) {
                again = false;
                Log.i("acl", "GS: woke after a dropped frame");
                postDelayed(() -> System.exit(0), 300);
            }
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        setContentView(new Board(this));
    }
}
