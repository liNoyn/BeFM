#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include "client/audio/AudioEngine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

#include "core/audio/SpatialMath.h"

namespace svc::client::audio {

struct AudioEngine::Impl {
    std::jthread capture;
    ma_device playbackDevice{};
    bool      playbackInit = false;
};

namespace {

void maPlaybackCallback(ma_device* pDevice, void* pOutput, void const*, ma_uint32 frameCount) {
    auto* engine = static_cast<AudioEngine*>(pDevice->pUserData);
    if (engine && pOutput) {
        engine->onPlaybackSamples(static_cast<float*>(pOutput), frameCount);
    } else if (pOutput) {
        std::memset(pOutput, 0, static_cast<std::size_t>(frameCount) * 2 * sizeof(float));
    }
}

} // namespace

AudioEngine::AudioEngine(std::filesystem::path configFile)
: configFile_(std::move(configFile)), impl_(std::make_unique<Impl>()) {
    captureAccum_.reserve(core::AudioConstants::kFrameSamples * 2);
}

AudioEngine::~AudioEngine() { stop(); }

std::vector<std::string> AudioEngine::deviceNames() {
    std::vector<std::string> names;
    ma_context ctx{};
    if (ma_context_init(nullptr,0,nullptr,&ctx) != MA_SUCCESS) return names;
    ma_device_info* devices{};
    ma_uint32 count{};
    if (ma_context_get_devices(&ctx,nullptr,nullptr,&devices,&count) == MA_SUCCESS)
        for (ma_uint32 i=0;i<count;++i) names.emplace_back(devices[i].name);
    ma_context_uninit(&ctx);
    return names;
}

bool AudioEngine::start(MicFrameCallback onMicFrame, bool hrtfEnabled, std::string const& output) {
    if (running_.load()) return true;
    if (impl_->capture.joinable() || impl_->playbackInit) stop();
    onMicFrame_ = std::move(onMicFrame);
    denoiser_.reset();
    vad_.reset();

#ifdef SVC_MANUAL_AUDIO
    (void)hrtfEnabled;
    (void)output;
    // Host tests drive the real PCM callbacks directly, without opening any devices.
    captureReady_.store(true);
    playbackReady_.store(true);
#else
    auto deviceNotification = [](ma_device_notification const* event) {
        auto* engine = static_cast<AudioEngine*>(event->pDevice->pUserData);
        if (!engine) return;
        auto& available = engine->playbackReady_;
        if (event->type == ma_device_notification_type_stopped) available.store(false);
        if (event->type == ma_device_notification_type_started) available.store(true);
    };

    // 1. Primary 3D playback via OpenAL Soft (with HRTF)
    if (openal_.start(hrtfEnabled,output)) {
        useOpenAL_.store(true);
        openal_.setOutputVolume(outputVolume_.load());
        openal_.setDeafened(deafened_.load());
    } else {
        // Fallback stereo-panned playback via miniaudio
        useOpenAL_.store(false);
        ma_device_config playCfg   = ma_device_config_init(ma_device_type_playback);
        playCfg.playback.format    = ma_format_f32;
        playCfg.playback.channels  = 2;
        playCfg.sampleRate         = core::AudioConstants::kSampleRate;
        playCfg.periodSizeInFrames = core::AudioConstants::kFrameSamples;
        playCfg.dataCallback       = maPlaybackCallback;
        playCfg.notificationCallback = deviceNotification;
        playCfg.pUserData          = this;

        if (ma_device_init(nullptr, &playCfg, &impl_->playbackDevice) == MA_SUCCESS) {
            impl_->playbackInit = true;
            playbackReady_.store(ma_device_start(&impl_->playbackDevice) == MA_SUCCESS);
        }
    }

    retryRequested_.store(false);
    captureStarting_.store(true);
    impl_->capture = std::jthread([this](std::stop_token stop) { runCapture(stop); });
#endif
    bool const ok = playbackReady() || captureReady() || impl_->capture.joinable();
    running_.store(ok);
    return ok;
}

void AudioEngine::retryCapture() noexcept {
    if (running_.load() && !captureReady_.load() && !captureStarting_.load())
        retryRequested_.store(true);
}

void AudioEngine::stop() {
    running_.store(false);
    if (impl_->capture.joinable()) {
        impl_->capture.request_stop();
        impl_->capture.join();
    }
    captureStarting_.store(false);
    captureReady_.store(false);
    playbackReady_.store(false);
    lastMicLevelDb_.store(-120.0f);
    if (impl_->playbackInit) {
        ma_device_uninit(&impl_->playbackDevice);
        impl_->playbackInit = false;
    }
    openal_.stop();
    openal_.echo.reset();
    useOpenAL_.store(false);
    clearSpeakers();
    captureAccum_.clear();
    vadTriggered_.store(false);
}

void AudioEngine::setOutputVolume(float vol) noexcept {
    outputVolume_.store(vol);
    openal_.setOutputVolume(vol);
}

void AudioEngine::setDeafened(bool deafened) noexcept {
    deafened_.store(deafened);
    openal_.setDeafened(deafened);
}

void AudioEngine::setHrtfEnabled(bool enabled) { openal_.setHrtfEnabled(enabled); }

void AudioEngine::updateListenerPose(ListenerPose const& pose) {
    if (useOpenAL_.load()) {
        openal_.updateListenerPose(pose);
    }
    std::lock_guard lock(poseMutex_);
    listenerPose_ = pose;
}

void AudioEngine::setSpeakerOverride(core::PlayerId const& playerId, SpeakerOverride const& ov) {
    openal_.setSpeakerOverride(playerId, ov);
    std::lock_guard lock(fallbackMutex_);
    fallbackOverrides_[playerId] = ov;
}

SpeakerOverride AudioEngine::getSpeakerOverride(core::PlayerId const& playerId) const {
    if (useOpenAL_.load()) return openal_.getSpeakerOverride(playerId);
    std::lock_guard lock(fallbackMutex_);
    if (auto it = fallbackOverrides_.find(playerId); it != fallbackOverrides_.end()) return it->second;
    return {};
}

void AudioEngine::pushEntityAudio(
    core::PlayerId const& senderId,
    uint32_t              seq,
    core::Vec3f const&    pos,
    float                 maxDistance,
    bool                  whispering,
    std::vector<uint8_t>  opusPayload
) {
    if (useOpenAL_.load()) {
        openal_.pushEntityAudio(senderId, seq, pos, maxDistance, whispering, std::move(opusPayload));
        return;
    }
    std::lock_guard lock(fallbackMutex_);
    auto&           ch = fallbackSpeakers_[senderId];
    ch.isSpatial       = true;
    ch.whispering      = whispering;
    ch.position        = pos;
    ch.maxDistance     = maxDistance;
    ch.idleFrames      = 0;
    ch.jitter.push(seq, std::move(opusPayload));
}

void AudioEngine::pushStaticAudio(core::PlayerId const& senderId, uint32_t seq, std::vector<uint8_t> opusPayload) {
    if (useOpenAL_.load()) {
        openal_.pushStaticAudio(senderId, seq, std::move(opusPayload));
        return;
    }
    std::lock_guard lock(fallbackMutex_);
    auto&           ch = fallbackSpeakers_[senderId];
    ch.isSpatial       = false;
    ch.whispering      = false;
    ch.idleFrames      = 0;
    ch.jitter.push(seq, std::move(opusPayload));
}

void AudioEngine::clearSpeakers() {
    openal_.clearSpeakers();
    std::lock_guard lock(fallbackMutex_);
    fallbackSpeakers_.clear();
    fallbackLoopback_.clear();
}

std::vector<ActiveSpeakerInfo> AudioEngine::getActiveSpeakers() const {
    if (useOpenAL_.load()) {
        return openal_.getActiveSpeakers();
    }
    std::vector<ActiveSpeakerInfo> out;
    std::lock_guard                lock(fallbackMutex_);
    for (auto const& [id, ch] : fallbackSpeakers_) {
        if (ch.idleFrames < 18) {
            out.push_back(ActiveSpeakerInfo{id, ch.whispering, !ch.isSpatial});
        }
    }
    return out;
}

void AudioEngine::onCaptureSamples(float const* samples, uint32_t frameCount) {
    // Keep partial test frames and DSP history out of the next transmission.
    if (resetCapture_.exchange(false)) {
        correction_ = 1.f;
        captureAccum_.clear();
        vad_.reset();
        denoiser_.reset();
        vadTriggered_.store(false);
    }
    vad_.setThresholdDb(vadThreshold_.load());
    bool const micTest = micTestEnabled_.load();
    bool const vadMode = useVad_.load();
    bool const capEn   = captureEnabled_.load();

    if (!capEn && !micTest) {
        captureAccum_.clear();
        vadTriggered_.store(false);
        return;
    }

    float const gain = micGain_.load();
    captureAccum_.reserve(captureAccum_.size() + frameCount);
    for (uint32_t i = 0; i < frameCount; ++i) {
        captureAccum_.push_back(std::clamp(samples[i] * gain, -1.0f, 1.0f));
    }

    while (captureAccum_.size() >= core::AudioConstants::kFrameSamples) {
        std::vector<float> frame(
            captureAccum_.begin(),
            captureAccum_.begin() + static_cast<std::ptrdiff_t>(core::AudioConstants::kFrameSamples)
        );
        captureAccum_.erase(
            captureAccum_.begin(),
            captureAccum_.begin() + static_cast<std::ptrdiff_t>(core::AudioConstants::kFrameSamples)
        );

        if (!micTest && !deafened_.load()) openal_.echo.process(frame);
        denoiser_.setEnabled(noiseSuppressorEnabled_.load());
        denoiser_.processInPlace(frame);

        bool const voiceActive = vad_.processFrame(frame);
        // Measure VAD before gain correction so background noise cannot open the gate.
        if (autoGain_.load()) {
            float db = vad_.lastLevelDb();
            if (voiceActive && db > -45.f) {
                float target = std::clamp(std::pow(10.f,(-20.f-db)/20.f),.25f,3.f);
                correction_ += (target-correction_)*(target < correction_ ? .4f : .035f);
            }
            float peak = 0.f;
            for (float x : frame) peak = std::max(peak,std::abs(x));
            correction_ = std::min(correction_,.97f/std::max(.001f,peak));
            for (auto& x : frame) x *= correction_;
        } else correction_ = 1.f;
        lastMicLevelDb_.store(vad_.lastLevelDb());
        vadTriggered_.store(voiceActive);

        if (micTest) {
            if (useOpenAL_.load()) {
                openal_.pushLoopbackPcm(frame);
            } else if (playbackReady() && !deafened_.load()) {
                std::lock_guard lock(fallbackMutex_);
                if (fallbackLoopback_.size() < 8 * core::AudioConstants::kFrameSamples) {
                    fallbackLoopback_.insert(fallbackLoopback_.end(), frame.begin(), frame.end());
                }
            }
            continue;
        }

        bool const shouldTransmit = capEn && !resetCapture_.load() && (!vadMode || voiceActive);
        if (shouldTransmit && onMicFrame_) {
            onMicFrame_(frame);
        }
    }
}

void AudioEngine::onPlaybackSamples(float* outStereo, uint32_t frameCount) {
    std::memset(outStereo, 0, static_cast<std::size_t>(frameCount) * 2 * sizeof(float));
    bool const silent = deafened_.load();

    ListenerPose pose;
    {
        std::lock_guard lock(poseMutex_);
        pose = listenerPose_;
    }

    float const masterVol = silent ? 0.0f : outputVolume_.load();

    std::lock_guard lock(fallbackMutex_);
    if (!micTestEnabled_.load() || silent) fallbackLoopback_.clear();
    for (uint32_t i = 0; i < frameCount && !fallbackLoopback_.empty(); ++i) {
        outStereo[2 * i] = outStereo[2 * i + 1] = fallbackLoopback_.front() * masterVol;
        fallbackLoopback_.pop_front();
    }
    for (auto it = fallbackSpeakers_.begin(); it != fallbackSpeakers_.end();) {
        auto& ch = it->second;

        float speakerVol = 1.0f;
        if (auto ovIt = fallbackOverrides_.find(it->first); ovIt != fallbackOverrides_.end()) {
            speakerVol = ovIt->second.localMuted ? 0.0f : std::clamp(ovIt->second.volume, 0.0f, 2.0f);
        }

        core::audio::StereoGains gains{masterVol * speakerVol, masterVol * speakerVol};
        if (ch.isSpatial) {
            auto const g =
                core::audio::computeStereoSpatialGains(pose.position, pose.yawDeg, ch.position, ch.maxDistance);
            gains.left  = g.left * masterVol * speakerVol;
            gains.right = g.right * masterVol * speakerVol;
        }

        uint32_t written = 0;
        while (written < frameCount) {
            if (ch.pcmOffset >= ch.pcmRemainder.size()) {
                auto popped = ch.jitter.pop();
                if (!popped) {
                    ++ch.idleFrames;
                    break;
                }
                ch.idleFrames = 0;
                auto decoded  = popped->missing ? ch.decoder.recover(popped->opusPayload) : ch.decoder.decode(popped->opusPayload);
                if (!decoded || decoded->empty()) {
                    break;
                }
                if (masterVol > 0 && speakerVol > 0) openal_.echo.playback(*decoded);
                ch.pcmRemainder = std::move(*decoded);
                ch.pcmOffset    = 0;
            }

            std::size_t const avail = ch.pcmRemainder.size() - ch.pcmOffset;
            uint32_t const    take  = static_cast<uint32_t>(std::min<std::size_t>(avail, frameCount - written));

            for (uint32_t i = 0; i < take; ++i) {
                float const s = ch.pcmRemainder[ch.pcmOffset + i];
                outStereo[(written + i) * 2 + 0] += s * gains.left;
                outStereo[(written + i) * 2 + 1] += s * gains.right;
            }
            ch.pcmOffset += take;
            written += take;
        }

        if (ch.idleFrames > 250 && ch.jitter.empty()) {
            it = fallbackSpeakers_.erase(it);
        } else {
            ++it;
        }
    }

    for (uint32_t i = 0; i < frameCount * 2; ++i) {
        outStereo[i] = std::tanh(outStereo[i]);
    }
}

} // namespace svc::client::audio
