#pragma once

#include <memory>

#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"

namespace svc::shared {
class HybridVoiceTransport;
}

namespace svc::server {

class ServerVoiceManager;
class VoiceForms;

class ServerMod {
public:
    static ServerMod& getInstance();

    ServerMod();
    ~ServerMod();

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return self_; }

    bool load();
    bool enable();
    bool disable();
    bool unload();

private:
    ll::mod::NativeMod&                           self_;
    std::unique_ptr<shared::HybridVoiceTransport> transport_;
    std::unique_ptr<ServerVoiceManager>           manager_;
    std::unique_ptr<VoiceForms>                   forms_;
    ll::event::ListenerPtr                        tickListener_;
    ll::event::ListenerPtr                        disconnectListener_;
    ll::event::ListenerPtr                        commandListener_;
};

} // namespace svc::server
