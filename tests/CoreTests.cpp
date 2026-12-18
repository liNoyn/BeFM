#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef SVC_MANUAL_AUDIO
#include "client/ClientVoiceManager.h"
#include "client/hud/UiLanguage.h"
#endif
#include "core/Types.h"
#include "core/audio/JitterBuffer.h"
#include "core/audio/NoiseSuppressor.h"
#include "core/audio/SpatialMath.h"
#include "core/audio/VadProcessor.h"
#include "core/codec/OpusCodec.h"
#include "core/crypto/AesGcm.h"
#include "core/protocol/MessageCodec.h"
#include "core/routing/VoiceRouterCore.h"
#include "core/transport/UdpTransportCore.h"
#include "levi_svc/VoiceApi.h"
#include "relay/RelayServer.h"
#include "server/ServerVoiceManager.h"

namespace {

int g_failures = 0;

#define EXPECT_TRUE(cond)                                                                                           \
    do {                                                                                                            \
        if (!(cond)) {                                                                                              \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " EXPECT_TRUE(" #cond ")\n";                   \
            ++g_failures;                                                                                           \
        }                                                                                                           \
    } while (0)

#define EXPECT_EQ(a, b)                                                                                             \
    do {                                                                                                            \
        if (!((a) == (b))) {                                                                                        \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " EXPECT_EQ(" #a ", " #b ")\n";                \
            ++g_failures;                                                                                           \
        }                                                                                                           \
    } while (0)

svc::core::PlayerId makeId(uint8_t tag) {
    svc::core::PlayerId id{};
    id[0]  = tag;
    id[15] = tag;
    return id;
}

class MockTransport final : public svc::shared::IVoiceTransport {
public:
    bool udpReady = false;
    bool isUdpClientReady() const noexcept override { return udpReady; }
    bool isUdpEnabled() const noexcept override { return udpReady; }

    struct SentRecord {
        svc::core::PlayerId                peerId;
        svc::core::protocol::VoiceMessage  msg;
    };

    void send(svc::core::PlayerId const& peerId, svc::core::protocol::VoiceMessage const& message) override {
        std::lock_guard lock(mu);
        sent.push_back({peerId, message});
    }
    void setMessageHandler(MessageHandler) override {}
    void clearMessageHandler() override {}

    void clear() {
        std::lock_guard lock(mu);
        sent.clear();
    }

