#pragma once

#include <cstdint>
#include <span>

namespace svc::core::audio {

class VadProcessor {
public:
    explicit VadProcessor(float thresholdDb = -50.0f, uint32_t holdFrames = 13) noexcept;

    void setThresholdDb(float db) noexcept { thresholdDb_ = db; }
    void setHoldFrames(uint32_t frames) noexcept { holdFrames_ = frames; }

    [[nodiscard]] float thresholdDb() const noexcept { return thresholdDb_; }
    [[nodiscard]] float lastLevelDb() const noexcept { return lastLevelDb_; }
    [[nodiscard]] bool  isVoiceActive() const noexcept { return remainingHold_ > 0; }

    // Processes one 20ms mono PCM frame and returns whether voice is active.
    [[nodiscard]] bool processFrame(std::span<float const> pcm) noexcept;
    void               reset() noexcept;

    [[nodiscard]] static float computeRmsDb(std::span<float const> pcm) noexcept;

private:
    float    thresholdDb_;
    uint32_t holdFrames_;
    uint32_t remainingHold_ = 0;
    float    lastLevelDb_   = -120.0f;
};

} // namespace svc::core::audio
