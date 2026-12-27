// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; Android SDK docs (Bitmap, Camera.Parameters.setRotation), the Exif 2.3
// and TIFF 6.0 specifications. No GPL-3.0 sources.
package org.acl.internal;

import android.graphics.Bitmap;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/** The JPEG file Camera.takePicture gives an app. Called by svc/camera, on the camera's thread. */
final class CameraPhoto {
    private CameraPhoto() {}

    /**
     * {@code rgba}, a direct buffer of w x h pixels, as a JPEG. {@code degrees} is how far it is to
     * be turned clockwise to be upright; the pixels stay as they are and Exif says it, as Android
     * lets a camera do. Null when it cannot be encoded.
     */
    static byte[] jpeg(ByteBuffer rgba, int w, int h, int quality, int degrees) {
        final Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        try {
            b.setHasAlpha(false);
            b.copyPixelsFromBuffer(rgba);
            final ByteArrayOutputStream out = new ByteArrayOutputStream(w * h / 4 + 1024);
            if (!b.compress(Bitmap.CompressFormat.JPEG, quality, out)) return null;
            return withExif(out.toByteArray(), w, h, degrees, new Date());
        } finally {
            b.recycle();
        }
    }

    // The JPEG with an Exif segment in place of its JFIF one, right after the start marker.
    static byte[] withExif(byte[] jpeg, int w, int h, int degrees, Date when) {
        int rest = 2;
        if (jpeg.length > 6 && (jpeg[2] & 0xff) == 0xff && (jpeg[3] & 0xff) == 0xe0) {
            rest = 4 + ((jpeg[4] & 0xff) << 8 | (jpeg[5] & 0xff));
        }
        final byte[] date = (new SimpleDateFormat("yyyy:MM:dd HH:mm:ss", Locale.US).format(when)
                + "\0").getBytes(StandardCharsets.US_ASCII);  // 20 bytes
        final int orientation = degrees == 90 ? 6 : degrees == 180 ? 3 : degrees == 270 ? 8 : 1;
        // Offsets count from the TIFF header.
        final ByteBuffer t = ByteBuffer.allocate(8 + 2 + 3 * 12 + 4 + 2 + 3 * 12 + 4 + 20 + 20);
        final int exif = 8 + 2 + 3 * 12 + 4;
        final int dates = exif + 2 + 3 * 12 + 4;
        t.put((byte) 'M').put((byte) 'M').putShort((short) 42).putInt(8);
        t.putShort((short) 3);
        entry(t, 0x0112, 3, 1, orientation << 16);
        entry(t, 0x0132, 2, 20, dates);
        entry(t, 0x8769, 4, 1, exif);
        t.putInt(0);
        t.putShort((short) 3);
        entry(t, 0x9003, 2, 20, dates + 20);
        entry(t, 0xa002, 4, 1, w);
        entry(t, 0xa003, 4, 1, h);
        t.putInt(0);
        t.put(date).put(date);
        final int size = 2 + 6 + t.position();
        final ByteBuffer out = ByteBuffer.allocate(4 + size + jpeg.length - rest);
        out.putShort((short) 0xffd8).putShort((short) 0xffe1).putShort((short) size);
        out.put(new byte[] {'E', 'x', 'i', 'f', 0, 0}).put(t.array(), 0, t.position());
        out.put(jpeg, rest, jpeg.length - rest);
        return out.array();
    }

    private static void entry(ByteBuffer t, int tag, int type, int count, int value) {
        t.putShort((short) tag).putShort((short) type).putInt(count).putInt(value);
    }
}
