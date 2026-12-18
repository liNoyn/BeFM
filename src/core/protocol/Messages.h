#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "core/Types.h"

namespace svc::core::protocol {

enum class MessageType : uint8_t {
    Hello                = 1,
    Welcome              = 2,
    PlayerState          = 3,
    PlayerStatesSync     = 4,
    GroupAction          = 5,
    GroupListSync        = 6,
    ClientSettingsSync   = 7,
    UiRequest            = 8,
    PlayerVolumeOverride = 9,
    MicAudio             = 10,
    EntityAudio          = 11,
    StaticAudio          = 12,
    UdpAuthInfo          = 13,
    UdpAuthAck           = 14,
    AdminMuteNotice      = 15,
    RelayAudio           = 16,
    RelayPresence        = 17,
};

struct HelloMessage {
    uint32_t protocolVersion = AudioConstants::kProtocolVersion;
    uint32_t capabilities    = Capabilities::kAllV1;
};

struct WelcomeMessage {
    uint32_t protocolVersion  = AudioConstants::kProtocolVersion;
    uint32_t capabilities     = Capabilities::kAllV1;
    uint32_t sampleRate       = AudioConstants::kSampleRate;
    uint16_t frameDurationMs  = AudioConstants::kFrameDurationMs;
    float    maxVoiceDistance = AudioConstants::kDefaultVoiceDist;
    float    whisperDistance  = AudioConstants::kDefaultWhisperDist;
    bool     groupsEnabled    = true;
    uint32_t opusBitrateBps   = AudioConstants::kDefaultBitrateBps;
    bool     enableDtx        = true;
};

struct PlayerStateMessage {
    PlayerVoiceState state;
};

struct PlayerStatesSyncMessage {
    std::vector<PlayerVoiceState> states;
};

enum class GroupActionKind : uint8_t {
    Create = 0,
    Join   = 1,
    Leave  = 2,
};

struct GroupActionMessage {
    GroupActionKind action  = GroupActionKind::Leave;
    GroupId         groupId = kNullUuid;
    std::string     name;
    std::string     password;
    GroupType       type = GroupType::Normal;
};

struct GroupListSyncMessage {
    std::vector<GroupInfo> groups;
};

struct ClientSettingsSyncMessage {
    bool  useVad           = false;
    float vadThresholdDb   = -50.0f;
    bool  noiseSuppression = true;
    float micGain          = 1.0f;
    float outputVolume     = 1.0f;
    bool  hrtfEnabled      = true;
    bool  hudEnabled       = true;
    bool  micTestEnabled   = false;
    bool  deafened         = false;
};

enum class UiMenuKind : uint8_t {
    Main          = 0,
    Settings      = 1,
    Groups        = 2,
    PlayerVolumes = 3,
};

struct UiRequestMessage {
    UiMenuKind menu = UiMenuKind::Main;
};

struct PlayerVolumeOverrideMessage {
    PlayerId targetPlayerId = kNullUuid;
    float    volume         = 1.0f; // 0.0 .. 2.0
    bool     localMuted     = false;
};

struct MicAudioMessage {
    uint32_t             sequenceNumber = 0;
    bool                 whispering     = false;
    std::vector<uint8_t> opusPayload;
};

struct EntityAudioMessage {
    PlayerId             senderId       = kNullUuid;
    uint32_t             sequenceNumber = 0;
    Vec3f                position;
    float                maxDistance    = AudioConstants::kDefaultVoiceDist;
    bool                 whispering     = false;
    std::vector<uint8_t> opusPayload;
};

struct StaticAudioMessage {
    PlayerId             senderId       = kNullUuid;
    GroupId              groupId        = kNullUuid;
    uint32_t             sequenceNumber = 0;
    std::vector<uint8_t> opusPayload;
};

struct UdpAuthInfoMessage {
    std::string             serverHost; // empty = reuse localhost
    uint16_t                udpPort   = 24454;
    std::array<uint8_t, 16> secret{};
    bool                    isRelay   = false; // true = external standalone relay (zero BDS audio traffic)
};

struct UdpAuthAckMessage {
    bool accepted = true;
};

struct AdminMuteNoticeMessage {
    bool forceMuted = false;
};

struct RelayAudioMessage {
    uint32_t             sequenceNumber = 0;
    int32_t              dimensionId    = 0;
    Vec3f                headPos;
    GroupId              groupId    = kNullUuid;
    GroupType            groupType  = GroupType::Normal;
    bool                 whispering = false;
    bool                 deafened   = false;
    std::vector<uint8_t> opusPayload;
};

struct RelayPresenceMessage {
    int32_t   dimensionId = 0;
    Vec3f     headPos;
    GroupId   groupId   = kNullUuid;
    GroupType groupType = GroupType::Normal;
    bool      deafened  = false;
};

using VoiceMessage = std::variant<
    HelloMessage,
    WelcomeMessage,
    PlayerStateMessage,
    PlayerStatesSyncMessage,
    GroupActionMessage,
    GroupListSyncMessage,
    ClientSettingsSyncMessage,
    UiRequestMessage,
    PlayerVolumeOverrideMessage,
    MicAudioMessage,
    EntityAudioMessage,
    StaticAudioMessage,
    UdpAuthInfoMessage,
    UdpAuthAckMessage,
    AdminMuteNoticeMessage,
    RelayAudioMessage,
    RelayPresenceMessage>;

inline bool isRealtimeAudioMessage(VoiceMessage const& msg) noexcept {
    return std::holds_alternative<MicAudioMessage>(msg) || std::holds_alternative<EntityAudioMessage>(msg)
        || std::holds_alternative<StaticAudioMessage>(msg) || std::holds_alternative<RelayAudioMessage>(msg)
        || std::holds_alternative<RelayPresenceMessage>(msg);
}

} // namespace svc::core::protocol
