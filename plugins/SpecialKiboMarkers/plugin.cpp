#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/sdk/services/game_lifecycle.h"
#include "cabbird/sdk/services/ui_resources.h"
#include "cabbird/sdk/services/unity_metadata.h"
#include "map_scan.hpp"
#include "range_policy.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

namespace {
using namespace cabbird::sdk;
using namespace cabbird::plugins;
using Runtime = il2cpp::Context;
using Object = CabbirdIl2CppObjectV1;
using Method = CabbirdMethodInfoV1;
using RangePolicy = cabbird::plugins::special_kibo_markers::RangePolicy;
constexpr auto kManager = "Lens.Gameplay.Modules.Azur.WorldHud.SpecialMonsterHudManager";
constexpr auto kWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
// Metadata identities: no game addresses or field offsets are embedded here.
constexpr std::array kFields{"m_MainScreenOuterDistanceSqr", "m_MainScreenHudDistanceSqr"};
// Native ScreenUI is selected between the inner and outer squared thresholds.
// A negative inner threshold keeps even nearby targets in the screen-guide list.
constexpr std::uint32_t kControl = 1U;
constexpr std::uint32_t kAlt = 2U;
constexpr std::uint32_t kShift = 4U;
constexpr std::uint32_t kModifierMask = kControl | kAlt | kShift;

struct Settings {
    float rangeMeters{5000.0F};
    float scanSeconds{5.0F};
    int scanOnEnter{1};
    int alwaysOn{};
    std::uint32_t scanHotkey{'V'};
    std::uint32_t scanHotkeyModifiers{};
    std::uint32_t alwaysHotkey{'9'};
    std::uint32_t alwaysHotkeyModifiers{};
    bool operator==(const Settings&) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Settings, rangeMeters, scanSeconds, scanOnEnter, alwaysOn,
                                   scanHotkey, scanHotkeyModifiers,
                                   alwaysHotkey, alwaysHotkeyModifiers)

Json Schema() {
    return ObjectSchema({{"rangeMeters", NumberSchema(50, 10000)},
                         {"scanSeconds", NumberSchema(2, 60)},
                         {"scanOnEnter", ToggleSchema()},
                         {"alwaysOn", ToggleSchema()},
                         {"scanHotkey", {{"type", "integer"}, {"minimum", 0}, {"maximum", 255}}},
                         {"scanHotkeyModifiers", {{"type", "integer"}, {"minimum", 0}, {"maximum", kModifierMask}}},
                         {"alwaysHotkey", {{"type", "integer"}, {"minimum", 0}, {"maximum", 255}}},
                         {"alwaysHotkeyModifiers", {{"type", "integer"}, {"minimum", 0}, {"maximum", kModifierMask}}}});
}
bool ValidHotkey(std::uint32_t key, std::uint32_t modifiers) {
    if (modifiers > kModifierMask) return false;
    if (!key) return modifiers == 0;
    if (key < VK_BACK || key > 255 || key == VK_ESCAPE ||
        (key >= VK_SHIFT && key <= VK_MENU) || (key >= VK_LSHIFT && key <= VK_RMENU) ||
        key == VK_LWIN || key == VK_RWIN || key == VK_BACK) return false;
    return !((key == VK_F4 && (modifiers & kAlt)) ||
             (key == VK_DELETE && (modifiers & (kControl | kAlt)) == (kControl | kAlt)));
}
bool Valid(const Settings& value) {
    return Range(value.rangeMeters, 50, 10000) && Range(value.scanSeconds, 2, 60) &&
           Toggle(value.scanOnEnter) && Toggle(value.alwaysOn) &&
           ValidHotkey(value.scanHotkey, value.scanHotkeyModifiers) &&
           ValidHotkey(value.alwaysHotkey, value.alwaysHotkeyModifiers) &&
           (!value.scanHotkey || !value.alwaysHotkey || value.scanHotkey != value.alwaysHotkey ||
            value.scanHotkeyModifiers != value.alwaysHotkeyModifiers);
}

std::uint32_t InputModifiers(std::uint32_t modifiers) {
    return ((modifiers & kControl) ? CABBIRD_INPUT_MODIFIER_V1_CONTROL : 0U) |
           ((modifiers & kAlt) ? CABBIRD_INPUT_MODIFIER_V1_ALT : 0U) |
           ((modifiers & kShift) ? CABBIRD_INPUT_MODIFIER_V1_SHIFT : 0U);
}
std::uint32_t SettingsModifiers(const CabbirdInputSnapshotV1& snapshot) {
    return ((snapshot.modifiers & CABBIRD_INPUT_MODIFIER_V1_CONTROL) ? kControl : 0U) |
           ((snapshot.modifiers & CABBIRD_INPUT_MODIFIER_V1_ALT) ? kAlt : 0U) |
           ((snapshot.modifiers & CABBIRD_INPUT_MODIFIER_V1_SHIFT) ? kShift : 0U);
}

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    Localizer text;
    std::unique_ptr<special_kibo::MapScan> scan;
    ConfigStore config;
    Settings settings;
    std::mutex settingsMutex;
    bool capturingScanHotkey{}, capturingAlwaysHotkey{}, hotkeyError{};
    CabbirdInputSnapshotV1 captureInput{sizeof(captureInput)};
    std::atomic<float> rangeMeters{5000.0F};
    std::atomic<float> scanSeconds{5.0F};
    std::atomic_bool scanOnEnter{true};
    std::atomic_bool configuredAlwaysOn{};
    std::atomic_bool scanRequested{};
    std::atomic_uint pendingToggles{};
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdInputServiceV1* input{};
    const CabbirdCoreServiceV1* core{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdUnityMetadataServiceV1* metadata{};
    const CabbirdGameLifecycleServiceV1* lifecycle{};
    CabbirdGenerationHandleV1 cleanup{}, window{}, scanHotkey{}, alwaysHotkey{};
    std::atomic_bool running{};
    std::atomic_uint reported{};
    const Method *getManager{}, *refresh{};
    CabbirdIl2CppClassV1* managerClass{};
    std::array<std::uint32_t, kFields.size()> offsets{};
    bool bound{};
    CabbirdIl2CppGCHandleV1 owner{};
    bool applied{};
    std::array<float, kFields.size()> original{};
    std::array<float, kFields.size()> appliedDistances{};
    RangePolicy rangePolicy;
    std::chrono::steady_clock::time_point nextUpdate{};
};

void LogOnce(Context& c, std::uint32_t bit, std::string_view key, std::string_view english) noexcept {
    if (!c.core || !c.core->log || (c.reported.fetch_or(bit) & bit)) return;
    try {
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                    StringView(c.text.Text(key, english)));
    } catch (...) {}
}

