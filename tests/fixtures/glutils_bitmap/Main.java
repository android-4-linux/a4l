// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.opengl.GLUtils, EGL14, GLES20,
// android.graphics.Bitmap). No GPL-3.0 sources.
//
// Bitmaps uploaded with GLUtils, drawn one texel a pixel with blending off and read back. GL must
// get each Bitmap's pixels as it stores them: the colors of a translucent one scaled by its
// alpha, an RGB_565 one as GL_RGB, an ALPHA_8 one as GL_ALPHA. Each Bitmap is three pixels wide,
// so that a row of the last two is no multiple of four bytes, and each row has its own color.
// Logs one line a check and exits.
package com.acl.glutils;

import android.app.Activity;
import android.graphics.Bitmap;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.opengl.GLUtils;
import android.os.Bundle;
import android.util.Log;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;

public class Main extends Activity {
    static final String TAG = "acl";
    static final int W = 3, H = 3;
    static final String VS = "attribute vec2 aPos;\n"
            + "varying vec2 vTex;\n"
            + "void main() { gl_Position = vec4(aPos, 0.0, 1.0); vTex = aPos * 0.5 + 0.5; }\n";
    static final String FS = "precision mediump float;\n"
            + "uniform sampler2D uS;\n"
            + "varying vec2 vTex;\n"
            + "void main() { gl_FragColor = texture2D(uS, vTex); }\n";

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        int code = 1;
        try {
            setUpGl();
            // A row's color as the app sets it, and as GL must have it: r, g, b, a.
            int[] translucent = {0x224285F4, 0x80FF0000, 0xFF00FF00};
            int[][] scaled = {{9, 18, 33, 34}, {128, 0, 0, 128}, {0, 255, 0, 255}};
            Bitmap argb = rows(Bitmap.Config.ARGB_8888, translucent);
            Bitmap rgb = rows(Bitmap.Config.RGB_565, new int[] {0xFFFF0000, 0xFF00FF00, 0xFF0000FF});
            Bitmap alpha = rows(Bitmap.Config.ALPHA_8, new int[] {0x22000000, 0x80000000, 0xFF000000});

            texture();
            GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, argb, 0);
            boolean ok = check("argb", scaled);

