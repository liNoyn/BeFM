#include "client/hud/SettingsPanel.h"
#include "client/ClientVoiceManager.h"

#include <algorithm>
#include <windows.h>
#include "ll/api/service/TargetedBedrock.h"
#include "mc/deps/application/AppPlatform.h"

namespace svc::client::hud {

void SettingsPanel::refresh() {
    auto data = manager.directory();
    current = data.current;
    entries.clear();
    if (page == Page::GroupList) {
        for (auto const& group : data.groups) {
            auto n = std::count_if(data.players.begin(), data.players.end(),
                [&](auto const& p){ return p.groupId == group.id; });
            bool mine = current == group.id;
            std::string info = mine ? tr("参加中","Joined") : group.hasPassword ? tr("鍵付き","Locked") : tr("参加","Join");
            entries.push_back({group.id,group.name,info+"  "+std::to_string(n+mine)+(english ? (n+mine == 1 ? " player" : " players") : "人"),group.hasPassword});
        }
    } else {
        for (auto const& player : data.players) {
            auto ov = manager.speakerOverride(player.playerId);
            entries.push_back({player.playerId,player.name.empty() ? core::uuidToHex(player.playerId).substr(0,8) : player.name,
                ov.localMuted ? tr("ミュート","Mute") : std::to_string(int(ov.volume*100+.5f))+"%"});
        }
    }
    while (offset > 0 && offset >= int(entries.size())) offset -= pageSize;
    layout();
    if (!enabled(focus)) focus = Back;
}

void SettingsPanel::navigate(Page next) {
    endText();
    binding = None;
    page = next;
    notice.clear();
    drag = None;
    action = {};
    waitTicks = refreshTicks = 0;
    if (listing()) {
        focus = Back;
        refresh();
        if (enabled(Row0)) focus = Row0;
        else if (page == Page::GroupList) focus = NewGroup;
    } else {
        if (page == Page::Main) offset = 0;
        layout();
        focus = controls.front().id;
        if (page == Page::Main) focus = Mode;
    }
}

void SettingsPanel::tick() {
    if (page == Page::Main || page == Page::Advanced) return;
    if (!manager.hasServer()) return navigate(Page::Main);
    if (!waitTicks && ++refreshTicks < 5) return;
    refreshTicks = 0;
    if (waitTicks) {
        auto group = manager.directory().current;
        bool done = action.action == core::protocol::GroupActionKind::Leave ? group == core::kNullUuid :
            action.action == core::protocol::GroupActionKind::Join ? group == action.groupId :
            group != core::kNullUuid && group != current;
        if (done) {
            navigate(Page::GroupList);
            return;
        }
        if (!--waitTicks) notice = page == Page::Join ? tr("参加できません。パスワードを確認してください","Unable to join. Check the password.") :
                                                      tr("変更を確認できません。再試行してください","No response. Try again.");
    } else if (listing()) refresh();
}

void SettingsPanel::back() {
    if (page == Page::Main) return close();
    if (listing() || page == Page::Advanced) return navigate(Page::Main);
    navigate(page == Page::Mixer ? Page::PlayerList : Page::GroupList);
}

// Only handle input while a field has focus. Paste is explicit, including IME-composed names.
void SettingsPanel::edit(int vk) {
    auto& value = focus == NameField ? action.name : action.password;
    notice.clear();
    if (vk == VK_BACK) {
        if (!value.empty()) {
            size_t i = value.size()-1;
            while (i && (value[i]&0xc0)==0x80) --i;
            value.resize(i);
        }
        return;
    }
    if (vk == VK_DELETE) { value.clear(); return; }
    std::wstring input;
    if (ctrl && vk == 'V') {
        if (auto app = ll::service::getAppPlatform()) input = app->getClipboardText();
    } else if (!ctrl && vk >= VK_SPACE && vk < 256) {
        BYTE state[256]{};
        state[VK_SHIFT] = shift ? 0x80 : 0;
        state[VK_CAPITAL] = GetKeyState(VK_CAPITAL)&1;
        wchar_t out[8]{};
        int n = ToUnicode(vk,MapVirtualKeyW(vk,MAPVK_VK_TO_VSC),state,out,8,4);
        if (n > 0) input.assign(out,n);
    }
    if (input.empty()) return;
    if (input.size()>256 || input.find_first_of(L"\r\n\t") != std::wstring::npos) {
        notice = tr("1行で入力してください","Enter a single line");
        return;
    }
    char utf8[256];
    int bytes = WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,input.data(),int(input.size()),
                                    utf8,sizeof(utf8),nullptr,nullptr);
    if (!bytes || value.size()+bytes > sizeof(utf8)) {
        notice = tr("入力が長すぎます","Text is too long");
        return;
    }
    value.append(utf8,bytes);
}

