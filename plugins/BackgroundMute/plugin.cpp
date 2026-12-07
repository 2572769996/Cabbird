// Mutes this process's audio while the game window is not in the foreground.
//
// The host runs inside the game process, so the audio session to control is simply
// our own process: no window-to-process lookup and no game metadata are involved.
// The plugin owns no window and no saved setting; enabling it starts the watcher
// and disabling it restores the audio.
#include "cabbird/sdk/localization.hpp"

#include <windows.h>

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <objbase.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace {
using namespace cabbird::sdk;
using Microsoft::WRL::ComPtr;

constexpr auto kPollInterval = std::chrono::milliseconds(400);

struct Texts {
    std::string com_failed;
    std::string session_missing;
    std::string mute_failed;
};

struct Context {
    const CabbirdCoreServiceV1* core{};
    Texts texts;
    std::thread worker;
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping{};     // guarded by mutex
    bool muted_by_us{};  // worker thread only
    bool muted_before{}; // worker thread only
    std::atomic_bool com_logged{};
    std::atomic_bool session_logged{};
    std::atomic_bool restore_logged{};
};

void LogOnce(Context& context, std::atomic_bool& reported, std::string_view message) noexcept {
    if (context.core == nullptr || context.core->log == nullptr || reported.exchange(true)) return;
    try {
        context.core->log(context.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(message));
    } catch (...) {
    }
}

bool OwnProcessIsForeground() noexcept {
    const HWND foreground = ::GetForegroundWindow();
    if (foreground == nullptr) return false;
    DWORD process_id = 0;
    ::GetWindowThreadProcessId(foreground, &process_id);
    return process_id == ::GetCurrentProcessId();
}

// Sets `mute` on every audio session owned by this process. `previous` receives the
// session mute state before the first write. Returns false when the default render
// endpoint or the process session is not available.
bool SetOwnProcessMute(bool mute, bool* previous) noexcept {
    ComPtr<IMMDeviceEnumerator> devices;
    if (FAILED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  IID_PPV_ARGS(&devices))))
        return false;
    ComPtr<IMMDevice> device;
    if (FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device))) return false;
    ComPtr<IAudioSessionManager2> manager;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, &manager)))
        return false;
    ComPtr<IAudioSessionEnumerator> enumerator;
    if (FAILED(manager->GetSessionEnumerator(&enumerator))) return false;
    int count = 0;
    if (FAILED(enumerator->GetCount(&count))) return false;

    const DWORD own_process = ::GetCurrentProcessId();
    bool found = false;
    for (int index = 0; index < count; ++index) {
        ComPtr<IAudioSessionControl> control;
        if (FAILED(enumerator->GetSession(index, &control))) continue;
        ComPtr<IAudioSessionControl2> control2;
        if (FAILED(control.As(&control2))) continue;
        DWORD process_id = 0;
        if (FAILED(control2->GetProcessId(&process_id)) || process_id != own_process) continue;
        ComPtr<ISimpleAudioVolume> volume;
        if (FAILED(control.As(&volume))) continue;
        if (!found && previous != nullptr) {
            BOOL current = FALSE;
            if (SUCCEEDED(volume->GetMute(&current))) *previous = current != FALSE;
        }
        if (FAILED(volume->SetMute(mute ? TRUE : FALSE, nullptr))) continue;
        found = true;
    }
    return found;
}

void WorkerLoop(Context* context) noexcept {
    const HRESULT initialized = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) {
        LogOnce(*context, context->com_logged, context->texts.com_failed);
        return;
    }
    // Windows remembers per-app mute across process restarts. If the previous session
    // exited while the game was in the background, the new session can start muted;
    // clearing that inherited state once gives this session a clean baseline instead of
    // adopting the leftover mute and restoring it forever.
    bool baseline_ready = false;
    for (;;) {
        {
            std::unique_lock lock(context->mutex);
            if (context->wake.wait_for(lock, kPollInterval, [context] { return context->stopping; })) break;
        }
        if (!baseline_ready) {
            // No session exists until the game starts playing audio; retry quietly.
            if (!SetOwnProcessMute(false, nullptr)) continue;
            baseline_ready = true;
        }
        if (!OwnProcessIsForeground()) {
            if (!context->muted_by_us) {
                bool before = false;
                if (SetOwnProcessMute(true, &before)) {
                    context->muted_by_us = true;
                    context->muted_before = before;
                } else {
                    LogOnce(*context, context->session_logged, context->texts.session_missing);
                }
            }
        } else if (context->muted_by_us) {
            if (SetOwnProcessMute(context->muted_before, nullptr)) context->muted_by_us = false;
            else LogOnce(*context, context->restore_logged, context->texts.mute_failed);
        }
    }
    if (context->muted_by_us) static_cast<void>(SetOwnProcessMute(context->muted_before, nullptr));
    ::CoUninitialize();
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (host == nullptr || output == nullptr) return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *output = nullptr;
    try {
        auto context = std::make_unique<Context>();
        const Localizer text(host);
        context->texts.com_failed =
            text.Text("log.com_failed", "Background mute: Windows audio services are unavailable.");
        context->texts.session_missing =
            text.Text("log.session_missing", "Background mute: no audio session was found for this process.");
        context->texts.mute_failed =
            text.Text("log.mute_failed", "Background mute: the audio session could not be restored.");
        const auto core = Host(host).Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID);
        if (core &&
            core->struct_size >= offsetof(CabbirdCoreServiceV1, log) + sizeof(core->log) &&
            core->log != nullptr)
            context->core = core.get();
        *output = context.release();
        return Ok();
    } catch (...) {
        return {CABBIRD_STATUS_V1_FAILED, 0, {}};
    }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    auto& context = *static_cast<Context*>(raw);
    try {
        context.worker = std::thread(WorkerLoop, &context);
        return Ok();
    } catch (...) {
        return {CABBIRD_STATUS_V1_FAILED, 0, {}};
    }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    auto& context = *static_cast<Context*>(raw);
    {
        std::scoped_lock lock(context.mutex);
        context.stopping = true;
    }
    context.wake.notify_all();
    if (context.worker.joinable()) context.worker.join();
    return Ok();
}

void CABBIRD_CALL Unload(void* raw) noexcept {
    try {
        delete static_cast<Context*>(raw);
    } catch (...) {
    }
}
} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(
    CabbirdPluginDescriptorV1* descriptor) {
    if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor) ||
        descriptor->api_major != CABBIRD_PLUGIN_API_V1_MAJOR)
        return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
                   StringView("cabbird.background-mute"), StringView("Background Mute"),
                   StringView("Cabbird"), StringView("1.0.0"),
                   Load, Start, Stop, Unload, nullptr, nullptr};
    return Ok();
}
