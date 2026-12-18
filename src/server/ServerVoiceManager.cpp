#include "server/ServerVoiceManager.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <random>

#include "core/crypto/AesGcm.h"

namespace svc::server {

namespace {

std::atomic<ServerVoiceManager*> g_activeManager{nullptr};

core::GroupId generateGroupId() {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    core::GroupId                       id{};
    uint64_t const                      a = rng();
    uint64_t const                      b = rng();
    std::memcpy(id.data(), &a, 8);
    std::memcpy(id.data() + 8, &b, 8);
    return id;
}

} // namespace

void setActiveServerVoiceManager(ServerVoiceManager* mgr) noexcept { g_activeManager.store(mgr); }
ServerVoiceManager* getActiveServerVoiceManager() noexcept { return g_activeManager.load(); }

ServerVoiceManager::ServerVoiceManager(shared::IVoiceTransport& transport, ServerConfig config)
: transport_(transport),
  config_(std::move(config)),
  router_({config_.maxVoiceDistance, config_.whisperDistance, config_.groupsEnabled}) {}

void ServerVoiceManager::onMessage(core::PlayerId const& senderId, core::protocol::VoiceMessage const& message) {
    if (senderId == core::kNullUuid) return;

    std::visit(
        [this, &senderId](auto const& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, core::protocol::HelloMessage>) {
                handleHello(senderId, m);
            } else if constexpr (std::is_same_v<T, core::protocol::PlayerStateMessage>) {
                handlePlayerState(senderId, m);
            } else if constexpr (std::is_same_v<T, core::protocol::GroupActionMessage>) {
                handleGroupAction(senderId, m);
            } else if constexpr (std::is_same_v<T, core::protocol::ClientSettingsSyncMessage>) {
                handleClientSettings(senderId, m);
            } else if constexpr (std::is_same_v<T, core::protocol::UiRequestMessage>) {
                if (uiRequestCb_) uiRequestCb_(senderId, m.menu);
            } else if constexpr (std::is_same_v<T, core::protocol::MicAudioMessage>) {
                handleMicAudio(senderId, m);
            }
        },
        message
    );
}

bool ServerVoiceManager::removeEmptyGroupLocked(core::GroupId const& id) {
    if (id == core::kNullUuid) return false;
    for (auto const& [_, state] : sessions_) {
        if (state.groupId == id) return false;
    }
    router_.removeGroup(id);
    return groups_.erase(id) != 0;
}

// Position updates arrive on ticks. Apply voice changes immediately between ticks.
void ServerVoiceManager::refreshSnapshotLocked(core::PlayerId const& id) {
    auto const it = sessions_.find(id);
    if (it == sessions_.end()) return;
    for (auto& snap : snapshots_) {
        if (snap.id != id) continue;
        snap.muted = it->second.muted;
        snap.disabled = it->second.disabled;
        snap.groupId = it->second.groupId;
        snap.forceMuted = forceMuted_.contains(id);
        break;
    }
}

bool ServerVoiceManager::openSettingsPanel(core::PlayerId const& id, core::protocol::UiMenuKind menu) {
    {
        std::lock_guard lock(mutex_);
        auto it = panelClients_.find(id);
        auto required = menu == core::protocol::UiMenuKind::Settings ? core::Capabilities::kSettingsPanel
                                                                     : core::Capabilities::kDetailPanel;
        if (it == panelClients_.end() || !(it->second & required)) return false;
    }
    transport_.send(id, core::protocol::UiRequestMessage{menu});
    return true;
}

