#include "server/VoiceForms.h"

#include <algorithm>
#include <string>
#include <vector>

#include "ll/api/form/CustomForm.h"
#include "ll/api/form/SimpleForm.h"
#include "mc/world/actor/player/Player.h"
#include "server/ServerVoiceManager.h"
#include "shared/UuidUtils.h"

namespace svc::server {

namespace {

std::string groupTypeLabel(core::GroupType type) {
    switch (type) {
    case core::GroupType::Normal:
        return "通常";
    case core::GroupType::Open:
        return "公開";
    case core::GroupType::Isolated:
        return "専用";
    }
    return "通常";
}

bool getBoolFromResult(ll::form::CustomFormResult const& res, std::string const& key, bool fallback) {
    if (!res) return fallback;
    auto it = res->find(key);
    if (it == res->end()) return fallback;
    if (auto const* u = std::get_if<uint64>(&it->second)) return *u != 0;
    if (auto const* d = std::get_if<double>(&it->second)) return *d != 0.0;
    return fallback;
}

double getDoubleFromResult(ll::form::CustomFormResult const& res, std::string const& key, double fallback) {
    if (!res) return fallback;
    auto it = res->find(key);
    if (it == res->end()) return fallback;
    if (auto const* d = std::get_if<double>(&it->second)) return *d;
    if (auto const* u = std::get_if<uint64>(&it->second)) return static_cast<double>(*u);
    return fallback;
}

std::string getStringFromResult(ll::form::CustomFormResult const& res, std::string const& key, std::string const& fallback = {}) {
    if (!res) return fallback;
    auto it = res->find(key);
    if (it == res->end()) return fallback;
    if (auto const* s = std::get_if<std::string>(&it->second)) return *s;
    return fallback;
}

} // namespace

void VoiceForms::showMenu(Player& player, core::protocol::UiMenuKind menu) {
    switch (menu) {
    case core::protocol::UiMenuKind::Settings:
        showSettingsForm(player);
        break;
    case core::protocol::UiMenuKind::Groups:
        showGroupsMenu(player);
        break;
    case core::protocol::UiMenuKind::PlayerVolumes:
        showPlayerVolumesMenu(player);
        break;
    case core::protocol::UiMenuKind::Main:
    default:
        showMainMenu(player);
        break;
    }
}

void VoiceForms::showMainMenu(Player& player) {
    if (manager_.openSettingsPanel(shared::playerIdFromMceUuid(player.getUuid()))) return;
    auto const id   = shared::playerIdFromMceUuid(player.getUuid());
    auto const snap = manager_.getSession(id);

    auto const& cfg = manager_.config();
    std::string modeLabel =
        (cfg.transportMode == "relay")
            ? "External Relay"
            : ((cfg.transportMode == "udp") ? "Direct UDP (AES-128-GCM)" : "RakNet (" + std::to_string(cfg.opusBitrateBps / 1000) + " kbps" + (cfg.enableDtx ? " DTX" : "") + ")");

    std::string status = snap ? ("Client detected  |  Transport: " + modeLabel)
                              : "Status: Voice mod not detected on client";
    if (snap) {
        if (snap->settings.micTestEnabled) status += "\nMic test active (local only)";
        if (snap->forceMuted) status += "\n[OP Muted]";
        else if (snap->state.muted) status += "\nMicrophone: Muted";
        if (snap->state.disabled) status += "  |  Voice Chat: Disabled";
        if (!snap->groupName.empty()) status += "\nGroup: " + snap->groupName;
    }

    ll::form::SimpleForm form("BeFM", status);
    form.appendButton("Voice Settings", "textures/ui/settings_glyph_color_2x", "path", [this](Player& p) {
        showSettingsForm(p);
    });
    if (cfg.groupsEnabled) {
        form.appendButton("Voice Groups", "textures/ui/FriendsIcon", "path", [this](Player& p) { showGroupsMenu(p); });
    }
    form.appendButton("個別音量", "textures/ui/sound_glyph_color_2x", "path", [this](Player& p) {
        showPlayerVolumesMenu(p);
    });
    form.appendButton(snap && snap->settings.micTestEnabled ? "Stop Mic Test" : "Start Local Mic Test", "textures/ui/mute_off", "path", [this](Player& p) {
        auto const pid = shared::playerIdFromMceUuid(p.getUuid());
        auto const cur = manager_.getSession(pid);
        if (!cur) return;
        auto next           = cur->settings;
        next.micTestEnabled = !next.micTestEnabled;
        manager_.applyClientSettingsFromServer(pid, next);
    });
    form.sendTo(player);
}

void VoiceForms::showSettingsForm(Player& player) {
    if (manager_.openSettingsPanel(shared::playerIdFromMceUuid(player.getUuid()))) return;
    auto const id   = shared::playerIdFromMceUuid(player.getUuid());
    auto const snap = manager_.getSession(id);
    auto const cur  = snap ? snap->settings : core::protocol::ClientSettingsSyncMessage{};

    ll::form::CustomForm form("BeFM - Settings");
    form.setSubmitButton("Save voice settings");
    form.appendHeader("Microphone");
    form.appendDropdown("inputMode", "Activation Mode", {"Push-to-Talk (PTT)", "Voice Activation (VAD)"}, cur.useVad ? 1 : 0);
    form.appendSlider("vadDb", "VAD Threshold (dB)", -80.0, 0.0, 1.0, static_cast<double>(cur.vadThresholdDb));
    form.appendToggle("denoiser", "Noise Suppression (Spectral Denoiser)", cur.noiseSuppression);
    form.appendSlider("micGain", "Microphone Amplification (percent)", 0.0, 300.0, 5.0, static_cast<double>(cur.micGain * 100.0f));
    form.appendToggle("micTest", "Test microphone locally", cur.micTestEnabled,
                      "While testing, your voice is only played back to you. Turn this off to talk.");
    form.appendDivider();
    form.appendHeader("Playback and HUD");
    form.appendSlider("outVol", "Master Output 音量（%）", 0.0, 200.0, 5.0, static_cast<double>(cur.outputVolume * 100.0f));
    form.appendToggle("hrtf", "3D Spatial Audio HRTF (OpenAL Soft)", cur.hrtfEnabled);
    form.appendToggle("hud", "Show In-Game Voice HUD", cur.hudEnabled);
    form.appendToggle("deafen", "Disable voice input and output", cur.deafened);

    form.sendTo(player, [this](Player& p, ll::form::CustomFormResult const& res, ll::form::FormCancelReason) {
        if (!res) return;
        auto const pid = shared::playerIdFromMceUuid(p.getUuid());

        core::protocol::ClientSettingsSyncMessage next;
        std::string const mode = getStringFromResult(res, "inputMode");
        next.useVad            = (mode == "Voice Activation (VAD)") || (getDoubleFromResult(res, "inputMode", 0.0) >= 0.5);
        next.vadThresholdDb    = static_cast<float>(std::clamp(getDoubleFromResult(res, "vadDb", -50.0), -80.0, 0.0));
        next.noiseSuppression  = getBoolFromResult(res, "denoiser", true);
        next.micGain           = static_cast<float>(std::clamp(getDoubleFromResult(res, "micGain", 100.0), 0.0, 300.0) / 100.0);
        next.outputVolume      = static_cast<float>(std::clamp(getDoubleFromResult(res, "outVol", 100.0), 0.0, 200.0) / 100.0);
        next.hrtfEnabled       = getBoolFromResult(res, "hrtf", true);
        next.hudEnabled        = getBoolFromResult(res, "hud", true);
        next.deafened          = getBoolFromResult(res, "deafen", false);
        next.micTestEnabled    = getBoolFromResult(res, "micTest", false);

        manager_.applyClientSettingsFromServer(pid, next);
    });
}

void VoiceForms::showGroupsMenu(Player& player) {
    if (manager_.openSettingsPanel(shared::playerIdFromMceUuid(player.getUuid()), core::protocol::UiMenuKind::Groups)) return;
    auto const id     = shared::playerIdFromMceUuid(player.getUuid());
    auto const snap   = manager_.getSession(id);
    auto const groups = manager_.getAllGroups();

    std::string content = "参加するグループを選択してください。";
    if (snap && !snap->groupName.empty()) {
        content = "参加中のグループ　" + snap->groupName + "\n" + content;
    }

    ll::form::SimpleForm form("BeFM  /  グループ", content);
    form.appendButton("グループを作成", "textures/ui/color_plus", "path", [this](Player& p) {
        showCreateGroupForm(p);
    });

    if (snap && snap->state.groupId != core::kNullUuid) {
        form.appendButton("グループから退出", "textures/ui/cancel", "path", [this](Player& p) {
            manager_.leaveGroupForPlayer(shared::playerIdFromMceUuid(p.getUuid()));
        });
    }

    for (auto const& grp : groups) {
        auto const  members = manager_.getGroupMemberCount(grp.id);
        std::string label   = grp.name + " [" + groupTypeLabel(grp.type) + "] (" + std::to_string(members) + ")";
        if (grp.hasPassword) label += " [鍵付き]";

        std::string const iconPath = grp.hasPassword ? "textures/ui/icon_lock" : "textures/ui/FriendsIcon";
        form.appendButton(label, iconPath, "path", [this, grp](Player& p) {
            if (grp.hasPassword) {
                showJoinGroupPasswordForm(p, grp);
            } else {
                manager_.joinGroupForPlayer(shared::playerIdFromMceUuid(p.getUuid()), grp.id, "");
            }
        });
    }

    form.sendTo(player);
}

void VoiceForms::showCreateGroupForm(Player& player) {
    ll::form::CustomForm form("BeFM  /  グループ作成");
    form.appendInput("name", "グループ名", "例　採掘チーム", "");
    form.appendDropdown(
        "type",
        "通話モード",
        {"通常（周囲の声も聞こえる）", "公開（周囲にも声が届く）", "専用（グループ内のみ）"},
        0
    );
    form.appendInput("password", "パスワード（任意）", "空欄なら誰でも参加可能", "");

    form.sendTo(player, [this](Player& p, ll::form::CustomFormResult const& res, ll::form::FormCancelReason) {
        if (!res) return;
        std::string name     = getStringFromResult(res, "name", "Group");
        std::string password = getStringFromResult(res, "password", "");
        std::string typeStr  = getStringFromResult(res, "type", "");

        core::GroupType type = core::GroupType::Normal;
        if (typeStr.find("公開") != std::string::npos) {
            type = core::GroupType::Open;
        } else if (typeStr.find("専用") != std::string::npos) {
            type = core::GroupType::Isolated;
        } else {
            int const idx = static_cast<int>(getDoubleFromResult(res, "type", 0.0));
            if (idx == 1) type = core::GroupType::Open;
            else if (idx == 2) type = core::GroupType::Isolated;
        }

        manager_.createGroupForPlayer(shared::playerIdFromMceUuid(p.getUuid()), name, type, password);
    });
}

void VoiceForms::showJoinGroupPasswordForm(Player& player, core::GroupInfo const& group) {
    ll::form::CustomForm form("グループ参加  /  " + group.name);
    form.appendInput("password", "グループのパスワード", "パスワード", "");

    form.sendTo(player, [this, group](Player& p, ll::form::CustomFormResult const& res, ll::form::FormCancelReason) {
        if (!res) return;
        std::string const pw = getStringFromResult(res, "password", "");
        manager_.joinGroupForPlayer(shared::playerIdFromMceUuid(p.getUuid()), group.id, pw);
    });
}

void VoiceForms::showPlayerVolumesMenu(Player& player) {
    if (manager_.openSettingsPanel(shared::playerIdFromMceUuid(player.getUuid()), core::protocol::UiMenuKind::PlayerVolumes)) return;
    auto const selfId   = shared::playerIdFromMceUuid(player.getUuid());
    auto const sessions = manager_.getAllSessions();

    ll::form::SimpleForm form("個別音量", "音量を調整したいプレイヤーを選んでください。");
    int                  added = 0;
    for (auto const& s : sessions) {
        if (s.state.playerId == selfId) continue;
        std::string const name = s.state.name.empty() ? core::uuidToHex(s.state.playerId).substr(0, 8) : s.state.name;
        auto const        tid  = s.state.playerId;
        form.appendButton(name, [this, tid, name](Player& p) { showSinglePlayerVolumeForm(p, tid, name); });
        ++added;
    }
    if (added == 0) {
        form.setContent("ほかに通話中のプレイヤーはいません。");
    }
    form.sendTo(player);
}

void VoiceForms::showSinglePlayerVolumeForm(
    Player&               player,
    core::PlayerId const& targetId,
    std::string const&    targetName
) {
    ll::form::CustomForm form("個別音量  /  " + targetName);
    auto const current = manager_.getPlayerVolumeOverride(shared::playerIdFromMceUuid(player.getUuid()), targetId);
    form.appendSlider("vol", "音量（%）", 0.0, 200.0, 5.0, std::round(current.volume * 100.0));
    form.appendToggle("mute", "このプレイヤーの声をミュート", current.localMuted);

    form.sendTo(player, [this, targetId](Player& p, ll::form::CustomFormResult const& res, ll::form::FormCancelReason) {
        if (!res) return;
        float const vol  = static_cast<float>(std::clamp(getDoubleFromResult(res, "vol", 100.0), 0.0, 200.0) / 100.0);
        bool const  mute = getBoolFromResult(res, "mute", false);
        manager_.sendPlayerVolumeOverride(shared::playerIdFromMceUuid(p.getUuid()), targetId, vol, mute);
    });
}

} // namespace svc::server
