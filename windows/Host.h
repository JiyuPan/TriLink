#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <memory>
#include <cstdint>

struct Settings {
    bool speaker=true, mic=false, camera=false, eco=false, aec=true, stable=true, mirror=false;
    std::string lens="environment"; // environment or user
    std::string quality="auto"; // auto,720,1080,ultra,hd60,fhd60,uhd30
    std::string route="phone"; // phone,pc,both,system
};
struct View {
    std::string phase="idle"; // idle,waiting,starting,active,closing
    std::wstring pair, note, videoLabel, capture, videoStatus, specs, cableName, outputName;
    Settings opt;
    bool busy=false, reconnecting=false, native=false, live=false, blocked=false, muted=false, meterOnly=false;
    bool cable=false, obs=false, switching=false, canSwitch=false;
    bool adb=false, micCable=false, checking=false;
    bool volumeLinked=false, speakerMuted=false;
    std::string issue; // setup diagnostics, never include a device ID or path
    int systemVolume=-1, micLevel=0;
    std::string route="phone";
    std::vector<std::string> rear, front; // allowed quality keys, empty = unknown, show auto/720/1080/ultra
};
constexpr UINT HOST_CHANGED=WM_APP+34;
constexpr UINT HOST_PREVIEW=WM_APP+41;
constexpr UINT HOST_EXIT=WM_APP+35; // all workers stopped; destroy window
class Host {
    struct Impl;
    std::unique_ptr<Impl> p;
public:
    explicit Host(HWND hwnd);
    ~Host();
    View view(); // snapshot on HOST_CHANGED, also get once on startup
    void beginUpdate();
    std::shared_ptr<std::vector<uint8_t>> takePreview();
    void recheck();
    void scan(bool popup); // true requests HOST_SPECS
    void connect(Settings settings);
    void channels(Settings cfg);
    void allow(std::wstring pair);
    void stop(); // disconnect, reject, or cancel reconnect
    void route(std::string key);
    void volume(int percent);
    bool volumeKeys();
    void volumeKey(UINT key);
    void mute(bool value);
    void preview(bool enabled);
    void change(const std::string& name, const std::string& value);
    void web(); // enable and launch optional web console
    void shutdown(); // async, HOST_EXIT posted after cleanup
};
constexpr UINT HOST_SPECS=WM_APP+36; // UI shows View.specs (or View.note on failure) if popup requested
