// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: the audio sink (include/nxrt/audio_sink.h) on the console's audio output, in place of XAudio2.
// make_xaudio2_sink is the name the runtime asks for its device sink by (services/audio_out.cpp, audio_sink.cpp).
//
// The game's mix arrives through write() and waits in a ring; a thread of the sink's own hands it to sceAudioOutOutput a
// grain (256 frames) at a time, which blocks while the console plays the grain before, so the ring drains at the device's
// rate and queued_frames() follows a real device clock (the audio renderer then paces itself by the queue). The port is the
// system user's main output, 48 kHz 16-bit stereo, as PS5_VulkanTemplate's ps5/src/platform.c opens it; a 5.1 mix is folded
// to stereo here. An empty ring plays silence (an underrun once playback had started).
#include <pthread.h>
#include <chrono>
#include <cstdlib>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include "nxrt/audio_sink.h"
#include "nxrt/log.h"

extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t grain, uint32_t rate, uint32_t format);
int sceAudioOutOutput(int32_t port, const void* samples);
int sceAudioOutClose(int32_t port);
}

namespace nxrt::audio {
namespace {

constexpr uint32_t kGrain = 256;                   // frames per sceAudioOutOutput
constexpr uint32_t kRate = 48000;
constexpr uint32_t kRingFrames = kRate / 4;        // 250 ms of stereo: far more than the renderer keeps queued (~40 ms)
constexpr int kAlreadyInitialised = static_cast<int>(0x8026000e);

class Ps5AudioOut final : public AudioSink {
public:
    ~Ps5AudioOut() override { close(); }

    bool open(uint32_t sample_rate, uint32_t channels) override {
        close();
        if (sample_rate != kRate) NXLOG_W("audio", "ps5: the mix is %u Hz, the output %u Hz: played at the output's rate", sample_rate, kRate);
        const int init = sceAudioOutInit();
        if (init < 0 && init != kAlreadyInitialised) {
            NXLOG_E("audio", "ps5: sceAudioOutInit 0x%08x", static_cast<unsigned>(init));
            return false;
        }
        port_ = sceAudioOutOpen(0xff, 0, 0, kGrain, kRate, 1);   // 1: 16-bit stereo
        if (port_ < 0) {
            NXLOG_E("audio", "ps5: sceAudioOutOpen 0x%08x", static_cast<unsigned>(port_));
            port_ = -1;
            return false;
        }
        channels_ = channels;
        ring_.assign(static_cast<size_t>(kRingFrames) * 2, 0);
        head_ = tail_ = 0;
        started_ = false;
        {
            std::lock_guard<std::mutex> lk(stats_mu_);
            stats_ = SinkStats{};
            stats_.sample_rate = kRate;
        }
        running_.store(true);
        if (pthread_create(&thread_, nullptr, &Ps5AudioOut::thread_main, this) != 0) {
            running_.store(false);
            sceAudioOutClose(port_);
            port_ = -1;
            NXLOG_E("audio", "ps5: no audio thread");
            return false;
        }
        NXLOG_I("audio", "ps5: audio out on port %d, 48 kHz stereo (the mix has %u channels)", port_, channels);
        return true;
    }

    void close() override {
        if (port_ < 0) return;
        running_.store(false);
        pthread_join(thread_, nullptr);
        sceAudioOutClose(port_);
        port_ = -1;
        NXLOG_I("audio", "%s", format_stats(name(), stats()).c_str());
    }

    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        if (port_ < 0 || !pcm) return 0;
        std::lock_guard<std::mutex> lk(ring_mu_);
        const uint32_t room = kRingFrames - 1 - fill_locked();
        const uint32_t take = std::min(frames, room);
        for (uint32_t i = 0; i < take; ++i) {
            const int16_t* f = pcm + static_cast<size_t>(i) * channels_;
            int32_t l = f[0], r = channels_ > 1 ? f[1] : f[0];
            if (channels_ == 6) {   // FL FR FC LFE BL BR: centre and backs folded in at -3 dB, LFE left out
                const int32_t c = f[2] * 181 / 256;
                l = (l + c + f[4] * 181 / 256) * 2 / 3;
                r = (r + c + f[5] * 181 / 256) * 2 / 3;
            }
            ring_[static_cast<size_t>(head_) * 2] = static_cast<int16_t>(std::clamp(l, -32768, 32767));
            ring_[static_cast<size_t>(head_) * 2 + 1] = static_cast<int16_t>(std::clamp(r, -32768, 32767));
            head_ = (head_ + 1) % kRingFrames;
        }
        std::lock_guard<std::mutex> sk(stats_mu_);
        stats_.frames_written += frames;
        stats_.frames_accepted += take;
        stats_.frames_dropped += frames - take;
        stats_.queued_peak_frames = std::max(stats_.queued_peak_frames, fill_locked() + kGrain);
        return take;
    }

