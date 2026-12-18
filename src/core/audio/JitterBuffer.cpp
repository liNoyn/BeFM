#include "core/audio/JitterBuffer.h"

namespace svc::core::audio {

JitterBuffer::JitterBuffer(std::size_t targetDepth, std::size_t maxCapacity)
: targetDepth_(targetDepth == 0 ? 1 : targetDepth),
  maxCapacity_(maxCapacity < targetDepth_ ? targetDepth_ : maxCapacity) {}

PushStatus JitterBuffer::push(uint32_t seq, std::vector<uint8_t> opusPayload, Clock::time_point now) {
    using namespace std::chrono_literals;
    // A returning speaker may start a fresh stream before their audio source expires.
    if (hasNext_ && seq < nextSeq_ && seq <= 3 && now - lastArrival_ >= 750ms) reset();
    if (hasNext_ && seq < nextSeq_) {
        return PushStatus::Late;
    }
    if (frames_.contains(seq)) {
        return PushStatus::Duplicate;
    }
    if (frames_.empty()) firstArrival_ = now;
    lastArrival_ = now;
    frames_.emplace(seq, std::move(opusPayload));

    if (frames_.size() > maxCapacity_) {
        frames_.erase(frames_.begin());
        nextSeq_ = frames_.begin()->first;
        hasNext_ = true;
        return PushStatus::EvictedOldest;
    }
    return PushStatus::Accepted;
}

std::optional<PoppedFrame> JitterBuffer::pop(Clock::time_point now, bool canWait) {
    using namespace std::chrono_literals;
    if (frames_.empty()) {
        // OpenAL can be several frames ahead of the playback cursor.
        if (!canWait) primed_ = false;
        gapSince_.reset();
        return std::nullopt;
    }
    if (!primed_) {
        if (frames_.size() < targetDepth_ && now - firstArrival_ < std::chrono::milliseconds(40)) {
            return std::nullopt;
        }
        primed_  = true;
        hasNext_ = true;
        nextSeq_ = frames_.begin()->first;
    }

    // Give reordered packets one frame to arrive only if playback has headroom.
    auto const first = frames_.begin()->first;
    if (first != nextSeq_ && canWait) {
        if (!gapSince_) gapSince_ = now;
        if (now - *gapSince_ < 20ms) return std::nullopt;
    }
    gapSince_.reset();
    // Limit concealment to 60 ms. Do not play a long synthetic tail after a stall.
    if (first - nextSeq_ > 3 || first - nextSeq_ > maxCapacity_) nextSeq_ = first;
    auto it = frames_.find(nextSeq_);
    if (it != frames_.end()) {
        PoppedFrame out;
        out.sequence    = it->first;
        out.missing     = false;
        out.opusPayload = std::move(it->second);
        frames_.erase(it);
        ++nextSeq_;
        return out;
    }

    // Keep the next packet queued for its own normal decoding pass.
    PoppedFrame missing;
    missing.sequence = nextSeq_;
    missing.missing  = true;
    if (first == nextSeq_ + 1) missing.opusPayload = frames_.begin()->second;
    ++nextSeq_;
    return missing;
}

void JitterBuffer::reset() {
    frames_.clear();
    gapSince_.reset();
    primed_  = false;
    hasNext_ = false;
    nextSeq_ = 0;
}

} // namespace svc::core::audio
