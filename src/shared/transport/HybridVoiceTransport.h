#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <deque>
#include <chrono>
#include <string>

#include "core/crypto/AesGcm.h"
#include "core/transport/UdpTransportCore.h"
#include "shared/transport/IVoiceTransport.h"
#include "shared/transport/LeviPacketTransport.h"

namespace svc::shared {

// Hybrid transport:
// - Control plane ALWAYS uses LeviPacketTransport (RakNet ReliableOrdered).
// - Audio data plane uses LeviPacketTransport (RakNet Unreliable) by default,
//   or AES-128-GCM encrypted standalone UDP (UdpTransportCore) when enabled and authenticated.
class HybridVoiceTransport final : public IVoiceTransport {
public:
    HybridVoiceTransport(TransportMode mode, LeviPacketTransport::PlayerResolver resolver = {});
    ~HybridVoiceTransport() override;

    // Server: enable standalone UDP audio socket on bindPort (default 24454).
    bool enableUdpServer(uint16_t bindPort);

    // Server: register AES-128-GCM secret for a player and return it to send via UdpAuthInfoMessage.
    core::crypto::Aes128Gcm::Key issueUdpSecretForPeer(core::PlayerId const& peerId);
    void                         removeUdpPeer(core::PlayerId const& peerId);

    // Client: start encrypted UDP socket using info received in UdpAuthInfoMessage.
    bool connectUdpClient(
        std::string const&                 serverHost,
        uint16_t                           serverPort,
        core::PlayerId const&              localPlayerId,
        core::crypto::Aes128Gcm::Key const& secret
    );

    void stopUdp();
    void flushGameThread();
    void refreshClientHandler() { levi_.refreshClientHandler(); }

    [[nodiscard]] bool     isUdpEnabled() const noexcept override { return udpEnabled_.load(); }
    svc::core::transport::LinkQuality quality() const override { return udp_.quality(); }
    [[nodiscard]] bool     isUdpClientReady() const noexcept override { return udp_.isClientAuthenticated(); }
    [[nodiscard]] uint16_t udpBoundPort() const noexcept { return udp_.boundPort(); }

    void send(core::PlayerId const& peerId, core::protocol::VoiceMessage const& message) override;
    void setMessageHandler(MessageHandler handler) override;
    void clearMessageHandler() override;

    void rememberPlayer(core::PlayerId const& peerId, Player* player) { levi_.rememberPlayer(peerId, player); }
    void forgetPlayer(core::PlayerId const& peerId);
    void clearPlayers() { levi_.clearPlayers(); }

private:
    void dispatchMessage(core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg);

    struct Pending {
        core::PlayerId peer;
        core::protocol::VoiceMessage message;
        std::chrono::steady_clock::time_point queued;
    };
    void enqueue(core::PlayerId const& peer, core::protocol::VoiceMessage const& message);
    std::mutex queueMutex_;
    std::deque<Pending> pending_;
    std::mutex clientSocketMutex_;
    TransportMode                  mode_;
    LeviPacketTransport            levi_;
    core::transport::UdpTransportCore udp_;
    std::atomic<bool>              udpEnabled_{false};
    std::mutex                     handlerMutex_;
    MessageHandler                 handler_;
};

} // namespace svc::shared
