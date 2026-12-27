// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; Android SDK docs (android.hardware.camera2.CameraCharacteristics) and
// AOSP's ICameraService interface. No GPL-3.0 sources.
package org.acl.internal;

import android.graphics.ImageFormat;
import android.graphics.Rect;
import android.hardware.Camera;
import android.hardware.CameraStatus;
import android.hardware.ICamera;
import android.hardware.ICameraClient;
import android.hardware.ICameraService;
import android.hardware.ICameraServiceListener;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraMetadata;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.ICameraDeviceCallbacks;
import android.hardware.camera2.ICameraDeviceUser;
import android.hardware.camera2.ICameraInjectionCallback;
import android.hardware.camera2.ICameraInjectionSession;
import android.hardware.camera2.impl.CameraMetadataNative;
import android.hardware.camera2.params.StreamConfiguration;
import android.hardware.camera2.params.StreamConfigurationDuration;
import android.hardware.camera2.params.VendorTagDescriptor;
import android.hardware.camera2.params.VendorTagDescriptorCache;
import android.hardware.camera2.utils.CameraIdAndSessionConfiguration;
import android.hardware.camera2.utils.ConcurrentCameraIdCombination;
import android.os.IBinder;
import android.os.ServiceSpecificException;
import android.util.Log;
import android.util.Range;
import android.util.Rational;
import android.util.Size;
import android.util.SizeF;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * camera2's camera service, in the app's own process: the host's cameras (svc/camera) as
 * CameraManager lists and describes them. They are of the LEGACY level: a capture's exposure,
 * focus and white balance are the camera's own to choose, and an app is promised no more.
 */
final class CameraService extends ICameraService.Stub {
    private static final String TAG = "acl.camera2";
    private static CameraService sService;

    /** The one there is. */
    /**
     * Whether libacl_graphics_jni has CameraMetadataNative's natives. A runtime staged before they
     * were there has none, and an app told of a camera would end on asking about it.
     */
    private static boolean usable() {
        try {
            new CameraMetadataNative();
            return true;
        } catch (LinkageError e) {
            Log.w(TAG, "no camera2 cameras: libacl_graphics_jni is older than a4l");
            return false;
        }
    }

    /** Null, as on a device without a camera service, where it cannot work. */
    static synchronized CameraService get() {
        if (sService == null && usable()) sService = new CameraService();
        return sService;
    }

    private final Map<String, CameraMetadataNative> described = new HashMap<>();
    private CameraDeviceUser open;  // the last one opened. Guarded by this

    private CameraService() {}

    /**
     * What camera {@code id} can do, as Camera.Parameters flattens it, without opening it; null
     * for no such camera.
     */
    private static native String nDescribe(int id);

    @Override public CameraStatus[] addListener(ICameraServiceListener listener) {
        final CameraStatus[] all = new CameraStatus[Camera.getNumberOfCameras()];
        for (int i = 0; i < all.length; ++i) {
            all[i] = new CameraStatus();
            all[i].cameraId = Integer.toString(i);
            all[i].status = ICameraServiceListener.STATUS_PRESENT;
            all[i].unavailablePhysicalCameras = new String[0];
            all[i].clientPackage = "";
        }
        return all;
    }

    @Override public void removeListener(ICameraServiceListener listener) {}

    @Override public int getNumberOfCameras(int type) {
        return Camera.getNumberOfCameras();
    }

    @Override public synchronized CameraMetadataNative getCameraCharacteristics(
            String id, int targetSdk, boolean overrideToPortrait) {
        CameraMetadataNative d = described.get(id);
        if (d == null) {
            final int index = index(id);
            final String flat = index >= 0 ? nDescribe(index) : null;
            if (flat == null) {
                throw new ServiceSpecificException(ERROR_ILLEGAL_ARGUMENT, "No camera " + id);
            }
            d = describe(index, flat);
            described.put(id, d);
        }
        return new CameraMetadataNative(d);  // the caller's to change
    }

    @Override public android.hardware.CameraInfo getCameraInfo(int id, boolean toPortrait) {
        final Camera.CameraInfo from = new Camera.CameraInfo();
        Camera.getCameraInfo(id, from);
        final android.hardware.CameraInfo to = new android.hardware.CameraInfo();
        to.info.facing = from.facing;
        to.info.orientation = from.orientation;
        return to;
    }

    @Override public boolean supportsCameraApi(String id, int version) {
        return index(id) >= 0;
    }

    @Override public boolean isHiddenPhysicalCamera(String id) {
        return false;
    }

