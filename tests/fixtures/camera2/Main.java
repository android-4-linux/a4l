// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.hardware.camera2,
// android.media.ImageReader, android.view.TextureView). No GPL-3.0 sources.
//
// A camera through camera2, as a camera app takes one: a 640x480 preview on a TextureView and to
// a YUV_420_888 ImageReader, a 1280x720 JPEG of it turned by 90 degrees, the preview again, and
// the camera closed and opened once more. What it saw is logged; the images as the order of the
// test camera's color bars, W Y C G M R B K, from left to right.
package com.acl.camerapreview;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.ImageFormat;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureFailure;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.util.Size;
import android.view.Gravity;
import android.view.Surface;
import android.view.TextureView;
import android.widget.FrameLayout;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;

public class Main extends Activity {
    static final String TAG = "acl";
    static final int W = 640, H = 480;

    private final Handler handler = new Handler();
    private CameraManager manager;
    private String id;
    private CameraDevice camera;
    private CameraCaptureSession session;
    private ImageReader yuv, jpeg;
    private Surface shown;
    private final Set<Long> started = new HashSet<>();
    private final Set<Long> images = new HashSet<>();
    private int completed, focused, matched, failed, updates, ready;
    private long lastFrame = -1;
    private String order = "";
    private String photo;
    private boolean photoDone;

    interface Step { void run() throws Exception; }

