#include "core/routing/VoiceRouterCore.h"

namespace svc::core::routing {

VoiceRouterCore::VoiceRouterCore(RouterConfig config) : config_(config) {}

void VoiceRouterCore::setGroup(GroupInfo const& group) {
    if (group.id == kNullUuid) return;
    groups_.insert_or_assign(group.id, group);
}

void VoiceRouterCore::removeGroup(GroupId const& groupId) { groups_.erase(groupId); }

GroupType VoiceRouterCore::getGroupType(GroupId const& groupId) const noexcept {
    auto it = groups_.find(groupId);
    if (it == groups_.end()) return GroupType::Normal;
    return it->second.type;
}

std::vector<AudioBatch> VoiceRouterCore::routeAudio(
    PlayerSnapshot const&            speaker,
    protocol::MicAudioMessage const& micAudio,
    std::span<PlayerSnapshot const>  listeners
) const {
    std::vector<AudioBatch> out;
    if (speaker.muted || speaker.forceMuted || speaker.disabled || micAudio.opusPayload.empty()) {
        return out;
    }

    bool const      speakerInGroup   = config_.groupsEnabled && speaker.groupId != kNullUuid;
    GroupType const speakerGroupType = speakerInGroup ? getGroupType(speaker.groupId) : GroupType::Normal;

    float const effectiveDist = micAudio.whispering ? config_.whisperDistance : config_.maxVoiceDistance;
    float const maxDistSq     = effectiveDist * effectiveDist;

    // Only two payloads are possible for one mic frame. Keep ownership of
    // each once, preserving the different group and proximity semantics.
    out.reserve(2);
    AudioBatch* group = nullptr;
    AudioBatch* nearby = nullptr;

    for (auto const& listener : listeners) {
        if (listener.id == speaker.id || listener.disabled) {
            continue;
        }

        // 1. Same group -> always StaticAudio (ignores distance & dimension)
        if (speakerInGroup && listener.groupId == speaker.groupId) {
            if (!group) {
                protocol::StaticAudioMessage msg;
                msg.senderId = speaker.id;
                msg.groupId = speaker.groupId;
                msg.sequenceNumber = micAudio.sequenceNumber;
                msg.opusPayload = micAudio.opusPayload;
                group = &out.emplace_back(AudioBatch{{}, std::move(msg)});
                group->recipients.reserve(listeners.size());
            }
            group->recipients.push_back(listener.id);
            continue;
        }

        // 2. Group isolation rules (matching Simple Voice Chat):
        // - If speaker is in Normal or Isolated group, non-group members do NOT hear speaker.
        //   (Only Open group allows non-members to hear speaker via proximity.)
        if (speakerInGroup && speakerGroupType != GroupType::Open) {
            continue;
        }
        // - If listener is in an Isolated group, they do NOT hear non-group proximity speakers.
        bool const listenerInGroup = config_.groupsEnabled && listener.groupId != kNullUuid;
        if (listenerInGroup && getGroupType(listener.groupId) == GroupType::Isolated) {
            continue;
        }

        // 3. Proximity check (same dimension & within effectiveDist)
        if (listener.dimensionId != speaker.dimensionId) {
            continue;
        }
        if (speaker.headPos.distanceSquaredTo(listener.headPos) > maxDistSq) {
            continue;
        }

        if (!nearby) {
            protocol::EntityAudioMessage msg;
            msg.senderId = speaker.id;
            msg.sequenceNumber = micAudio.sequenceNumber;
            msg.position = speaker.headPos;
            msg.maxDistance = effectiveDist;
            msg.whispering = micAudio.whispering;
            msg.opusPayload = micAudio.opusPayload;
            nearby = &out.emplace_back(AudioBatch{{}, std::move(msg)});
            nearby->recipients.reserve(listeners.size());
        }
        nearby->recipients.push_back(listener.id);
    }

    return out;
}

} // namespace svc::core::routing
