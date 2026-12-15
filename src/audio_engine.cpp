#include "audio_engine.hpp"

#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <share.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kFadeSeconds = 0.008f;
constexpr size_t kRingCapacityFrames = AudioEngine::kMixRate * 6;

void debugLog(const char* fmt, ...) {
    static FILE* file = []() -> FILE* {
        const char* path = std::getenv("PLAYZERO_LOG");
        if (!path || !*path) return nullptr;
        return _fsopen(path, "a", _SH_DENYNO);
    }();
    if (!file) return;
    static std::mutex logMutex;
    std::lock_guard<std::mutex> lk(logMutex);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(file, fmt, args);
    va_end(args);
    std::fputc('\n', file);
    std::fflush(file);
}

std::wstring widenUtf8(const char* s) {
    if (!s || !*s) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, nullptr, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (n <= 0) {
        cp = CP_ACP;
        flags = 0;
        n = MultiByteToWideChar(cp, flags, s, -1, nullptr, 0);
    }
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    if (n > 1) MultiByteToWideChar(cp, flags, s, -1, out.data(), n);
    return out;
}

std::wstring trimWide(std::wstring s) {
    auto isSpace = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n'; };
    size_t a = 0, b = s.size();
    while (a < b && isSpace(s[a])) ++a;
    while (b > a && isSpace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::string findDictionaryValue(AVDictionary* dict, const char* key) {
    if (!dict) return {};
    const AVDictionaryEntry* e = nullptr;
    while ((e = av_dict_iterate(dict, e)) != nullptr) {
        if (e->key && _stricmp(e->key, key) == 0 && e->value) return e->value;
    }
    return {};
}

std::wstring formatAvError(int err) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(err, buf, sizeof(buf));
    return widenUtf8(buf);
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace

struct AudioEngine::Impl {
    struct Command {
        enum Type { Open, Seek } type;
        std::wstring path;
        double seconds = 0.0;
        bool autoPlay = true;
    };

    // ---- public atomics ----
    std::atomic<bool> running{false};
    std::atomic<bool> playing{false};
    std::atomic<bool> ended{false};
    std::atomic<bool> loop{false};
    std::atomic<float> volume{0.80f};
    std::atomic<bool> deviceOk{false};
    std::atomic<double> displayPosition{0.0};
    std::atomic<double> epochBase{0.0};
    std::atomic<uint64_t> epoch{0};
    std::atomic<uint64_t> cmdSerial{0};

    // ---- metadata ----
    mutable std::mutex metaMutex;
    std::wstring filename;
    std::wstring artist;
    std::wstring title;
    std::wstring error;
    uint64_t trackId = 0;
    uint64_t errorSerial = 0;
    double duration = 0.0;
    bool hasFile = false;

    // ---- commands ----
    std::mutex cmdMutex;
    std::deque<Command> commands;
    std::condition_variable decodeWaitCv;
    std::mutex decodeWaitMutex;

    // ---- ring buffer ----
    std::mutex ringMutex;
    std::vector<float> ring = std::vector<float>(kRingCapacityFrames * 2, 0.0f);
    size_t ringHead = 0;
    size_t ringCount = 0;

    // ---- visualization ----
    mutable std::mutex waveMutex;
    std::array<float, kWaveCount> waveRing{};
    size_t waveHead = 0;

    static constexpr size_t kFftSize = 1024;
    std::array<float, kFftSize> fftInput{};
    size_t fftPos = 0;
    float spectrumPeak = 0.0f;
    mutable std::mutex spectrumMutex;
    std::array<float, AudioEngine::kSpectrumBands> spectrum{};

    // ---- threads ----
    std::thread decoderThread;
    std::thread renderThread;

    // ================= ring buffer =================
    void ringReset() {
        {
            std::lock_guard<std::mutex> lk(ringMutex);
            ringHead = 0;
            ringCount = 0;
        }
        decodeWaitCv.notify_all();
    }

    size_t ringRead(float* dst, size_t maxFrames) {
        size_t n = 0;
        {
            std::lock_guard<std::mutex> lk(ringMutex);
            n = std::min(maxFrames, ringCount);
            if (n > 0) {
                size_t first = std::min(n, kRingCapacityFrames - ringHead);
                std::memcpy(dst, &ring[ringHead * 2], first * 2 * sizeof(float));
                if (n > first) {
                    std::memcpy(dst + first * 2, &ring[0], (n - first) * 2 * sizeof(float));
                }
                ringHead = (ringHead + n) % kRingCapacityFrames;
                ringCount -= n;
            }
        }
        if (n > 0) decodeWaitCv.notify_all();
        return n;
    }

    size_t ringFree() {
        std::lock_guard<std::mutex> lk(ringMutex);
        return kRingCapacityFrames - ringCount;
    }

    bool pushSamples(const float* src, size_t frames) {
        const uint64_t mySerial = cmdSerial.load(std::memory_order_acquire);
        while (running.load(std::memory_order_relaxed) && frames > 0) {
            if (cmdSerial.load(std::memory_order_acquire) != mySerial) return false;
            size_t wrote = 0;
            {
                std::lock_guard<std::mutex> lk(ringMutex);
                size_t space = kRingCapacityFrames - ringCount;
                size_t n = std::min(space, frames);
                if (n > 0) {
                    size_t tail = (ringHead + ringCount) % kRingCapacityFrames;
                    size_t first = std::min(n, kRingCapacityFrames - tail);
                    std::memcpy(&ring[tail * 2], src, first * 2 * sizeof(float));
                    if (n > first) {
                        std::memcpy(&ring[0], src + first * 2, (n - first) * 2 * sizeof(float));
                    }
                    ringCount += n;
                    wrote = n;
                }
            }
            if (wrote > 0) {
                src += wrote * 2;
                frames -= wrote;
                continue;
            }
            std::unique_lock<std::mutex> lk(decodeWaitMutex);
            decodeWaitCv.wait_for(lk, std::chrono::milliseconds(4));
        }
        return running.load(std::memory_order_relaxed);
    }

    void pushWave(float v) {
        std::lock_guard<std::mutex> lk(waveMutex);
        waveRing[waveHead] = v;
        waveHead = (waveHead + 1) % kWaveCount;
    }

    void computeSpectrum() {
        constexpr float twoPi = 6.28318530717958647692f;
        constexpr size_t N = kFftSize;
        std::array<float, N> re{};
        std::array<float, N> im{};
        float windowSum = 0.0f;
        for (size_t i = 0; i < N; ++i) {
            const float w = 0.5f - 0.5f * std::cos(twoPi * static_cast<float>(i) / static_cast<float>(N - 1));
            re[i] = fftInput[i] * w;
            windowSum += w;
        }
        for (size_t i = 1, j = 0; i < N; ++i) {
            size_t bit = N >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) {
                std::swap(re[i], re[j]);
                std::swap(im[i], im[j]);
            }
        }
        for (size_t len = 2; len <= N; len <<= 1) {
            const float angle = -twoPi / static_cast<float>(len);
            const float wlenR = std::cos(angle);
            const float wlenI = std::sin(angle);
            for (size_t i = 0; i < N; i += len) {
                float wr = 1.0f;
                float wi = 0.0f;
                for (size_t j = 0; j < len / 2; ++j) {
                    const float ur = re[i + j];
                    const float ui = im[i + j];
                    const float vr = re[i + j + len / 2] * wr - im[i + j + len / 2] * wi;
                    const float vi = re[i + j + len / 2] * wi + im[i + j + len / 2] * wr;
                    re[i + j] = ur + vr;
                    im[i + j] = ui + vi;
                    re[i + j + len / 2] = ur - vr;
                    im[i + j + len / 2] = ui - vi;
                    const float nwr = wr * wlenR - wi * wlenI;
                    wi = wr * wlenI + wi * wlenR;
                    wr = nwr;
                }
            }
        }

        std::array<float, AudioEngine::kSpectrumBands> mags{};
        float framePeak = 0.0f;
        const float binHz = static_cast<float>(kMixRate) / static_cast<float>(N);
        constexpr float fMin = 45.0f;
        constexpr float fMax = 14000.0f;
        constexpr int kBands = AudioEngine::kSpectrumBands;
        for (int b = 0; b < kBands; ++b) {
            const float f0 = fMin * std::pow(fMax / fMin, static_cast<float>(b) / kBands);
            const float f1 = fMin * std::pow(fMax / fMin, static_cast<float>(b + 1) / kBands);
            const int i0 = std::clamp(static_cast<int>(std::floor(f0 / binHz)), 1, static_cast<int>(N / 2 - 1));
            const int i1 = std::clamp(static_cast<int>(std::ceil(f1 / binHz)), i0, static_cast<int>(N / 2 - 1));
            float maxPower = 0.0f;
            for (int k = i0; k <= i1; ++k) {
                const float p = re[k] * re[k] + im[k] * im[k];
                if (p > maxPower) maxPower = p;
            }
            const float mag = (2.0f * std::sqrt(maxPower)) / windowSum;
            mags[static_cast<size_t>(b)] = mag;
            if (mag > framePeak) framePeak = mag;
        }

        std::array<float, kBands> out{};
        constexpr float noiseGate = 0.0012f;
        if (framePeak > noiseGate) {
            // Fast attack / slow release keeps all bands visible across quiet
            // and loud passages while still letting silences flatten out.
            if (framePeak > spectrumPeak) spectrumPeak = framePeak;
            else spectrumPeak = std::max(framePeak, spectrumPeak * 0.94f);
            const float inv = 1.0f / std::max(spectrumPeak, noiseGate);
            for (int b = 0; b < kBands; ++b) {
                const float v = std::clamp(mags[static_cast<size_t>(b)] * inv, 0.0f, 1.0f);
                out[static_cast<size_t>(b)] = std::pow(v, 0.62f);
            }
        } else {
            spectrumPeak *= 0.90f;
            if (spectrumPeak < noiseGate) spectrumPeak = 0.0f;
        }
        {
            std::lock_guard<std::mutex> lk(spectrumMutex);
            spectrum = out;
        }
    }

    void feedSpectrum(float sample) {
        fftInput[fftPos++] = sample;
        if (fftPos == kFftSize) {
            computeSpectrum();
            fftPos = 0;
        }
    }

    // ================= commands =================
    void enqueue(Command c) {
        {
            std::lock_guard<std::mutex> lk(cmdMutex);
            commands.push_back(std::move(c));
        }
        cmdSerial.fetch_add(1, std::memory_order_acq_rel);
        decodeWaitCv.notify_all();
    }

    void enqueueSeek(double seconds) {
        {
            std::lock_guard<std::mutex> lk(cmdMutex);
            if (!commands.empty() && commands.back().type == Command::Seek) {
                commands.back().seconds = seconds;
            } else {
                Command c;
                c.type = Command::Seek;
                c.seconds = seconds;
                commands.push_back(std::move(c));
            }
        }
        cmdSerial.fetch_add(1, std::memory_order_acq_rel);
        decodeWaitCv.notify_all();
    }

    bool popCommand(Command& out) {
        std::lock_guard<std::mutex> lk(cmdMutex);
        if (commands.empty()) return false;
        out = std::move(commands.front());
        commands.pop_front();
        return true;
    }

    // ================= decoder thread =================
    AVFormatContext* fmt = nullptr;
    AVCodecContext* dec = nullptr;
    SwrContext* swr = nullptr;
    int audioStream = -1;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    bool eof = false;
    std::atomic<bool> eofFlag{false};
    std::vector<float> resampleBuf;

    void closeTrack() {
        if (swr) swr_free(&swr);
        if (dec) avcodec_free_context(&dec);
        if (fmt) avformat_close_input(&fmt);
        audioStream = -1;
        eof = false;
        eofFlag.store(false, std::memory_order_release);
    }

    void reportError(const std::wstring& message) {
        debugLog("decoder: error");
        {
            std::lock_guard<std::mutex> lk(metaMutex);
            error = message;
            ++errorSerial;
            hasFile = false;
            artist.clear();
            title.clear();
            duration = 0.0;
        }
        playing.store(false);
        ended.store(false);
        eofFlag.store(false, std::memory_order_release);
        ringReset();
        epochBase.store(0.0);
        displayPosition.store(0.0);
        epoch.fetch_add(1, std::memory_order_acq_rel);
    }

    bool createResampler() {
        if (swr) swr_free(&swr);
        AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
        int r = swr_alloc_set_opts2(&swr,
                                    &outLayout, AV_SAMPLE_FMT_FLT, kMixRate,
                                    &dec->ch_layout, dec->sample_fmt, dec->sample_rate,
                                    0, nullptr);
        if (r < 0) return false;
        r = swr_init(swr);
        if (r < 0) {
            swr_free(&swr);
            return false;
        }
        return true;
    }

    bool convertAndPush(AVFrame* f) {
        if (!swr) return true;
        int maxOut = swr_get_out_samples(swr, f->nb_samples);
        if (maxOut <= 0) return true;
        resampleBuf.resize(static_cast<size_t>(maxOut) * 2);
        uint8_t* out[1] = {reinterpret_cast<uint8_t*>(resampleBuf.data())};
        int got = swr_convert(swr, out, maxOut, const_cast<const uint8_t**>(f->extended_data), f->nb_samples);
        if (got <= 0) return true;
        return pushSamples(resampleBuf.data(), static_cast<size_t>(got));
    }

    bool receiveFrames() {
        const uint64_t serial = cmdSerial.load(std::memory_order_acquire);
        while (running.load(std::memory_order_relaxed)) {
            if (cmdSerial.load(std::memory_order_acquire) != serial) return false;
            int r = avcodec_receive_frame(dec, frame);
            if (r == 0) {
                bool ok = convertAndPush(frame);
                av_frame_unref(frame);
                if (!ok) return false;
            } else if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
                return true;
            } else {
                return true; // skip corrupt input, keep playing what we have
            }
        }
        return false;
    }

    void flushResampler() {
        if (!swr) return;
        for (int guard = 0; guard < 64; ++guard) {
            int maxOut = swr_get_out_samples(swr, 0);
            if (maxOut <= 0) break;
            resampleBuf.resize(static_cast<size_t>(maxOut) * 2);
            uint8_t* out[1] = {reinterpret_cast<uint8_t*>(resampleBuf.data())};
            int got = swr_convert(swr, out, maxOut, nullptr, 0);
            if (got <= 0) break;
            if (!pushSamples(resampleBuf.data(), static_cast<size_t>(got))) break;
        }
    }

    void drainDecoderAtEof() {
        if (dec) {
            avcodec_send_packet(dec, nullptr);
            receiveFrames();
        }
        flushResampler();
        eof = true;
        eofFlag.store(true, std::memory_order_release);
    }

    void decodeNext() {
        if (!fmt || !dec || !pkt) {
            eof = true;
            return;
        }
        int r = av_read_frame(fmt, pkt);
        if (r < 0) {
            drainDecoderAtEof();
            return;
        }
        if (pkt->stream_index == audioStream) {
            int s = avcodec_send_packet(dec, pkt);
            if (s == 0 || s == AVERROR(EAGAIN)) {
                receiveFrames();
            }
        }
        av_packet_unref(pkt);
    }

    void startSeekPipeline(double seconds) {
        // Caller owns fmt/dec/swr and has checked they are non-null.
        int64_t ts = static_cast<int64_t>(std::llround(std::max(0.0, seconds) * AV_TIME_BASE));
        int r = av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
        if (r < 0) {
            // Fall back to stream-specific seek for containers that dislike format-level seeks.
            if (audioStream >= 0 && audioStream < static_cast<int>(fmt->nb_streams)) {
                AVStream* st = fmt->streams[audioStream];
                int64_t streamTs = av_rescale_q(ts, AVRational{1, AV_TIME_BASE}, st->time_base);
                av_seek_frame(fmt, audioStream, streamTs, AVSEEK_FLAG_BACKWARD);
            }
        }
        avcodec_flush_buffers(dec);
        createResampler();
        eof = false;
        eofFlag.store(false, std::memory_order_release);
    }

    void handleOpen(const Command& c) {
        closeTrack();
        ringReset();
        epochBase.store(0.0);
        displayPosition.store(0.0);
        epoch.fetch_add(1, std::memory_order_acq_rel);

        std::string utf8Path = toUtf8(c.path);
        int r = avformat_open_input(&fmt, utf8Path.c_str(), nullptr, nullptr);
        if (r < 0) {
            reportError(L"Cannot open file: " + formatAvError(r));
            return;
        }
        r = avformat_find_stream_info(fmt, nullptr);
        if (r < 0) {
            closeTrack();
            reportError(L"Cannot read audio stream: " + formatAvError(r));
            return;
        }
        const AVCodec* codec = nullptr;
        int si = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
        if (si < 0 || !codec) {
            closeTrack();
            reportError(L"No playable audio stream in this file.");
            return;
        }
        audioStream = si;
        AVStream* st = fmt->streams[si];
        dec = avcodec_alloc_context3(codec);
        if (!dec) {
            closeTrack();
            reportError(L"Out of memory while opening the decoder.");
            return;
        }
        r = avcodec_parameters_to_context(dec, st->codecpar);
        if (r >= 0) r = avcodec_open2(dec, codec, nullptr);
        if (r < 0) {
            closeTrack();
            reportError(L"Cannot start decoder: " + formatAvError(r));
            return;
        }
        dec->pkt_timebase = st->time_base;

        double dur = 0.0;
        if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
            dur = static_cast<double>(fmt->duration) / AV_TIME_BASE;
        } else if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
            dur = static_cast<double>(st->duration) * av_q2d(st->time_base);
        }
        if (!std::isfinite(dur) || dur < 0.0) dur = 0.0;

        std::string artistRaw = findDictionaryValue(fmt->metadata, "artist");
        std::string titleRaw = findDictionaryValue(fmt->metadata, "title");
        if (artistRaw.empty()) artistRaw = findDictionaryValue(st->metadata, "artist");
        if (titleRaw.empty()) titleRaw = findDictionaryValue(st->metadata, "title");
        if (artistRaw.empty()) artistRaw = findDictionaryValue(fmt->metadata, "album_artist");
        if (artistRaw.empty()) artistRaw = findDictionaryValue(fmt->metadata, "author");
        if (titleRaw.empty()) titleRaw = findDictionaryValue(fmt->metadata, "displaytitle");

        if (!createResampler()) {
            closeTrack();
            reportError(L"Unsupported audio sample format.");
            return;
        }

        {
            std::lock_guard<std::mutex> lk(metaMutex);
            artist = trimWide(widenUtf8(artistRaw.c_str()));
            title = trimWide(widenUtf8(titleRaw.c_str()));
            duration = dur;
            hasFile = true;
            error.clear();
        }
        eof = false;
        eofFlag.store(false, std::memory_order_release);
        ended.store(false);
        playing.store(c.autoPlay);
        debugLog("decoder: opened track dur=%.3f autoplay=%d", dur, c.autoPlay ? 1 : 0);
    }

    void handleSeek(double seconds) {
        if (!fmt || !dec) return;
        double dur = 0.0;
        {
            std::lock_guard<std::mutex> lk(metaMutex);
            dur = duration;
        }
        double target = std::max(0.0, seconds);
        if (dur > 0.0) target = std::min(target, dur);
        ringReset();
        epochBase.store(target);
        displayPosition.store(target);
        epoch.fetch_add(1, std::memory_order_acq_rel);
        ended.store(false);
        if (swr) {
            // Discard resampler delay from the old position.
            swr_free(&swr);
        }
        startSeekPipeline(target);
    }

    void loopRestartWithoutFlush() {
        // Append the beginning of the file behind the buffered tail for a gapless loop.
        int r = av_seek_frame(fmt, -1, 0, AVSEEK_FLAG_BACKWARD);
        if (r < 0 && audioStream >= 0 && audioStream < static_cast<int>(fmt->nb_streams)) {
            r = av_seek_frame(fmt, audioStream, 0, AVSEEK_FLAG_BACKWARD);
        }
        if (r < 0) return;
        avcodec_flush_buffers(dec);
        createResampler();
        eof = false;
        eofFlag.store(false, std::memory_order_release);
    }

    void decoderLoop() {
        pkt = av_packet_alloc();
        frame = av_frame_alloc();

        while (running.load(std::memory_order_relaxed)) {
            Command c;
            if (popCommand(c)) {
                if (c.type == Command::Open) {
                    handleOpen(c);
                } else if (c.type == Command::Seek) {
                    handleSeek(c.seconds);
                }
                continue;
            }
            if (!fmt || !dec) {
                std::unique_lock<std::mutex> lk(decodeWaitMutex);
                decodeWaitCv.wait_for(lk, std::chrono::milliseconds(20));
                continue;
            }
            if (eof) {
                if (loop.load(std::memory_order_relaxed)) {
                    loopRestartWithoutFlush();
                    if (eof) {
                        // Seek failed; avoid a hot loop.
                        std::unique_lock<std::mutex> lk(decodeWaitMutex);
                        decodeWaitCv.wait_for(lk, std::chrono::milliseconds(20));
                    }
                } else {
                    std::unique_lock<std::mutex> lk(decodeWaitMutex);
                    decodeWaitCv.wait_for(lk, std::chrono::milliseconds(20));
                }
                continue;
            }
            // Keep the ring mostly full but do not spin when paused.
            if (ringFree() < 4096) {
                std::unique_lock<std::mutex> lk(decodeWaitMutex);
                decodeWaitCv.wait_for(lk, std::chrono::milliseconds(5));
                continue;
            }
            decodeNext();
        }

        closeTrack();
        if (frame) av_frame_free(&frame);
        if (pkt) av_packet_free(&pkt);
    }

    // ================= WASAPI render thread =================
    std::array<float, 1024> renderBuf{}; // max one 1024-frame chunk, reused
    double basePosition = 0.0;
    uint64_t framesSinceEpoch = 0;
    uint64_t lastEpoch = 0;
    float gain = 0.0f;
    float smoothVolume = 0.80f;

    void renderAudioBuffer(float* out, UINT32 frames) {
        uint64_t e = epoch.load(std::memory_order_acquire);
        if (e != lastEpoch) {
            lastEpoch = e;
            basePosition = epochBase.load(std::memory_order_acquire);
            framesSinceEpoch = 0;
            gain = 0.0f;
            debugLog("render: epoch=%llu base=%.3f", (unsigned long long)e, basePosition);
        }

        const bool wantPlay = playing.load(std::memory_order_acquire) && !ended.load(std::memory_order_acquire);
        const float targetGain = wantPlay ? 1.0f : 0.0f;
        const float fadeStep = 1.0f / (kFadeSeconds * static_cast<float>(kMixRate));
        const float targetVol = volume.load(std::memory_order_acquire);
        const double durForWrap = [&]() {
            std::lock_guard<std::mutex> lk(metaMutex);
            return duration;
        }();

        UINT32 written = 0;
        float peakAccum = 0.0f;
        UINT32 processedFrames = 0;
        UINT32 spectrumFed = 0;
        bool stoppedOutput = false;

        while (written < frames) {
            if (stoppedOutput) {
                break;
            }
            // Fade gain toward target before deciding whether we still need samples.
            size_t chunk = std::min<size_t>(frames - written, renderBuf.size() / 2);
            size_t got = 0;
            if (gain > 0.0f || wantPlay) {
                got = ringRead(renderBuf.data(), chunk);
            }
            if (got == 0 && gain <= 0.0f && !wantPlay) {
                stoppedOutput = true;
                break;
            }
            if (got == 0) {
                // Underrun or the decoder has not produced the first samples yet.
                if (wantPlay) {
                    if (eofFlag.load(std::memory_order_acquire) && ringCountIsEmpty()) {
                        debugLog("render: marked ended at pos=%.3f", basePosition + static_cast<double>(framesSinceEpoch) / kMixRate);
                        ended.store(true, std::memory_order_release);
                        playing.store(false, std::memory_order_release);
                    }
                    gain = 0.0f;
                }
                stoppedOutput = true;
                break;
            }

            size_t consumed = 0;
            for (size_t i = 0; i < got; ++i) {
                if (gain < targetGain) gain = std::min(targetGain, gain + fadeStep);
                else if (gain > targetGain) gain = std::max(targetGain, gain - fadeStep);
                smoothVolume += (targetVol - smoothVolume) * 0.002f;

                float l = renderBuf[i * 2] * gain * smoothVolume;
                float r = renderBuf[i * 2 + 1] * gain * smoothVolume;
                out[(written + i) * 2] = l;
                out[(written + i) * 2 + 1] = r;
                float a = std::max(std::fabs(l), std::fabs(r));
                if (a > peakAccum) peakAccum = a;
                ++processedFrames;
                ++framesSinceEpoch;
                consumed = i + 1;
                feedSpectrum(0.5f * (renderBuf[i * 2] + renderBuf[i * 2 + 1]) * gain);
                ++spectrumFed;
                if (gain <= 0.0f && !wantPlay) {
                    // Pause fade completed: do not consume the rest of the buffer.
                    stoppedOutput = true;
                    break;
                }
            }
            written += static_cast<UINT32>(consumed);
            if (stoppedOutput) break;
            if (consumed == 0) break;
        }

        if (written < frames) {
            std::memset(out + written * 2, 0, (frames - written) * 2 * sizeof(float));
        }
        for (; spectrumFed < frames; ++spectrumFed) feedSpectrum(0.0f);

        pushWave(std::min(1.0f, peakAccum * 1.6f));

        // Update the visible position if we actually advanced.
        if (framesSinceEpoch > 0 && (!wantPlay || gain > 0.0f)) {
            double pos = basePosition + static_cast<double>(framesSinceEpoch) / static_cast<double>(kMixRate);
            if (loop.load(std::memory_order_relaxed) && durForWrap > 0.05) {
                pos = std::fmod(pos, durForWrap);
                if (pos < 0.0) pos += durForWrap;
            } else if (durForWrap > 0.0) {
                pos = std::min(pos, durForWrap);
            }
            displayPosition.store(pos, std::memory_order_release);
        }
    }

    bool ringCountIsEmpty() {
        std::lock_guard<std::mutex> lk(ringMutex);
        return ringCount == 0;
    }

    HRESULT renderOneDeviceLoop(HANDLE audioEvent) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                      IID_PPV_ARGS(&enumerator));
        if (FAILED(hr)) { debugLog("wasapi: CoCreate enumerator failed hr=0x%08lx", (unsigned long)hr); return hr; }
        ComPtr<IMMDevice> device;
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr)) { debugLog("wasapi: GetDefaultAudioEndpoint failed hr=0x%08lx", (unsigned long)hr); return hr; }
        ComPtr<IAudioClient> client;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
        if (FAILED(hr)) { debugLog("wasapi: Activate failed hr=0x%08lx", (unsigned long)hr); return hr; }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = kMixRate;
        wfx.wBitsPerSample = 32;
        wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * wfx.wBitsPerSample / 8);
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
        wfx.cbSize = 0;

        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                            AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                            AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags,
                                500000 /* 50 ms */, 0, &wfx, nullptr);
        if (FAILED(hr)) { debugLog("wasapi: Initialize failed hr=0x%08lx", (unsigned long)hr); return hr; }
        hr = client->SetEventHandle(audioEvent);
        if (FAILED(hr)) { debugLog("wasapi: SetEventHandle failed hr=0x%08lx", (unsigned long)hr); return hr; }
        UINT32 bufferFrames = 0;
        hr = client->GetBufferSize(&bufferFrames);
        if (FAILED(hr) || bufferFrames == 0) { debugLog("wasapi: GetBufferSize failed hr=0x%08lx", (unsigned long)hr); return FAILED(hr) ? hr : E_FAIL; }

        ComPtr<IAudioRenderClient> renderClient;
        hr = client->GetService(IID_PPV_ARGS(&renderClient));
        if (FAILED(hr)) { debugLog("wasapi: GetService failed hr=0x%08lx", (unsigned long)hr); return hr; }

        hr = client->Start();
        if (FAILED(hr)) { debugLog("wasapi: Start failed hr=0x%08lx", (unsigned long)hr); return hr; }
        debugLog("wasapi: started bufferFrames=%u", bufferFrames);
        deviceOk.store(true);
        lastEpoch = 0;
        gain = 0.0f;
        framesSinceEpoch = 0;
        basePosition = displayPosition.load();

        HRESULT finalHr = S_OK;
        while (running.load(std::memory_order_relaxed)) {
            DWORD w = WaitForSingleObject(audioEvent, 200);
            if (w == WAIT_OBJECT_0) {
                UINT32 padding = 0;
                HRESULT ph = client->GetCurrentPadding(&padding);
                if (ph == AUDCLNT_E_DEVICE_INVALIDATED) {
                    finalHr = ph;
                    break;
                }
                if (FAILED(ph)) {
                    finalHr = ph;
                    break;
                }
                UINT32 available = bufferFrames > padding ? bufferFrames - padding : 0;
                if (available > 0) {
                    BYTE* buffer = nullptr;
                    HRESULT bh = renderClient->GetBuffer(available, &buffer);
                    if (bh == AUDCLNT_E_DEVICE_INVALIDATED) {
                        finalHr = bh;
                        break;
                    }
                    if (SUCCEEDED(bh) && buffer) {
                        renderAudioBuffer(reinterpret_cast<float*>(buffer), available);
                        renderClient->ReleaseBuffer(available, 0);
                    }
                }
            } else if (w == WAIT_FAILED) {
                break;
            }
        }
        client->Stop();
        deviceOk.store(false);
        debugLog("wasapi: loop ended hr=0x%08lx running=%d", (unsigned long)finalHr, running.load() ? 1 : 0);
        return finalHr;
    }

    // Deterministic silent sink for automated tests / headless environments.
    // Enabled only with PLAYZERO_NULL_AUDIO=1; the normal path is WASAPI.
    void nullRenderLoop() {
        debugLog("render: null-audio test sink");
        deviceOk.store(true);
        lastEpoch = 0;
        gain = 0.0f;
        framesSinceEpoch = 0;
        basePosition = displayPosition.load();
        std::vector<float> buffer(480 * 2, 0.0f);
        auto next = std::chrono::steady_clock::now();
        while (running.load(std::memory_order_relaxed)) {
            renderAudioBuffer(buffer.data(), 480);
            next += std::chrono::milliseconds(10);
            auto now = std::chrono::steady_clock::now();
            if (next < now) next = now;
            std::this_thread::sleep_until(next);
        }
        deviceOk.store(false);
    }

    void renderLoop() {
        debugLog("render: thread start");
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (const char* nullAudio = std::getenv("PLAYZERO_NULL_AUDIO"); nullAudio && *nullAudio && nullAudio[0] != '0') {
            nullRenderLoop();
            CoUninitialize();
            return;
        }
        HANDLE audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (audioEvent) {
            while (running.load(std::memory_order_relaxed)) {
                HRESULT hr = renderOneDeviceLoop(audioEvent);
                if (hr != S_OK && !running.load()) break;
                deviceOk.store(false);
                // Device was removed, invalidated, or absent. Keep trying gently.
                for (int i = 0; i < 25 && running.load(std::memory_order_relaxed); ++i) {
                    Sleep(40);
                }
            }
            CloseHandle(audioEvent);
        }
        CoUninitialize();
    }

    // ================= public helpers =================
    void start() {
        bool expected = false;
        if (!running.compare_exchange_strong(expected, true)) return;
        renderThread = std::thread([this] { renderLoop(); });
        decoderThread = std::thread([this] { decoderLoop(); });
    }

    void shutdown() {
        if (!running.exchange(false)) return;
        decodeWaitCv.notify_all();
        if (renderThread.joinable()) renderThread.join();
        if (decoderThread.joinable()) decoderThread.join();
    }
};

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() { shutdown(); }

