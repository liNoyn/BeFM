#include "client/ClientMod.h"

#include "client/ClientVoiceManager.h"
#include "client/hud/VoiceHud.h"
#include "client/hud/SettingsPanel.h"
#include "ll/api/event/input/MouseInputEvent.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/event/render/UIRenderEvent.h"
#include "ll/api/event/world/ClientLevelTickEvent.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "shared/UuidUtils.h"
#include "shared/transport/HybridVoiceTransport.h"

namespace svc::client {

ClientMod::ClientMod() : self_(*ll::mod::NativeMod::current()) {}
ClientMod::~ClientMod() = default;

ClientMod& ClientMod::getInstance() {
    static ClientMod instance;
    return instance;
}

bool ClientMod::load() {
    self_.getLogger().info("BeFM (Client) loading...");
    return true;
}

bool ClientMod::enable() {
    auto const configDir = self_.getConfigDir();
    auto const cfg       = ClientVoiceManager::loadConfig(configDir);

    transport_ = std::make_unique<shared::HybridVoiceTransport>(shared::TransportMode::Client);
    manager_   = std::make_unique<ClientVoiceManager>(*transport_, cfg, std::filesystem::absolute(configDir / "client_config.json"));
    hud_       = std::make_unique<hud::VoiceHud>();
    panel_     = std::make_unique<hud::SettingsPanel>(*manager_);
    hud_->setIconDirectory(self_.getModDir() / "icons");

    manager_->setConfigSaveCallback([configDir](ClientConfig const& updated) {
        ClientVoiceManager::saveConfig(configDir, updated);
    });

    manager_->setUdpConnectCallback(
        [this](core::protocol::UdpAuthInfoMessage const& info, core::PlayerId const& localId) {
            if (!transport_) return;
            std::string const host = info.serverHost.empty() ? "127.0.0.1" : info.serverHost;
            if (transport_->connectUdpClient(host, info.udpPort, localId, info.secret)) {
                self_.getLogger().info("Connecting encrypted UDP voice channel to {}:{}", host, info.udpPort);
            } else {
                self_.getLogger().warn("UDP voice channel init failed. {}", info.isRelay
                    ? "Relay audio offline, retrying." : "Using RakNet audio.");
            }
        }
    );

    transport_->setMessageHandler([this](core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
        if (manager_) manager_->onMessage(peerId, msg);
    });

    auto& bus = ll::event::EventBus::getInstance();

    joinListener_ =
        bus.emplaceListener<ll::event::client::ClientJoinLevelEvent>([this](ll::event::client::ClientJoinLevelEvent& ev) {
            if (manager_) {
                if (rejoining_) transport_->refreshClientHandler();
                rejoining_ = true;
                manager_->onJoinLevel(shared::playerIdFromMceUuid(ev.player().getUuid()));
            }
        });

    exitListener_ =
        bus.emplaceListener<ll::event::client::ClientExitLevelEvent>([this](ll::event::client::ClientExitLevelEvent&) {
            panelRequestTicks_ = 0;
            if (panel_) panel_->close(false, false);
            if (manager_) manager_->onExitLevel();
            if (transport_) transport_->stopUdp();
            if (hud_) hud_->resetTextures();
        });

    tickListener_ = bus.emplaceListener<ll::event::ClientLevelTickEvent>([this](ll::event::ClientLevelTickEvent&) {
        if (!manager_) return;
        transport_->flushGameThread();
        auto ci = ll::service::getClientInstance();
        // A menu can swallow key-up while a talk key is still held.
        if (!ci || (panel_ && panel_->isOpen()) || !ci->isInWorldAndNotShowingAnyMenuScreens())
            manager_->releaseTalkKeys();
        manager_->onTick();
        if (!ci) return;
        auto* lp = ci->getLocalPlayer();
        if (!lp) return;
        if (panel_ && panel_->isOpen()) {
            auto top = ci->getTopScreenName();
            if (!top.empty() && top != "hud_screen") panel_->close(false, false);
            else panel_->tick();
        }
        // A local server can answer /voice before the chat screen finishes closing.
        if (auto menu = manager_->consumePanelRequest()) {
            pendingMenu_ = *menu;
            panelRequestTicks_ = 30;
        }
        if (panel_ && panelRequestTicks_ > 0) {
            --panelRequestTicks_;
            if (ci->isInWorldAndNotShowingAnyMenuScreens() && ci->getTopScreenName() == "hud_screen") {
                panelRequestTicks_ = 0;
                panel_->open(pendingMenu_);
            }
        }
        auto const pos = lp->getHeadPos();
        auto const rot = lp->getRotation();
        auto const dim = static_cast<int32_t>(static_cast<int>(lp->getDimensionId()));
        manager_->updateListenerPose({{pos.x, pos.y, pos.z}, rot.x, rot.y}, dim);
    });

    keyListener_ = bus.emplaceListener<ll::event::KeyInputEvent>([this](ll::event::KeyInputEvent& ev) {
        if (panel_ && panel_->isOpen()) {
            panel_->key(ev.keyCode(), ev.isDown());
            if (ev.isDown()) {
                ev.cancel();
                return;
            }
        }
        // Always accept key-up so opening chat while holding PTT cannot latch the mic.
        if (ev.isDown()) {
            auto ci = ll::service::getClientInstance();
            if (!ci || !ci->isInWorldAndNotShowingAnyMenuScreens()) return;
        }
        if (manager_ && manager_->onKeyInput(ev.keyCode(), ev.isDown())) ev.cancel();
    });

    mouseListener_ = bus.emplaceListener<ll::event::MouseInputEvent>([this](ll::event::MouseInputEvent& ev) {
        if (panel_ && panel_->isOpen()) {
            panel_->mouse(ev);
            ev.cancel();
        }
    });

    uiRenderListener_ =
        bus.emplaceListener<ll::event::render::AfterUIRenderEvent>([this](ll::event::render::AfterUIRenderEvent& ev) {
            if (!manager_ || !hud_ || ev.screenView().getScreenName() != "hud_screen") return;
            if (panel_ && panel_->isOpen()) return panel_->render(ev);
            hud_->render(ev, manager_->buildHudState());
        });

    if (!joinListener_ || !exitListener_ || !tickListener_ || !keyListener_ || !mouseListener_ || !uiRenderListener_) {
        self_.getLogger().error("Client event registration failed. Check LeviLamina version and clang-cl build.");
        disable();
        return false;
    }
    self_.getLogger().info(
        "BeFM (Client) enabled (PTT=0x{:X}, Mute=0x{:X}, Deafen=0x{:X}, Settings=0x{:X}, Groups=0x{:X}).",
        cfg.pttKey,
        cfg.muteKey,
        cfg.deafenKey,
        cfg.settingsKey,
        cfg.groupsKey
    );
    return true;
}

bool ClientMod::disable() {
    auto& bus = ll::event::EventBus::getInstance();
    panel_.reset();
    if (mouseListener_) {
        bus.removeListener(mouseListener_);
        mouseListener_.reset();
    }
    if (uiRenderListener_) {
        bus.removeListener(uiRenderListener_);
        uiRenderListener_.reset();
    }
    if (joinListener_) {
        bus.removeListener(joinListener_);
        joinListener_.reset();
    }
    if (exitListener_) {
        bus.removeListener(exitListener_);
        exitListener_.reset();
    }
    if (tickListener_) {
        bus.removeListener(tickListener_);
        tickListener_.reset();
    }
    if (keyListener_) {
        bus.removeListener(keyListener_);
        keyListener_.reset();
    }
    if (transport_) {
        transport_->clearMessageHandler();
        if (manager_) manager_->onExitLevel();
        transport_->stopUdp();
    }
    hud_.reset();
    manager_.reset();
    transport_.reset();
    return true;
}

bool ClientMod::unload() { return true; }

} // namespace svc::client

LL_REGISTER_MOD(svc::client::ClientMod, svc::client::ClientMod::getInstance());
