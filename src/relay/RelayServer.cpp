#include "relay/RelayServer.h"

#include <vector>

#include "core/crypto/AesGcm.h"

namespace svc::relay {

RelayServer::RelayServer(RelayConfig config)
: config_(std::move(config)),
  router_({config_.maxVoiceDistance, config_.whisperDistance, config_.groupsEnabled}) {}

RelayServer::~RelayServer() { stop(); }

bool RelayServer::start() {
    return udp_.startServer(
        config_.bindPort,
        [this](core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) { handleMessage(peerId, msg); },
        {},
        [secret = config_.masterSecret](core::PlayerId const& peerId) -> std::optional<core::crypto::Aes128Gcm::Key> {
            return core::crypto::Aes128Gcm::deriveSessionKey(secret, peerId);
        }
    );
}

void RelayServer::stop() {
    udp_.stop();
    std::lock_guard lock(mutex_);
    for (auto const& [_, p] : peers_) router_.removeGroup(p.snapshot.groupId);
    peers_.clear();
}

std::size_t RelayServer::activePeerCount() const {
    std::lock_guard lock(mutex_);
    return peers_.size();
}

void RelayServer::removeEmptyGroupLocked(core::GroupId const& groupId) {
    if (groupId == core::kNullUuid) return;
    for (auto const& [_, p] : peers_) {
        if (p.snapshot.groupId == groupId) return;
    }
    router_.removeGroup(groupId);
}

void RelayServer::pruneStalePeersLocked(std::chrono::steady_clock::time_point now) {
    for (auto it = peers_.begin(); it != peers_.end();) {
        if (now - it->second.lastSeen > std::chrono::seconds(15)) {
            udp_.removeClient(it->first);
            auto const oldGroup = it->second.snapshot.groupId;
            it = peers_.erase(it);
            removeEmptyGroupLocked(oldGroup);
        } else {
            ++it;
        }
    }
}

void RelayServer::handleMessage(core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
    auto const now = std::chrono::steady_clock::now();

    if (auto const* pres = std::get_if<core::protocol::RelayPresenceMessage>(&msg)) {
        std::lock_guard lock(mutex_);
        auto&           p       = peers_[peerId];
        p.snapshot.id           = peerId;
        p.snapshot.dimensionId  = pres->dimensionId;
        p.snapshot.headPos      = pres->headPos;
        auto const oldGroup = p.snapshot.groupId;
        p.snapshot.groupId      = pres->groupId;
        if (oldGroup != p.snapshot.groupId) removeEmptyGroupLocked(oldGroup);
        p.snapshot.disabled     = pres->deafened;
        p.groupType             = pres->groupType;
        p.lastSeen              = now;
        if (pres->groupId != core::kNullUuid) {
            router_.setGroup({pres->groupId, "", pres->groupType, false});
        }
        pruneStalePeersLocked(now);
        return;
    }

    auto const* audio = std::get_if<core::protocol::RelayAudioMessage>(&msg);
    if (!audio || audio->opusPayload.empty() || audio->opusPayload.size() > core::AudioConstants::kMaxOpusPayloadBytes) {
        return;
    }

    std::vector<core::routing::AudioBatch> routed;
    {
        std::lock_guard lock(mutex_);
        auto&           p = peers_[peerId];
        p.snapshot.id          = peerId;
        p.snapshot.dimensionId = audio->dimensionId;
        p.snapshot.headPos     = audio->headPos;
        auto const oldGroup = p.snapshot.groupId;
        p.snapshot.groupId     = audio->groupId;
        if (oldGroup != p.snapshot.groupId) removeEmptyGroupLocked(oldGroup);
        p.snapshot.disabled    = audio->deafened;
        p.groupType            = audio->groupType;
        p.lastSeen             = now;
        if (audio->groupId != core::kNullUuid) {
            router_.setGroup({audio->groupId, "", audio->groupType, false});
        }

        // Per-peer rate limit
        if (p.rateCount == 0 || (now - p.rateWindowStart) >= std::chrono::seconds(1)) {
            p.rateWindowStart = now;
            p.rateCount       = 1;
        } else if (p.rateCount >= config_.maxPacketsPerSec) {
            return;
        } else {
            ++p.rateCount;
        }

        pruneStalePeersLocked(now);

        std::vector<core::routing::PlayerSnapshot> listeners;
        listeners.reserve(peers_.size());
        for (auto const& [_, rec] : peers_) {
            listeners.push_back(rec.snapshot);
        }

        core::protocol::MicAudioMessage mic;
        mic.sequenceNumber = audio->sequenceNumber;
        mic.whispering     = audio->whispering;
        mic.opusPayload    = audio->opusPayload;

        routed = router_.routeAudio(p.snapshot, mic, listeners);
    }

    for (auto const& batch : routed) {
        udp_.sendAudioBatch(batch.recipients, batch.message);
    }
}

} // namespace svc::relay
