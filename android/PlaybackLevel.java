package io.trilink.usb;

/** One foreground service. Never write a system volume on attach, heartbeat or mute. */
final class PlaybackLevel {
    interface Output {
        int maximum();
        int index();
        int route(); // 0 means AudioTrack is idle.
        float db(int step);
        void setIndex(int value);
        void setScale(float value);
    }

    private int target = -1, maximum, index, route;
    private int staged = -1, discarded = -1;
    private float scale = 1;
    private boolean muted;

    boolean muted() { return muted; }

    private static int percent(int step, int max) {
        if (step == 0 || step == max) return step == 0 ? 0 : 100;
        return Math.max(1, Math.min(99, (step * 100 + max / 2) / max));
    }

    // Interpolate the device's media curve between the adjacent system steps.
    // Older Android versions and silent lower steps have no usable dB value.
    private static float attenuation(Output out, int value, int step, int max) {
        int high = percent(step, max);
        if (value >= high) return 1;
        int low = percent(step - 1, max);
        if (step > 1 && high > low) {
            float span = out.db(step) - out.db(step - 1);
            if (!Float.isFinite(span) || span <= 0) span = 3; // Approximate a media step on pre-28 phones.
            return (float)Math.pow(10, -span * (high - value) / (20.0 * (high - low)));
        }
        return value / (float)high;
    }

    void attach(Output out) {
        out.setScale(muted ? 0 : scale);
    }

    int read(Output out) {
        int max = out.maximum();
        if (max <= 0) return -1;
        int actual = out.index();
        if (actual < 0 || actual > max) return -1;
        if (target >= 0 || staged >= 0) {
            int device = out.route();
            if (index == actual && maximum == max && (route == 0 || device == 0 || route == device)) {
                if (device != 0) route = device;
                return staged >= 0 ? staged : target;
            }
            // A phone key, changed route or volume cap supersedes the last request.
            if (!muted && scale != 1) out.setScale(1);
            discarded = staged;
            staged = -1;
            target = -1;
            route = 0;
            scale = 1;
        }
        maximum = max;
        index = actual;
        return percent(index, max);
    }

    boolean apply(Output out, int value, boolean silence) {
        if (value < 0 || value > 100) return false;
        if (silence) {
            if (!muted) out.setScale(0);
            muted = true;
            if (read(out) < 0) return false;
            // Windows can change its target while muted. Leave Android untouched.
            if (value != discarded) {
                if (target < 0 && staged < 0) route = out.route();
                staged = value;
                discarded = -1;
            }
            return true;
        }
        int current = read(out);
        if (current < 0) return false;
        if (muted) {
            // A delayed unmute may still carry the level for the previous device.
            if (value == discarded) value = current;
            current = target >= 0 ? target : percent(index, maximum);
            staged = discarded = -1;
        }
        if (value == current) {
            if (muted) out.setScale(scale);
            muted = false;
            return true;
        }
        int step = (maximum * value + 99) / 100;
        if (maximum >= 100) step = (maximum * value + 50) / 100;
        else if (step > 0 && percent(step - 1, maximum) == value) --step;
        int device = target >= 0 ? route : out.route();
        float next = attenuation(out, value, step, maximum);
        // Attenuate before raising the Android step. Never exceed the larger
        // of the previous and requested playback levels during a transition.
        boolean preScale = step > index && !muted && next < scale;
        if (preScale) out.setScale(next);
        try {
            if (step != index) {
                out.setIndex(step);
                if (out.index() != step) return false;
            }
            if (!preScale) out.setScale(next);
            muted = false;
            target = value;
            index = step;
            scale = next;
            if (device != 0) route = device;
            return true;
        } finally {
            if (preScale && target != value) out.setScale(scale);
        }
    }
}
