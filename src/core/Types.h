#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <sstream>
#include <string>

namespace svc::core {

using UuidBytes = std::array<uint8_t, 16>;
using PlayerId  = UuidBytes;
using GroupId   = UuidBytes;

constexpr UuidBytes kNullUuid{};

struct UuidHash {
    std::size_t operator()(UuidBytes const& id) const noexcept {
        uint64_t a = 0;
        uint64_t b = 0;
        for (int i = 0; i < 8; ++i) {
            a = (a << 8) | id[static_cast<std::size_t>(i)];
            b = (b << 8) | id[static_cast<std::size_t>(i + 8)];
        }
        return static_cast<std::size_t>(a ^ (b * 0x9e3779b97f4a7c15ULL + 0x9e3779b9 + (a << 6) + (a >> 2)));
    }
};

inline std::string uuidToHex(UuidBytes const& id) {
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < id.size(); ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) oss << '-';
        oss << std::setw(2) << static_cast<unsigned>(id[i]);
    }
    return oss.str();
}

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    [[nodiscard]] float distanceSquaredTo(Vec3f const& other) const noexcept {
        float const dx = x - other.x;
        float const dy = y - other.y;
        float const dz = z - other.z;
        return dx * dx + dy * dy + dz * dz;
    }

    [[nodiscard]] float distanceTo(Vec3f const& other) const noexcept {
        return std::sqrt(distanceSquaredTo(other));
    }
};

namespace AudioConstants {
inline constexpr uint32_t kProtocolVersion     = 1;
inline constexpr uint32_t kSampleRate          = 48000;
inline constexpr uint16_t kChannels            = 1;
inline constexpr uint16_t kFrameDurationMs     = 20;
inline constexpr uint32_t kFrameSamples        = (kSampleRate * kFrameDurationMs) / 1000; // 960
inline constexpr uint32_t kDefaultBitrateBps   = 24000;
inline constexpr uint32_t kMaxOpusPayloadBytes = 1275;
inline constexpr float    kDefaultVoiceDist    = 48.0f;
inline constexpr float    kDefaultWhisperDist  = 16.0f;
} // namespace AudioConstants

namespace Capabilities {
inline constexpr uint32_t kProximity = 1u << 0;
inline constexpr uint32_t kWhisper   = 1u << 1;
inline constexpr uint32_t kGroups    = 1u << 2;
inline constexpr uint32_t kSpatial3D = 1u << 3;
// Server flag in Welcome: wait for the relay before opening the microphone.
inline constexpr uint32_t kRelayRequired = 1u << 4;
inline constexpr uint32_t kDetailPanel = 1u << 6;
inline constexpr uint32_t kSettingsPanel = 1u << 5;
inline constexpr uint32_t kAllV1     = kProximity | kWhisper | kGroups | kSpatial3D;
} // namespace Capabilities

enum class GroupType : uint8_t {
    Normal   = 0,
    Open     = 1,
    Isolated = 2,
};

struct GroupInfo {
    GroupId     id          = kNullUuid;
    std::string name;
    GroupType   type        = GroupType::Normal;
    bool        hasPassword = false;
};

struct PlayerVoiceState {
    PlayerId    playerId = kNullUuid;
    std::string name;
    bool        muted    = false;
    bool        disabled = false;
    GroupId     groupId  = kNullUuid;
};

} // namespace svc::core
