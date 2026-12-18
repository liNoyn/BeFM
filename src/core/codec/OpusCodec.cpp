#include "core/codec/OpusCodec.h"

#include <opus/opus.h>

namespace svc::core::codec {

OpusEncoderWrapper::OpusEncoderWrapper(OpusEncoderConfig const& config) : config_(config) {
    int err  = 0;
    encoder_ = opus_encoder_create(
        static_cast<opus_int32>(config_.sampleRate),
        static_cast<int>(config_.channels),
        OPUS_APPLICATION_VOIP,
        &err
    );
    if (err != OPUS_OK || !encoder_) {
        encoder_ = nullptr;
        return;
    }
    opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(static_cast<opus_int32>(config_.bitrateBps)));
    opus_encoder_ctl(encoder_, OPUS_SET_COMPLEXITY(config_.complexity));
    opus_encoder_ctl(encoder_, OPUS_SET_DTX(config_.enableDtx ? 1 : 0));
    opus_encoder_ctl(encoder_, OPUS_SET_INBAND_FEC(config_.enableFec ? 1 : 0));
    opus_encoder_ctl(encoder_, OPUS_SET_PACKET_LOSS_PERC(5));
    opus_encoder_ctl(encoder_, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
}

OpusEncoderWrapper::~OpusEncoderWrapper() {
    if (encoder_) {
        opus_encoder_destroy(encoder_);
        encoder_ = nullptr;
    }
}

void OpusEncoderWrapper::reconfigure(uint32_t bitrateBps, bool enableDtx) noexcept {
    if (!encoder_) return;
    uint32_t const clamped = (bitrateBps < 6000) ? 6000 : ((bitrateBps > 64000) ? 64000 : bitrateBps);
    config_.bitrateBps     = clamped;
    config_.enableDtx      = enableDtx;
    opus_encoder_ctl(encoder_, OPUS_SET_BITRATE(static_cast<opus_int32>(clamped)));
    opus_encoder_ctl(encoder_, OPUS_SET_DTX(enableDtx ? 1 : 0));
}

std::optional<std::vector<uint8_t>> OpusEncoderWrapper::encode(std::span<float const> pcm) {
    if (!encoder_ || pcm.empty()) return std::nullopt;
    int const frameSize = static_cast<int>(pcm.size() / config_.channels);
    if (frameSize <= 0) return std::nullopt;

    std::vector<uint8_t> out(AudioConstants::kMaxOpusPayloadBytes);
    opus_int32 const     written =
        opus_encode_float(encoder_, pcm.data(), frameSize, out.data(), static_cast<opus_int32>(out.size()));
    if (written <= 0) return std::nullopt;
    out.resize(static_cast<std::size_t>(written));
    return out;
}

OpusDecoderWrapper::OpusDecoderWrapper(uint32_t sampleRate, uint16_t channels) : channels_(channels) {
    int err  = 0;
    decoder_ = opus_decoder_create(static_cast<opus_int32>(sampleRate), static_cast<int>(channels_), &err);
    if (err != OPUS_OK || !decoder_) {
        decoder_ = nullptr;
    }
}

OpusDecoderWrapper::~OpusDecoderWrapper() {
    if (decoder_) {
        opus_decoder_destroy(decoder_);
        decoder_ = nullptr;
    }
}

std::optional<std::vector<float>>
OpusDecoderWrapper::decode(std::span<uint8_t const> opusPayload, uint32_t frameSamples) {
    if (!decoder_ || opusPayload.empty()) return std::nullopt;
    std::vector<float> pcm(static_cast<std::size_t>(frameSamples) * channels_);
    int const          decoded = opus_decode_float(
        decoder_,
        opusPayload.data(),
        static_cast<opus_int32>(opusPayload.size()),
        pcm.data(),
        static_cast<int>(frameSamples),
        0
    );
    if (decoded <= 0) return std::nullopt;
    pcm.resize(static_cast<std::size_t>(decoded) * channels_);
    return pcm;
}

std::optional<std::vector<float>> OpusDecoderWrapper::recover(std::span<uint8_t const> following) {
    if (!decoder_ || following.empty()) return decodePlc();
    constexpr int samples = AudioConstants::kFrameSamples;
    std::vector<float> pcm(samples * channels_);
    // libopus conceals the loss itself when the successor has no in-band FEC.
    auto n = opus_decode_float(decoder_, following.data(), static_cast<opus_int32>(following.size()),
                               pcm.data(), samples, 1);
    if (n <= 0) return decodePlc();
    pcm.resize(static_cast<std::size_t>(n) * channels_);
    return pcm;
}

std::optional<std::vector<float>> OpusDecoderWrapper::decodePlc(uint32_t frameSamples) {
    if (!decoder_) return std::nullopt;
    std::vector<float> pcm(static_cast<std::size_t>(frameSamples) * channels_);
    int const          decoded = opus_decode_float(decoder_, nullptr, 0, pcm.data(), static_cast<int>(frameSamples), 0);
    if (decoded <= 0) return std::nullopt;
    pcm.resize(static_cast<std::size_t>(decoded) * channels_);
    return pcm;
}

} // namespace svc::core::codec
