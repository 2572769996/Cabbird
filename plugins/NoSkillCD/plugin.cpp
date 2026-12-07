// Plugin origin: NEKONIKO.
// Source: https://github.com/CarolBcsi/Cabbird/tree/7185b27
// plugin.cpp -- No Skill Cooldown for Azur Promilia (Cabbird built-in).
//
// Clears skill cooldowns and charge for the controlled character (E/R), the pet
// (Q), and the ridden mount. Feature controls persist through cabbird.config.
//
// Targets are resolved per frame from cabbird.unity.entities: the host's entity walk
// already classifies each entity, so the filter matches the data-class string, and the
// entity's own id is the managed data object's address.  Classes and methods are looked
// up by name; no RVA is hard-coded.
//
// DOMAIN: every IL2CPP call below runs inside on_update's with_runtime callback
// (Game domain). Render edits settings and hotkey bindings only.

#include "cabbird/sdk/cabbird_sdk.h"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/plugin_support/feature_hotkeys.hpp"
#include "cabbird/sdk/services/game_lifecycle.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace {

using cabbird::sdk::StringView;
using cabbird::sdk::Ok;
using cabbird::sdk::Succeeded;
namespace controls = cabbird::plugins;

// Verified symbols, namespace Lens.Gameplay.Modules.BigWorld (AzurPromilia dump.cs):
//   SkillCDManager.ClearAllSkillCoolDown(AliveData)   static, argc=1   dump.cs:361631
//   SkillProperty.get_skills()                        argc=0           dump.cs:271695
//   Skill.get_coolDown()                              argc=0           dump.cs:271241
//   CoolDown.set_currentChargeCount(Int32)            argc=1           dump.cs:271024
//   CoolDown.chargeMaxCount (field)                                    dump.cs:270999
constexpr const char* kNs = "Lens.Gameplay.Modules.BigWorld";
constexpr const char* kClsSkillCDManager = "SkillCDManager";
constexpr const char* kClsSkillProperty  = "SkillProperty";
constexpr const char* kClsCoolDown       = "CoolDown";
constexpr const char* kMClearAll         = "ClearAllSkillCoolDown"; // static (AliveData)
constexpr const char* kMGetSkillProperty = "get_skillProperty";
constexpr const char* kMGetSkills        = "get_skills";
constexpr const char* kMGetCoolDown      = "get_coolDown";
constexpr const char* kMSetCurrentCharge = "set_currentChargeCount"; // (Int32)
constexpr const char* kFChargeMax        = "chargeMaxCount";
constexpr const char* kClsAliveProperty  = "AliveProperty";
constexpr const char* kMGetAliveProperty = "get_aliveProperty";
constexpr const char* kMGetMaxSp         = "get_maxSp";
constexpr const char* kMSetSp            = "SetSp"; // (Single, Boolean)
constexpr const char* kMSetJointStrikeCd = "set_jointStrikeCoolDownTime"; // (Single)

// Never trust a pointer: only dereference values in a sane user-mode range.
inline bool ptr_ok(uintptr_t p) {
    return p > 0x10000 && p < 0x00007FFFFFFFFFFFull;
}

