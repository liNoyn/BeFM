#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>
#include <random>
#include <thread>
#include <windows.h>
#include <nlohmann/json.hpp>
#include "client/ClientVoiceManager.h"
#include "server/ServerVoiceManager.h"
#include "core/protocol/MessageCodec.h"
#include "core/transport/UdpTransportCore.h"

namespace {
using namespace svc;
using namespace core;
using namespace core::protocol;
using namespace std::chrono;
using Clock = steady_clock;
constexpr int players = 40;
constexpr int wireOverhead = 20 + 8 + 17 + 12 + 16; // IPv4, UDP, header, nonce, tag
using Times = std::vector<std::atomic<int64_t>>;
int64_t micros() { return duration_cast<microseconds>(Clock::now().time_since_epoch()).count(); }
PlayerId id(int i) { PlayerId p{}; p[0] = static_cast<uint8_t>(i+1); return p; }

struct Link : shared::IVoiceTransport {
    void setMessageHandler(MessageHandler) override {}
    void clearMessageHandler() override {}
};
struct Control : Link {
    client::ClientVoiceManager* clients[players]{};
    uint64_t controlBytes = 0, audioBytes = 0, audioPackets = 0;
    void send(PlayerId const& to, VoiceMessage const& msg) override {
        auto size = MessageCodec::encode(msg).size();
        if (isRealtimeAudioMessage(msg)) {
            audioBytes += size;
            ++audioPackets;
        } else {
            controlBytes += size;
            clients[to[0]-1]->onMessage({},msg);
        }
    }
};
struct Peer : Link {
    PlayerId me;
    server::ServerVoiceManager& bds;
    Times& times;
    int frames, zone;
    uint64_t uploaded = 0, downloaded = 0, sent = 0, bad = 0, failed = 0;
    std::vector<int64_t> delays;
    std::vector<bool> seen;
    transport::UdpTransportCore udp;
    client::ClientVoiceManager manager;
    Peer(int i, server::ServerVoiceManager& server, Times& t, int count, int nearby)
        : me(id(i)), bds(server), times(t), frames(count), zone(nearby),
          seen(t.size()), manager(*this, [] {
              client::ClientConfig c;
              c.noiseSuppression = false;
              return c;
          }()) {
        manager.setUdpConnectCallback([this](UdpAuthInfoMessage const& info, PlayerId const&) {
            if (!udp.startClient("127.0.0.1", info.udpPort, me, info.secret,
                [this](PlayerId const&, VoiceMessage const& msg) {
                    auto now = micros();
                    auto a = std::get_if<EntityAudioMessage>(&msg);
                    if (!a || a->senderId == me || (a->senderId[0]-1)/zone != (me[0]-1)/zone ||
                        !a->sequenceNumber || a->sequenceNumber > unsigned(frames)) { ++bad; return; }
                    size_t k = (a->senderId[0]-1)*frames + a->sequenceNumber-1;
                    if (k >= seen.size() || seen[k] || !times[k].load()) { ++bad; return; }
                    seen[k] = true;
                    delays.push_back(now-times[k].load());
                    downloaded += MessageCodec::encode(msg).size()+wireOverhead;
                })) throw std::runtime_error("UDP init failed");
        });
    }
    bool isUdpEnabled() const noexcept override { return udp.isRunning(); }
    svc::core::transport::LinkQuality quality() const override { return udp.quality(); }
    bool isUdpClientReady() const noexcept override { return udp.isClientAuthenticated(); }
    void send(PlayerId const&, VoiceMessage const& msg) override {
        if (auto a = std::get_if<RelayAudioMessage>(&msg)) {
            times.at((me[0]-1)*frames + a->sequenceNumber-1).store(micros());
            ++sent;
        } else if (!std::holds_alternative<RelayPresenceMessage>(msg)) {
            if (std::holds_alternative<MicAudioMessage>(msg)) ++sent;
            bds.onMessage(me,msg);
            return;
        }
        if (!udp.sendAudio({},msg)) ++failed;
        else uploaded += MessageCodec::encode(msg).size()+wireOverhead;
    }
};
}

