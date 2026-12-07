// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.graphics.RenderEffect, RuntimeShader and
// View.setRenderEffect as the Android SDK documents them. No GPL-3.0 sources.
//
// The four RenderEffect factories a4l returned no effect for, so that RenderEffect's
// constructor threw "nativePtr is null" in the app (f.cking.software, through Compose). Four
// red views, each with one effect that gives it a color of its own:
//   runtime shader: an AGSL program that swaps red and green: green
//   shader:         a shader of one color: blue
//   bitmap:         a bitmap of one color: yellow
//   blend:          two shader effects, the source kept: magenta
// Logs "RENDEREFFECTS: made <name>" for each effect made, or "RENDEREFFECTS: FAILED <what>".
package com.acl.rendereffects;

import android.app.Activity;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Rect;
import android.graphics.RenderEffect;
import android.graphics.RuntimeShader;
import android.graphics.Shader;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final String SWAP = "uniform shader content;"
            + "half4 main(float2 p) { half4 c = content.eval(p); return half4(c.g, c.r, c.b, c.a); }";

    static void log(String s) { Log.i("acl", "RENDEREFFECTS: " + s); }

    static class Red extends View {
        Red(Context c) { super(c); }
        @Override protected void onDraw(Canvas canvas) { canvas.drawColor(Color.RED); }
    }

    static RenderEffect solid(int color) {
        return RenderEffect.createShaderEffect(
                new LinearGradient(0, 0, 1, 0, color, color, Shader.TileMode.CLAMP));
    }

    RenderEffect make(String name) {
        switch (name) {
            case "runtime shader":
                return RenderEffect.createRuntimeShaderEffect(new RuntimeShader(SWAP), "content");
            case "shader":
                return solid(Color.BLUE);
            case "bitmap": {
                Bitmap b = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888);
                b.eraseColor(Color.YELLOW);
                return RenderEffect.createBitmapEffect(b, new Rect(0, 0, 8, 8),
                        new Rect(0, 0, 160, 160));
            }
            default:
                return RenderEffect.createBlendModeEffect(solid(Color.CYAN),
                        solid(Color.MAGENTA), BlendMode.SRC);
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);
        final String[] names = {"runtime shader", "shader", "bitmap", "blend"};
        for (int i = 0; i < names.length; i++) {
            View v = new Red(this);
            try {
                v.setRenderEffect(make(names[i]));
                log("made " + names[i]);
            } catch (Throwable t) {
                log("FAILED " + names[i] + ": " + t);
            }
            FrameLayout.LayoutParams lp =
                    new FrameLayout.LayoutParams(160, 160, Gravity.TOP | Gravity.LEFT);
            lp.leftMargin = 20 + i * 190;
            lp.topMargin = 100;
            root.addView(v, lp);
        }
        setContentView(root);
    }
}
