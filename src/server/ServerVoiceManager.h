#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/Types.h"
#include "core/protocol/Messages.h"
#include "core/routing/VoiceRouterCore.h"
#include "levi_svc/VoiceApi.h"
#include "shared/transport/IVoiceTransport.h"

namespace svc::server {

struct ServerConfig {
    float       maxVoiceDistance  = core::AudioConstants::kDefaultVoiceDist;
    float       whisperDistance   = core::AudioConstants::kDefaultWhisperDist;
    bool        groupsEnabled     = true;
    int         maxPacketsPerSec  = 60;
    uint32_t    opusBitrateBps    = 16000; // low-bandwidth friendly default (16kbps VOIP, ~2KB/s per speaker)
    bool        enableDtx         = true;  // silence suppression saves ~80-90% idle upload bandwidth
    std::string transportMode     = "raknet"; // "raknet", "udp", or "relay" (zero BDS audio traffic!)
    uint16_t    udpPort           = 24454;
    std::string udpPublicHost;                // required for "relay" (external VPS IP/domain), optional for "udp"
    std::string relayMasterSecret = "change-me-shared-relay-secret";
};

struct SessionSnapshot {
    core::PlayerVoiceState                    state;
    bool                                      forceMuted = false;
    core::protocol::ClientSettingsSyncMessage settings{};
    std::string                               groupName;
};

class ServerVoiceManager {
public:
    using NameResolver    = std::function<std::string(core::PlayerId const&)>;
    using UiRequestCallback = std::function<void(core::PlayerId const&, core::protocol::UiMenuKind)>;
    using UdpSecretIssuer = std::function<std::optional<std::array<uint8_t, 16>>(core::PlayerId const&)>;

    ServerVoiceManager(shared::IVoiceTransport& transport, ServerConfig config = {});

    void setNameResolver(NameResolver resolver) { nameResolver_ = std::move(resolver); }
    void setUiRequestCallback(UiRequestCallback cb) { uiRequestCb_ = std::move(cb); }
    void setUdpSecretIssuer(UdpSecretIssuer issuer) { udpSecretIssuer_ = std::move(issuer); }

    [[nodiscard]] ServerConfig const& config() const noexcept { return config_; }

    void onMessage(core::PlayerId const& senderId, core::protocol::VoiceMessage const& message);
    bool openSettingsPanel(core::PlayerId const& id,
                           core::protocol::UiMenuKind menu = core::protocol::UiMenuKind::Settings);
    void onPlayerDisconnected(core::PlayerId const& playerId);
    void updatePlayerSnapshots(std::vector<core::routing::PlayerSnapshot> snapshots);

    // Direct actions (used by Forms, Commands, and VoiceApi)
    bool setForceMuted(core::PlayerId const& playerId, bool muted);
    [[nodiscard]] bool isForceMuted(core::PlayerId const& playerId) const;

    void applyClientSettingsFromServer(
        core::PlayerId const&                           playerId,
        core::protocol::ClientSettingsSyncMessage const& settings
    );

    [[nodiscard]] core::protocol::PlayerVolumeOverrideMessage getPlayerVolumeOverride(
        core::PlayerId const& playerId, core::PlayerId const& targetId
    ) const;
    void sendPlayerVolumeOverride(
        core::PlayerId const& playerId,
        core::PlayerId const& targetId,
        float                 volume,
        bool                  localMuted
    );

    bool createGroupForPlayer(
        core::PlayerId const& playerId,
        std::string const&    name,
        core::GroupType       type,
        std::string const&    password
    );
    bool joinGroupForPlayer(
        core::PlayerId const& playerId,
        core::GroupId const&  groupId,
        std::string const&    password
    );
    void leaveGroupForPlayer(core::PlayerId const& playerId);

