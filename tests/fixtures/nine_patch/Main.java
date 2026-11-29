// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.NinePatch, NinePatchDrawable,
// ImageDecoder, BitmapFactory, Outline and Canvas as the Android SDK documents them, the chunk
// layout of Res_png_9patch (AOSP libs/androidfw ResourceTypes.h, Apache-2.0), and the
// inset scaling of NinePatch.InsetStruct (AOSP, Apache-2.0). No GPL-3.0 sources.
//
// Nine-patches an app builds itself, as WhatsApp builds its chat bubbles: a bitmap it draws
// and a chunk it writes into a ByteBuffer with the offset fields left 0. Android works the
// offsets out from the counts when the chunk is validated. a4l took them as written, read
// the stretch divisions from the chunk's own header, and drew the whole bitmap stretched,
// corners and all. Also checked: the filtering of a stretched patch, a nine-patch drawn on a
// canvas of another density, a chunk too short to be one, and one from a decoded .9.png, with
// its optical and outline insets. BitmapFactory gave a .9.png no chunk, padding or insets, and
// did not scale a resource for density; it is checked as is, scaled, and on a plain PNG.
//
// Each case logs "NP: <case> ok" or "NP: <case> FAIL <why>", then "NP: done".
package com.acl.ninepatch;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ImageDecoder;
import android.graphics.Insets;
import android.graphics.NinePatch;
import android.graphics.Outline;
import android.graphics.Rect;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.NinePatchDrawable;
import android.os.Bundle;
import android.util.Log;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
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
    // its right. `corner` is how wide a corner is drawn; the center is read half a corner in
    // from it, clear of the blend a filtered scale leaves at the frame.
    static String laidOut(Bitmap b, int corner) {
        int in = corner + corner / 2, far = OUT - 1 - corner - corner / 2, mid = OUT / 2;
        int edge = corner / 2;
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

    byte[] asset(String name) throws IOException {
        try (InputStream in = getAssets().open(name)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            for (int n; (n = in.read(buf)) > 0; ) {
                out.write(buf, 0, n);
            }
            return out.toByteArray();
        }
    }

    // Bitmap.getNinePatchInsets() is hidden; the fields of what it returns are public.
    static String insets(Bitmap bm) {
        try {
            Object s = Bitmap.class.getDeclaredMethod("getNinePatchInsets").invoke(bm);
            if (s == null) {
                return "none";
            }
            Class<?> c = s.getClass();
            return "optical " + ((Rect) c.getField("opticalRect").get(s)).toShortString()
                    + " outline " + ((Rect) c.getField("outlineRect").get(s)).toShortString()
                    + " radius " + c.getField("outlineRadius").getFloat(s)
                    + " alpha " + Math.round(c.getField("outlineAlpha").getFloat(s) * 255);
        } catch (ReflectiveOperationException e) {
            return e.toString();
        }
    }

    // What the .9.png's chunk and insets come to, as is and scaled twice.
    static final String INSETS = "optical [1,2][3,4] outline [5,6][7,8] radius 2.5 alpha 128";
    static final String INSETS_2X =
            "optical [2,4][6,8] outline [10,12][14,16] radius 5.0 alpha 128";

    // A .9.png through BitmapFactory: the chunk, the padding and the insets.
    static String factoryNine(Bitmap bm, Rect pad, Rect wantPad, String wantInsets,
            int corner, int density) {
        if (bm == null) {
            return "not decoded";
        }
        byte[] chunk = bm.getNinePatchChunk();
        if (chunk == null || !NinePatch.isNinePatchChunk(chunk)) {
            return "no nine-patch chunk";
        }
        if (!pad.equals(wantPad)) {
            return "padding " + pad.toShortString();
        }
        String got = insets(bm);
        if (!got.equals(wantInsets)) {
            return "insets " + got;
        }
        Bitmap out = target(density);
        new NinePatch(bm, chunk).draw(new Canvas(out), new Rect(0, 0, OUT, OUT));
        return laidOut(out, corner);
    }

    void factory() throws IOException {
        Rect pad = new Rect();
        Bitmap bm = BitmapFactory.decodeStream(getAssets().open("nine.9.png"), pad, null);
        report("factory-asset", factoryNine(bm, pad, new Rect(3, 5, 4, 6), INSETS, DIV0, 160));

        byte[] nine = asset("nine.9.png");
        pad = new Rect();
        bm = BitmapFactory.decodeStream(new ByteArrayInputStream(nine), pad, null);
        report("factory-stream", factoryNine(bm, pad, new Rect(3, 5, 4, 6), INSETS, DIV0, 160));

        // A 160 dpi resource for a 320 dpi screen: the pixels, the divisions, the padding and
        // the insets all twice the size, and the bitmap marked 320 dpi.
        BitmapFactory.Options o = new BitmapFactory.Options();
        o.inDensity = 160;
        o.inTargetDensity = 320;
        pad = new Rect();
        bm = BitmapFactory.decodeStream(new ByteArrayInputStream(nine), pad, o);
        String why = bm == null ? "not decoded"
                : bm.getWidth() != 2 * SIZE || bm.getDensity() != 320
                        ? "decoded " + bm.getWidth() + "x" + bm.getHeight() + " at "
                                + bm.getDensity() + " dpi"
                        : factoryNine(bm, pad, new Rect(6, 10, 8, 12), INSETS_2X, 2 * DIV0, 320);
        report("factory-density", why);

        // A plain PNG: scaled the same, no chunk, and the padding -1 on every side.
        pad = new Rect();
        bm = BitmapFactory.decodeStream(new ByteArrayInputStream(asset("plain.png")), pad, o);
        report("factory-plain", bm == null ? "not decoded"
                : bm.getWidth() != 2 * SIZE ? "decoded " + bm.getWidth() + "x" + bm.getHeight()
                : bm.getNinePatchChunk() != null ? "a nine-patch chunk"
                : !pad.equals(new Rect(-1, -1, -1, -1)) ? "padding " + pad.toShortString()
                : null);

        // Bounds only, at half size: out{Width,Height} are the sampled size.
        o = new BitmapFactory.Options();
        o.inJustDecodeBounds = true;
        o.inSampleSize = 2;
        BitmapFactory.decodeByteArray(nine, 0, nine.length, o);
        report("factory-bounds", o.outWidth == SIZE / 2 && o.outHeight == SIZE / 2 ? null
                : "bounds " + o.outWidth + "x" + o.outHeight);
    }

    void decodedInsets() {
        try {
            Drawable d = ImageDecoder.decodeDrawable(
                    ImageDecoder.createSource(getAssets(), "nine.9.png"));
            // An asset has no density, and a NinePatchDrawable made without Resources takes
            // the bitmap's: none, which scales the outline's radius by 0/0 on Android too.
            // Give it one, as an app showing it would.
            if (d instanceof NinePatchDrawable) {
                ((NinePatchDrawable) d).setTargetDensity(160);
            }
            Insets optical = d.getOpticalInsets();
            d.setBounds(0, 0, OUT, OUT);
            Outline outline = new Outline();
            d.getOutline(outline);
            Rect rect = new Rect();
            boolean round = outline.getRect(rect);
            String why = !optical.equals(Insets.of(1, 2, 3, 4)) ? "optical insets " + optical
                    : !round || !rect.equals(new Rect(5, 6, OUT - 7, OUT - 8))
                            || outline.getRadius() != 2.5f
                            || Math.round(outline.getAlpha() * 255) != 128
                    ? "outline " + (round ? rect.toShortString() : "not a round rect")
                            + " radius " + outline.getRadius() + " alpha " + outline.getAlpha()
                    : null;
            report("decoded-insets", why);
        } catch (Exception e) {
            report("decoded-insets", e.toString());
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        appChunk();
        density();
        tooShort();
        decoded();
        decodedInsets();
        try {
            factory();
        } catch (IOException e) {
            log("factory FAIL " + e);
        }
        log("done");
        System.exit(0);
    }
}
