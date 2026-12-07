// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.renderscript (RenderScript, Allocation,
// Element, ScriptIntrinsicBlur, ScriptIntrinsicColorMatrix) as the Android SDK documents it.
// No GPL-3.0 sources.
//
// A Bitmap blurred with ScriptIntrinsicBlur, the way Glide transformations and Pandora's
// station art do it. RenderScript's class initializer loaded librs_jni, which a4l did not
// have, and every use failed. Each step logs "RSBLUR: <step> ok" or "RSBLUR: <step> FAIL
// <what>", then "RSBLUR: done":
//   create:    a context
//   blur:      a 64 x 64 bitmap, red left half and blue right, blurred at radius 10 into a
//              second bitmap: the seam is a mix of both, the far edges keep their color
//   shared:    the same through an Allocation made the default way, which on Android is the
//              Bitmap's own memory: blurring into it changes the Bitmap
//   alpha:     an ALPHA_8 bitmap blurred as U8
//   other:     another intrinsic fails with RSRuntimeException, not a crash
package com.acl.rsblur;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.os.Bundle;
import android.renderscript.Allocation;
import android.renderscript.Element;
import android.renderscript.RSRuntimeException;
import android.renderscript.RenderScript;
import android.renderscript.ScriptIntrinsicBlur;
import android.renderscript.ScriptIntrinsicColorMatrix;
import android.util.Log;

public class Main extends Activity {
    static final int SIDE = 64;

    static void ok(String step) { Log.i("acl", "RSBLUR: " + step + " ok"); }
    static void fail(String step, String what) {
        Log.i("acl", "RSBLUR: " + step + " FAIL " + what);
    }

    static Bitmap split() {
        Bitmap b = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ARGB_8888);
        for (int y = 0; y < SIDE; y++) {
            for (int x = 0; x < SIDE; x++) b.setPixel(x, y, x < SIDE / 2 ? Color.RED : Color.BLUE);
        }
        return b;
    }

    // The seam's two pixels are mixed, and the far edges are not.
    static String checkSeam(Bitmap b) {
        int seam = b.getPixel(SIDE / 2, SIDE / 2), left = b.getPixel(0, 0);
        int right = b.getPixel(SIDE - 1, SIDE - 1);
        if (Color.red(seam) < 60 || Color.blue(seam) < 60) {
            return "seam " + Integer.toHexString(seam) + " is not a mix";
        }
        if (left != Color.RED || right != Color.BLUE) {
            return "edges " + Integer.toHexString(left) + " " + Integer.toHexString(right);
        }
        return null;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        RenderScript rs;
        try {
            rs = RenderScript.create(this);
            ok("create");
        } catch (Throwable t) {
            fail("create", String.valueOf(t));
            Log.i("acl", "RSBLUR: done");
            return;
        }
        try {
            Bitmap in = split();
            Bitmap out = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ARGB_8888);
            Allocation ain = Allocation.createFromBitmap(rs, in,
                    Allocation.MipmapControl.MIPMAP_NONE, Allocation.USAGE_SCRIPT);
            Allocation aout = Allocation.createTyped(rs, ain.getType());
            ScriptIntrinsicBlur blur = ScriptIntrinsicBlur.create(rs, Element.U8_4(rs));
            blur.setRadius(10f);
            blur.setInput(ain);
            blur.forEach(aout);
            aout.copyTo(out);
            String bad = checkSeam(out);
            if (bad != null) fail("blur", bad); else ok("blur");
            ain.destroy();
            aout.destroy();
            blur.destroy();
        } catch (Throwable t) {
            fail("blur", String.valueOf(t));
        }
        try {
            Bitmap in = split();
            Bitmap out = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ARGB_8888);
            Allocation ain = Allocation.createFromBitmap(rs, in);
            Allocation aout = Allocation.createFromBitmap(rs, out);
            ScriptIntrinsicBlur blur = ScriptIntrinsicBlur.create(rs, Element.U8_4(rs));
            blur.setRadius(10f);
            blur.setInput(ain);
            blur.forEach(aout);
            String bad = checkSeam(out);
            if (bad != null) fail("shared", bad); else ok("shared");
        } catch (Throwable t) {
            fail("shared", String.valueOf(t));
        }
        try {
            Bitmap in = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ALPHA_8);
            for (int y = 0; y < SIDE; y++) {
                for (int x = 0; x < SIDE / 2; x++) in.setPixel(x, y, Color.BLACK);
            }
            Bitmap out = Bitmap.createBitmap(SIDE, SIDE, Bitmap.Config.ALPHA_8);
            Allocation ain = Allocation.createFromBitmap(rs, in,
                    Allocation.MipmapControl.MIPMAP_NONE, Allocation.USAGE_SCRIPT);
            Allocation aout = Allocation.createTyped(rs, ain.getType());
            ScriptIntrinsicBlur blur = ScriptIntrinsicBlur.create(rs, Element.U8(rs));
            blur.setRadius(10f);
            blur.setInput(ain);
            blur.forEach(aout);
            aout.copyTo(out);
            int seam = Color.alpha(out.getPixel(SIDE / 2, SIDE / 2));
            int far = Color.alpha(out.getPixel(SIDE - 1, 0));
            if (seam < 60 || seam > 200 || far != 0) fail("alpha", "seam " + seam + " far " + far);
            else ok("alpha");
        } catch (Throwable t) {
            fail("alpha", String.valueOf(t));
        }
        try {
            ScriptIntrinsicColorMatrix.create(rs);
            fail("other", "made");
        } catch (RSRuntimeException e) {
            ok("other");
        } catch (Throwable t) {
            fail("other", String.valueOf(t));
        }
        rs.destroy();
        Log.i("acl", "RSBLUR: done");
    }
}