void AudioEngine::start() { impl_->start(); }
void AudioEngine::shutdown() { impl_->shutdown(); }

void AudioEngine::openFile(const std::wstring& path, bool autoPlay) {
    if (path.empty()) return;
    std::wstring name = std::filesystem::path(path).filename().wstring();
    if (name.empty()) name = path;
    {
        std::lock_guard<std::mutex> lk(impl_->metaMutex);
        impl_->filename = name;
        impl_->artist.clear();
        impl_->title.clear();
        impl_->error.clear();
        impl_->duration = 0.0;
        impl_->hasFile = false;
        ++impl_->trackId;
    }
    impl_->ended.store(false);
    impl_->playing.store(autoPlay);
    impl_->displayPosition.store(0.0);
    impl_->epochBase.store(0.0);
    Impl::Command c;
    c.type = Impl::Command::Open;
    c.path = path;
    c.autoPlay = autoPlay;
    impl_->enqueue(std::move(c));
}

void AudioEngine::togglePlay() {
    if (impl_->ended.load(std::memory_order_acquire)) {
        impl_->ended.store(false, std::memory_order_release);
        impl_->enqueueSeek(0.0);
        impl_->playing.store(true, std::memory_order_release);
    } else {
        bool now = !impl_->playing.load(std::memory_order_acquire);
        if (now && impl_->ringCountIsEmpty() && impl_->eofFlag.load(std::memory_order_acquire)) {
            impl_->enqueueSeek(0.0);
        }
        impl_->playing.store(now, std::memory_order_release);
    }
    impl_->decodeWaitCv.notify_all();
}

