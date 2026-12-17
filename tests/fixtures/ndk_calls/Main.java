// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// Makes the pictures ndkcalls.c decodes with AImageDecoder, and runs it. The picture is
// 16x8: its left half red, its right half blue, and its right half's lower part see-through
// in the PNG. The JPEG carries an EXIF orientation that turns it upright by 90 degrees.
package com.acl.ndkcalls;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.os.Bundle;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;

public class Main extends Activity {
    static native void run(byte[] png, byte[] jpeg, String file);
    static native void draw(Bitmap b, String name, int format, int pixelBytes, byte[] first,
                            byte[] png);

    // Native code reads and writes a Bitmap's pixels in the Bitmap's own format.
    static void draw(Bitmap.Config config, int format, byte[] first, byte[] png) {
        String name = "bitmap-" + config;
        Bitmap b = Bitmap.createBitmap(16, 8, config);
        b.eraseColor(0xFF00FF00);
        draw(b, name, format, first.length, first, png);
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 16; x++) {
                int want = config == Bitmap.Config.ALPHA_8 ? (y * 16 + x) << 24
                        : x < 8 ? Color.RED : Color.BLUE;
                if (b.getPixel(x, y) != want) {
                    Log.i("acl", "NC: " + name + " FAIL " + x + "," + y + " is "
                            + Integer.toHexString(b.getPixel(x, y)));
                    return;
                }
            }
        }
        Log.i("acl", "NC: " + name + " ok");
    }

    static byte[] picture(boolean alpha, Bitmap.CompressFormat format) {
        Bitmap b = Bitmap.createBitmap(16, 8, Bitmap.Config.ARGB_8888);
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 16; x++) {
                b.setPixel(x, y, x < 8 ? Color.RED
                        : alpha && y >= 4 ? Color.argb(128, 0, 0, 255) : Color.BLUE);
            }
        }
        b.setHasAlpha(alpha);
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        b.compress(format, 100, out);
        return out.toByteArray();
    }

    // The JPEG with an EXIF segment of one entry, the orientation, after its first marker.
    static byte[] turned(byte[] jpeg, int orientation) {
        byte[] exif = {(byte) 0xFF, (byte) 0xE1, 0, 34, 'E', 'x', 'i', 'f', 0, 0,
            'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 1, 0x12, 0, 3, 0, 0, 0, 1,
            0, (byte) orientation, 0, 0, 0, 0, 0, 0};
        byte[] out = new byte[jpeg.length + exif.length];
        System.arraycopy(jpeg, 0, out, 0, 2);
        System.arraycopy(exif, 0, out, 2, exif.length);
        System.arraycopy(jpeg, 2, out, 2 + exif.length, jpeg.length - 2);
        return out;
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        try {
            byte[] png = picture(true, Bitmap.CompressFormat.PNG);
            byte[] jpeg = turned(picture(false, Bitmap.CompressFormat.JPEG), 6);
            // Seven bytes ahead of the picture: the descriptor is handed over past them.
            File f = new File(getFilesDir(), "picture");
            try (FileOutputStream out = new FileOutputStream(f)) {
                out.write(new byte[7]);
                out.write(png);
            }
            System.loadLibrary("ndkcalls");
            run(png, jpeg, f.getPath());
            // Green, in each format's bytes; the numbers are ANDROID_BITMAP_FORMAT_*.
            byte[] opaque = picture(false, Bitmap.CompressFormat.PNG);
            draw(Bitmap.Config.ARGB_8888, 1, new byte[] {0, -1, 0, -1}, opaque);
            draw(Bitmap.Config.RGB_565, 4, new byte[] {(byte) 0xE0, 7}, opaque);
            draw(Bitmap.Config.ALPHA_8, 8, new byte[] {-1}, opaque);
        } catch (Exception e) {
            Log.i("acl", "NC: start FAIL " + e);
        }
        Log.i("acl", "NC: done");
        System.exit(0);
    }
}
