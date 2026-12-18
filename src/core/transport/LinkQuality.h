#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>

namespace svc::core::transport {
// One observation per two-second relay probe. Loss applies to round trips,
// not individual voice packets. Ignore repeated acknowledgements.
struct LinkQuality {
    int rttMs = -1;
    int samples = 0;
    uint32_t history = 0;

    void record(int ms) {
        history = ((history << 1) | (ms < 0 ? 1u : 0u)) & 0xffffu;
        samples = std::min(16,samples+1);
        rttMs = ms;
    }
    int loss() const { return samples ? std::popcount(history)*100/samples : 0; }
    uint32_t bitrate(uint32_t ceiling) const {
        if (samples < 4 || loss() < 10) return ceiling;
        auto reduced = ceiling * (loss() >= 25 ? 60u : 80u) / 100;
        return std::min(ceiling,std::max(12000u,reduced));
    }
};
}