void AudioEngine::play() {
    if (impl_->ended.load(std::memory_order_acquire)) {
        impl_->ended.store(false, std::memory_order_release);
        impl_->enqueueSeek(0.0);
        impl_->playing.store(true, std::memory_order_release);
    } else {
        impl_->playing.store(true, std::memory_order_release);
    }
    impl_->decodeWaitCv.notify_all();
}

void AudioEngine::pause() {
    impl_->playing.store(false, std::memory_order_release);
    impl_->decodeWaitCv.notify_all();
}

void AudioEngine::seek(double seconds) {
    if (!std::isfinite(seconds)) return;
    seconds = std::max(0.0, seconds);
    impl_->ended.store(false, std::memory_order_release);
    {
        double dur = 0.0;
        {
            std::lock_guard<std::mutex> lk(impl_->metaMutex);
            dur = impl_->duration;
        }
        if (dur > 0.0) seconds = std::min(seconds, dur);
    }
    impl_->enqueueSeek(seconds);
}

void AudioEngine::seekRelative(double deltaSeconds) {
    if (!std::isfinite(deltaSeconds)) return;
    double base = impl_->displayPosition.load(std::memory_order_acquire);
    seek(base + deltaSeconds);
}

void AudioEngine::setVolume(float v) {
    if (!std::isfinite(v)) return;
    v = std::clamp(v, 0.0f, 1.0f);
    impl_->volume.store(v, std::memory_order_release);
}

