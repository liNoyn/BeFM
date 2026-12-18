#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <span>
#include <vector>

namespace svc::core::audio {

// Real-time low-latency spectral Wiener noise suppressor with low-frequency attenuation.
// Operates at 48kHz mono using 512-sample FFT with 50% Hann overlap-add (256-sample hop).
class NoiseSuppressor {
public:
    static constexpr std::size_t kFftSize = 512;
    static constexpr std::size_t kHopSize = kFftSize / 2;
    static constexpr std::size_t kBins    = kFftSize / 2 + 1;

    NoiseSuppressor();

    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    [[nodiscard]] bool enabled() const noexcept { return enabled_; }

    // Processes mono PCM samples in-place (arbitrary block size, e.g., 960 samples).
    void processInPlace(std::span<float> pcm);
    void reset();

private:
    void processHop();
    static void fft(std::array<std::complex<float>, kFftSize>& data, bool inverse);

    bool enabled_ = true;

    // Rolling minimum of eight averaged spectra, each about 85 ms.
    static constexpr size_t kBlocks = 8, kHops = 16;
    std::array<std::array<float, kBins>, kBlocks> history_{};
    std::array<float, kBins> blockPower_{};
    size_t hops_{};

    // Overlap-add buffers
    std::array<float, kFftSize> window_{};
    std::array<float, kFftSize> inputRing_{};
    std::array<float, kFftSize> outputOverlap_{};
    std::vector<float>          pendingIn_;
    std::vector<float>          pendingOut_;

    // Adaptive noise power spectrum & decision-directed SNR state
    std::array<float, kBins> noisePsd_{};
    std::array<float, kBins> prevGain_{};
    std::array<float, kBins> prevCleanPower_{};
};

} // namespace svc::core::audio
