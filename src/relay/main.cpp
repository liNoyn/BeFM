#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <nlohmann/json.hpp>
#include <thread>

#include "relay/RelayServer.h"

namespace {

std::atomic<bool> g_stop{false};

void onSignal(int) { g_stop.store(true); }

std::optional<svc::relay::RelayConfig> loadOrCreateConfig(std::filesystem::path const& path) {
    svc::relay::RelayConfig cfg;
    try {
        if (std::filesystem::exists(path)) {
            std::ifstream ifs(path);
            auto          j      = nlohmann::json::parse(ifs);
            int const port = j.value("bindPort", static_cast<int>(cfg.bindPort));
            if (port < 1 || port > 65535) return std::nullopt;
            cfg.bindPort = static_cast<uint16_t>(port);
            cfg.masterSecret     = j.value("masterSecret", cfg.masterSecret);
            cfg.maxVoiceDistance = j.value("maxVoiceDistance", cfg.maxVoiceDistance);
            cfg.whisperDistance  = j.value("whisperDistance", cfg.whisperDistance);
            cfg.groupsEnabled    = j.value("groupsEnabled", cfg.groupsEnabled);
            cfg.maxPacketsPerSec = j.value("maxPacketsPerSec", cfg.maxPacketsPerSec);
        } else {
            nlohmann::json j = {
                {"bindPort", cfg.bindPort},
                {"masterSecret", cfg.masterSecret},
                {"maxVoiceDistance", cfg.maxVoiceDistance},
                {"whisperDistance", cfg.whisperDistance},
                {"groupsEnabled", cfg.groupsEnabled},
                {"maxPacketsPerSec", cfg.maxPacketsPerSec},
            };
            std::ofstream ofs(path);
            ofs << j.dump(2);
            if (!ofs) return std::nullopt;
            std::cout << "[BeFM-Relay] Created default config: " << path.string() << "\n";
        }
    } catch (std::exception const&) {
        return std::nullopt;
    }
    if ((cfg.masterSecret.size() < 32 || cfg.masterSecret.find_first_not_of(" \t\r\n") == std::string::npos))
        return std::nullopt;
    return cfg;
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);

    std::filesystem::path configPath = (argc > 1) ? std::filesystem::path(argv[1]) : std::filesystem::path("relay_config.json");
    auto const loaded = loadOrCreateConfig(configPath);
    if (!loaded) {
        std::cerr << "[BeFM-Relay] Check bindPort and set masterSecret to a random secret of at least 32 bytes.\n";
        return 1;
    }
    auto const& cfg = *loaded;

    svc::relay::RelayServer server(cfg);
    if (!server.start()) {
        std::cerr << "[BeFM-Relay] Failed to bind UDP port " << cfg.bindPort << "\n";
        return 1;
    }

    std::cout << "[BeFM-Relay] External Voice Relay listening on UDP port " << server.boundPort() << "\n"
              << "[BeFM-Relay] Max voice distance: " << cfg.maxVoiceDistance
              << " | Whisper distance: " << cfg.whisperDistance << "\n"
              << "[BeFM-Relay] Press Ctrl+C to stop.\n";

    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }

    std::cout << "[BeFM-Relay] Shutting down...\n";
    server.stop();
    return 0;
}
