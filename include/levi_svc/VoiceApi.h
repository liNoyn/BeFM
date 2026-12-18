#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#if defined(_WIN32)
#if defined(SVC_SERVER_EXPORTS)
#define SVC_API __declspec(dllexport)
#else
#define SVC_API __declspec(dllimport)
#endif
#else
#define SVC_API
#endif

namespace svc::api {

using UuidBytes = std::array<uint8_t, 16>;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct PlayerVoiceStatus {
    UuidBytes   playerId{};
    std::string playerName;
    bool        connected  = false;
    bool        muted      = false;
    bool        forceMuted = false;
    bool        deafened   = false;
    UuidBytes   groupId{};
    std::string groupName;
};

using SpeakCallback = std::function<void(UuidBytes const& speakerId, bool whispering, std::size_t opusBytes)>;
using GroupCallback = std::function<void(UuidBytes const& playerId, UuidBytes const& newGroupId)>;

// Public C++ API exported by the LeviLamina BeFM server mod.
class SVC_API VoiceApi {
public:
    static bool isAvailable() noexcept;

    static PlayerVoiceStatus getPlayerStatus(UuidBytes const& playerId);
    static std::vector<PlayerVoiceStatus> getConnectedPlayers();

    // Server-side operator mute control
    static bool setForceMuted(UuidBytes const& playerId, bool muted);
    static bool isForceMuted(UuidBytes const& playerId);

    // Send custom Opus-encoded audio (48kHz mono 20ms frame) from another mod
    // (e.g., custom sound emitters, radios, music discs).
    static void broadcastPositionalOpus(
        UuidBytes const&         sourceId,
        int32_t                  dimensionId,
        Vec3 const&              position,
        float                    maxDistance,
        uint32_t                 sequenceNumber,
        std::span<uint8_t const> opusPayload
    );

    static void sendStaticOpusToPlayer(
        UuidBytes const&         recipientId,
        UuidBytes const&         sourceId,
        uint32_t                 sequenceNumber,
        std::span<uint8_t const> opusPayload
    );

    // Event subscriptions (returns handle ID; pass to unregisterListener to remove)
    static uint64_t onPlayerSpeak(SpeakCallback callback);
    static uint64_t onGroupChanged(GroupCallback callback);
    static void     unregisterListener(uint64_t handle);
};

} // namespace svc::api
