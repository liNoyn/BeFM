#include "server/VoiceCommands.h"

#include <string>

#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "mc/server/commands/CommandOrigin.h"
#include "mc/server/commands/CommandOutput.h"
#include "mc/server/commands/CommandPermissionLevel.h"
#include "mc/server/commands/CommandSelector.h"
#include "mc/world/actor/player/Player.h"
#include "server/ServerVoiceManager.h"
#include "server/VoiceForms.h"
#include "shared/UuidUtils.h"

namespace svc::server {

struct TargetPlayerParam {
    CommandSelector<Player> target;
};

namespace {

Player* getPlayerFromOrigin(CommandOrigin const& origin) {
    auto* ent = origin.getEntity();
    if (!ent || !ent->isPlayer()) return nullptr;
    return static_cast<Player*>(ent);
}

} // namespace

void registerVoiceCommands(ServerVoiceManager& manager, VoiceForms& forms) {
    auto& registrar = ll::command::CommandRegistrar::getServerInstance();
    auto& cmd       = registrar.getOrCreateCommand(
        "voice",
        "BeFM menu and management",
        CommandPermissionLevel::Any
    );
    cmd.alias("vc");

    // /voice -> open main menu
    cmd.overload().execute([&forms](CommandOrigin const& origin, CommandOutput& output) {
        auto* player = getPlayerFromOrigin(origin);
        if (!player) {
            output.error("This command must be run by a player.");
            return;
        }
        forms.showMainMenu(*player);
        output.success("BeFM 設定");
    });

    // /voice settings
    cmd.overload().text("settings").execute([&forms](CommandOrigin const& origin, CommandOutput& output) {
        auto* player = getPlayerFromOrigin(origin);
        if (!player) {
            output.error("This command must be run by a player.");
            return;
        }
        forms.showSettingsForm(*player);
        output.success("BeFM 設定");
    });

    // /voice groups
    cmd.overload().text("groups").execute([&forms](CommandOrigin const& origin, CommandOutput& output) {
        auto* player = getPlayerFromOrigin(origin);
        if (!player) {
            output.error("This command must be run by a player.");
            return;
        }
        forms.showGroupsMenu(*player);
        output.success("BeFM グループ");
    });

    // /voice status
    cmd.overload().text("status").execute([&manager](CommandOrigin const&, CommandOutput& output) {
        auto const sessions = manager.getAllSessions();
        auto const groups   = manager.getAllGroups();
        output.success(
            "BeFM | Transport: {} | Connected players: {} | Active groups: {}",
            manager.config().transportMode,
            sessions.size(),
            groups.size()
        );
    });

    // /voice mute <player> (OP only)
    cmd.overload<TargetPlayerParam>().text("mute").required("target").execute(
        [&manager](CommandOrigin const& origin, CommandOutput& output, TargetPlayerParam const& param) {
            if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors) {
                output.error("Operator permission is required to mute players.");
                return;
            }
            auto results = param.target.results(origin);
            if (results.empty()) {
                output.error("No matching player found.");
                return;
            }
            int count = 0;
            for (auto* p : results) {
                if (!p) continue;
                manager.setForceMuted(shared::playerIdFromMceUuid(p->getUuid()), true);
                ++count;
            }
            output.success("Force-muted {} player(s) in voice chat.", count);
        }
    );

    // /voice unmute <player> (OP only)
    cmd.overload<TargetPlayerParam>().text("unmute").required("target").execute(
        [&manager](CommandOrigin const& origin, CommandOutput& output, TargetPlayerParam const& param) {
            if (origin.getPermissionsLevel() < CommandPermissionLevel::GameDirectors) {
                output.error("Operator permission is required to unmute players.");
                return;
            }
            auto results = param.target.results(origin);
            if (results.empty()) {
                output.error("No matching player found.");
                return;
            }
            int count = 0;
            for (auto* p : results) {
                if (!p) continue;
                manager.setForceMuted(shared::playerIdFromMceUuid(p->getUuid()), false);
                ++count;
            }
            output.success("Unmuted {} player(s) in voice chat.", count);
        }
    );
}

} // namespace svc::server
