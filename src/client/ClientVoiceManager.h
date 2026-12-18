#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "client/audio/AudioEngine.h"
#include "client/hud/VoiceHud.h"
#include "core/Types.h"
#include "core/codec/OpusCodec.h"
#include "core/protocol/Messages.h"
#include "shared/transport/IVoiceTransport.h"

namespace svc::client {

struct ClientConfig {
    int   pttKey           = 0x56; // 'V'
    int   muteKey          = 0x4D; // 'M'
    int   deafenKey        = 0x4E; // 'N'
    int   whisperKey       = 0x42; // 'B'
    int   settingsKey      = 0x4A; // 'J'
    int   groupsKey        = 0x47; // 'G'
    std::string inputDevice; // Empty selects the Windows default input.
    std::string outputDevice;
    bool echoCancellation = false;
    bool autoGain = false;
    std::string uiLanguage = "auto";
    bool  useVad           = false;
    float vadThresholdDb   = -50.0f;
    bool  noiseSuppression = true;
    float micGain          = 1.0f;
    float outputVolume     = 1.0f;
    bool  hrtfEnabled      = true;
    bool  hudEnabled       = true;

    // Persisted per-player overrides keyed by UUID hex string
    std::unordered_map<std::string, audio::SpeakerOverride> playerOverrides;
};

class ClientVoiceManager {
public:
    using UdpConnectCallback = std::function<void(core::protocol::UdpAuthInfoMessage const&, core::PlayerId const&)>;
    using ConfigSaveCallback = std::function<void(ClientConfig const&)>;

    ClientVoiceManager(shared::IVoiceTransport& transport, ClientConfig config = {},
                       std::filesystem::path configFile = {});
    ~ClientVoiceManager();

    void setUdpConnectCallback(UdpConnectCallback cb) { udpConnectCb_ = std::move(cb); }
    void setConfigSaveCallback(ConfigSaveCallback cb) { configSaveCb_ = std::move(cb); }

#ifdef SVC_MANUAL_AUDIO
    audio::AudioEngine& manualAudio() { return audio_; }
#endif
    void onJoinLevel(core::PlayerId const& localPlayerId);
    void onExitLevel();
    void onTick();
    using Menu = core::protocol::UiMenuKind;
    std::optional<Menu> consumePanelRequest() {
        auto kind = panelRequested_.exchange(-1);
        return kind < 0 ? std::nullopt : std::optional{static_cast<Menu>(kind)};
    }
    struct Directory {
        std::vector<core::PlayerVoiceState> players;
        std::vector<core::GroupInfo> groups;
        core::GroupId current{};
    };
    Directory directory() const;
    void groupAction(core::protocol::GroupActionMessage const& action);
    audio::SpeakerOverride speakerOverride(core::PlayerId const& id) const { return audio_.getSpeakerOverride(id); }
    void saveSpeaker(core::protocol::PlayerVolumeOverrideMessage const& value);
    bool canOpenGroups() const { return connected_.load() && groupsEnabled_.load(); }
    bool hasServer() const { return connected_.load(); }
    auto quality() const { return transport_.quality(); }
    bool relayMode() const { return relayMode_.load(); }
    core::protocol::ClientSettingsSyncMessage settingsSnapshot() const;
    void setLocalOptions(int talk, int whisper, std::string input, std::string output, bool automatic, std::string language = "auto", bool echo = false);
    void commitSettings(core::protocol::ClientSettingsSyncMessage const& settings);
    void previewMic(core::protocol::ClientSettingsSyncMessage const& settings, bool test);
    void releaseTalkKeys();
    bool onKeyInput(int keyCode, bool isDown);
    void updateListenerPose(audio::ListenerPose const& pose, int32_t dimensionId = 0);

    void onMessage(core::PlayerId const& peerId, core::protocol::VoiceMessage const& message);

    [[nodiscard]] hud::HudRenderState buildHudState() const;
    [[nodiscard]] hud::HudRenderState micStatus() const;

    [[nodiscard]] bool isConnected() const noexcept { return connected_.load() && (!relayMode_.load() || transport_.isUdpClientReady()); }
    [[nodiscard]] bool isMuted() const noexcept { return muted_.load(); }
    [[nodiscard]] bool isDeafened() const noexcept { return deafened_.load(); }
    [[nodiscard]] bool isForceMuted() const noexcept { return forceMuted_.load(); }
    [[nodiscard]] bool isTalking() const noexcept;

    [[nodiscard]] ClientConfig configSnapshot() const;

    static ClientConfig loadConfig(std::filesystem::path const& configDir);
    static void         saveConfig(std::filesystem::path const& configDir, ClientConfig const& cfg);

private:
    [[nodiscard]] bool canTransmit() const noexcept;
    void onMicFrame(std::span<float const> monoPcm);
    void syncLocalStateToServer();
    void syncSettingsToServer();
    void applyAudioSettingsLocked();
    void updateCaptureGate();

    shared::IVoiceTransport&        transport_;
    mutable std::mutex              configMutex_;
    ClientConfig                    config_;
    audio::AudioEngine              audio_;
    core::codec::OpusEncoderWrapper encoder_;
    std::mutex                      encodeMutex_;
    uint32_t ceiling_ = 0, currentRate_ = 0;
    bool dtx_ = false;

    UdpConnectCallback udpConnectCb_;
    ConfigSaveCallback configSaveCb_;

    core::PlayerId localPlayerId_ = core::kNullUuid;

    std::atomic<int>      panelRequested_{-1};
    std::atomic<bool>     groupsEnabled_{false};
    std::atomic<bool>     inLevel_{false};
    std::atomic<bool>     connected_{false};
    std::atomic<bool>     pttDown_{false};
    std::atomic<bool>     whisperDown_{false};
    std::atomic<bool>     muted_{false};
    std::atomic<bool>     deafened_{false};
    std::atomic<bool>     forceMuted_{false};
    std::atomic<bool>     micTestEnabled_{false};
    std::atomic<bool>     relayMode_{false};
    std::atomic<uint32_t> sequence_{0};
    uint32_t              tickCounter_     = 0;
    bool                  lastReady_ = false;

    mutable std::mutex                                                         stateMutex_;
    audio::ListenerPose                                                        lastPose_{};
    int32_t                                                                    lastDimensionId_ = 0;
    std::unordered_map<core::PlayerId, core::PlayerVoiceState, core::UuidHash> remoteStates_;
    std::unordered_map<core::GroupId, core::GroupInfo, core::UuidHash>         groups_;
    core::GroupId                                                              localGroupId_ = core::kNullUuid;
};

} // namespace svc::client
