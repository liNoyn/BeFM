#include "client/ClientVoiceManager.h"

#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>

namespace svc::client {

namespace {

bool parseUuidHex(std::string const& hex, core::UuidBytes& out) {
    std::string clean;
    clean.reserve(32);
    for (char c : hex) {
        if (c != '-') clean.push_back(c);
    }
    if (clean.size() != 32) return false;
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    for (std::size_t i = 0; i < 16; ++i) {
        int const hi = hexVal(clean[i * 2]);
        int const lo = hexVal(clean[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

} // namespace

ClientConfig ClientVoiceManager::loadConfig(std::filesystem::path const& configDir) {
    ClientConfig cfg;
    auto const   path = configDir / "client_config.json";
    try {
        std::filesystem::create_directories(configDir);
        if (std::filesystem::exists(path)) {
            std::ifstream ifs(path);
            auto          j      = nlohmann::json::parse(ifs);
            cfg.pttKey           = j.value("pttKey", cfg.pttKey);
            cfg.muteKey          = j.value("muteKey", cfg.muteKey);
            cfg.deafenKey        = j.value("deafenKey", cfg.deafenKey);
            cfg.whisperKey       = j.value("whisperKey", cfg.whisperKey);
            cfg.settingsKey      = j.value("settingsKey", cfg.settingsKey);
            cfg.groupsKey        = j.value("groupsKey", cfg.groupsKey);
            cfg.outputDevice = j.value("outputDevice", cfg.outputDevice);
            auto lang = j.find("uiLanguage");
            if (lang != j.end() && (*lang == "ja_JP" || *lang == "en_US"))
                cfg.uiLanguage = lang->get<std::string>();
            cfg.echoCancellation = j.value("echoCancellation", false);
            cfg.autoGain = j.value("autoGain", false);
            cfg.inputDevice      = j.value("inputDevice", cfg.inputDevice);
            cfg.useVad           = j.value("useVad", cfg.useVad);
            cfg.vadThresholdDb   = j.value("vadThresholdDb", cfg.vadThresholdDb);
            cfg.noiseSuppression = j.value("noiseSuppression", cfg.noiseSuppression);
            cfg.micGain          = j.value("micGain", cfg.micGain);
            cfg.outputVolume     = j.value("outputVolume", cfg.outputVolume);
            cfg.hrtfEnabled      = j.value("hrtfEnabled", cfg.hrtfEnabled);
            cfg.hudEnabled       = j.value("hudEnabled", cfg.hudEnabled);
            if (j.contains("playerOverrides") && j["playerOverrides"].is_object()) {
                for (auto const& [uuidHex, val] : j["playerOverrides"].items()) {
                    audio::SpeakerOverride ov;
                    ov.volume                   = val.value("volume", 1.0f);
                    ov.localMuted               = val.value("localMuted", false);
                    cfg.playerOverrides[uuidHex] = ov;
                }
            }
        } else {
            saveConfig(configDir, cfg);
        }
    } catch (...) {
    }
    cfg.micGain = std::clamp(cfg.micGain, 0.0f, 3.0f);
    cfg.outputVolume = std::clamp(cfg.outputVolume, 0.0f, 2.0f);
    cfg.vadThresholdDb = std::clamp(cfg.vadThresholdDb, -80.0f, 0.0f);
    return cfg;
}

void ClientVoiceManager::saveConfig(std::filesystem::path const& configDir, ClientConfig const& cfg) {
    try {
        std::filesystem::create_directories(configDir);
        nlohmann::json overridesJson = nlohmann::json::object();
        for (auto const& [uuidHex, ov] : cfg.playerOverrides) {
            overridesJson[uuidHex] = {{"volume", ov.volume}, {"localMuted", ov.localMuted}};
        }
        nlohmann::json j = {
            {"pttKey", cfg.pttKey},
            {"muteKey", cfg.muteKey},
            {"deafenKey", cfg.deafenKey},
            {"whisperKey", cfg.whisperKey},
            {"settingsKey", cfg.settingsKey},
            {"groupsKey", cfg.groupsKey},
            {"uiLanguage", cfg.uiLanguage},
            {"echoCancellation",cfg.echoCancellation},
            {"autoGain",cfg.autoGain}, {"outputDevice",cfg.outputDevice},
            {"inputDevice", cfg.inputDevice},
            {"useVad", cfg.useVad},
            {"vadThresholdDb", cfg.vadThresholdDb},
            {"noiseSuppression", cfg.noiseSuppression},
            {"micGain", cfg.micGain},
            {"outputVolume", cfg.outputVolume},
            {"hrtfEnabled", cfg.hrtfEnabled},
            {"hudEnabled", cfg.hudEnabled},
            {"playerOverrides", overridesJson},
        };
        std::ofstream ofs(configDir / "client_config.json");
        ofs << j.dump(2);
    } catch (...) {
    }
}

ClientVoiceManager::ClientVoiceManager(shared::IVoiceTransport& transport, ClientConfig config,
                                       std::filesystem::path configFile)
: transport_(transport),
  config_(std::move(config)),
  audio_(std::move(configFile)) {
    std::lock_guard lock(configMutex_);
    applyAudioSettingsLocked();
    for (auto const& [hex, ov] : config_.playerOverrides) {
        core::PlayerId id{};
        if (parseUuidHex(hex, id)) {
            audio_.setSpeakerOverride(id, ov);
        }
    }
}

ClientVoiceManager::~ClientVoiceManager() { onExitLevel(); }

void ClientVoiceManager::onJoinLevel(core::PlayerId const& localPlayerId) {
    if (inLevel_.load()) onExitLevel();
    localPlayerId_ = localPlayerId;
    inLevel_.store(true);
    connected_.store(false);
    pttDown_.store(false);
    whisperDown_.store(false);
    forceMuted_.store(false);
    micTestEnabled_.store(false);
    relayMode_.store(false);
    sequence_.store(0);
    tickCounter_ = 0;
    lastReady_ = false;

    {
        std::lock_guard lock(stateMutex_);
        lastPose_ = {};
        lastDimensionId_ = 0;
        remoteStates_.clear();
        groups_.clear();
        localGroupId_ = core::kNullUuid;
    }

    core::protocol::HelloMessage hello;
    hello.protocolVersion = core::AudioConstants::kProtocolVersion;
    hello.capabilities    = core::Capabilities::kAllV1 | core::Capabilities::kSettingsPanel | core::Capabilities::kDetailPanel;
    transport_.send(core::kNullUuid, hello);
}

void ClientVoiceManager::onExitLevel() {
    panelRequested_.store(-1);
    inLevel_.store(false);
    connected_.store(false);
    pttDown_.store(false);
    whisperDown_.store(false);
    micTestEnabled_.store(false);
    audio_.setCaptureEnabled(false);
    audio_.setMicTestEnabled(false);
    audio_.stop();
}

void ClientVoiceManager::onTick() {
    if (!inLevel_.load()) return;
    ++tickCounter_;
    // RakNet welcome and relay readiness are independent. Keep retrying failed
    // initial connections, at a reduced rate on worlds without a voice mod.
    bool const ready = isConnected();
    if (ready && relayMode() && tickCounter_ % 20 == 0) {
        auto link = quality();
        std::lock_guard lock(encodeMutex_);
        auto rate = link.bitrate(ceiling_);
        if (rate != currentRate_) {
            encoder_.reconfigure(rate,dtx_);
            currentRate_ = rate;
        }
    }
    if (ready != lastReady_) {
        lastReady_ = ready;
        updateCaptureGate();
    }
    // Re-resolve the host on prolonged outages, including a change of relay IP.
    bool const needsHello = !connected_.load()
        || (relayMode_.load() && !ready && (!transport_.isUdpEnabled() || tickCounter_ % 600 == 0));
    if (needsHello && tickCounter_ % (tickCounter_ <= 600 ? 40 : 200) == 0) {
        core::protocol::HelloMessage hello;
        hello.protocolVersion = core::AudioConstants::kProtocolVersion;
        hello.capabilities    = core::Capabilities::kAllV1 | core::Capabilities::kSettingsPanel | core::Capabilities::kDetailPanel;
        transport_.send(core::kNullUuid, hello);
    }

    // In external Relay mode, send a lightweight presence heartbeat directly to the Relay at 2Hz (every 10 ticks)
    if (ready && relayMode_.load() && (tickCounter_ % 10 == 0)) {
        core::protocol::RelayPresenceMessage pres;
        {
            std::lock_guard lock(stateMutex_);
            pres.dimensionId = lastDimensionId_;
            pres.headPos     = lastPose_.position;
            pres.groupId     = localGroupId_;
            if (localGroupId_ != core::kNullUuid) {
                if (auto gIt = groups_.find(localGroupId_); gIt != groups_.end()) {
                    pres.groupType = gIt->second.type;
                }
            }
        }
        pres.deafened = deafened_.load();
        transport_.send(core::kNullUuid, pres);
    }
}

void ClientVoiceManager::releaseTalkKeys() {
    if (pttDown_.exchange(false)) updateCaptureGate();
    whisperDown_.store(false);
}

bool ClientVoiceManager::onKeyInput(int keyCode, bool isDown) {
    if (!inLevel_.load()) return false;

    int pttKey = 0, muteKey = 0, deafenKey = 0, whisperKey = 0, settingsKey = 0, groupsKey = 0;
    {
        std::lock_guard lock(configMutex_);
        pttKey      = config_.pttKey;
        muteKey     = config_.muteKey;
        deafenKey   = config_.deafenKey;
        whisperKey  = config_.whisperKey;
        settingsKey = config_.settingsKey;
        groupsKey   = config_.groupsKey;
    }

    if (keyCode == pttKey) {
        bool const wasDown = pttDown_.exchange(isDown);
        if (isDown && !wasDown && connected_.load() && !audio_.captureReady()) audio_.retryCapture();
        updateCaptureGate();
    } else if (keyCode == whisperKey) {
        whisperDown_.store(isDown);
        // B also activates the Bedrock emote wheel. Only consume it during voice use.
        return isDown && keyCode == 'B' && canTransmit() && (pttDown_.load() || isTalking());
    } else if (keyCode == muteKey && isDown) {
        muted_.store(!muted_.load());
        updateCaptureGate();
        syncLocalStateToServer();
    } else if (keyCode == deafenKey && isDown) {
        bool const next = !deafened_.load();
        deafened_.store(next);
        audio_.setDeafened(next);
        updateCaptureGate();
        syncLocalStateToServer();
        syncSettingsToServer();
    } else if (keyCode == settingsKey && isDown) {
        panelRequested_.store(int(Menu::Settings));
        return true;
    } else if (keyCode == groupsKey && isDown && connected_.load()) {
        if (!canOpenGroups()) return false;
        panelRequested_.store(int(Menu::Groups));
        return true;
    }
    return false;
}

void ClientVoiceManager::updateListenerPose(audio::ListenerPose const& pose, int32_t dimensionId) {
    if (!inLevel_.load()) return;
    {
        std::lock_guard lock(stateMutex_);
        lastPose_        = pose;
        lastDimensionId_ = dimensionId;
    }
    audio_.updateListenerPose(pose);
}

void ClientVoiceManager::onMessage(core::PlayerId const&, core::protocol::VoiceMessage const& message) {
    if (!inLevel_.load()) return;
    std::visit(
        [this](auto const& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, core::protocol::WelcomeMessage>) {
                if (m.protocolVersion != core::AudioConstants::kProtocolVersion
                    || m.sampleRate != core::AudioConstants::kSampleRate
                    || m.frameDurationMs != core::AudioConstants::kFrameDurationMs) return;
                {
                    std::lock_guard lock(encodeMutex_);
                    ceiling_ = currentRate_ = std::clamp<uint32_t>(m.opusBitrateBps,6000,64000);
                    dtx_ = m.enableDtx;
                    encoder_.reconfigure(currentRate_,dtx_);
                }
                groupsEnabled_.store(m.groupsEnabled);
                relayMode_.store((m.capabilities & core::Capabilities::kRelayRequired) != 0);
                if (!connected_.load()) {
                    bool hrtf = true;
                    {
                        std::lock_guard lock(configMutex_);
                        hrtf = config_.hrtfEnabled;
                        applyAudioSettingsLocked();
                    }

                    audio_.start([this](std::span<float const> pcm) { onMicFrame(pcm); }, hrtf, configSnapshot().outputDevice);
                }
                connected_.store(true);
                updateCaptureGate();
                syncLocalStateToServer();
                syncSettingsToServer();
            } else if constexpr (std::is_same_v<T, core::protocol::PlayerStateMessage>) {
                std::lock_guard lock(stateMutex_);
                remoteStates_[m.state.playerId] = m.state;
                if (m.state.playerId == localPlayerId_) {
                    localGroupId_ = m.state.groupId;
                }
            } else if constexpr (std::is_same_v<T, core::protocol::PlayerStatesSyncMessage>) {
                std::lock_guard lock(stateMutex_);
                remoteStates_.clear();
                localGroupId_ = core::kNullUuid;
                for (auto const& st : m.states) {
                    remoteStates_[st.playerId] = st;
                    if (st.playerId == localPlayerId_) {
                        localGroupId_ = st.groupId;
                    }
                }
            } else if constexpr (std::is_same_v<T, core::protocol::GroupListSyncMessage>) {
                std::lock_guard lock(stateMutex_);
                groups_.clear();
                for (auto const& g : m.groups) groups_[g.id] = g;
            } else if constexpr (std::is_same_v<T, core::protocol::UiRequestMessage>) {
                if (connected_.load()) panelRequested_.store(int(m.menu));
            } else if constexpr (std::is_same_v<T, core::protocol::ClientSettingsSyncMessage>) {
                if (m.micTestEnabled) {
                    micTestEnabled_.store(true);
                    audio_.setCaptureEnabled(false);
                }
                ClientConfig saved;
                {
                    std::lock_guard lock(configMutex_);
                    config_.useVad           = m.useVad;
                    config_.vadThresholdDb   = m.vadThresholdDb;
                    config_.noiseSuppression = m.noiseSuppression;
                    config_.micGain          = m.micGain;
                    config_.outputVolume     = m.outputVolume;
                    config_.hrtfEnabled      = m.hrtfEnabled;
                    config_.hudEnabled       = m.hudEnabled;
                    applyAudioSettingsLocked();
                    saved = config_;
                }
                deafened_.store(m.deafened);
                audio_.setDeafened(m.deafened);
                micTestEnabled_.store(m.micTestEnabled);
                audio_.setMicTestEnabled(m.micTestEnabled);
                if (m.micTestEnabled && !audio_.captureReady()) audio_.retryCapture();
                updateCaptureGate();
                syncLocalStateToServer();
                if (configSaveCb_) configSaveCb_(saved);
            } else if constexpr (std::is_same_v<T, core::protocol::PlayerVolumeOverrideMessage>) {
                audio::SpeakerOverride ov{m.volume, m.localMuted};
                audio_.setSpeakerOverride(m.targetPlayerId, ov);
                ClientConfig saved;
                {
                    std::lock_guard lock(configMutex_);
                    config_.playerOverrides[core::uuidToHex(m.targetPlayerId)] = ov;
                    saved                                                       = config_;
                }
                if (configSaveCb_) configSaveCb_(saved);
            } else if constexpr (std::is_same_v<T, core::protocol::AdminMuteNoticeMessage>) {
                forceMuted_.store(m.forceMuted);
                updateCaptureGate();
            } else if constexpr (std::is_same_v<T, core::protocol::UdpAuthInfoMessage>) {
                relayMode_.store(m.isRelay);
                updateCaptureGate();
                if (udpConnectCb_) udpConnectCb_(m, localPlayerId_);
            } else if constexpr (std::is_same_v<T, core::protocol::EntityAudioMessage>) {
                audio_.pushEntityAudio(
                    m.senderId,
                    m.sequenceNumber,
                    m.position,
                    m.maxDistance,
                    m.whispering,
                    m.opusPayload
                );
            } else if constexpr (std::is_same_v<T, core::protocol::StaticAudioMessage>) {
                audio_.pushStaticAudio(m.senderId, m.sequenceNumber, m.opusPayload);
            }
        },
        message
    );
}

bool ClientVoiceManager::canTransmit() const noexcept {
    return isConnected() && audio_.captureReady() && !micTestEnabled_.load()
        && !muted_.load() && !deafened_.load() && !forceMuted_.load();
}

bool ClientVoiceManager::isTalking() const noexcept {
    if (!canTransmit()) return false;
    bool useVad = false;
    {
        std::lock_guard lock(configMutex_);
        useVad = config_.useVad;
    }
    return useVad ? audio_.isVadTriggered() : pttDown_.load();
}

hud::HudRenderState ClientVoiceManager::micStatus() const {
    hud::HudRenderState st;
    st.forceMuted     = forceMuted_.load();
    st.micTestEnabled = micTestEnabled_.load();
    st.micLevelDb     = audio_.lastMicLevelDb();

    st.micStarting = connected_.load() && audio_.captureStarting();
    st.micUnavailable = connected_.load() && !st.micStarting && !audio_.captureReady();
    return st;
}

hud::HudRenderState ClientVoiceManager::buildHudState() const {
    auto st = micStatus();
    {
        std::lock_guard lock(configMutex_);
        st.enabled = config_.hudEnabled;
    }
    // Keep the local test indicator visible until normal transmission resumes.
    st.enabled = st.enabled || st.micTestEnabled;
    if (!st.enabled) return st;
    st.outputUnavailable = connected_.load() && !audio_.playbackReady();

    if (!isConnected()) {
        st.selfIcon = hud::HudIcon::Disconnected;
    } else if (deafened_.load()) {
        st.selfIcon = hud::HudIcon::VoiceDisabled;
    } else if (muted_.load() || forceMuted_.load() || st.micUnavailable) {
        st.selfIcon = hud::HudIcon::MicMuted;
    } else if (isTalking()) {
        st.selfIcon = whisperDown_.load() ? hud::HudIcon::MicWhispering : hud::HudIcon::MicTalking;
    } else {
        // Connected & idle: keep HUD clean just like original Simple Voice Chat
        st.selfIcon = hud::HudIcon::None;
    }

    auto const active = audio_.getActiveSpeakers();
    {
        std::lock_guard lock(stateMutex_);
        if (localGroupId_ != core::kNullUuid) {
            if (auto gIt = groups_.find(localGroupId_); gIt != groups_.end()) {
                st.groupName = gIt->second.name;
            }
        }
        st.activeSpeakers.reserve(active.size());
        for (auto const& a : active) {
            std::string name;
            if (auto rIt = remoteStates_.find(a.id); rIt != remoteStates_.end() && !rIt->second.name.empty()) {
                name = rIt->second.name;
            } else {
                name = core::uuidToHex(a.id).substr(0, 8);
            }
            st.activeSpeakers.push_back(hud::HudSpeakerEntry{std::move(name), a.whispering, a.inGroup});
        }
    }

    std::sort(st.activeSpeakers.begin(), st.activeSpeakers.end(), [](auto const& a, auto const& b) {
        return a.name < b.name;
    });
    return st;
}

ClientConfig ClientVoiceManager::configSnapshot() const {
    std::lock_guard lock(configMutex_);
    return config_;
}

void ClientVoiceManager::onMicFrame(std::span<float const> monoPcm) {
    if (!isTalking()) return;

    std::optional<std::vector<uint8_t>> encoded;
    {
        std::lock_guard lock(encodeMutex_);
        encoded = encoder_.encode(monoPcm);
    }
    if (!encoded || encoded->empty() || !isTalking()) return;
    // Opus DTX emits one-byte silence frames. Do not mark them as speech on peers.
    if (encoded->size() == 1) return;

    if (relayMode_.load()) {
        core::protocol::RelayAudioMessage msg;
        msg.sequenceNumber = ++sequence_;
        msg.whispering     = whisperDown_.load();
        msg.deafened       = deafened_.load();
        {
            std::lock_guard lock(stateMutex_);
            msg.dimensionId = lastDimensionId_;
            msg.headPos     = lastPose_.position;
            msg.groupId     = localGroupId_;
            if (localGroupId_ != core::kNullUuid) {
                if (auto gIt = groups_.find(localGroupId_); gIt != groups_.end()) {
                    msg.groupType = gIt->second.type;
                }
            }
        }
        msg.opusPayload = std::move(*encoded);
        transport_.send(core::kNullUuid, msg);
        return;
    }

    core::protocol::MicAudioMessage msg;
    msg.sequenceNumber = ++sequence_;
    msg.whispering     = whisperDown_.load();
    msg.opusPayload    = std::move(*encoded);
    transport_.send(core::kNullUuid, msg);
}

void ClientVoiceManager::syncLocalStateToServer() {
    if (!connected_.load()) return;
    core::protocol::PlayerStateMessage st;
    st.state.playerId = localPlayerId_;
    st.state.muted    = muted_.load();
    st.state.disabled = deafened_.load();
    transport_.send(core::kNullUuid, st);
}

ClientVoiceManager::Directory ClientVoiceManager::directory() const {
    Directory result;
    {
        std::lock_guard lock(stateMutex_);
        result.current = localGroupId_;
        for (auto const& [id, state] : remoteStates_)
            if (id != localPlayerId_) result.players.push_back(state);
        for (auto const& [_, group] : groups_) result.groups.push_back(group);
    }
    std::sort(result.players.begin(),result.players.end(),[](auto const& a,auto const& b) {
        return a.name == b.name ? a.playerId < b.playerId : a.name < b.name;
    });
    std::sort(result.groups.begin(),result.groups.end(),[](auto const& a,auto const& b) {
        return a.name == b.name ? a.id < b.id : a.name < b.name;
    });
    return result;
}

void ClientVoiceManager::groupAction(core::protocol::GroupActionMessage const& action) {
    if (canOpenGroups()) transport_.send(core::kNullUuid, action);
}

void ClientVoiceManager::saveSpeaker(core::protocol::PlayerVolumeOverrideMessage const& value) {
    if (value.targetPlayerId != localPlayerId_) onMessage({}, value);
}

void ClientVoiceManager::setLocalOptions(int talk, int whisper, std::string input, std::string output, bool automatic, std::string language, bool echo) {
    releaseTalkKeys();
    std::lock_guard lock(configMutex_);
    config_.pttKey = talk;
    config_.whisperKey = whisper;
    config_.inputDevice = std::move(input);
    config_.outputDevice = std::move(output);
    config_.echoCancellation = echo;
    config_.autoGain = automatic;
    config_.uiLanguage = std::move(language);
}

void ClientVoiceManager::commitSettings(core::protocol::ClientSettingsSyncMessage const& settings) {
    // Use the same persistence, audio and state path as the legacy server form.
    onMessage({}, settings);
    syncSettingsToServer();
}

void ClientVoiceManager::previewMic(core::protocol::ClientSettingsSyncMessage const& s, bool test) {
    if (test) {
        micTestEnabled_.store(true);
        audio_.setCaptureEnabled(false);
        audio_.setMicGain(s.micGain);
        audio_.setNoiseSuppression(s.noiseSuppression);
        audio_.setOutputVolume(s.outputVolume);
        audio_.setMicTestEnabled(true);
        if (!audio_.captureReady()) audio_.retryCapture();
    } else {
        audio_.setMicTestEnabled(false);
        {
            std::lock_guard lock(configMutex_);
            applyAudioSettingsLocked();
        }
        bool const stopped = micTestEnabled_.exchange(false);
        updateCaptureGate();
        if (stopped) syncSettingsToServer();
    }
}

void ClientVoiceManager::syncSettingsToServer() {
    if (connected_.load()) transport_.send(core::kNullUuid, settingsSnapshot());
}

core::protocol::ClientSettingsSyncMessage ClientVoiceManager::settingsSnapshot() const {
    core::protocol::ClientSettingsSyncMessage msg;
    {
        std::lock_guard lock(configMutex_);
        msg.useVad           = config_.useVad;
        msg.vadThresholdDb   = config_.vadThresholdDb;
        msg.noiseSuppression = config_.noiseSuppression;
        msg.micGain          = config_.micGain;
        msg.outputVolume     = config_.outputVolume;
        msg.hrtfEnabled      = config_.hrtfEnabled;
        msg.hudEnabled       = config_.hudEnabled;
    }
    msg.micTestEnabled = micTestEnabled_.load();
    msg.deafened       = deafened_.load();
    return msg;
}

void ClientVoiceManager::applyAudioSettingsLocked() {
    audio_.setEchoCancellation(config_.echoCancellation);
    audio_.setAutoGain(config_.autoGain);
    audio_.setUseVad(config_.useVad);
    audio_.setVadThresholdDb(config_.vadThresholdDb);
    audio_.setNoiseSuppression(config_.noiseSuppression);
    audio_.setMicGain(config_.micGain);
    audio_.setOutputVolume(config_.outputVolume);
    audio_.setHrtfEnabled(config_.hrtfEnabled);
}

void ClientVoiceManager::updateCaptureGate() {
    bool useVad = false;
    {
        std::lock_guard lock(configMutex_);
        useVad = config_.useVad;
    }
    bool const allowed = isConnected() && !micTestEnabled_.load() && !muted_.load() && !deafened_.load() && !forceMuted_.load();
    audio_.setCaptureEnabled(allowed && (useVad || pttDown_.load()));
}

} // namespace svc::client