void ServerVoiceManager::onPlayerDisconnected(core::PlayerId const& playerId) {
    bool groupsChanged = false;
    core::protocol::PlayerStatesSyncMessage roster;
    std::vector<core::PlayerId> recipients;
    {
        std::lock_guard lock(mutex_);
        if (auto it = sessions_.find(playerId); it != sessions_.end()) {
            auto const oldGroup = it->second.groupId;
            sessions_.erase(it);
            // Keep detail lists current without sending periodic roster updates.
            for (auto const& [id, state] : sessions_) {
                roster.states.push_back(state);
                if (auto p = panelClients_.find(id); p != panelClients_.end()
                    && (p->second & core::Capabilities::kDetailPanel)) recipients.push_back(id);
            }
            groupsChanged = removeEmptyGroupLocked(oldGroup);
        }
        std::erase_if(snapshots_, [&](auto const& snap) { return snap.id == playerId; });
        volumeOverrides_.erase(playerId);
        panelClients_.erase(playerId);
        clientSettings_.erase(playerId);
        rateLimits_.erase(playerId);
    }
    for (auto const& id : recipients) transport_.send(id, roster);
    if (groupsChanged) {
        sendGroupListToAll();
    }
}

void ServerVoiceManager::updatePlayerSnapshots(std::vector<core::routing::PlayerSnapshot> snapshots) {
    std::lock_guard lock(mutex_);
    for (auto& snap : snapshots) {
        if (auto it = sessions_.find(snap.id); it != sessions_.end()) {
            snap.muted      = it->second.muted;
            snap.forceMuted = forceMuted_.contains(snap.id);
            snap.disabled   = it->second.disabled;
            snap.groupId    = it->second.groupId;
        } else {
            snap.disabled = true;
        }
    }
    snapshots_ = std::move(snapshots);
}

bool ServerVoiceManager::setForceMuted(core::PlayerId const& playerId, bool muted) {
    if (playerId == core::kNullUuid) return false;
    bool hasSession = false;
    {
        std::lock_guard lock(mutex_);
        if (muted) {
            forceMuted_.insert(playerId);
        } else {
            forceMuted_.erase(playerId);
        }
        refreshSnapshotLocked(playerId);
        hasSession = sessions_.contains(playerId);
    }
    if (hasSession) {
        transport_.send(playerId, core::protocol::AdminMuteNoticeMessage{muted});
    }
    return true;
}

bool ServerVoiceManager::isForceMuted(core::PlayerId const& playerId) const {
    std::lock_guard lock(mutex_);
    return forceMuted_.contains(playerId);
}

void ServerVoiceManager::applyClientSettingsFromServer(
    core::PlayerId const&                            playerId,
    core::protocol::ClientSettingsSyncMessage const& settings
) {
    {
        std::lock_guard lock(mutex_);
        clientSettings_[playerId] = settings;
        if (auto it = sessions_.find(playerId); it != sessions_.end()) {
            it->second.disabled = settings.deafened;
            refreshSnapshotLocked(playerId);
        }
    }
    transport_.send(playerId, settings);
}

core::protocol::PlayerVolumeOverrideMessage ServerVoiceManager::getPlayerVolumeOverride(
    core::PlayerId const& playerId, core::PlayerId const& targetId
) const {
    std::lock_guard lock(mutex_);
    if (auto it = volumeOverrides_.find(playerId); it != volumeOverrides_.end()) {
        if (auto ov = it->second.find(targetId); ov != it->second.end()) return ov->second;
    }
    return {targetId, 1.0f, false};
}

void ServerVoiceManager::sendPlayerVolumeOverride(
    core::PlayerId const& playerId,
    core::PlayerId const& targetId,
    float                 volume,
    bool                  localMuted
) {
    core::protocol::PlayerVolumeOverrideMessage msg;
    msg.targetPlayerId = targetId;
    msg.volume         = std::clamp(volume, 0.0f, 2.0f);
    msg.localMuted     = localMuted;
    {
        std::lock_guard lock(mutex_);
        volumeOverrides_[playerId][targetId] = msg;
    }
    transport_.send(playerId, msg);
}

