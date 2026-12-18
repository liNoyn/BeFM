#pragma once

#include <functional>
#include "core/transport/LinkQuality.h"

#include "core/Types.h"
#include "core/protocol/Messages.h"

namespace svc::shared {

enum class TransportMode {
    Server,
    Client,
};

class IVoiceTransport {
public:
    using MessageHandler = std::function<void(core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg)>;

    virtual core::transport::LinkQuality quality() const { return {}; }
    virtual ~IVoiceTransport() = default;

    [[nodiscard]] virtual bool isUdpClientReady() const noexcept { return false; }
    [[nodiscard]] virtual bool isUdpEnabled() const noexcept { return false; }
    virtual void send(core::PlayerId const& peerId, core::protocol::VoiceMessage const& message) = 0;
    virtual void setMessageHandler(MessageHandler handler)                                       = 0;
    virtual void clearMessageHandler()                                                           = 0;
};

} // namespace svc::shared
