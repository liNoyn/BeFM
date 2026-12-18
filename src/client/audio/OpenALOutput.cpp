#include "client/audio/OpenALOutput.h"

#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#if defined(_WIN32) && !defined(SVC_MANUAL_AUDIO)
#include <filesystem>
#include <windows.h>
extern "C" IMAGE_DOS_HEADER __ImageBase;
#endif

#include "core/audio/SpatialMath.h"

namespace svc::client::audio {

namespace {

// Resolve the delay-loaded dependency from the mod directory before calling AL.
// Fail over to miniaudio when no compatible local runtime is installed.
bool runtimeAvailable() {
#if defined(_WIN32) && !defined(SVC_MANUAL_AUDIO)
    static const bool available = [] {
        wchar_t path[32768];
        auto len = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase),path,std::size(path));
        if (!len || len == std::size(path)) return false;
        auto dll = std::filesystem::path(path).parent_path() / L"OpenAL32.dll";
        auto mod = LoadLibraryExW(dll.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) return false;
        // Keep one process-lifetime reference for the delay import table.
        return GetModuleHandleW(L"OpenAL32.dll") == mod && GetProcAddress(mod,"alcOpenDevice") != nullptr;
    }();
    return available;
#else
    return true;
#endif
}

constexpr core::PlayerId kLoopbackId = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFE,
};

constexpr std::size_t kMaxQueuedBuffers = 12;

std::vector<int16_t> floatToInt16(std::span<float const> pcm) {
    std::vector<int16_t> out(pcm.size());
    for (std::size_t i = 0; i < pcm.size(); ++i) {
        float const clamped = std::clamp(pcm[i], -1.0f, 1.0f);
        out[i]              = static_cast<int16_t>(std::lrint(clamped * 32767.0f));
    }
    return out;
}

} // namespace

struct OpenALOutput::Impl {
    ALCdevice*  device  = nullptr;
    ALCcontext* context = nullptr;

    struct SpeakerSource {
        ALuint                          source = 0;
        core::audio::JitterBuffer       jitter{2, 16};
        core::codec::OpusDecoderWrapper decoder{};
        std::deque<std::vector<float>>  rawPcmQueue;
        bool                            isSpatial   = true;
        bool                            isLoopback  = false;
        bool                            whispering  = false;
        core::Vec3f                     position{};
        float                           maxDistance = core::AudioConstants::kDefaultVoiceDist;
        std::chrono::steady_clock::time_point lastActive{};
    };

    mutable std::mutex                                              mutex;
    ListenerPose                                                    pose{};
    std::unordered_map<core::PlayerId, SpeakerSource, core::UuidHash> sources;
    std::unordered_map<core::PlayerId, SpeakerOverride, core::UuidHash> overrides;

    void destroySource(SpeakerSource& s) {
        if (s.source == 0) return;
        alSourceStop(s.source);
        ALint queued = 0;
        alGetSourcei(s.source, AL_BUFFERS_QUEUED, &queued);
        while (queued-- > 0) {
            ALuint buf = 0;
            alSourceUnqueueBuffers(s.source, 1, &buf);
            if (buf != 0) alDeleteBuffers(1, &buf);
        }
        alDeleteSources(1, &s.source);
        s.source = 0;
    }

    void ensureSourceCreated(SpeakerSource& s) {
        if (s.source != 0) return;
        alGenSources(1, &s.source);
        alSourcef(s.source, AL_REFERENCE_DISTANCE, 1.0f);
        alSourcef(s.source, AL_ROLLOFF_FACTOR, 1.0f);
    }

    void reclaimProcessedBuffers(ALuint source) {
        ALint processed = 0;
        alGetSourcei(source, AL_BUFFERS_PROCESSED, &processed);
        while (processed-- > 0) {
            ALuint buf = 0;
            alSourceUnqueueBuffers(source, 1, &buf);
            if (buf != 0) alDeleteBuffers(1, &buf);
        }
    }

