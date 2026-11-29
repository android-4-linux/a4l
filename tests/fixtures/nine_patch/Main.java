// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.NinePatch, NinePatchDrawable,
// ImageDecoder and Canvas as the Android SDK documents them, and the chunk layout of
// Res_png_9patch (AOSP libs/androidfw ResourceTypes.h, Apache-2.0). No GPL-3.0 sources.
//
// Nine-patches an app builds itself, as WhatsApp builds its chat bubbles: a bitmap it draws
// and a chunk it writes into a ByteBuffer with the offset fields left 0. Android works the
// offsets out from the counts when the chunk is validated. a4l took them as written, read
// the stretch divisions from the chunk's own header, and drew the whole bitmap stretched,
// corners and all. Also checked: the filtering of a stretched patch, a nine-patch drawn on a
// canvas of another density, a chunk too short to be one, and one from a decoded .9.png.
//
// Each case logs "NP: <case> ok" or "NP: <case> FAIL <why>", then "NP: done".
package com.acl.ninepatch;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ImageDecoder;
import android.graphics.NinePatch;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.NinePatchDrawable;
import android.os.Bundle;
import android.util.Log;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

public class Main extends Activity {
    static final int RED = 0xFFFF0000;
    // The source is SIZE square; the patch between DIV0 and DIV1 stretches both ways.
    static final int SIZE = 30, DIV0 = 10, DIV1 = 20, OUT = 120;

    static void log(String s) {
        Log.i("acl", "NP: " + s);
    }

    // A red frame DIV0 wide around the center patch, which is black on its left half and
    // white on its right. The run's tests/integration/run_nine_patch_test.py draws the same
    // picture into the .9.png it adds as an asset.
    static Bitmap source() {
        Bitmap b = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
        for (int y = 0; y < SIZE; y++) {
            for (int x = 0; x < SIZE; x++) {
                boolean frame = x < DIV0 || x >= DIV1 || y < DIV0 || y >= DIV1;
                b.setPixel(x, y, frame ? RED : (x < (DIV0 + DIV1) / 2 ? Color.BLACK
                                                                     : Color.WHITE));
            }
        }
        b.setDensity(160);
        return b;
    }

    // The chunk as WhatsApp writes it: 1, the counts, the offsets and padding 0, the
    // divisions, and "no color" for each of the nine patches; cut to `length` bytes.
    static byte[] chunk(int length) {
        ByteBuffer c = ByteBuffer.allocate(32 + 4 * (2 + 2 + 9)).order(ByteOrder.nativeOrder());
        c.put((byte) 1).put((byte) 2).put((byte) 2).put((byte) 9);
        for (int i = 0; i < 7; i++) {
            c.putInt(0);  // xDivsOffset, yDivsOffset, the padding, colorsOffset
        }
        c.putInt(DIV0).putInt(DIV1).putInt(DIV0).putInt(DIV1);
        for (int i = 0; i < 9; i++) {
            c.putInt(1);  // Res_png_9patch::NO_COLOR
        }
        byte[] out = new byte[length];
        System.arraycopy(c.array(), 0, out, 0, length);
        return out;
    }

    static Bitmap target(int density) {
        Bitmap b = Bitmap.createBitmap(OUT, OUT, Bitmap.Config.ARGB_8888);
        b.setDensity(density);
        return b;
    }

    static String at(Bitmap b, int x, int y) {
        return String.format("(%d,%d)=#%08x", x, y, b.getPixel(x, y));
    }

    static boolean red(Bitmap b, int x, int y) {
        return b.getPixel(x, y) == RED;
    }

    static boolean dark(Bitmap b, int x, int y) {
        int c = b.getPixel(x, y);
        return Color.red(c) < 64 && Color.green(c) < 64 && Color.blue(c) < 64;
    }

    static boolean light(Bitmap b, int x, int y) {
        int c = b.getPixel(x, y);
        return Color.red(c) > 191 && Color.green(c) > 191 && Color.blue(c) > 191;
    }

    // Corners and edges red and unscaled; the stretched center black on its left, white on
    // its right. `corner` is how wide a corner is drawn.
    static String laidOut(Bitmap b, int corner) {
        int in = corner + 2, far = OUT - corner - 3, mid = OUT / 2, edge = corner / 2;
        if (!red(b, edge, edge) || !red(b, OUT - 1 - edge, OUT - 1 - edge)) {
            return "corners not red: " + at(b, edge, edge) + " " + at(b, OUT - 1 - edge,
                    OUT - 1 - edge);
        }
        if (!red(b, mid, edge) || !red(b, edge, mid)) {
            return "edges not red: " + at(b, mid, edge) + " " + at(b, edge, mid);
        }
        if (!dark(b, in, mid) || !light(b, far, mid)) {
            return "center not black then white, so the whole bitmap was stretched: "
                    + at(b, in, mid) + " " + at(b, far, mid);
        }
        return null;
    }

    static void report(String name, String why) {
        log(name + (why == null ? " ok" : " FAIL " + why));
    }

    void appChunk() {
        // WhatsApp's way: a NinePatchDrawable over its bitmap and chunk.
        Bitmap out = target(160);
        NinePatchDrawable d = new NinePatchDrawable(getResources(), source(), chunk(84),
                new Rect(), null);
        d.setBounds(0, 0, OUT, OUT);
        d.draw(new Canvas(out));
        report("app-chunk", laidOut(out, DIV0));

        // Android draws nine-patches filtered: where the center's black meets its white,
        // stretched tenfold, there are grays.
        int grays = 0;
        for (int x = DIV0; x < OUT - DIV0; x++) {
            int r = Color.red(out.getPixel(x, OUT / 2));
            if (r > 24 && r < 231) {
                grays++;
            }
        }
        report("filtered", grays > 0 ? null : "no gray between black and white in the "
                + "stretched center: drawn unfiltered");
    }

    void density() {
        // A 160 dpi nine-patch on a 320 dpi canvas is drawn twice the size: 20 px corners.
        Bitmap out = target(320);
        new NinePatch(source(), chunk(84)).draw(new Canvas(out), new Rect(0, 0, OUT, OUT));
        report("density", laidOut(out, 2 * DIV0));
    }

    void tooShort() {
        String why;
        try {
            new NinePatch(source(), new byte[16]);
            why = "a 16-byte chunk was taken";
        } catch (RuntimeException e) {
            why = null;
        }
        report("too-short", why);

        // Counts that ask for more than the chunk holds: drawn, and nothing read past it.
        Bitmap out = target(160);
        new NinePatch(source(), chunk(40)).draw(new Canvas(out), new Rect(0, 0, OUT, OUT));
        report("truncated", red(out, 2, 2) ? null : "not drawn: " + at(out, 2, 2));
    }

    void decoded() {
        try {
            Drawable d = ImageDecoder.decodeDrawable(
                    ImageDecoder.createSource(getAssets(), "nine.9.png"));
            if (!(d instanceof NinePatchDrawable)) {
                report("decoded", "decoded as " + d.getClass().getName());
                return;
            }
            Rect pad = new Rect();
            d.getPadding(pad);
            // The asset's chunk gives padding left 3, right 4, top 5, bottom 6.
            if (!pad.equals(new Rect(3, 5, 4, 6))) {
                report("decoded", "padding " + pad.toShortString());
                return;
            }
            Bitmap out = target(160);
            d.setBounds(0, 0, OUT, OUT);
            d.draw(new Canvas(out));
            report("decoded", laidOut(out, DIV0));
        } catch (Exception e) {
            report("decoded", e.toString());
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        appChunk();
        density();
        tooShort();
        decoded();
        log("done");
        System.exit(0);
    }
}
