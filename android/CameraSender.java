package io.trilink.usb;

import android.annotation.SuppressLint;
import android.content.Context;
import android.hardware.SensorManager;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.OutputConfiguration;
import android.hardware.camera2.params.SessionConfiguration;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.hardware.display.DisplayManager;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Range;
import android.util.Size;
import android.view.Display;
import android.view.OrientationEventListener;
import android.view.Surface;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.function.Consumer;
import org.json.JSONArray;
import org.json.JSONObject;

/** One camera-to-encoder surface. Only the worker owns capture and codec state. */
final class CameraSender implements AutoCloseable {
    private static final String AVC = MediaFormat.MIMETYPE_VIDEO_AVC;

    private static final class Encoder {
        final String name;
        final MediaCodecInfo.VideoCapabilities caps;
        final boolean surface;

        Encoder(MediaCodecInfo info) {
            name = info.getName();
            MediaCodecInfo.CodecCapabilities avc = info.getCapabilitiesForType(AVC);
            caps = avc.getVideoCapabilities();
            boolean found = false;
            for (int color : avc.colorFormats)
                if (color == MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface) found = true;
            surface = found;
        }

        int rate(Size size, int limit) {
            if (!surface || limit <= 0) return 0;
            int w = size.getWidth(), h = size.getHeight();
            try {
                if (!caps.isSizeSupported(w,h)) return 0;
                int fps = Math.min(limit, caps.getSupportedFrameRatesFor(w,h).getUpper().intValue());
                return fps > 0 && caps.areSizeAndRateSupported(w,h,fps) ? fps : 0;
            } catch (RuntimeException ignored) { return 0; }
        }
    }

    private static List<Encoder> encoders() {
        List<Encoder> result = new ArrayList<>();
        for (MediaCodecInfo info : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
            try {
                if (!info.isEncoder() || !Arrays.asList(info.getSupportedTypes()).contains(AVC)) continue;
                String name = info.getName().toLowerCase(Locale.ROOT);
                if (Build.VERSION.SDK_INT >= 29 ? !info.isHardwareAccelerated()
                        : name.startsWith("omx.google.") || name.startsWith("c2.android.")) continue;
                Encoder encoder = new Encoder(info);
                if (encoder.caps != null) result.add(encoder);
            } catch (RuntimeException ignored) {} // Skip malformed vendor codec entries.
        }
        return result;
    }