void LogBinding(Context& c) {
    LogOnce(c, 1U, "log.binding", "Special Kibo Markers: the game's marker metadata is unavailable or incompatible.");
}
void LogApply(Context& c) {
    LogOnce(c, 2U, "log.apply", "Special Kibo Markers: the native marker range could not be updated.");
}
const Method* ResolveMethod(Context& c, const Runtime& runtime, const char* type,
                            const char* ns, const char* cls, const char* name,
                            const char* result, bool isStatic) {
    CabbirdUnityMethodRequestV1 request{sizeof(request)};
    request.method_kind = isStatic ? CABBIRD_UNITY_METHOD_V1_STATIC : CABBIRD_UNITY_METHOD_V1_INSTANCE;
    request.module_name = StringView("GameAssembly.dll");
    request.type_name = StringView(type);
    request.method_name = StringView(name);
    request.return_type = StringView(result);
    CabbirdUnityMethodResultV1 resolved{sizeof(resolved)};
    if (!Succeeded(c.metadata->resolve_method(c.metadata->user, &request, &resolved))) return nullptr;
    // The service admits a unique complete shape before the opaque runtime lookup.
    return runtime.FindMethodBySignature(runtime.FindClassAnyImage(ns, cls), name, {});
}
bool Bind(Context& c, const Runtime& runtime) {
    if (c.bound) return true;
    for (std::size_t i{}; i < kFields.size(); ++i) {
        const CabbirdUnityFieldRequestV1 request{sizeof(request), sizeof(float),
            StringView(kManager), StringView(kFields[i]), StringView("System.Single")};
        CabbirdUnityFieldResultV1 result{sizeof(result)};
        if (!Succeeded(c.metadata->resolve_instance_field(c.metadata->user, &request, &result))) return false;
        c.offsets[i] = result.offset;
    }
    c.getManager = ResolveMethod(c, runtime, kWorld, "Lens.Gameplay.Modules.Azur", "AzurWorld",
        "get_SpecialMonsterHudManager", kManager, true);
    c.refresh = ResolveMethod(c, runtime, kManager, "Lens.Gameplay.Modules.Azur.WorldHud", "SpecialMonsterHudManager",
        "UpdateMainScreenTips", "System.Void", false);
    c.managerClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur.WorldHud", "SpecialMonsterHudManager");
    c.bound = c.getManager && c.refresh && c.managerClass;
    return c.bound;
}
bool Read(Context& c, Object* object, std::uint32_t offset, float& value) {
    return Succeeded(c.core->read_memory(c.core->user, reinterpret_cast<std::uintptr_t>(object) + offset,
        {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}
bool Write(Context& c, Object* object, std::uint32_t offset, const float& value) {
    return Succeeded(c.core->write_memory(c.core->user, reinterpret_cast<std::uintptr_t>(object) + offset,
        {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}));
}
bool Refresh(Context& c, const Runtime& runtime, Object* manager) {
    Object* ignored{};
    // The native update walks every target, dispatching per-world-map enter/exit
    // events. ModuleScreenGuide owns one native icon per ID, not one selected icon.
    return runtime.Invoke(c.refresh, manager, nullptr, &ignored);
}
void PublishSettings(Context& c) noexcept {
    c.rangeMeters.store(c.settings.rangeMeters);
    c.scanSeconds.store(c.settings.scanSeconds);
    c.scanOnEnter.store(c.settings.scanOnEnter != 0);
    c.configuredAlwaysOn.store(c.settings.alwaysOn != 0);
}
// Caller holds settingsMutex. ConfigSaveQueue schedules the actual write on Worker.
void SaveSettings(Context& c) {
    PublishSettings(c);
    if (!c.config.Queue(Json(c.settings)))
        LogOnce(c, 4, "log.save", "Special Kibo Markers: settings could not be queued for saving.");
}
void CABBIRD_CALL ScanHotkey(void* raw, CabbirdGenerationHandleV1 hotkey,
                             const CabbirdInputSnapshotV1*) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        std::scoped_lock lock(c.settingsMutex);
        if (!c.running.load() || c.capturingScanHotkey || c.capturingAlwaysHotkey ||
            hotkey.id != c.scanHotkey.id) return;
        c.scanRequested.store(true);
    } catch (...) { LogOnce(c, 8, "log.hotkey", "Special Kibo Markers: a hotkey callback failed."); }
}
void CABBIRD_CALL ToggleAlwaysHotkey(void* raw, CabbirdGenerationHandleV1 hotkey,
                                     const CabbirdInputSnapshotV1*) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        std::scoped_lock lock(c.settingsMutex);
        if (!c.running.load() || c.capturingScanHotkey || c.capturingAlwaysHotkey ||
            hotkey.id != c.alwaysHotkey.id) return;
        c.pendingToggles.fetch_add(1);
    } catch (...) { LogOnce(c, 8, "log.hotkey", "Special Kibo Markers: a hotkey callback failed."); }
}
CabbirdStatusV1 BindHotkey(Context& c, bool scan, std::uint32_t key, std::uint32_t modifiers) {
    auto& current = scan ? c.scanHotkey : c.alwaysHotkey;
    CabbirdGenerationHandleV1 next{};
    if (key) {
        const auto id = std::string("special-kibo-markers.") + (scan ? "scan." : "always-on.") +
                        std::to_string(key) + "." + std::to_string(modifiers);
        CabbirdHotkeySpecV1 spec{sizeof(spec)};
        spec.id = StringView(id);
        spec.virtual_key = key;
        spec.modifiers = InputModifiers(modifiers);
        const auto callback = scan ? ScanHotkey : ToggleAlwaysHotkey;
        const auto status = c.input->register_hotkey(c.input->user, &spec, callback, &c, &next);
        if (!Succeeded(status)) return status;
    }
    if (current.id) {
        const auto status = c.input->release_hotkey(c.input->user, current);
        if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) {
            if (next.id) static_cast<void>(c.input->release_hotkey(c.input->user, next));
            return status;
        }
    }
    current = next;
    return Ok();
}
std::string HotkeyName(Context& c, std::uint32_t key, std::uint32_t modifiers) {
    if (!key) return c.text.Text("hotkey.none", "Unassigned");
    std::string result;
    if (modifiers & kControl) result += c.text.Text("hotkey.control", "Ctrl + ");
    if (modifiers & kAlt) result += c.text.Text("hotkey.alt", "Alt + ");
    if (modifiers & kShift) result += c.text.Text("hotkey.shift", "Shift + ");
    const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    const auto parameter = static_cast<LONG>(((scan & 0xffU) << 16U) | ((scan & 0xff00U) ? (1U << 24U) : 0U));
    wchar_t name[64]{};
    if (GetKeyNameTextW(parameter, name, static_cast<int>(std::size(name))) > 0) {
        const auto size = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
        if (size > 1) {
            std::string keyName(size, '\0');
            WideCharToMultiByte(CP_UTF8, 0, name, -1, keyName.data(), size, nullptr, nullptr);
            keyName.pop_back();
            return result + keyName;
        }
    }
    return result + Format(c.text, "hotkey.key", "Key {0}", {std::to_string(key)});
}
bool KeyDown(const CabbirdInputSnapshotV1& snapshot, unsigned key) {
    return (snapshot.keys[key / 8U] & (1U << (key % 8U))) != 0;
}
void DrawHotkey(Context& c, bool scan) {
    bool& capturing = scan ? c.capturingScanHotkey : c.capturingAlwaysHotkey;
    const auto key = scan ? c.settings.scanHotkey : c.settings.alwaysHotkey;
    const auto modifiers = scan ? c.settings.scanHotkeyModifiers : c.settings.alwaysHotkeyModifiers;
    const auto bound = scan ? c.scanHotkey.id != 0 : c.alwaysHotkey.id != 0;
    if (capturing) {
        CabbirdInputSnapshotV1 current{sizeof(current)};
        if (!(c.ui->frame_state(c.ui->user) & CABBIRD_UI_FRAME_V1_WINDOW_FOCUSED)) {
            capturing = false;
        } else if (Succeeded(c.input->snapshot(c.input->user, &current))) {
            for (std::uint32_t pressed = VK_BACK; pressed <= 255; ++pressed) {
                if ((pressed >= VK_SHIFT && pressed <= VK_MENU) ||
                    (pressed >= VK_LSHIFT && pressed <= VK_RMENU) ||
                    pressed == VK_LWIN || pressed == VK_RWIN ||
                    !KeyDown(current, pressed) || KeyDown(c.captureInput, pressed)) continue;
                capturing = false;
                if (pressed != VK_ESCAPE) {
                    const auto binding = pressed == VK_BACK ? 0U : pressed;
                    const auto bindingModifiers = binding ? SettingsModifiers(current) : 0U;
                    const auto otherKey = scan ? c.settings.alwaysHotkey : c.settings.scanHotkey;
                    const auto otherModifiers = scan ? c.settings.alwaysHotkeyModifiers :
                                                       c.settings.scanHotkeyModifiers;
                    if (binding && !ValidHotkey(binding, bindingModifiers)) {
                        c.hotkeyError = true;
                    } else if (binding && binding == otherKey && bindingModifiers == otherModifiers) {
                        c.hotkeyError = true;
                    } else {
                        const auto alreadyBound = binding == key && bindingModifiers == modifiers && bound;
                        const auto status = alreadyBound ? Ok() : BindHotkey(c, scan, binding, bindingModifiers);
                        if (Succeeded(status)) {
                            if (scan) {
                                c.settings.scanHotkey = binding;
                                c.settings.scanHotkeyModifiers = bindingModifiers;
                            } else {
                                c.settings.alwaysHotkey = binding;
                                c.settings.alwaysHotkeyModifiers = bindingModifiers;
                            }
                            c.hotkeyError = false;
                        } else {
                            c.hotkeyError = true;
                        }
                    }
                }
                break;
            }
            c.captureInput = current;
        }
    }
    const auto label = capturing ? c.text.Text("hotkey.capture", "Press a key...") :
        Format(c.text, scan ? "settings.scan-hotkey" : "settings.always-hotkey",
               scan ? "Scan hotkey: {0}" : "Always-on hotkey: {0}",
               {HotkeyName(c, key, modifiers)});
    std::string button = label + (scan ? "###special-kibo.scan-hotkey" : "###special-kibo.always-hotkey");
    if (c.ui->button(c.ui->user, StringView(button), 0, 0)) {
        capturing = !capturing && Succeeded(c.input->snapshot(c.input->user, &c.captureInput));
        c.hotkeyError = false;
    }
    if (capturing)
        c.ui->text(c.ui->user, StringView(c.text.Text("hotkey.hint", "Backspace clears; Esc cancels.")));
    if (c.hotkeyError)
        c.ui->text(c.ui->user, StringView(c.text.Text("hotkey.error", "Could not bind the hotkey. It may already be in use.")));
}
bool Restore(Context& c, const Runtime& runtime, Object* current) {
    if (!c.owner) return true;
    c.applied = false;
    const auto& api = runtime.Functions();
    auto* owner = api.il2cpp_gchandle_get_target(c.owner);
    if (owner) {
        bool restored = true;
        for (std::size_t i{}; i < kFields.size(); ++i)
            restored = Write(c, owner, c.offsets[i], c.original[i]) && restored;
        if (!restored) return false;
        // A replaced/disposed world's manager must not dispatch into its old UI.
        if (owner == current && !Refresh(c, runtime, owner)) return false;
    }
    api.il2cpp_gchandle_free(c.owner);
    c.owner = {};
    return true;
}
bool Apply(Context& c, const Runtime& runtime, Object* manager, bool expanded,
           float rangeMeters) {
    const auto& api = runtime.Functions();
    if (manager && c.owner && api.il2cpp_gchandle_get_target(c.owner) == manager && c.applied) {
        if (!expanded) return Restore(c, runtime, manager);
        const std::array wanted{rangeMeters * rangeMeters, -1.0F};
        if (c.appliedDistances == wanted) {
            return true;
        }
        for (std::size_t i{}; i < kFields.size(); ++i) {
            if (!Write(c, manager, c.offsets[i], wanted[i])) {
                static_cast<void>(Restore(c, runtime, manager));
                return false;
            }
        }
        if (!Refresh(c, runtime, manager)) {
            static_cast<void>(Restore(c, runtime, manager));
            return false;
        }
        c.appliedDistances = wanted;
        return true;
    }
    if (!Restore(c, runtime, manager)) return false;
    if (!manager || !expanded) return true;
    if (!api.il2cpp_class_is_assignable_from(c.managerClass, api.il2cpp_object_get_class(manager))) return false;
    for (std::size_t i{}; i < kFields.size(); ++i)
        if (!Read(c, manager, c.offsets[i], c.original[i])) return false;
    c.owner = api.il2cpp_gchandle_new(manager, false);
    if (!c.owner) return false;
    // Capture ownership before the first write so a partial failure is restorable.
    const std::array wanted{rangeMeters * rangeMeters, -1.0F};
    for (std::size_t i{}; i < kFields.size(); ++i) {
        if (!Write(c, manager, c.offsets[i], wanted[i])) {
            static_cast<void>(Restore(c, runtime, manager));
            return false;
        }
    }
    if (Refresh(c, runtime, manager)) {
        c.applied = true;
        c.appliedDistances = wanted;
        return true;
    }
    static_cast<void>(Restore(c, runtime, manager));
    return false;
}
CabbirdStatusV1 CABBIRD_CALL GameWork(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const Runtime runtime(*api);
        if (!c.running.load() && c.scan) {
            const auto status = c.scan->Cleanup(runtime);
            if (!Succeeded(status)) return status;
        }
        if (!Bind(c, runtime)) { LogBinding(c); return Status(CABBIRD_STATUS_V1_UNAVAILABLE); }
        Object* manager{};
        if (!runtime.Invoke(c.getManager, nullptr, nullptr, &manager)) return Status(CABBIRD_STATUS_V1_FAILED);
        bool expanded{};
        if (c.running.load()) {
            const bool configured = c.configuredAlwaysOn.load();
            const bool toggle = (c.pendingToggles.exchange(0) & 1U) != 0;
            expanded = c.rangePolicy.Tick(std::chrono::steady_clock::now(), manager != nullptr,
                c.scanRequested.exchange(false), toggle, c.scanOnEnter.load(),
                c.scanSeconds.load(), configured);
            expanded = expanded || (c.scan && c.scan->InProgress());
        } else {
            c.rangePolicy.Reset(c.configuredAlwaysOn.load());
        }
        const bool ok = Apply(c, runtime, manager, expanded, c.rangeMeters.load());
        if (!ok) LogApply(c);
        if (ok && c.running.load() && c.scan) c.scan->Tick(runtime);
        return ok ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}