    void queuePcm(ALuint source, std::span<float const> pcm) {
        if (source == 0 || pcm.empty()) return;
        reclaimProcessedBuffers(source);

        ALint queued = 0;
        alGetSourcei(source, AL_BUFFERS_QUEUED, &queued);
        if (static_cast<std::size_t>(queued) >= kMaxQueuedBuffers) return;

        auto   s16 = floatToInt16(pcm);
        ALuint buf = 0;
        alGenBuffers(1, &buf);
        alBufferData(
            buf,
            AL_FORMAT_MONO16,
            s16.data(),
            static_cast<ALsizei>(s16.size() * sizeof(int16_t)),
            static_cast<ALsizei>(core::AudioConstants::kSampleRate)
        );
        alSourceQueueBuffers(source, 1, &buf);

        ALint state = 0;
        alGetSourcei(source, AL_SOURCE_STATE, &state);
        if (state != AL_PLAYING) {
            alSourcePlay(source);
        }
    }
};

OpenALOutput::OpenALOutput() : impl_(std::make_unique<Impl>()) {}

OpenALOutput::~OpenALOutput() { stop(); }

std::vector<std::string> OpenALOutput::deviceNames() {
    std::vector<std::string> names;
    if (runtimeAvailable() && alcIsExtensionPresent(nullptr,"ALC_ENUMERATE_ALL_EXT")) {
        auto list = alcGetString(nullptr,ALC_ALL_DEVICES_SPECIFIER);
        while (list && *list) {
            names.emplace_back(list);
            list += names.back().size()+1;
        }
    }
    return names;
}

bool OpenALOutput::start(bool hrtfEnabled, std::string const& output) {
    if (running_.load()) return true;
    if (!runtimeAvailable()) return false;

    impl_->device = alcOpenDevice(output.empty() ? nullptr : output.c_str());
    if (!impl_->device && !output.empty()) impl_->device = alcOpenDevice(nullptr);
    if (!impl_->device) return false;

    ALCint attrs[] = {
        ALC_FREQUENCY,
        static_cast<ALCint>(core::AudioConstants::kSampleRate),
        ALC_HRTF_SOFT,
        hrtfEnabled ? ALC_TRUE : ALC_FALSE,
        0,
    };

    impl_->context = alcCreateContext(impl_->device, attrs);
    if (!impl_->context) {
        // Fallback without HRTF attrs
        impl_->context = alcCreateContext(impl_->device, nullptr);
    }
    if (!impl_->context) {
        alcCloseDevice(impl_->device);
        impl_->device = nullptr;
        return false;
    }

    if (!alcMakeContextCurrent(impl_->context)) {
        alcDestroyContext(impl_->context);
        alcCloseDevice(impl_->device);
        impl_->context = nullptr;
        impl_->device  = nullptr;
        return false;
    }

    alDistanceModel(AL_LINEAR_DISTANCE_CLAMPED);

    ALCint hrtfStatus = ALC_FALSE;
    alcGetIntegerv(impl_->device, ALC_HRTF_SOFT, 1, &hrtfStatus);
    hrtfActive_.store(hrtfStatus == ALC_TRUE);

    // Release context from caller thread so pumpThread_ can own it exclusively
    alcMakeContextCurrent(nullptr);

    running_.store(true);
    pumpThread_ = std::thread([this] { pumpLoop(); });
    return true;
}

void OpenALOutput::stop() {
    running_.store(false);
    if (pumpThread_.joinable()) {
        pumpThread_.join();
    }
    if (impl_->context) {
        alcMakeContextCurrent(impl_->context);
        {
            std::lock_guard lock(impl_->mutex);
            for (auto& [_, src] : impl_->sources) {
                impl_->destroySource(src);
            }
            impl_->sources.clear();
        }
        alcMakeContextCurrent(nullptr);
        alcDestroyContext(impl_->context);
        impl_->context = nullptr;
    }
    if (impl_->device) {
        alcCloseDevice(impl_->device);
        impl_->device = nullptr;
    }
    hrtfActive_.store(false);
}

