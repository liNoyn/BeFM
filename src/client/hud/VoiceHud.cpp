#include "client/hud/VoiceHud.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string_view>

#include "ll/api/event/render/UIRenderEvent.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/CaretMeasureData.h"
#include "mc/client/gui/Font.h"
#include "mc/client/gui/FontHandle.h"
#include "mc/client/gui/TextAlignment.h"
#include "mc/client/gui/TextMeasureData.h"
#include "mc/client/gui/screens/ScreenView.h"
#include "mc/client/renderer/TextureGroup.h"
#include "mc/client/renderer/screen/MinecraftUIRenderContext.h"
#include "mc/deps/application/AppPlatform.h"
#include "mc/deps/core/file/Path.h"
#include "mc/deps/core/file/PathView.h"
#include "mc/deps/core/image/Image.h"
#include "mc/deps/core/math/Color.h"
#include "mc/deps/core/resource/ResourceLocation.h"
#include "mc/deps/core/string/HashedString.h"
#include "mc/deps/core_graphics/ImageBuffer.h"
#include "mc/deps/core_graphics/TextureSetLayerType.h"
#include "mc/deps/input/RectangleArea.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTexture.h"
#include "mc/deps/minecraft_renderer/renderer/BedrockTextureData.h"
#include "mc/deps/minecraft_renderer/renderer/TexturePtr.h"

namespace svc::client::hud {

namespace {

constexpr std::array<char const*, static_cast<std::size_t>(HudIcon::Count)> kIconFileNames = {
    "icon_mic_talking.png",
    "icon_mic_whispering.png",
    "icon_speaker_talking.png",
    "icon_speaker_whispering.png",
    "icon_mic_muted.png",
    "icon_voice_disabled.png",
    "icon_disconnected.png",
    "icon_group.png",
};

constexpr std::array<char const*, static_cast<std::size_t>(HudIcon::Count)> kFallbackLabels = {
    "[Talking]",
    "[Whisper]",
    "[Spk]",
    "[Whisp]",
    "[Muted]",
    "[Disabled]",
    "[Offline]",
    "[Group]",
};

HashedString const& imageMaterialName() {
    static HashedString const name{"ui_textured_and_glcolor"};
    return name;
}

RectangleArea makeRect(float x0, float y0, float x1, float y1) {
    RectangleArea r{};
    r._x0 = x0;
    r._y0 = y0;
    r._x1 = x1;
    r._y1 = y1;
    return r;
}

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

struct VoiceHud::Impl {
    std::filesystem::path                                                                   iconDir;
    std::array<std::unique_ptr<mce::TexturePtr>, static_cast<std::size_t>(HudIcon::Count)>  textures{};
    bool                                                                                    allReady      = false;
    int64_t                                                                                 lastAttemptMs = 0;

    void ensureIconsLoaded() {
        if (allReady || iconDir.empty()) return;
        int64_t const now = steadyNowMs();
        if (lastAttemptMs != 0 && (now - lastAttemptMs) < 2000) return;
        lastAttemptMs = now;

        auto client = ll::service::getClientInstance();
        auto app    = ll::service::getAppPlatform();
        if (!client || !app) return;
        auto texGroup = client->getTextureGroup();
        if (!texGroup) return;

        bool loadedAll = true;
        for (std::size_t i = 0; i < textures.size(); ++i) {
            if (textures[i] && textures[i]->mClientTexture.get()) continue;
            auto const file = iconDir / kIconFileNames[i];
            if (!std::filesystem::exists(file)) {
                loadedAll = false;
                continue;
            }
            mce::Image img{};
            app->loadPNG(img, Core::Path(file.string()));
            if (img.mImageBytes.empty()) {
                loadedAll = false;
                continue;
            }
            std::string const key = std::string("textures/ui/levi_svc/svc_icon_") + std::to_string(i);
            ResourceLocation  loc{Core::PathView(std::string_view(key))};
            BedrockTexture&   uploaded = texGroup->uploadTexture(loc, cg::ImageBuffer(std::move(img)));
            textures[i] = std::make_unique<mce::TexturePtr>(uploaded, loc, cg::TextureSetLayerType::Color);
            if (!textures[i]->mClientTexture.get()) loadedAll = false;
        }
        allReady = loadedAll;
    }

