#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include "core/Types.h"
#include "core/protocol/Messages.h"
#include "core/routing/VoiceRouterCore.h"
#include "core/transport/UdpTransportCore.h"

namespace svc::relay {

struct RelayConfig {
    uint16_t    bindPort         = 24454;
    std::string masterSecret     = "change-me-shared-relay-secret";
    float       maxVoiceDistance = core::AudioConstants::kDefaultVoiceDist;
    float       whisperDistance  = core::AudioConstants::kDefaultWhisperDist;
    bool        groupsEnabled    = true;
    int         maxPacketsPerSec = 60;
};

// Standalone UDP voice relay server.
// Routes voice packets independently of the game server.
class RelayServer {
public:
    explicit RelayServer(RelayConfig config = {});
    ~RelayServer();

    bool start();
    void stop();

    [[nodiscard]] bool        isRunning() const noexcept { return udp_.isRunning(); }
    [[nodiscard]] uint16_t    boundPort() const noexcept { return udp_.boundPort(); }
    [[nodiscard]] std::size_t activePeerCount() const;

private:
    struct PeerRecord {
        core::routing::PlayerSnapshot         snapshot;
        core::GroupType                       groupType = core::GroupType::Normal;
        std::chrono::steady_clock::time_point lastSeen{};
        std::chrono::steady_clock::time_point rateWindowStart{};
        int                                   rateCount = 0;
    };

    void handleMessage(core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg);
    void removeEmptyGroupLocked(core::GroupId const& groupId);
    void pruneStalePeersLocked(std::chrono::steady_clock::time_point now);

    RelayConfig                                              config_;
    core::transport::UdpTransportCore                        udp_;
    mutable std::mutex                                       mutex_;
    core::routing::VoiceRouterCore                           router_;
    std::unordered_map<core::PlayerId, PeerRecord, core::UuidHash> peers_;
};

} // namespace svc::relay
