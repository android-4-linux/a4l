// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; Android SDK docs (android.hardware.camera2) and AOSP's
// ICameraDeviceUser and ICameraDeviceCallbacks interfaces. No GPL-3.0 sources.
package org.acl.internal;

import android.graphics.ImageFormat;
import android.hardware.Camera;
import android.hardware.ICameraService;
import android.hardware.camera2.CameraMetadata;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.ICameraDeviceCallbacks;
import android.hardware.camera2.ICameraDeviceUser;
import android.hardware.camera2.ICameraOfflineSession;
import android.hardware.camera2.impl.CameraMetadataNative;
import android.hardware.camera2.impl.CaptureResultExtras;
import android.hardware.camera2.impl.PhysicalCaptureResultInfo;
import android.hardware.camera2.params.OutputConfiguration;
import android.hardware.camera2.params.SessionConfiguration;
import android.hardware.camera2.utils.SubmitInfo;
import android.hardware.camera2.utils.SurfaceUtils;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.RemoteException;
import android.os.ServiceSpecificException;
import android.util.Log;
import android.util.Range;
import android.util.Size;
import android.view.Surface;

import java.util.ArrayDeque;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.FutureTask;

/**
 * A camera an app has open through camera2, over android.hardware.Camera (svc/camera): one live
 * picture, which is the app's preview and its YUV_420_888 images, and photos for its JPEG ones.
 * Each picture is one capture: the next the app has asked for, else the repeating one.
 *
 * <p>CameraDeviceImpl calls in with its own lock held, and takes that lock in the callbacks. So
 * nothing here waits for the camera in a call, or calls back with {@code lock} held. The camera
 * is worked from one thread, {@code handler}'s.
 */
final class CameraDeviceUser extends ICameraDeviceUser.Stub {
    private static final String TAG = "acl.camera2";
    /** How long the camera runs on with nothing asked of it: starting it again takes longer. */
    private static final int LINGER_MS = 500;

    private static final class Capture {
        final CaptureRequest request;
        final int id;
        final int index;  // in its burst
        long frame;

        Capture(CaptureRequest request, int id, int index) {
            this.request = request;
            this.id = id;
            this.index = index;
        }
    }

    private final int index;
    private final CameraMetadataNative characteristics;
    private final ICameraDeviceCallbacks callbacks;
    private final HandlerThread thread;
    private final Handler handler;
    private final Object lock = new Object();

    // Guarded by lock.
    private final Map<Integer, Surface> streams = new TreeMap<>();
    private final ArrayDeque<Capture> captures = new ArrayDeque<>();
    private CaptureRequest[] repeating;
    private int repeatingId;
    private int repeatingNext;
    private long lastRepeatingFrame = NO_IN_FLIGHT_REPEATING_FRAMES;
    private long nextFrame;
    private int nextRequest = 1;
    private int nextStream;
    private Capture photo;  // being taken
    private boolean closed;
    private boolean busy;   // onDeviceIdle is owed
    private int afState = CaptureResult.CONTROL_AF_STATE_INACTIVE;
    private Surface yuv;

    // The handler thread's.
    private Camera camera;
    private boolean running;
    private String wantedFocus;

    /** Has onFrame called for each picture of {@code c}'s previews, on their own thread. */
    private static native void nWatch(Camera c, CameraDeviceUser to, Surface yuv);
    /** An image of {@code jpeg} for the ImageReader {@code to} is of. */
    private static native void nGiveJpeg(Surface to, byte[] jpeg, int w, int h, long timestamp);

    CameraDeviceUser(int index, CameraMetadataNative characteristics,
            ICameraDeviceCallbacks callbacks) {
        this.index = index;
        this.characteristics = characteristics;
        this.callbacks = callbacks;
        thread = new HandlerThread("a4l-camera2");
        thread.start();
        handler = new Handler(thread.getLooper());
    }

    /** Opens the camera; not to be called with CameraDeviceImpl's lock held. */
    void open() {
        final FutureTask<Camera> task = new FutureTask<>(() -> Camera.open(index));
        handler.post(task);
        try {
            camera = task.get();
        } catch (Exception e) {
            thread.quitSafely();
            throw new ServiceSpecificException(ICameraService.ERROR_CAMERA_IN_USE,
                    "Camera " + index + " cannot be opened: " + e.getCause());
        }
        handler.post(() -> camera.setErrorCallback((error, c) -> {
            Log.w(TAG, "camera " + index + ": error " + error);
            final Capture p;
            synchronized (lock) {
                p = photo;
                photo = null;
            }
            running = false;
            // One photo that failed is that capture's error, and the camera goes on.
            fail(p != null ? ICameraDeviceCallbacks.ERROR_CAMERA_REQUEST
                    : ICameraDeviceCallbacks.ERROR_CAMERA_DEVICE, p);
            if (p != null) update();
        }));
    }