    std::mutex              mu;
    std::vector<SentRecord> sent;
};

#ifdef SVC_MANUAL_AUDIO
// Optional OpenAL integration check. Run with ALSOFT_DRIVERS=null to avoid hardware.
void testOpenALNullOutput() {
    using namespace svc::core;
    svc::client::audio::OpenALOutput output;
    EXPECT_TRUE(output.start(false));
    if (!output.isRunning()) return;
    std::vector<float> pcm(AudioConstants::kFrameSamples, 0.125f);
    output.pushLoopbackPcm(pcm);
    EXPECT_TRUE(output.getActiveSpeakers().empty());
    codec::OpusEncoderWrapper encoder;
    auto id = makeId(7);
    output.pushEntityAudio(id, 1, {2, 0, 0}, 48, true, encoder.encode(pcm).value());
    output.pushEntityAudio(id, 2, {2, 0, 0}, 48, true, encoder.encode(pcm).value());
    auto active = output.getActiveSpeakers();
    EXPECT_TRUE(active.size() == 1 && active.front().whispering && !active.front().inGroup);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    output.pushStaticAudio(id, 3, encoder.encode(pcm).value());
    active = output.getActiveSpeakers();
    EXPECT_TRUE(active.size() == 1 && active.front().inGroup && !active.front().whispering);
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    EXPECT_TRUE(output.isRunning() && output.getActiveSpeakers().empty());
    output.stop();
    EXPECT_TRUE(!output.isRunning());
    std::cout << "[PASS] OpenAL null output and active speaker lifecycle\n";
}

void testSpatialPlayback() {
    using namespace svc::core;
    using namespace svc::core::protocol;
    MockTransport transport;
    svc::client::ClientVoiceManager listener(transport);
    listener.onJoinLevel(makeId(5));
    listener.onMessage({}, WelcomeMessage{});
    auto& audio = listener.manualAudio();
    auto const speaker = makeId(6);
    codec::OpusEncoderWrapper enc;
    constexpr auto count = AudioConstants::kFrameSamples;
    std::vector<float> tone(count), stereo(2 * count);
    for (uint32_t i = 0; i < count; ++i) tone[i] = 0.4f * std::sin(0.08f * i);
    EntityAudioMessage speech;
    speech.senderId = speaker;
    speech.position = {-4, 0, 0};
    speech.maxDistance = 20;
    speech.whispering = true;
    for (int i = 0; i < 3; ++i) {
        ++speech.sequenceNumber;
        speech.opusPayload = enc.encode(tone).value();
        listener.onMessage({}, speech);
    }
    auto const hud = listener.buildHudState();
    EXPECT_TRUE(hud.activeSpeakers.size() == 1 && hud.activeSpeakers[0].whispering);
    auto energy = [&](int channel) {
        float sum = 0;
        for (uint32_t i = 0; i < count; ++i) sum += std::abs(stereo[2 * i + channel]);
        return sum;
    };
    audio.onPlaybackSamples(stereo.data(), count);
    EXPECT_TRUE(energy(1) > 1 && energy(0) < 0.01f);
    listener.updateListenerPose({{}, 0, 180});
    audio.onPlaybackSamples(stereo.data(), count);
    EXPECT_TRUE(energy(0) > 1 && energy(1) < 0.01f);
    listener.onMessage({}, PlayerVolumeOverrideMessage{speaker, 1.0f, true});
    audio.onPlaybackSamples(stereo.data(), count);
    EXPECT_TRUE(energy(0) == 0 && energy(1) == 0);
}

void testDetailsAndPushToTalk() {
    using namespace svc::core;
    using namespace svc::core::protocol;
    MockTransport transport;
    svc::client::ClientVoiceManager manager(transport);
    manager.onJoinLevel(makeId(1));
    manager.onMessage({}, WelcomeMessage{});
    EXPECT_TRUE(!manager.settingsSnapshot().useVad);
    EXPECT_TRUE(manager.onKeyInput('G', true));
    EXPECT_TRUE(manager.consumePanelRequest() == UiMenuKind::Groups);
    manager.onMessage({}, UiRequestMessage{UiMenuKind::PlayerVolumes});
    EXPECT_TRUE(manager.consumePanelRequest() == UiMenuKind::PlayerVolumes);
    PlayerStatesSyncMessage roster;
    for (int i=40;i>=1;--i) {
        PlayerVoiceState state{};
        state.playerId = makeId(static_cast<uint8_t>(i));
        state.name = std::to_string(i+100);
        roster.states.push_back(state);
    }
    manager.onMessage({}, roster);
    auto list = manager.directory();
    EXPECT_EQ(list.players.size(),39u);
    EXPECT_EQ(list.players.front().name,"102");
    EXPECT_EQ(list.players.back().name,"140");
    transport.clear();
    manager.saveSpeaker({makeId(40),.35f,true});
    EXPECT_TRUE(manager.speakerOverride(makeId(40)).localMuted);
    EXPECT_EQ(manager.configSnapshot().playerOverrides.at(uuidToHex(makeId(40))).volume,.35f);
    EXPECT_TRUE(transport.sent.empty());
    roster.states.erase(roster.states.begin());
    manager.onMessage({}, roster);
    EXPECT_EQ(manager.directory().players.size(),38u);
    auto id = makeId(90);
    manager.onMessage({}, GroupListSyncMessage{{{id,"Club",GroupType::Isolated,true}}});
    EXPECT_TRUE(manager.directory().groups.front().hasPassword);
    manager.groupAction({GroupActionKind::Join,id,"","test"});
    EXPECT_TRUE(!transport.sent.empty() && std::holds_alternative<GroupActionMessage>(transport.sent.back().msg));
    transport.clear();
    auto& engine = manager.manualAudio();
    std::vector<float> frame(AudioConstants::kFrameSamples,.3f);
    engine.onCaptureSamples(frame.data(),960);
    EXPECT_TRUE(transport.sent.empty());
    manager.onKeyInput('V',true);
    engine.onCaptureSamples(frame.data(),960);
    EXPECT_TRUE(manager.isTalking() && transport.sent.size() == 1);
    transport.clear();
    engine.onCaptureSamples(frame.data(),480);
    manager.onKeyInput('V',false);
    engine.onCaptureSamples(frame.data(),960);
    EXPECT_TRUE(!manager.isTalking() && transport.sent.empty());
    manager.onKeyInput('V',true);
    engine.onCaptureSamples(frame.data(),480);
    EXPECT_TRUE(transport.sent.empty());
    manager.onExitLevel();
}

void testEcho() {
    using namespace std::chrono_literals;
    svc::core::audio::EchoCanceller echo;
    std::array<float,960> voice{}, mic{};
    uint32_t seed = 9;
    for (size_t i=0; i<voice.size(); ++i) {
        seed = 1664525u * seed + 1013904223u;
        voice[i] = float(seed >> 16)/65536.f-.5f;
        mic[i] = .45f*voice[i];
    }
    auto now = std::chrono::steady_clock::now();
    auto original = mic;
    echo.playback(voice,now);
    echo.process(mic,now+50ms);
    EXPECT_TRUE(mic==original);
    echo.enable(true);
    echo.playback(voice,now);
    echo.process(mic,now+50ms);
    EXPECT_TRUE(std::all_of(mic.begin(),mic.end(),[](float x){return std::abs(x)<.0001f;}));
    mic = original;
    echo.process(mic,now+400ms);
    EXPECT_TRUE(mic==original);
    for (int i=0;i<960;++i) mic[i] = float(std::sin(i*.141)*.3);
    auto local = mic;
    echo.process(mic,now+100ms);
    EXPECT_TRUE(mic==local);
    echo.reset();
    mic = original;
    echo.process(mic,now+110ms);
    EXPECT_TRUE(mic==original);
}

void testAutomaticGain() {
    svc::client::audio::AudioEngine engine;
    float peak = 0;
    engine.start([&](std::span<float const> pcm) {
        peak = 0;
        for (auto x : pcm) peak = std::max(peak,std::abs(x));
    });
    engine.setCaptureEnabled(true);
    engine.setUseVad(false);
    engine.setNoiseSuppression(false);
    engine.setAutoGain(true);
    std::vector<float> pcm(960,.04f);
    for (int i=0;i<60;++i) engine.onCaptureSamples(pcm.data(),960);
    EXPECT_TRUE(peak > .05f && peak <= .121f);
    std::fill(pcm.begin(),pcm.end(),1.f);
    engine.onCaptureSamples(pcm.data(),960);
    EXPECT_TRUE(peak > 0 && peak <= .971f);
    engine.setAutoGain(false);
    engine.onCaptureSamples(pcm.data(),960);
    EXPECT_TRUE(peak > .99f);
    engine.stop();
}

void testClientAudioAndHud() {
    using namespace svc::core;
    using namespace svc::core::protocol;
    using svc::client::hud::HudIcon;
    MockTransport transport;
    svc::client::ClientVoiceManager manager(transport);
    auto& engine = manager.manualAudio();
    manager.onJoinLevel(makeId(1));
    for (int i = 0; i < 800; ++i) manager.onTick();
    EXPECT_EQ(transport.sent.size(), 17u);
    WelcomeMessage wrongVersion;
    ++wrongVersion.protocolVersion;
    manager.onMessage({}, wrongVersion);
    EXPECT_TRUE(!manager.isConnected() && !engine.isRunning());
    WelcomeMessage welcome;
    welcome.capabilities |= Capabilities::kRelayRequired;
    manager.onMessage({}, welcome);
    EXPECT_TRUE(manager.onKeyInput('J', true));
    EXPECT_TRUE(manager.consumePanelRequest() && !manager.consumePanelRequest());
    manager.onMessage({}, UiRequestMessage{UiMenuKind::Settings});
    EXPECT_TRUE(manager.consumePanelRequest());
    auto original = manager.settingsSnapshot();
    auto draft = original;
    draft.micGain = 1.75f;
    manager.previewMic(draft, true);
    EXPECT_TRUE(manager.settingsSnapshot().micTestEnabled);
    EXPECT_EQ(manager.settingsSnapshot().micGain, original.micGain);
    manager.previewMic(draft, false);
    EXPECT_TRUE(!manager.settingsSnapshot().micTestEnabled);
    transport.clear();
    manager.commitSettings(draft);
    EXPECT_EQ(manager.settingsSnapshot().micGain, draft.micGain);
    EXPECT_TRUE(!transport.sent.empty() && std::holds_alternative<ClientSettingsSyncMessage>(transport.sent.back().msg));
    manager.setLocalOptions('P','Q',"test-input","test-output",true,"en_US");
    manager.commitSettings(original);
    auto local = manager.configSnapshot();
    EXPECT_TRUE(local.uiLanguage == "en_US" && local.autoGain && local.pttKey=='P' && local.whisperKey=='Q');
    EXPECT_TRUE(local.inputDevice=="test-input" && local.outputDevice=="test-output");
    manager.setLocalOptions('V','B',"","",false);
    EXPECT_TRUE(manager.configSnapshot().uiLanguage == "auto");
    manager.commitSettings(original);
    manager.onKeyInput('V', true);
    EXPECT_TRUE(!manager.isConnected());
    EXPECT_EQ(manager.buildHudState().selfIcon, HudIcon::Disconnected);
    transport.udpReady = true;
    manager.onTick();
    EXPECT_EQ(manager.buildHudState().selfIcon, HudIcon::MicTalking);
    EXPECT_TRUE(manager.onKeyInput('B', true));
    EXPECT_EQ(manager.buildHudState().selfIcon, HudIcon::MicWhispering);
    std::vector<float> frame(AudioConstants::kFrameSamples, 0.5f);
    std::vector<float> stereo(frame.size() * 2);
    for (bool vad : {false, true}) {
        ClientSettingsSyncMessage settings;
        settings.noiseSuppression = false;
        settings.useVad = vad;
        settings.hudEnabled = false;
        settings.micTestEnabled = true;
        manager.onMessage({}, settings);
        EXPECT_TRUE(manager.buildHudState().enabled && manager.buildHudState().micTestEnabled);
        transport.clear();
        engine.onCaptureSamples(frame.data(), AudioConstants::kFrameSamples);
        engine.onPlaybackSamples(stereo.data(), AudioConstants::kFrameSamples);
        EXPECT_TRUE(stereo[0] > 0 && stereo[1] > 0);
        EXPECT_TRUE(transport.sent.empty() && !manager.isTalking());
        engine.onCaptureSamples(frame.data(), 480);
        settings.hudEnabled = true;
        settings.micTestEnabled = false;
        manager.onMessage({}, settings);
        transport.clear();
        engine.onCaptureSamples(frame.data(), 480);
        EXPECT_TRUE(transport.sent.empty());
        engine.onCaptureSamples(frame.data(), 480);
        EXPECT_TRUE(transport.sent.size() == 1 && std::holds_alternative<RelayAudioMessage>(transport.sent[0].msg));
    }
    transport.udpReady = false;
    manager.onTick();
    transport.clear();
    engine.onCaptureSamples(frame.data(), AudioConstants::kFrameSamples);
    EXPECT_TRUE(transport.sent.empty());
    EXPECT_EQ(manager.buildHudState().selfIcon, HudIcon::Disconnected);
    transport.udpReady = true;
    manager.onTick();
    manager.onKeyInput('M', true);
    EXPECT_EQ(manager.buildHudState().selfIcon, HudIcon::MicMuted);
    manager.onKeyInput('N', true);
    EXPECT_EQ(manager.buildHudState().selfIcon, HudIcon::VoiceDisabled);
    engine.stop();
    EXPECT_TRUE(manager.buildHudState().micUnavailable && manager.buildHudState().outputUnavailable);
    manager.onExitLevel();
    manager.onMessage({}, welcome);
    EXPECT_TRUE(!manager.isConnected());
}
#endif

void testProtocolCodecAllMessages() {
    using namespace svc::core;
    using namespace svc::core::protocol;

    // Hello
    {
        HelloMessage orig{1, Capabilities::kAllV1};
        auto         dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<HelloMessage>(*dec));
        EXPECT_EQ(std::get<HelloMessage>(*dec).capabilities, orig.capabilities);
    }
    // Welcome
    {
        WelcomeMessage orig{1, Capabilities::kProximity | Capabilities::kGroups, 48000, 20, 64.0f, 12.0f, true};
        auto           dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<WelcomeMessage>(*dec));
        EXPECT_EQ(std::get<WelcomeMessage>(*dec).maxVoiceDistance, 64.0f);
    }
    // Exercise the remaining payloads with populated fields, including UTF-8.
    PlayerVoiceState state{makeId(1), "Alice", true, false, makeId(2)};
    GroupInfo group{makeId(2), "採掘班", GroupType::Open, true};
    std::vector<VoiceMessage> const messages{
        PlayerStateMessage{state}, PlayerStatesSyncMessage{{state}},
        GroupActionMessage{GroupActionKind::Join, group.id, group.name, "example", group.type},
        GroupListSyncMessage{{group}}, MicAudioMessage{42, true, {1, 2, 3}}, UdpAuthAckMessage{false}
    };
    for (auto const& message : messages) {
        auto const bytes = MessageCodec::encode(message);
        auto const decoded = MessageCodec::decode(bytes);
        EXPECT_TRUE(decoded && decoded->index() == message.index() && MessageCodec::encode(*decoded) == bytes);
    }
    // ClientSettingsSync
    {
        ClientSettingsSyncMessage orig{true, -42.5f, true, 1.5f, 0.8f, true, false, true, true};
        auto                      dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<ClientSettingsSyncMessage>(*dec));
        auto const& m = std::get<ClientSettingsSyncMessage>(*dec);
        EXPECT_EQ(m.useVad, true);
        EXPECT_EQ(m.vadThresholdDb, -42.5f);
        EXPECT_EQ(m.micGain, 1.5f);
        EXPECT_EQ(m.hudEnabled, false);
        EXPECT_EQ(m.deafened, true);
    }
    // UiRequest
    {
        UiRequestMessage orig{UiMenuKind::Groups};
        auto             dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<UiRequestMessage>(*dec));
        EXPECT_EQ(std::get<UiRequestMessage>(*dec).menu, UiMenuKind::Groups);
    }
    // PlayerVolumeOverride
    {
        PlayerVolumeOverrideMessage orig{makeId(7), 1.75f, true};
        auto                        dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<PlayerVolumeOverrideMessage>(*dec));
        auto const& m = std::get<PlayerVolumeOverrideMessage>(*dec);
        EXPECT_EQ(m.targetPlayerId, makeId(7));
        EXPECT_EQ(m.volume, 1.75f);
        EXPECT_EQ(m.localMuted, true);
    }
    // UdpAuthInfo + UdpAuthAck + AdminMuteNotice + RelayAudio + RelayPresence
    {
        UdpAuthInfoMessage orig{"play.example.com", 24454, makeId(55), true};
        auto               dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<UdpAuthInfoMessage>(*dec));
        auto const& m = std::get<UdpAuthInfoMessage>(*dec);
        EXPECT_EQ(m.serverHost, "play.example.com");
        EXPECT_EQ(m.udpPort, 24454u);
        EXPECT_EQ(m.secret, makeId(55));
        EXPECT_EQ(m.isRelay, true);
    }
    {
        RelayAudioMessage orig{99, 1, {1.5f, 64.0f, -3.5f}, makeId(7), GroupType::Open, true, false, {0x10, 0x20}};
        auto              dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<RelayAudioMessage>(*dec));
        auto const& m = std::get<RelayAudioMessage>(*dec);
        EXPECT_EQ(m.sequenceNumber, 99u);
        EXPECT_EQ(m.dimensionId, 1);
        EXPECT_EQ(m.groupType, GroupType::Open);
        EXPECT_EQ(m.whispering, true);
        EXPECT_EQ(m.opusPayload.size(), 2u);
    }
    {
        RelayPresenceMessage orig{0, {5.0f, 70.0f, 5.0f}, makeId(8), GroupType::Isolated, true};
        auto                 dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<RelayPresenceMessage>(*dec));
        auto const& m = std::get<RelayPresenceMessage>(*dec);
        EXPECT_EQ(m.groupType, GroupType::Isolated);
        EXPECT_EQ(m.deafened, true);
    }
    {
        AdminMuteNoticeMessage orig{true};
        auto                   dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<AdminMuteNoticeMessage>(*dec));
        EXPECT_EQ(std::get<AdminMuteNoticeMessage>(*dec).forceMuted, true);
    }
    // EntityAudio & StaticAudio
    {
        EntityAudioMessage orig{makeId(42), 12345, {10.5f, 64.0f, -22.25f}, 48.0f, true, {0xAA, 0xBB}};
        auto               dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && isRealtimeAudioMessage(*dec));
        auto const& m = std::get<EntityAudioMessage>(*dec);
        EXPECT_EQ(m.senderId, orig.senderId);
        EXPECT_EQ(m.whispering, true);
    }
    {
        StaticAudioMessage orig{makeId(1), makeId(99), 77, {1, 2, 3}};
        auto               dec = MessageCodec::decode(MessageCodec::encode(orig));
        EXPECT_TRUE(dec && std::holds_alternative<StaticAudioMessage>(*dec));
    }
    // Bad magic / empty rejected
    {
        std::vector<uint8_t> bad = {'X', 'Y', 1, 1};
        EXPECT_TRUE(!MessageCodec::decode(bad).has_value());
        std::vector<uint8_t> empty;
        EXPECT_TRUE(!MessageCodec::decode(empty).has_value());
    }
}