    // One camera at a time.
    @Override public ConcurrentCameraIdCombination[] getConcurrentCameraIds() {
        return new ConcurrentCameraIdCombination[0];
    }

    @Override public boolean isConcurrentSessionConfigurationSupported(
            CameraIdAndSessionConfiguration[] sessions, int targetSdk) {
        return false;
    }

    // There are no vendor tags.
    @Override public VendorTagDescriptor getCameraVendorTagDescriptor() {
        return null;
    }

    @Override public VendorTagDescriptorCache getCameraVendorTagCache() {
        return null;
    }

    // android.hardware.Camera opens a camera by itself (svc/camera), not through here.
    @Override public ICamera connect(ICameraClient client, int id, String pkg, int uid, int pid,
            int targetSdk, boolean toPortrait, boolean slowJpeg) {
        throw unsupported("connect");
    }

    @Override public ICameraDeviceUser connectDevice(ICameraDeviceCallbacks callbacks, String id,
            String pkg, String feature, int uid, int oomOffset, int targetSdk,
            boolean toPortrait) {
        final android.app.Application app = android.app.ActivityThread.currentApplication();
        if (app != null && app.checkSelfPermission(android.Manifest.permission.CAMERA)
                != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            throw new ServiceSpecificException(ERROR_PERMISSION_DENIED,
                    "Lacking privileges to access camera service");
        }
        final CameraMetadataNative chars = getCameraCharacteristics(id, targetSdk, toPortrait);
        final CameraDeviceUser before;
        synchronized (this) {
            before = open;
        }
        // The one just closed lets go of its camera on its own thread.
        if (before != null && before.isDisconnected()) before.awaitClosed();
        final CameraDeviceUser device = new CameraDeviceUser(index(id), chars, callbacks);
        device.open();
        synchronized (this) {
            open = device;
        }
        return device;
    }

