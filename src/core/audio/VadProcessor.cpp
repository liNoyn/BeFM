#include "core/audio/VadProcessor.h"

#include <algorithm>
#include <cmath>

namespace svc::core::audio {

VadProcessor::VadProcessor(float thresholdDb, uint32_t holdFrames) noexcept
: thresholdDb_(thresholdDb),
  holdFrames_(holdFrames == 0 ? 1 : holdFrames) {}

float VadProcessor::computeRmsDb(std::span<float const> pcm) noexcept {
    if (pcm.empty()) return -120.0f;
    double sumSq = 0.0;
    for (float s : pcm) {
        double const d = static_cast<double>(s);
        sumSq += d * d;
    }
    double const rms = std::sqrt(sumSq / static_cast<double>(pcm.size()));
    if (rms <= 1e-6) return -120.0f;
    return static_cast<float>(std::clamp(20.0 * std::log10(rms), -120.0, 0.0));
}

bool VadProcessor::processFrame(std::span<float const> pcm) noexcept {
    lastLevelDb_ = computeRmsDb(pcm);
    if (lastLevelDb_ >= thresholdDb_) {
        remainingHold_ = holdFrames_;
        return true;
    }
    if (remainingHold_ > 0) {
        --remainingHold_;
        return true;
    }
    return false;
}

void VadProcessor::reset() noexcept {
    remainingHold_ = 0;
    lastLevelDb_   = -120.0f;
}

} // namespace svc::core::audio
