#pragma once

#include "core/protocol/Messages.h"
#include "client/hud/UiLanguage.h"
#include <vector>

namespace ll::event::inline render { class AfterUIRenderEvent; }
namespace ll::event::inline input { class MouseInputEvent; }
namespace svc::client {
class ClientVoiceManager;

namespace hud {
class SettingsPanel {
    enum Control { Gain, Volume, Mode, Threshold, Noise, Hrtf, Hud, Deafen, Test,
                   Groups, Players, Cancel, Save, Back, Prev, Next, NewGroup, Leave,
                   NameField, PasswordField, Ime, Kind, Submit, Level, LocalMute, Reset,
                   Row0, Row1, Row2, Row3, Row4, Options, TalkBind, QuietBind, MicDevice, SpeakersOut, AutoGain, Echo, Language, None };
    enum class Page { Main, GroupList, PlayerList, Create, Join, Mixer, Advanced };
    struct Entry {
        core::UuidBytes id;
        std::string name, info;
        bool locked = false;
    };
    Page page = Page::Main;
    static constexpr int pageSize = 5;
    int offset = 0, waitTicks = 0, refreshTicks = 0;
    std::vector<Entry> entries;
    core::GroupId current{};
    core::protocol::GroupActionMessage action{};
    core::protocol::PlayerVolumeOverrideMessage speaker{};
    std::string selectedName, notice;
    bool ctrl = false, shift = false;
    void refresh();
    void navigate(Page next);
    void back();
    void edit(int vk);
    bool imeHook = false, composing = false;
    void* textScene = nullptr;
    void beginText();
    void endText();
    void detailAction(Control id, int direction);
    bool listing() const { return page == Page::GroupList || page == Page::PlayerList; }
    static bool sliderId(Control id) { return id == Gain || id == Threshold || id == Volume || id == Level; }
    struct Box {
        Control id;
        float x, y, w, h;
        bool contains(float px, float py) const { return px >= x && px < x+w && py >= y && py < y+h; }
    };
    ClientVoiceManager& manager;
    core::protocol::ClientSettingsSyncMessage draft{};
    std::vector<Box> controls;
    Control focus = None, drag = None;
    bool visible = false, keyboard = false, dirty = false;
    bool hooked = false;
    float left = 0, top = 0, scale = 1, pixels = 1, mx = -1, my = -1;
    std::string input, output;
    std::vector<std::string> inputs, outputs;
    std::string language;
    bool gameEnglish{}, automatic{}, english{}, echo{};
    char const* tr(char const* ja, char const* en) const { return english ? en : ja; }
    Control binding = None;
    void commit();
    int pttKey{}, whisperKey{}, menuKey{};
    void layout();
    void activate(Control id, int direction = 1);
    void adjust(Control id, float value);
    bool enabled(Control id) const;
public:
    explicit SettingsPanel(ClientVoiceManager& owner);
    ~SettingsPanel();
    bool isOpen() const { return visible; }
    void open(core::protocol::UiMenuKind menu);
    void tick();
    void inputText(void* scene, std::string const& utf8);
    void close(bool save = false, bool restoreMouse = true);
    void key(int keyCode, bool down);
    void mouse(ll::event::input::MouseInputEvent& ev);
    void render(ll::event::render::AfterUIRenderEvent& ev);
};
} // namespace hud
} // namespace svc::client
