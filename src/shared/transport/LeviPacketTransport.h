#pragma once

#include <functional>
#include <mutex>
#include <span>
#include <unordered_map>

#include "core/Types.h"
#include "shared/transport/IVoiceTransport.h"

class Player;

namespace svc::shared {

class LeviPacketTransport final : public IVoiceTransport {
public:
    using PlayerResolver = std::function<Player*(core::PlayerId const&)>;

    explicit LeviPacketTransport(TransportMode mode, PlayerResolver resolver = {});
    ~LeviPacketTransport() override;

    [[nodiscard]] TransportMode mode() const noexcept { return mode_; }

    void send(core::PlayerId const& peerId, core::protocol::VoiceMessage const& message) override;
    void setMessageHandler(MessageHandler handler) override;
    void clearMessageHandler() override;

    void refreshClientHandler();
    void rememberPlayer(core::PlayerId const& peerId, Player* player);
    void forgetPlayer(core::PlayerId const& peerId);
    void clearPlayers();

    void onRawPayloadReceived(std::span<uint8_t const> payload, core::PlayerId const& peerId);

private:
    TransportMode                                               mode_;
    PlayerResolver                                              resolver_;
    std::mutex                                                  handlerMutex_;
    MessageHandler                                              handler_;
    std::mutex                                                  playersMutex_;
    std::unordered_map<core::PlayerId, Player*, core::UuidHash> cachedPlayers_;
};

} // namespace svc::shared
