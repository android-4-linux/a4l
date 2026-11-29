// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.Bitmap, Canvas, Paint and
// LinearGradient, and android.view.View, as the Android SDK documents them. No GPL-3.0
// sources.
//
// A view redrawn every frame, for the gpu-stats test: an immutable bitmap, which a4l used to
// copy into a new image at every draw and now shares; a mutable one repainted every frame,
// which must still show its latest pixels; and a gradient, a rounded rect and text, so Skia
// compiles a few GPU programs for the shader cache to keep. It ends on known colors (the
// immutable bitmap green, the mutable one blue), logs "GS: done", and exits.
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

public class Main extends Activity {
    static final int FRAMES = 360, TAIL = 30;
    static final Rect STILL = new Rect(20, 20, 148, 148), MOVING = new Rect(200, 20, 328, 148);

    static class Board extends View {
        final Bitmap still;
        final Bitmap moving = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888);
        final Paint paint = new Paint();
        final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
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
        }

        @Override
        protected void onDraw(Canvas c) {
            c.drawColor(Color.WHITE);
            c.drawRoundRect(20, 300, 420, 380, 24, 24, paint);
            c.drawText("frame " + frame, 20, 440, text);
            c.drawBitmap(still, null, STILL, null);
            moving.eraseColor(frame >= FRAMES ? Color.BLUE
                    : frame % 2 == 0 ? Color.RED : Color.MAGENTA);
            c.drawBitmap(moving, null, MOVING, null);
            if (++frame < FRAMES + TAIL) {
                postInvalidateOnAnimation();
            } else if (frame == FRAMES + TAIL) {
                Log.i("acl", "GS: done after " + frame + " frames, still mutable="
                        + still.isMutable());
                postDelayed(() -> System.exit(0), 500);
            }
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        setContentView(new Board(this));
    }
}
