#include "client/hud/SettingsPanel.h"
#include "client/ClientVoiceManager.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <string>
#include "ll/api/event/input/MouseInputEvent.h"
#include "ll/api/event/render/UIRenderEvent.h"
#include "ll/api/memory/Hook.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/locale/I18n.h"
#include "mc/locale/Localization.h"
#include "mc/client/input/KeyboardManager.h"
#include "mc/client/gui/screens/UIScene.h"
#include "mc/deps/input/enums/FocusImpact.h"
#include "mc/deps/core/math/Vec2.h"
#include "mc/client/gui/CaretMeasureData.h"
#include "mc/client/gui/Font.h"
#include "mc/client/gui/FontHandle.h"
#include "mc/client/gui/GuiData.h"
#include "mc/client/gui/TextAlignment.h"
#include "mc/client/gui/TextMeasureData.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/application/AppPlatform.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/input/MouseAction.h"
#include "mc/deps/input/PointerType.h"
#include "mc/deps/input/RectangleArea.h"

namespace svc::client::hud {
namespace {
constexpr float W = 310, H = 228;
constexpr int Ink = 0x000000, White = 0xffffff, Muted = 0xcccccc;
std::atomic<bool> pointerInPanel{false};
// Only the group-name editor can own the game's text stream, on the UI thread.
thread_local SettingsPanel* nameEditor = nullptr;

std::string keyLabel(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, char(vk));
    if (vk >= 112 && vk <= 123) return "F" + std::to_string(vk - 111);
    return std::to_string(vk);
}

mce::Color color(int rgb) {
    return {float(rgb >> 16 & 255)/255, float(rgb >> 8 & 255)/255, float(rgb & 255)/255, 1.f};
}
} // namespace

LL_TYPE_INSTANCE_HOOK(BeFMPanelMouse, ll::memory::HookPriority::Normal, ClientInstance, &ClientInstance::$grabMouse, void) {
    if (!pointerInPanel.load()) origin();
}

LL_TYPE_INSTANCE_HOOK(BeFMGroupText, ll::memory::HookPriority::Normal, UIScene, &UIScene::$handleTextChar,
                      void, std::string const& utf8, FocusImpact impact) {
    if (nameEditor) return nameEditor->inputText(this, utf8);
    origin(utf8, impact);
}

void SettingsPanel::beginText() {
    focus = NameField;
    notice.clear();
    auto ci = ll::service::getClientInstance();
    if (!ci || !imeHook) { notice = tr("日本語は Ctrl + V で貼り付け","Paste with Ctrl + V"); return; }
    auto& km = ci->getKeyboardManager();
    if (!km.tryClaimKeyboardOwnership()) { notice = tr("日本語は Ctrl + V で貼り付け","Paste with Ctrl + V"); return; }
    if (!km.tryEnableKeyboard({}, 256, true, false, false, Vec2{left+40*scale,top+50*scale},21*scale)) {
        km.releaseKeyboardOwnership();
        notice = tr("日本語は Ctrl + V で貼り付け","Paste with Ctrl + V");
        return;
    }
    composing = true;
    nameEditor = this;
    textScene = nullptr;
}

void SettingsPanel::endText() {
    if (!composing) return;
    nameEditor = nullptr;
    composing = false;
    textScene = nullptr;
    if (auto ci = ll::service::getClientInstance()) {
        auto& km = ci->getKeyboardManager();
        km.disableKeyboard();
        km.releaseKeyboardOwnership();
    }
}

void SettingsPanel::inputText(void* scene, std::string const& utf8) {
    if (!composing || focus != NameField || waitTicks || utf8.empty()) return;
    if (!textScene) textScene = scene;
    if (textScene != scene) return;
    if (utf8 == "\b") { edit(VK_BACK); return; }
    if (std::any_of(utf8.begin(),utf8.end(),[](unsigned char c){return c < 32 || c == 127;})) return;
    if (action.name.size()+utf8.size()>256) { notice = tr("入力が長すぎます","Text is too long"); return; }
    notice.clear();
    action.name += utf8;
}

SettingsPanel::SettingsPanel(ClientVoiceManager& owner) : manager(owner) {
    hooked = BeFMPanelMouse::hook() == 0;
    imeHook = BeFMGroupText::hook() == 0;
}

SettingsPanel::~SettingsPanel() {
    close();
    if (imeHook) BeFMGroupText::unhook();
    if (hooked) BeFMPanelMouse::unhook();
}

