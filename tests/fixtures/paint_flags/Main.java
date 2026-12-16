// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.Paint, Canvas, Matrix and
// BitmapShader as the Android SDK documents them. No GPL-3.0 sources.
//
// Paint's flags, and the filtering of a scaled bitmap that FILTER_BITMAP_FLAG asks for. a4l
// kept only the antialias flag: Paint.getFlags() gave nothing else back, so isFilterBitmap()
// was false even for Java's default paint, which sets the flag, and every scaled bitmap was
// drawn unfiltered, BitmapShader ones too (Glide's rounded and circle crops).
//
// Each case logs "PF: <case> ok" or "PF: <case> FAIL <why>", then "PF: done".
package com.acl.paintflags;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Rect;
import android.graphics.Shader;
import android.os.Bundle;
import android.util.Log;

public class Main extends Activity {
    static final int W = 100, H = 10;

    static void report(String name, String why) {
        Log.i("acl", "PF: " + name + (why == null ? " ok" : " FAIL " + why));
    }

    // Two pixels, black then white, to be stretched fiftyfold.
    static Bitmap pair() {
        Bitmap b = Bitmap.createBitmap(2, 1, Bitmap.Config.ARGB_8888);
        b.setPixel(0, 0, Color.BLACK);
        b.setPixel(1, 0, Color.WHITE);
        return b;
    }

