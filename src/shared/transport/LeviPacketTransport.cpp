#include "shared/transport/LeviPacketTransport.h"

#include <system_error>
#include <utility>
#include <vector>

#include "core/protocol/MessageCodec.h"
#include "ll/api/network/packet/Packet.h"
#include "ll/api/network/packet/PacketRegistrar.h"
#include "ll/api/service/Bedrock.h"
#include "mc/common/SubClientId.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/deps/core/utility/ReadOnlyBinaryStream.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/server/ServerPlayer.h"
#include "mc/world/actor/player/Player.h"
#include "shared/UuidUtils.h"

namespace svc::shared {

namespace {

LeviPacketTransport* g_activeTransport = nullptr;

class VoicePacket final : public ll::network::Packet {
public:
    static constexpr std::string_view kPacketId = "levi_svc:voice";
    static constexpr uint             kVersion  = 1;
    static constexpr bool             kOptional = true;

    std::vector<uint8_t> payload;

    [[nodiscard]] ::std::string_view getName() const override { return kPacketId; }
    [[nodiscard]] ll::network::PacketRuntimeId getRuntimeId() const override {
        return ll::network::makePacketRuntimeId(kPacketId, kVersion);
    }

    [[nodiscard]] static bool canSendTo(Player const& player) {
        return ll::network::Packet::canSendTo(ll::network::makePacketRuntimeId(kPacketId, kVersion), player);
    }

    [[nodiscard]] static bool canSendToServer() {
        return ll::network::Packet::canSendToServer(ll::network::makePacketRuntimeId(kPacketId, kVersion));
    }

    void write(::BinaryStream& bs) const override {
        if (!payload.empty()) {
            bs.mBuffer.append(reinterpret_cast<char const*>(payload.data()), payload.size());
        }
    }