void SettingsPanel::open(core::protocol::UiMenuKind menu) {
    if (visible) return;
    auto ci = ll::service::getClientInstance();
    if (!ci || !ci->getLocalPlayer()) return;
    draft = manager.settingsSnapshot();
    auto cfg = manager.configSnapshot();
    input = cfg.inputDevice;
    output = cfg.outputDevice;
    // Query Bedrock on each open so language changes apply without a restart.
    auto locale = getI18n().getCurrentLanguage();
    auto const& code = locale->mCode.get();
    gameEnglish = gameUsesEnglishUi(code);
    language = cfg.uiLanguage;
    english = language == "auto" ? gameEnglish : language == "en_US";
    echo = cfg.echoCancellation;
    automatic = cfg.autoGain;
    binding = None;
    pttKey = cfg.pttKey;
    whisperKey = cfg.whisperKey;
    menuKey = cfg.settingsKey;
    manager.onKeyInput(pttKey, false);
    manager.onKeyInput(whisperKey, false);
    visible = true;
    dirty = keyboard = false;
    ctrl = shift = false;
    mx = my = -1;
    navigate(Page::Main);
    if (menu == core::protocol::UiMenuKind::Groups && enabled(Groups)) activate(Groups);
    if (menu == core::protocol::UiMenuKind::PlayerVolumes && enabled(Players)) activate(Players);
    pointerInPanel.store(true);
    ci->releaseMouse();
    if (auto app = ll::service::getAppPlatform()) {
        app->setMousePointerType(Bedrock::Input::PointerType::Arrow);
        app->showMousePointer();
    }
}

void SettingsPanel::commit() {
    manager.setLocalOptions(pttKey,whisperKey,input,output,automatic,language,echo);
    manager.commitSettings(draft);
}

void SettingsPanel::close(bool save, bool restoreMouse) {
    if (!visible) return;
    endText();
    visible = false;
    action = {};
    entries.clear();
    waitTicks = 0;
    pointerInPanel.store(false);
    if (save) {
        draft.micTestEnabled = false;
        commit();
    } else if (draft.micTestEnabled) {
        manager.previewMic(draft, false);
    }
    if (restoreMouse) {
        if (auto ci = ll::service::getClientInstance()) ci->grabMouse();
    }
}

bool SettingsPanel::enabled(Control id) const {
    if (id == Prev) return offset > 0;
    if (id == Next) return offset + pageSize < int(entries.size());
    if (id == Leave) return current != core::kNullUuid && !waitTicks;
    if (id == Submit) return !waitTicks && (page == Page::Create
        ? action.name.find_first_not_of(" ") != std::string::npos : !action.password.empty());
    if (id >= Row0 && id <= Row4) {
        int index = offset + id - Row0;
        return !waitTicks && index < int(entries.size()) &&
            (page != Page::GroupList || entries[index].id != current);
    }
    if (id == NewGroup) return !waitTicks;
    if (id == Groups) return manager.canOpenGroups();
    if (id == Players || id == Test) return manager.hasServer();
    return true;
}

void SettingsPanel::layout() {
    if (page == Page::Advanced) {
        controls = {{TalkBind,10,34,142,20},{QuietBind,158,34,142,20},
                    {MicDevice,10,74,290,20},{SpeakersOut,10,113,290,20},
                    {AutoGain,10,142,142,20},{Echo,158,142,142,20},{Language,10,208,140,20},{Back,160,208,140,20}};
        return;
    }
    if (listing()) {
        controls.clear();
        for (int i = 0; i < pageSize && offset+i < int(entries.size()); ++i)
            controls.push_back({Control(Row0+i),12,39.f+i*23,286,20});
        controls.insert(controls.end(), {{Prev,12,157,34,20},{Next,264,157,34,20}});
        if (page == Page::GroupList)
            controls.insert(controls.end(), {{NewGroup,12,181,140,20},{Leave,158,181,140,20}});
        controls.push_back({Back,55,208,200,20});
        return;
    }
    if (page == Page::Create || page == Page::Join) {
        controls.clear();
        if (page == Page::Create) controls.push_back({NameField,35,50,185,21});
        controls.push_back({PasswordField,35,96,240,21});
        if (page == Page::Create) controls.insert(controls.end(),{{Kind,35,130,240,20},{Ime,224,50,51,21}});
        controls.insert(controls.end(), {{Back,35,208,116,20},{Submit,159,208,116,20}});
        return;
    }
    if (page == Page::Mixer) {
        controls = {{Level,55,64,200,20},{LocalMute,55,92,200,20},{Reset,55,120,200,20},
                    {Back,35,208,116,20},{Save,159,208,116,20}};
        return;
    }
    controls = {{Gain,0,40,150,20}, {Volume,160,40,150,20}, {Mode,0,64,150,20}};
    if (draft.useVad) controls.push_back({Threshold,160,64,150,20});
    controls.insert(controls.end(), {
        {Noise,0,88,150,20}, {Hrtf,160,88,150,20},
        {Hud,0,112,150,20}, {Deafen,160,112,150,20},
        {Test,0,136,150,20},
        {Groups,0,164,150,20}, {Players,160,164,150,20},
        {Options,0,208,98,20},{Cancel,106,208,98,20}, {Save,212,208,98,20}
    });
}

