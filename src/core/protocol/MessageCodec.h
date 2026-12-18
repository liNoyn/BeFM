#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "core/protocol/Messages.h"

namespace svc::core::protocol {

class MessageCodec {
public:
    // Wire format: [magic:2 ('S','V')][version:1][type:1][body...]
    static constexpr uint8_t kMagic0 = 'S';
    static constexpr uint8_t kMagic1 = 'V';
    static constexpr uint8_t kWireVersion = 1;

    [[nodiscard]] static std::vector<uint8_t>        encode(VoiceMessage const& message);
    [[nodiscard]] static std::optional<VoiceMessage> decode(std::span<uint8_t const> bytes);
};

} // namespace svc::core::protocol