    mce::ClientTexture const* getIconTexture(HudIcon icon) const {
        if (icon == HudIcon::None) return nullptr;
        auto const idx = static_cast<std::size_t>(icon);
        if (idx >= textures.size() || !textures[idx]) return nullptr;
        auto const& data = textures[idx]->mClientTexture.get();
        if (!data) return nullptr;
        return &data->mClientTexture.get();
    }
};

VoiceHud::VoiceHud() : impl_(std::make_unique<Impl>()) {}
VoiceHud::~VoiceHud() = default;

void VoiceHud::setIconDirectory(std::filesystem::path dir) {
    impl_->iconDir = std::move(dir);
    resetTextures();
}

void VoiceHud::resetTextures() {
    for (auto& t : impl_->textures) t.reset();
    impl_->allReady      = false;
    impl_->lastAttemptMs = 0;
}

void VoiceHud::render(ll::event::render::AfterUIRenderEvent& event, HudRenderState const& state) {
    if (!state.enabled) return;

    auto client = ll::service::getClientInstance();
    if (!client || !client->isInWorldAndNotShowingAnyMenuScreens()) return;

    impl_->ensureIconsLoaded();

    auto&           ctx    = event.uiRenderContext();
    glm::vec2 const size   = event.screenView().mSize.get();
    float const     width  = size.x;
    float const     height = size.y;
    if (width <= 0.0f || height <= 0.0f) return;

    auto font = client->getFontHandle().mDefaultFont;

    // Bedrock binds one texture per image batch. Finish a batch before
    // drawing another kind of icon, including the group badge next to PTT.
    auto flushIcon = [&] {
        ctx.flushImages(mce::Color(1.f,1.f,1.f,1.f),1.f,imageMaterialName());
    };
    bool drewText  = false;

    // 1. Bottom-left self status icon (16x16, matching original Simple Voice Chat)
    constexpr float kSelfIconSize = 16.0f;
    constexpr float kMarginLeft   = 10.0f;
    constexpr float kMarginBot    = 10.0f;
    float const     iconTop       = height - kMarginBot - kSelfIconSize;
    float           nextX         = kMarginLeft;

    if (state.selfIcon != HudIcon::None) {
        if (auto const* tex = impl_->getIconTexture(state.selfIcon)) {
            ctx.drawImage(
                *tex,
                glm::vec2(nextX, iconTop),
                glm::vec2(kSelfIconSize, kSelfIconSize),
                glm::vec2(0.0f, 0.0f),
                glm::vec2(1.0f, 1.0f),
                false
            );
            flushIcon();
            nextX += kSelfIconSize + 5.0f;
        } else if (font) {
            std::string label = kFallbackLabels[static_cast<std::size_t>(state.selfIcon)];
            ctx.drawText(
                *font,
                makeRect(nextX, iconTop + 3.0f, nextX + 90.0f, iconTop + 16.0f),
                std::move(label),
                mce::Color(1.0f, 1.0f, 1.0f, 1.0f),
                0.95f,
                ui::TextAlignment::Left,
                TextMeasureData{0.85f, 0.0f, true, false, false, ui::TextAlignment::Left},
                CaretMeasureData{0, false}
            );
            drewText = true;
            nextX += 64.0f;
        }
    }

    // 2. Group icon + name / OP-muted / Mic-test meter next to bottom-left status
    if (!state.groupName.empty()) {
        if (auto const* grpTex = impl_->getIconTexture(HudIcon::Group)) {
            ctx.drawImage(
                *grpTex,
                glm::vec2(nextX, iconTop + 2.0f),
                glm::vec2(12.0f, 12.0f),
                glm::vec2(0.0f, 0.0f),
                glm::vec2(1.0f, 1.0f),
                false
            );
            flushIcon();
            nextX += 15.0f;
        }
        if (font) {
            std::string gLabel = state.groupName;
            ctx.drawText(
                *font,
                makeRect(nextX, iconTop + 3.0f, nextX + 140.0f, iconTop + 16.0f),
                std::move(gLabel),
                mce::Color(0.85f, 0.90f, 1.0f, 1.0f),
                0.95f,
                ui::TextAlignment::Left,
                TextMeasureData{0.85f, 0.0f, true, false, false, ui::TextAlignment::Left},
                CaretMeasureData{0, false}
            );
            drewText = true;
            nextX += 80.0f;
        }
    }

    bool const deviceError = state.micUnavailable || state.outputUnavailable;
    if (font && (deviceError || state.micStarting || state.forceMuted || state.micTestEnabled)) {
        std::string badge;
        if (state.micStarting) badge += "[Starting mic...] ";
        if (state.micUnavailable) badge += "[No Mic - press PTT to retry] ";
        if (state.outputUnavailable) badge += "[No Output] ";
        if (state.forceMuted) badge += "[OP Muted] ";
        if (state.micTestEnabled && !state.micUnavailable && !state.micStarting) {
            badge += "[Local Test: " + std::to_string(static_cast<int>(std::lround(state.micLevelDb))) + " dB]";
        }
        ctx.drawText(
            *font,
            makeRect(kMarginLeft, iconTop - 13.0f, width - kMarginLeft, iconTop),
            std::move(badge),
            (deviceError || state.forceMuted) ? mce::Color(1.0f, 0.35f, 0.35f, 1.0f) : mce::Color(0.70f, 1.0f, 0.75f, 1.0f),
            0.95f,
            ui::TextAlignment::Left,
            TextMeasureData{0.85f, 0.0f, true, false, false, ui::TextAlignment::Left},
            CaretMeasureData{0, false}
        );
        drewText = true;
    }

    // 3. Top-left active speakers list with pixel-art speaker/whisper icons (matching original SVC!)
    constexpr float kSpeakerIconSize = 16.0f;
    float           y                = 8.0f;
    for (auto const& sp : state.activeSpeakers) {
        HudIcon const spIcon = sp.whispering ? HudIcon::SpeakerWhispering : HudIcon::SpeakerTalking;
        float         textX  = 8.0f;

        if (auto const* spTex = impl_->getIconTexture(spIcon)) {
            ctx.drawImage(
                *spTex,
                glm::vec2(8.0f, y),
                glm::vec2(kSpeakerIconSize, kSpeakerIconSize),
                glm::vec2(0.0f, 0.0f),
                glm::vec2(1.0f, 1.0f),
                false
            );
            flushIcon();
            textX += kSpeakerIconSize + 4.0f;
        }

        if (font) {
            std::string line = sp.inGroup ? ("[G] " + sp.name) : sp.name;
            mce::Color  col  = sp.inGroup ? mce::Color(0.84f, 0.72f, 1.0f, 1.0f) : mce::Color(1.0f, 1.0f, 1.0f, 1.0f);
            ctx.drawText(
                *font,
                makeRect(textX, y + 3.5f, textX + 180.0f, y + 15.0f),
                std::move(line),
                col,
                0.95f,
                ui::TextAlignment::Left,
                TextMeasureData{0.85f, 0.0f, true, false, false, ui::TextAlignment::Left},
                CaretMeasureData{0, false}
            );
            drewText = true;
        }

        y += kSpeakerIconSize + 2.0f;
        if (y > height * 0.45f) break;
    }

    if (drewText) {
        ctx.flushText(0.0f, std::nullopt);
    }
}

} // namespace svc::client::hud
