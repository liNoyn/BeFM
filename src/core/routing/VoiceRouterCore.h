#pragma once

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "core/Types.h"
#include "core/protocol/Messages.h"

namespace svc::core::routing {

struct PlayerSnapshot {
    PlayerId id          = kNullUuid;
    int32_t  dimensionId = 0;
    Vec3f    headPos;
    bool     muted      = false;
    bool     forceMuted = false;
    bool     disabled   = false;
    GroupId  groupId    = kNullUuid;
};

struct RouterConfig {
    float maxVoiceDistance = AudioConstants::kDefaultVoiceDist;
    float whisperDistance  = AudioConstants::kDefaultWhisperDist;
    bool  groupsEnabled    = true;
};

struct AudioBatch {
    std::vector<PlayerId>  recipients;
    protocol::VoiceMessage message;
};

class VoiceRouterCore {
public:
    explicit VoiceRouterCore(RouterConfig config = {});

    void setConfig(RouterConfig config) noexcept { config_ = config; }
    [[nodiscard]] RouterConfig const& config() const noexcept { return config_; }

    void setGroup(GroupInfo const& group);
    void removeGroup(GroupId const& groupId);
    [[nodiscard]] GroupType getGroupType(GroupId const& groupId) const noexcept;

    [[nodiscard]] std::vector<AudioBatch> routeAudio(
        PlayerSnapshot const&              speaker,
        protocol::MicAudioMessage const&   micAudio,
        std::span<PlayerSnapshot const>    listeners
    ) const;

private:
    RouterConfig                                   config_;
    std::unordered_map<GroupId, GroupInfo, UuidHash> groups_;
};

} // namespace svc::core::routing