CabbirdStatusV1 CABBIRD_CALL Cleanup(void* user) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        c.running.store(false);
        if (!c.owner && (!c.scan || c.scan->Stopped())) return Ok();
        const auto status = c.il2cpp->with_runtime(c.il2cpp->user, GameWork, &c);
        if (!Succeeded(status)) c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(c.text.Text(
            "log.restore", "Special Kibo Markers: the original native marker range could not be restored.")));
        return status;
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}
void CABBIRD_CALL Update(void* user, double) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        const auto now = std::chrono::steady_clock::now();
        if (!c.running.load() || now < c.nextUpdate) return;
        c.nextUpdate = now + std::chrono::milliseconds(c.scan && c.scan->InProgress() ? 0 : 250);
        static_cast<void>(c.il2cpp->with_runtime(c.il2cpp->user, GameWork, &c));
    } catch (...) {}
}
CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        c->ui = Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        c->input = Query<CabbirdInputServiceV1>(host, CABBIRD_INPUT_SERVICE_V1_ID);
        c->il2cpp = Query<CabbirdIl2CppServiceV1>(host, CABBIRD_IL2CPP_SERVICE_V1_ID);
        c->metadata = Query<CabbirdUnityMetadataServiceV1>(host, CABBIRD_UNITY_METADATA_SERVICE_V1_ID);
        c->lifecycle = Query<CabbirdGameLifecycleServiceV1>(host, CABBIRD_GAME_LIFECYCLE_SERVICE_V1_ID);
        if (!c->core || !c->core->log || !c->core->read_memory || !c->core->write_memory ||
            !c->ui || !c->ui->button || !c->ui->checkbox || !c->ui->slider_float ||
            !c->ui->text || !c->ui->frame_state ||
            !c->windows || !c->windows->register_window || !c->windows->release_window ||
            !c->windows->state || !c->windows->begin || !c->windows->end ||
            !c->input || !c->input->snapshot || !c->input->register_hotkey || !c->input->release_hotkey ||
            !c->il2cpp || !c->il2cpp->with_runtime ||
            !c->metadata || !c->metadata->resolve_method || !c->metadata->resolve_instance_field ||
            !c->lifecycle || !c->lifecycle->register_stop_cleanup || !c->lifecycle->unregister_stop_cleanup)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const auto configured = c->config.Bind(host, "special-kibo-markers-settings", Schema());
        if (!Succeeded(configured)) return configured;
        try {
            if (const auto saved = c->config.Read()) {
                const auto loaded = saved->get<Settings>();
                if (Valid(loaded)) c->settings = loaded;
            }
        } catch (...) {
            LogOnce(*c, 32U, "log.settings", "Special Kibo Markers: saved settings are invalid; defaults retained.");
        }
        PublishSettings(*c);
        c->scan = std::make_unique<special_kibo::MapScan>(Host(host), c->text);
        const auto status = c->lifecycle->register_stop_cleanup(c->lifecycle->user, Cleanup, c.get(), &c->cleanup);
        if (!Succeeded(status)) return status;
        *output = c.release();
        return Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}
