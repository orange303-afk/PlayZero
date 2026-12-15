#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

struct TrackSnapshot {
    std::wstring filename;
    std::wstring artist;
    std::wstring title;
    std::wstring error;
    uint64_t trackId = 0;
    uint64_t errorSerial = 0;
    double duration = 0.0;   // seconds; 0 when unknown / not loaded
    double position = 0.0;   // seconds
    bool hasFile = false;    // a file has been opened successfully
    bool playing = false;
    bool loop = false;
    bool ended = false;
    bool deviceOk = false;
    float volume = 0.8f;
};

// Decodes with FFmpeg on a worker thread and plays through WASAPI shared mode.
class AudioEngine {
public:
    static constexpr int kWaveCount = 96;
    static constexpr int kSpectrumBands = 32;
    static constexpr int kMixRate = 48000;

    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    void start();
    void shutdown();

    void openFile(const std::wstring& path, bool autoPlay = true);
    void togglePlay();
    void play();
    void pause();
    void seek(double seconds);
    void seekRelative(double deltaSeconds);
    void setVolume(float volume);
    void setLoop(bool loop);
    void toggleLoop();

    TrackSnapshot snapshot() const;
    void getWaveform(std::array<float, kWaveCount>& out) const;
    // Normalized log-spaced magnitude bands of the currently rendered signal.
    void getSpectrum(std::array<float, kSpectrumBands>& out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
