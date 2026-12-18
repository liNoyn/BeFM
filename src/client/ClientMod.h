#pragma once

#include <memory>
#include "core/protocol/Messages.h"

#include "ll/api/event/ListenerBase.h"
#include "ll/api/mod/NativeMod.h"

namespace svc::shared {
class HybridVoiceTransport;
}

namespace svc::client {

class ClientVoiceManager;

namespace hud {
class VoiceHud;
class SettingsPanel;
}

class ClientMod {
public:
    static ClientMod& getInstance();

    ClientMod();
    ~ClientMod();

    [[nodiscard]] ll::mod::NativeMod& getSelf() const { return self_; }

    bool load();
    bool enable();
    bool disable();
    bool unload();

private:
    ll::mod::NativeMod&                           self_;
    bool rejoining_ = false;
    core::protocol::UiMenuKind pendingMenu_{};
    int panelRequestTicks_ = 0;
    std::unique_ptr<shared::HybridVoiceTransport> transport_;
    std::unique_ptr<ClientVoiceManager>           manager_;
    std::unique_ptr<hud::SettingsPanel>           panel_;
    ll::event::ListenerPtr                        mouseListener_;
    std::unique_ptr<hud::VoiceHud>                hud_;
    ll::event::ListenerPtr                        joinListener_;
    ll::event::ListenerPtr                        exitListener_;
    ll::event::ListenerPtr                        tickListener_;
    ll::event::ListenerPtr                        keyListener_;
    ll::event::ListenerPtr                        uiRenderListener_;
};

} // namespace svc::client
