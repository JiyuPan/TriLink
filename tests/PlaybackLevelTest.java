package io.trilink.usb;

/** Run with the JDK only. Exercise the production volume policy against a stepped output. */
public final class PlaybackLevelTest {
    private static void check(boolean ok, String label) {
        if (!ok) throw new AssertionError(label);
    }

    private static final class Output implements PlaybackLevel.Output {
        int max = 15, index = 7, route = 1, writes, limit = Integer.MAX_VALUE;
        boolean fixed, unavailable;
        float scale = 1;
        public int maximum() { return max; }
        public int index() { return index; }
        public int route() { return route; }
        public float db(int step) {
            if (unavailable) return Float.NaN;
            return step == 0 ? Float.NEGATIVE_INFINITY : 4f * (step - max);
        }
        public void setIndex(int target) {
            check(target >= 0 && target <= max, "system volume bounds");
            ++writes;
            if (!fixed) index = Math.min(limit, target);
        }
        public void setScale(float value) {
            check(value >= 0 && value <= 1, "track attenuation only");
            scale = value;
        }
        double amplitude() { return index == 0 ? 0 : scale * Math.pow(10, (index - max) / 5.0); }
    }

    public static void main(String[] args) {
        PlaybackLevel level = new PlaybackLevel();
        Output phone = new Output();
        level.apply(phone, 50, false);
        int first = level.read(phone);
        level.apply(phone, 30, false);
        int second = level.read(phone);
        check(first == 50 && second == 30, "50 returned " + first + ", 30 returned " + second);
        check(phone.index == 5 && Math.abs(phone.scale - .794328) < .0001, "interpolate in dB");
        int writes = phone.writes;
        level.apply(phone, 31, false);
        check(level.read(phone) == 31 && phone.index == 5 && phone.writes == writes, "sub-step change");
        float fine = phone.scale;
        level.apply(phone, 31, true);
        check(level.muted() && phone.scale == 0 && phone.writes == writes && level.read(phone) == 31,
                "mute the player without muting Android");
        Output resumed = new Output();
        resumed.index = 5;
        resumed.route = 0; // Android reports no route before AudioTrack.play().
        level.attach(resumed);
        check(resumed.scale == 0 && resumed.writes == 0 && level.read(resumed) == 31, "muted reconnect");
        level.apply(resumed, 31, false);
        check(!level.muted() && resumed.scale == fine && resumed.writes == 0, "precise unmute");
        resumed.route = 1;
        check(level.read(resumed) == 31, "resume on the original speaker");
        resumed.route = 2;
        check(level.read(resumed) == 33 && resumed.scale == 1 && resumed.writes == 0, "new device wins");
        level.apply(resumed, 50, false);
        resumed.index = 6;
        check(level.read(resumed) == 40 && resumed.scale == 1, "physical phone key wins");
        resumed.fixed = true;
        check(!level.apply(resumed, 90, false) && level.read(resumed) == 40, "respect restricted volume");
        int before = resumed.writes;
        check(!level.apply(resumed, -1, false) && !level.apply(resumed, 101, false)
                && resumed.writes == before, "invalid commands");
        resumed.fixed = false;
        resumed.limit = 8;
        check(!level.apply(resumed, 99, false) && level.read(resumed) == 53
                && resumed.scale == 1, "Android safety cap wins");
        check(level.apply(resumed, 50, false), "attenuate within the allowed step");
        before = resumed.writes;
        level.apply(resumed, 0, true);
        check(level.read(resumed) == 0 && resumed.scale == 0 && resumed.writes == before,
                "stage muted Windows target without changing Android");
        resumed.index = 4;
        check(level.read(resumed) == 27 && level.muted() && resumed.scale == 0,
                "hardware volume changes do not unmute the player");
        check(level.apply(resumed, 27, false) && resumed.scale == 1 && resumed.writes == before,
                "unmute follows the phone key without writing media volume");
        level.apply(resumed, 26, false);
        Output reattached = new Output();
        reattached.index = resumed.index;
        reattached.route = resumed.route;
        level.attach(reattached);
        check(level.read(reattached) == 26 && resumed.scale == reattached.scale && reattached.writes == 0,
                "unmuted reconnect keeps the precise level");
        reattached.max = 25;
        check(level.read(reattached) == 16 && reattached.scale == 1 && reattached.writes == 0,
                "re-read the level if the number of Android steps changes");
        mutedWindows();
        for (int steps : new int[]{7, 15, 25, 30, 100, 150, 250}) {
            for (boolean fallback : new boolean[]{true, false}) {
                Output out = new Output();
                out.max = steps;
                out.unavailable = fallback;
                double last = -1;
                for (int p=0; p<=100; p++) {
                    check(level.apply(out, p, false) && level.read(out) == p, "exact percent " + p);
                    check(out.amplitude() > last, "monotonic output at " + p + " for " + steps + " steps");
                    last = out.amplitude();
                }
                check(last == 1, "no attenuation at 100%");
                for (int p=99; p>=0; p--) {
                    check(level.apply(out, p, false) && level.read(out) == p && out.amplitude() < last,
                            "decreasing output at " + p + " for " + steps + " steps");
                    last = out.amplitude();
                }
                check(last == 0, "silence at 0%");
            }
        }
        System.out.println("PASS: precise volume, mute, reconnect, route, hardware keys and limits");
    }

    private static void mutedWindows() {
        PlaybackLevel level = new PlaybackLevel();
        Output phone = new Output();
        check(level.apply(phone, 20, true) && level.read(phone) == 20,
                "Windows starts muted below phone volume");
        check(level.apply(phone, 30, true) && level.read(phone) == 30
                && phone.scale == 0 && phone.index == 7 && phone.writes == 0,
                "retarget without touching Android while muted");
        level.attach(phone);
        check(level.read(phone) == 30 && phone.scale == 0 && phone.writes == 0,
                "reconnect with a staged target");
        check(level.apply(phone, 30, false) && level.read(phone) == 30 && phone.index == 5
                && phone.writes == 1 && Math.abs(phone.scale - .794328) < .0001,
                "apply staged level exactly once on unmute");
        level.apply(phone, 31, true);
        check(level.apply(phone, 31, false) && level.read(phone) == 31
                && phone.scale > .794328 && phone.writes == 1, "staged sub-step change");
        level.apply(phone, 90, true);
        phone.index = 2;
        check(level.apply(phone, 90, false) && level.read(phone) == 13 && phone.writes == 1,
                "phone key just before unmute beats an obsolete staged level");
        level.apply(phone, 95, true);
        phone.route++;
        check(level.read(phone) == 13 && phone.scale == 0, "new route drops staged level");
        check(level.apply(phone, 95, false) && level.read(phone) == 13 && phone.writes == 1,
                "late unmute cannot raise the new device to an obsolete level");
        level.apply(phone, 85, true);
        PlaybackLevel fresh = new PlaybackLevel();
        fresh.attach(phone);
        check(!fresh.muted() && fresh.read(phone) == 13 && phone.scale == 1 && phone.writes == 1,
                "a fresh pairing inherits neither mute nor staged target");
    }
}