bool ServerVoiceManager::createGroupForPlayer(
    core::PlayerId const& playerId,
    std::string const&    name,
    core::GroupType       type,
    std::string const&    password
) {
    if (!config_.groupsEnabled) return false;
    core::protocol::PlayerStateMessage updatedState;
    core::GroupId                      newGroupId = core::kNullUuid;
    {
        std::lock_guard lock(mutex_);
        auto&           st = sessions_[playerId];
        st.playerId        = playerId;
        if (st.name.empty() && nameResolver_) st.name = nameResolver_(playerId);

        ServerGroup grp;
        grp.info.id          = generateGroupId();
        grp.info.name        = name.empty() ? "Group" : name;
        grp.info.type        = type;
        grp.info.hasPassword = !password.empty();
        grp.password         = password;

        newGroupId = grp.info.id;
        router_.setGroup(grp.info);
        auto const oldGroup = st.groupId;
        st.groupId = newGroupId;
        removeEmptyGroupLocked(oldGroup);
        refreshSnapshotLocked(playerId);
        groups_.emplace(newGroupId, std::move(grp));
        updatedState.state = st;
    }
    broadcastControl(updatedState);
    sendGroupListToAll();
    notifyGroupChanged(playerId, newGroupId);
    return true;
}

bool ServerVoiceManager::joinGroupForPlayer(
    core::PlayerId const& playerId,
    core::GroupId const&  groupId,
    std::string const&    password
) {
    if (!config_.groupsEnabled) return false;
    core::protocol::PlayerStateMessage updatedState;
    bool                               groupsChanged = false;
    {
        std::lock_guard lock(mutex_);
        auto            gIt = groups_.find(groupId);
        if (gIt == groups_.end()) return false;
        if (gIt->second.info.hasPassword && gIt->second.password != password) return false;

        auto& st = sessions_[playerId];
        st.playerId = playerId;
        if (st.name.empty() && nameResolver_) st.name = nameResolver_(playerId);
        if (st.groupId == groupId) return true;
        auto const oldGroup = st.groupId;
        st.groupId = groupId;
        groupsChanged = removeEmptyGroupLocked(oldGroup);
        refreshSnapshotLocked(playerId);
        updatedState.state = st;
    }
    broadcastControl(updatedState);
    if (groupsChanged) sendGroupListToAll();
    notifyGroupChanged(playerId, groupId);
    return true;
}

void ServerVoiceManager::leaveGroupForPlayer(core::PlayerId const& playerId) {
    core::protocol::PlayerStateMessage updatedState;
    bool                               groupsChanged = false;
    bool                               wasInGroup    = false;
    {
        std::lock_guard lock(mutex_);
        auto            it = sessions_.find(playerId);
        if (it == sessions_.end()) return;
        auto const oldGroup = it->second.groupId;
        wasInGroup          = (oldGroup != core::kNullUuid);
        it->second.groupId  = core::kNullUuid;
        updatedState.state  = it->second;

        groupsChanged = removeEmptyGroupLocked(oldGroup);
        refreshSnapshotLocked(playerId);
    }
    broadcastControl(updatedState);
    if (groupsChanged) sendGroupListToAll();
    if (wasInGroup) notifyGroupChanged(playerId, core::kNullUuid);
}

std::optional<SessionSnapshot> ServerVoiceManager::getSession(core::PlayerId const& playerId) const {
    std::lock_guard lock(mutex_);
    auto            it = sessions_.find(playerId);
    if (it == sessions_.end()) return std::nullopt;

    SessionSnapshot snap;
    snap.state      = it->second;
    snap.forceMuted = forceMuted_.contains(playerId);
    if (auto sIt = clientSettings_.find(playerId); sIt != clientSettings_.end()) {
        snap.settings = sIt->second;
    }
    if (snap.state.groupId != core::kNullUuid) {
        if (auto gIt = groups_.find(snap.state.groupId); gIt != groups_.end()) {
            snap.groupName = gIt->second.info.name;
        }
    }
    return snap;
}

std::vector<SessionSnapshot> ServerVoiceManager::getAllSessions() const {
    std::lock_guard              lock(mutex_);
    std::vector<SessionSnapshot> out;
    out.reserve(sessions_.size());
    for (auto const& [id, st] : sessions_) {
        SessionSnapshot snap;
        snap.state      = st;
        snap.forceMuted = forceMuted_.contains(id);
        if (auto sIt = clientSettings_.find(id); sIt != clientSettings_.end()) snap.settings = sIt->second;
        if (st.groupId != core::kNullUuid) {
            if (auto gIt = groups_.find(st.groupId); gIt != groups_.end()) snap.groupName = gIt->second.info.name;
        }
        out.push_back(std::move(snap));
    }
    return out;
}

