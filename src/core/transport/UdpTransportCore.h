#pragma once

#include <atomic>
#include "core/transport/LinkQuality.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>

#include "core/Types.h"
#include "core/crypto/AesGcm.h"
#include "core/protocol/Messages.h"

namespace svc::core::transport {

// Standalone AES-128-GCM encrypted UDP transport for real-time audio datagrams
// (matching Simple Voice Chat's dedicated UDP data plane on port 24454).
class UdpTransportCore {
public:
    using AudioCallback  = std::function<void(PlayerId const& peerId, protocol::VoiceMessage const& msg)>;
    using AuthCallback   = std::function<void(PlayerId const& peerId)>;
    using SecretResolver = std::function<std::optional<crypto::Aes128Gcm::Key>(PlayerId const& peerId)>;

    UdpTransportCore();
    ~UdpTransportCore();

    UdpTransportCore(UdpTransportCore const&)            = delete;
    UdpTransportCore& operator=(UdpTransportCore const&) = delete;

    // Server mode: bind to IPv4 UDP port (pass 0 for OS-assigned ephemeral port).
    bool startServer(
        uint16_t       bindPort,
        AudioCallback  onAudio,
        AuthCallback   onClientAuthed = {},
        SecretResolver secretResolver = {}
    );

    // Client mode: connect socket to remote server host:port with negotiated secret.
    bool startClient(
        std::string const&     serverHost,
        uint16_t               serverPort,
        PlayerId const&        localPlayerId,
        crypto::Aes128Gcm::Key secret,
        AudioCallback          onAudio,
        AuthCallback           onAuthed = {}
    );

    void stop();

    [[nodiscard]] bool     isRunning() const noexcept { return running_.load(); }
    LinkQuality quality() const {
        std::lock_guard lock(qualityMutex_);
        return quality_;
    }
    [[nodiscard]] bool     isClientAuthenticated() const noexcept { return clientAuthed_.load(); }
    [[nodiscard]] uint16_t boundPort() const noexcept { return boundPort_.load(); }

    // Server side: register/revoke per-player AES-128-GCM secret
    void registerClientSecret(PlayerId const& playerId, crypto::Aes128Gcm::Key const& secret);
    void removeClient(PlayerId const& playerId);
    [[nodiscard]] bool isPeerAuthenticated(PlayerId const& playerId) const;

    // Send an encrypted audio VoiceMessage (server->peerId or client->server)
    bool sendAudio(PlayerId const& targetPeerId, protocol::VoiceMessage const& message);

    // Serialize a common frame once, seal and send it separately for each listener.
    void sendAudioBatch(std::span<PlayerId const> recipients, protocol::VoiceMessage const& message);

    // Client side: send auth handshake datagram
    bool sendClientAuth();

private:
    struct PeerEndpoint {
        crypto::Aes128Gcm::Key secret{};
        bool                   hasAddr = false;
        std::chrono::steady_clock::time_point lastSeen{};
        uint32_t               ipv4Net = 0; // network byte order
        uint16_t               portNet = 0; // network byte order
    };

    enum class DatagramKind : uint8_t {
        Auth      = 0x01,
        AuthAck   = 0x02,
        Audio     = 0x03,
        Keepalive = 0x04,
    };

    bool sendServerFrame(PlayerId const& peerId, std::span<uint8_t const> encoded);
    void receiveLoop();
    void handleDatagram(uint8_t const* data, std::size_t len, uint32_t srcIpNet, uint16_t srcPortNet);
    bool sendRawTo(uint8_t const* data, std::size_t len, uint32_t dstIpNet, uint16_t dstPortNet);

    std::atomic<bool>     running_{false};
    std::atomic<bool>     isServer_{false};
    std::atomic<bool>     clientAuthed_{false};
    std::atomic<uint16_t> boundPort_{0};

    std::uintptr_t sock_ = static_cast<std::uintptr_t>(~0ULL);
    std::thread    recvThread_;
    mutable std::mutex qualityMutex_;
    LinkQuality quality_;
    std::chrono::steady_clock::time_point probeSent_{};
    bool outstanding_ = false;
    std::chrono::steady_clock::time_point lastAck_{}; // receive thread only

    AudioCallback  onAudio_;
    AuthCallback   onAuth_;
    SecretResolver secretResolver_;

    // Client state
    PlayerId               localPlayerId_ = kNullUuid;
    crypto::Aes128Gcm::Key clientSecret_{};
    uint32_t               remoteIpNet_   = 0;
    uint16_t               remotePortNet_ = 0;

    // Server state
    mutable std::mutex                                      peersMutex_;
    std::unordered_map<PlayerId, PeerEndpoint, UuidHash>    peers_;
};

} // namespace svc::core::transport