void SettingsPanel::adjust(Control id, float value) {
    auto v = std::clamp(value, 0.f, 1.f);
    if (id == Level) { speaker.volume = std::round(v * 40) / 20; return; }
    if (id == Gain) draft.micGain = std::round(v * 60) / 20;
    else if (id == Volume) draft.outputVolume = std::round(v * 40) / 20;
    else if (id == Threshold) draft.vadThresholdDb = std::round(v * 80) - 80;
    else return;
    dirty = true;
    if (draft.micTestEnabled) manager.previewMic(draft,true);
}

void SettingsPanel::activate(Control id, int direction) {
    if (!enabled(id)) return;
    if (page != Page::Main) return detailAction(id,direction);
    switch (id) {
    case Options:
        inputs = audio::AudioEngine::deviceNames();
        outputs = audio::OpenALOutput::deviceNames();
        navigate(Page::Advanced);
        return;
    case Cancel: close(); return;
    case Save: close(true); return;
    case Players: case Groups: {
        bool const testing = draft.micTestEnabled;
        draft.micTestEnabled = false;
        if (dirty) commit();
        else if (testing) manager.previewMic(draft,false);
        dirty = false;
        navigate(id == Groups ? Page::GroupList : Page::PlayerList);
        return;
    }
    case Mode: draft.useVad = !draft.useVad; layout(); break;
    case Gain: adjust(id, (draft.micGain + direction * .05f) / 3); return;
    case Volume: adjust(id, (draft.outputVolume + direction * .05f) / 2); return;
    case Threshold: adjust(id, (draft.vadThresholdDb + 80 + direction) / 80); return;
    case Noise: draft.noiseSuppression = !draft.noiseSuppression; break;
    case Hud: draft.hudEnabled = !draft.hudEnabled; break;
    case Hrtf: draft.hrtfEnabled = !draft.hrtfEnabled; break;
    case Deafen: draft.deafened = !draft.deafened; break;
    case Test:
        draft.micTestEnabled = !draft.micTestEnabled;
        manager.previewMic(draft, draft.micTestEnabled);
        return;
    default: return;
    }
    dirty = true;
    if (draft.micTestEnabled) manager.previewMic(draft, true);
}

void SettingsPanel::key(int vk, bool down) {
    if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) ctrl = down;
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) shift = down;
    if (!down) return;
    if (binding != None) {
        if (vk == VK_ESCAPE) { binding = None; notice.clear(); return; }
        auto cfg = manager.configSnapshot();
        if (!((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))) {
            notice = tr("英字か数字を押してください","Press a letter or number");
            return;
        }
        if (vk == cfg.muteKey || vk == cfg.deafenKey || vk == menuKey || vk == cfg.groupsKey ||
            vk == (binding == TalkBind ? whisperKey : pttKey)) {
            notice = tr("ほかの通話操作で使用中です","Key already in use");
            return;
        }
        (binding == TalkBind ? pttKey : whisperKey) = vk;
        binding = None;
        notice.clear();
        dirty = true;
        return;
    }
    if (composing) {
        // Enter may confirm an IME candidate before the committed text arrives.
        if (vk == VK_ESCAPE) { endText(); return; }
        if (vk != VK_TAB) return;
        endText();
    }
    if (vk == VK_ESCAPE) return back();
    bool typing = focus == NameField || focus == PasswordField;
    if (typing && vk != VK_TAB && vk != VK_UP && vk != VK_DOWN && vk != VK_RETURN) {
        if (!waitTicks) edit(vk);
        return;
    }
    if (vk == menuKey) { close(); return; }
    keyboard = true;
    if (vk == 9 || vk == 38 || vk == 40) {
        auto it = std::find_if(controls.begin(), controls.end(), [&](Box const& b) {return b.id == focus;});
        int index = int(it - controls.begin()), count = int(controls.size());
        do { index = (index + (vk == 38 || (vk == 9 && shift) ? -1 : 1) + count) % count; } while (!enabled(controls[index].id));
        focus = controls[index].id;
    } else if (vk == 13 || vk == 32) activate(focus);
    else if ((vk == 37 || vk == 39) && (sliderId(focus) || focus == Mode || focus == Kind))
        activate(focus, vk == 37 ? -1 : 1);
}