void testOpusRoundTrip() {
    using namespace svc::core;
    using namespace svc::core::codec;

    OpusEncoderWrapper enc;
    OpusDecoderWrapper dec;
    EXPECT_TRUE(enc.isValid());
    EXPECT_TRUE(dec.isValid());

    std::vector<float> sine(AudioConstants::kFrameSamples);
    for (uint32_t i = 0; i < AudioConstants::kFrameSamples; ++i) {
        sine[i] = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 48000.0f);
    }

    auto encoded = enc.encode(sine);
    EXPECT_TRUE(encoded && !encoded->empty());

    auto decoded = dec.decode(*encoded);
    EXPECT_TRUE(decoded && decoded->size() == AudioConstants::kFrameSamples);

    float energy = 0.0f;
    for (float s : *decoded) energy += s * s;
    EXPECT_TRUE(energy > 1.0f);

    // Lose a packet, use its successor for FEC, then decode that same packet normally.
    auto lost = enc.encode(sine);
    auto next = enc.encode(sine);
    EXPECT_TRUE(lost && next);
    if (next) {
        auto recovered = dec.recover(*next);
        EXPECT_TRUE(recovered && recovered->size() == sine.size());
        auto normal = dec.decode(*next);
        EXPECT_TRUE(normal && normal->size() == sine.size());
    }
    auto plc = dec.recover({});
    EXPECT_TRUE(plc && plc->size() == AudioConstants::kFrameSamples);
}