std::vector<core::GroupInfo> ServerVoiceManager::getAllGroups() const {
    std::lock_guard              lock(mutex_);
    std::vector<core::GroupInfo> out;
    out.reserve(groups_.size());
    for (auto const& [_, g] : groups_) out.push_back(g.info);
    return out;
}

std::size_t ServerVoiceManager::getGroupMemberCount(core::GroupId const& groupId) const {
    std::lock_guard lock(mutex_);
    std::size_t     count = 0;
    for (auto const& [_, st] : sessions_) {
        if (st.groupId == groupId) ++count;
    }
    return count;
}

void ServerVoiceManager::broadcastPositionalOpus(
    core::PlayerId const&    sourceId,
    int32_t                  dimensionId,
    core::Vec3f const&       position,
    float                    maxDistance,
    uint32_t                 sequenceNumber,
    std::span<uint8_t const> opusPayload
) {
    if (opusPayload.empty() || opusPayload.size() > core::AudioConstants::kMaxOpusPayloadBytes) return;

    std::vector<core::PlayerId> recipients;
    float const                 maxDistSq = maxDistance * maxDistance;
    {
        std::lock_guard lock(mutex_);
        for (auto const& snap : snapshots_) {
            if (snap.disabled || snap.dimensionId != dimensionId) continue;
            if (position.distanceSquaredTo(snap.headPos) <= maxDistSq) {
                recipients.push_back(snap.id);
            }
        }
    }

    core::protocol::EntityAudioMessage msg;
    msg.senderId       = sourceId;
    msg.sequenceNumber = sequenceNumber;
    msg.position       = position;
    msg.maxDistance    = maxDistance;
    msg.whispering     = false;
    msg.opusPayload.assign(opusPayload.begin(), opusPayload.end());

    for (auto const& id : recipients) {
        transport_.send(id, msg);
    }
}

void ServerVoiceManager::sendStaticOpusToPlayer(
    core::PlayerId const&    recipientId,
    core::PlayerId const&    sourceId,
    uint32_t                 sequenceNumber,
    std::span<uint8_t const> opusPayload
) {
    if (opusPayload.empty() || opusPayload.size() > core::AudioConstants::kMaxOpusPayloadBytes) return;
    core::protocol::StaticAudioMessage msg;
    msg.senderId       = sourceId;
    msg.groupId        = core::kNullUuid;
    msg.sequenceNumber = sequenceNumber;
    msg.opusPayload.assign(opusPayload.begin(), opusPayload.end());
    transport_.send(recipientId, msg);
}

uint64_t ServerVoiceManager::addSpeakListener(api::SpeakCallback cb) {
    std::lock_guard lock(mutex_);
    uint64_t const  id = nextListenerId_++;
    speakListeners_.emplace(id, std::move(cb));
    return id;
}

uint64_t ServerVoiceManager::addGroupListener(api::GroupCallback cb) {
    std::lock_guard lock(mutex_);
    uint64_t const  id = nextListenerId_++;
    groupListeners_.emplace(id, std::move(cb));
    return id;
}

void ServerVoiceManager::removeListener(uint64_t handle) {
    std::lock_guard lock(mutex_);
    speakListeners_.erase(handle);
    groupListeners_.erase(handle);
}

