#pragma once

#include "core/Types.h"

namespace svc::capture {

// One packet per 20 ms, sent only over the anonymous pipe to the game.
struct Frame {
    uint64_t startedMs{};
    float samples[core::AudioConstants::kFrameSamples]{};
};

} // namespace svc::capture
