#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "core/Types.h"

namespace svc::core::audio {

struct StereoGains {
    float left  = 1.0f;
    float right = 1.0f;
};

struct ListenerOrientation {
    Vec3f forward{0.0f, 0.0f, 1.0f};
    Vec3f up{0.0f, 1.0f, 0.0f};

    [[nodiscard]] std::array<float, 6> toOpenALArray() const noexcept {
        return {forward.x, forward.y, forward.z, up.x, up.y, up.z};
    }
};

// Simple Voice Chat style linear distance attenuation (1.0 at dist=0, 0.0 at dist>=maxDistance).
inline float computeDistanceAttenuation(float distance, float maxDistance) noexcept {
    if (maxDistance <= 0.0f) return 0.0f;
    if (distance <= 0.0f) return 1.0f;
    if (distance >= maxDistance) return 0.0f;
    return 1.0f - (distance / maxDistance);
}

// Converts Minecraft pitch/yaw (degrees) to OpenAL forward & up unit vectors.
// Minecraft convention:
//   yaw = 0 -> +Z (south), 90 -> -X (west), 180 -> -Z (north), -90 -> +X (east)
//   pitch = 0 -> horizon, +90 -> straight down (-Y), -90 -> straight up (+Y)
inline ListenerOrientation computeListenerOrientation(float pitchDeg, float yawDeg) noexcept {
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    float const     pitchRad  = pitchDeg * kDegToRad;
    float const     yawRad    = yawDeg * kDegToRad;

    float const cosPitch = std::cos(pitchRad);
    float const sinPitch = std::sin(pitchRad);
    float const cosYaw   = std::cos(yawRad);
    float const sinYaw   = std::sin(yawRad);

    // Forward vector
    Vec3f fwd{-sinYaw * cosPitch, -sinPitch, cosYaw * cosPitch};
    // Right vector in XZ plane: (-cosYaw, 0, -sinYaw)
    // Up = cross(right, forward) in right-handed coordinates?
    // Wait: in Minecraft right-handed (X east, Y up, Z south):
    // When looking +Z (0,0,1), right is -X (-1,0,0), cross(fwd, right) = (0,0,1) x (-1,0,0) = (0,-1,0),
    // so cross(right, fwd) = (-1,0,0) x (0,0,1) = (0, 1, 0) = +Y!
    // OpenAL also uses a right-handed coordinate system, so passing (x, y, z) directly preserves handedness!
    Vec3f right{-cosYaw, 0.0f, -sinYaw};
    Vec3f up{
        right.y * fwd.z - right.z * fwd.y,
        right.z * fwd.x - right.x * fwd.z,
        right.x * fwd.y - right.y * fwd.x,
    };

    float const upLen = std::sqrt(up.x * up.x + up.y * up.y + up.z * up.z);
    if (upLen > 1e-5f) {
        up.x /= upLen;
        up.y /= upLen;
        up.z /= upLen;
    } else {
        up = {0.0f, 1.0f, 0.0f};
    }

    return {fwd, up};
}

// Computes constant-power stereo panning + distance attenuation from listener pose.
inline StereoGains computeStereoSpatialGains(
    Vec3f const& listenerPos,
    float        listenerYawDeg,
    Vec3f const& speakerPos,
    float        maxDistance
) noexcept {
    float const dist = listenerPos.distanceTo(speakerPos);
    float const att  = computeDistanceAttenuation(dist, maxDistance);
    if (att <= 0.0f) return {0.0f, 0.0f};
    if (dist < 0.001f) return {att, att};

    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    float const     yawRad    = listenerYawDeg * kDegToRad;

    float const rightX = -std::cos(yawRad);
    float const rightZ = -std::sin(yawRad);

    float const dx = (speakerPos.x - listenerPos.x) / dist;
    float const dz = (speakerPos.z - listenerPos.z) / dist;

    float const pan   = std::clamp(dx * rightX + dz * rightZ, -1.0f, 1.0f);
    float const angle = (pan + 1.0f) * 0.25f * 3.14159265358979323846f;

    return {att * std::cos(angle), att * std::sin(angle)};
}

} // namespace svc::core::audio