    private static int cameraRate(CameraCharacteristics info, StreamConfigurationMap map, Size size) {
        int fps = 0;
        Range<Integer>[] rates = info.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES);
        if (rates != null) for (Range<Integer> range : rates) fps = Math.max(fps, range.getUpper());
        // Zero means no timing data. Allow 29.97 and rounded frame durations for 30 fps.
        long ns = map.getOutputMinFrameDuration(MediaCodec.class, size);
        if (ns > 0) fps = Math.min(fps, (int) (1_000_000_000.0 / ns + 0.1));
        return fps;
    }

    // Read metadata only. Report the rate and bitrate of the same encoder for each mode.
    static void describe(Context context, JSONArray rear, JSONArray front) {
        Size[] modes = {new Size(4096,2160), new Size(3840,2160), new Size(2560,1440),
                new Size(1920,1080), new Size(1600,1200), new Size(1440,1080),
                new Size(1280,960), new Size(1280,720), new Size(960,720), new Size(960,540),
                new Size(720,480), new Size(640,480), new Size(640,360), new Size(320,240)};
        int[][][] best = new int[2][modes.length][2];
        CameraManager manager = context.getSystemService(CameraManager.class);
        String[] ids;
        try { ids = manager.getCameraIdList(); }
        catch (CameraAccessException | RuntimeException e) { return; }
        List<Encoder> codecs = encoders();
        for (String id : ids) {
            try {
                CameraCharacteristics info = manager.getCameraCharacteristics(id);
                Integer facing = info.get(CameraCharacteristics.LENS_FACING);
                if (facing == null || (facing != CameraCharacteristics.LENS_FACING_BACK &&
                        facing != CameraCharacteristics.LENS_FACING_FRONT)) continue;
                int[][] lens = best[facing == CameraCharacteristics.LENS_FACING_BACK ? 0 : 1];
                StreamConfigurationMap map = info.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
                Size[] sizes = map == null ? null : map.getOutputSizes(MediaCodec.class);
                if (sizes == null) continue;
                List<Size> available = Arrays.asList(sizes);
                for (int i = 0; i < modes.length; ++i) {
                    Size mode = modes[i];
                    if (!available.contains(mode)) continue;
                    int limit;
                    try { limit = cameraRate(info, map, mode); }
                    catch (RuntimeException e) { continue; }
                    for (Encoder encoder : codecs) {
                        int fps = encoder.rate(mode, limit);
                        if (fps <= 0) continue;
                        int bps = encoder.caps.getBitrateRange().getUpper();
                        if (fps > lens[i][0] || (fps == lens[i][0] && bps > lens[i][1])) {
                            lens[i][0] = fps;
                            lens[i][1] = bps;
                        }
                    }
                }
            } catch (CameraAccessException | RuntimeException ignored) {}
        }
        for (int side = 0; side < 2; ++side) {
            JSONArray list = side == 0 ? rear : front;
            for (int i = 0; i < modes.length; ++i) {
                int[] mode = best[side][i];
                if (mode[0] > 0) list.put(new JSONArray().put(modes[i].getWidth())
                        .put(modes[i].getHeight()).put(mode[0]).put(mode[1]));
            }
        }
    }

    private final Context context;
    private final LocalSocket socket;
    private final Consumer<String> status;
    private final boolean front, manualMode, invalidMode;
    private final Size size;
    private final int targetFps, bitrate;
    private final Handler main = new Handler(Looper.getMainLooper());
    private Handler worker;
    private volatile boolean closed;
    private volatile int rotation;
    private int desired, wanted;
    private volatile String description = "摄像头待命";
    private Stream active;
    private int retries;
    private final Runnable reconcile = this::update;

    CameraSender(Context ctx, LocalSocket socket, JSONObject config, Consumer<String> status) {
        context = ctx.getApplicationContext();
        this.socket = socket;
        this.status = status;
        String lens = config.optString("lens");
        front = "user".equals(lens);
        boolean hd = config.optBoolean("hd");
        boolean eco = config.optBoolean("eco");
        String mode = config.optString("videoMode");
        boolean uhd = "uhd30".equals(mode), fhd60 = "fhd60".equals(mode);
        manualMode = uhd || fhd60 || "hd60".equals(mode);
        invalidMode = manualMode && (eco || hd != (uhd || fhd60) || (!front && !"environment".equals(lens)));
        size = uhd ? new Size(3840, 2160) : hd ? new Size(1920, 1080) : new Size(1280, 720);
        if (manualMode) {
            targetFps = uhd ? 30 : 60;
            bitrate = uhd ? 40_000_000 : fhd60 ? 24_000_000 : 12_000_000;
        } else {
            targetFps = eco ? 15 : 30;
            bitrate = hd ? (config.optBoolean("ultra") ? 20_000_000 : 12_000_000) : 6_000_000;
        }
    }

    synchronized void start() throws Exception {
        if (closed || worker != null) throw new IllegalStateException("摄像头会话已启动或关闭");
        HandlerThread thread = new HandlerThread("TriLink-Camera");
        thread.start();
        worker = new Handler(thread.getLooper());
        if (desired > 0) setDemand(desired);
    }

    synchronized void demand(int fps) {
        int next = fps <= 0 ? 0 : fps <= 6 ? 6 : fps <= 12 ? 12 : targetFps;
        if (closed || next == desired) return;
        desired = next;
        if (worker != null) setDemand(next);
    }

    private void setDemand(int fps) {
        // Serialize pause/resume with camera callbacks, including pending opens.
        worker.post(() -> {
            worker.removeCallbacks(reconcile);
            wanted = fps;
            update();
        });
    }

    synchronized void key() {
        if (!closed && worker != null) worker.post(() -> {
            if (active != null) active.requestKey();
        });
    }

    int rotation() { return rotation; }
    String description() { return description; }

    @Override public synchronized void close() {
        if (closed) return;
        closed = true;
        if (worker != null) worker.post(() -> {
            if (active != null) active.release();
            worker.getLooper().quitSafely();
        });
    }

    private void update() {
        if (closed) return;
        if (wanted == 0) {
            if (active != null) active.release();
            description = "摄像头已暂停";
            retries = 0;
        } else if (active == null) {
            description = "正在打开摄像头";
            active = new Stream();
            try {
                active.open();
            } catch (SecurityException e) {
                active.fail("请在手机上允许 TriLink 使用摄像头", false);
            } catch (CameraAccessException e) {
                active.fail("摄像头被占用或不可用", true);
            } catch (RuntimeException e) {
                active.fail("无法打开摄像头，请检查设备权限和视频设置", false);
            }
        } else {
            active.capture();
        }
    }

    private final class Stream extends MediaCodec.Callback implements Runnable {
        private CameraCharacteristics info;
        private List<Encoder> exactEncoders;
        private CameraDevice camera;
        private CameraCaptureSession session;
        private CaptureRequest request;
        private MediaCodec codec;
        private Surface surface;
        private OrientationEventListener orientation;
        private int runningFps, configuredBitrate;
        private boolean waitingKey = true, pendingPreview;
        private long lastKey, lastFrame;
        private byte[] headers = new byte[0];
        private final Runnable watchdog = this::checkProgress;
        private final CameraCaptureSession.CaptureCallback preview = new CameraCaptureSession.CaptureCallback() {
            @Override public void onCaptureSequenceCompleted(CameraCaptureSession s, int id, long frame) {
                pendingPreview = false;
            }
            @Override public void onCaptureSequenceAborted(CameraCaptureSession s, int id) {
                pendingPreview = false;
            }
        };

        private boolean current() { return !closed && active == this && wanted > 0; }

        private Range<Integer> frameRange(CameraCharacteristics candidate) {
            Range<Integer>[] rates = candidate.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES);
            Range<Integer> best = null;
            int score = Integer.MAX_VALUE;
            if (rates != null) for (Range<Integer> rate : rates) {
                if (manualMode && !rate.contains(targetFps)) continue;
                int cost = 100 * Math.abs(rate.getUpper() - targetFps) + Math.abs(rate.getLower() - targetFps);
                if (cost < score) { score = cost; best = rate; }
            }
            return best;
        }

        private String selectedMode() {
            return (front ? "前置 " : "后置 ") + size + " · " + targetFps + " fps";
        }

        @SuppressLint("MissingPermission")
        void open() throws CameraAccessException {
            if (invalidMode) {
                fail("高规格视频设置冲突，请关闭省电模式并重新选择镜头和画质", false);
                return;
            }
            CameraManager manager = context.getSystemService(CameraManager.class);
            int facing = front ? CameraCharacteristics.LENS_FACING_FRONT : CameraCharacteristics.LENS_FACING_BACK;
            String selected = null;
            for (String id : manager.getCameraIdList()) {
                CameraCharacteristics candidate = manager.getCameraCharacteristics(id);
                if (!Integer.valueOf(facing).equals(candidate.get(CameraCharacteristics.LENS_FACING))) continue;
                StreamConfigurationMap map = candidate.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
                Size[] sizes = map == null ? null : map.getOutputSizes(MediaCodec.class);
                if (sizes == null || !Arrays.asList(sizes).contains(size)) continue;
                // Keep the original first size match if frame timings are missing.
                if (!manualMode && selected == null) { selected = id; info = candidate; }
                try {
                    if (cameraRate(candidate, map, size) >= targetFps &&
                            (!manualMode || frameRange(candidate) != null)) {
                        selected = id;
                        info = candidate;
                        break;
                    }
                } catch (RuntimeException ignored) {}
            }
            if (selected != null) {
                if (manualMode) {
                    exactEncoders = encoders();
                    exactEncoders.removeIf(encoder -> priority(encoder) != 0);
                    if (exactEncoders.isEmpty()) {
                        fail("H.264 硬编不支持" + selectedMode() + " · " + bitrate / 1_000_000 + " Mbps", false);
                        return;
                    }
                }
                lastFrame = SystemClock.uptimeMillis();
                worker.postDelayed(watchdog, 8000);
                // The camera can finish opening after the worker has quit.
                manager.openCamera(selected, new CameraDevice.StateCallback() {
                    @Override public void onOpened(CameraDevice device) {
                        if (!worker.post(() -> configure(device))) device.close();
                    }
                    @Override public void onDisconnected(CameraDevice device) {
                        device.close();
                        worker.post(() -> fail("摄像头连接中断", true));
                    }
                    @Override public void onError(CameraDevice device, int error) {
                        device.close();
                        worker.post(() -> fail("摄像头被占用或不可用", error != ERROR_CAMERA_DISABLED));
                    }
                }, main);
                return;
            }
            fail(manualMode ? "所选镜头不支持" + selectedMode() + "，请降低画质或帧率"
                    : "所选镜头不支持 " + size + "，请更换镜头或分辨率", false);
        }

        private void checkProgress() {
            if (!current()) return;
            long remaining = lastFrame + 8000 - SystemClock.uptimeMillis();
            if (remaining > 0) worker.postDelayed(watchdog, remaining);
            else fail("摄像头长时间未返回画面", true);
        }

        private void configure(CameraDevice device) {
            if (!current()) { device.close(); return; }
            camera = device;
            try {
                if (!startEncoder()) {
                    fail(manualMode ? "无法启动" + selectedMode() + " 的 H.264 硬编，请降低画质或帧率"
                            : "手机不支持当前 H.264 硬件编码设置，请尝试 720p", false);
                    return;
                }
                watchOrientation();
                CaptureRequest.Builder builder = camera.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
                builder.addTarget(surface);
                if (Build.VERSION.SDK_INT >= 31 &&
                        info.getAvailableCaptureRequestKeys().contains(CaptureRequest.SCALER_ROTATE_AND_CROP)) {
                    builder.set(CaptureRequest.SCALER_ROTATE_AND_CROP, CaptureRequest.SCALER_ROTATE_AND_CROP_NONE);
                }
                int[] modes = info.get(CameraCharacteristics.CONTROL_AF_AVAILABLE_MODES);
                if (modes != null) for (int mode : modes) {
                    if (mode == CaptureRequest.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                        builder.set(CaptureRequest.CONTROL_AF_MODE, mode);
                }
                Range<Integer> best = frameRange(info);
                if (best != null) builder.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE, best);
                request = builder.build();
                CameraCaptureSession.StateCallback callback = new CameraCaptureSession.StateCallback() {
                    @Override public void onConfigured(CameraCaptureSession result) {
                        if (!current()) { result.close(); return; }
                        session = result;
                        capture();
                    }
                    @Override public void onConfigureFailed(CameraCaptureSession result) {
                        result.close();
                        fail(manualMode ? "无法配置" + selectedMode() + "，请降低画质或帧率"
                                : "摄像头不支持当前视频设置", false);
                    }
                };
                if (Build.VERSION.SDK_INT >= 28 && manualMode && targetFps == 60) {
                    // Give Camera2 the target AE range before it selects the sensor mode.
                    SessionConfiguration config = new SessionConfiguration(SessionConfiguration.SESSION_REGULAR,
                            Collections.singletonList(new OutputConfiguration(surface)), worker::post, callback);
                    config.setSessionParameters(request);
                    camera.createCaptureSession(config);
                } else camera.createCaptureSession(Collections.singletonList(surface), callback, worker);
            } catch (CameraAccessException | RuntimeException e) {
                fail("摄像头初始化失败，请尝试更换镜头或分辨率", true);
            }
        }

        private int priority(Encoder encoder) {
            if (encoder.rate(size, targetFps) < targetFps) return 2;
            return encoder.caps.getBitrateRange().contains(bitrate) ? 0 : 1;
        }

        private boolean startEncoder() {
            List<Encoder> choices = manualMode ? exactEncoders : encoders();
            // Keep the old size-only fallback exclusively for the original modes.
            if (!manualMode) choices.sort((a,b) -> Integer.compare(priority(a), priority(b)));
            for (Encoder encoder : choices) {
                try {
                    MediaCodecInfo.VideoCapabilities caps = encoder.caps;
                    if (!caps.isSizeSupported(size.getWidth(), size.getHeight())) continue;
                    configuredBitrate = manualMode ? bitrate : caps.getBitrateRange().clamp(bitrate);
                    MediaFormat format = MediaFormat.createVideoFormat(AVC, size.getWidth(), size.getHeight());
                    format.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
                    format.setInteger(MediaFormat.KEY_BIT_RATE, configuredBitrate);
                    format.setInteger(MediaFormat.KEY_FRAME_RATE, targetFps);
                    format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
                    if (Build.VERSION.SDK_INT >= 29) {
                        format.setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, targetFps);
                        format.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
                    }
                    codec = MediaCodec.createByCodecName(encoder.name);
                    codec.setCallback(this, worker);
                    codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
                    surface = codec.createInputSurface();
                    codec.start();
                    return true;
                } catch (IOException | RuntimeException e) {
                    releaseEncoder();
                }
            }
            return false;
        }

        private void watchOrientation() {
            final int sensor = info.get(CameraCharacteristics.SENSOR_ORIENTATION);
            Display screen = context.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
            int display = screen == null ? 0 : screen.getRotation() * 90;
            rotation = (sensor + (front ? display : -display) + 360) % 360;
            orientation = new OrientationEventListener(context, SensorManager.SENSOR_DELAY_NORMAL) {
                private int last = (360 - display) % 360;
                @Override public void onOrientationChanged(int angle) {
                    if (angle == ORIENTATION_UNKNOWN) return;
                    int diff = Math.abs(angle - last);
                    if (Math.min(diff, 360 - diff) < 55) return;
                    last = ((angle + 45) / 90 * 90) % 360;
                    rotation = (sensor + (front ? -last : last) + 360) % 360;
                }
            };
            if (orientation.canDetectOrientation()) orientation.enable();
        }

        void capture() {
            if (!current() || session == null || runningFps == wanted) return;
            worker.removeCallbacks(this);
            try {
                if (runningFps > 12) session.stopRepeating();
                runningFps = wanted;
                description = (front ? "前置 " : "后置 ") + size + " · H.264 硬编 · "
                        + runningFps + " fps · " + configuredBitrate / 1_000_000 + " Mbps";
                requestKey();
                if (runningFps <= 12) run();
                else session.setRepeatingRequest(request, null, worker);
            } catch (CameraAccessException | RuntimeException e) {
                fail("摄像头采集中断", true);
            }
        }

        // Issue sparse sensor requests for previews instead of discarding encoded P-frames.
        @Override public void run() {
            if (!current() || wanted > 12) return;
            try {
                if (!pendingPreview) {
                    pendingPreview = true;
                    session.capture(request, preview, worker);
                }
                worker.postDelayed(this, 1000 / wanted);
            } catch (CameraAccessException | RuntimeException e) {
                fail("摄像头预览中断", true);
            }
        }

        void requestKey() {
            waitingKey = true;
            long now = SystemClock.elapsedRealtime();
            if (codec == null || now - lastKey < 250) return;
            lastKey = now;
            Bundle params = new Bundle();
            params.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
            try { codec.setParameters(params); } catch (RuntimeException ignored) {}
        }

        @Override public void onInputBufferAvailable(MediaCodec from, int index) {}

        @Override public void onOutputFormatChanged(MediaCodec from, MediaFormat format) {
            if (from != codec || !current()) return;
            ByteBuffer sps = format.getByteBuffer("csd-0"), pps = format.getByteBuffer("csd-1");
            if (sps == null) return;
            ByteBuffer data = ByteBuffer.allocate(sps.remaining() + (pps == null ? 0 : pps.remaining()));
            data.put(sps.duplicate());
            if (pps != null) data.put(pps.duplicate());
            headers = data.array();
        }

        @Override public void onOutputBufferAvailable(MediaCodec from, int index, MediaCodec.BufferInfo b) {
            if (from != codec) return;
            try {
                if (!current() || b.size <= 0) return;
                ByteBuffer data = from.getOutputBuffer(index);
                if (data == null) { requestKey(); return; }
                if ((b.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                    headers = new byte[b.size];
                    data.get(headers);
                    return;
                }
                lastFrame = SystemClock.uptimeMillis();
                boolean key = (b.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
                int prefix = key ? headers.length : 0;
                if ((waitingKey && !key) || b.size + prefix + 2 >= 3 * 1024 * 1024) {
                    requestKey();
                    return;
                }
                byte[] packet = new byte[2 + prefix + b.size];
                packet[0] = 2;
                packet[1] = (byte) ((key ? 1 : 0) | ((rotation / 90) << 1));
                if (prefix > 0) System.arraycopy(headers, 0, packet, 2, prefix);
                data.get(packet, 2 + prefix, b.size);
                if (socket.send(packet)) {
                    waitingKey = false;
                    retries = 0;
                } else requestKey();
            } catch (RuntimeException e) {
                fail("视频编码中断", true);
            } finally {
                if (from == codec) {
                    try { from.releaseOutputBuffer(index, false); }
                    catch (IllegalStateException e) { fail("视频编码中断", true); }
                }
            }
        }

        @Override public void onError(MediaCodec from, MediaCodec.CodecException e) {
            if (from == codec) fail("视频硬件编码中断", true);
        }

        void fail(String message, boolean retry) {
            if (active != this) return;
            release();
            if (closed || wanted == 0) return;
            if (retry && retries < 2) {
                description = "正在重试摄像头";
                worker.postDelayed(reconcile, ++retries * 1500L);
            } else {
                description = message;
                status.accept(message);
            }
        }

        private void releaseEncoder() {
            if (codec != null) {
                try { codec.release(); } catch (RuntimeException ignored) {}
                codec = null;
            }
            if (surface != null) {
                surface.release();
                surface = null;
            }
        }

        void release() {
            active = null;
            worker.removeCallbacks(this);
            worker.removeCallbacks(watchdog);
            if (orientation != null) orientation.disable();
            if (session != null) {
                try { session.close(); } catch (RuntimeException ignored) {}
            }
            if (camera != null) {
                try { camera.close(); } catch (RuntimeException ignored) {}
            }
            releaseEncoder();
        }
    }
}