    [[nodiscard]] std::optional<SessionSnapshot> getSession(core::PlayerId const& playerId) const;
    [[nodiscard]] std::vector<SessionSnapshot>   getAllSessions() const;
    [[nodiscard]] std::vector<core::GroupInfo>   getAllGroups() const;
    [[nodiscard]] std::size_t                    getGroupMemberCount(core::GroupId const& groupId) const;

    // Public C++ API audio helpers
    void broadcastPositionalOpus(
        core::PlayerId const&    sourceId,
        int32_t                  dimensionId,
        core::Vec3f const&       position,
        float                    maxDistance,
        uint32_t                 sequenceNumber,
        std::span<uint8_t const> opusPayload
    );

    void sendStaticOpusToPlayer(
        core::PlayerId const&    recipientId,
        core::PlayerId const&    sourceId,
        uint32_t                 sequenceNumber,
        std::span<uint8_t const> opusPayload
    );

    // API Event subscriptions
    uint64_t addSpeakListener(api::SpeakCallback cb);
    uint64_t addGroupListener(api::GroupCallback cb);
    void     removeListener(uint64_t handle);

private:
    struct RateLimitState {
        std::chrono::steady_clock::time_point windowStart{};
        int                                   count = 0;
    };

    struct ServerGroup {
        core::GroupInfo info;
        std::string     password;
    };

    void handleHello(core::PlayerId const& senderId, core::protocol::HelloMessage const& msg);
    void handlePlayerState(core::PlayerId const& senderId, core::protocol::PlayerStateMessage const& msg);
    void handleGroupAction(core::PlayerId const& senderId, core::protocol::GroupActionMessage const& msg);
    void handleClientSettings(core::PlayerId const& senderId, core::protocol::ClientSettingsSyncMessage const& msg);
    void handleMicAudio(core::PlayerId const& senderId, core::protocol::MicAudioMessage const& msg);

    bool removeEmptyGroupLocked(core::GroupId const& id);
    void refreshSnapshotLocked(core::PlayerId const& id);
    bool checkRateLimit(core::PlayerId const& senderId);
    void broadcastControl(core::protocol::VoiceMessage const& msg);
    void sendGroupListToAll();
    void notifyGroupChanged(core::PlayerId const& playerId, core::GroupId const& newGroupId);

    shared::IVoiceTransport&                                                    transport_;
    ServerConfig                                                                config_;
    core::routing::VoiceRouterCore                                              router_;
    NameResolver                                                                nameResolver_;
    UiRequestCallback                                                           uiRequestCb_;
    UdpSecretIssuer                                                             udpSecretIssuer_;
    mutable std::mutex                                                          mutex_;
    std::unordered_map<core::PlayerId, core::PlayerVoiceState, core::UuidHash>  sessions_;
    std::unordered_map<core::PlayerId, core::protocol::ClientSettingsSyncMessage, core::UuidHash> clientSettings_;
    using Overrides = std::unordered_map<core::PlayerId, core::protocol::PlayerVolumeOverrideMessage, core::UuidHash>;
    std::unordered_map<core::PlayerId, Overrides, core::UuidHash> volumeOverrides_;
    std::unordered_map<core::PlayerId, uint32_t, core::UuidHash>                panelClients_;
    std::unordered_set<core::PlayerId, core::UuidHash>                          forceMuted_;
    std::unordered_map<core::PlayerId, RateLimitState, core::UuidHash>          rateLimits_;
    std::unordered_map<core::GroupId, ServerGroup, core::UuidHash>              groups_;
    std::vector<core::routing::PlayerSnapshot>                                  snapshots_;

    uint64_t                                             nextListenerId_ = 1;
    std::unordered_map<uint64_t, api::SpeakCallback>     speakListeners_;
    std::unordered_map<uint64_t, api::GroupCallback>     groupListeners_;
};

// Global registration for VoiceApiImpl
void                setActiveServerVoiceManager(ServerVoiceManager* mgr) noexcept;
ServerVoiceManager* getActiveServerVoiceManager() noexcept;

} // namespace svc::server
