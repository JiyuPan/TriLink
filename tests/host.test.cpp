// Standalone console test. Compile this instead of Host.cpp and NativeUI.cpp.
// Use the real parsers without constructing Host, starting ADB or opening devices.
#include "../windows/Host.cpp"
#include <cstdio>
#include <stdexcept>

namespace tests {
void check(bool ok, const char* name) {
    if (!ok) throw std::runtime_error(name);
}

template<class F>
void expectIssue(const char* issue, F operation) {
    try {
        operation();
    } catch (const Error& e) {
        check(e.issue == issue && !e.text.empty(), "Incorrect setup diagnostic");
        return;
    }
    throw std::runtime_error("Expected a setup or mode error");
}

template<class F>
void expectRejection(F operation) {
    try {
        operation();
    } catch (const Interrupt&) {
        return;
    }
    throw std::runtime_error("Invalid input was accepted");
}

void usb() {
    const Str listing =
        "List of devices attached\r\n"
        "emulator-5554\tdevice\r\n"
        "phone._adb-tls-connect._tcp\tdevice\r\n"
        "192.0.2.1:5555\tdevice\r\n"
        "-bad\tdevice\r\n"
        "bad/id\tdevice\r\n"
        "Phone-A.1_X\tdevice product:sample\r\n"
        "PhoneB\toffline\r\n";
    check(Usb::selectUsb(listing, "") == "Phone-A.1_X", "USB device selection");
    const auto two = listing + "PhoneC\tdevice\n";
    expectIssue("multiple", [&]{ Usb::selectUsb(two, ""); });
    check(Usb::selectUsb(two, "PhoneC") == "PhoneC", "Reconnect to selected phone");
    expectIssue("offline", [&]{ Usb::selectUsb(two, "PhoneB"); });
    expectIssue("usb", [&]{ Usb::selectUsb(two, "Absent"); });
    expectIssue("unauthorized", []{ Usb::selectUsb("A offline\nB unauthorized\n", ""); });
    expectIssue("usb", []{ Usb::selectUsb("List of devices attached\n\n", ""); });
    check(Usb::selectUsb(Str(128,'a')+" device", "").size() == 128, "USB ID at limit");
    expectIssue("usb", []{ Usb::selectUsb(Str(129,'a')+" device", ""); });
    check(Usb::installedApk("package:other\r\npackage:io.trilink.usb\r\n"), "APK present");
    for (const char* list : {"", "io.trilink.usb", "package:io.trilink.usb.preview",
                             "package:io.trilink.usb2", "package:other.io.trilink.usb"})
        check(!Usb::installedApk(list), "APK name must match exactly");
    std::puts("PASS: USB selection, reconnect, setup diagnostics and APK detection");
}

Settings selection(int mask) {
    Settings s;
    s.speaker = (mask & 1) != 0;
    s.mic = (mask & 2) != 0;
    s.camera = (mask & 4) != 0;
    return s;
}

void permissions() {
    const Settings defaults;
    check(defaults.speaker && !defaults.mic && !defaults.camera && !defaults.mirror &&
          defaults.route == "phone", "Default to phone playback only");
    for (int allowed=0; allowed<8; ++allowed) {
        const auto requested = selection(allowed);
        for (int actual=0; actual<8; ++actual) {
            const auto reply = channels(selection(actual), true);
            // An initial grant may omit camera or mic. Reconnect must preserve the grant.
            const bool initial = actual && !(actual & ~allowed) && !((actual ^ allowed) & 1);
            check(sameChannels(reply, requested, true, false) == initial, "Initial grant");
            check(sameChannels(reply, requested, true, true) == (actual && actual == allowed),
                  "Reconnect grant");
            check(!sameChannels(reply, requested, false, false), "Unexpected HD mode");
        }
    }
    for (auto fieldName : {L"camera", L"mic", L"speaker", L"hd"}) {
        auto reply = channels(defaults, false);
        reply.Remove(fieldName);
        check(!sameChannels(reply, defaults, false, false), "Missing channel flag");
        put(reply, fieldName, 0);
        check(!sameChannels(reply, defaults, false, false), "Non-boolean channel flag");
    }
    for (bool mic : {false,true}) for (bool cable : {false,true}) {
        for (const char* mode : {"phone","pc","both"})
            check(validRoute(mode, mic, cable), "Direct audio route");
        check(validRoute("system", mic, cable) == (cable && !mic), "Shared cable exclusion");
        check(!validRoute("unknown", mic, cable), "Unknown audio route");
    }
    std::puts("PASS: channel consent, reconnect and output routes");
}

Caps device(const Str& rear, const Str& front="[]", int revision=1) {
    return Caps(parse("{\"out48\":true,\"in48\":false,\"modesV\":" + std::to_string(revision)
        + ",\"environment\":" + rear + ",\"user\":" + front + "}"));
}

void playbackVolume() {
    PlaybackVolume volume;
    View view;
    auto report = [](int value, bool mute, int ack) {
        Obj result;
        put(result, L"systemVolume", value);
        put(result, L"speakerMuted", mute);
        put(result, L"volumeAck", ack);
        return result;
    };
    check(volume.report(view, report(27, false, 0), 1), "Initial phone volume");
    auto id = volume.submit(view, 17, false, 2, true);
    check(volume.waiting && id > 0, "Startup volume barrier");
    check(!volume.report(view, report(27, false, 0), 3) && view.systemVolume == 17 &&
          volume.waiting, "Stale heartbeat cannot overwrite a new command");
    volume.report(view, report(17, false, id), 4);
    check(!volume.waiting && !volume.refused, "Acknowledged volume");
    id = volume.submit(view, 17, true, 5);
    volume.report(view, report(17, false, id), 6);
    check(volume.refused && volume.waiting, "Unconfirmed mute keeps playback blocked");
    volume.reset(view);
    check(!volume.waiting && !volume.precise && view.systemVolume == -1, "Reconnect reset");
    int n = 99;
    bool muted = true;
    check(PlaybackVolume::key(VK_VOLUME_UP, n, muted) && n == 100 && !muted, "Key upper bound");
    check(PlaybackVolume::key(VK_VOLUME_MUTE, n, muted) && muted && n == 100, "Mute preserves volume");
    std::puts("PASS: volume acknowledgement, stale reports, mute and keyboard");
}

void modes() {
    Settings s = selection(4);
    const Str rear = "[[1280,720,60,12000000],[1920,1080,60,24000000],[3840,2160,30,40000000]]";
    const auto caps = device(rear, "[[1280,720,30,6000000]]");
    check(caps.known && caps.out48 && !caps.in48, "Independent 48 kHz capabilities");
    check(caps.choose(s).h == 1080 && caps.choose(s).fps == 30, "Default rear mode");
    s.lens = "user";
    check(caps.choose(s).h == 720, "Independent front modes");
    s.quality = "1080";
    expectIssue("", [&]{ caps.choose(s); });
    s.lens = "environment";
    s.quality = "fhd60";
    check(caps.choose(s).fps == 60, "Advertised 60 fps mode");
    expectIssue("", [&]{ device("[[1920,1080,60,23999999]]").choose(s); });
    expectIssue("", [&]{ device(rear, "[]", 0).choose(s); });
    s.quality = "uhd30";
    check(caps.choose(s).w == 3840, "Advertised 4K mode");
    s.eco = true;
    expectIssue("", [&]{ caps.choose(s); });
    s.quality = "auto";
    check(caps.choose(s).fps == 15 && caps.choose(s).h == 720, "Low-power cap");
    s.eco = false;
    check(device("[[1920,1080,15,8000000]]").choose(s).fps == 15, "15 fps fallback");
    check(Caps(Obj{}).choose(s).h == 720, "Unknown camera defaults");
    for (const char* invalid : {"[[1,1,1]]","[[8193,1,1,1]]","[[1,0,1,1]]",
                                "[[1,1,481,1]]","[[1,1,1.5,1]]","[[1,1,1,2147483648]]"}) {
        const auto bad = device(rear, invalid);
        check(!bad.known && !bad.extra && bad.lens[0].empty() && bad.lens[1].empty(),
              "Discard partial capability reports");
    }
    Str rows = "[[1280,720,30,6000000]";
    for (int i=1; i<32; ++i) rows += ",[1280,720,30,6000000]";
    check(device(rows + "]").known, "32 camera entries");
    check(!device(rows + ",[1,1,1,1]]").known, "Too many camera entries");
    std::puts("PASS: camera selection, power limits and capability validation");
}

// All parser inputs fit in Wire's existing read buffer. No socket is created.
struct Fixture : Wire {
    explicit Fixture(const Str& data) : Wire(INVALID_SOCKET) {
        check(data.size() <= in.size(), "Fixture exceeds read buffer");
        std::memcpy(in.data(), data.data(), data.size());
        end = data.size();
    }
};

void limits() {
    auto values = parse("{\"good\":100,\"large\":101,\"negative\":-1,\"fraction\":0.5}");
    check(number(values,L"good",-1,100) == 100, "Maximum phone volume");
    for (auto name : {L"large",L"negative",L"fraction",L"missing"})
        check(number(values,name,-1,100) == -1, "Reject invalid volume");
    expectRejection([]{ parse(Str("{}\0{}",5)); });
    check(decode(Str(8192,'A')).size() == 6144 && decode(Str(8193,'A')).empty(),
          "Encoded input limit");
    const Str post = "POST /api/action HTTP/1.1\r\nContent-Length: ";
    check(Fixture(post+"4096\r\n\r\n"+Str(4096,'x')).request().body.size() == 4096,
          "Maximum action size");
    expectRejection([&]{ Fixture(post+"4097\r\n\r\n"+Str(4097,'x')).request(); });
    expectRejection([&]{ Fixture(post+"0\r\ncontent-length: 0\r\n\r\n").request(); });
    expectRejection([]{ Fixture("GET "+Str(2001,'x')+" HTTP/1.1\r\n\r\n").request(); });
    Bytes payload;
    Fixture text(Str("\x81\xfe\x10\x00",4)+Str(4,'\0')+Str(4096,'x'));
    check(text.frame(payload,false)==1 && payload.size()==4096, "Maximum control frame");
    Fixture oversized(Str("\x81\xfe\x10\x01",4)+Str(4,'\0')+Str(4097,'x'));
    expectRejection([&]{ oversized.frame(payload,true); });
    check(oversized.pos==4 && payload.empty(), "Check frame length before reading data");
    const uint8_t pcm[]={0,0,0,0x40,0,0x80};
    check(level(pcm,2)==0 && level(pcm,4)==50 && level(pcm,6)==100, "PCM peak level");
    std::puts("PASS: input bounds, buffered parsers and PCM levels");
}
} // namespace tests

int main() {
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) {
        std::fputs("FAIL: WinRT initialization\n", stderr);
        return 1;
    }
    int result=1;
    try {
        tests::usb();
        tests::permissions();
        tests::playbackVolume();
        tests::modes();
        tests::limits();
        result=0;
    } catch (const std::runtime_error& error) {
        std::fprintf(stderr,"FAIL: %s\n",error.what());
    } catch (...) {
        std::fputs("FAIL: unexpected host exception\n",stderr);
    }
    RoUninitialize();
    return result;
}
