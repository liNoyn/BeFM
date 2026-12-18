#ifndef SVC_MANUAL_AUDIO
#include "client/audio/AudioEngine.h"
#include "capture/CaptureFrame.h"

#include <windows.h>
#include <filesystem>
#include <chrono>
#include <string>
#include <thread>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace svc::client::audio {
namespace {
struct Handle {
    HANDLE value{};
    ~Handle() { if (value) CloseHandle(value); }
};

// Restrict inheritance to the one pipe writer. The job also closes the mic
// when the game exits unexpectedly, even if device initialization never returns.
bool launch(HANDLE writer, HANDLE job, Handle& process, std::filesystem::path const& configFile) {
    if (!configFile.is_absolute()) return false;
    wchar_t path[32768];
    auto len = GetModuleFileNameW(reinterpret_cast<HMODULE>(&__ImageBase), path, std::size(path));
    if (!len || len == std::size(path)) return false;
    auto exe = std::filesystem::path(path).parent_path() / L"BeFM-Capture.exe";
    auto cmd = L"\"" + exe.wstring() + L"\" " + std::to_wstring(reinterpret_cast<uintptr_t>(writer))
             + L" \"" + configFile.native() + L"\"";

    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) return false;

    SIZE_T size{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> memory(size);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(memory.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size)) return false;
    PROCESS_INFORMATION pi{};
    bool ok = UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                        &writer, sizeof(writer), nullptr, nullptr)
        && CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                          CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                          nullptr, nullptr, &startup.StartupInfo, &pi);
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    if (!ok) return false;
    process.value = pi.hProcess;
    Handle thread{pi.hThread};
    if (!AssignProcessToJobObject(job, pi.hProcess) || ResumeThread(pi.hThread) == DWORD(-1)) {
        TerminateProcess(pi.hProcess, 1);
        return false;
    }
    return true;
}
} // namespace

void AudioEngine::runCapture(std::stop_token stop) {
    using namespace std::chrono_literals;
    // Back off when a device is absent. A successful session restores the fast
    // retry budget, so a second unplug never requires a world reload.
    constexpr int delaysMs[] = {500, 2000, 5000, 15000, 30000, 60000};
    size_t failures = 0;
    while (!stop.stop_requested()) {
        captureStarting_.store(true);
        resetCapture_.store(true);
        bool stable = captureSession(stop);
        captureStarting_.store(false);
        if (stable) failures = 0;
        auto delay = delaysMs[failures];
        if (failures + 1 < std::size(delaysMs)) ++failures;
        for (int elapsed = 0; elapsed < delay && !stop.stop_requested(); elapsed += 25) {
            if (retryRequested_.exchange(false)) { failures = 0; break; }
            std::this_thread::sleep_for(25ms);
        }
    }
}

bool AudioEngine::captureSession(std::stop_token stop) {
    Handle reader, process, job{CreateJobObjectW(nullptr, nullptr)};
    {
        Handle writer;
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        if (!job.value || !CreatePipe(&reader.value, &writer.value, &sa, 4 * sizeof(capture::Frame))
            || !SetHandleInformation(reader.value, HANDLE_FLAG_INHERIT, 0)
            || !launch(writer.value, job.value, process, configFile_)) return false;
    }

    int goodFrames = 0;
    auto deadline = GetTickCount64() + 12000;
    auto acceptAfter = GetTickCount64();
    while (!stop.stop_requested() && GetTickCount64() < deadline) {
        DWORD available{};
        if (!PeekNamedPipe(reader.value, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available < sizeof(capture::Frame)) {
            if (WaitForSingleObject(process.value, 4) != WAIT_TIMEOUT) break;
            continue;
        }
        capture::Frame frame;
        DWORD bytes{};
        if (!ReadFile(reader.value, &frame, sizeof(frame), &bytes, nullptr) || bytes != sizeof(frame)) break;
        auto now = GetTickCount64();
        deadline = now + 3000;
        if (goodFrames < 100) ++goodFrames;
        captureReady_.store(true);
        captureStarting_.store(false);
        // Never feed samples queued before a PTT or local test transition into the new mode.
        if (resetCapture_.load()) {
            acceptAfter = now;
            onCaptureSamples(frame.samples, 0);
        }
        if (frame.startedMs > acceptAfter && now - frame.startedMs < 120)
            onCaptureSamples(frame.samples, static_cast<uint32_t>(std::size(frame.samples)));
    }
    captureReady_.store(false);
    vadTriggered_.store(false);
    lastMicLevelDb_.store(-120.0f);
    return goodFrames >= 100;
}
} // namespace svc::client::audio
#endif