            texture();
            GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, W, H, 0, GLES20.GL_RGBA,
                    GLES20.GL_UNSIGNED_BYTE, null);
            GLUtils.texSubImage2D(GLES20.GL_TEXTURE_2D, 0, 0, 0, argb);
            ok &= check("sub", scaled);

            texture();
            GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, rgb, 0);
            ok &= check("rgb565", new int[][] {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}});

            texture();
            GLUtils.texImage2D(GLES20.GL_TEXTURE_2D, 0, alpha, 0);
            ok &= check("alpha8", new int[][] {{0, 0, 0, 34}, {0, 0, 0, 128}, {0, 0, 0, 255}});

            boolean formats = GLUtils.getInternalFormat(argb) == GLES20.GL_RGBA
                    && GLUtils.getInternalFormat(rgb) == GLES20.GL_RGB
                    && GLUtils.getInternalFormat(alpha) == GLES20.GL_ALPHA
                    && GLUtils.getType(argb) == GLES20.GL_UNSIGNED_BYTE
                    && GLUtils.getType(rgb) == GLES20.GL_UNSIGNED_SHORT_5_6_5;
            int[] align = new int[1];
            GLES20.glGetIntegerv(GLES20.GL_UNPACK_ALIGNMENT, align, 0);
            Log.i(TAG, "GLUTILS: formats " + (formats ? "right" : "WRONG") + " alignment " + align[0]);
            ok &= formats && align[0] == 4;
            Log.i(TAG, "GLUTILS: " + (ok ? "passed" : "failed"));
            code = ok ? 0 : 1;
        } catch (Throwable e) {
            Log.e(TAG, "GLUTILS: failed", e);
        }
        System.exit(code);
    }

    private static Bitmap rows(Bitmap.Config config, int[] colors) {
        Bitmap b = Bitmap.createBitmap(W, H, config);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) b.setPixel(x, y, colors[y]);
        return b;
    }

    private static void texture() {
        int[] t = new int[1];
        GLES20.glGenTextures(1, t, 0);
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, t[0]);
        for (int p : new int[] {GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_TEXTURE_MAG_FILTER})
            GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, p, GLES20.GL_NEAREST);
        for (int p : new int[] {GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_TEXTURE_WRAP_T})
            GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, p, GLES20.GL_CLAMP_TO_EDGE);
    }

    // The bound texture's rows, the Bitmap's top one first, against `want`.
    private static boolean check(String name, int[][] want) {
        GLES20.glClearColor(1f, 0f, 1f, 0f);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
        ByteBuffer px = ByteBuffer.allocateDirect(W * H * 4);
        GLES20.glReadPixels(0, 0, W, H, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, px);
        boolean ok = GLES20.glGetError() == GLES20.GL_NO_ERROR;
        StringBuilder got = new StringBuilder();
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                got.append(x == 0 ? " [" : " ");
                for (int c = 0; c < 4; c++) {
                    int v = px.get((y * W + x) * 4 + c) & 0xff;
                    ok &= Math.abs(v - want[y][c]) <= 2;
                    got.append(c == 0 ? "" : ",").append(v);
                }
                got.append(x == W - 1 ? "]" : "");
            }
        Log.i(TAG, "GLUTILS: " + name + (ok ? " right" : " WRONG") + got);
        return ok;
    }

    private static void setUpGl() {
        EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        int[] n = new int[2];
        if (!EGL14.eglInitialize(d, n, 0, n, 1)) throw new IllegalStateException("eglInitialize");
        int[] attrs = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_ALPHA_SIZE, 8, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                EGL14.EGL_NONE};
        EGLConfig[] configs = new EGLConfig[1];
        if (!EGL14.eglChooseConfig(d, attrs, 0, configs, 0, 1, n, 0) || n[0] < 1)
            throw new IllegalStateException("eglChooseConfig");
        EGLContext c = EGL14.eglCreateContext(d, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        EGLSurface s = EGL14.eglCreatePbufferSurface(d, configs[0],
                new int[] {EGL14.EGL_WIDTH, W, EGL14.EGL_HEIGHT, H, EGL14.EGL_NONE}, 0);
        if (!EGL14.eglMakeCurrent(d, s, s, c)) throw new IllegalStateException("eglMakeCurrent");
        int program = GLES20.glCreateProgram();
        GLES20.glAttachShader(program, shader(GLES20.GL_VERTEX_SHADER, VS));
        GLES20.glAttachShader(program, shader(GLES20.GL_FRAGMENT_SHADER, FS));
        GLES20.glLinkProgram(program);
        GLES20.glUseProgram(program);
        FloatBuffer quad = ByteBuffer.allocateDirect(32).order(ByteOrder.nativeOrder())
                .asFloatBuffer();
        quad.put(new float[] {-1, -1, 1, -1, -1, 1, 1, 1}).position(0);
        int pos = GLES20.glGetAttribLocation(program, "aPos");
        GLES20.glEnableVertexAttribArray(pos);
        GLES20.glVertexAttribPointer(pos, 2, GLES20.GL_FLOAT, false, 0, quad);
        GLES20.glViewport(0, 0, W, H);
        GLES20.glDisable(GLES20.GL_BLEND);
        GLES20.glDisable(GLES20.GL_DITHER);
    }

    private static int shader(int type, String source) {
        int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, source);
        GLES20.glCompileShader(s);
        int[] ok = new int[1];
        GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0);
        if (ok[0] == 0) throw new IllegalStateException(GLES20.glGetShaderInfoLog(s));
        return s;
    }
}