void AudioEngine::setLoop(bool l) {
    impl_->loop.store(l, std::memory_order_release);
    impl_->decodeWaitCv.notify_all();
}

void AudioEngine::toggleLoop() {
    bool old = impl_->loop.load(std::memory_order_acquire);
    setLoop(!old);
}

TrackSnapshot AudioEngine::snapshot() const {
    TrackSnapshot s;
    {
        std::lock_guard<std::mutex> lk(impl_->metaMutex);
        s.filename = impl_->filename;
        s.artist = impl_->artist;
        s.title = impl_->title;
        s.error = impl_->error;
        s.trackId = impl_->trackId;
        s.errorSerial = impl_->errorSerial;
        s.duration = impl_->duration;
        s.hasFile = impl_->hasFile;
    }
    s.position = impl_->displayPosition.load(std::memory_order_acquire);
    s.playing = impl_->playing.load(std::memory_order_acquire);
    s.loop = impl_->loop.load(std::memory_order_acquire);
    s.ended = impl_->ended.load(std::memory_order_acquire);
    s.deviceOk = impl_->deviceOk.load(std::memory_order_acquire);
    s.volume = impl_->volume.load(std::memory_order_acquire);
    return s;
}

void AudioEngine::getWaveform(std::array<float, kWaveCount>& out) const {
    std::lock_guard<std::mutex> lk(impl_->waveMutex);
    for (int i = 0; i < kWaveCount; ++i) {
        out[i] = impl_->waveRing[(impl_->waveHead + static_cast<size_t>(i)) % kWaveCount];
    }
}

void AudioEngine::getSpectrum(std::array<float, kSpectrumBands>& out) const {
    std::lock_guard<std::mutex> lk(impl_->spectrumMutex);
    out = impl_->spectrum;
}