void ServerVoiceManager::handleHello(core::PlayerId const& senderId, core::protocol::HelloMessage const& msg) {
    core::protocol::WelcomeMessage          welcome;
    core::protocol::PlayerStatesSyncMessage statesSync;
    core::protocol::GroupListSyncMessage    groupsSync;
    core::protocol::PlayerStateMessage      joinBroadcast;
    bool                                    isForceMuted = false;
    bool                                    firstJoin = false;

    if (msg.protocolVersion != core::AudioConstants::kProtocolVersion) return;
    std::string resolvedName = nameResolver_ ? nameResolver_(senderId) : core::uuidToHex(senderId).substr(0, 8);

    {
        std::lock_guard lock(mutex_);
        auto [it, inserted] = sessions_.try_emplace(senderId);
        firstJoin = inserted;
        panelClients_[senderId] = msg.capabilities;
        auto& st = it->second;
        st.playerId        = senderId;
        st.name            = std::move(resolvedName);
        isForceMuted       = forceMuted_.contains(senderId);
        joinBroadcast.state = st;
        refreshSnapshotLocked(senderId);

        welcome.protocolVersion  = core::AudioConstants::kProtocolVersion;
        welcome.capabilities     = msg.capabilities & core::Capabilities::kAllV1;
        if (config_.transportMode == "relay") welcome.capabilities |= core::Capabilities::kRelayRequired;
        welcome.sampleRate       = core::AudioConstants::kSampleRate;
        welcome.frameDurationMs  = core::AudioConstants::kFrameDurationMs;
        welcome.maxVoiceDistance = config_.maxVoiceDistance;
        welcome.whisperDistance  = config_.whisperDistance;
        welcome.groupsEnabled    = config_.groupsEnabled;
        welcome.opusBitrateBps   = config_.opusBitrateBps;
        welcome.enableDtx        = config_.enableDtx;

        statesSync.states.reserve(sessions_.size());
        for (auto const& [_, s] : sessions_) statesSync.states.push_back(s);

        groupsSync.groups.reserve(groups_.size());
        for (auto const& [_, g] : groups_) groupsSync.groups.push_back(g.info);
    }

    transport_.send(senderId, welcome);
    transport_.send(senderId, statesSync);
    transport_.send(senderId, groupsSync);
    if (firstJoin) broadcastControl(joinBroadcast);

    if (isForceMuted) {
        transport_.send(senderId, core::protocol::AdminMuteNoticeMessage{true});
    }

    if (config_.transportMode == "relay") {
        // External Relay mode: derive stateless session key locally -> 0 bytes of audio traffic on BDS!
        core::protocol::UdpAuthInfoMessage udpInfo;
        udpInfo.serverHost = config_.udpPublicHost;
        udpInfo.udpPort    = config_.udpPort;
        udpInfo.secret     = core::crypto::Aes128Gcm::deriveSessionKey(config_.relayMasterSecret, senderId);
        udpInfo.isRelay    = true;
        transport_.send(senderId, udpInfo);
    } else if (config_.transportMode == "udp" && udpSecretIssuer_) {
        if (auto secret = udpSecretIssuer_(senderId)) {
            core::protocol::UdpAuthInfoMessage udpInfo;
            udpInfo.serverHost = config_.udpPublicHost;
            udpInfo.udpPort    = config_.udpPort;
            udpInfo.secret     = *secret;
            udpInfo.isRelay    = false;
            transport_.send(senderId, udpInfo);
        }
    }
}

void ServerVoiceManager::handlePlayerState(
    core::PlayerId const&                     senderId,
    core::protocol::PlayerStateMessage const& msg
) {
    core::protocol::PlayerStateMessage broadcastMsg;
    {
        std::lock_guard lock(mutex_);
        auto it = sessions_.find(senderId);
        if (it == sessions_.end()) return;
        auto& st = it->second;
        if (st.muted == msg.state.muted && st.disabled == msg.state.disabled) return;
        st.muted           = msg.state.muted;
        st.disabled        = msg.state.disabled;
        refreshSnapshotLocked(senderId);
        broadcastMsg.state = st;
    }
    broadcastControl(broadcastMsg);
}

void ServerVoiceManager::handleGroupAction(
    core::PlayerId const&                     senderId,
    core::protocol::GroupActionMessage const& msg
) {
    if (!config_.groupsEnabled) return;
    if (msg.action == core::protocol::GroupActionKind::Create) {
        createGroupForPlayer(senderId, msg.name, msg.type, msg.password);
    } else if (msg.action == core::protocol::GroupActionKind::Join) {
        joinGroupForPlayer(senderId, msg.groupId, msg.password);
    } else if (msg.action == core::protocol::GroupActionKind::Leave) {
        leaveGroupForPlayer(senderId);
    }
}