void OpenALOutput::setHrtfEnabled(bool enabled) {
    std::lock_guard lock(impl_->mutex);
    if (!running_.load() || !impl_->device || hrtfActive_.load() == enabled) return;
    auto resetFn = reinterpret_cast<LPALCRESETDEVICESOFT>(alcGetProcAddress(impl_->device, "alcResetDeviceSOFT"));
    if (!resetFn) return;

    ALCint attrs[] = {
        ALC_HRTF_SOFT,
        enabled ? ALC_TRUE : ALC_FALSE,
        0,
    };
    if (resetFn(impl_->device, attrs) == ALC_TRUE) {
        ALCint hrtfStatus = ALC_FALSE;
        alcGetIntegerv(impl_->device, ALC_HRTF_SOFT, 1, &hrtfStatus);
        hrtfActive_.store(hrtfStatus == ALC_TRUE);
    }
}

void OpenALOutput::updateListenerPose(ListenerPose const& pose) {
    std::lock_guard lock(impl_->mutex);
    impl_->pose = pose;
}

void OpenALOutput::setSpeakerOverride(core::PlayerId const& playerId, SpeakerOverride const& ov) {
    std::lock_guard lock(impl_->mutex);
    impl_->overrides[playerId] = ov;
}

SpeakerOverride OpenALOutput::getSpeakerOverride(core::PlayerId const& playerId) const {
    std::lock_guard lock(impl_->mutex);
    if (auto it = impl_->overrides.find(playerId); it != impl_->overrides.end()) {
        return it->second;
    }
    return {};
}

void OpenALOutput::pushEntityAudio(
    core::PlayerId const& senderId,
    uint32_t              seq,
    core::Vec3f const&    pos,
    float                 maxDistance,
    bool                  whispering,
    std::vector<uint8_t>  opusPayload
) {
    std::lock_guard lock(impl_->mutex);
    auto&           s = impl_->sources[senderId];
    s.isSpatial       = true;
    s.isLoopback      = false;
    s.whispering      = whispering;
    s.position        = pos;
    s.maxDistance     = maxDistance;
    s.lastActive      = std::chrono::steady_clock::now();
    s.jitter.push(seq, std::move(opusPayload));
}

void OpenALOutput::pushStaticAudio(core::PlayerId const& senderId, uint32_t seq, std::vector<uint8_t> opusPayload) {
    std::lock_guard lock(impl_->mutex);
    auto&           s = impl_->sources[senderId];
    s.isSpatial       = false;
    s.isLoopback      = false;
    s.whispering      = false;
    s.lastActive      = std::chrono::steady_clock::now();
    s.jitter.push(seq, std::move(opusPayload));
}

void OpenALOutput::pushLoopbackPcm(std::span<float const> monoPcm) {
    if (monoPcm.empty()) return;
    std::lock_guard lock(impl_->mutex);
    auto&           s = impl_->sources[kLoopbackId];
    s.isSpatial       = false;
    s.isLoopback      = true;
    s.lastActive      = std::chrono::steady_clock::now();
    if (s.rawPcmQueue.size() < 8) {
        s.rawPcmQueue.emplace_back(monoPcm.begin(), monoPcm.end());
    }
}

void OpenALOutput::clearSpeakers() {
    std::lock_guard lock(impl_->mutex);
    for (auto& [_, s] : impl_->sources) {
        s.jitter.reset();
        s.rawPcmQueue.clear();
    }
}

std::vector<ActiveSpeakerInfo> OpenALOutput::getActiveSpeakers() const {
    std::vector<ActiveSpeakerInfo> out;
    auto const                     now = std::chrono::steady_clock::now();
    std::lock_guard                lock(impl_->mutex);
    for (auto const& [id, s] : impl_->sources) {
        if (s.isLoopback) continue;
        if (now - s.lastActive < std::chrono::milliseconds(350)) {
            out.push_back(ActiveSpeakerInfo{id, s.whispering, !s.isSpatial});
        }
    }
    return out;
}

