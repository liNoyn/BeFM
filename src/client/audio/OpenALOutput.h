#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/Types.h"
#include "core/audio/EchoCanceller.h"
#include "core/audio/JitterBuffer.h"
#include "core/codec/OpusCodec.h"

namespace svc::client::audio {

struct ListenerPose {
    core::Vec3f position;
    float       pitchDeg = 0.0f;
    float       yawDeg   = 0.0f;
};

struct SpeakerOverride {
    float volume     = 1.0f; // 0.0 .. 2.0
    bool  localMuted = false;
};

struct ActiveSpeakerInfo {
    core::PlayerId id          = core::kNullUuid;
    bool           whispering  = false;
    bool           inGroup     = false;
};

class OpenALOutput {
public:
    OpenALOutput();
    ~OpenALOutput();

    OpenALOutput(OpenALOutput const&)            = delete;
    OpenALOutput& operator=(OpenALOutput const&) = delete;

    bool start(bool hrtfEnabled = true, std::string const& output = {});
    static std::vector<std::string> deviceNames();
    void stop();
    [[nodiscard]] bool isRunning() const noexcept { return running_.load(); }
    [[nodiscard]] bool isHrtfActive() const noexcept { return hrtfActive_.load(); }

    void setHrtfEnabled(bool enabled);
    void setOutputVolume(float vol) noexcept { outputVolume_.store(vol); }
    void setDeafened(bool deafened) noexcept { deafened_.store(deafened); }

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

    // Push raw mono float32 PCM directly into the static local loopback channel (mic test)
    void pushLoopbackPcm(std::span<float const> monoPcm);

    core::audio::EchoCanceller echo;
    void clearSpeakers();

    [[nodiscard]] std::vector<ActiveSpeakerInfo> getActiveSpeakers() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    void pumpLoop();

    std::atomic<bool>  running_{false};
    std::atomic<bool>  hrtfActive_{false};
    std::atomic<bool>  deafened_{false};
    std::atomic<float> outputVolume_{1.0f};

    std::thread pumpThread_;
};

} // namespace svc::client::audio