void ServerVoiceManager::handleClientSettings(
    core::PlayerId const&                            senderId,
    core::protocol::ClientSettingsSyncMessage const& msg
) {
    std::lock_guard lock(mutex_);
    clientSettings_[senderId] = msg;
    if (auto it = sessions_.find(senderId); it != sessions_.end()) {
        it->second.disabled = msg.deafened;
        refreshSnapshotLocked(senderId);
    }
}

void ServerVoiceManager::handleMicAudio(core::PlayerId const& senderId, core::protocol::MicAudioMessage const& msg) {
    if (config_.transportMode == "relay") return;
    if (msg.opusPayload.empty() || msg.opusPayload.size() > core::AudioConstants::kMaxOpusPayloadBytes) {
        return;
    }

    std::vector<core::routing::AudioBatch> routed;
    std::vector<api::SpeakCallback>          speakCbs;
    {
        std::lock_guard lock(mutex_);
        if (!sessions_.contains(senderId) || forceMuted_.contains(senderId) || !checkRateLimit(senderId)) {
            return;
        }

        core::routing::PlayerSnapshot const* speakerSnap = nullptr;
        for (auto const& snap : snapshots_) {
            if (snap.id == senderId) {
                speakerSnap = &snap;
                break;
            }
        }
        if (!speakerSnap || speakerSnap->muted || speakerSnap->disabled) return;

        routed = router_.routeAudio(*speakerSnap, msg, snapshots_);

        if (!speakListeners_.empty()) {
            speakCbs.reserve(speakListeners_.size());
            for (auto const& [_, cb] : speakListeners_) speakCbs.push_back(cb);
        }
    }

    for (auto const& cb : speakCbs) {
        if (cb) cb(senderId, msg.whispering, msg.opusPayload.size());
    }

    for (auto const& batch : routed) {
        for (auto const& id : batch.recipients) transport_.send(id, batch.message);
    }
}

bool ServerVoiceManager::checkRateLimit(core::PlayerId const& senderId) {
    auto const now = std::chrono::steady_clock::now();
    auto&      rl  = rateLimits_[senderId];
    if (rl.count == 0 || (now - rl.windowStart) >= std::chrono::seconds(1)) {
        rl.windowStart = now;
        rl.count       = 1;
        return true;
    }
    if (rl.count >= config_.maxPacketsPerSec) {
        return false;
    }
    ++rl.count;
    return true;
}

void ServerVoiceManager::broadcastControl(core::protocol::VoiceMessage const& msg) {
    std::vector<core::PlayerId> recipients;
    {
        std::lock_guard lock(mutex_);
        recipients.reserve(sessions_.size());
        for (auto const& [id, _] : sessions_) recipients.push_back(id);
    }
    for (auto const& id : recipients) {
        transport_.send(id, msg);
    }
}

void ServerVoiceManager::sendGroupListToAll() {
    core::protocol::GroupListSyncMessage sync;
    std::vector<core::PlayerId>          recipients;
    {
        std::lock_guard lock(mutex_);
        sync.groups.reserve(groups_.size());
        for (auto const& [_, g] : groups_) sync.groups.push_back(g.info);
        recipients.reserve(sessions_.size());
        for (auto const& [id, _] : sessions_) recipients.push_back(id);
    }
    for (auto const& id : recipients) {
        transport_.send(id, sync);
    }
}

void ServerVoiceManager::notifyGroupChanged(core::PlayerId const& playerId, core::GroupId const& newGroupId) {
    std::vector<api::GroupCallback> cbs;
    {
        std::lock_guard lock(mutex_);
        cbs.reserve(groupListeners_.size());
        for (auto const& [_, cb] : groupListeners_) cbs.push_back(cb);
    }
    for (auto const& cb : cbs) {
        if (cb) cb(playerId, newGroupId);
    }
}

} // namespace svc::server