void testJitterBuffer() {
    using namespace svc::core::audio;

    JitterBuffer reordered(2, 4);
    reordered.push(42, {2});
    EXPECT_EQ(reordered.push(41, {1}), PushStatus::Accepted);
    auto first = reordered.pop();
    EXPECT_TRUE(first && first->sequence == 41);
    JitterBuffer jb(2, 4);
    EXPECT_EQ(jb.push(1, {1}), PushStatus::Accepted);
    EXPECT_TRUE(!jb.pop().has_value());

    EXPECT_EQ(jb.push(3, {3}), PushStatus::Accepted);
    auto f1 = jb.pop();
    EXPECT_TRUE(f1 && f1->sequence == 1u && !f1->missing);

    auto f2 = jb.pop();
    EXPECT_TRUE(f2 && f2->sequence == 2u && f2->missing);
    EXPECT_TRUE(f2 && f2->opusPayload == std::vector<uint8_t>{3});

    EXPECT_EQ(jb.push(2, {2}), PushStatus::Late);
    EXPECT_EQ(jb.push(3, {3}), PushStatus::Duplicate);

    auto f3 = jb.pop();
    EXPECT_TRUE(f3 && f3->sequence == 3u && !f3->missing);
    EXPECT_TRUE(!jb.pop());
    using namespace std::chrono_literals;
    auto now = JitterBuffer::Clock::now();
    jb.push(4, {4}, now);
    EXPECT_TRUE(!jb.pop(now + 39ms));
    auto tail = jb.pop(now + 40ms);
    EXPECT_TRUE(tail && !tail->missing && tail->sequence == 4 && jb.empty());
    jb.push(50000, {5});
    auto resumed = jb.pop();
    EXPECT_TRUE(resumed && resumed->sequence == 50000 && !resumed->missing);

    JitterBuffer net(2,16);
    net.push(10,{10},now);
    net.push(12,{12},now);
    EXPECT_TRUE(net.pop(now).has_value());
    EXPECT_TRUE(!net.pop(now,true));
    EXPECT_EQ(net.push(11,{11},now+15ms),PushStatus::Accepted);
    auto late = net.pop(now+15ms,true);
    EXPECT_TRUE(late && !late->missing && late->sequence==11);
    EXPECT_TRUE(net.pop(now+15ms).has_value());
    net.push(15,{15},now+20ms);
    EXPECT_TRUE(!net.pop(now+20ms,true));
    auto gap = net.pop(now+40ms,true);
    EXPECT_TRUE(gap && gap->missing && gap->opusPayload.empty());
    auto fec = net.pop(now+40ms);
    EXPECT_TRUE(fec && fec->missing && fec->opusPayload == std::vector<uint8_t>{15});
    auto successor = net.pop(now+40ms);
    EXPECT_TRUE(successor && successor->sequence==15 && !successor->missing);
    net.push(26,{26},now+80ms);
    auto skip = net.pop(now+80ms);
    EXPECT_TRUE(skip && !skip->missing && skip->sequence==26);
    EXPECT_EQ(net.push(1,{1},now+100ms),PushStatus::Late);
    EXPECT_EQ(net.push(1,{1},now+1s),PushStatus::Accepted);
    EXPECT_TRUE(!net.pop(now+1s));
    auto fresh = net.pop(now+1040ms);
    EXPECT_TRUE(fresh && fresh->sequence==1 && !fresh->missing);
}

