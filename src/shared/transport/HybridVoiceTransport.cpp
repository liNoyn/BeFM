#include "shared/transport/HybridVoiceTransport.h"

#include <algorithm>

namespace svc::shared {

HybridVoiceTransport::HybridVoiceTransport(TransportMode mode, LeviPacketTransport::PlayerResolver resolver)
: mode_(mode),
  levi_(mode, std::move(resolver)) {
    levi_.setMessageHandler([this](core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
        dispatchMessage(peerId, msg);
    });
}

HybridVoiceTransport::~HybridVoiceTransport() {
    clearMessageHandler();
    stopUdp();
    levi_.clearMessageHandler();
}

bool HybridVoiceTransport::enableUdpServer(uint16_t bindPort) {
    if (mode_ != TransportMode::Server) return false;
    bool const ok = udp_.startServer(
        bindPort,
        [this](core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
            if (std::holds_alternative<core::protocol::MicAudioMessage>(msg)) enqueue(peerId, msg);
        },
        [this](core::PlayerId const& peerId) {
            enqueue(peerId, core::protocol::UdpAuthAckMessage{true});
        }
    );
    udpEnabled_.store(ok);
    return ok;
}

core::crypto::Aes128Gcm::Key HybridVoiceTransport::issueUdpSecretForPeer(core::PlayerId const& peerId) {
    auto const key = core::crypto::Aes128Gcm::generateRandomKey();
    udp_.registerClientSecret(peerId, key);
    return key;
}

void HybridVoiceTransport::removeUdpPeer(core::PlayerId const& peerId) { udp_.removeClient(peerId); }

bool HybridVoiceTransport::connectUdpClient(
    std::string const&                  serverHost,
    uint16_t                            serverPort,
    core::PlayerId const&               localPlayerId,
    core::crypto::Aes128Gcm::Key const& secret
) {
    if (mode_ != TransportMode::Client) return false;
    std::lock_guard socketLock(clientSocketMutex_);
    udpEnabled_.store(false);
    bool const ok = udp_.startClient(
        serverHost,
        serverPort,
        localPlayerId,
        secret,
        [this](core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
            if (std::holds_alternative<core::protocol::EntityAudioMessage>(msg)
                || std::holds_alternative<core::protocol::StaticAudioMessage>(msg)) dispatchMessage(peerId, msg);
        }
    );
    udpEnabled_.store(ok);
    return ok;
}

void HybridVoiceTransport::stopUdp() {
    std::lock_guard socketLock(clientSocketMutex_);
    udpEnabled_.store(false);
    udp_.stop();
    std::lock_guard lock(queueMutex_);
    pending_.clear();
}

void HybridVoiceTransport::forgetPlayer(core::PlayerId const& peerId) {
    {
        std::lock_guard lock(queueMutex_);
        std::erase_if(pending_, [&](auto const& p) { return p.peer == peerId; });
    }
    levi_.forgetPlayer(peerId);
    udp_.removeClient(peerId);
}

// RakNet, player lookup and server callbacks must run on the game thread.
void HybridVoiceTransport::enqueue(core::PlayerId const& peer, core::protocol::VoiceMessage const& message) {
    std::lock_guard lock(queueMutex_);
    if (pending_.size() >= (mode_ == TransportMode::Server ? 512u : 6u)) pending_.pop_front();
    pending_.push_back({peer, message, std::chrono::steady_clock::now()});
}

void HybridVoiceTransport::flushGameThread() {
    std::deque<Pending> batch;
    {
        std::lock_guard lock(queueMutex_);
        if (pending_.empty()) return;
        batch.swap(pending_);
    }
    auto const now = std::chrono::steady_clock::now();
    for (auto const& p : batch) {
        if (now - p.queued > std::chrono::milliseconds(150)) continue;
        if (mode_ == TransportMode::Server && std::holds_alternative<core::protocol::MicAudioMessage>(p.message))
            dispatchMessage(p.peer, p.message);
        else
            levi_.send(p.peer, p.message);
    }
}

void HybridVoiceTransport::send(core::PlayerId const& peerId, core::protocol::VoiceMessage const& message) {
    std::unique_lock socketLock(clientSocketMutex_, std::defer_lock);
    if (mode_ == TransportMode::Client && core::protocol::isRealtimeAudioMessage(message)) socketLock.lock();
    // External relay messages MUST ONLY traverse the standalone UDP socket — never the BDS RakNet link!
    bool const isRelayOnly = std::holds_alternative<core::protocol::RelayAudioMessage>(message)
                          || std::holds_alternative<core::protocol::RelayPresenceMessage>(message);
    if (isRelayOnly) {
        if (udpEnabled_.load() && mode_ == TransportMode::Client && udp_.isClientAuthenticated()) {
            udp_.sendAudio(peerId, message);
        }
        return;
    }

    if (udpEnabled_.load() && core::protocol::isRealtimeAudioMessage(message)) {
        if (mode_ == TransportMode::Client && udp_.isClientAuthenticated()) {
            if (udp_.sendAudio(peerId, message)) return;
        } else if (mode_ == TransportMode::Server && udp_.isPeerAuthenticated(peerId)) {
            if (udp_.sendAudio(peerId, message)) return;
        }
    }
    if (mode_ == TransportMode::Client && std::holds_alternative<core::protocol::MicAudioMessage>(message))
        enqueue(peerId, message);
    else
        levi_.send(peerId, message);
}

void HybridVoiceTransport::setMessageHandler(MessageHandler handler) {
    std::lock_guard lock(handlerMutex_);
    handler_ = std::move(handler);
}

void HybridVoiceTransport::clearMessageHandler() {
    std::lock_guard lock(handlerMutex_);
    handler_ = {};
}

void HybridVoiceTransport::dispatchMessage(core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
    MessageHandler h;
    {
        std::lock_guard lock(handlerMutex_);
        h = handler_;
    }
    if (h) h(peerId, msg);
}

} // namespace svc::shared
