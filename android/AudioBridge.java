package io.trilink.usb;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioDeviceInfo;
import android.media.AudioFocusRequest;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder.AudioSource;
import android.media.audiofx.AcousticEchoCanceler;
import android.media.audiofx.AudioEffect;
import android.media.audiofx.NoiseSuppressor;
import android.os.Build;
import android.os.Process;
import android.os.SystemClock;

import org.json.JSONException;
import org.json.JSONObject;

import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.function.Consumer;

/** Little-endian PCM16. The two directions have independent lifetimes and blocking I/O. */
final class AudioBridge implements AutoCloseable, PlaybackLevel.Output {
    private static final int RATE = 48000, FRAMES = 480, MONO = FRAMES * 2, STEREO = FRAMES * 4;
    private static final int MUSIC = AudioManager.STREAM_MUSIC;
    private final AudioManager manager;
    private final PlaybackLevel level;
    private int deviceType; // guarded by level
    private String volumeNotice = "";
    private final LocalSocket socket;
    private final Consumer<String> status;
    private final boolean speaker, mic, stable, aec, meterOnly;
    private final ArrayDeque<byte[]> queue = new ArrayDeque<>(32);
    private final Object input = new Object();
    private volatile AudioTrack track;
    private volatile AudioRecord recorder;
    private Thread writer, reader;
    private volatile boolean closed, muted, blocked;
    private volatile int underruns, mobileDrops;
    private volatile long played;
    private int peak; // guarded by input
    private boolean acceptAudio = true, flush; // guarded by queue
    private long stopAt = -1; // guarded by queue; idle (-1), receiving (0), or stop deadline
    private int queuedBytes, overruns;
    private long lostSamples;

    AudioBridge(Context ctx, LocalSocket socket, JSONObject config, Consumer<String> status, PlaybackLevel level) {
        manager = ctx.getSystemService(AudioManager.class);
        this.socket = socket;
        this.status = status;
        this.level = level;
        speaker = level != null;
        mic = !speaker;
        aec = config.optBoolean("aec");
        stable = config.optBoolean("stable", true);
        meterOnly = mic && config.optBoolean("meterOnly");
        muted = mic && config.optBoolean("muted");
    }

    void start() throws Exception {
        if (closed) return;
        if (speaker) {
            writer = new Thread(this::playback, "TriLink-play");
            writer.start();
        }
        if (mic) {
            reader = new Thread(this::capture, "TriLink-mic");
            reader.start();
        }
    }