int main() {
    nlohmann::json input;
    std::cin >> input;
    int speakers=input.at("speakers"), secondsToRun=input.at("seconds"), zone=input.at("zone");
    if (speakers<0 || speakers>players || secondsToRun<1 || secondsToRun>900 || (zone!=40 && zone!=10)) return 2;
    int frames=secondsToRun*50;
    server::ServerConfig cfg;
    cfg.transportMode = input.at("mode").get<std::string>();
    cfg.enableDtx = input.value("dtx",true);
    cfg.udpPort = input.at("port");
    cfg.udpPublicHost="127.0.0.1";
    cfg.relayMasterSecret=input.at("key").get<std::string>();
    bool relay=cfg.transportMode=="relay";
    Control control;
    server::ServerVoiceManager bds(control,cfg);
    Times times(players*frames);
    std::vector<std::unique_ptr<Peer>> peers;
    std::vector<routing::PlayerSnapshot> positions;
    for(int i=0;i<players;++i) {
        auto& p=*peers.emplace_back(std::make_unique<Peer>(i,bds,times,frames,zone));
        control.clients[i]=&p.manager;
        p.manager.onJoinLevel(id(i));
        Vec3f pos{float((i/zone)*100+i%zone%5),64,float(i%zone/5)};
        p.manager.updateListenerPose({pos,0,0});
        positions.push_back({id(i),0,pos});
    }
    bds.updatePlayerSnapshots(positions);
    for(int i=0;i<300;++i) {
        if(std::all_of(peers.begin(),peers.end(),[](auto& p){return p->manager.isConnected();})) break;
        std::this_thread::sleep_for(10ms);
    }
    for(auto& p:peers) {
        if (!p->manager.isConnected()) { std::cerr<<"Connection failed\n";return 3; }
        for(int j=0;j<10;++j) p->manager.onTick();
    }
    std::this_thread::sleep_for(200ms);
    for(auto& p:peers) p->uploaded=0;
    for(int i=0;i<speakers;++i) peers[i]->manager.onKeyInput('V',true);
    auto joinBytes=control.controlBytes;
    std::mt19937 rand(2026);
    std::array<std::array<float,960>,50> waves{};
    int n=0;
    for(auto& wave:waves) for(float& sample:wave) {
        double t=n++/48000.;
        sample=float(.25*sin(900*t+3*sin(40*t))+.08*sin(3000*t)+.04*(double(rand())/rand.max()-.5));
    }
    timeBeginPeriod(1);
    std::cout<<"READY"<<std::endl;
    auto start=Clock::now();
    int late=0, ticks=0;
    for(int f=0;f<frames;++f) {
        auto due=start+20ms*f;
        std::this_thread::sleep_until(due);
        late+=Clock::now()>due+20ms;
        while(ticks*50<=f*20) {
            for(auto& p:peers) p->manager.onTick();
            ++ticks;
        }
        for(int i=0;i<speakers;++i) peers[i]->manager.manualAudio().onCaptureSamples(waves[(f+i)%50].data(),960);
    }
    std::this_thread::sleep_until(start+20ms*frames);
    double elapsed=duration<double>(Clock::now()-start).count();
    timeEndPeriod(1);
    std::cout<<"END"<<std::endl;
    std::this_thread::sleep_for(600ms);
    std::vector<std::thread> stops;
    for(auto& p:peers) stops.emplace_back([q=p.get()]{q->udp.stop();});
    for(auto& t:stops)t.join();
    uint64_t sent=0, up=0, down=0, bad=0, failed=0;
    std::vector<int64_t> delays;
    for(auto& p:peers) {
        sent+=p->sent; up+=p->uploaded; down+=p->downloaded; bad+=p->bad; failed+=p->failed;
        delays.insert(delays.end(),p->delays.begin(),p->delays.end());
    }
    std::sort(delays.begin(),delays.end());
    auto pct=[&](int q){return delays.empty()?0.:delays[(delays.size()-1)*q/100]/1000.;};
    uint64_t expected=sent*(zone-1);
    uint64_t got=relay?delays.size():control.audioPackets;
    nlohmann::json result={{"dtx",cfg.enableDtx},{"mode",cfg.transportMode},{"players",players},{"zone",zone},{"speakers",speakers},
        {"seconds",elapsed},{"late_frames",late},{"sent",sent},{"expected",expected},{"received",got},
        {"missing",expected-got},{"invalid",bad},{"send_errors",failed},{"p95_ms",pct(95)},{"p99_ms",pct(99)},
        {"bds_join_B",joinBytes},{"bds_control_B",control.controlBytes-joinBytes},{"bds_audio_B",control.audioBytes},
        {"udp_in_B",up},{"udp_out_B",down}};
    if (relay) {
        int measured = 0;
        for (auto& p:peers) if (p->quality().samples >= 4) ++measured;
        result["clients_with_four_probes"] = measured;
    }
    std::cout<<result.dump()<<std::endl;
}
