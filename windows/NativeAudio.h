#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

class NativeAudio final {
public:
    using Send = std::function<bool(const std::uint8_t*, std::size_t)>;
    NativeAudio();
    ~NativeAudio();
    NativeAudio(const NativeAudio&) = delete;
    NativeAudio& operator=(const NativeAudio&) = delete;

    // Send runs on the capture thread. Consume/copy the borrowed 10 ms block
    // before returning. A false result stops capture and restores local audio.
    void start(bool speaker, bool mic, bool native, Send send);
    void route(std::string key, bool ready);
    void receive(const std::uint8_t* mono, std::size_t size);
    void mute(bool muted);
    // Set true only when immediately restarting audio in the same approved session.
    void stop(bool keepOutputLease = false);
    bool manualOverride() const;
    bool meterOnly() const;
    std::wstring error() const;
    std::string current() const;
    static bool cable(bool& micAvailable);

private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