    private void guard(Step s) {
        try {
            s.run();
        } catch (Throwable e) {
            Log.e(TAG, "CAMERA2: FAILED", e);
            System.exit(3);
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.rgb(0x20, 0x30, 0x40));
        setContentView(root);
        TextureView tv = new TextureView(this);
        tv.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
            public void onSurfaceTextureAvailable(SurfaceTexture st, int w, int h) {
                if (shown == null) guard(() -> begin(st));
            }
            public void onSurfaceTextureSizeChanged(SurfaceTexture st, int w, int h) {}
            public boolean onSurfaceTextureDestroyed(SurfaceTexture st) { return true; }
            public void onSurfaceTextureUpdated(SurfaceTexture st) { updates++; }
        });
        root.addView(tv, new FrameLayout.LayoutParams(W, H, Gravity.CENTER));
    }

    private void begin(SurfaceTexture st) throws Exception {
        manager = getSystemService(CameraManager.class);
        String[] ids = manager.getCameraIdList();
        id = ids[0];
        CameraCharacteristics c = manager.getCameraCharacteristics(id);
        StreamConfigurationMap map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        Log.i(TAG, "CAMERA2: cameras " + ids.length + " facing "
                + c.get(CameraCharacteristics.LENS_FACING) + " level "
                + c.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL) + " orientation "
                + c.get(CameraCharacteristics.SENSOR_ORIENTATION) + " texture "
                + has(map.getOutputSizes(SurfaceTexture.class), W, H) + " yuv "
                + has(map.getOutputSizes(ImageFormat.YUV_420_888), W, H) + " jpeg "
                + has(map.getOutputSizes(ImageFormat.JPEG), 1280, 720));
        st.setDefaultBufferSize(W, H);
        shown = new Surface(st);
        // What a camera session takes for the size of picture the texture is to be given.
        Log.i(TAG, "CAMERA2: texture asks for " + Class.forName(
                "android.hardware.camera2.utils.SurfaceUtils")
                .getMethod("getSurfaceSize", Surface.class).invoke(null, shown) + " of " + W
                + "x" + H);
        yuv = ImageReader.newInstance(W, H, ImageFormat.YUV_420_888, 2);
        yuv.setOnImageAvailableListener(r -> guard(() -> {
            try (Image i = r.acquireLatestImage()) {
                if (i == null) return;
                if (images.isEmpty()) order = i.getWidth() + "x" + i.getHeight() + " " + bars(i);
                images.add(i.getTimestamp());
            }
        }), handler);
        jpeg = ImageReader.newInstance(1280, 720, ImageFormat.JPEG, 1);
        jpeg.setOnImageAvailableListener(r -> guard(() -> photo(r)), handler);
        open();
    }

    private static boolean has(Size[] sizes, int w, int h) {
        return sizes != null && Arrays.asList(sizes).contains(new Size(w, h));
    }

    private void open() throws Exception {
        manager.openCamera(id, new CameraDevice.StateCallback() {
            public void onOpened(CameraDevice d) {
                camera = d;
                guard(() -> d.createCaptureSession(Arrays.asList(shown, yuv.getSurface(),
                        jpeg.getSurface()), configured, handler));
            }
            public void onDisconnected(CameraDevice d) {}
            public void onError(CameraDevice d, int e) {
                Log.i(TAG, "CAMERA2: error " + e);
                System.exit(3);
            }
            public void onClosed(CameraDevice d) {
                Log.i(TAG, "CAMERA2: closed");
            }
        }, handler);
    }

    private final CameraCaptureSession.StateCallback configured =
            new CameraCaptureSession.StateCallback() {
        public void onConfigured(CameraCaptureSession s) {
            session = s;
            guard(() -> preview("first"));
        }
        public void onReady(CameraCaptureSession s) { ready++; }
        public void onConfigureFailed(CameraCaptureSession s) {
            Log.i(TAG, "CAMERA2: not configured");
            System.exit(3);
        }
    };

    private void preview(String part) throws Exception {
        started.clear();
        images.clear();
        completed = matched = updates = 0;
        CaptureRequest.Builder b = camera.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
        b.addTarget(shown);
        b.addTarget(yuv.getSurface());
        b.setTag(part);
        final CaptureRequest request = b.build();
        final CameraCaptureSession.CaptureCallback seen =
                new CameraCaptureSession.CaptureCallback() {
            public void onCaptureStarted(CameraCaptureSession s, CaptureRequest r, long ts,
                    long frame) {
                started.add(ts);
                if (frame <= lastFrame) failed++;
                lastFrame = frame;
            }
            public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest r,
                    TotalCaptureResult t) {
                completed++;
                if (t.get(CaptureResult.CONTROL_AF_STATE)
                        == CaptureResult.CONTROL_AF_STATE_FOCUSED_LOCKED) focused++;
                if (r.getTag() != part || !started.contains(t.get(CaptureResult.SENSOR_TIMESTAMP)))
                    failed++;
            }
            public void onCaptureFailed(CameraCaptureSession s, CaptureRequest r,
                    CaptureFailure f) {
                failed++;
            }
        };
        session.setRepeatingRequest(request, seen, handler);
        if (part.equals("again")) {
            b.set(CaptureRequest.CONTROL_AF_TRIGGER, CaptureRequest.CONTROL_AF_TRIGGER_START);
            session.capture(b.build(), seen, handler);
        }
        handler.postDelayed(() -> guard(() -> {
            for (long ts : images) if (started.contains(ts)) matched++;
            Log.i(TAG, "CAMERA2: " + part + " completed " + completed + " images "
                    + images.size() + " matched " + matched + " updates " + updates + " failed "
                    + failed + " " + order);
            if (part.equals("first")) take();
            else end();
        }), 2500);
    }

    private void take() throws Exception {
        CaptureRequest.Builder b =
                camera.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
        b.addTarget(jpeg.getSurface());
        b.set(CaptureRequest.JPEG_ORIENTATION, 90);
        session.stopRepeating();
        session.capture(b.build(), new CameraCaptureSession.CaptureCallback() {
            public void onCaptureCompleted(CameraCaptureSession s, CaptureRequest r,
                    TotalCaptureResult t) {
                photoDone = true;
                taken();
            }
            public void onCaptureFailed(CameraCaptureSession s, CaptureRequest r,
                    CaptureFailure f) {
                Log.i(TAG, "CAMERA2: photo failed");
                System.exit(3);
            }
        }, handler);
    }

    private void photo(ImageReader r) throws Exception {
        try (Image i = r.acquireNextImage()) {
            ByteBuffer data = i.getPlanes()[0].getBuffer();
            byte[] bytes = new byte[data.remaining()];
            data.get(bytes);
            Bitmap b = BitmapFactory.decodeByteArray(bytes, 0, bytes.length);
            int[] row = new int[b.getWidth()];
            b.getPixels(row, 0, row.length, 0, b.getHeight() / 2, row.length, 1);
            for (int x = 0; x < row.length; ++x)
                row[x] = (row[x] >> 21 & 4) | (row[x] >> 14 & 2) | (row[x] >> 7 & 1);
            photo = i.getPlanes().length + " plane " + b.getWidth() + "x" + b.getHeight() + " exif "
                    + new android.media.ExifInterface(new java.io.ByteArrayInputStream(bytes))
                            .getAttributeInt("Orientation", -1) + " " + letters(row);
        }
        taken();
    }

    private void taken() {
        if (photo == null || !photoDone) return;
        Log.i(TAG, "CAMERA2: photo " + photo);
        guard(() -> preview("again"));
    }

    private void end() throws Exception {
        Log.i(TAG, "CAMERA2: ready " + (ready > 0));
        Log.i(TAG, "CAMERA2: focused " + (focused > 0));
        session.close();
        camera.close();
        try {
            session.stopRepeating();
        } catch (IllegalStateException e) {
            Log.i(TAG, "CAMERA2: session closed");
        }
        manager.openCamera(id, new CameraDevice.StateCallback() {
            public void onOpened(CameraDevice d) {
                Log.i(TAG, "CAMERA2: opened again");
                d.close();
            }
            public void onDisconnected(CameraDevice d) {}
            public void onError(CameraDevice d, int e) {
                Log.i(TAG, "CAMERA2: error on opening again " + e);
                System.exit(3);
            }
            public void onClosed(CameraDevice d) {
                Log.i(TAG, "CAMERA2: closed again");
                System.exit(0);
            }
        }, handler);
    }

    // The bars along the middle row of a YUV_420_888 image, through its planes' strides.
    private static String bars(Image i) {
        Image.Plane[] p = i.getPlanes();
        int[] rgb = new int[i.getWidth()];
        int row = i.getHeight() / 2;
        for (int x = 0; x < rgb.length; ++x) {
            float y = 1.164f * (at(p[0], x, row) - 16);
            float u = at(p[1], x / 2, row / 2) - 128, v = at(p[2], x / 2, row / 2) - 128;
            rgb[x] = (y + 1.6f * v > 128 ? 4 : 0) | (y - 0.8f * v - 0.39f * u > 128 ? 2 : 0)
                    | (y + 2.0f * u > 128 ? 1 : 0);
        }
        return letters(rgb);
    }

    private static int at(Image.Plane p, int x, int y) {
        return p.getBuffer().get(y * p.getRowStride() + x * p.getPixelStride()) & 255;
    }

    private static String letters(int[] rgb) {
        StringBuilder out = new StringBuilder();
        for (int x = 0, run = 0; x < rgb.length; ++x) {
            run = x > 0 && rgb[x] == rgb[x - 1] ? run + 1 : 1;
            char c = "KBGCRMYW".charAt(rgb[x]);
            if (run == 8 && (out.length() == 0 || out.charAt(out.length() - 1) != c))
                out.append(c);
        }
        return out.toString();
    }
}
