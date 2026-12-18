#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace svc::core::audio {

enum class PushStatus {
    Accepted,
    Duplicate,
    Late,
    EvictedOldest,
};

struct PoppedFrame {
    uint32_t             sequence = 0;
    bool                 missing  = false; // For gaps, payload is the following packet for FEC, or empty for PLC.
    std::vector<uint8_t> opusPayload;
};

class JitterBuffer {
public:
    explicit JitterBuffer(std::size_t targetDepth = 2, std::size_t maxCapacity = 16);

    using Clock = std::chrono::steady_clock;
    PushStatus push(uint32_t seq, std::vector<uint8_t> opusPayload, Clock::time_point now = Clock::now());
    std::optional<PoppedFrame> pop(Clock::time_point now = Clock::now(), bool canWait = false);
    void                       reset();

    [[nodiscard]] std::size_t size() const noexcept { return frames_.size(); }
    [[nodiscard]] bool        empty() const noexcept { return frames_.empty(); }

private:
    Clock::time_point firstArrival_{};
    Clock::time_point lastArrival_{};
    std::optional<Clock::time_point> gapSince_;
    std::size_t                            targetDepth_;
    std::size_t                            maxCapacity_;
    bool                                   primed_  = false;
    bool                                   hasNext_ = false;
    uint32_t                               nextSeq_ = 0;
    std::map<uint32_t, std::vector<uint8_t>> frames_;
};

} // namespace svc::core::audio