void testVadAndNoiseSuppressor() {
    using namespace svc::core;
    using namespace svc::core::audio;

    // VAD test
    VadProcessor vad(-40.0f, 3);
    std::vector<float> silence(AudioConstants::kFrameSamples, 0.0f);
    std::vector<float> loud(AudioConstants::kFrameSamples, 0.25f);

    EXPECT_TRUE(!vad.processFrame(silence));
    EXPECT_TRUE(vad.lastLevelDb() < -100.0f);

    EXPECT_TRUE(vad.processFrame(loud));
    EXPECT_TRUE(vad.lastLevelDb() > -20.0f);
    // Hold frames keep VAD active for 3 silent frames, then drop
    EXPECT_TRUE(vad.processFrame(silence));
    EXPECT_TRUE(vad.processFrame(silence));
    EXPECT_TRUE(vad.processFrame(silence));
    EXPECT_TRUE(!vad.processFrame(silence));

    // Spectral NoiseSuppressor test: feed steady white noise -> verify attenuation after convergence
    NoiseSuppressor ns;
    std::mt19937    rng(12345);
    std::uniform_real_distribution<float> dist(-0.05f, 0.05f);

    float rawNoiseEnergy     = 0.0f;
    float denoisedEnergy     = 0.0f;
    for (int f = 0; f < 40; ++f) {
        std::vector<float> frame(AudioConstants::kFrameSamples);
        for (float& s : frame) s = dist(rng);

        float frameRaw = 0.0f;
        for (float s : frame) frameRaw += s * s;

        ns.processInPlace(frame);

        float frameOut = 0.0f;
        for (float s : frame) frameOut += s * s;

        if (f >= 25) {
            rawNoiseEnergy += frameRaw;
            denoisedEnergy += frameOut;
        }
    }
    EXPECT_TRUE(denoisedEnergy < rawNoiseEnergy * 0.35f);
}

void testSpatialMathAndOrientation() {
    using namespace svc::core;
    using namespace svc::core::audio;

    EXPECT_EQ(computeDistanceAttenuation(0.0f, 48.0f), 1.0f);
    EXPECT_EQ(computeDistanceAttenuation(48.0f, 48.0f), 0.0f);
    EXPECT_TRUE(std::abs(computeDistanceAttenuation(24.0f, 48.0f) - 0.5f) < 1e-5f);

    auto gRight = computeStereoSpatialGains({0, 0, 0}, 0.0f, {-10, 0, 0}, 48.0f);
    EXPECT_TRUE(gRight.right > gRight.left);

    auto gLeft = computeStereoSpatialGains({0, 0, 0}, 0.0f, {10, 0, 0}, 48.0f);
    EXPECT_TRUE(gLeft.left > gLeft.right);

    // Orientation at pitch=0, yaw=0 -> forward=(0,0,1), up=(0,1,0)
    auto ori = computeListenerOrientation(0.0f, 0.0f);
    EXPECT_TRUE(std::abs(ori.forward.z - 1.0f) < 1e-4f);
    EXPECT_TRUE(std::abs(ori.up.y - 1.0f) < 1e-4f);
}

void testAes128Gcm() {
    using namespace svc::core::crypto;

    auto const           key = Aes128Gcm::generateRandomKey();
    std::vector<uint8_t> aad = {1, 2, 3, 4};
    std::vector<uint8_t> msg = {'H', 'e', 'l', 'l', 'o', ' ', 'S', 'V', 'C', '!'};

    auto sealed = Aes128Gcm::encrypt(key, aad, msg);
    EXPECT_TRUE(sealed.has_value());
    EXPECT_EQ(sealed->size(), Aes128Gcm::kNonceBytes + Aes128Gcm::kTagBytes + msg.size());

    auto plain = Aes128Gcm::decrypt(key, aad, *sealed);
    EXPECT_TRUE(plain.has_value());
    EXPECT_EQ(*plain, msg);

    // Tamper ciphertext -> decrypt must fail!
    auto tampered = *sealed;
    tampered.back() ^= 0xFF;
    EXPECT_TRUE(!Aes128Gcm::decrypt(key, aad, tampered).has_value());

    // Wrong AAD -> decrypt must fail!
    std::vector<uint8_t> badAad = {9, 9, 9, 9};
    EXPECT_TRUE(!Aes128Gcm::decrypt(key, badAad, *sealed).has_value());
}

