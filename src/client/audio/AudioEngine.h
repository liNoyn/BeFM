#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <unordered_map>
#include <vector>

#include "client/audio/OpenALOutput.h"
#include "core/Types.h"
#include "core/audio/JitterBuffer.h"
#include "core/audio/NoiseSuppressor.h"
#include "core/audio/VadProcessor.h"
#include "core/codec/OpusCodec.h"

namespace svc::client::audio {

class AudioEngine {
public:
    using MicFrameCallback = std::function<void(std::span<float const> monoPcm)>;

    explicit AudioEngine(std::filesystem::path configFile = {});
    ~AudioEngine();

    AudioEngine(AudioEngine const&)            = delete;
    AudioEngine& operator=(AudioEngine const&) = delete;

    bool start(MicFrameCallback onMicFrame, bool hrtfEnabled = true, std::string const& output = {});
    static std::vector<std::string> deviceNames();
    void stop();
    void retryCapture() noexcept;
    [[nodiscard]] bool captureStarting() const noexcept { return captureStarting_.load(); }
    [[nodiscard]] bool isRunning() const noexcept { return running_.load(); }
    [[nodiscard]] bool isUsingOpenAL() const noexcept { return useOpenAL_.load(); }
    [[nodiscard]] bool isHrtfActive() const noexcept { return openal_.isHrtfActive(); }

    [[nodiscard]] bool captureReady() const noexcept { return captureReady_.load(); }
    [[nodiscard]] bool playbackReady() const noexcept {
        return useOpenAL_.load() ? openal_.isRunning() : playbackReady_.load();
    }

    void setCaptureEnabled(bool enabled) noexcept {
        if (captureEnabled_.exchange(enabled) != enabled) resetCapture_.store(true);
    }
    void setUseVad(bool useVad) noexcept {
        if (useVad_.exchange(useVad) != useVad) resetCapture_.store(true);
    }
    void setVadThresholdDb(float db) noexcept { vadThreshold_.store(db); }
    void setNoiseSuppression(bool enabled) noexcept {
        if (noiseSuppressorEnabled_.exchange(enabled) != enabled) resetCapture_.store(true);
    }
    void setEchoCancellation(bool enabled) { openal_.echo.enable(enabled); }
    void setAutoGain(bool enabled) { autoGain_.store(enabled); }
    void setMicGain(float gain) noexcept { micGain_.store(gain); }
    void setOutputVolume(float vol) noexcept;
    void setDeafened(bool deafened) noexcept;
    void setHrtfEnabled(bool enabled);
    void setMicTestEnabled(bool enabled) noexcept {
        if (micTestEnabled_.exchange(enabled) != enabled) resetCapture_.store(true);
    }

    [[nodiscard]] float lastMicLevelDb() const noexcept { return lastMicLevelDb_.load(); }
    [[nodiscard]] bool  isVadTriggered() const noexcept { return vadTriggered_.load(); }

    void updateListenerPose(ListenerPose const& pose);
    void setSpeakerOverride(core::PlayerId const& playerId, SpeakerOverride const& ov);
    [[nodiscard]] SpeakerOverride getSpeakerOverride(core::PlayerId const& playerId) const;

    void pushEntityAudio(
        core::PlayerId const& senderId,
        uint32_t              seq,
        core::Vec3f const&    pos,
        float                 maxDistance,
        bool                  whispering,
        std::vector<uint8_t>  opusPayload
    );

    void pushStaticAudio(core::PlayerId const& senderId, uint32_t seq, std::vector<uint8_t> opusPayload);

    void clearSpeakers();

    [[nodiscard]] std::vector<ActiveSpeakerInfo> getActiveSpeakers() const;

    // Internal callbacks invoked by miniaudio threads
    void onCaptureSamples(float const* samples, uint32_t frameCount);
    void onPlaybackSamples(float* outStereo, uint32_t frameCount);

private:
    struct FallbackChannel {
        core::audio::JitterBuffer       jitter{2, 16};
        core::codec::OpusDecoderWrapper decoder{};
        std::vector<float>              pcmRemainder;
        std::size_t                     pcmOffset   = 0;
        bool                            isSpatial   = true;
        bool                            whispering  = false;
        core::Vec3f                     position{};
        float                           maxDistance = core::AudioConstants::kDefaultVoiceDist;
        uint32_t                        idleFrames  = 0;
    };

    std::filesystem::path const configFile_;
    void runCapture(std::stop_token stop);
    bool captureSession(std::stop_token stop);
    std::atomic<bool> captureStarting_{false};
    std::atomic<bool> retryRequested_{false};
    struct Impl;
    std::unique_ptr<Impl> impl_;

    OpenALOutput               openal_;
    std::atomic<bool>          useOpenAL_{false};
    std::atomic<bool>          running_{false};
    std::atomic<bool>          captureReady_{false};
    std::atomic<bool>          playbackReady_{false};
    std::atomic<bool>          resetCapture_{true};
    std::atomic<float>         vadThreshold_{-50.0f};
    std::deque<float>          fallbackLoopback_;
    std::atomic<bool>          captureEnabled_{false};
    std::atomic<bool>          useVad_{false};
    std::atomic<bool>          vadTriggered_{false};
    std::atomic<bool>          noiseSuppressorEnabled_{true};
    std::atomic<bool>          deafened_{false};
    std::atomic<bool>          micTestEnabled_{false};
    std::atomic<bool> autoGain_{false};
    float correction_ = 1.f;
    std::atomic<float>         micGain_{1.0f};
    std::atomic<float>         outputVolume_{1.0f};
    std::atomic<float>         lastMicLevelDb_{-120.0f};

    MicFrameCallback             onMicFrame_;
    std::vector<float>           captureAccum_;
    core::audio::NoiseSuppressor denoiser_;
    core::audio::VadProcessor    vad_{-50.0f, 13};

    mutable std::mutex                                                      poseMutex_;
    ListenerPose                                                            listenerPose_{};
    mutable std::mutex                                                      fallbackMutex_;
    std::unordered_map<core::PlayerId, FallbackChannel, core::UuidHash>     fallbackSpeakers_;
    std::unordered_map<core::PlayerId, SpeakerOverride, core::UuidHash>     fallbackOverrides_;
};

} // namespace svc::client::audio