CabbirdStatusV1 CABBIRD_CALL Start(void* user) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        const auto title = c.text.Text("window.title", "Special Kibo Markers");
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("special-kibo-markers.main");
        spec.title = StringView(title);
        spec.initial_width = 420;
        spec.initial_height = 260;
        spec.minimum_width = 320;
        spec.minimum_height = 180;
        spec.default_open = 1;
        const auto windowStatus = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (!Succeeded(windowStatus)) return windowStatus;
        const auto scanStatus = BindHotkey(c, true, c.settings.scanHotkey, c.settings.scanHotkeyModifiers);
        const auto alwaysStatus = BindHotkey(c, false, c.settings.alwaysHotkey, c.settings.alwaysHotkeyModifiers);
        c.hotkeyError = !Succeeded(scanStatus) || !Succeeded(alwaysStatus);
        c.running.store(true);
        return Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}
CabbirdStatusV1 CABBIRD_CALL Stop(void* user, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        c.running.store(false);
        // The host invokes Cleanup in Game before this Lifecycle callback.
        if (c.owner || (c.scan && !c.scan->Stopped())) return Status(CABBIRD_STATUS_V1_FAILED);
        bool released = c.config.Stop();
        released = Succeeded(BindHotkey(c, true, 0, 0)) && released;
        released = Succeeded(BindHotkey(c, false, 0, 0)) && released;
        c.capturingScanHotkey = c.capturingAlwaysHotkey = false;
        if (c.window.id) {
            const auto status = c.windows->release_window(c.windows->user, c.window);
            released = (Succeeded(status) || status.code == CABBIRD_STATUS_V1_NOT_FOUND) && released;
            c.window = {};
        }
        if (c.cleanup.id) {
            const auto status = c.lifecycle->unregister_stop_cleanup(c.lifecycle->user, c.cleanup);
            released = (Succeeded(status) || status.code == CABBIRD_STATUS_V1_NOT_FOUND) && released;
            c.cleanup = {};
        }
        return released ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}