void testUdpEncryptedLoopback() {
    using namespace svc::core;
    using namespace svc::core::crypto;
    using namespace svc::core::protocol;
    using namespace svc::core::transport;

    UdpTransportCore server;
    UdpTransportCore client;

    auto const playerId = makeId(88);
    auto const secret   = Aes128Gcm::generateRandomKey();

    std::atomic<bool> serverAuthed{false};
    std::atomic<bool> serverGotAudio{false};
    std::atomic<bool> clientGotAudio{false};

    EXPECT_TRUE(server.startServer(
        0,
        [&](PlayerId const& pid, VoiceMessage const& msg) {
            if (pid == playerId && std::holds_alternative<MicAudioMessage>(msg)) {
                serverGotAudio.store(true);
                EntityAudioMessage echo;
                echo.senderId       = pid;
                echo.sequenceNumber = std::get<MicAudioMessage>(msg).sequenceNumber;
                echo.position       = {1.0f, 2.0f, 3.0f};
                echo.opusPayload    = std::get<MicAudioMessage>(msg).opusPayload;
                server.sendAudio(pid, echo);
            }
        },
        [&](PlayerId const& pid) {
            if (pid == playerId) serverAuthed.store(true);
        }
    ));

    server.registerClientSecret(playerId, secret);
    uint16_t const port = server.boundPort();
    EXPECT_TRUE(port > 0);

    EXPECT_TRUE(client.startClient(
        "127.0.0.1",
        port,
        playerId,
        secret,
        [&](PlayerId const&, VoiceMessage const& msg) {
            if (std::holds_alternative<EntityAudioMessage>(msg)) {
                auto const& e = std::get<EntityAudioMessage>(msg);
                if (e.sequenceNumber == 777 && e.opusPayload.size() == 3) {
                    clientGotAudio.store(true);
                }
            }
        }
    ));

    for (int i = 0; i < 50 && !client.isClientAuthenticated(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(serverAuthed.load());
    EXPECT_TRUE(client.isClientAuthenticated());
    EXPECT_TRUE(server.isPeerAuthenticated(playerId));

    MicAudioMessage mic{777, false, {0x11, 0x22, 0x33}};
    EXPECT_TRUE(client.sendAudio(kNullUuid, mic));

    for (int i = 0; i < 50 && !clientGotAudio.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(serverGotAudio.load());
    EXPECT_TRUE(clientGotAudio.load());

    client.stop();
    server.stop();
}

void testServerManagerAndPublicApi() {
    using namespace svc::core;
    using namespace svc::core::protocol;
    using namespace svc::core::routing;
    using namespace svc::server;

    MockTransport      transport;
    ServerVoiceManager mgr(transport);
    setActiveServerVoiceManager(&mgr);

    auto const p1 = makeId(1);
    auto const p2 = makeId(2);

    mgr.setNameResolver([&](PlayerId const& id) { return id == p1 ? "Alice" : "Bob"; });

    mgr.onMessage(p1, PlayerStateMessage{});
    mgr.onMessage(p1, HelloMessage{AudioConstants::kProtocolVersion + 1, Capabilities::kAllV1});
    EXPECT_TRUE(!mgr.getSession(p1) && transport.sent.empty());
    mgr.onMessage(p1, HelloMessage{1, Capabilities::kAllV1});
    mgr.onMessage(p2, HelloMessage{1, Capabilities::kAllV1});
    mgr.updatePlayerSnapshots({
        {p1, 0, {0, 64, 0}},
        {p2, 0, {10, 64, 0}},
    });

    EXPECT_TRUE(svc::api::VoiceApi::isAvailable());
    EXPECT_EQ(svc::api::VoiceApi::getConnectedPlayers().size(), 2u);
    EXPECT_EQ(svc::api::VoiceApi::getPlayerStatus(p1).playerName, "Alice");

    transport.clear();
    EXPECT_TRUE(!mgr.openSettingsPanel(p1));
    mgr.onMessage(p1, HelloMessage{1, Capabilities::kAllV1 | Capabilities::kSettingsPanel});
    EXPECT_TRUE(mgr.openSettingsPanel(p1));
    EXPECT_TRUE(!mgr.openSettingsPanel(p1,UiMenuKind::Groups));
    mgr.onMessage(p1, HelloMessage{1, Capabilities::kAllV1 | Capabilities::kSettingsPanel | Capabilities::kDetailPanel});
    EXPECT_TRUE(mgr.openSettingsPanel(p1,UiMenuKind::Groups));
    EXPECT_TRUE(!transport.sent.empty() && std::holds_alternative<UiRequestMessage>(transport.sent.back().msg));
    mgr.onMessage(p1, HelloMessage{});
    EXPECT_TRUE(!mgr.openSettingsPanel(p1));
    for (auto const& packet : transport.sent) EXPECT_EQ(packet.peerId, p1);
    transport.clear();
    mgr.onMessage(p1, PlayerStateMessage{});
    EXPECT_TRUE(transport.sent.empty());

    ServerConfig relayConfig;
    relayConfig.transportMode = "relay";
    ServerVoiceManager relayOnly(transport, relayConfig);
    relayOnly.onMessage(p1, HelloMessage{});
    relayOnly.onMessage(p2, HelloMessage{});
    relayOnly.updatePlayerSnapshots({{p1, 0, {}}, {p2, 0, {}}});
    transport.clear();
    relayOnly.onMessage(p1, MicAudioMessage{1, false, {1}});
    EXPECT_TRUE(transport.sent.empty());

    // Speak listener via Public API
    int            speakEvents = 0;
    uint64_t const h           = svc::api::VoiceApi::onPlayerSpeak([&](svc::api::UuidBytes const& id, bool, std::size_t) {
        if (id == p1) ++speakEvents;
    });

    transport.clear();
    mgr.onMessage(p1, MicAudioMessage{1, false, {0xDE, 0xAD}});
    EXPECT_EQ(speakEvents, 1);
    EXPECT_EQ(transport.sent.size(), 1u);
    EXPECT_EQ(transport.sent[0].peerId, p2);

    // OP force mute via Public API blocks audio
    EXPECT_TRUE(svc::api::VoiceApi::setForceMuted(p1, true));
    EXPECT_TRUE(svc::api::VoiceApi::isForceMuted(p1));
    transport.clear();
    mgr.onMessage(p1, MicAudioMessage{2, false, {0xBE, 0xEF}});
    EXPECT_EQ(transport.sent.size(), 0u);

    // Custom positional Opus broadcast via Public API
    std::vector<uint8_t> customOpus = {0x42, 0x43};
    svc::api::VoiceApi::broadcastPositionalOpus(makeId(99), 0, {5, 64, 0}, 32.0f, 1, customOpus);
    EXPECT_EQ(transport.sent.size(), 2u);

    // Group creation + join + leave
    EXPECT_TRUE(mgr.createGroupForPlayer(p1, "Builders", GroupType::Normal, "secret"));
    auto const groups = mgr.getAllGroups();
    EXPECT_EQ(groups.size(), 1u);
    EXPECT_TRUE(!mgr.joinGroupForPlayer(p2, groups[0].id, "wrong"));
    EXPECT_TRUE(mgr.joinGroupForPlayer(p2, groups[0].id, "secret"));
    EXPECT_EQ(mgr.getGroupMemberCount(groups[0].id), 2u);

    mgr.leaveGroupForPlayer(p1);
    mgr.leaveGroupForPlayer(p2);
    EXPECT_EQ(mgr.getAllGroups().size(), 0u);

    // Switching groups must take effect without waiting for the next position tick.
    EXPECT_TRUE(mgr.setForceMuted(p1, false));
    EXPECT_TRUE(mgr.createGroupForPlayer(p1, "First", GroupType::Isolated, ""));
    EXPECT_TRUE(mgr.createGroupForPlayer(p1, "Second", GroupType::Isolated, ""));
    EXPECT_EQ(mgr.getAllGroups().size(), 1u);
    transport.clear();
    mgr.onMessage(p1, MicAudioMessage{3, false, {1}});
    EXPECT_TRUE(transport.sent.empty());
    auto const second = mgr.getSession(p1)->state.groupId;
    EXPECT_TRUE(mgr.createGroupForPlayer(p2, "Third", GroupType::Normal, ""));
    EXPECT_TRUE(mgr.joinGroupForPlayer(p2, second, ""));
    EXPECT_EQ(mgr.getAllGroups().size(), 1u);
    transport.clear();
    mgr.onMessage(p1, MicAudioMessage{4, false, {1}});
    EXPECT_TRUE(transport.sent.size() == 1 && std::holds_alternative<StaticAudioMessage>(transport.sent[0].msg));
    mgr.sendPlayerVolumeOverride(p1, p2, 0.35f, true);
    EXPECT_TRUE(mgr.getPlayerVolumeOverride(p1, p2).localMuted);
    EXPECT_EQ(mgr.getPlayerVolumeOverride(p1, p2).volume, 0.35f);
    EXPECT_TRUE(!mgr.getPlayerVolumeOverride(p2, p1).localMuted);
    ClientSettingsSyncMessage disabled;
    disabled.deafened = true;
    mgr.applyClientSettingsFromServer(p2, disabled);
    transport.clear();
    mgr.onMessage(p1, MicAudioMessage{5, false, {1}});
    EXPECT_TRUE(transport.sent.empty());
    mgr.onPlayerDisconnected(p1);
    mgr.onPlayerDisconnected(p2);
    EXPECT_TRUE(mgr.getAllGroups().empty());
    EXPECT_TRUE(!mgr.getPlayerVolumeOverride(p1, p2).localMuted);

    svc::api::VoiceApi::unregisterListener(h);
    setActiveServerVoiceManager(nullptr);
}

void testMixedAudioBatches() {
    using namespace svc::core;
    using namespace svc::core::routing;
    using namespace svc::core::protocol;
    VoiceRouterCore router;
    auto group = makeId(10);
    router.setGroup({group, "open", GroupType::Open, false});
    PlayerSnapshot speaker{makeId(1), 0, {}};
    speaker.groupId = group;
    std::vector<PlayerSnapshot> listeners{speaker, {makeId(2), 0, {1,0,0}}, {makeId(3), 1, {}},
        {makeId(4), 0, {2,0,0}}, {makeId(5), 0, {100,0,0}}, {makeId(6), 0, {}}, {makeId(7), 1, {}}};
    listeners[2].groupId = group;
    listeners[5].disabled = true;
    MicAudioMessage mic{9, true, {1,2,3}};
    auto batches = router.routeAudio(speaker, mic, listeners);
    EXPECT_EQ(batches.size(), 2u);
    size_t groups = 0, nearby = 0;
    for (auto const& batch : batches) {
        if (auto a = std::get_if<StaticAudioMessage>(&batch.message)) {
            ++groups;
            EXPECT_TRUE(batch.recipients == std::vector<PlayerId>{makeId(3)});
            EXPECT_TRUE(a->groupId == group && a->sequenceNumber == 9 && a->opusPayload == mic.opusPayload);
        } else if (auto entity = std::get_if<EntityAudioMessage>(&batch.message)) {
            ++nearby;
            EXPECT_TRUE((batch.recipients == std::vector<PlayerId>{makeId(2),makeId(4)}));
            EXPECT_TRUE(entity->whispering && entity->maxDistance == router.config().whisperDistance);
            EXPECT_TRUE(entity->sequenceNumber == 9 && entity->opusPayload == mic.opusPayload);
        }
    }
    EXPECT_TRUE(groups == 1 && nearby == 1);
}

void testExternalRelayServerEndToEnd() {
    using namespace svc::core;
    using namespace svc::core::crypto;
    using namespace svc::core::protocol;
    using namespace svc::core::transport;
    using namespace svc::relay;

    std::string const masterSecret = "synthetic-test-relay-secret-00000001";

    RelayConfig cfg;
    cfg.bindPort         = 0; // ephemeral port
    cfg.masterSecret     = masterSecret;
    cfg.maxVoiceDistance = 48.0f;
    cfg.whisperDistance  = 16.0f;
    cfg.groupsEnabled    = true;

    RelayServer relay(cfg);
    EXPECT_TRUE(relay.start());
    uint16_t const port = relay.boundPort();
    EXPECT_TRUE(port > 0);

    auto const idA = makeId(11);
    auto const idB = makeId(22);

    // Keys derived statelessly (exact same derivation BDS performs without contacting the relay!)
    auto const keyA = Aes128Gcm::deriveSessionKey(masterSecret, idA);
    auto const keyB = Aes128Gcm::deriveSessionKey(masterSecret, idB);
    EXPECT_TRUE(keyA != keyB);

    UdpTransportCore clientA;
    UdpTransportCore clientB;

    std::atomic<int> gotProximity{0};
    std::atomic<int> gotGroup{0};

    EXPECT_TRUE(clientA.startClient("127.0.0.1", port, idA, keyA, [](PlayerId const&, VoiceMessage const&) {}));
    EXPECT_TRUE(clientB.startClient(
        "127.0.0.1",
        port,
        idB,
        keyB,
        [&](PlayerId const&, VoiceMessage const& msg) {
            if (auto const* e = std::get_if<EntityAudioMessage>(&msg)) {
                if (e->senderId == idA && e->sequenceNumber == 101) ++gotProximity;
            } else if (auto const* s = std::get_if<StaticAudioMessage>(&msg)) {
                if (s->senderId == idA && s->sequenceNumber == 202) ++gotGroup;
            }
        }
    ));

    for (int i = 0; i < 50 && (!clientA.isClientAuthenticated() || !clientB.isClientAuthenticated()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(clientA.isClientAuthenticated());
    EXPECT_TRUE(clientB.isClientAuthenticated());

    // B registers presence nearby at (10, 64, 0)
    EXPECT_TRUE(clientB.sendAudio(kNullUuid, RelayPresenceMessage{0, {10.0f, 64.0f, 0.0f}, kNullUuid, GroupType::Normal, false}));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));

    // A speaks at (0, 64, 0) -> B receives EntityAudio directly from Relay!
    EXPECT_TRUE(clientA.sendAudio(kNullUuid, RelayAudioMessage{101, 0, {0.0f, 64.0f, 0.0f}, kNullUuid, GroupType::Normal, false, false, {0xAA, 0xBB}}));
    for (int i = 0; i < 50 && gotProximity.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(gotProximity.load(), 1);

    // Move B to another dimension & join same group -> receives StaticAudio!
    auto const grp = makeId(77);
    EXPECT_TRUE(clientB.sendAudio(kNullUuid, RelayPresenceMessage{1, {999.0f, 64.0f, 999.0f}, grp, GroupType::Normal, false}));
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    EXPECT_TRUE(clientA.sendAudio(kNullUuid, RelayAudioMessage{202, 0, {0.0f, 64.0f, 0.0f}, grp, GroupType::Normal, false, false, {0xCC, 0xDD}}));
    for (int i = 0; i < 50 && gotGroup.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(gotGroup.load(), 1);

    // Both the control flag and the transport state are needed for relay readiness.
    MockTransport control;
    svc::server::ServerConfig config;
    config.transportMode = "relay";
    config.relayMasterSecret = masterSecret;
    svc::server::ServerVoiceManager bds(control, config);
    bds.onMessage(idA, HelloMessage{});
    EXPECT_TRUE(!control.sent.empty() &&
        (std::get<WelcomeMessage>(control.sent.front().msg).capabilities & Capabilities::kRelayRequired));

    // Drop the relay, keep both clients running and recover on the same port.
    relay.stop();
    for (int i = 0; i < 160 && (clientA.isClientAuthenticated() || clientB.isClientAuthenticated()); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_TRUE(!clientA.isClientAuthenticated() && !clientB.isClientAuthenticated());
    cfg.bindPort = port;
    RelayServer recovered(cfg);
    EXPECT_TRUE(recovered.start());
    for (int i = 0; i < 80 && (!clientA.isClientAuthenticated() || !clientB.isClientAuthenticated()); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_TRUE(clientA.isClientAuthenticated() && clientB.isClientAuthenticated());
    EXPECT_TRUE(clientB.sendAudio(kNullUuid, RelayPresenceMessage{}));
    for (int i = 0; i < 50 && recovered.activePeerCount() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    RelayAudioMessage resumed{};
    resumed.sequenceNumber = 101;
    resumed.opusPayload = {0xAA};
    EXPECT_TRUE(clientA.sendAudio(kNullUuid, resumed));
    for (int i = 0; i < 50 && gotProximity.load() < 2; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_EQ(gotProximity.load(), 2);

    clientA.stop();
    clientB.stop();
    relay.stop();
}

} // namespace

int main() {
#ifdef SVC_MANUAL_AUDIO
    {
        using namespace svc::client;
        auto dir = std::filesystem::temp_directory_path() / ("befm-input-" + std::to_string(std::random_device{}()));
        if (std::filesystem::create_directory(dir)) {
            ClientConfig cfg;
            cfg.inputDevice = "NVIDIA Broadcast";
            ClientVoiceManager::saveConfig(dir, cfg);
            auto saved = ClientVoiceManager::loadConfig(dir);
            EXPECT_EQ(saved.inputDevice, cfg.inputDevice);
            std::filesystem::remove(dir / "client_config.json");
            std::filesystem::remove(dir);
        } else {
            EXPECT_TRUE(false);
        }
    }
    testDetailsAndPushToTalk();
    svc::core::transport::LinkQuality link;
    link.record(-1);
    EXPECT_EQ(link.bitrate(32000),32000u);
    for (int i=0; i<3; ++i) link.record(10);
    EXPECT_EQ(link.loss(),25);
    EXPECT_EQ(link.bitrate(32000),19200u);
    EXPECT_EQ(link.bitrate(8000),8000u);
    link.record(20);
    EXPECT_EQ(link.bitrate(32000),25600u);
    for (int i=0;i<16;++i) link.record(12);
    EXPECT_EQ(link.loss(),0);
    EXPECT_EQ(link.bitrate(32000),32000u);
    testEcho();
    using svc::client::hud::gameUsesEnglishUi;
    using svc::client::hud::nextUiLanguage;
    EXPECT_TRUE(!gameUsesEnglishUi("ja_JP") && !gameUsesEnglishUi("ja-JP") && !gameUsesEnglishUi("ja"));
    EXPECT_TRUE(gameUsesEnglishUi("en_GB") && gameUsesEnglishUi("de_DE") && gameUsesEnglishUi(""));
    for (bool en : {true,false}) {
        auto first = nextUiLanguage("auto",en);
        auto second = nextUiLanguage(first,en);
        EXPECT_TRUE(first != second && nextUiLanguage(second,en) == "auto");
    }
    testAutomaticGain();
    testClientAudioAndHud();
    testSpatialPlayback();
    char driver[16]{};
    size_t required = 0;
    if (getenv_s(&required, driver, sizeof(driver), "ALSOFT_DRIVERS") == 0 && std::string(driver) == "null") {
        testOpenALNullOutput();
    }
#endif
    testProtocolCodecAllMessages();
    testOpusRoundTrip();
    testJitterBuffer();
    testVadAndNoiseSuppressor();
    testSpatialMathAndOrientation();
    testAes128Gcm();
    testUdpEncryptedLoopback();
    testServerManagerAndPublicApi();
    testMixedAudioBatches();
    testExternalRelayServerEndToEnd();

    if (g_failures == 0) {
        std::cout << "[PASS] All BeFM unit tests passed!\n";
        return EXIT_SUCCESS;
    }
    std::cerr << "[FAIL] " << g_failures << " assertion(s) failed.\n";
    return EXIT_FAILURE;
}