void SettingsPanel::mouse(ll::event::input::MouseInputEvent& ev) {
    int action = ev.actionButtonId();
    if (action == MouseAction::ActionMove) {
        mx = (ev.x() / pixels - left) / scale;
        my = (ev.y() / pixels - top) / scale;
        keyboard = false;
    }
    if (listing() && action == MouseAction::ActionWheel) {
        activate(ev.buttonData() > 0 ? Prev : Next);
        return;
    }
    if (action == MouseAction::ActionLeft && ev.buttonData() == MouseAction::DataUp) drag = None;
    for (auto box : controls) {
        if (!enabled(box.id)) continue;
        bool hover = box.contains(mx,my);
        if (action == MouseAction::ActionLeft && ev.buttonData() == MouseAction::DataDown && hover) {
            if (composing && box.id != NameField && box.id != Ime) endText();
            focus = box.id;
            if (sliderId(box.id)) drag = box.id;
            else { activate(box.id); return; }
        }
        if (drag == box.id) { adjust(box.id,(mx-box.x-4)/(box.w-8)); return; }
        if (action == MouseAction::ActionWheel && hover &&
            (sliderId(box.id))) {
            activate(box.id, ev.buttonData() > 0 ? 1 : -1);
            return;
        }
    }
}

// Logical panel coordinates are shared by painting and hit testing.
void SettingsPanel::render(ll::event::render::AfterUIRenderEvent& ev) {
    auto ci = ll::service::getClientInstance();
    if (!ci || !visible) return;
    auto font = ci->getFontHandle().mDefaultFont;
    if (!font) return;
    auto& ctx = ev.uiRenderContext();
    auto size = ev.screenView().mSize.get();
    if (size.x <= 0 || size.y <= 0) return;
    pixels = std::max(1.f, float(ci->getGuiData()->mGuiScale));
    scale = std::min({1.25f, size.x / (W+16), size.y / (H+24)});
    auto snap = [&](float n){return std::round(n*pixels)/pixels;};
    left = snap((size.x - W*scale)/2);
    top = snap((size.y - H*scale)/2);
    auto rect = [&](float x,float y,float w,float h,int c,float alpha = 1.f) {
        float l = snap(left+x*scale), t = snap(top+y*scale);
        float r = snap(left+(x+w)*scale), b = snap(top+(y+h)*scale);
        if (l < r && t < b) ctx.fillRectangle({l,r,t,b},color(c),alpha);
    };
    auto text = [&](float x, float y, std::string str, int c = White, float s = 1.f, float align = 0.f) {
        float k = scale*s;
        if (align != 0) x -= align*s*ctx.getLineLength(*font, str, 1.f, false);
        float l = snap(left+x*scale), t = snap(top+y*scale);
        // The renderer queues text until flushText. Give each pass an owning string.
        auto draw = [&](float offset, int rgb, std::string value) {
            ctx.drawText(*font, {l+offset,l+offset+size.x,t+offset,t+offset+14*k}, std::move(value), color(rgb), 1.f,
                         ui::TextAlignment::Left,{k,0.f,false,false,false,ui::TextAlignment::Left},{0,false});
        };
        draw(snap(k), (c & 0xfcfcfc) >> 2, str);
        draw(0, c, std::move(str));
    };
    auto boxFor = [&](Control id) {
        for (auto b : controls) if (b.id == id) return b;
        return Box{None,0,0,0,0};
    };
    auto hot = [&](Control id) {
        return enabled(id) && (keyboard ? focus == id : boxFor(id).contains(mx,my));
    };
    // Draw the menu directly over the world, with a shared pixel bevel for
    // both the option buttons and the draggable slider handles.
    ctx.fillRectangle({0.f,size.x,0.f,size.y},color(0x080812),.65f);
    auto stone = [&](float x, float y, float w, float h, bool selected) {
        rect(x,y,w,h,selected ? White : Ink);
        rect(x+1,y+1,w-2,h-2,0x393939);
        rect(x+1,y+1,w-3,h-4,0xb4b4b4);
        rect(x+2,y+2,w-4,h-5,selected ? 0x888888 : 0x737373);
        // Sparse, stationary flecks keep the surface distinct from a flat fill.
        for (int i=0; i<int(w/5); ++i) {
            unsigned n = (i+1)*2654435761u;
            rect(x+2+(n>>10)%int(w-6), y+2+(n>>20)%int(h-6), 2, 1,
                 i%2 ? Ink : White, .055f);
        }
    };
    auto button = [&](Control id, std::string const& label) {
        auto b = boxFor(id);
        bool active = enabled(id);
        if (active) stone(b.x,b.y,b.w,b.h,hot(id));
        else {
            rect(b.x,b.y,b.w,b.h,Ink);
            rect(b.x+1,b.y+1,b.w-2,b.h-2,0x333333);
        }
        text(b.x+b.w/2,b.y+5,label,active ? White : 0x999999,1,.5f);
    };
    auto toggle = [&](Control id, std::string label, bool value) {
        button(id,label + (value ? tr("：オン",": On") : tr("：オフ",": Off")));
    };
    auto slider = [&](Control id, std::string const& label, float value) {
        auto b = boxFor(id);
        bool selected = hot(id) || drag == id;
        rect(b.x,b.y,b.w,b.h,selected ? White : Ink);
        rect(b.x+1,b.y+1,b.w-2,b.h-2,0x303030);
        float pos = b.x+std::clamp(value,0.f,1.f)*(b.w-8);
        stone(pos,b.y,8,b.h,selected);
        text(b.x+b.w/2,b.y+5,label,White,1,.5f);
    };
    auto percent = [](float n) { return std::to_string(int(std::lround(n*100)))+"%"; };
    if (page != Page::Main) {
        auto clip = [&](std::string value, float width, bool tail = false) {
            // Bound text to its column without splitting UTF-8 characters.
            auto fits = [&](std::string const& s){ return ctx.getLineLength(*font,s,1.f,false) <= width; };
            if (fits(value)) return value;
            while (!value.empty()) {
                if (tail) {
                    size_t i = 1;
                    while (i < value.size() && (value[i]&0xc0)==0x80) ++i;
                    value.erase(0,i);
                } else {
                    size_t i = value.size()-1;
                    while (i && (value[i]&0xc0)==0x80) --i;
                    value.resize(i);
                }
                auto shortened = tail ? "..." + value : value + "...";
                if (fits(shortened)) return shortened;
            }
            return std::string{};
        };
        auto title = page == Page::Advanced ? tr("キーとデバイス","Keys & Devices") : page == Page::GroupList ? tr("ボイスグループ","Voice Groups") : page == Page::PlayerList ? tr("プレイヤー別の音量","Player Volumes") :
                     page == Page::Mixer ? tr("個別音量","Player Volume") : page == Page::Create ? tr("グループを作成","Create Group") : tr("グループに参加","Join Group");
        text(W/2,1,title,White,1.2f,.5f);
        if (page == Page::Advanced) {
            button(TalkBind,tr("通話 [","Talk [") + (binding == TalkBind ? std::string("...") : keyLabel(pttKey)) + "]");
            button(QuietBind,tr("ささやき [","Whisper [") + (binding == QuietBind ? std::string("...") : keyLabel(whisperKey)) + "]");
            text(10,60,tr("マイク","Microphone"),Muted);
            button(MicDevice,clip(input.empty() ? tr("既定のマイク","Default microphone") : input,276));
            text(10,99,tr("出力","Output"),Muted);
            button(SpeakersOut,clip(output.empty() ? tr("既定の出力","Default output") : output,276));
            button(Language,language == "auto" ? tr("言語：自動", "Language: Auto")
                                                : tr("言語：日本語", "Language: English"));
            toggle(Echo,tr("エコー除去","Echo Cancel"),echo);
            button(AutoGain,automatic ? tr("自動音量：オン","Auto Gain: On") : tr("自動音量：オフ","Auto Gain: Off"));
            text(W/2,171,notice.empty() ? tr("デバイスは保存後、再接続で反映","Reconnect after saving to switch devices") : notice,Muted,.92f,.5f);
            text(W/2,188,tr("設定に戻り「完了」で保存","Return to settings and select Done to save"),Muted,.92f,.5f);
            button(Back,tr("設定に戻る","Back to Settings"));
        } else if (listing()) {
            bool groups = page == Page::GroupList;
            text(W/2,20,notice.empty() ? (groups ? tr("参加するグループを選択","Select a group to join") : tr("音量を調整する相手を選択","Select a player")) : notice,
                 notice.empty() ? Muted : 0xffff55,1,.5f);
            rect(10,37,290,117,Ink,.4f);
            if (entries.empty()) {
                text(W/2,85,groups ? tr("まだグループがありません","No groups yet") : tr("ほかに通話中のプレイヤーはいません","No other players in voice chat"),White,1,.5f);
                if (groups) text(W/2,102,tr("「新規作成」でグループを作れます","Select New Group to create one"),Muted,.9f,.5f);
            }
            for (int i=0; i<pageSize && offset+i<int(entries.size()); ++i) {
                auto id = Control(Row0+i);
                auto b = boxFor(id);
                auto const& row = entries[offset+i];
                bool mine = groups && row.id == current;
                if (mine) rect(b.x,b.y,b.w,b.h,0x234323);
                else stone(b.x,b.y,b.w,b.h,hot(id));
                text(b.x+6,b.y+5,clip(row.name,183));
                text(b.x+b.w-6,b.y+5,row.info,mine?0x55ff55:row.locked?0xffff55:White,1,1);
            }
            button(Prev,"<");
            button(Next,">");
            text(W/2,162,std::to_string(offset/pageSize+1)+" / "+
                 std::to_string(std::max(1,(int(entries.size())+pageSize-1)/pageSize)),White,1,.5f);
            if (groups) {
                button(NewGroup,tr("新規作成...","New Group..."));
                button(Leave,tr("グループを退出","Leave Group"));
            }
            button(Back,tr("設定に戻る","Back to Settings"));
        } else if (page == Page::Mixer) {
            text(W/2,34,clip(selectedName,240),White,1,.5f);
            slider(Level,tr("音量：","Volume: ") + percent(speaker.volume),speaker.volume/2);
            toggle(LocalMute,tr("ミュート","Mute"),speaker.localMuted);
            button(Reset,tr("初期値に戻す","Reset to Default"));
            text(W/2,159,tr("この端末での聞こえ方だけを変更します","Only changes what you hear"),Muted,.95f,.5f);
            button(Back,tr("キャンセル","Cancel"));
            button(Save,tr("完了","Done"));
        } else {
            auto field = [&](Control id, std::string const& label, std::string value) {
                auto b = boxFor(id);
                text(b.x,b.y-13,label);
                rect(b.x,b.y,b.w,b.h,focus == id ? White : 0x888888);
                rect(b.x+1,b.y+1,b.w-2,b.h-2,Ink);
                if (focus == id && !waitTicks) value += "_";
                text(b.x+5,b.y+6,clip(value,b.w-10,true));
            };
            if (page == Page::Create) {
                field(NameField,tr("グループ名","Group Name"),action.name);
                button(Ime,composing ? tr("確定","Confirm") : tr("日本語","IME"));
                auto kind = action.type == core::GroupType::Normal ? tr("通常","Normal") :
                            action.type == core::GroupType::Open ? tr("公開","Open") : tr("専用","Isolated");
                button(Kind,std::string(tr("通話モード：","Group Mode: "))+kind);
                text(W/2,158,action.type == core::GroupType::Normal ? tr("周囲の声も聞こえます","You can also hear nearby players") :
                     action.type == core::GroupType::Open ? tr("周囲にも声が届きます","Nearby players can hear you too") : tr("グループ内だけで通話します","Only group members can hear each other"),Muted,.9f,.5f);
            } else text(W/2,51,clip(selectedName,235),White,1,.5f);
            auto count = std::count_if(action.password.begin(),action.password.end(),[](char c){ return (c&0xc0)!=0x80; });
            field(PasswordField,page == Page::Create ? tr("パスワード（任意）","Password (optional)") : tr("パスワード","Password"),std::string(count,'*'));
            auto hint = composing ? tr("変換後に「確定」を押してください","Select Confirm when you finish typing") : tr("Ctrl + V で貼り付け   /   Delete でクリア","Ctrl + V to paste   /   Delete to clear");
            text(W/2,183,notice.empty() ? hint : notice,notice.empty()?Muted:0xffff55,.9f,.5f);
            button(Back,tr("キャンセル","Cancel"));
            button(Submit,page == Page::Create ? tr("作成","Create") : tr("参加","Join"));
        }
        ctx.flushText(0.f,std::nullopt);
        return;
    }
    text(W/2,1,tr("ボイスチャット設定","Voice Chat Settings"),White,1.2f,.5f);
    bool online = manager.isConnected();
    text(W/2-6,19,"BeFM",White,.95f,1);
    text(W/2,19,"|",Muted,.95f,.5f);
    text(W/2+7,19,online ? tr("接続済み","Connected") : tr("未接続","Disconnected"),online ? 0x55ff55 : 0xff7777,.95f);
    slider(Gain,tr("マイク音量：","Mic Volume: ") + percent(draft.micGain),draft.micGain/3);
    slider(Volume,tr("再生音量：","Playback: ") + percent(draft.outputVolume),draft.outputVolume/2);
    button(Mode,draft.useVad ? tr("入力方式：音声検出","Voice Activation") : tr("プッシュトゥトーク","Push to Talk"));
    if (draft.useVad) {
        slider(Threshold,tr("しきい値：","Threshold: ") + std::to_string(int(std::lround(draft.vadThresholdDb)))+" dB",
               (draft.vadThresholdDb+80)/80);
    } else {
        text(235,69,english ? "Hold [" + keyLabel(pttKey) + "] to talk" : "[" + keyLabel(pttKey) + "] を押している間だけ送信",White,.94f,.5f);
    }
    toggle(Noise,tr("ノイズ抑制","Noise Reduction"),draft.noiseSuppression);
    toggle(Hrtf,tr("立体音響","Spatial Audio"),draft.hrtfEnabled);
    toggle(Hud,tr("音声アイコン","Voice Icons"),draft.hudEnabled);
    toggle(Deafen,tr("ボイスチャット","Voice Chat"),!draft.deafened);
    button(Test,draft.micTestEnabled ? tr("テストを停止","Stop Test") : tr("マイクテスト","Mic Test"));
    auto state = manager.micStatus();
    bool testing = draft.micTestEnabled;
    std::string status = !manager.hasServer() ? tr("サーバー未接続","Not connected") : state.micStarting ? tr("起動中","Starting") :
        state.micUnavailable ? tr("入力なし","No input") : testing ? tr("ローカルのみ","Local only") : tr("入力レベル","Input Level");
    text(160,136,status,White,.9f);
    if (testing && !state.micUnavailable && !state.micStarting)
        text(W,136,std::to_string(int(std::lround(state.micLevelDb)))+" dB",White,.9f,1);
    rect(160,147,150,9,Ink);
    for (int i=0; i<37; ++i) {
        bool lit = testing && !state.micUnavailable && !state.micStarting && state.micLevelDb > -74 + 2*i;
        rect(162+i*4,149,3,5,lit ? (i>=34 ? 0xff5555 : i>=29 ? 0xffff55 : 0x55ff55) : 0x454545);
    }
    button(Groups,tr("グループ...","Groups..."));
    button(Players,tr("プレイヤー別の音量...","Player Volumes..."));
    if (dirty && (hot(Groups) || hot(Players)))
        text(W/2,191,tr("変更を保存して移動します","Changes will be saved before continuing"),0xffff55,.9f,.5f);
    else if (auto link = manager.quality(); manager.relayMode() && manager.isConnected() && link.samples) {
        auto ping = link.rttMs < 0 ? std::string("--") : std::to_string(link.rttMs);
        text(W/2,191,tr("外部リレー  ","Relay  ") + ping + tr(" ms   /   応答なし "," ms   /   Unanswered ") +
            std::to_string(link.loss()) + "%",Muted,.9f,.5f);
    } else if (manager.hasServer())
        text(W/2,191,tr("ささやき [","Whisper [") + keyLabel(whisperKey) + "]   /   " +
            (manager.relayMode() ? tr("外部リレー","Relay") : tr("ゲームサーバー","Game Server")),Muted,.9f,.5f);
    button(Options,tr("キーとデバイス","Keys & Devices"));
    button(Cancel,tr("キャンセル","Cancel"));
    button(Save,tr("完了","Done"));
    ctx.flushText(0.f,std::nullopt);
}
} // namespace svc::client::hud
