package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.hardware.display.DisplayManager;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.util.Range;
import android.util.Size;
import android.view.Display;
import android.view.Surface;
import java.nio.ByteBuffer;
import java.util.Collections;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Camera2 capture for camera mapping on the Android controller. No preview
 * surface is bound: frames go straight to a single ImageReader, are converted
 * to packed NV12 at the default 640x480 / ~15 fps (preferring the back camera)
 * and handed to the sink on the camera thread. All Camera2 objects live on one
 * HandlerThread; {@link #stop()} tears them down and joins that thread so no
 * frame callback can race a native session teardown.
 */
final class CameraCapture {
    private static final String TAG = "CrossDeskCamera";
    // Camera timestamps are nanoseconds; 60 ms keeps 15 fps camera output and
    // decimates faster streams to about 15 fps without queueing.
    private static final long MIN_FRAME_INTERVAL_NANOS = 60_000_000L;
    private static final int TARGET_WIDTH = 640;
    private static final int TARGET_HEIGHT = 480;
    private static final int MAX_WIDTH = 1280;
    private static final int MAX_HEIGHT = 720;

    interface Sink {
        /** Called on the camera thread with a reusable direct NV12 buffer. */
        void frame(ByteBuffer nv12, int width, int height, long capturedMicros);

        /** Called on the main thread when the camera cannot be used. */
        void failed();
    }

    private final Context context;
    private final Handler mainHandler;
    private final Sink sink;
    private final boolean preferFront;
    private final AtomicBoolean closed = new AtomicBoolean();
    private final AtomicBoolean finished = new AtomicBoolean();
    private final AtomicBoolean failureReported = new AtomicBoolean();
    private final CountDownLatch finishedLatch = new CountDownLatch(1);

    private HandlerThread thread;
    private Handler handler;
    // Everything below is touched only on the camera HandlerThread.
    private CameraManager manager;
    private CameraDevice device;
    private CameraCaptureSession session;
    private ImageReader reader;
    private String primaryId;
    private String fallbackId;
    private boolean opening;
    private boolean opened;
    private boolean triedFallback;
    private int width;
    private int height;
    private int rotation;
    private int outWidth;
    private int outHeight;
    private boolean mirror;
    private byte[] yPlane;
    private byte[] uPlane;
    private byte[] vPlane;
    private byte[] nv12;
    private ByteBuffer direct;
    private long lastSentNanos;

    CameraCapture(Context context, boolean preferFront, Sink sink) {
        this.context = context.getApplicationContext();
        this.preferFront = preferFront;
        this.sink = sink;
        this.mainHandler = new Handler(Looper.getMainLooper());
    }

    void start() {
        try {
            HandlerThread cameraThread = new HandlerThread("CrossDesk Camera");
            cameraThread.start();
            thread = cameraThread;
            handler = new Handler(cameraThread.getLooper());
        } catch (Throwable error) {
            Log.w(TAG, "Cannot create camera thread", error);
            thread = null;
            handler = null;
            reportFailure();
            return;
        }
        handler.post(this::open);
    }

    /**
     * Signals the camera thread to close the reader/session/device, then waits
     * for it to exit. Safe to call repeatedly; must not be called from the
     * camera thread itself (failure delivery is posted to the main thread).
     */
    void stop() {
        closed.set(true);
        final Handler current = handler;
        final Thread cameraThread = thread;
        if (cameraThread == null) return;
        if (current != null) current.post(this::teardown);
        if (Looper.myLooper() == (current != null ? current.getLooper() : null)) return;
        boolean interrupted = false;
        try {
            while (true) {
                try {
                    finishedLatch.await();
                    break;
                } catch (InterruptedException error) {
                    interrupted = true;
                }
            }
            while (true) {
                try {
                    cameraThread.join();
                    break;
                } catch (InterruptedException error) {
                    interrupted = true;
                }
            }
        } finally {
            if (interrupted) Thread.currentThread().interrupt();
        }
    }

    private void open() {
        if (closed.get()) {
            finish();
            return;
        }
        try {
            manager = context.getSystemService(CameraManager.class);
            if (manager == null) throw new IllegalStateException("CameraManager unavailable");
            chooseCameras();
            if (primaryId == null) throw new IllegalStateException("No camera available");
            openCamera(primaryId);
        } catch (Throwable error) {
            Log.w(TAG, "Cannot open camera", error);
            failAndFinish();
        }
    }

    private void chooseCameras() throws Throwable {
        String back = null;
        String front = null;
        for (String id : manager.getCameraIdList()) {
            CameraCharacteristics chars = manager.getCameraCharacteristics(id);
            Integer facing = chars.get(CameraCharacteristics.LENS_FACING);
            if (facing == null) continue;
            if (facing == CameraCharacteristics.LENS_FACING_BACK && back == null) back = id;
            else if (facing == CameraCharacteristics.LENS_FACING_FRONT && front == null) front = id;
        }
        primaryId = preferFront ? (front != null ? front : back) : (back != null ? back : front);
        fallbackId = preferFront ? (front != null ? back : null) : (back != null ? front : null);
        if (fallbackId != null && fallbackId.equals(primaryId)) fallbackId = null;
    }

    private void openCamera(String id) throws Throwable {
        opening = true;
        manager.openCamera(id, deviceCallback, handler);
    }

    private final CameraDevice.StateCallback deviceCallback = new CameraDevice.StateCallback() {
        @Override public void onOpened(CameraDevice camera) {
            opening = false;
            if (closed.get() || finished.get()) {
                closeQuietly(camera);
                finish();
                return;
            }
            device = camera;
            opened = true;
            try {
                startSession(camera);
            } catch (Throwable error) {
                Log.w(TAG, "Cannot start camera session", error);
                failAndFinish();
            }
        }

        @Override public void onDisconnected(CameraDevice camera) {
            opening = false;
            if (device == camera) device = null;
            closeQuietly(camera);
            if (closed.get() || finished.get()) {
                finish();
                return;
            }
            failAndFinish();
        }

        @Override public void onError(CameraDevice camera, int error) {
            opening = false;
            if (device == camera) device = null;
            closeQuietly(camera);
            if (closed.get() || finished.get()) {
                finish();
                return;
            }
            if (!opened && fallbackId != null && !triedFallback) {
                triedFallback = true;
                try {
                    openCamera(fallbackId);
                    return;
                } catch (Throwable failure) {
                    Log.w(TAG, "Cannot open fallback camera", failure);
                }
            }
            Log.w(TAG, "Camera device error " + error);
            failAndFinish();
        }
    };

    @SuppressWarnings("deprecation")
    private void startSession(CameraDevice camera) throws Throwable {
        CameraCharacteristics chars = manager.getCameraCharacteristics(camera.getId());
        Integer facing = chars.get(CameraCharacteristics.LENS_FACING);
        final boolean front = facing != null && facing == CameraCharacteristics.LENS_FACING_FRONT;
        Integer sensor = chars.get(CameraCharacteristics.SENSOR_ORIENTATION);
        rotation = Nv12Converter.rotationFor(sensor != null ? sensor : 90, displayDegrees(), front);
        mirror = front;
        int[] size = chooseSize(chars);
        width = size[0];
        height = size[1];
        outWidth = Nv12Converter.rotatedWidth(width, height, rotation);
        outHeight = Nv12Converter.rotatedHeight(width, height, rotation);
        nv12 = new byte[width * height * 3 / 2];
        direct = ByteBuffer.allocateDirect(nv12.length);
        reader = ImageReader.newInstance(width, height, ImageFormat.YUV_420_888, 2);
        reader.setOnImageAvailableListener(this::onImageAvailable, handler);
        CameraCaptureSession.StateCallback callback = new CameraCaptureSession.StateCallback() {
            @Override public void onConfigured(CameraCaptureSession configured) {
                if (closed.get() || finished.get()) {
                    closeQuietly(configured);
                    finish();
                    return;
                }
                session = configured;
                try {
                    startRepeating(camera, configured, chars);
                } catch (Throwable error) {
                    Log.w(TAG, "Cannot start camera capture", error);
                    failAndFinish();
                }
            }

            @Override public void onConfigureFailed(CameraCaptureSession failed) {
                closeQuietly(failed);
                if (closed.get() || finished.get()) {
                    finish();
                    return;
                }
                Log.w(TAG, "Camera session configuration failed");
                failAndFinish();
            }
        };
        camera.createCaptureSession(Collections.singletonList(reader.getSurface()), callback, handler);
    }

    private void startRepeating(CameraDevice camera, CameraCaptureSession configured,
                                CameraCharacteristics chars) throws Throwable {
        CaptureRequest.Builder builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
        builder.addTarget(reader.getSurface());
        builder.set(CaptureRequest.CONTROL_AE_MODE, CaptureRequest.CONTROL_AE_MODE_ON);
        builder.set(CaptureRequest.FLASH_MODE, CaptureRequest.FLASH_MODE_OFF);
        int[] afModes = chars.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES);
        if (afModes != null) {
            boolean video = false;
            boolean picture = false;
            for (int mode : afModes) {
                if (mode == CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO) video = true;
                else if (mode == CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE) picture = true;
            }
            if (video) builder.set(CaptureRequest.CONTROL_AF_MODE,
                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO);
            else if (picture) builder.set(CaptureRequest.CONTROL_AF_MODE,
                    CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_PICTURE);
        }
        Range<Integer> fps = chooseFpsRange(chars);
        if (fps != null) builder.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, fps);
        configured.setRepeatingRequest(builder.build(), null, handler);
    }

    /** Picks a supported target range closest to a 15 fps target. */
    private static Range<Integer> chooseFpsRange(CameraCharacteristics chars) {
        Range<Integer>[] ranges =
                chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES);
        if (ranges == null) return null;
        Range<Integer> best = null;
        long bestScore = Long.MAX_VALUE;
        for (Range<Integer> range : ranges) {
            if (range == null || range.getLower() == null || range.getUpper() == null) continue;
            int low = range.getLower();
            int high = range.getUpper();
            if (low <= 0 || high < low) continue;
            long score;
            if (low == 15 && high == 15) score = 0;
            else if (low <= 15 && high >= 15) score = 1 + (high - 15);
            else if (high <= 15) score = 100L + (15 - high) * 2L + (15 - low);
            else score = 1000L + (low - 15) * 10L + (high - 15);
            if (score < bestScore) {
                bestScore = score;
                best = range;
            }
        }
        return best;
    }

    /**
     * Default 640x480 (then 1280x720) when the camera advertises it; otherwise
     * the closest even mode up to 1280x720 favoring the 4:3 / 16:9 shapes.
     */
    private static int[] chooseSize(CameraCharacteristics chars) {
        StreamConfigurationMap map =
                chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
        Size[] sizes = map == null ? null : map.getOutputSizes(ImageFormat.YUV_420_888);
        Size best = null;
        long bestScore = Long.MAX_VALUE;
        boolean has640 = false;
        boolean has720 = false;
        if (sizes != null) {
            for (Size size : sizes) {
                if (size == null) continue;
                int w = size.getWidth();
                int h = size.getHeight();
                if (w <= 0 || h <= 0 || (w & 1) != 0 || (h & 1) != 0) continue;
                if (w == TARGET_WIDTH && h == TARGET_HEIGHT) has640 = true;
                if (w == 1280 && h == 720) has720 = true;
                if (w > MAX_WIDTH || h > MAX_HEIGHT) continue;
                long area = (long) w * h;
                long target = (long) TARGET_WIDTH * TARGET_HEIGHT;
                long score = Math.abs(area - target) / 8;
                if (w < TARGET_WIDTH || h < TARGET_HEIGHT) score += 4_000_000L;
                if (area > target) score += (area - target) / 4;
                score += Math.abs((long) w * 3 - (long) h * 4)
                        + Math.abs((long) w * 9 - (long) h * 16);
                if (score < bestScore) {
                    bestScore = score;
                    best = size;
                }
            }
        }
        if (has640) return new int[]{TARGET_WIDTH, TARGET_HEIGHT};
        if (has720) return new int[]{1280, 720};
        if (best != null) return new int[]{best.getWidth(), best.getHeight()};
        return new int[]{TARGET_WIDTH, TARGET_HEIGHT};
    }

    @SuppressWarnings("deprecation")
    private int displayDegrees() {
        try {
            DisplayManager displays = context.getSystemService(DisplayManager.class);
            Display display = displays == null ? null : displays.getDisplay(Display.DEFAULT_DISPLAY);
            if (display == null) return 0;
            switch (display.getRotation()) {
                case Surface.ROTATION_90: return 90;
                case Surface.ROTATION_180: return 180;
                case Surface.ROTATION_270: return 270;
                default: return 0;
            }
        } catch (Throwable ignored) {
            return 0;
        }
    }

    private void onImageAvailable(ImageReader source) {
        if (closed.get() || finished.get()) return;
        Image image = null;
        try {
            image = source.acquireLatestImage();
            if (image == null) return;
            final long timestamp = image.getTimestamp();
            final long now = timestamp > 0 ? timestamp : SystemClock.elapsedRealtimeNanos();
            if (lastSentNanos != 0 && now - lastSentNanos < MIN_FRAME_INTERVAL_NANOS) return;
            Image.Plane[] planes = image.getPlanes();
            if (planes == null || planes.length < 3) return;
            yPlane = readPlane(planes[0], yPlane);
            uPlane = readPlane(planes[1], uPlane);
            vPlane = readPlane(planes[2], vPlane);
            if (yPlane == null || uPlane == null || vPlane == null) return;
            if (!Nv12Converter.convert(yPlane, planes[0].getRowStride(), planes[0].getPixelStride(),
                    uPlane, planes[1].getRowStride(), planes[1].getPixelStride(),
                    vPlane, planes[2].getRowStride(), planes[2].getPixelStride(),
                    width, height, rotation, mirror, nv12)) return;
            final ByteBuffer target = direct;
            if (target == null) return;
            target.clear();
            target.put(nv12, 0, nv12.length);
            target.rewind();
            lastSentNanos = now;
            if (closed.get()) return;
            sink.frame(target, outWidth, outHeight, now / 1000);
        } catch (Throwable error) {
            Log.w(TAG, "Dropped camera frame", error);
        } finally {
            if (image != null) {
                try {
                    image.close();
                } catch (Throwable ignored) { }
            }
        }
    }

    private static byte[] readPlane(Image.Plane plane, byte[] target) {
        ByteBuffer buffer = plane.getBuffer();
        buffer.rewind();
        final int size = buffer.remaining();
        if (size <= 0) return null;
        if (target == null || target.length != size) target = new byte[size];
        buffer.get(target, 0, size);
        return target;
    }

    /** Runs on the camera thread from stop(); waits for an in-flight open. */
    private void teardown() {
        if (finished.get()) return;
        if (opening && device == null) {
            // Camera2 is still opening the device. onOpened/onError will see
            // |closed|, release the device and finish on this thread.
            return;
        }
        finish();
    }

    private void failAndFinish() {
        reportFailure();
        finish();
    }

    private void reportFailure() {
        if (!failureReported.compareAndSet(false, true)) return;
        if (closed.get()) return;
        mainHandler.post(() -> {
            if (!closed.get()) sink.failed();
        });
    }

    private void finish() {
        if (!finished.compareAndSet(false, true)) return;
        opening = false;
        closeQuietly(reader);
        reader = null;
        closeQuietly(session);
        session = null;
        closeQuietly(device);
        device = null;
        nv12 = null;
        direct = null;
        yPlane = null;
        uPlane = null;
        vPlane = null;
        Looper looper = Looper.myLooper();
        if (looper != null) looper.quitSafely();
        finishedLatch.countDown();
    }

    private static void closeQuietly(ImageReader value) {
        if (value == null) return;
        try {
            value.close();
        } catch (Throwable ignored) { }
    }

    private static void closeQuietly(CameraCaptureSession value) {
        if (value == null) return;
        try {
            value.close();
        } catch (Throwable ignored) { }
    }

    private static void closeQuietly(CameraDevice value) {
        if (value == null) return;
        try {
            value.close();
        } catch (Throwable ignored) { }
    }
}
