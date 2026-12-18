#include "levi_svc/VoiceApi.h"

#include "server/ServerVoiceManager.h"

namespace svc::api {

bool VoiceApi::isAvailable() noexcept { return server::getActiveServerVoiceManager() != nullptr; }

PlayerVoiceStatus VoiceApi::getPlayerStatus(UuidBytes const& playerId) {
    PlayerVoiceStatus out{};
    out.playerId = playerId;
    auto* mgr    = server::getActiveServerVoiceManager();
    if (!mgr) return out;

    if (auto snap = mgr->getSession(playerId)) {
        out.connected  = true;
        out.playerName = snap->state.name;
        out.muted      = snap->state.muted;
        out.forceMuted = snap->forceMuted;
        out.deafened   = snap->state.disabled;
        out.groupId    = snap->state.groupId;
        out.groupName  = snap->groupName;
    } else {
        out.forceMuted = mgr->isForceMuted(playerId);
    }
    return out;
}

std::vector<PlayerVoiceStatus> VoiceApi::getConnectedPlayers() {
    std::vector<PlayerVoiceStatus> out;
    auto*                          mgr = server::getActiveServerVoiceManager();
    if (!mgr) return out;

    auto sessions = mgr->getAllSessions();
    out.reserve(sessions.size());
    for (auto const& snap : sessions) {
        PlayerVoiceStatus st;
        st.playerId   = snap.state.playerId;
        st.playerName = snap.state.name;
        st.connected  = true;
        st.muted      = snap.state.muted;
        st.forceMuted = snap.forceMuted;
        st.deafened   = snap.state.disabled;
        st.groupId    = snap.state.groupId;
        st.groupName  = snap.groupName;
        out.push_back(std::move(st));
    }
    return out;
}

bool VoiceApi::setForceMuted(UuidBytes const& playerId, bool muted) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (!mgr) return false;
    return mgr->setForceMuted(playerId, muted);
}

bool VoiceApi::isForceMuted(UuidBytes const& playerId) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (!mgr) return false;
    return mgr->isForceMuted(playerId);
}

void VoiceApi::broadcastPositionalOpus(
    UuidBytes const&         sourceId,
    int32_t                  dimensionId,
    Vec3 const&              position,
    float                    maxDistance,
    uint32_t                 sequenceNumber,
    std::span<uint8_t const> opusPayload
) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (!mgr) return;
    mgr->broadcastPositionalOpus(
        sourceId,
        dimensionId,
        core::Vec3f{position.x, position.y, position.z},
        maxDistance,
        sequenceNumber,
        opusPayload
    );
}

void VoiceApi::sendStaticOpusToPlayer(
    UuidBytes const&         recipientId,
    UuidBytes const&         sourceId,
    uint32_t                 sequenceNumber,
    std::span<uint8_t const> opusPayload
) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (!mgr) return;
    mgr->sendStaticOpusToPlayer(recipientId, sourceId, sequenceNumber, opusPayload);
}

uint64_t VoiceApi::onPlayerSpeak(SpeakCallback callback) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (!mgr) return 0;
    return mgr->addSpeakListener(std::move(callback));
}

uint64_t VoiceApi::onGroupChanged(GroupCallback callback) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (!mgr) return 0;
    return mgr->addGroupListener(std::move(callback));
}

void VoiceApi::unregisterListener(uint64_t handle) {
    auto* mgr = server::getActiveServerVoiceManager();
    if (mgr && handle != 0) mgr->removeListener(handle);
}

} // namespace svc::api
