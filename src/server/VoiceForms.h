#pragma once

#include "core/Types.h"
#include "core/protocol/Messages.h"

class Player;

namespace svc::server {

class ServerVoiceManager;

class VoiceForms {
public:
    explicit VoiceForms(ServerVoiceManager& manager) : manager_(manager) {}

    void showMenu(Player& player, core::protocol::UiMenuKind menu);
    void showMainMenu(Player& player);
    void showSettingsForm(Player& player);
    void showGroupsMenu(Player& player);
    void showCreateGroupForm(Player& player);
    void showJoinGroupPasswordForm(Player& player, core::GroupInfo const& group);
    void showPlayerVolumesMenu(Player& player);
    void showSinglePlayerVolumeForm(Player& player, core::PlayerId const& targetId, std::string const& targetName);

private:
    ServerVoiceManager& manager_;
};

} // namespace svc::server
