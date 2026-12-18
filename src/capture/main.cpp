#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>
#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string_view>
#include <nlohmann/json.hpp>
#include "capture/CaptureFrame.h"

namespace {
std::optional<std::string> inputPreference(std::filesystem::path const& file) {
    if (!file.is_absolute()) return std::nullopt;
    std::ifstream in(file);
    if (!in) return std::nullopt;
    auto config = nlohmann::json::parse(in, nullptr, false);
    if (!config.is_object()) return std::nullopt;
    auto it = config.find("inputDevice");
    if (it == config.end()) return std::string{};
    if (!it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

struct Capture {
    HANDLE pipe;
    svc::capture::Frame frame{};
    size_t used{};
};

void receive(ma_device* device, void*, void const* input, ma_uint32 count) {
    if (!input) return;
    auto& cap = *static_cast<Capture*>(device->pUserData);
    auto* pcm = static_cast<float const*>(input);
    while (count) {
        if (!cap.used) cap.frame.startedMs = GetTickCount64();
        auto const n = std::min<size_t>(count, std::size(cap.frame.samples) - cap.used);
        std::copy_n(pcm, n, cap.frame.samples + cap.used);
        pcm += n;
        count -= static_cast<ma_uint32>(n);
        cap.used += n;
        if (cap.used == std::size(cap.frame.samples)) {
            DWORD written{};
            if (!WriteFile(cap.pipe, &cap.frame, sizeof(cap.frame), &written, nullptr)
                || written != sizeof(cap.frame)) ExitProcess(4);
            cap.used = 0;
        }
    }
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    bool const list = argc == 2 && std::wstring_view(argv[1]) == L"--list";
    if (!list && argc != 3) return 1;
    ma_context context{};
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) return 5;
    ma_device_info* devices = nullptr;
    ma_uint32 count = 0;
    if (ma_context_get_devices(&context, nullptr, nullptr, &devices, &count) != MA_SUCCESS) return 5;
    if (list) {
        for (ma_uint32 i = 0; i < count; ++i)
            std::cout << (devices[i].isDefault ? "* " : "  ") << devices[i].name << "\n";
        ma_context_uninit(&context);
        return 0;
    }
    auto preference = inputPreference(argv[2]);
    if (!preference) return 6;
    std::optional<ma_device_id> selected;
    for (ma_uint32 i = 0; i < count; ++i) {
        auto const& info = devices[i];
        bool match = preference->empty() ? info.isDefault != 0
            : std::string_view(info.name).find(*preference) != std::string_view::npos;
        if (!match) continue;
        if (selected) return 7; // Do not pick an arbitrary input for an ambiguous name.
        selected = info.id;
    }
    if (!selected) return 7;
    wchar_t* end{};
    errno = 0;
    auto value = std::wcstoull(argv[1], &end, 10);
    if (errno || end == argv[1] || *end || !value) return 1;
    Capture cap{reinterpret_cast<HANDLE>(value)};
    if (GetFileType(cap.pipe) != FILE_TYPE_PIPE) return 1;

    ma_device device{};
    auto cfg = ma_device_config_init(ma_device_type_capture);
    cfg.capture.pDeviceID = &*selected;
    cfg.capture.format = ma_format_f32;
    cfg.capture.channels = svc::core::AudioConstants::kChannels;
    cfg.sampleRate = svc::core::AudioConstants::kSampleRate;
    cfg.periodSizeInFrames = svc::core::AudioConstants::kFrameSamples;
    cfg.dataCallback = receive;
    cfg.pUserData = &cap;
    if (ma_device_init(&context, &cfg, &device) != MA_SUCCESS) return 2;
    if (ma_device_start(&device) != MA_SUCCESS) return 3;
    // The parent owns the job. A lost reader also ends capture on the next write.
    while (ma_device_is_started(&device)) Sleep(250);
    ma_device_uninit(&device);
    ma_context_uninit(&context);
    return 0;
}
