#pragma once

#include <cstring>

#include "core/Types.h"
#include "mc/platform/UUID.h"

namespace svc::shared {

inline core::PlayerId playerIdFromMceUuid(mce::UUID const& uuid) noexcept {
    core::PlayerId out{};
    std::memcpy(out.data(), &uuid.a, sizeof(uuid.a));
    std::memcpy(out.data() + sizeof(uuid.a), &uuid.b, sizeof(uuid.b));
    return out;
}

inline mce::UUID mceUuidFromPlayerId(core::PlayerId const& id) noexcept {
    mce::UUID out{};
    std::memcpy(&out.a, id.data(), sizeof(out.a));
    std::memcpy(&out.b, id.data() + sizeof(out.a), sizeof(out.b));
    return out;
}

} // namespace svc::shared