void SettingsPanel::detailAction(Control id, int direction) {
    using core::protocol::GroupActionKind;
    if (id == Back) return back();
    if (page == Page::Advanced) {
        binding = None;
        notice.clear();
        if (id == TalkBind || id == QuietBind) {
            binding = id;
            notice = tr("英字か数字を押してください（Esc で中止）","Press a letter or number (Esc to cancel)");
            return;
        }
        if (id == Language) {
            language = nextUiLanguage(language,gameEnglish);
            english = language == "auto" ? gameEnglish : language == "en_US";
        }
        else if (id == Echo) echo = !echo;
        else if (id == AutoGain) automatic = !automatic;
        else {
            auto& list = id == MicDevice ? inputs : outputs;
            auto& selected = id == MicDevice ? input : output;
            auto it = std::find(list.begin(),list.end(),selected);
            if (list.empty()) notice = tr("デバイスが見つかりません","No devices found");
            if (it == list.end() && selected.empty() && !list.empty()) selected = list.front();
            else if (it != list.end() && ++it != list.end()) selected = *it;
            else selected.clear();
        }
        dirty = true;
        return;
    }
    if (waitTicks) return;
    if (id == Prev || id == Next) {
        offset += id == Prev ? -pageSize : pageSize;
        refresh();
        focus = enabled(Row0) ? Row0 : Back;
        return;
    }
    if (id >= Row0 && id <= Row4) {
        auto row = entries[offset + id - Row0];
        selectedName = row.name;
        if (page == Page::PlayerList) {
            auto ov = manager.speakerOverride(row.id);
            speaker = {row.id,ov.volume,ov.localMuted};
            navigate(Page::Mixer);
            return;
        }
        if (row.locked) navigate(Page::Join);
        action.action = GroupActionKind::Join;
        action.groupId = row.id;
        if (row.locked) return;
    } else if (id == NewGroup) {
        navigate(Page::Create);
        action.action = GroupActionKind::Create;
        return;
    } else if (id == Leave) {
        action = {};
        action.action = GroupActionKind::Leave;
    } else if (id == Submit) {
        if (page == Page::Join && action.password.empty()) return;
    } else {
        switch (id) {
        case Level: adjust(Level,(speaker.volume + direction*.05f)/2); break;
        case LocalMute: speaker.localMuted = !speaker.localMuted; break;
        case Reset: speaker.volume = 1.f; speaker.localMuted = false; break;
        case Save: manager.saveSpeaker(speaker); navigate(Page::PlayerList); break;
        case Kind: action.type = core::GroupType((int(action.type)+3+direction)%3); break;
        case Ime:
            if (composing) { endText(); focus = NameField; }
            else beginText();
            break;
        case NameField: if (keyboard) focus = PasswordField; break;
        case PasswordField: if (keyboard && enabled(Submit)) activate(Submit); break;
        default: break;
        }
        return;
    }
    manager.groupAction(action);
    action.password.clear();
    waitTicks = 60;
    notice = tr("サーバーに確認中...","Waiting for server...");
}

} // namespace svc::client::hud
