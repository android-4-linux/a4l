// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.Bitmap.compress and
// BitmapFactory.Options.inSampleSize as the Android SDK documents them. No GPL-3.0 sources.
//
// A JPEG decoded at a reduced size, as Glide decodes images for their view. Skia's JPEG
// decoder in a4l's graphics library called the host's libjpeg (which a4l's own libraries
// had already loaded) in place of the AOSP one it was built for, and crashed on the scaled
// decode: Pandora's station art. Encodes a 256 x 256 two-color bitmap as JPEG, decodes it at
// full size and at inSampleSize 2 and 4, then parts of it with BitmapRegionDecoder, as
// YouTube cuts a seek preview out of a sheet of them, and logs "JPEGSAMPLED: <step> ok" or
// "JPEGSAMPLED: <step> FAIL <what>", then "JPEGSAMPLED: done".
package com.acl.jpegsampled;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.BitmapRegionDecoder;
import android.graphics.Color;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.util.Log;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;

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
            regions(data);
        } catch (Throwable t) {
            log("FAIL " + t);
        }
        log("done");
    }

    // The region straddles the two colors: red on its left, blue on its right.
    private static void region(String step, BitmapRegionDecoder d, int sample) {
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inSampleSize = sample;
        Bitmap b = d.decodeRegion(new Rect(64, 32, 192, 96), o);
        if (b == null) {
            log(step + " FAIL null");
            return;
        }
        int w = 128 / sample, h = 64 / sample;
        int left = b.getPixel(w / 8, h / 2), right = b.getPixel(w * 7 / 8, h / 2);
        if (d.getWidth() != 256 || d.getHeight() != 256) {
            log(step + " FAIL image " + d.getWidth() + "x" + d.getHeight());
        } else if (b.getWidth() != w || b.getHeight() != h || o.outWidth != w
                || o.outHeight != h) {
            log(step + " FAIL size " + b.getWidth() + "x" + b.getHeight());
        } else if (Color.red(left) < 200 || Color.blue(left) > 60 || Color.blue(right) < 200
                || Color.red(right) > 60) {
            log(step + " FAIL colors " + Integer.toHexString(left) + " "
                    + Integer.toHexString(right));
        } else {
            log(step + " ok");
        }
    }

    private void regions(byte[] jpeg) throws Exception {
        // From the middle of an array, so that the offset counts.
        byte[] padded = new byte[jpeg.length + 20];
        System.arraycopy(jpeg, 0, padded, 10, jpeg.length);
        BitmapRegionDecoder d = BitmapRegionDecoder.newInstance(padded, 10, jpeg.length);
        region("region from bytes", d, 1);
        region("region at 1/2", d, 2);

        // Half of it left of the image: that half is clear. Past the right edge the region is
        // cut instead. Both are Android's.
        Bitmap b = d.decodeRegion(new Rect(-64, 0, 64, 64), null);
        Bitmap cut = d.decodeRegion(new Rect(192, 0, 320, 64), null);
        String step = "region past the edge";
        if (b == null || cut == null) {
            log(step + " FAIL null");
        } else if (b.getWidth() != 128 || b.getHeight() != 64 || cut.getWidth() != 64
                || cut.getHeight() != 64) {
            log(step + " FAIL size " + b.getWidth() + "x" + b.getHeight() + " "
                    + cut.getWidth() + "x" + cut.getHeight());
        } else if (b.getPixel(32, 32) != 0 || Color.red(b.getPixel(96, 32)) < 200
                || Color.blue(cut.getPixel(32, 32)) < 200) {
            log(step + " FAIL colors " + Integer.toHexString(b.getPixel(32, 32)) + " "
                    + Integer.toHexString(b.getPixel(96, 32)) + " "
                    + Integer.toHexString(cut.getPixel(32, 32)));
        } else {
            log(step + " ok");
        }
        d.recycle();

        region("region from stream",
                BitmapRegionDecoder.newInstance(new ByteArrayInputStream(jpeg)), 1);
        File f = new File(getCacheDir(), "region.jpg");
        try (FileOutputStream out = new FileOutputStream(f)) {
            out.write(jpeg);
        }
        try (ParcelFileDescriptor fd =
                ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY)) {
            region("region from file", BitmapRegionDecoder.newInstance(fd), 1);
        }

        try {
            BitmapRegionDecoder.newInstance(new byte[] {1, 2, 3, 4}, 0, 4);
            log("region of no image FAIL no exception");
        } catch (IOException e) {
            log("region of no image ok");
        }
    }
}