    uint32_t queued_frames() override {
        std::lock_guard<std::mutex> lk(ring_mu_);
        return fill_locked() + (started_ ? kGrain : 0);   // plus the grain the device is playing
    }
    bool has_device_clock() const override { return true; }
    const char* name() const override { return "ps5-audioout"; }
    SinkStats stats() override {
        std::lock_guard<std::mutex> lk(stats_mu_);
        return stats_;
    }

private:
    uint32_t fill_locked() const { return (head_ + kRingFrames - tail_) % kRingFrames; }

    static void* thread_main(void* self) {
        static_cast<Ps5AudioOut*>(self)->run();
        return nullptr;
    }
    void run() {
        alignas(64) int16_t grain[kGrain * 2];
        // kar-ns2-ps5-recomp: what the sink hands the console, every 10 s (the summary at close never comes when the game
        // crashes or is closed from the console): grains out, the loudest sample in them (0: the game sent silence), the
        // ring's underruns and drops, and sceAudioOutOutput's errors.
        uint64_t grains = 0, errors = 0;
        int peak = 0, last_error = 0;
        auto next_report = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (running_.load()) {
            uint32_t got = 0;
            {
                std::lock_guard<std::mutex> lk(ring_mu_);
                const uint32_t have = fill_locked();
                got = std::min(have, kGrain);
                for (uint32_t i = 0; i < got; ++i) {
                    grain[i * 2] = ring_[static_cast<size_t>(tail_) * 2];
                    grain[i * 2 + 1] = ring_[static_cast<size_t>(tail_) * 2 + 1];
                    tail_ = (tail_ + 1) % kRingFrames;
                }
                if (got > 0) started_ = true;
                if (started_ && got < kGrain) {
                    std::lock_guard<std::mutex> sk(stats_mu_);
                    ++stats_.underruns;
                }
            }
            if (got < kGrain) std::memset(grain + got * 2, 0, (kGrain - got) * 2 * sizeof(int16_t));
            for (uint32_t i = 0; i < kGrain * 2; ++i) peak = std::max(peak, std::abs(static_cast<int>(grain[i])));
            const int rc = sceAudioOutOutput(port_, grain);   // blocks while the grain before plays
            ++grains;
            if (rc < 0) { ++errors; last_error = rc; }
            if (std::chrono::steady_clock::now() >= next_report) {
                next_report += std::chrono::seconds(10);
                const SinkStats st = stats();
                NXLOG_I("audio", "ps5: %llu grains out, peak %d, %llu errors (last 0x%08x), written %llu frames, dropped %llu, underruns %llu",
                        static_cast<unsigned long long>(grains), peak, static_cast<unsigned long long>(errors),
                        static_cast<unsigned>(last_error), static_cast<unsigned long long>(st.frames_written),
                        static_cast<unsigned long long>(st.frames_dropped), static_cast<unsigned long long>(st.underruns));
                peak = 0;
            }
        }
        sceAudioOutOutput(port_, nullptr);   // wait for the last grain
    }

    int32_t port_ = -1;
    uint32_t channels_ = 2;
    pthread_t thread_{};
    std::atomic<bool> running_{false};
    std::mutex ring_mu_;
    std::vector<int16_t> ring_;
    uint32_t head_ = 0, tail_ = 0;
    bool started_ = false;
    std::mutex stats_mu_;
    SinkStats stats_;
};

}  // namespace

std::shared_ptr<AudioSink> make_xaudio2_sink() { return std::make_shared<Ps5AudioOut>(); }

}  // namespace nxrt::audio
