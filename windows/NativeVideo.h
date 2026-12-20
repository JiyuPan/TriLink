#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <functional>
#include <string>
#include <vector>

class NativeVideo {
public:
    using PreviewSink = std::function<void(std::vector<uint8_t>&&)>;
    explicit NativeVideo(PreviewSink sink = {});
    ~NativeVideo();
    NativeVideo(const NativeVideo&) = delete;
    NativeVideo& operator=(const NativeVideo&) = delete;

    void start(int width, int height, int fps);
    void stop();
    void submit(int kind, bool key, int turns, const uint8_t* data, size_t size);
    void preview(bool on, int fps = 12);
    void mirror(bool on);
    bool previewOnly();
    int demand() const;
    bool needKey() const;
    std::vector<uint8_t> jpeg() const;
    std::wstring status() const;
    uint64_t frames() const;
    uint64_t drops() const;
    uint64_t errors() const;
    static bool obs();

private:
    struct Impl;
    std::unique_ptr<Impl> p;
};
