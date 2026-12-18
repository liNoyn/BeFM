#include "core/audio/NoiseSuppressor.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace svc::core::audio {

NoiseSuppressor::NoiseSuppressor() {
    // Periodic sqrt-Hann window for perfect COLA reconstruction at 50% overlap
    for (std::size_t i = 0; i < kFftSize; ++i) {
        float const hann = 0.5f * (1.0f - std::cos(2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(kFftSize)));
        window_[i]       = std::sqrt(hann);
    }
    reset();
}

void NoiseSuppressor::reset() {
    hops_ = 0;
    blockPower_.fill(0.f);
    inputRing_.fill(0.0f);
    outputOverlap_.fill(0.0f);
    pendingIn_.clear();
    pendingOut_.clear();
    noisePsd_.fill(1e-6f);
    prevGain_.fill(1.0f);
    prevCleanPower_.fill(0.0f);
}

void NoiseSuppressor::fft(std::array<std::complex<float>, kFftSize>& data, bool inverse) {
    // Bit-reversal permutation
    for (std::size_t i = 1, j = 0; i < kFftSize; ++i) {
        std::size_t bit = kFftSize >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }

    float const sign = inverse ? 1.0f : -1.0f;
    for (std::size_t len = 2; len <= kFftSize; len <<= 1) {
        float const               ang = sign * 2.0f * std::numbers::pi_v<float> / static_cast<float>(len);
        std::complex<float> const wlen(std::cos(ang), std::sin(ang));
        for (std::size_t i = 0; i < kFftSize; i += len) {
            std::complex<float> w(1.0f, 0.0f);
            for (std::size_t j = 0; j < len / 2; ++j) {
                auto const u          = data[i + j];
                auto const v          = data[i + j + len / 2] * w;
                data[i + j]           = u + v;
                data[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }

    if (inverse) {
        float const invN = 1.0f / static_cast<float>(kFftSize);
        for (auto& c : data) c *= invN;
    }
}

void NoiseSuppressor::processHop() {
    std::array<std::complex<float>, kFftSize> spec{};
    for (std::size_t i = 0; i < kFftSize; ++i) {
        spec[i] = {inputRing_[i] * window_[i], 0.0f};
    }

    fft(spec, false);

    // Estimate the stationary floor from the quietest recent block per bin.
    // Avoid treating a loud first PTT syllable as the entire noise profile.
    constexpr float kAlphaDd = .78f, kGainFloor = .12f, kOverSub = 1.15f;
    // A broad, simultaneous high-frequency spike is characteristic of a click.
    // Limit just the attack. Leave voiced, narrow-band onsets alone.
    float high = 0;
    int peaks = 0;
    for (size_t k = 64; k < 192; ++k) {
        float power = std::norm(spec[k]);
        high += power;
        if (power > std::max(.02f, noisePsd_[k]*12)) ++peaks;
    }
    float const transient = peaks > 95 && high > 25.f ? .42f : 1.f;
    ++hops_;
    for (std::size_t k = 0; k < kBins; ++k) {
        float const power = std::norm(spec[k]);
        blockPower_[k] += power / kHops;
        if (hops_ % kHops == 0) {
            auto blocks = hops_ / kHops;
            history_[(blocks-1)%kBlocks][k] = blockPower_[k];
            float low = blockPower_[k];
            blockPower_[k] = 0;
            for (size_t j = 0; j < std::min(blocks,kBlocks); ++j)
                low = std::min(low,history_[j][k]);
            float const target = std::max(1e-9f, 1.3f*low);
            // At PTT startup the first window can contain only speech. Collect
            // several minima around the voice fundamentals before learning noise.
            if (blocks >= 4 || k < 2 || k >= 12)
                noisePsd_[k] += (target < noisePsd_[k] ? .8f : .22f)*(target-noisePsd_[k]);
        }

        float const postSnr  = power / noisePsd_[k];
        float const priorSnr = kAlphaDd * (prevCleanPower_[k] / noisePsd_[k])
                             + (1.0f - kAlphaDd) * std::max(postSnr - 1.0f, 0.0f);

        float const wiener = priorSnr / (priorSnr + kOverSub);
        float const gain   = std::clamp(wiener, kGainFloor, 1.0f);

        // Smooth gain transitions slightly
        float const smoothGain = 0.35f * prevGain_[k] + 0.65f * gain;
        prevGain_[k]           = smoothGain;
        prevCleanPower_[k]     = smoothGain * smoothGain * power;

        spec[k] *= transient * smoothGain * (k == 0 ? .35f : k == 1 ? .92f : 1.f);
        if (k > 0 && k < kBins - 1) {
            spec[kFftSize - k] = std::conj(spec[k]);
        }
    }

    fft(spec, true);

    for (std::size_t i = 0; i < kFftSize; ++i) {
        outputOverlap_[i] += spec[i].real() * window_[i];
    }

    // Emit first kHopSize samples and shift overlap buffer
    pendingOut_.insert(pendingOut_.end(), outputOverlap_.begin(), outputOverlap_.begin() + kHopSize);
    std::copy(outputOverlap_.begin() + kHopSize, outputOverlap_.end(), outputOverlap_.begin());
    std::fill(outputOverlap_.begin() + kHopSize, outputOverlap_.end(), 0.0f);
}

void NoiseSuppressor::processInPlace(std::span<float> pcm) {
    if (!enabled_ || pcm.empty()) return;

    pendingIn_.insert(pendingIn_.end(), pcm.begin(), pcm.end());

    // Process all complete 256-sample hops
    std::size_t consumed = 0;
    while (pendingIn_.size() - consumed >= kHopSize) {
        std::copy(inputRing_.begin() + kHopSize, inputRing_.end(), inputRing_.begin());
        std::copy(
            pendingIn_.begin() + static_cast<std::ptrdiff_t>(consumed),
            pendingIn_.begin() + static_cast<std::ptrdiff_t>(consumed + kHopSize),
            inputRing_.begin() + kHopSize
        );
        consumed += kHopSize;
        processHop();
    }
    if (consumed > 0) {
        pendingIn_.erase(pendingIn_.begin(), pendingIn_.begin() + static_cast<std::ptrdiff_t>(consumed));
    }

    // Copy denoised samples back (pad leading latency with zeros on first frame)
    if (pendingOut_.size() >= pcm.size()) {
        std::copy(pendingOut_.begin(), pendingOut_.begin() + static_cast<std::ptrdiff_t>(pcm.size()), pcm.begin());
        pendingOut_.erase(pendingOut_.begin(), pendingOut_.begin() + static_cast<std::ptrdiff_t>(pcm.size()));
    } else {
        std::size_t const pad = pcm.size() - pendingOut_.size();
        std::fill(pcm.begin(), pcm.begin() + static_cast<std::ptrdiff_t>(pad), 0.0f);
        std::copy(pendingOut_.begin(), pendingOut_.end(), pcm.begin() + static_cast<std::ptrdiff_t>(pad));
        pendingOut_.clear();
    }
}

} // namespace svc::core::audio
