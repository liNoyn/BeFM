#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ll::event::inline render {
class AfterUIRenderEvent;
}

namespace svc::client::hud {

enum class HudIcon : uint8_t {
    MicTalking        = 0,
    MicWhispering     = 1,
    SpeakerTalking    = 2,
    SpeakerWhispering = 3,
    MicMuted          = 4,
    VoiceDisabled     = 5,
    Disconnected      = 6,
    Group             = 7,
    Count             = 8,
    None              = 255, // Connected & idle (hidden, matching original Simple Voice Chat)
};

struct HudSpeakerEntry {
    std::string name;
    bool        whispering = false;
    bool        inGroup    = false;
};

struct HudRenderState {
    bool                         enabled        = true;
    HudIcon                      selfIcon       = HudIcon::Disconnected;
    bool                         forceMuted     = false;
    bool                         micStarting    = false;
    bool                         micUnavailable = false;
    bool                         outputUnavailable = false;
    bool                         micTestEnabled = false;
    float                        micLevelDb     = -120.0f;
    std::string                  groupName;
    std::vector<HudSpeakerEntry> activeSpeakers;
};

class VoiceHud {
public:
    VoiceHud();
    ~VoiceHud();

    void setIconDirectory(std::filesystem::path dir);
    void resetTextures();

    void render(ll::event::render::AfterUIRenderEvent& event, HudRenderState const& state);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace svc::client::hud