    private static void audioPriority() {
        try { Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO); }
        catch (SecurityException ignored) {} // Default priority remains usable on restricted devices.
    }

    @Override public int maximum() { return manager.getStreamMaxVolume(MUSIC); }
    @Override public int index() { return manager.getStreamVolume(MUSIC); }
    @Override public int route() {
        AudioTrack t = track;
        if (t == null) return 0;
        try {
            AudioDeviceInfo device = t.getRoutedDevice();
            if (device == null) return 0;
            deviceType = device.getType();
            return device.getId();
        } catch (RuntimeException ignored) { return 0; }
    }
    @Override public float db(int step) {
        if (Build.VERSION.SDK_INT >= 28 && deviceType != 0) {
            try { return manager.getStreamVolumeDb(MUSIC, step, deviceType); }
            catch (RuntimeException ignored) {} // No volume curve for this output.
        }
        return Float.NaN;
    }
    @Override public void setIndex(int step) {
        if (!manager.isVolumeFixed()) manager.setStreamVolume(MUSIC, step, 0);
    }
    @Override public void setScale(float value) {
        AudioTrack t = track;
        // Commands arriving during startup are applied by attach() before the first frame.
        if (t != null && t.setVolume(value) != AudioTrack.SUCCESS) throw new IllegalStateException();
    }

    // Only an explicit host action changes STREAM_MUSIC. Never force it on reconnect.
    void systemVolume(int value, boolean silence) {
        if (closed || !speaker || blocked) return;
        synchronized (level) {
            try {
                volumeNotice = level.apply(this, value, silence) ? "" : "手机系统限制了媒体音量，已保留实际音量";
            } catch (RuntimeException e) {
                volumeNotice = "手机系统不允许调整媒体音量";
            }
        }
    }

    void mute(boolean value) {
        synchronized (input) {
            muted = mic && value;
            peak = 0;
            input.notifyAll();
        }
    }

    private void focusChanged(int change) {
        synchronized (queue) {
            if (closed) return;
            acceptAudio = change == AudioManager.AUDIOFOCUS_GAIN;
            if (!acceptAudio) {
                queue.clear();
                queuedBytes = 0;
                stopAt = -1;
                flush = true;
            }
            queue.notifyAll();
        }
        if (change == AudioManager.AUDIOFOCUS_LOSS)
            status.accept("手机上其他应用已接管播放，恢复时请在电脑上重新连接");
    }

    // The transport transfers ownership. Keep whole 5 or 10 ms blocks, never block USB on audio I/O.
    void receive(byte[] packet) {
        if (!speaker || packet == null || packet.length == 0 || packet[0] != 5) return;
        int size = packet.length - 1;
        if (size != 0 && size != STEREO && size != STEREO / 2) return;
        synchronized (queue) {
            if (closed || blocked || !acceptAudio) return;
            // A lone [5] ends the current burst. Let queued PCM finish; if more
            // arrives before the queue drains, keep playing without a restart.
            if (size == 0) {
                if (stopAt == 0) {
                    // Coalesce an immediate restart in the same USB burst.
                    stopAt = SystemClock.elapsedRealtime() + 5;
                    queue.notify();
                }
                return;
            }
            stopAt = 0;
            if (queuedBytes + size > (stable ? 16 : 10) * STEREO) {
                overruns++;
                while (queuedBytes > (stable ? 6 : 3) * STEREO) {
                    int dropped = queue.removeFirst().length - 1;
                    queuedBytes -= dropped;
                    lostSamples += dropped / 4;
                }
            }
            queue.addLast(packet);
            queuedBytes += size;
            queue.notify();
        }
    }

    private static AudioFormat format(int channels) {
        return new AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(RATE).setChannelMask(channels).build();
    }

    private void playback() {
        AudioTrack t = null;
        AudioFocusRequest focus = null;
        try {
            audioPriority();
            AudioAttributes attrs = new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build();
            int min = AudioTrack.getMinBufferSize(RATE, AudioFormat.CHANNEL_OUT_STEREO,
                    AudioFormat.ENCODING_PCM_16BIT);
            if (min <= 0) throw new IllegalStateException("PCM playback unavailable");
            t = new AudioTrack.Builder().setAudioAttributes(attrs)
                    .setAudioFormat(format(AudioFormat.CHANNEL_OUT_STEREO))
                    .setBufferSizeInBytes(Math.max(min, 2 * STEREO))
                    .setTransferMode(AudioTrack.MODE_STREAM).build();
            synchronized (level) {
                if (closed) return;
                track = t;
                level.attach(this);
            }
            focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(attrs).setAcceptsDelayedFocusGain(true).setWillPauseWhenDucked(true)
                    .setOnAudioFocusChangeListener(this::focusChanged).build();
            synchronized (queue) {
                if (closed) return;
                int result = manager.requestAudioFocus(focus);
                if (result == AudioManager.AUDIOFOCUS_REQUEST_FAILED) throw new IllegalStateException();
                if (result != AudioManager.AUDIOFOCUS_REQUEST_GRANTED) {
                    acceptAudio = false;
                    queue.clear();
                    queuedBytes = 0;
                    stopAt = -1;
                }
            }
            drain(t);
        } catch (Exception e) {
            if (!closed) {
                blocked = true;
                status.accept("无法播放电脑声音，请检查手机媒体输出和音频占用后重新连接");
            }
        } finally {
            synchronized (level) { track = null; }
            if (t != null) t.release();
            if (focus != null) {
                try { manager.abandonAudioFocusRequest(focus); } catch (RuntimeException ignored) {}
            }
        }
    }

    private void drain(AudioTrack t) throws InterruptedException {
        ByteBuffer pcm = ByteBuffer.allocateDirect(STEREO);
        int prefill = Math.min((stable ? 12 : 7) * STEREO,
                t.getBufferSizeInFrames() * 4 + (stable ? 4 : 1) * STEREO);
        boolean playing = false, trim = stable;
        int rate = RATE, blocks = 0;
        float fill = 3;
        while (!closed) {
            byte[] packet = null;
            int depth;
            boolean discard;
            synchronized (queue) {
                // Keep the old starvation timeout for hosts without an end marker.
                if (playing && queue.isEmpty() && !flush && !closed) {
                    long end = SystemClock.elapsedRealtime() + 180;
                    while (!closed && !flush && queue.isEmpty()) {
                        long left = (stopAt == 0 ? end : stopAt) - SystemClock.elapsedRealtime();
                        if (left <= 0) break;
                        queue.wait(left);
                    }
                }
                while (!playing && queue.isEmpty() && !flush && !closed) queue.wait();
                if (!playing && stopAt == 0 && !flush && !closed) {
                    long end = SystemClock.elapsedRealtime() + (stable ? 100 : 50);
                    long left;
                    while (!closed && !flush && stopAt == 0 && queuedBytes < prefill
                            && (left = end - SystemClock.elapsedRealtime()) > 0) queue.wait(left);
                }
                if (closed) return;
                if (!flush && !queue.isEmpty()) {
                    packet = queue.removeFirst();
                    queuedBytes -= packet.length - 1;
                }
                discard = flush;
                flush = false;
                depth = queuedBytes;
            }
            if (packet == null) {
                if (playing) {
                    if (discard) {
                        t.pause();
                        t.flush();
                    } else {
                        t.stop(); // Drain short sounds completely before sleeping through host silence.
                    }
                    underruns = t.getUnderrunCount();
                    playing = false;
                    fill = 3;
                }
                continue;
            }
            pcm.clear();
            pcm.put(packet, 1, packet.length - 1);
            pcm.flip();
            if (!playing) {
                int n = t.write(pcm, pcm.remaining(), AudioTrack.WRITE_NON_BLOCKING);
                if (n < 0) throw new IllegalStateException();
                played += n / 4;
                t.play();
                playing = true;
            }
            while (pcm.hasRemaining() && !closed) {
                int n = t.write(pcm, pcm.remaining(), AudioTrack.WRITE_BLOCKING);
                if (n <= 0) throw new IllegalStateException();
                played += n / 4;
            }
            // Suppress long-term clock drift without resampling individual samples in Java.
            fill += (depth / (float) STEREO - fill) * .01f;
            if (++blocks % 50 == 0) {
                underruns = t.getUnderrunCount();
                int desired = RATE + (fill > 5 ? 48 : fill < 1 ? -48 : 0);
                if (trim && desired != rate) {
                    try { trim = t.setPlaybackRate(desired) == AudioTrack.SUCCESS; }
                    catch (RuntimeException ignored) { trim = false; }
                    if (trim) rate = desired;
                }
            }
        }
    }

    private AudioRecord openMic() {
        boolean raw = !aec && "true".equalsIgnoreCase(manager.getProperty(
                AudioManager.PROPERTY_SUPPORT_AUDIO_SOURCE_UNPROCESSED));
        int[] sources = aec ? new int[]{AudioSource.VOICE_COMMUNICATION, AudioSource.MIC}
                : raw ? new int[]{AudioSource.UNPROCESSED, AudioSource.VOICE_RECOGNITION, AudioSource.MIC}
                : new int[]{AudioSource.VOICE_RECOGNITION, AudioSource.MIC};
        int min = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT);
        if (min <= 0) throw new IllegalStateException("PCM input unavailable");
        for (int source : sources) {
            AudioRecord r = null;
            try {
                r = new AudioRecord.Builder().setAudioSource(source)
                        .setAudioFormat(format(AudioFormat.CHANNEL_IN_MONO))
                        .setBufferSizeInBytes(Math.max(min, (meterOnly ? 8 : 4) * MONO)).build();
                if (r.getState() == AudioRecord.STATE_INITIALIZED) return r;
            } catch (IllegalArgumentException | UnsupportedOperationException ignored) {}
            if (r != null) r.release();
        }
        throw new IllegalStateException();
    }

    private static AudioEffect effect(int id, boolean echo) {
        AudioEffect effect = null;
        try {
            effect = echo ? AcousticEchoCanceler.create(id) : NoiseSuppressor.create(id);
            if (effect != null) effect.setEnabled(true);
        } catch (RuntimeException ignored) {} // Devices can provide processing through the source alone.
        return effect;
    }

    private void capture() {
        AudioRecord r = null;
        AudioEffect echo = null, noise = null;
        try {
            audioPriority();
            // Meter-only sessions need fewer wakeups and never allocate an uplink packet.
            short[] samples = new short[meterOnly ? 4 * FRAMES : FRAMES];
            while (!closed) {
                synchronized (input) {
                    while (muted && !closed) input.wait();
                }
                if (closed) return;
                if (r == null) {
                    recorder = r = openMic();
                    if (aec) {
                        echo = effect(r.getAudioSessionId(), true);
                        noise = effect(r.getAudioSessionId(), false);
                    }
                }
                if (closed || muted) continue;
                r.startRecording();
                if (r.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) throw new IllegalStateException();
                while (!closed && !muted) {
                    for (int pos = 0; pos < samples.length;) {
                        int n = r.read(samples, pos, samples.length - pos, AudioRecord.READ_BLOCKING);
                        if (n <= 0) throw new IllegalStateException();
                        pos += n;
                    }
                    synchronized (input) {
                        if (closed || muted) break;
                        if (meterOnly) {
                            for (short s : samples) peak = Math.max(peak, Math.abs((int) s));
                        } else {
                            byte[] packet = new byte[MONO + 1];
                            packet[0] = 4;
                            int p = 1;
                            for (short s : samples) {
                                packet[p++] = (byte) s;
                                packet[p++] = (byte) (s >> 8);
                            }
                            if (!socket.send(packet)) mobileDrops++;
                        }
                    }
                }
                if (!closed) r.stop();
            }
        } catch (Exception e) {
            if (!closed) status.accept("无法使用手机麦克风，请检查录音授权和设备占用后重新连接");
        } finally {
            recorder = null;
            if (echo != null) echo.release();
            if (noise != null) noise.release();
            if (r != null) r.release();
        }
    }

    void stats(JSONObject out) throws JSONException {
        if (mic) {
            out.put("mobileDrops", mobileDrops);
            synchronized(input){
                out.put("muted", muted);
                if (meterOnly) out.put("meter", peak * 1000 / 32768);
                peak = 0;
            }
        }
        if (speaker) {
            out.put("played", played).put("underruns", underruns);
            synchronized (queue) {
                out.put("overruns", overruns).put("lostSamples", lostSamples)
                    .put("blocked", blocked || !acceptAudio || track == null);
            }
            synchronized (level) {
                out.put("speakerMuted", level.muted());
                if (!volumeNotice.isEmpty() && out.optString("notice").isEmpty()) out.put("notice", volumeNotice);
                try {
                    int value = level.read(this);
                    if (value >= 0) out.put("systemVolume", value);
                } catch (RuntimeException ignored) {} // A route change must not drop the USB connection.
            }
        }
    }

    @Override public void close() {
        closed = true;
        synchronized (input) { input.notifyAll(); }
        synchronized (queue) {
            queue.clear();
            queuedBytes = 0;
            queue.notifyAll();
        }
        AudioRecord r = recorder;
        AudioTrack t = track;
        try { if (r != null) r.stop(); } catch (RuntimeException ignored) {}
        try { if (t != null) t.pause(); } catch (RuntimeException ignored) {}
        try {
            if (writer != null && writer != Thread.currentThread()) writer.join(400);
            if (reader != null && reader != Thread.currentThread()) reader.join(400);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }
}