    /** Waits until a camera that disconnect() was called on is another's to open. */
    void awaitClosed() {
        try {
            thread.join(3000);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    boolean isDisconnected() {
        synchronized (lock) {
            return closed;
        }
    }

    @Override public void disconnect() {
        synchronized (lock) {
            if (closed) return;
            closed = true;
            repeating = null;
            captures.clear();
        }
        handler.post(() -> {
            handler.removeCallbacksAndMessages(null);
            if (camera != null) camera.release();
            camera = null;
            running = false;
            thread.quitSafely();
        });
    }

    // The outputs.

    @Override public void beginConfigure() {}

    @Override public int createStream(OutputConfiguration output) {
        final Surface s = output.getSurface();
        if (s == null) {
            throw new ServiceSpecificException(ICameraService.ERROR_ILLEGAL_ARGUMENT,
                    "a4l has no deferred outputs");
        }
        synchronized (lock) {
            streams.put(nextStream, s);
            return nextStream++;
        }
    }

    @Override public void deleteStream(int id) {
        synchronized (lock) {
            streams.remove(id);
        }
    }

    @Override public int[] endConfigure(int mode, CameraMetadataNative params, long start) {
        handler.post(this::stop);  // the next capture starts it with these outputs
        return new int[0];
    }

    @Override public boolean isSessionConfigurationSupported(SessionConfiguration config) {
        int live = 0;
        int still = 0;
        for (OutputConfiguration o : config.getOutputConfigurations()) {
            if (o.getSurface() == null) return false;
            if (isJpeg(o.getSurface())) ++still;
            else ++live;
        }
        return live <= 2 && still <= 1;
    }

    private static boolean isJpeg(Surface s) {
        return SurfaceUtils.getSurfaceFormat(s) == CameraService.BLOB;
    }

    private static boolean isYuv(Surface s) {
        return SurfaceUtils.getSurfaceFormat(s) == ImageFormat.YUV_420_888;
    }

    // The captures.

    @Override public CameraMetadataNative createDefaultRequest(int template) {
        return CameraService.template(characteristics, template);
    }

    @Override public CameraMetadataNative getCameraInfo() {
        return new CameraMetadataNative(characteristics);
    }

    @Override public SubmitInfo submitRequest(CaptureRequest request, boolean streaming) {
        return submitRequestList(new CaptureRequest[] {request}, streaming);
    }

    @Override public SubmitInfo submitRequestList(CaptureRequest[] list, boolean streaming) {
        final SubmitInfo info;
        synchronized (lock) {
            if (closed) {
                throw new ServiceSpecificException(ICameraService.ERROR_DISCONNECTED, "closed");
            }
            final int id = nextRequest++;
            // CameraDeviceImpl puts its own request back as it was once this has returned.
            final CaptureRequest[] own = new CaptureRequest[list.length];
            for (int i = 0; i < list.length; ++i) own[i] = list[i];
            if (streaming) {
                info = new SubmitInfo(id, lastRepeatingFrame);
                repeating = own;
                repeatingId = id;
                repeatingNext = 0;
                lastRepeatingFrame = NO_IN_FLIGHT_REPEATING_FRAMES;
            } else {
                for (int i = 0; i < own.length; ++i) captures.add(new Capture(own[i], id, i));
                // Pictures are numbered as they are taken, and these are the next.
                info = new SubmitInfo(id, nextFrame + captures.size() - 1);
            }
            busy = true;
        }
        handler.post(this::update);
        // Once for each request, and here: its picture may be taken before update() sees it.
        for (CaptureRequest r : list) {
            final Integer trigger = r.get(CaptureRequest.CONTROL_AF_TRIGGER);
            if (trigger != null && trigger != CameraMetadata.CONTROL_AF_TRIGGER_IDLE) {
                handler.post(() -> triggerFocus(trigger));
            }
        }
        return info;
    }

    @Override public long cancelRequest(int id) {
        final long last;
        synchronized (lock) {
            if (repeating == null || repeatingId != id) return NO_IN_FLIGHT_REPEATING_FRAMES;
            last = lastRepeatingFrame;
            repeating = null;
            lastRepeatingFrame = NO_IN_FLIGHT_REPEATING_FRAMES;
        }
        handler.post(this::update);
        return last;
    }

    @Override public long flush() {
        final ArrayDeque<Capture> dropped;
        final long last;
        synchronized (lock) {
            dropped = new ArrayDeque<>(captures);
            captures.clear();
            for (Capture c : dropped) c.frame = nextFrame++;
            last = repeating != null ? lastRepeatingFrame : NO_IN_FLIGHT_REPEATING_FRAMES;
            repeating = null;
            lastRepeatingFrame = NO_IN_FLIGHT_REPEATING_FRAMES;
        }
        handler.post(() -> {
            for (Capture c : dropped) fail(ICameraDeviceCallbacks.ERROR_CAMERA_REQUEST, c);
            update();
        });
        return last;
    }

    @Override public void waitUntilIdle() {
        synchronized (lock) {
            if (repeating != null) {
                throw new ServiceSpecificException(ICameraService.ERROR_INVALID_OPERATION,
                        "a repeating request is active");
            }
        }
    }

    /**
     * A picture, taken at {@code timestamp}, on the preview's thread: whose capture it is, and
     * whether that one wants its bytes.
     */
    private boolean onFrame(long timestamp) {
        final Capture c;
        final boolean bytes;
        synchronized (lock) {
            if (closed || photo != null) return false;
            if (!captures.isEmpty()) {
                c = captures.poll();
            } else if (repeating != null) {
                c = new Capture(repeating[repeatingNext], repeatingId, repeatingNext);
                repeatingNext = (repeatingNext + 1) % repeating.length;
                lastRepeatingFrame = nextFrame;
            } else {
                return false;
            }
            c.frame = nextFrame++;
            if (jpegOf(c.request) != null) {
                photo = c;
                handler.post(() -> takePhoto(c));
                return false;
            }
            bytes = yuv != null && c.request.containsTarget(yuv);
        }
        started(c, timestamp);
        finished(c, timestamp);
        final boolean idle;
        synchronized (lock) {
            idle = repeating == null && captures.isEmpty();
        }
        if (idle) handler.post(this::update);
        return bytes;
    }

    private static Surface jpegOf(CaptureRequest r) {
        for (Surface s : r.getTargets()) if (isJpeg(s)) return s;
        return null;
    }

    private void started(Capture c, long timestamp) {
        try {
            callbacks.onCaptureStarted(extras(c), timestamp);
        } catch (RemoteException e) {
            throw new AssertionError(e);  // it is in this process
        }
    }

    private void finished(Capture c, long timestamp) {
        final CameraMetadataNative m = c.request.getNativeCopy();
        m.set(CaptureResult.SENSOR_TIMESTAMP, timestamp);
        m.set(CaptureResult.CONTROL_AE_STATE, CaptureResult.CONTROL_AE_STATE_CONVERGED);
        m.set(CaptureResult.CONTROL_AWB_STATE, CaptureResult.CONTROL_AWB_STATE_CONVERGED);
        m.set(CaptureResult.FLASH_STATE, CaptureResult.FLASH_STATE_UNAVAILABLE);
        m.set(CaptureResult.LENS_STATE, CaptureResult.LENS_STATE_STATIONARY);
        m.set(CaptureResult.REQUEST_PIPELINE_DEPTH, (byte) 1);
        synchronized (lock) {
            m.set(CaptureResult.CONTROL_AF_STATE, afState);
        }
        try {
            callbacks.onResultReceived(m, extras(c), new PhysicalCaptureResultInfo[0]);
        } catch (RemoteException e) {
            throw new AssertionError(e);
        }
    }

    private void fail(int error, Capture c) {
        try {
            callbacks.onDeviceError(error, c != null ? extras(c)
                    : new CaptureResultExtras(-1, 0, 0, 0, -1, 1, -1, null, -1, -1, -1, false, 0));
        } catch (RemoteException e) {
            throw new AssertionError(e);
        }
    }

    // Each picture is done with before the next: all before it are complete.
    private static CaptureResultExtras extras(Capture c) {
        return new CaptureResultExtras(c.id, c.index, 0, 0, c.frame, 1, -1, null, c.frame - 1,
                -1, -1, false, 0);
    }

    // The camera. On the handler's thread, all of it.

    private final Runnable rest = () -> {
        synchronized (lock) {
            if (repeating != null || !captures.isEmpty() || photo != null) return;
        }
        stop();
    };

    private void stop() {
        if (camera == null || !running) return;
        camera.stopPreview();
        running = false;
    }

    /** Has the camera do what is asked now. */
    private void update() {
        if (camera == null) return;
        final CaptureRequest now;
        final boolean idle;
        synchronized (lock) {
            if (closed || photo != null) return;
            now = !captures.isEmpty() ? captures.peek().request
                    : repeating != null ? repeating[0] : null;
            idle = now == null && busy;
            if (idle) busy = false;
        }
        handler.removeCallbacks(rest);
        if (now == null) {
            handler.postDelayed(rest, LINGER_MS);
            if (idle) {
                try {
                    callbacks.onDeviceIdle();
                } catch (RemoteException e) {
                    throw new AssertionError(e);
                }
            }
            return;
        }
        try {
            if (!running) start(now);
            // A photo is taken with the focus there is: its template asks for continuous focus,
            // whatever the preview has, and a search begun now would move the lens under it.
            if (jpegOf(now) == null) focus(now);
        } catch (RuntimeException | java.io.IOException e) {
            Log.w(TAG, "camera " + index + " does not start", e);
            running = false;
            fail(ICameraDeviceCallbacks.ERROR_CAMERA_DEVICE, null);
        }
    }

    private void start(CaptureRequest now) throws java.io.IOException {
        Surface shown = null;
        Surface read = null;
        Surface jpeg = null;
        synchronized (lock) {
            for (Surface s : streams.values()) {
                if (isJpeg(s)) jpeg = s;
                else if (isYuv(s)) read = s;
                else if (shown == null) shown = s;
            }
            yuv = read;
        }
        final Camera.Parameters p = camera.getParameters();
        // The app's images have their reader's size. What is shown is scaled to fit.
        final Size size = read != null ? SurfaceUtils.getSurfaceSize(read)
                : shown != null ? near(p.getSupportedPreviewSizes(),
                        SurfaceUtils.getSurfaceSize(shown)) : null;
        if (size != null) p.setPreviewSize(size.getWidth(), size.getHeight());
        if (jpeg != null) {
            final Size photo = SurfaceUtils.getSurfaceSize(jpeg);
            p.setPictureSize(photo.getWidth(), photo.getHeight());
        }
        final Range<Integer> rate = now.get(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE);
        if (rate != null) p.setPreviewFpsRange(rate.getLower() * 1000, rate.getUpper() * 1000);
        camera.setParameters(p);
        nWatch(camera, this, read);
        // A camera2 app is given a preview that is upright on the device held as it is made to
        // be, a front camera's as in a mirror; it turns it no further.
        final Camera.CameraInfo info = new Camera.CameraInfo();
        Camera.getCameraInfo(index, info);
        camera.setDisplayOrientation(info.facing == Camera.CameraInfo.CAMERA_FACING_FRONT
                ? (360 - info.orientation) % 360 : info.orientation);
        camera.setPreviewSurface(shown);
        camera.startPreview();
        running = true;
    }

    /** The camera's size nearest {@code want} in area, of the same shape if it has one. */
    private static Size near(List<Camera.Size> have, Size want) {
        Size best = null;
        double least = Double.MAX_VALUE;
        final double area = (double) want.getWidth() * want.getHeight();
        final double shape = (double) want.getWidth() / want.getHeight();
        for (Camera.Size s : have) {
            final double a = (double) s.width * s.height;
            double off = Math.abs(Math.log(a / area));
            if (Math.abs((double) s.width / s.height - shape) > 0.02) off += 10;
            if (off < least) {
                least = off;
                best = new Size(s.width, s.height);
            }
        }
        return best;
    }

    private void focus(CaptureRequest now) {
        final Integer mode = now.get(CaptureRequest.CONTROL_AF_MODE);
        final String want = mode == null ? null
                : mode == CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE
                        ? Camera.Parameters.FOCUS_MODE_CONTINUOUS_PICTURE
                : mode == CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO
                        ? Camera.Parameters.FOCUS_MODE_CONTINUOUS_VIDEO
                : mode == CameraMetadata.CONTROL_AF_MODE_AUTO
                        ? Camera.Parameters.FOCUS_MODE_AUTO : null;
        if (want != null && !want.equals(wantedFocus)) {
            final Camera.Parameters p = camera.getParameters();
            final List<String> modes = p.getSupportedFocusModes();
            if (modes == null || !modes.contains(want)) return;
            wantedFocus = want;
            p.setFocusMode(want);
            camera.setParameters(p);
            setAfState(CaptureResult.CONTROL_AF_STATE_INACTIVE);
            camera.setAutoFocusMoveCallback(want.startsWith("continuous") ? (moving, c) ->
                    setAfState(moving ? CaptureResult.CONTROL_AF_STATE_PASSIVE_SCAN
                            : CaptureResult.CONTROL_AF_STATE_PASSIVE_FOCUSED) : null);
        }
    }

    private void triggerFocus(int trigger) {
        if (camera == null || !running) return;
        if (trigger == CameraMetadata.CONTROL_AF_TRIGGER_START) {
            setAfState(CaptureResult.CONTROL_AF_STATE_ACTIVE_SCAN);
            camera.autoFocus((ok, c) -> setAfState(ok
                    ? CaptureResult.CONTROL_AF_STATE_FOCUSED_LOCKED
                    : CaptureResult.CONTROL_AF_STATE_NOT_FOCUSED_LOCKED));
        } else if (trigger == CameraMetadata.CONTROL_AF_TRIGGER_CANCEL) {
            camera.cancelAutoFocus();
            setAfState(CaptureResult.CONTROL_AF_STATE_INACTIVE);
        }
    }

    private void setAfState(int state) {
        synchronized (lock) {
            afState = state;
        }
    }

    private void takePhoto(Capture c) {
        if (camera == null) return;
        final Surface to = jpegOf(c.request);
        final long[] at = {System.nanoTime()};
        try {
            final Camera.Parameters p = camera.getParameters();
            final Integer turn = c.request.get(CaptureRequest.JPEG_ORIENTATION);
            p.setRotation(turn != null ? ((turn % 360) + 360) % 360 : 0);
            final Byte quality = c.request.get(CaptureRequest.JPEG_QUALITY);
            if (quality != null && quality > 0) p.setJpegQuality(quality);
            camera.setParameters(p);
            running = false;  // takePicture stops the preview
            camera.takePicture(() -> {
                at[0] = System.nanoTime();
                started(c, at[0]);
            }, null, (jpeg, cam) -> {
                final Size size = SurfaceUtils.getSurfaceSize(to);
                nGiveJpeg(to, jpeg, size.getWidth(), size.getHeight(), at[0]);
                finished(c, at[0]);
                synchronized (lock) {
                    photo = null;
                }
                update();
            });
        } catch (RuntimeException e) {
            Log.w(TAG, "camera " + index + ": no photo", e);
            synchronized (lock) {
                photo = null;
            }
            fail(ICameraDeviceCallbacks.ERROR_CAMERA_REQUEST, c);
            update();
        }
    }

    // What a camera of the LEGACY level need not have.

    @Override public int createInputStream(int w, int h, int format, boolean multi) {
        throw unsupported("reprocessing");
    }

    @Override public Surface getInputSurface() {
        throw unsupported("reprocessing");
    }

    @Override public void updateOutputConfiguration(int id, OutputConfiguration output) {
        throw unsupported("updateOutputConfiguration");
    }

    @Override public void finalizeOutputConfigurations(int id, OutputConfiguration output) {
        throw unsupported("deferred outputs");
    }

    @Override public ICameraOfflineSession switchToOffline(ICameraDeviceCallbacks to, int[] ids) {
        throw unsupported("offline sessions");
    }

    // Buffers are there from the start.
    @Override public void prepare(int id) {
        prepared(id);
    }

    @Override public void prepare2(int most, int id) {
        prepared(id);
    }

    private void prepared(int id) {
        handler.post(() -> {
            try {
                callbacks.onPrepared(id);
            } catch (RemoteException e) {
                throw new AssertionError(e);
            }
        });
    }

    @Override public void tearDown(int id) {}

    @Override public void setCameraAudioRestriction(int mode) {}

    @Override public int getGlobalAudioRestriction() {
        return 0;
    }

    private static ServiceSpecificException unsupported(String what) {
        return new ServiceSpecificException(ICameraService.ERROR_INVALID_OPERATION,
                "a4l has no " + what);
    }
}