struct Ctx {
    explicit Ctx(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    controls::ConfigStore config;
    controls::FeatureHotkeys hotkeys;
    const CabbirdUiServiceV1* ui{};
    const CabbirdGameLifecycleServiceV1* lifecycle{};
    CabbirdGenerationHandleV1 cleanup{};
    std::mutex settingsMutex;
    int desired{1};
    float width{360}, height{240};
    bool windowInitialized{};
    const CabbirdCoreServiceV1* core = nullptr;
    const CabbirdIl2CppServiceV1* il2cpp = nullptr;
    const CabbirdUnityEntitiesServiceV1* entities = nullptr;

    std::atomic<bool> running{}, enabled{true};

    // Game-domain cached metadata (runtime-owned; safe across frames).
    CabbirdIl2CppClassV1* cls_skill_cd_mgr = nullptr;
    CabbirdIl2CppClassV1* cls_alive_property = nullptr;
    CabbirdIl2CppClassV1* cls_skill_property = nullptr;
    CabbirdIl2CppClassV1* cls_cool_down = nullptr;
    CabbirdIl2CppClassV1* cls_pet_data = nullptr;
    CabbirdIl2CppClassV1* cls_mount_data = nullptr;
    const CabbirdMethodInfoV1* m_clear_all = nullptr;
    const CabbirdMethodInfoV1* m_get_alive_property = nullptr;
    const CabbirdMethodInfoV1* m_get_max_sp = nullptr;
    const CabbirdMethodInfoV1* m_set_sp = nullptr;
    const CabbirdMethodInfoV1* m_get_skill_property = nullptr;
    const CabbirdMethodInfoV1* m_get_skills = nullptr;
    const CabbirdMethodInfoV1* m_set_current_charge = nullptr;
    const CabbirdMethodInfoV1* m_get_cool_down = nullptr; // resolved on first skill
    const CabbirdMethodInfoV1* m_set_joint_strike_cd = nullptr;
    const CabbirdMethodInfoV1* m_get_dodge_cool_down = nullptr;
    const CabbirdMethodInfoV1* m_set_cool_time = nullptr;
    const CabbirdMethodInfoV1* m_float_to_my_float = nullptr;
    CabbirdFieldInfoV1* f_charge_max = nullptr;
    std::atomic<bool> metadata_ok{false};

    int32_t logged_error = -1;
    bool logged_entities = false;
};

void Log(Ctx& ctx, uint32_t level, std::string_view key, std::string_view fallback,
         std::span<const std::string_view> arguments = {}) noexcept {
    try {
        if (ctx.core && ctx.core->log)
            ctx.core->log(ctx.core->user, level, StringView(ctx.text.Format(key, fallback, arguments)));
    } catch (...) {}
}

controls::Json SettingsDocument(const Ctx& c) {
    return {{"enabled",c.desired},{"width",c.width},{"height",c.height}};
}
void SaveSettingsLocked(Ctx& c) {
    if (!c.config.Queue(SettingsDocument(c)))
        Log(c,CABBIRD_CORE_LOG_LEVEL_V1_ERROR,"log.save","No Skill Cooldown settings could not be saved");
}
bool ControlsAvailable(const CabbirdUiServiceV1* ui) {
    return ui && ui->begin_window && ui->end_window && ui->set_next_window_size && ui->get_window_size &&
        ui->text && ui->checkbox && ui->button && ui->same_line && ui->open_popup &&
        ui->begin_popup_modal && ui->end_popup && ui->close_current_popup;
}
CabbirdStatusV1 BindControls(Ctx& c,const CabbirdHostApiV1* host) {
    const auto status = c.config.Bind(host,"no-skill-cd-settings",controls::ObjectSchema({
        {"enabled",controls::ToggleSchema()},{"width",controls::NumberSchema(100,8192)},
        {"height",controls::NumberSchema(100,8192)}}));
    if (!Succeeded(status)) return status;
    try {
        if (const auto document = c.config.Read()) {
            const auto enabled = document->at("enabled").get<int>();
            const auto width = document->at("width").get<float>(), height = document->at("height").get<float>();
            if (controls::Toggle(enabled) && controls::Range(width,100,8192) && controls::Range(height,100,8192)) {
                c.desired = enabled; c.width = width; c.height = height;
            }
        }
    } catch (...) {}
    c.enabled.store(c.desired != 0);
    return c.hotkeys.Bind(host,c.text,{{"enabled","settings.enabled","Enable no skill cooldown",
        [&c]{ std::scoped_lock lock(c.settingsMutex); return c.desired != 0; },
        [&c](bool value,bool transient){
            std::scoped_lock lock(c.settingsMutex); c.enabled.store(value);
            if (!transient && c.desired != (value ? 1 : 0)) { c.desired = value ? 1 : 0; SaveSettingsLocked(c); }
        },{}}});
}
CabbirdStatusV1 CABBIRD_CALL Cleanup(void* raw) noexcept {
    try {
        auto& c = *static_cast<Ctx*>(raw);
        const bool released = c.hotkeys.ReleaseHolds();
        // Cooldown clears are one-shot native operations, with no installed effect to undo.
        c.running.store(false); c.enabled.store(false);
        return released ? Ok() : controls::Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return controls::Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdIl2CppClassV1* find_class(const CabbirdIl2CppApiV1* api, const char* ns, const char* name) {
    if (!api || !api->il2cpp_domain_get || !api->il2cpp_domain_get_assemblies ||
        !api->il2cpp_assembly_get_image || !api->il2cpp_class_from_name) {
        return nullptr;
    }
    CabbirdIl2CppDomainV1* domain = api->il2cpp_domain_get();
    if (!domain) return nullptr;
    size_t count = 0;
    const CabbirdIl2CppAssemblyV1** assemblies = api->il2cpp_domain_get_assemblies(domain, &count);
    if (!assemblies || count == 0) return nullptr;
    for (size_t i = 0; i < count; ++i) {
        if (!assemblies[i]) continue;
        CabbirdIl2CppImageV1* image = api->il2cpp_assembly_get_image(assemblies[i]);
        if (!image) continue;
        CabbirdIl2CppClassV1* klass = api->il2cpp_class_from_name(image, ns, name);
        if (klass) return klass;
    }
    return nullptr;
}

bool resolve_metadata(const CabbirdIl2CppApiV1* api, Ctx* ctx) {
    if (!api || !api->il2cpp_class_get_method_from_name || !api->il2cpp_runtime_invoke) {
        if (ctx->logged_error != 1) { Log(*ctx, 2, "log.api_missing", "No Skill Cooldown: IL2CPP metadata APIs unavailable"); ctx->logged_error = 1; }
        return false;
    }
    ctx->cls_skill_cd_mgr = find_class(api, kNs, kClsSkillCDManager);
    ctx->m_clear_all = ctx->cls_skill_cd_mgr
        ? api->il2cpp_class_get_method_from_name(ctx->cls_skill_cd_mgr, kMClearAll, 1)
        : nullptr;
    if (!ctx->m_clear_all) {
        if (ctx->logged_error != 3) { Log(*ctx, 2, "log.method_missing", "No Skill Cooldown: cooldown reset method not found"); ctx->logged_error = 3; }
        return false;
    }
    // SP fill (AliveProperty) and charge fill (SkillProperty -> Skill -> CoolDown).
    ctx->cls_alive_property = find_class(api, kNs, kClsAliveProperty);
    ctx->cls_skill_property = find_class(api, kNs, kClsSkillProperty);
    ctx->cls_cool_down = find_class(api, kNs, kClsCoolDown);
    if (ctx->cls_alive_property) {
        ctx->m_get_max_sp = api->il2cpp_class_get_method_from_name(ctx->cls_alive_property, kMGetMaxSp, 0);
        ctx->m_set_sp = api->il2cpp_class_get_method_from_name(ctx->cls_alive_property, kMSetSp, 2);
    }
    if (ctx->cls_skill_property) {
        ctx->m_get_skill_property = nullptr; // resolved lazily on the entity's runtime class
        ctx->m_get_skills = api->il2cpp_class_get_method_from_name(ctx->cls_skill_property, kMGetSkills, 0);
    }
    if (ctx->cls_cool_down) {
        ctx->f_charge_max = api->il2cpp_class_get_field_from_name(ctx->cls_cool_down, kFChargeMax);
        if (ctx->f_charge_max && cabbird::sdk::il2cpp::Context(*api).TypeName(
                api->il2cpp_field_get_type(ctx->f_charge_max)) != "System.Int32")
            ctx->f_charge_max = nullptr;
    }
    // Pet Q's joint-strike timer is separate from SkillProperty's CoolDown list.
    // Resolve the full shape: it is a float setter, not the game's MyFloat type.
    cabbird::sdk::il2cpp::Context runtime(*api);
    ctx->cls_pet_data = runtime.FindClass("Assembly-CSharp.dll", kNs, "PetData");
    if (ctx->cls_pet_data) {
        const auto* setter = runtime.FindMethodBySignature(ctx->cls_pet_data, kMSetJointStrikeCd, {"System.Single"});
        uint32_t implementation{};
        if (setter && runtime.TypeName(api->il2cpp_method_get_return_type(setter)) == "System.Void" &&
            (api->il2cpp_method_get_flags(setter, &implementation) & 0x10u) == 0) {
            ctx->m_set_joint_strike_cd = setter;
        }
    }
    // Mount dodge is not part of SkillProperty.skills. Resolve its independent
    // CoolDown and use the same SetCoolTime/charge reset as ClearAllSkillCoolDown.
    const auto verified_method = [&](CabbirdIl2CppClassV1* klass, const char* name,
            std::initializer_list<const char*> parameters, const char* result, bool is_static) {
        const auto* method = runtime.FindMethodBySignature(klass, name, parameters);
        uint32_t implementation{};
        return method && runtime.TypeName(api->il2cpp_method_get_return_type(method)) == result &&
            ((api->il2cpp_method_get_flags(method, &implementation) & 0x10u) != 0) == is_static
            ? method : nullptr;
    };
    ctx->cls_mount_data = runtime.FindClass("Assembly-CSharp.dll", kNs, "MountData");
    ctx->m_get_dodge_cool_down = verified_method(ctx->cls_mount_data, "get_dodgeCoolDown", {},
        "Lens.Gameplay.Modules.BigWorld.CoolDown", false);
    ctx->m_set_cool_time = verified_method(ctx->cls_cool_down, "SetCoolTime",
        {"Lens.Gameplay.Modules.BigWorld.MyFloat"}, "System.Void", false);
    ctx->m_float_to_my_float = verified_method(runtime.FindClass("Assembly-CSharp.dll", kNs, "MyFloat"),
        "op_Implicit", {"System.Single"}, "Lens.Gameplay.Modules.BigWorld.MyFloat", true);
    ctx->m_set_current_charge = verified_method(ctx->cls_cool_down, kMSetCurrentCharge,
        {"System.Int32"}, "System.Void", false);
    ctx->metadata_ok.store(true, std::memory_order_relaxed);
    if (ctx->logged_error != 0) { Log(*ctx, 1, "log.ready", "No Skill Cooldown: metadata ready"); ctx->logged_error = 0; }
    if (!ctx->m_set_joint_strike_cd) {
        Log(*ctx, 2, "log.pet_method_missing", "No Skill Cooldown: pet joint-strike cooldown metadata is unavailable");
    }
    if (!ctx->m_get_dodge_cool_down || !ctx->m_set_cool_time || !ctx->m_float_to_my_float ||
        !ctx->m_set_current_charge || !ctx->f_charge_max) {
        Log(*ctx, 2, "log.mount_method_missing", "No Skill Cooldown: mount dodge cooldown metadata is unavailable");
    }
    return true;
}

// Resolve an instance method on the object's own runtime class.
const CabbirdMethodInfoV1* resolve_instance_method(
    const CabbirdIl2CppApiV1* api, uint64_t obj, const char* name) {
    if (!api || !obj || !api->il2cpp_object_get_class || !api->il2cpp_class_get_method_from_name) return nullptr;
    CabbirdIl2CppClassV1* klass = api->il2cpp_object_get_class(reinterpret_cast<CabbirdIl2CppObjectV1*>(obj));
    if (!klass) return nullptr;
    return api->il2cpp_class_get_method_from_name(klass, name, 0);
}

// Fill SP on the entity's AliveProperty (R needs it in addition to the charge fill).
void fill_energy(const CabbirdIl2CppApiV1* api, Ctx* ctx, uint64_t aliveData) {
    if (!ctx->m_get_max_sp || !ctx->m_set_sp) return;
    if (!ctx->m_get_alive_property) {
        ctx->m_get_alive_property = resolve_instance_method(api, aliveData, kMGetAliveProperty);
    }
    if (!ctx->m_get_alive_property) return;
    CabbirdIl2CppObjectV1* exc = nullptr;
    CabbirdIl2CppObjectV1* prop = api->il2cpp_runtime_invoke(
        ctx->m_get_alive_property, reinterpret_cast<CabbirdIl2CppObjectV1*>(aliveData), nullptr, &exc);
    if (exc || !prop) return;
    float max_sp = 0.0f;
    CabbirdIl2CppObjectV1* boxed = api->il2cpp_runtime_invoke(ctx->m_get_max_sp, prop, nullptr, &exc);
    if (!exc && boxed) {
        void* unboxed = api->il2cpp_object_unbox(boxed);
        if (unboxed) max_sp = *reinterpret_cast<float*>(unboxed);
    }
    float sp = max_sp;
    uint8_t flag = 1;
    void* args[2] = {&sp, &flag};
    api->il2cpp_runtime_invoke(ctx->m_set_sp, prop, args, &exc);
}

// Clear one entity's skill cooldown via the game's own static helper.
bool clear_one(const CabbirdIl2CppApiV1* api, Ctx* ctx, uint64_t data) {
    if (!ptr_ok(data)) return false;
    void* args[1] = {reinterpret_cast<void*>(data)};
    CabbirdIl2CppObjectV1* exception = nullptr;
    api->il2cpp_runtime_invoke(ctx->m_clear_all, nullptr, args, &exception);
    fill_energy(api, ctx, data);
    return exception == nullptr;
}

// Fill the entity's skill charge (set_currentChargeCount = chargeMaxCount per skill).
void fill_charge(const CabbirdIl2CppApiV1* api, Ctx* ctx, uint64_t aliveData) {
    if (!ctx->m_get_skills || !ctx->m_set_current_charge || !ctx->f_charge_max) return;
    if (!ctx->m_get_skill_property) {
        ctx->m_get_skill_property = resolve_instance_method(api, aliveData, kMGetSkillProperty);
    }
    if (!ctx->m_get_skill_property) return;
    CabbirdIl2CppObjectV1* exc = nullptr;
    CabbirdIl2CppObjectV1* skillProp = api->il2cpp_runtime_invoke(
        ctx->m_get_skill_property, reinterpret_cast<CabbirdIl2CppObjectV1*>(aliveData), nullptr, &exc);
    if (exc || !skillProp) return;
    CabbirdIl2CppObjectV1* skills = api->il2cpp_runtime_invoke(ctx->m_get_skills, skillProp, nullptr, &exc);
    if (exc || !skills) return;
    // Use the managed collection contract instead of assuming List<T>/array offsets.
    cabbird::sdk::il2cpp::Context runtime(*api);
    auto* listClass = api->il2cpp_object_get_class(skills);
    const auto* getCount = runtime.FindMethodBySignature(listClass, "get_Count", {});
    const auto* getItem = runtime.FindMethodBySignature(listClass, "get_Item", {"System.Int32"});
    if (!getCount || !getItem ||
        runtime.TypeName(api->il2cpp_method_get_return_type(getCount)) != "System.Int32") return;
    auto itemType = runtime.TypeName(api->il2cpp_method_get_return_type(getItem));
    std::replace(itemType.begin(), itemType.end(), '/', '.');
    if (itemType != "Lens.Gameplay.Modules.BigWorld.SkillProperty.Skill") return;
    CabbirdIl2CppObjectV1* boxedCount = nullptr;
    if (!runtime.Invoke(getCount, skills, nullptr, &boxedCount) || !boxedCount) return;
    const auto* count = static_cast<const int32_t*>(api->il2cpp_object_unbox(boxedCount));
    if (!count || *count <= 0 || *count > 64) return;
    const int32_t size = *count;
    for (int32_t i = 0; i < size; ++i) {
        CabbirdIl2CppObjectV1* skill = nullptr;
        void* itemArgs[]{&i};
        if (!runtime.Invoke(getItem, skills, itemArgs, &skill) || !skill) continue;
        if (!ctx->m_get_cool_down) {
            CabbirdIl2CppClassV1* skill_klass = api->il2cpp_object_get_class(
                skill);
            if (skill_klass) {
                ctx->m_get_cool_down = api->il2cpp_class_get_method_from_name(skill_klass, kMGetCoolDown, 0);
            }
        }
        if (!ctx->m_get_cool_down) continue;
        CabbirdIl2CppObjectV1* coolDown = api->il2cpp_runtime_invoke(
            ctx->m_get_cool_down, skill, nullptr, &exc);
        if (exc || !coolDown) { exc = nullptr; continue; }
        int32_t cmax = 0;
        api->il2cpp_field_get_value(coolDown, ctx->f_charge_max, &cmax);
        int32_t value = cmax;
        void* args[1] = {&value};
        api->il2cpp_runtime_invoke(ctx->m_set_current_charge, coolDown, args, &exc);
        exc = nullptr;
    }
}

void clear_pet_joint_strike(const CabbirdIl2CppApiV1* api, Ctx* ctx, uint64_t data) {
    if (!ctx->m_set_joint_strike_cd) return;
    auto* object = reinterpret_cast<CabbirdIl2CppObjectV1*>(data);
    if (!api->il2cpp_class_is_assignable_from(ctx->cls_pet_data, api->il2cpp_object_get_class(object))) return;
    float zero{};
    void* args[]{&zero};
    CabbirdIl2CppObjectV1* result{};
    static_cast<void>(cabbird::sdk::il2cpp::Context(*api).Invoke(ctx->m_set_joint_strike_cd, object, args, &result));
}

void clear_mount_dodge(const CabbirdIl2CppApiV1* api, Ctx* ctx, uint64_t data) {
    if (!ctx->m_get_dodge_cool_down || !ctx->m_set_cool_time || !ctx->m_float_to_my_float ||
        !ctx->m_set_current_charge || !ctx->f_charge_max) return;
    auto* object = reinterpret_cast<CabbirdIl2CppObjectV1*>(data);
    if (!api->il2cpp_class_is_assignable_from(ctx->cls_mount_data, api->il2cpp_object_get_class(object))) return;
    cabbird::sdk::il2cpp::Context runtime(*api);
    CabbirdIl2CppObjectV1* cooldown{};
    if (!runtime.Invoke(ctx->m_get_dodge_cool_down, object, nullptr, &cooldown) || !cooldown) return;
    float zero{};
    void* convert_args[]{&zero};
    CabbirdIl2CppObjectV1* boxed_zero{};
    if (!runtime.Invoke(ctx->m_float_to_my_float, nullptr, convert_args, &boxed_zero) || !boxed_zero) return;
    // MyFloat has its own representation; never pass a raw float as that struct.
    void* encoded_zero = api->il2cpp_object_unbox(boxed_zero);
    if (!encoded_zero) return;
    void* time_args[]{encoded_zero};
    CabbirdIl2CppObjectV1* result{};
    if (!runtime.Invoke(ctx->m_set_cool_time, cooldown, time_args, &result)) return;
    int32_t charges{};
    api->il2cpp_field_get_value(cooldown, ctx->f_charge_max, &charges);
    void* charge_args[]{&charges};
    static_cast<void>(runtime.Invoke(ctx->m_set_current_charge, cooldown, charge_args, &result));
}

// Enumerate the entity source and fill the character, heroes, pets and mounts.
// Each target is identified by its data-class name via the entities `lookup`, and the
// managed object address is the entity's own id.
void fill_all_entities(const CabbirdIl2CppApiV1* api, Ctx* ctx) {
    if (!ctx->entities || !ctx->entities->entity_count || !ctx->entities->entity_at ||
        !ctx->entities->lookup) return;
    const uint32_t count = ctx->entities->entity_count(ctx->entities->user);
    if (count == 0 || count > 4096) return;
    uint32_t cleared = 0;
    uint32_t pets = 0;
    for (uint32_t i = 0; i < count; ++i) {
        CabbirdUnityEntityV1 e{};
        e.struct_size = sizeof(e);
        if (ctx->entities->entity_at(ctx->entities->user, i, &e).code != CABBIRD_STATUS_V1_OK) continue;
        const uint64_t key = e.entity_id;
        if (!ptr_ok(key)) continue;
        CabbirdUnityEntitiesLookupV1 lk{};
        lk.struct_size = sizeof(lk);
        if (ctx->entities->lookup(ctx->entities->user, key, &lk).code != CABBIRD_STATUS_V1_OK) continue;
        if (!std::strstr(lk.data_class, "PlayerData") &&
            !std::strstr(lk.data_class, "HeroData") &&
            !std::strstr(lk.data_class, "PetData") &&
            !std::strstr(lk.data_class, "KiBoData") &&
            !std::strstr(lk.data_class, "MountData")) continue;
        // Riding skills belong to MountData (also AliveData), not the following
        // PetData. Use the same reset and charge path for that separate entity.
        // `e.entity_id` is the managed data object's address.
        const uint64_t data = e.entity_data ? e.entity_data : key;
        if (!ptr_ok(data)) continue;
        ++pets;
        if (clear_one(api, ctx, data)) ++cleared;
        fill_charge(api, ctx, data);
        clear_pet_joint_strike(api, ctx, data);
        clear_mount_dodge(api, ctx, data);
    }
    if (!ctx->logged_entities) {
        const std::string counts[]{std::to_string(pets), std::to_string(cleared)};
        const std::string_view arguments[]{counts[0], counts[1]};
        Log(*ctx, 1, "log.filled", "No Skill Cooldown: filled {0} entities, cleared {1}", arguments);
        ctx->logged_entities = true;
    }
}

CabbirdStatusV1 CABBIRD_CALL runtime_tick(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        Ctx* ctx = static_cast<Ctx*>(user);
        if (!ctx || !api) return Ok();
        if (api->struct_size < sizeof(*api) || api->api_version != 1 ||
            !api->il2cpp_class_get_methods || !api->il2cpp_method_get_name ||
            !api->il2cpp_method_get_param_count || !api->il2cpp_method_get_param ||
            !api->il2cpp_method_get_return_type || !api->il2cpp_class_get_parent ||
            !api->il2cpp_type_get_name || !api->il2cpp_free || !api->il2cpp_object_unbox ||
            !api->il2cpp_field_get_type || !api->il2cpp_method_get_flags ||
            !api->il2cpp_image_get_name || !api->il2cpp_class_is_assignable_from)
            return {CABBIRD_STATUS_V1_UNAVAILABLE, 0, {}};

        if (!ctx->metadata_ok.load(std::memory_order_relaxed)) {
            if (!resolve_metadata(api, ctx)) return Ok();
        }
        if (ctx->enabled.load(std::memory_order_relaxed)) {
            fill_all_entities(api, ctx);
        }
        return Ok();
    } catch (...) { return {CABBIRD_STATUS_V1_FAILED, 0, {}}; }
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** context) noexcept {
    if (!host || !context) return controls::Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *context = nullptr;
    try {
        auto c = std::make_unique<Ctx>(host);
        c->core = controls::Query<CabbirdCoreServiceV1>(host,CABBIRD_CORE_SERVICE_V1_ID);
        c->il2cpp = controls::Query<CabbirdIl2CppServiceV1>(host,CABBIRD_IL2CPP_SERVICE_V1_ID);
        c->entities = controls::Query<CabbirdUnityEntitiesServiceV1>(host,CABBIRD_UNITY_ENTITIES_SERVICE_V1_ID);
        c->ui = controls::Query<CabbirdUiServiceV1>(host,CABBIRD_UI_SERVICE_V1_ID);
        c->lifecycle = controls::Query<CabbirdGameLifecycleServiceV1>(host,CABBIRD_GAME_LIFECYCLE_SERVICE_V1_ID);
        if (!c->core || !c->core->log || !c->il2cpp || !c->il2cpp->with_runtime ||
            !c->entities || !c->entities->entity_count || !c->entities->entity_at || !c->entities->lookup ||
            !c->lifecycle || !c->lifecycle->register_stop_cleanup || !c->lifecycle->unregister_stop_cleanup ||
            !ControlsAvailable(c->ui)) return controls::Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const auto controlsStatus = BindControls(*c,host);
        if (!Succeeded(controlsStatus)) return controlsStatus;
        const auto cleanup = c->lifecycle->register_stop_cleanup(c->lifecycle->user,Cleanup,c.get(),&c->cleanup);
        if (!Succeeded(cleanup)) return cleanup;
        *context = c.release();
        return Ok();
    } catch (...) { return controls::Status(CABBIRD_STATUS_V1_FAILED); }
}
CabbirdStatusV1 CABBIRD_CALL Start(void* context) noexcept {
    try { static_cast<Ctx*>(context)->running.store(true); return Ok(); }
    catch (...) { return controls::Status(CABBIRD_STATUS_V1_FAILED); }
}
CabbirdStatusV1 CABBIRD_CALL Stop(void* context, uint32_t) noexcept {
    try {
        auto& c = *static_cast<Ctx*>(context);
        c.running.store(false); c.enabled.store(false);
        const bool hotkeysSaved = c.hotkeys.Stop();
        const bool settingsSaved = c.config.Stop();
        if (c.cleanup.id) {
            const auto status = c.lifecycle->unregister_stop_cleanup(c.lifecycle->user,c.cleanup);
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) return status;
            c.cleanup = {};
        }
        return hotkeysSaved && settingsSaved ? Ok() : controls::Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return controls::Status(CABBIRD_STATUS_V1_FAILED); }
}
void CABBIRD_CALL Unload(void* context) noexcept { try { delete static_cast<Ctx*>(context); } catch (...) {} }
void CABBIRD_CALL Update(void* context, double) noexcept {
    try {
        auto& c = *static_cast<Ctx*>(context);
        if (!c.running.load()) return;
        { std::scoped_lock lock(c.settingsMutex); c.enabled.store(c.desired != 0); }
        c.hotkeys.Update();
        if (!c.enabled.load()) return;
        const auto status = c.il2cpp->with_runtime(c.il2cpp->user,runtime_tick,&c);
        if (!Succeeded(status) && c.logged_error != 100 + static_cast<int>(status.code)) {
            const auto code = std::to_string(status.code);
            const std::string_view arguments[]{code};
            Log(c,2,"log.runtime_failed","No Skill Cooldown: runtime access failed ({0})",arguments);
            c.logged_error = 100 + static_cast<int>(status.code);
        }
    } catch (...) {}
}
void CABBIRD_CALL Draw(void* context, const CabbirdUiServiceV1*) noexcept {
    try {
        auto& c = *static_cast<Ctx*>(context);
        std::scoped_lock lock(c.settingsMutex);
        const auto before = SettingsDocument(c);
        {
            cabbird::sdk::PluginWindow window(c.ui,c.text.Label("window.title","No Skill Cooldown","no-skill-cd"),
                c.width,c.height,c.windowInitialized);
            if (window) {
                int enabled = c.desired;
                if (c.ui->checkbox(c.ui->user,StringView(c.text.Text("settings.enabled","Enable no skill cooldown")),&enabled)) {
                    c.desired = enabled; c.enabled.store(enabled != 0);
                }
                c.hotkeys.Draw(c.ui);
            } else c.hotkeys.CancelCapture();
        }
        if (before != SettingsDocument(c)) SaveSettingsLocked(c);
    } catch (...) {}
}

}  // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(
    CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor) ||
        descriptor->api_major != CABBIRD_PLUGIN_API_V1_MAJOR) {
        return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};
    }
    *descriptor = {
        sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
        StringView("nekohiko.no-skill-cd"),
        StringView("No Skill Cooldown"),
        StringView("NEKONIKO"),
        StringView("1.0.0"),
        Load, Start, Stop, Unload, Update, Draw};
    return Ok();
}
