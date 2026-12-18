#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <span>

namespace svc::core::audio {

// Match direct echoes of recent remote voice frames only. Never use the
// microphone test or other applications' audio as a playback reference.
class EchoCanceller {
    using Clock = std::chrono::steady_clock;
    static constexpr int size = 960;
    struct Reference {
        std::array<float,size> pcm{};
        Clock::time_point time{};
    };
    std::array<Reference, 14> history_{};
    size_t next_{};
    std::mutex mutex_;
    std::atomic<bool> enabled_{false};

public:
    void reset() {
        std::lock_guard lock(mutex_);
        history_ = {};
        next_ = 0;
    }
    void enable(bool value) {
        if (enabled_.exchange(value) != value) reset();
    }
    void playback(std::span<float const> pcm, Clock::time_point now = Clock::now()) {
        if (!enabled_.load() || pcm.size() != size) return;
        std::unique_lock lock(mutex_,std::try_to_lock);
        if (!lock || !enabled_.load()) return;
        auto& dst = history_[next_++ % history_.size()];
        std::copy(pcm.begin(),pcm.end(),dst.pcm.begin());
        dst.time = now;
    }
    void process(std::span<float> mic, Clock::time_point now = Clock::now()) {
        if (!enabled_.load() || mic.size() != size) return;
        decltype(history_) refs;
        {
            std::lock_guard lock(mutex_);
            refs = history_;
        }
        // A delayed frame usually straddles two reference frames. Estimate the
        // delay on a sparse grid, then validate on all samples before subtracting.
        constexpr int block = 240;
        for (int start=0; start<size; start+=block) {
            auto* x = mic.data()+start;
            float xx = 0;
            for (int j=0;j<block;j+=8) xx += x[j]*x[j];
            if (xx < 1e-6f) continue;
            float best = .48f;
            float const* ref = nullptr;
            for (auto const& item : refs) {
                if (item.time == Clock::time_point{} || now < item.time ||
                    now-item.time > std::chrono::milliseconds(300)) continue;
                for (int lag=0;lag<=size-block;++lag) {
                    auto* y = item.pcm.data()+lag;
                    float yy=0,xy=0;
                    for (int j=0;j<block;j+=8) {
                        yy += y[j]*y[j];
                        xy += x[j]*y[j];
                    }
                    if (yy > 1e-6f && xy*xy > best*xx*yy) {
                        best = xy*xy/(xx*yy);
                        ref = y;
                    }
                }
            }
            if (!ref) continue;
            float power=0, energy=0, cross=0;
            for (int j=0;j<block;++j) {
                power += x[j]*x[j];
                energy += ref[j]*ref[j];
                cross += x[j]*ref[j];
            }
            // Keep local speech in double-talk and reject weak coincidences.
            if (energy < 1e-5f || cross*cross < .64f*power*energy) continue;
            float gain = std::clamp(cross/energy,-1.5f,1.5f);
            for (int j=0;j<block;++j)
                x[j] = std::clamp(x[j]-gain*ref[j],-1.f,1.f);
        }
    }
};
}