    /** The settings {@code template}, a CameraDevice.TEMPLATE_ value, begins with. */
    static CameraMetadataNative template(CameraMetadataNative chars, int template) {
        final CameraMetadataNative m = new CameraMetadataNative();
        m.set(CaptureRequest.CONTROL_CAPTURE_INTENT, template);  // the values are the same
        m.set(CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO);
        m.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON);
        m.set(CaptureRequest.CONTROL_AE_ANTIBANDING_MODE,
                CameraMetadata.CONTROL_AE_ANTIBANDING_MODE_AUTO);
        m.set(CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, 0);
        m.set(CaptureRequest.CONTROL_AE_LOCK, false);
        m.set(CaptureRequest.CONTROL_AE_PRECAPTURE_TRIGGER,
                CameraMetadata.CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
        m.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE,
                chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)[0]);
        m.set(CaptureRequest.CONTROL_AWB_MODE, CameraMetadata.CONTROL_AWB_MODE_AUTO);
        m.set(CaptureRequest.CONTROL_AWB_LOCK, false);
        m.set(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_IDLE);
        final boolean lens = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES).length > 1;
        m.set(CaptureRequest.CONTROL_AF_MODE, !lens ? CameraMetadata.CONTROL_AF_MODE_OFF
                : template == CameraDevice.TEMPLATE_RECORD
                        || template == CameraDevice.TEMPLATE_VIDEO_SNAPSHOT
                        ? CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO
                        : CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
        m.set(CaptureRequest.CONTROL_EFFECT_MODE, CameraMetadata.CONTROL_EFFECT_MODE_OFF);
        m.set(CaptureRequest.CONTROL_SCENE_MODE, CameraMetadata.CONTROL_SCENE_MODE_DISABLED);
        m.set(CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE,
                CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF);
        m.set(CaptureRequest.FLASH_MODE, CameraMetadata.FLASH_MODE_OFF);
        m.set(CaptureRequest.STATISTICS_FACE_DETECT_MODE,
                CameraMetadata.STATISTICS_FACE_DETECT_MODE_OFF);
        m.set(CaptureRequest.SCALER_CROP_REGION,
                chars.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE));
        m.set(CaptureRequest.JPEG_ORIENTATION, 0);
        m.set(CaptureRequest.JPEG_QUALITY, (byte) 90);
        return m;
    }

    @Override public String getLegacyParameters(int id) {
        throw unsupported("getLegacyParameters");
    }

    @Override public ICameraInjectionSession injectCamera(String pkg, String from, String to,
            ICameraInjectionCallback callback) {
        throw unsupported("injectCamera");
    }

    // No flash is lit: FLASH_INFO_AVAILABLE says so.
    @Override public void setTorchMode(String id, boolean on, IBinder client) {
        throw noFlash(id);
    }

    @Override public void turnOnTorchWithStrengthLevel(String id, int level, IBinder client) {
        throw noFlash(id);
    }

    @Override public int getTorchStrengthLevel(String id) {
        throw noFlash(id);
    }

    @Override public void notifySystemEvent(int event, int[] args) {}

    @Override public void notifyDisplayConfigurationChange() {}

    @Override public void notifyDeviceStateChange(long state) {}

    private static ServiceSpecificException unsupported(String what) {
        return new ServiceSpecificException(ERROR_INVALID_OPERATION, what + ": not in a4l");
    }

    private static ServiceSpecificException noFlash(String id) {
        return new ServiceSpecificException(ERROR_ILLEGAL_ARGUMENT,
                "Camera " + id + " has no flash unit");
    }

    private static int index(String id) {
        try {
            final int i = Integer.parseInt(id);
            return i >= 0 && i < Camera.getNumberOfCameras() ? i : -1;
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    private static List<Size> sizes(String list) {
        final List<Size> out = new ArrayList<>();
        if (list != null) {
            for (String s : list.split(",")) if (!s.isEmpty()) out.add(Size.parseSize(s));
        }
        return out;
    }

    private static CameraMetadataNative describe(int index, String flat) {
        final Map<String, String> p = new HashMap<>();
        for (String item : flat.split(";")) {
            final int eq = item.indexOf('=');
            if (eq > 0) p.put(item.substring(0, eq), item.substring(eq + 1));
        }
        final Camera.CameraInfo info = new Camera.CameraInfo();
        Camera.getCameraInfo(index, info);
        final boolean lens = p.getOrDefault("focus-mode-values", "").contains("auto");

        // "(15000,30000),(30000,30000)", in thousandths, widest first.
        final List<Range<Integer>> rates = new ArrayList<>();
        for (String r : p.getOrDefault("preview-fps-range-values", "").split("\\),")) {
            final String[] lohi = r.replaceAll("[()]", "").split(",");
            if (lohi.length == 2) {
                rates.add(Range.create(Integer.parseInt(lohi[0].trim()) / 1000,
                        Integer.parseInt(lohi[1].trim()) / 1000));
            }
        }
        if (rates.isEmpty()) rates.add(Range.create(15, 30));
        int most = 1;
        for (Range<Integer> r : rates) most = Math.max(most, r.getUpper());
        final long frame = 1_000_000_000L / most;

        final List<StreamConfiguration> streams = new ArrayList<>();
        final List<StreamConfigurationDuration> frames = new ArrayList<>();
        final List<StreamConfigurationDuration> stalls = new ArrayList<>();
        final int[] live = {PRIVATE, ImageFormat.YUV_420_888};
        for (Size s : sizes(p.get("preview-size-values"))) {
            for (int format : live) {
                streams.add(new StreamConfiguration(format, s.getWidth(), s.getHeight(), false));
                frames.add(new StreamConfigurationDuration(
                        format, s.getWidth(), s.getHeight(), frame));
                stalls.add(new StreamConfigurationDuration(
                        format, s.getWidth(), s.getHeight(), 0));
            }
        }
        Size largest = new Size(640, 480);
        long area = 0;
        for (Size s : sizes(p.get("picture-size-values"))) {
            streams.add(new StreamConfiguration(BLOB, s.getWidth(), s.getHeight(), false));
            frames.add(new StreamConfigurationDuration(
                    BLOB, s.getWidth(), s.getHeight(), frame));
            // The preview stands still while the camera takes a photo.
            stalls.add(new StreamConfigurationDuration(
                    BLOB, s.getWidth(), s.getHeight(), 1_000_000_000L));
            if ((long) s.getWidth() * s.getHeight() > area) {
                largest = s;
                area = (long) s.getWidth() * s.getHeight();
            }
        }
        final Rect whole = new Rect(0, 0, largest.getWidth(), largest.getHeight());

        final CameraMetadataNative m = new CameraMetadataNative();
        m.set(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL,
                CameraMetadata.INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY);
        m.set(CameraCharacteristics.LENS_FACING, info.facing == Camera.CameraInfo.CAMERA_FACING_BACK
                ? CameraMetadata.LENS_FACING_BACK : CameraMetadata.LENS_FACING_FRONT);
        m.set(CameraCharacteristics.SENSOR_ORIENTATION, info.orientation);
        m.set(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES,
                new int[] {CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE});
        m.set(CameraCharacteristics.SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                streams.toArray(new StreamConfiguration[0]));
        m.set(CameraCharacteristics.SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                frames.toArray(new StreamConfigurationDuration[0]));
        m.set(CameraCharacteristics.SCALER_AVAILABLE_STALL_DURATIONS,
                stalls.toArray(new StreamConfigurationDuration[0]));
        m.set(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, 1f);
        m.set(CameraCharacteristics.SCALER_CROPPING_TYPE,
                CameraMetadata.SCALER_CROPPING_TYPE_CENTER_ONLY);
        m.set(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE, whole);
        m.set(CameraCharacteristics.SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, whole);
        m.set(CameraCharacteristics.SENSOR_INFO_PIXEL_ARRAY_SIZE, largest);
        // Not known: a phone's typical ones, which agree with one another on the view angle.
        m.set(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE,
                new SizeF(4.62f, 4.62f * largest.getHeight() / largest.getWidth()));
        m.set(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS, new float[] {4f});
        m.set(CameraCharacteristics.SENSOR_INFO_TIMESTAMP_SOURCE,
                CameraMetadata.SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN);
        m.set(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE, lens ? 10f : 0f);
        m.set(CameraCharacteristics.LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
                CameraMetadata.LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED);
        m.set(CameraCharacteristics.FLASH_INFO_AVAILABLE, false);
        m.set(CameraCharacteristics.CONTROL_AVAILABLE_MODES, new int[] {
                CameraMetadata.CONTROL_MODE_AUTO});
        m.set(CameraCharacteristics.CONTROL_AE_AVAILABLE_MODES, new int[] {
                CameraMetadata.CONTROL_AE_MODE_ON});
        m.set(CameraCharacteristics.CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, new int[] {
                CameraMetadata.CONTROL_AE_ANTIBANDING_MODE_AUTO});
        m.set(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, ranges(rates));
        m.set(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE, Range.create(0, 0));
        m.set(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP, new Rational(0, 1));
        m.set(CameraCharacteristics.CONTROL_AE_LOCK_AVAILABLE, false);
        m.set(CameraCharacteristics.CONTROL_AWB_LOCK_AVAILABLE, false);
        m.set(CameraCharacteristics.CONTROL_AWB_AVAILABLE_MODES, new int[] {
                CameraMetadata.CONTROL_AWB_MODE_AUTO});
        m.set(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES, lens
                ? new int[] {CameraMetadata.CONTROL_AF_MODE_OFF,
                        CameraMetadata.CONTROL_AF_MODE_AUTO,
                        CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE,
                        CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO}
                : new int[] {CameraMetadata.CONTROL_AF_MODE_OFF});
        m.set(CameraCharacteristics.CONTROL_AVAILABLE_EFFECTS, new int[] {
                CameraMetadata.CONTROL_EFFECT_MODE_OFF});
        m.set(CameraCharacteristics.CONTROL_AVAILABLE_SCENE_MODES, new int[] {
                CameraMetadata.CONTROL_SCENE_MODE_DISABLED});
        m.set(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES, new int[] {
                CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF});
        m.set(CameraCharacteristics.CONTROL_MAX_REGIONS, new int[] {0, 0, 0});
        m.set(CameraCharacteristics.STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, new int[] {
                CameraMetadata.STATISTICS_FACE_DETECT_MODE_OFF});
        m.set(CameraCharacteristics.STATISTICS_INFO_MAX_FACE_COUNT, 0);
        m.set(CameraCharacteristics.JPEG_AVAILABLE_THUMBNAIL_SIZES, new Size[] {new Size(0, 0)});
        m.set(CameraCharacteristics.REQUEST_MAX_NUM_OUTPUT_STREAMS, new int[] {0, 2, 1});
        m.set(CameraCharacteristics.REQUEST_MAX_NUM_INPUT_STREAMS, 0);
        m.set(CameraCharacteristics.REQUEST_PIPELINE_MAX_DEPTH, (byte) 6);
        m.set(CameraCharacteristics.REQUEST_PARTIAL_RESULT_COUNT, 1);
        m.set(CameraCharacteristics.SYNC_MAX_LATENCY, CameraMetadata.SYNC_MAX_LATENCY_UNKNOWN);
        return m;
    }

    private static final int PRIVATE = 0x22;  // HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED
    static final int BLOB = 0x21;     // HAL_PIXEL_FORMAT_BLOB: a JPEG

    @SuppressWarnings("unchecked")
    private static Range<Integer>[] ranges(List<Range<Integer>> l) {
        return l.toArray(new Range[0]);
    }
}
