#include "server/ServerMod.h"

#include <filesystem>
#include <fstream>
#include <optional>
#include <nlohmann/json.hpp>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/command/ServerCommandRegisterEvent.h"
#include "ll/api/event/player/PlayerDisconnectEvent.h"
#include "ll/api/event/world/ServerLevelTickEvent.h"
#include "ll/api/mod/RegisterHelper.h"
#include "ll/api/service/Bedrock.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"
#include "server/ServerVoiceManager.h"
#include "server/VoiceCommands.h"
#include "server/VoiceForms.h"
#include "shared/UuidUtils.h"
#include "shared/transport/HybridVoiceTransport.h"

namespace svc::server {

namespace {
std::optional<ServerConfig> loadOrCreateConfig(std::filesystem::path const& configDir) {
    ServerConfig cfg;
    auto const   path = configDir / "server_config.json";
    try {
        std::filesystem::create_directories(configDir);
        if (std::filesystem::exists(path)) {
            std::ifstream ifs(path);
            auto          j      = nlohmann::json::parse(ifs);
            cfg.maxVoiceDistance  = j.value("maxVoiceDistance", cfg.maxVoiceDistance);
            cfg.whisperDistance   = j.value("whisperDistance", cfg.whisperDistance);
            cfg.groupsEnabled     = j.value("groupsEnabled", cfg.groupsEnabled);
            cfg.maxPacketsPerSec  = j.value("maxPacketsPerSec", cfg.maxPacketsPerSec);
            cfg.opusBitrateBps    = j.value("opusBitrateBps", cfg.opusBitrateBps);
            cfg.enableDtx         = j.value("enableDtx", cfg.enableDtx);
            cfg.transportMode     = j.value("transportMode", cfg.transportMode);
            int const port = j.value("udpPort", static_cast<int>(cfg.udpPort));
            if (port < 0 || port > 65535 || (cfg.transportMode == "relay" && port == 0)) return std::nullopt;
            cfg.udpPort = static_cast<uint16_t>(port);
            cfg.udpPublicHost     = j.value("udpPublicHost", cfg.udpPublicHost);
            cfg.relayMasterSecret = j.value("relayMasterSecret", cfg.relayMasterSecret);
        } else {
            nlohmann::json j = {
                {"maxVoiceDistance", cfg.maxVoiceDistance},
                {"whisperDistance", cfg.whisperDistance},
                {"groupsEnabled", cfg.groupsEnabled},
                {"maxPacketsPerSec", cfg.maxPacketsPerSec},
                {"opusBitrateBps", cfg.opusBitrateBps},
                {"enableDtx", cfg.enableDtx},
                {"transportMode", cfg.transportMode},
                {"udpPort", cfg.udpPort},
                {"udpPublicHost", cfg.udpPublicHost},
                {"relayMasterSecret", cfg.relayMasterSecret},
            };
            std::ofstream ofs(path);
            ofs << j.dump(2);
            if (!ofs) return std::nullopt;
        }
    } catch (...) {
        return std::nullopt;
    }
    if (cfg.transportMode != "raknet" && cfg.transportMode != "udp" && cfg.transportMode != "relay")
        return std::nullopt;
    if (cfg.transportMode == "relay" && (cfg.relayMasterSecret.size() < 32 || cfg.relayMasterSecret.find_first_not_of(" \t\r\n") == std::string::npos))
        return std::nullopt;
    return cfg;
}
} // namespace

ServerMod::ServerMod() : self_(*ll::mod::NativeMod::current()) {}
ServerMod::~ServerMod() = default;

ServerMod& ServerMod::getInstance() {
    static ServerMod instance;
    return instance;
}

bool ServerMod::load() {
    self_.getLogger().info("BeFM (Server) loading...");
    return true;
}

bool ServerMod::enable() {
    auto const loaded = loadOrCreateConfig(self_.getConfigDir());
    if (!loaded) {
        self_.getLogger().error("Invalid or unreadable server_config.json. Check transportMode and udpPort.");
        return false;
    }
    auto const& cfg = *loaded;

    transport_ = std::make_unique<shared::HybridVoiceTransport>(
        shared::TransportMode::Server,
        [](core::PlayerId const& id) -> Player* {
            auto level = ll::service::getLevel();
            if (!level) return nullptr;
            return level->getPlayer(shared::mceUuidFromPlayerId(id));
        }
    );

    if (cfg.transportMode == "relay") {
        self_.getLogger().info(
            "External Relay mode enabled ({}:{}). Player voice streams use the relay.",
            cfg.udpPublicHost.empty() ? "127.0.0.1" : cfg.udpPublicHost,
            cfg.udpPort
        );
    } else if (cfg.transportMode == "udp") {
        if (transport_->enableUdpServer(cfg.udpPort)) {
            self_.getLogger().info("Standalone AES-128-GCM UDP voice server listening on port {}.", transport_->udpBoundPort());
        } else {
            self_.getLogger().warn("Failed to bind UDP port {}; falling back to RakNet custom packet transport.", cfg.udpPort);
        }
    }

    manager_ = std::make_unique<ServerVoiceManager>(*transport_, cfg);
    forms_   = std::make_unique<VoiceForms>(*manager_);

    manager_->setNameResolver([](core::PlayerId const& id) -> std::string {
        auto level = ll::service::getLevel();
        if (!level) return core::uuidToHex(id).substr(0, 8);
        if (auto* p = level->getPlayer(shared::mceUuidFromPlayerId(id))) {
            return p->getRealName();
        }
        return core::uuidToHex(id).substr(0, 8);
    });

    manager_->setUiRequestCallback([this](core::PlayerId const& playerId, core::protocol::UiMenuKind menu) {
        if (!forms_) return;
        auto level = ll::service::getLevel();
        if (!level) return;
        if (auto* p = level->getPlayer(shared::mceUuidFromPlayerId(playerId))) {
            forms_->showMenu(*p, menu);
        }
    });

    manager_->setUdpSecretIssuer([this](core::PlayerId const& peerId) -> std::optional<std::array<uint8_t, 16>> {
        if (!transport_ || !transport_->isUdpEnabled()) return std::nullopt;
        return transport_->issueUdpSecretForPeer(peerId);
    });

    setActiveServerVoiceManager(manager_.get());

    transport_->setMessageHandler([this](core::PlayerId const& peerId, core::protocol::VoiceMessage const& msg) {
        if (manager_) manager_->onMessage(peerId, msg);
    });

    auto& bus = ll::event::EventBus::getInstance();

    if (ll::service::getCommandRegistry()) {
        registerVoiceCommands(*manager_, *forms_);
    } else {
        commandListener_ = bus.emplaceListener<ll::event::command::ServerCommandRegisterEvent>(
            [this](ll::event::command::ServerCommandRegisterEvent&) {
                if (manager_ && forms_) registerVoiceCommands(*manager_, *forms_);
            }
        );
    }

    tickListener_ = bus.emplaceListener<ll::event::ServerLevelTickEvent>([this](ll::event::ServerLevelTickEvent& ev) {
        if (!manager_) return;
        std::vector<core::routing::PlayerSnapshot> snaps;
        ev.level().forEachPlayer([&snaps](Player& player) {
            auto const                    pos = player.getHeadPos();
            core::routing::PlayerSnapshot s;
            s.id          = shared::playerIdFromMceUuid(player.getUuid());
            s.dimensionId = static_cast<int32_t>(static_cast<int>(player.getDimensionId()));
            s.headPos     = {pos.x, pos.y, pos.z};
            snaps.push_back(s);
            return true;
        });
        manager_->updatePlayerSnapshots(std::move(snaps));
        transport_->flushGameThread();
    });

    disconnectListener_ =
        bus.emplaceListener<ll::event::PlayerDisconnectEvent>([this](ll::event::PlayerDisconnectEvent& ev) {
            auto const id = shared::playerIdFromMceUuid(ev.self().getUuid());
            if (manager_) manager_->onPlayerDisconnected(id);
            if (transport_) transport_->forgetPlayer(id);
        });

    if (!tickListener_ || !disconnectListener_ || (!commandListener_ && !ll::service::getCommandRegistry())) {
        self_.getLogger().error("Server event registration failed. Check LeviLamina version and clang-cl build.");
        disable();
        return false;
    }
    self_.getLogger().info(
        "BeFM (Server) enabled (transport={}, maxVoiceDistance={}, whisperDistance={}).",
        cfg.transportMode,
        cfg.maxVoiceDistance,
        cfg.whisperDistance
    );
    return true;
}

bool ServerMod::disable() {
    setActiveServerVoiceManager(nullptr);

    auto& bus = ll::event::EventBus::getInstance();
    if (commandListener_) {
        bus.removeListener(commandListener_);
        commandListener_.reset();
    }
    if (tickListener_) {
        bus.removeListener(tickListener_);
        tickListener_.reset();
    }
    if (disconnectListener_) {
        bus.removeListener(disconnectListener_);
        disconnectListener_.reset();
    }
    if (transport_) {
        transport_->clearMessageHandler();
        transport_->stopUdp();
        transport_->clearPlayers();
    }
    forms_.reset();
    manager_.reset();
    transport_.reset();
    return true;
}

bool ServerMod::unload() { return true; }

} // namespace svc::server

LL_REGISTER_MOD(svc::server::ServerMod, svc::server::ServerMod::getInstance());