    ::Bedrock::Result<void> read(::ReadOnlyBinaryStream& bs) override {
        auto const remaining = bs.mView.size() - bs.mReadPointer;
        if (remaining > 0) {
            payload.resize(remaining);
            auto res = bs.read(payload.data(), remaining);
            if (!res.has_value()) {
                return nonstd::make_unexpected(::Bedrock::ErrorInfo{std::make_error_code(std::errc::io_error)});
            }
        }
        return {};
    }
};

class VoicePacketHandler final : public ll::network::IPacketHandler {
public:
    void handle(
        ::NetworkIdentifier const& netId,
        ::NetEventCallback&,
        ll::network::PacketSide,
        ll::network::Packet const& basePacket
    ) const override {
        auto* transport = g_activeTransport;
        if (!transport) return;

        auto const& packet = static_cast<VoicePacket const&>(basePacket);

        core::PlayerId peerId = core::kNullUuid;
        if (transport->mode() == TransportMode::Server) {
            auto snh = ll::service::getServerNetworkHandler();
            if (!snh) return;
            auto* player = snh->_getServerPlayer(netId, ::SubClientId::PrimaryClient);
            if (!player) return;
            peerId = playerIdFromMceUuid(player->getUuid());
            transport->rememberPlayer(peerId, player);
        }
        transport->onRawPayloadReceived(packet.payload, peerId);
    }
};

VoicePacketHandler handler;

void ensureVoicePacketRegistered() {
    static bool const registered = [] {
        auto&      registrar = ll::network::PacketRegistrar::getInstance();
        auto const runtimeId = ll::network::makePacketRuntimeId(VoicePacket::kPacketId, VoicePacket::kVersion);
        registrar.registerPacket(
            VoicePacket::kPacketId,
            runtimeId,
            []() -> std::unique_ptr<ll::network::Packet> { return std::make_unique<VoicePacket>(); },
            ll::network::PacketSide::Both,
            VoicePacket::kOptional
        );
        registrar.registerHandler(VoicePacket::kPacketId, runtimeId, handler, ll::network::PacketSide::Both);
        return true;
    }();
    (void)registered;
}

} // namespace

LeviPacketTransport::LeviPacketTransport(TransportMode mode, PlayerResolver resolver)
: mode_(mode),
  resolver_(std::move(resolver)) {
    ensureVoicePacketRegistered();
    g_activeTransport = this;
}

LeviPacketTransport::~LeviPacketTransport() {
    if (g_activeTransport == this) {
        g_activeTransport = nullptr;
    }
}

// Some local world exits skip the LL disconnect callback. Re-advertise our
// optional client handler once on re-entry so the new session can reply.
void LeviPacketTransport::refreshClientHandler() {
    if (mode_ != TransportMode::Client || !VoicePacket::canSendToServer()) return;
    auto& registrar = ll::network::PacketRegistrar::getInstance();
    auto id = ll::network::makePacketRuntimeId(VoicePacket::kPacketId, VoicePacket::kVersion);
    auto side = ll::network::PacketSide::Client;
    auto current = registrar.getHandler(id, side);
    if (!current || &*current != &handler) return;
    if (registrar.unregisterHandler(id, side)) registrar.registerHandler(VoicePacket::kPacketId, id, handler, side);
}

void LeviPacketTransport::setMessageHandler(MessageHandler handler) {
    std::lock_guard lock(handlerMutex_);
    handler_ = std::move(handler);
}

void LeviPacketTransport::clearMessageHandler() {
    std::lock_guard lock(handlerMutex_);
    handler_ = {};
}

void LeviPacketTransport::rememberPlayer(core::PlayerId const& peerId, Player* player) {
    if (mode_ != TransportMode::Server || !player) return;
    std::lock_guard lock(playersMutex_);
    cachedPlayers_.insert_or_assign(peerId, player);
}

void LeviPacketTransport::forgetPlayer(core::PlayerId const& peerId) {
    std::lock_guard lock(playersMutex_);
    cachedPlayers_.erase(peerId);
}

void LeviPacketTransport::clearPlayers() {
    std::lock_guard lock(playersMutex_);
    cachedPlayers_.clear();
}

void LeviPacketTransport::send(core::PlayerId const& peerId, core::protocol::VoiceMessage const& message) {
    auto bytes = core::protocol::MessageCodec::encode(message);
    if (bytes.empty()) return;

    VoicePacket packet;
    packet.payload = std::move(bytes);

    if (core::protocol::isRealtimeAudioMessage(message)) {
        packet.mPriority     = PacketPriority::ImmediatePriority;
        packet.mReliability  = NetworkPeer::Reliability::Unreliable;
        packet.mCompressible = Compressibility::Incompressible;
    } else {
        packet.mPriority     = PacketPriority::HighPriority;
        packet.mReliability  = NetworkPeer::Reliability::ReliableOrdered;
        packet.mCompressible = Compressibility::Compressible;
    }

    if (mode_ == TransportMode::Client) {
        if (VoicePacket::canSendToServer()) {
            packet.sendToServer();
        }
        return;
    }

    Player* player = resolver_ ? resolver_(peerId) : nullptr;
    if (!player) {
        std::lock_guard lock(playersMutex_);
        if (auto it = cachedPlayers_.find(peerId); it != cachedPlayers_.end()) {
            player = it->second;
        }
    }
    if (player && VoicePacket::canSendTo(*player)) {
        packet.sendToClient(player->getNetworkIdentifier(), ::SubClientId::PrimaryClient);
    }
}

void LeviPacketTransport::onRawPayloadReceived(std::span<uint8_t const> payload, core::PlayerId const& peerId) {
    auto decoded = core::protocol::MessageCodec::decode(payload);
    if (!decoded) return;

    MessageHandler handler;
    {
        std::lock_guard lock(handlerMutex_);
        handler = handler_;
    }
    if (handler) {
        handler(peerId, *decoded);
    }
}

} // namespace svc::shared
