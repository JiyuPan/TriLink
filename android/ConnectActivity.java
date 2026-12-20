package io.trilink.usb;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.util.Base64;
import java.nio.charset.StandardCharsets;
import java.util.TreeSet;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

// Only the permission-protected ADB entry point can accept a launch request.
public final class ConnectActivity extends MainActivity {
    // An explicit, DUMP-protected query. No activity, service or media session is started.
    public static final class Capabilities extends BroadcastReceiver {
        @Override public void onReceive(Context context, Intent intent) {
            if (!isOrderedBroadcast()) return;
            PendingResult result = goAsync();
            new Thread(() -> {
                try {
                    JSONObject data = new JSONObject();
                    JSONArray rear = new JSONArray(), front = new JSONArray();
                    try { CameraSender.describe(context, rear, front); }
                    catch (RuntimeException ignored) {} // Missing camera metadata must not hide audio.
                    data.put("modesV", 1).put("environment", rear).put("user", front);
                    audio(context, data);
                    result.setResultData("TL7" + Base64.encodeToString(
                            data.toString().getBytes(StandardCharsets.UTF_8),
                            Base64.URL_SAFE | Base64.NO_WRAP | Base64.NO_PADDING));
                } catch (JSONException | RuntimeException ignored) {
                    // No result means the PC should keep the existing manual settings.
                } finally { result.finish(); }
            }, "TriLink-capabilities").start();
        }

        private static void add(TreeSet<Integer> values, int[] list) {
            if (list != null) for (int value : list)
                if (value > 0 && values.size() < 32) values.add(value);
        }

        private static void addPcmBits(TreeSet<Integer> bits, AudioDeviceInfo device) {
            // Float support does not imply 32-bit integer PCM support.
            for (int format : device.getEncodings()) {
                switch (format) {
                    case AudioFormat.ENCODING_PCM_8BIT: bits.add(8); break;
                    case AudioFormat.ENCODING_PCM_16BIT: bits.add(16); break;
                    case AudioFormat.ENCODING_PCM_24BIT_PACKED: bits.add(24); break;
                    case AudioFormat.ENCODING_PCM_32BIT: bits.add(32); break;
                }
            }
        }

        private static void audio(Context context, JSONObject data) throws JSONException {
            TreeSet<Integer> out = new TreeSet<>(), in = new TreeSet<>();
            TreeSet<Integer> outChannels = new TreeSet<>(), inChannels = new TreeSet<>();
            TreeSet<Integer> outBits = new TreeSet<>(), inBits = new TreeSet<>();
            try {
                AudioManager manager = context.getSystemService(AudioManager.class);
                for (AudioDeviceInfo device : manager.getDevices(AudioManager.GET_DEVICES_ALL)) {
                    int type = device.getType();
                    if (device.isSink() && (type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER ||
                            type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER_SAFE)) {
                        add(out, device.getSampleRates());
                        add(outChannels, device.getChannelCounts());
                        addPcmBits(outBits, device);
                    } else if (device.isSource() && type == AudioDeviceInfo.TYPE_BUILTIN_MIC) {
                        add(in, device.getSampleRates());
                        add(inChannels, device.getChannelCounts());
                        addPcmBits(inBits, device);
                    }
                }
            } catch (RuntimeException ignored) {}
            // Empty device lists stay empty. The PCM format checks describe Android's audio path.
            boolean out48 = false, in48 = false;
            try {
                out48 = AudioTrack.getMinBufferSize(48000, AudioFormat.CHANNEL_OUT_STEREO,
                        AudioFormat.ENCODING_PCM_16BIT) > 0;
            } catch (RuntimeException ignored) {}
            try {
                in48 = AudioRecord.getMinBufferSize(48000, AudioFormat.CHANNEL_IN_MONO,
                        AudioFormat.ENCODING_PCM_16BIT) > 0;
            } catch (RuntimeException ignored) {}
            data.put("out", new JSONArray(out)).put("in", new JSONArray(in))
                .put("outChannels", new JSONArray(outChannels)).put("inChannels", new JSONArray(inChannels))
                .put("outBits", new JSONArray(outBits)).put("inBits", new JSONArray(inBits))
                .put("out48", out48).put("in48", in48);
        }
    }
}
