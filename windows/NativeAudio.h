#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class NativeAudio final {
public:
    using Send = std::function<bool(const std::uint8_t*, std::size_t)>;
    using VolumeChanged = std::function<void(int percent, bool muted, bool opening)>;
    using EndBurst = std::function<bool()>;
    using OutputChanged = std::function<void()>;
    NativeAudio();
    ~NativeAudio();
    NativeAudio(const NativeAudio&) = delete;
    NativeAudio& operator=(const NativeAudio&) = delete;

    // Send runs on the capture thread. Consume/copy the borrowed 10 ms block
    // before returning. A false result stops capture and restores local audio.
    // VolumeChanged also runs on the capture thread. Linking is opt-in and
    // begins only after the phone has reported a valid starting volume.
    void start(bool speaker, bool mic, bool native, Send send,
               VolumeChanged changed = {}, int initialPercent = -1, bool initialMuted = false,
               EndBurst endBurst = {}, OutputChanged outputChanged = {});
    void volume(int percent, bool muted);
    bool volumeLinked() const;
    void route(std::string key, bool ready, bool explicitChoice = false);
    void receive(const std::uint8_t* mono, std::size_t size);
    void mute(bool muted);
    // Set true only when immediately restarting audio in the same approved session.
    void stop(bool keepOutputLease = false);
    bool manualOverride() const;
    bool meterOnly() const;
    std::wstring error() const;
    std::string current() const;
    std::wstring outputName() const;
    static bool cable(bool& micAvailable, std::wstring* label = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
