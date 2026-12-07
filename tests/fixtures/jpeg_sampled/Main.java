// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.Bitmap.compress and
// BitmapFactory.Options.inSampleSize as the Android SDK documents them. No GPL-3.0 sources.
//
// A JPEG decoded at a reduced size, as Glide decodes images for their view. Skia's JPEG
// decoder in a4l's graphics library called the host's libjpeg (which a4l's own libraries
// had already loaded) in place of the AOSP one it was built for, and crashed on the scaled
// decode: Pandora's station art. Encodes a 256 x 256 two-color bitmap as JPEG, decodes it at
// full size and at inSampleSize 2 and 4, and logs "JPEGSAMPLED: <step> ok" or
// "JPEGSAMPLED: <step> FAIL <what>", then "JPEGSAMPLED: done".
package com.acl.jpegsampled;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.os.Bundle;
import android.util.Log;
import java.io.ByteArrayOutputStream;

public class Main extends Activity {
    static void log(String s) { Log.i("acl", "JPEGSAMPLED: " + s); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            Bitmap src = Bitmap.createBitmap(256, 256, Bitmap.Config.ARGB_8888);
            for (int y = 0; y < 256; y++) {
                for (int x = 0; x < 256; x++) src.setPixel(x, y, x < 128 ? Color.RED : Color.BLUE);
            }
            ByteArrayOutputStream jpeg = new ByteArrayOutputStream();
            if (!src.compress(Bitmap.CompressFormat.JPEG, 90, jpeg)) {
                log("encode FAIL compress returned false");
            } else {
                log("encode ok");
            }
            byte[] data = jpeg.toByteArray();
            for (int sample : new int[] {1, 2, 4}) {
                BitmapFactory.Options o = new BitmapFactory.Options();
                o.inSampleSize = sample;
                Bitmap b = BitmapFactory.decodeByteArray(data, 0, data.length, o);
                String step = "decode at 1/" + sample;
                if (b == null) {
                    log(step + " FAIL null");
                    continue;
                }
                int want = 256 / sample;
                int left = b.getPixel(want / 8, want / 2), right = b.getPixel(want * 7 / 8, want / 2);
                if (b.getWidth() != want || b.getHeight() != want) {
                    log(step + " FAIL size " + b.getWidth() + "x" + b.getHeight());
                } else if (Color.red(left) < 200 || Color.blue(right) < 200) {
                    log(step + " FAIL colors " + Integer.toHexString(left) + " "
                            + Integer.toHexString(right));
                } else {
                    log(step + " ok");
                }
            }
        } catch (Throwable t) {
            log("FAIL " + t);
        }
        log("done");
    }
}