void CABBIRD_CALL Unload(void* user) noexcept { try { delete static_cast<Context*>(user); } catch (...) {} }
void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        std::scoped_lock lock(c.settingsMutex);
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!c.window.id || !Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) {
            c.capturingScanHotkey = c.capturingAlwaysHotkey = false;
            return;
        }
        std::int32_t visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct EndWindow {
            Context& context;
            ~EndWindow() { static_cast<void>(context.windows->end(context.windows->user, context.window)); }
        } end{c};
        if (!visible) {
            c.capturingScanHotkey = c.capturingAlwaysHotkey = false;
            return;
        }
        const auto before = c.settings;
        c.ui->slider_float(c.ui->user, StringView(c.text.Text("settings.range", "Scan range (meters)")),
                           &c.settings.rangeMeters, 50.0F, 10000.0F);
        c.ui->slider_float(c.ui->user, StringView(c.text.Text("settings.scan-seconds", "Scan duration (seconds)")),
                           &c.settings.scanSeconds, 2.0F, 60.0F);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.scan-on-enter", "Scan for 3 seconds on world entry")),
                       &c.settings.scanOnEnter);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.always-on", "Always show expanded range by default")),
                       &c.settings.alwaysOn);
        DrawHotkey(c, true);
        DrawHotkey(c, false);
        if (c.settings != before && Valid(c.settings)) SaveSettings(c);
    } catch (...) {
        LogOnce(c, 64U, "log.draw", "Special Kibo Markers: the settings window failed.");
    }
}
} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor) || descriptor->api_major != CABBIRD_PLUGIN_API_V1_MAJOR)
        return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    descriptor->id = StringView("cabbird.special-kibo-markers");
    descriptor->name = StringView("Special Kibo Markers");
    descriptor->author = StringView("Cabbird"); descriptor->version = StringView("1.0.0");
    descriptor->on_load = Load; descriptor->on_start = Start; descriptor->on_stop = Stop;
    descriptor->on_unload = Unload; descriptor->on_update = Update; descriptor->on_draw = Draw;
    return Ok();
}
