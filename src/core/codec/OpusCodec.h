#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "core/Types.h"

struct OpusEncoder;
struct OpusDecoder;

namespace svc::core::codec {

struct OpusEncoderConfig {
    uint32_t sampleRate  = AudioConstants::kSampleRate;
    uint16_t channels    = AudioConstants::kChannels;
    uint32_t bitrateBps  = AudioConstants::kDefaultBitrateBps;
    bool     enableDtx   = false;
    bool     enableFec   = true;
    int      complexity  = 5;
};

class OpusEncoderWrapper {
public:
    explicit OpusEncoderWrapper(OpusEncoderConfig const& config = {});
    ~OpusEncoderWrapper();

    OpusEncoderWrapper(OpusEncoderWrapper const&)            = delete;
    OpusEncoderWrapper& operator=(OpusEncoderWrapper const&) = delete;

    [[nodiscard]] bool isValid() const noexcept { return encoder_ != nullptr; }

    void reconfigure(uint32_t bitrateBps, bool enableDtx) noexcept;

    [[nodiscard]] std::optional<std::vector<uint8_t>> encode(std::span<float const> pcm);

private:
    OpusEncoder*      encoder_ = nullptr;
    OpusEncoderConfig config_;
};

class OpusDecoderWrapper {
public:
    explicit OpusDecoderWrapper(
        uint32_t sampleRate = AudioConstants::kSampleRate,
        uint16_t channels   = AudioConstants::kChannels
    );
    ~OpusDecoderWrapper();

    OpusDecoderWrapper(OpusDecoderWrapper const&)            = delete;
    OpusDecoderWrapper& operator=(OpusDecoderWrapper const&) = delete;

    [[nodiscard]] bool isValid() const noexcept { return decoder_ != nullptr; }

    [[nodiscard]] std::optional<std::vector<float>> decode(
        std::span<uint8_t const> opusPayload,
        uint32_t                 frameSamples = AudioConstants::kFrameSamples
    );

    // Decode a lost 20 ms frame from its successor, falling back to concealment.
    [[nodiscard]] std::optional<std::vector<float>> recover(std::span<uint8_t const> following);

    [[nodiscard]] std::optional<std::vector<float>> decodePlc(
        uint32_t frameSamples = AudioConstants::kFrameSamples
    );

private:
    OpusDecoder* decoder_  = nullptr;
    uint16_t     channels_ = AudioConstants::kChannels;
};

} // namespace svc::core::codec
