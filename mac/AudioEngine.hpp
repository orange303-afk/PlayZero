#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

struct TrackSnapshot {
    std::string filename;
    std::string artist;
    std::string title;
    std::string error;
    uint64_t trackId = 0;
    uint64_t errorSerial = 0;
    double duration = 0.0;
    double position = 0.0;
    bool hasFile = false;
    bool playing = false;
    bool loop = false;
    bool ended = false;
    bool deviceOk = false;
    float volume = 0.8f;
};

// FFmpeg decoder + CoreAudio AudioUnit output for the macOS build.
class AudioEngine {
public:
    static constexpr int kSpectrumBands = 32;
    static constexpr int kMixRate = 48000;

    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    void start();
    void shutdown();

    void openFile(const std::string& path, bool autoPlay = true);
    void togglePlay();
    void play();
    void pause();
    void seek(double seconds);
    void seekRelative(double deltaSeconds);
    void setVolume(float volume);
    void setLoop(bool loop);
    void toggleLoop();

    TrackSnapshot snapshot() const;
    void getSpectrum(std::array<float, kSpectrumBands>& out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
