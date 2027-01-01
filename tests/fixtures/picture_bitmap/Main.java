// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Bitmap.createBitmap(Picture),
// Picture). No GPL-3.0 sources.
//
// Bitmaps made of a Picture: as large as the Picture (the form Apple Music takes a page's
// snapshot with), at twice its size, and with a config that is read back. Logs "PB: <case> ok"
// or "PB: <case> FAIL <why>" for each, then "PB: done".
package com.acl.picturebitmap;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Picture;
import android.os.Bundle;
import android.util.Log;

public class Main extends Activity {
    /** Left half red, the rest clear. */
    static Picture picture() {
        final Picture p = new Picture();
        final Canvas c = p.beginRecording(40, 20);
        final Paint red = new Paint();
        red.setColor(Color.RED);
        c.drawRect(0, 0, 20, 20, red);
        p.endRecording();
        return p;
    }

    interface Make {
        Bitmap bitmap();
    }

    static void check(String name, int w, int h, Make make) {
        String why = "ok";
        try {
            final Bitmap made = make.bitmap();
            if (made == null) {
                why = "FAIL null";
            } else if (made.getWidth() != w || made.getHeight() != h) {
                why = "FAIL " + made.getWidth() + "x" + made.getHeight();
            } else if (made.isMutable()) {
                why = "FAIL mutable";
            } else {
                final Bitmap b = made.copy(Bitmap.Config.ARGB_8888, false);
                final int left = b.getPixel(w / 4, h / 2), right = b.getPixel(w * 3 / 4, h / 2);
                if (left != Color.RED || right != 0) {
                    why = "FAIL " + Integer.toHexString(left) + " " + Integer.toHexString(right);
                }
            }
        } catch (Throwable t) {
            why = "FAIL " + t;
        }
        Log.i("acl", "PB: " + name + " " + why);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        check("same-size", 40, 20, () -> Bitmap.createBitmap(picture()));
        check("scaled", 80, 40, () -> Bitmap.createBitmap(picture(), 80, 40,
                Bitmap.Config.HARDWARE));
        check("argb", 40, 20, () -> Bitmap.createBitmap(picture(), 40, 20,
                Bitmap.Config.ARGB_8888));
        Log.i("acl", "PB: done");
        finish();
    }
}