void OpenALOutput::pumpLoop() {
    if (!alcMakeContextCurrent(impl_->context)) {
        running_.store(false);
        return;
    }

    bool const detectDisconnect = alcIsExtensionPresent(impl_->device, "ALC_EXT_disconnect") == ALC_TRUE;
    while (running_.load()) {
        if (detectDisconnect) {
            ALCint connected = ALC_TRUE;
            alcGetIntegerv(impl_->device, ALC_CONNECTED, 1, &connected);
            if (connected == ALC_FALSE) {
                running_.store(false);
                break;
            }
        }
        auto const now       = std::chrono::steady_clock::now();
        bool const deafened  = deafened_.load();
        float const masterVol = deafened ? 0.0f : std::clamp(outputVolume_.load(), 0.0f, 2.0f);

        {
            std::lock_guard lock(impl_->mutex);

            // Update 3D listener pose & orientation
            alListenerf(AL_GAIN, masterVol);
            alListener3f(AL_POSITION, impl_->pose.position.x, impl_->pose.position.y, impl_->pose.position.z);
            auto const ori = core::audio::computeListenerOrientation(impl_->pose.pitchDeg, impl_->pose.yawDeg);
            auto const arr = ori.toOpenALArray();
            alListenerfv(AL_ORIENTATION, arr.data());

            for (auto it = impl_->sources.begin(); it != impl_->sources.end();) {
                auto& [id, s] = *it;

                if (now - s.lastActive > std::chrono::seconds(5) && s.jitter.empty() && s.rawPcmQueue.empty()) {
                    impl_->destroySource(s);
                    it = impl_->sources.erase(it);
                    continue;
                }

                impl_->ensureSourceCreated(s);

                // Compute per-speaker gain
                float gain = 1.0f;
                if (!s.isLoopback) {
                    if (auto ovIt = impl_->overrides.find(id); ovIt != impl_->overrides.end()) {
                        gain = ovIt->second.localMuted ? 0.0f : std::clamp(ovIt->second.volume, 0.0f, 2.0f);
                    }
                }
                alSourcef(s.source, AL_GAIN, gain);

                if (s.isSpatial) {
                    alSourcei(s.source, AL_SOURCE_RELATIVE, AL_FALSE);
                    alSource3f(s.source, AL_POSITION, s.position.x, s.position.y, s.position.z);
                    alSourcef(s.source, AL_REFERENCE_DISTANCE, 1.0f);
                    alSourcef(s.source, AL_MAX_DISTANCE, std::max(s.maxDistance, 1.0f));
                    alSourcef(s.source, AL_ROLLOFF_FACTOR, 1.0f);
                } else {
                    alSourcei(s.source, AL_SOURCE_RELATIVE, AL_TRUE);
                    alSource3f(s.source, AL_POSITION, 0.0f, 0.0f, 0.0f);
                    alSourcef(s.source, AL_ROLLOFF_FACTOR, 0.0f);
                }

                // Drain raw loopback PCM if any
                while (!s.rawPcmQueue.empty()) {
                    impl_->queuePcm(s.source, s.rawPcmQueue.front());
                    s.rawPcmQueue.pop_front();
                }

                // Pop decoded Opus frames when OpenAL queue needs feeding
                ALint queued = 0;
                impl_->reclaimProcessedBuffers(s.source);
                alGetSourcei(s.source, AL_BUFFERS_QUEUED, &queued);
                while (queued < 4) {
                    auto popped = s.jitter.pop(now, queued >= 2);
                    if (!popped) break;
                    auto decoded = popped->missing ? s.decoder.recover(popped->opusPayload) : s.decoder.decode(popped->opusPayload);
                    if (decoded && !decoded->empty()) {
                        if (!s.isLoopback && masterVol > 0 && gain > 0)
                            echo.playback(*decoded);
                        impl_->queuePcm(s.source, *decoded);
                        ++queued;
                    }
                }

                ++it;
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    alcMakeContextCurrent(nullptr);
}

} // namespace svc::client::audio
