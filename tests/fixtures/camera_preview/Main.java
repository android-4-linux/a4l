// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.hardware.Camera,
// android.view.TextureView, android.graphics.SurfaceTexture, android.opengl.EGL14/GLES20). No
// GPL-3.0 sources.
//
// A camera's live picture, the ways an app takes one. assets/mode picks it: "view", a 640x480
// preview on a TextureView with the bytes to a PreviewCallback; "turned", a 1280x720 one on a
// TextureView turned by setDisplayOrientation(90), with the bytes in buffers the app adds; "gl",
// a SurfaceTexture the app draws in its own GL with the matrix it is given, as WebRTC does;
// "surface", a SurfaceView's holder (setPreviewDisplay), whose picture is on a plane of its own.
// The preview runs, is stopped and is started again. What the bytes and the app's GL show is
// logged as the order of the test camera's color bars, W Y C G M R B K, from left to right.
package com.acl.camerapreview;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.SurfaceTexture;
import android.hardware.Camera;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES11Ext;
import android.opengl.GLES20;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.TextureView;
import android.widget.FrameLayout;

import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;

public class Main extends Activity {
    static final String TAG = "acl";
    static final int RUN_MS = 2500;

    private final Handler handler = new Handler();
    private String mode;
    private Camera camera;
    private SurfaceTexture texture;  // kept: one nobody refers to is finalized
    private int width, height;
    private int frames, wrongSize, updates;
    private String order = "";
    private boolean again;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        try (InputStream in = getAssets().open("mode")) {
            byte[] m = new byte[16];
            mode = new String(m, 0, in.read(m)).trim();
        } catch (Exception e) {
            mode = "view";
        }
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(0x20, 0x30, 0x40));
        setContentView(root);
        if (mode.equals("gl")) {
            handler.post(() -> guard(this::gl));
            return;
        }
        if (mode.equals("surface")) {
            SurfaceView sv = new SurfaceView(this);
            sv.getHolder().addCallback(new SurfaceHolder.Callback() {
                public void surfaceCreated(SurfaceHolder h) {
                    if (camera == null) guard(() -> open(null, h, false));
                }
                public void surfaceChanged(SurfaceHolder h, int f, int w, int ht) {}
                public void surfaceDestroyed(SurfaceHolder h) {}
            });
            root.addView(sv, new FrameLayout.LayoutParams(640, 480, Gravity.CENTER));
            return;
        }
        boolean turned = mode.equals("turned");
        TextureView tv = new TextureView(this);
        tv.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            public void onSurfaceTextureAvailable(SurfaceTexture st, int w, int h) {
                if (camera == null) guard(() -> open(st, null, turned));
            }
            public void onSurfaceTextureSizeChanged(SurfaceTexture st, int w, int h) {}
            public boolean onSurfaceTextureDestroyed(SurfaceTexture st) { return true; }
            public void onSurfaceTextureUpdated(SurfaceTexture st) { updates++; }
        });
        root.addView(tv, new FrameLayout.LayoutParams(turned ? 270 : 640, 480, Gravity.CENTER));
    }

    interface Step { void run() throws Exception; }

    private void guard(Step s) {
        try {
            s.run();
        } catch (Throwable e) {
            Log.e(TAG, "CAMERA: FAILED", e);
            System.exit(3);
        }
    }

    private void open(SurfaceTexture st, SurfaceHolder holder, boolean turned)
            throws Exception {
        width = turned ? 1280 : 640;
        height = turned ? 720 : 480;
        camera = Camera.open(0);
        Camera.CameraInfo info = new Camera.CameraInfo();
        Camera.getCameraInfo(0, info);
        Camera.Parameters p = camera.getParameters();
        p.setPreviewSize(width, height);
        int[] range = p.getSupportedPreviewFpsRange().get(0);
        p.setPreviewFpsRange(range[0], range[1]);
        camera.setParameters(p);
        Log.i(TAG, "CAMERA: open facing " + info.facing + " preview " + enabled());
        if (holder != null) camera.setPreviewDisplay(holder);
        else camera.setPreviewTexture(st);
        if (turned) camera.setDisplayOrientation(90);
        go();
    }

    // Camera.previewEnabled, which the SDK leaves out.
    private boolean enabled() throws Exception {
        return (Boolean) Camera.class.getMethod("previewEnabled").invoke(camera);
    }

    // A photo of another size than the preview's, turned; a preview again, started in the photo's
    // callback as apps do, and a second photo; and one without a preview, which is refused.
    private void photo(int turn) {
        Camera.Parameters p = camera.getParameters();
        p.setPictureSize(1280, 720);
        p.setRotation(turn);
        camera.setParameters(p);
        camera.startPreview();
        final long[] asked = {0};
        final String[] before = {""};
        handler.postDelayed(() -> guard(() -> {
            asked[0] = System.nanoTime();
            camera.takePicture(() -> before[0] += "shutter ",
                    (raw, c) -> before[0] += raw == null ? "raw " : "raw? ",
                    (jpeg, c) -> guard(() -> {
                        android.graphics.Bitmap b = android.graphics.BitmapFactory.decodeByteArray(
                                jpeg, 0, jpeg.length);
                        int[] row = new int[b.getWidth()];
                        b.getPixels(row, 0, row.length, 0, b.getHeight() / 2, row.length, 1);
                        for (int x = 0; x < row.length; ++x) {
                            row[x] = (row[x] >> 21 & 4) | (row[x] >> 14 & 2) | (row[x] >> 7 & 1);
                        }
                        android.media.ExifInterface exif = new android.media.ExifInterface(
                                new java.io.ByteArrayInputStream(jpeg));
                        Log.i(TAG, "CAMERA: photo " + turn + " " + b.getWidth() + "x"
                                + b.getHeight() + " exif " + exif.getAttributeInt("Orientation", -1)
                                + " " + exif.getAttributeInt("PixelXDimension", -1) + " after "
                                + before[0] + "preview " + enabled() + " bars " + bars(row, 8)
                                + " ms " + (System.nanoTime() - asked[0]) / 1000000);
                        if (turn != 0) {
                            photo(0);
                            return;
                        }
                        try {
                            camera.takePicture(null, null, (j, k) -> {});
                            Log.i(TAG, "CAMERA: photo without a preview");
                        } catch (RuntimeException e) {
                            Log.i(TAG, "CAMERA: photo refused");
                        }
                        camera.release();
                        System.exit(0);
                    }));
        }), 700);
    }

    private void go() {
        if (mode.equals("photo")) {
            camera.setErrorCallback((error, c) -> {
                Log.i(TAG, "CAMERA: error " + error);
                System.exit(3);
            });
            photo(90);
            return;
        }
        if (mode.equals("turned")) {
            camera.setPreviewCallbackWithBuffer(this::frame);
            for (int i = 0; i < 2; ++i) camera.addCallbackBuffer(new byte[width * height * 3 / 2]);
        } else if (!mode.equals("gl")) {
            camera.setPreviewCallback(this::frame);
        }
        camera.startPreview();
        handler.postDelayed(() -> guard(this::stop), RUN_MS);
    }

    private void frame(byte[] data, Camera c) {
        if (data.length != width * height * 3 / 2) wrongSize++;
        else if (frames == 0) order = nv21(data);
        frames++;
        if (mode.equals("turned")) c.addCallbackBuffer(data);
    }

    private void stop() throws Exception {
        boolean was = enabled();
        camera.stopPreview();
        Log.i(TAG, "CAMERA: " + mode + (again ? " again" : " first") + " frames " + frames
                + " wrong " + wrongSize + " updates " + updates + " enabled " + was + " then "
                + enabled() + " bars " + order);
        frames = updates = 0;
        if (!again) {
            again = true;
            go();
            return;
        }
        camera.autoFocus((ok, c) -> {
            Log.i(TAG, "CAMERA: focus " + ok);
            c.release();
            try {
                c.startPreview();
                Log.i(TAG, "CAMERA: started after release");
            } catch (RuntimeException e) {
                Log.i(TAG, "CAMERA: released");
            }
            System.exit(0);
        });
    }

    // The bars' order along the middle row, a letter for each run of a color.
    private String nv21(byte[] d) {
        int[] rgb = new int[width];
        int y0 = width * (height / 2), c0 = width * height + width * (height / 4);
        for (int x = 0; x < width; ++x) {
            float y = 1.164f * ((d[y0 + x] & 255) - 16);
            float v = (d[c0 + (x & ~1)] & 255) - 128, u = (d[c0 + (x & ~1) + 1] & 255) - 128;
            rgb[x] = (y + 1.6f * v > 128 ? 4 : 0) | (y - 0.8f * v - 0.39f * u > 128 ? 2 : 0)
                    | (y + 2.0f * u > 128 ? 1 : 0);
        }
        return bars(rgb, 8);
    }

    static String bars(int[] rgb, int least) {
        String names = "KBGCRMYW";
        StringBuilder out = new StringBuilder();
        for (int x = 0, run = 0; x < rgb.length; ++x) {
            run = x > 0 && rgb[x] == rgb[x - 1] ? run + 1 : 1;
            char c = names.charAt(rgb[x]);
            if (run == least && (out.length() == 0 || out.charAt(out.length() - 1) != c))
                out.append(c);
        }
        return out.toString();
    }

    // As WebRTC's SurfaceTextureHelper takes a camera's frames: a SurfaceTexture on a texture of
    // the app's own context, drawn through getTransformMatrix.
    private void gl() throws Exception {
        final int w = 320, h = 240;
        EGLDisplay dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        int[] v = new int[2];
        EGL14.eglInitialize(dpy, v, 0, v, 1);
        EGLConfig[] cfg = new EGLConfig[1];
        EGL14.eglChooseConfig(dpy, new int[] {EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8,
                EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE}, 0, cfg, 0, 1, v, 0);
        EGLContext ctx = EGL14.eglCreateContext(dpy, cfg[0], EGL14.EGL_NO_CONTEXT,
                new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        EGLSurface s = EGL14.eglCreatePbufferSurface(dpy, cfg[0],
                new int[] {EGL14.EGL_WIDTH, w, EGL14.EGL_HEIGHT, h, EGL14.EGL_NONE}, 0);
        if (!EGL14.eglMakeCurrent(dpy, s, s, ctx)) throw new Exception("no GL context");
        int[] tex = new int[1];
        GLES20.glGenTextures(1, tex, 0);
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, tex[0]);
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER,
                GLES20.GL_LINEAR);
        int prog = GLES20.glCreateProgram();
        GLES20.glAttachShader(prog, shader(GLES20.GL_VERTEX_SHADER,
                "attribute vec2 p; uniform mat4 m; varying vec2 t; void main() {"
                + " t = (m * vec4(p * 0.5 + 0.5, 0.0, 1.0)).xy; gl_Position = vec4(p, 0.0, 1.0); }"));
        GLES20.glAttachShader(prog, shader(GLES20.GL_FRAGMENT_SHADER,
                "#extension GL_OES_EGL_image_external : require\nprecision mediump float;"
                + " uniform samplerExternalOES s; varying vec2 t;"
                + " void main() { gl_FragColor = texture2D(s, t); }"));
        GLES20.glLinkProgram(prog);
        GLES20.glUseProgram(prog);
        SurfaceTexture st = texture = new SurfaceTexture(tex[0]);
        final boolean[] first = {true};
        st.setOnFrameAvailableListener(t -> guard(() -> {
            t.updateTexImage();
            updates++;
            if (!first[0]) return;
            first[0] = false;
            float[] m = new float[16];
            t.getTransformMatrix(m);
            GLES20.glViewport(0, 0, w, h);
            GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(prog, "m"), 1, false, m, 0);
            FloatBuffer quad = ByteBuffer.allocateDirect(32).order(ByteOrder.nativeOrder())
                    .asFloatBuffer();
            quad.put(new float[] {-1, -1, 1, -1, -1, 1, 1, 1}).position(0);
            int at = GLES20.glGetAttribLocation(prog, "p");
            GLES20.glVertexAttribPointer(at, 2, GLES20.GL_FLOAT, false, 0, quad);
            GLES20.glEnableVertexAttribArray(at);
            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4);
            ByteBuffer px = ByteBuffer.allocateDirect(w * 4);
            GLES20.glReadPixels(0, h / 2, w, 1, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, px);
            int[] rgb = new int[w];
            for (int x = 0; x < w; ++x)
                rgb[x] = ((px.get(4 * x) & 255) > 128 ? 4 : 0)
                        | ((px.get(4 * x + 1) & 255) > 128 ? 2 : 0)
                        | ((px.get(4 * x + 2) & 255) > 128 ? 1 : 0);
            order = bars(rgb, 4);
        }), handler);
        open(st, null, false);
    }

    private static int shader(int type, String src) throws Exception {
        int s = GLES20.glCreateShader(type);
        GLES20.glShaderSource(s, src);
        GLES20.glCompileShader(s);
        int[] ok = new int[1];
        GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0);
        if (ok[0] == 0) throw new Exception(GLES20.glGetShaderInfoLog(s));
        return s;
    }
}