    static Bitmap target() {
        Bitmap b = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888);
        b.eraseColor(Color.RED);
        return b;
    }

    // How many pixels of the middle row are gray: blended between the black and the white.
    // Unfiltered there are none; filtered, the middle of the stretch blends.
    static int grays(Bitmap b) {
        int n = 0;
        for (int x = 0; x < W; x++) {
            int c = b.getPixel(x, H / 2);
            int r = Color.red(c);
            if (r > 24 && r < 231 && Color.green(c) == r && Color.blue(c) == r) {
                n++;
            }
        }
        return n;
    }

    static String filtered(Bitmap b, boolean want) {
        int n = grays(b);
        if (Color.red(b.getPixel(0, H / 2)) > 24 || Color.red(b.getPixel(W - 1, H / 2)) < 231) {
            return String.format("not drawn: #%08x .. #%08x", b.getPixel(0, H / 2),
                    b.getPixel(W - 1, H / 2));
        }
        if (want && n == 0) {
            return "no gray between black and white: drawn unfiltered";
        }
        if (!want && n > 0) {
            return n + " gray pixels: drawn filtered";
        }
        return null;
    }

    static String hex(int v) {
        return "0x" + Integer.toHexString(v);
    }

    void flags() {
        // new Paint() is Paint(ANTI_ALIAS_FLAG), plus the flags every paint gets.
        Paint p = new Paint();
        int def = Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG | Paint.DEV_KERN_TEXT_FLAG
                | Paint.EMBEDDED_BITMAP_TEXT_FLAG;
        report("default-flags", p.isFilterBitmap() && p.getFlags() == def ? null
                : "new Paint() has flags " + hex(p.getFlags()) + ", not " + hex(def));

        int set = Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG | Paint.DITHER_FLAG
                | Paint.UNDERLINE_TEXT_FLAG | Paint.STRIKE_THRU_TEXT_FLAG
                | Paint.FAKE_BOLD_TEXT_FLAG | Paint.LINEAR_TEXT_FLAG
                | Paint.SUBPIXEL_TEXT_FLAG;
        p.setFlags(set);
        String why = p.getFlags() == set ? null
                : "setFlags(" + hex(set) + ") gives back " + hex(p.getFlags());
        if (why == null) {
            p.setFilterBitmap(false);
            p.setUnderlineText(false);
            p.setStrikeThruText(false);
            p.setLinearText(false);
            p.setDither(false);
            int left = Paint.ANTI_ALIAS_FLAG | Paint.FAKE_BOLD_TEXT_FLAG
                    | Paint.SUBPIXEL_TEXT_FLAG;
            why = p.getFlags() == left ? null
                    : "the one-flag setters leave " + hex(p.getFlags()) + ", not " + hex(left);
        }
        report("flags-round-trip", why);
    }

    void draws() {
        Rect dst = new Rect(0, 0, W, H);

        Bitmap out = target();
        new Canvas(out).drawBitmap(pair(), null, dst, new Paint());
        report("rect-filtered", filtered(out, true));

        out = target();
        Paint plain = new Paint();
        plain.setFilterBitmap(false);
        new Canvas(out).drawBitmap(pair(), null, dst, plain);
        report("rect-unfiltered", filtered(out, false));

        out = target();
        new Canvas(out).drawBitmap(pair(), null, dst, null);
        report("rect-no-paint", filtered(out, false));

        out = target();
        Matrix m = new Matrix();
        m.setScale(W / 2f, H);
        new Canvas(out).drawBitmap(pair(), m, new Paint());
        report("matrix-filtered", filtered(out, true));

        out = target();
        Paint shaded = new Paint();
        BitmapShader shader = new BitmapShader(pair(), Shader.TileMode.CLAMP,
                Shader.TileMode.CLAMP);
        shader.setLocalMatrix(m);
        shaded.setShader(shader);
        new Canvas(out).drawRect(0, 0, W, H, shaded);
        report("shader-filtered", filtered(out, true));
    }

    static final String TEXT = "Outline";
    static final int TW = 240, TH = 60;

    interface Draw {
        void on(Canvas c);
    }

    // How many pixels differ by more than a faint edge, or -1 with nothing drawn.
    static int differ(Draw one, Draw other) {
        int[] a = new int[TW * TH], b = new int[TW * TH];
        int at = 0, inked = 0;
        for (Draw d : new Draw[] {one, other}) {
            Bitmap bm = Bitmap.createBitmap(TW, TH, Bitmap.Config.ARGB_8888);
            d.on(new Canvas(bm));
            bm.getPixels(at++ == 0 ? a : b, 0, TW, 0, 0, TW, TH);
        }
        int n = 0;
        for (int i = 0; i < a.length; i++) {
            inked += Color.alpha(a[i]) > 128 ? 1 : 0;
            n += Math.abs(Color.alpha(a[i]) - Color.alpha(b[i])) > 96 ? 1 : 0;
        }
        return inked < 100 ? -1 : n;
    }

    static String same(int differ) {
        return differ == 0 ? null : differ < 0 ? "nothing drawn" : differ + " pixels differ";
    }

    void text() {
        Paint p = new Paint();
        p.setTextSize(40);
        Path path = new Path();
        p.getTextPath(TEXT, 0, TEXT.length(), 20, 45, path);
        report("text-path", same(differ(c -> c.drawText(TEXT, 20, 45, p),
                c -> c.drawPath(path, p))));

        // From the middle of an array, and to the left of x.
        p.setTextAlign(Paint.Align.RIGHT);
        Path chars = new Path();
        p.getTextPath(("__" + TEXT + "_").toCharArray(), 2, TEXT.length(), 220, 45, chars);
        p.setTextAlign(Paint.Align.LEFT);
        float w = p.measureText(TEXT);
        report("text-path-chars", same(differ(c -> c.drawText(TEXT, 220 - w, 45, p),
                c -> c.drawPath(chars, p))));

        p.getTextPath(TEXT, 3, 3, 20, 45, path);
        report("text-path-empty", path.isEmpty() ? null : "the old outline is still there");

        Paint center = new Paint(p), right = new Paint(p);
        center.setTextAlign(Paint.Align.CENTER);
        right.setTextAlign(Paint.Align.RIGHT);
        String why = same(differ(c -> c.drawText(TEXT, 120 - w / 2, 45, p),
                c -> c.drawText(TEXT, 120, 45, center)));
        if (why == null) {
            why = same(differ(c -> c.drawText(TEXT, 220 - w, 45, p),
                    c -> c.drawText(TEXT, 220, 45, right)));
            why = why == null ? null : "right: " + why;
        } else {
            why = "center: " + why;
        }
        report("text-align", why);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        flags();
        draws();
        text();
        Log.i("acl", "PF: done");
        System.exit(0);
    }
}
