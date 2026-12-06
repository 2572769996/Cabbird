// plugin.cpp -- No Skill Cooldown for Azur Promilia (Cabbird built-in).
//
// Clears skill cooldowns and charge for the controlled character (E/R), the pet
// (Q), and the ridden mount. Enabled/disabled via on_start / on_stop; no UI.
//
// Targets come from EntityManager's live EntityHandle list, independently of the
// host's entity snapshot limits. Classes, fields and methods are resolved through
// runtime metadata; no game offsets or RVAs are hard-coded.
//
// DOMAIN: every IL2CPP call below runs inside on_update's with_runtime callback
// (Game domain).  on_draw is a no-op.

#include "cabbird/sdk/cabbird_sdk.h"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/sdk/localization.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using cabbird::sdk::StringView;
using cabbird::sdk::Ok;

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

constexpr uint32_t kFillIntervalMilliseconds = 100;
constexpr uint32_t kReportIntervalSeconds = 30;
constexpr int32_t kMaximumLiving = 4096;

// Never trust a pointer: only dereference values in a sane user-mode range.
inline bool ptr_ok(uintptr_t p) {
    return p > 0x10000 && p < 0x00007FFFFFFFFFFFull;
}

struct Ctx {
    explicit Ctx(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    const CabbirdCoreServiceV1* core = nullptr;
    const CabbirdIl2CppServiceV1* il2cpp = nullptr;

    // Written in on_start/on_stop, read in Game.
    std::atomic<bool> enabled{false};

    // Game-domain cached metadata (runtime-owned; safe across frames).
    CabbirdIl2CppClassV1* cls_skill_cd_mgr = nullptr;
    CabbirdIl2CppClassV1* cls_alive_property = nullptr;
    CabbirdIl2CppClassV1* cls_skill_property = nullptr;
    CabbirdIl2CppClassV1* cls_cool_down = nullptr;
    CabbirdIl2CppClassV1* cls_pet_data = nullptr;
    CabbirdIl2CppClassV1* cls_mount_data = nullptr;
    CabbirdIl2CppClassV1* cls_entity_manager = nullptr;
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
    std::chrono::steady_clock::time_point last_fill{};
    std::chrono::steady_clock::time_point last_report{};
    uint32_t living = 0;
    uint32_t filled = 0;
    uint32_t cleared = 0;
    const CabbirdMethodInfoV1* m_handle_valid = nullptr;
    const CabbirdMethodInfoV1* m_handle_entity = nullptr;
    CabbirdFieldInfoV1* f_manager_instance = nullptr;
    CabbirdFieldInfoV1* f_entity_list = nullptr;
    CabbirdFieldInfoV1* f_entity_data = nullptr;
    bool entities_ok = false;
    const char* entities_missing = nullptr;
    std::vector<uint64_t> targets;
};

void Log(Ctx& ctx, uint32_t level, std::string_view text) noexcept {
    try {
        if (ctx.core && ctx.core->log)
            ctx.core->log(ctx.core->user, level, StringView(text));
    } catch (...) {}
}

const CabbirdMethodInfoV1* VerifiedMethod(const cabbird::sdk::il2cpp::Context& runtime,
        CabbirdIl2CppClassV1* klass, const char* name,
        std::initializer_list<const char*> parameters, const char* result, bool is_static = false) {
    const auto* method = runtime.FindMethodBySignature(klass, name, parameters);
    if (!method) return nullptr;
    const auto& api = runtime.Functions();
    auto return_type = runtime.TypeName(api.il2cpp_method_get_return_type(method));
    std::replace(return_type.begin(), return_type.end(), '/', '.');
    uint32_t implementation{};
    return return_type == result &&
        ((api.il2cpp_method_get_flags(method, &implementation) & 0x10u) != 0) == is_static
        ? method : nullptr;
}

void report(Ctx& ctx) {
    const auto now = std::chrono::steady_clock::now();
    if (now - ctx.last_report < std::chrono::seconds(kReportIntervalSeconds)) return;
    ctx.last_report = now;
    const std::string counts[]{std::to_string(ctx.living), std::to_string(ctx.filled),
                               std::to_string(ctx.cleared)};
    const std::string_view arguments[]{counts[0], counts[1], counts[2]};
    Log(ctx, 1, ctx.text.Format("log.filled",
        "No Skill Cooldown: {0} living entities, {1} targeted, {2} cleared", arguments));
}

bool resolve_metadata(const CabbirdIl2CppApiV1* api, Ctx* ctx) {
    if (!api || !api->il2cpp_class_get_method_from_name || !api->il2cpp_runtime_invoke) {
        if (ctx->logged_error != 1) {
            Log(*ctx, 2, ctx->text.Text("log.api_missing", "No Skill Cooldown: IL2CPP metadata APIs unavailable"));
            ctx->logged_error = 1;
        }
        return false;
    }
    cabbird::sdk::il2cpp::Context runtime(*api);
    ctx->cls_skill_cd_mgr = runtime.FindClassAnyImage(kNs, kClsSkillCDManager);
    ctx->m_clear_all = VerifiedMethod(runtime, ctx->cls_skill_cd_mgr, kMClearAll,
        {"Lens.Gameplay.Modules.BigWorld.AliveData"}, "System.Void", true);
    if (!ctx->m_clear_all) {
        if (ctx->logged_error != 3) {
            Log(*ctx, 2, ctx->text.Text("log.method_missing", "No Skill Cooldown: cooldown reset method not found"));
            ctx->logged_error = 3;
        }
        return false;
    }
    // SP fill (AliveProperty) and charge fill (SkillProperty -> Skill -> CoolDown).
    ctx->cls_alive_property = runtime.FindClassAnyImage(kNs, kClsAliveProperty);
    ctx->cls_skill_property = runtime.FindClassAnyImage(kNs, kClsSkillProperty);
    ctx->cls_cool_down = runtime.FindClassAnyImage(kNs, kClsCoolDown);
    if (ctx->cls_alive_property) {
        ctx->m_get_max_sp = VerifiedMethod(runtime, ctx->cls_alive_property, kMGetMaxSp, {}, "System.Single");
        ctx->m_set_sp = VerifiedMethod(runtime, ctx->cls_alive_property, kMSetSp,
            {"System.Single", "System.Boolean"}, "System.Void");
    }
    if (ctx->cls_skill_property) {
        ctx->m_get_skill_property = nullptr; // resolved lazily on the entity's runtime class
        ctx->m_get_skills = VerifiedMethod(runtime, ctx->cls_skill_property, kMGetSkills, {},
            "System.Collections.Generic.List<Lens.Gameplay.Modules.BigWorld.SkillProperty.Skill>");
    }
    if (ctx->cls_cool_down) {
        ctx->f_charge_max = api->il2cpp_class_get_field_from_name(ctx->cls_cool_down, kFChargeMax);
        if (ctx->f_charge_max && (runtime.TypeName(api->il2cpp_field_get_type(ctx->f_charge_max)) != "System.Int32" ||
                (api->il2cpp_field_get_flags(ctx->f_charge_max) & 0x10u) != 0))
            ctx->f_charge_max = nullptr;
    }
    // Pet Q's joint-strike timer is separate from SkillProperty's CoolDown list.
    // Resolve the full shape: it is a float setter, not the game's MyFloat type.
    ctx->cls_pet_data = runtime.FindClass("Assembly-CSharp.dll", kNs, "PetData");
    ctx->m_set_joint_strike_cd = VerifiedMethod(runtime, ctx->cls_pet_data,
        kMSetJointStrikeCd, {"System.Single"}, "System.Void");
    // Mount dodge is not part of SkillProperty.skills. Resolve its independent
    // CoolDown and use the same SetCoolTime/charge reset as ClearAllSkillCoolDown.
    ctx->cls_mount_data = runtime.FindClass("Assembly-CSharp.dll", kNs, "MountData");
    ctx->m_get_dodge_cool_down = VerifiedMethod(runtime, ctx->cls_mount_data, "get_dodgeCoolDown", {},
        "Lens.Gameplay.Modules.BigWorld.CoolDown", false);
    ctx->m_set_cool_time = VerifiedMethod(runtime, ctx->cls_cool_down, "SetCoolTime",
        {"Lens.Gameplay.Modules.BigWorld.MyFloat"}, "System.Void", false);
    ctx->m_float_to_my_float = VerifiedMethod(runtime, runtime.FindClass("Assembly-CSharp.dll", kNs, "MyFloat"),
        "op_Implicit", {"System.Single"}, "Lens.Gameplay.Modules.BigWorld.MyFloat", true);
    ctx->m_set_current_charge = VerifiedMethod(runtime, ctx->cls_cool_down, kMSetCurrentCharge,
        {"System.Int32"}, "System.Void", false);
    ctx->metadata_ok.store(true, std::memory_order_relaxed);
    if (ctx->logged_error != 0) {
        Log(*ctx, 1, ctx->text.Text("log.ready", "No Skill Cooldown: metadata ready"));
        ctx->logged_error = 0;
    }
    if (!ctx->m_set_joint_strike_cd) {
        Log(*ctx, 2, ctx->text.Text("log.pet_method_missing", "No Skill Cooldown: pet joint-strike cooldown metadata is unavailable"));
    }
    if (!ctx->m_get_dodge_cool_down || !ctx->m_set_cool_time || !ctx->m_float_to_my_float ||
        !ctx->m_set_current_charge || !ctx->f_charge_max) {
        Log(*ctx, 2, ctx->text.Text("log.mount_method_missing", "No Skill Cooldown: mount dodge cooldown metadata is unavailable"));
    }
    return true;
}

// Resolve an instance method on the object's own runtime class.
const CabbirdMethodInfoV1* resolve_instance_method(
    const CabbirdIl2CppApiV1* api, uint64_t obj, const char* name, const char* result) {
    if (!api || !obj || !api->il2cpp_object_get_class || !api->il2cpp_class_get_method_from_name) return nullptr;
    CabbirdIl2CppClassV1* klass = api->il2cpp_object_get_class(reinterpret_cast<CabbirdIl2CppObjectV1*>(obj));
    if (!klass) return nullptr;
    return VerifiedMethod(cabbird::sdk::il2cpp::Context(*api), klass, name, {}, result);
}

// Fill SP on the entity's AliveProperty (R needs it in addition to the charge fill).
void fill_energy(const CabbirdIl2CppApiV1* api, Ctx* ctx, uint64_t aliveData) {
    if (!ctx->m_get_max_sp || !ctx->m_set_sp) return;
    if (!ctx->m_get_alive_property) {
        ctx->m_get_alive_property = resolve_instance_method(api, aliveData, kMGetAliveProperty,
            "Lens.Gameplay.Modules.BigWorld.AliveProperty");
    }
    if (!ctx->m_get_alive_property) return;
    CabbirdIl2CppObjectV1* exc = nullptr;
    CabbirdIl2CppObjectV1* prop = api->il2cpp_runtime_invoke(
        ctx->m_get_alive_property, reinterpret_cast<CabbirdIl2CppObjectV1*>(aliveData), nullptr, &exc);
    if (exc || !prop) return;
    CabbirdIl2CppObjectV1* boxed = api->il2cpp_runtime_invoke(ctx->m_get_max_sp, prop, nullptr, &exc);
    if (exc || !boxed) return;
    const auto* max_sp = static_cast<const float*>(api->il2cpp_object_unbox(boxed));
    if (!max_sp) return;
    float sp = *max_sp;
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
        ctx->m_get_skill_property = resolve_instance_method(api, aliveData, kMGetSkillProperty,
            "Lens.Gameplay.Modules.BigWorld.SkillProperty");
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
    const auto* getCount = VerifiedMethod(runtime, listClass, "get_Count", {}, "System.Int32");
    const auto* getItem = VerifiedMethod(runtime, listClass, "get_Item", {"System.Int32"},
        "Lens.Gameplay.Modules.BigWorld.SkillProperty.Skill");
    if (!getCount || !getItem) return;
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
                ctx->m_get_cool_down = VerifiedMethod(runtime, skill_klass, kMGetCoolDown, {},
                    "Lens.Gameplay.Modules.BigWorld.CoolDown");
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

// Resolve once when the world classes become available, including the generic base's
// static singleton slot. Field access stays in IL2CPP, so no object layout is assumed.
bool ResolveEntities(const CabbirdIl2CppApiV1* api, Ctx* ctx) {
    cabbird::sdk::il2cpp::Context runtime(*api);
    ctx->cls_entity_manager = runtime.FindClassAnyImage(kNs, "EntityManager");
    auto* handle = runtime.FindClassAnyImage(kNs, "EntityHandle");
    auto* entity = runtime.FindClassAnyImage(kNs, "Entity");
    ctx->m_handle_valid = VerifiedMethod(runtime, handle, "IsValid", {}, "System.Boolean");
    ctx->m_handle_entity = VerifiedMethod(runtime, handle, "get_entity", {},
        "Lens.Gameplay.Modules.BigWorld.Entity");
    ctx->f_manager_instance = runtime.FindField(ctx->cls_entity_manager, "p_instance");
    if (ctx->f_manager_instance && (api->il2cpp_field_get_flags(ctx->f_manager_instance) & 0x10u) == 0)
        ctx->f_manager_instance = nullptr;
    const auto field = [&](CabbirdIl2CppClassV1* klass, const char* name, const char* type) {
        auto* value = runtime.FindField(klass, name);
        return value && (api->il2cpp_field_get_flags(value) & 0x10u) == 0 &&
            runtime.TypeName(api->il2cpp_field_get_type(value)) == type ? value : nullptr;
    };
    ctx->f_entity_list = field(ctx->cls_entity_manager, "m_entityList",
        "System.Collections.Generic.List<Lens.Gameplay.Modules.BigWorld.EntityHandle>");
    ctx->f_entity_data = field(entity, "data", "Lens.Gameplay.Modules.BigWorld.BaseData");
    const char* missing = !ctx->cls_entity_manager ? "EntityManager" :
        !handle ? "EntityHandle" : !entity ? "Entity" :
        !ctx->m_handle_valid ? "EntityHandle.IsValid" :
        !ctx->m_handle_entity ? "EntityHandle.get_entity" :
        !ctx->f_manager_instance ? "EntityManager.p_instance" :
        !ctx->f_entity_list ? "EntityManager.m_entityList" :
        !ctx->f_entity_data ? "Entity.data" : nullptr;
    ctx->entities_ok = missing == nullptr;
    if (missing != ctx->entities_missing) {
        ctx->entities_missing = missing;
        if (missing) {
            const std::string_view arguments[]{missing};
            Log(*ctx, 2, ctx->text.Format("log.entities_missing",
                "No Skill Cooldown: the entity list of the game is not usable, {0} is missing or of another type",
                arguments));
        }
    }
    return ctx->entities_ok;
}

// A valid handle can outlive its entity. Keep the fallible object metadata read in
// a POD-only SEH leaf, and release each allocated type name after matching it.
const char* RawClassName(const CabbirdIl2CppApiV1* api, CabbirdIl2CppObjectV1* object) noexcept {
    __try {
        auto* klass = api->il2cpp_object_get_class(object);
        auto* type = klass ? api->il2cpp_class_get_type(klass) : nullptr;
        return type ? api->il2cpp_type_get_name(type) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

void FindTargets(const CabbirdIl2CppApiV1* api, Ctx& ctx) {
    ctx.targets.clear();
    ctx.living = 0;
    CabbirdIl2CppObjectV1* instance = nullptr;
    // Scene transitions replace this singleton; never cache its object address.
    api->il2cpp_field_static_get_value(ctx.f_manager_instance, &instance);
    if (!instance || !api->il2cpp_class_is_assignable_from(ctx.cls_entity_manager,
            api->il2cpp_object_get_class(instance))) return;
    CabbirdIl2CppObjectV1* list = nullptr;
    api->il2cpp_field_get_value(instance, ctx.f_entity_list, &list);
    if (!list) return;
    cabbird::sdk::il2cpp::Context runtime(*api);
    auto* list_class = api->il2cpp_object_get_class(list);
    const auto* get_count = VerifiedMethod(runtime, list_class, "get_Count", {}, "System.Int32");
    const auto* get_item = VerifiedMethod(runtime, list_class, "get_Item", {"System.Int32"},
        "Lens.Gameplay.Modules.BigWorld.EntityHandle");
    if (!get_count || !get_item) return;
    CabbirdIl2CppObjectV1* boxed_count = nullptr;
    if (!runtime.Invoke(get_count, list, nullptr, &boxed_count) || !boxed_count) return;
    const auto* count = static_cast<const int32_t*>(api->il2cpp_object_unbox(boxed_count));
    if (!count || *count <= 0) return;
    ctx.living = static_cast<uint32_t>(*count);
    const int32_t size = std::min(*count, kMaximumLiving);
    for (int32_t index = 0; index < size; ++index) {
        void* item_args[]{&index};
        CabbirdIl2CppObjectV1* handle = nullptr;
        if (!runtime.Invoke(get_item, list, item_args, &handle) || !handle) continue;
        // EntityHandle is a reference class in both JP dumps; its instance is not unboxed.
        CabbirdIl2CppObjectV1* boxed_valid = nullptr;
        if (!runtime.Invoke(ctx.m_handle_valid, handle, nullptr, &boxed_valid) || !boxed_valid) continue;
        const auto* valid = static_cast<const bool*>(api->il2cpp_object_unbox(boxed_valid));
        if (!valid || !*valid) continue;
        CabbirdIl2CppObjectV1* entity = nullptr;
        if (!runtime.Invoke(ctx.m_handle_entity, handle, nullptr, &entity) || !entity) continue;
        CabbirdIl2CppObjectV1* data = nullptr;
        api->il2cpp_field_get_value(entity, ctx.f_entity_data, &data);
        if (!data) continue;
        const char* name = RawClassName(api, data);
        if (!name) continue;
        const bool target = std::strcmp(name, "Lens.Gameplay.Modules.BigWorld.PlayerData") == 0 ||
            std::strcmp(name, "Lens.Gameplay.Modules.BigWorld.HeroData") == 0 ||
            std::strcmp(name, "Lens.Gameplay.Modules.BigWorld.PetData") == 0 ||
            std::strcmp(name, "Lens.Gameplay.Modules.BigWorld.KiBoData") == 0 ||
            std::strcmp(name, "Lens.Gameplay.Modules.BigWorld.MountData") == 0;
        api->il2cpp_free(const_cast<char*>(name));
        if (target) ctx.targets.push_back(reinterpret_cast<uint64_t>(data));
    }
}

void fill_all_entities(const CabbirdIl2CppApiV1* api, Ctx* ctx) {
    ctx->filled = 0;
    ctx->cleared = 0;
    if (!ctx->entities_ok && !ResolveEntities(api, ctx)) {
        report(*ctx);
        return;
    }
    FindTargets(api, *ctx);
    for (const auto data : ctx->targets) {
        if (!ptr_ok(data)) continue;
        ++ctx->filled;
        if (clear_one(api, ctx, data)) ++ctx->cleared;
        fill_charge(api, ctx, data);
        clear_pet_joint_strike(api, ctx, data);
        clear_mount_dodge(api, ctx, data);
    }
    report(*ctx);
    ctx->targets.clear();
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
            !api->il2cpp_image_get_name || !api->il2cpp_class_is_assignable_from ||
            !api->il2cpp_domain_get || !api->il2cpp_domain_get_assemblies ||
            !api->il2cpp_assembly_get_image || !api->il2cpp_class_from_name ||
            !api->il2cpp_class_get_field_from_name || !api->il2cpp_class_get_method_from_name ||
            !api->il2cpp_runtime_invoke || !api->il2cpp_object_get_class ||
            !api->il2cpp_class_get_type || !api->il2cpp_field_get_value ||
            !api->il2cpp_field_static_get_value || !api->il2cpp_field_get_flags)
            return {CABBIRD_STATUS_V1_UNAVAILABLE, 0, {}};

        if (!ctx->metadata_ok.load(std::memory_order_relaxed)) {
            if (!resolve_metadata(api, ctx)) return Ok();
        }
        if (ctx->enabled.load(std::memory_order_relaxed)) {
            const auto now = std::chrono::steady_clock::now();
            if (now - ctx->last_fill >= std::chrono::milliseconds(kFillIntervalMilliseconds)) {
                ctx->last_fill = now;
                fill_all_entities(api, ctx);
            }
        }
        return Ok();
    } catch (...) { return {CABBIRD_STATUS_V1_FAILED, 0, {}}; }
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** context) {
    if (!host || !context) return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};
    Ctx* ctx = new (std::nothrow) Ctx(host);
    if (!ctx) return {CABBIRD_STATUS_V1_FAILED, 0, {nullptr, 0}};
    *context = ctx;

    const cabbird::sdk::Host services(host);
    ctx->core = services.Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID,
                                                      CABBIRD_CORE_SERVICE_V1_VERSION).get();
    ctx->il2cpp = services.Query<CabbirdIl2CppServiceV1>(CABBIRD_IL2CPP_SERVICE_V1_ID,
                                                         CABBIRD_IL2CPP_SERVICE_V1_VERSION).get();
    return Ok();
}

CabbirdStatusV1 CABBIRD_CALL Start(void* context) {
    Ctx* ctx = static_cast<Ctx*>(context);
    if (ctx) ctx->enabled.store(true, std::memory_order_relaxed);
    return Ok();
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* context, uint32_t) {
    Ctx* ctx = static_cast<Ctx*>(context);
    if (ctx) ctx->enabled.store(false, std::memory_order_relaxed);
    return Ok();
}

void CABBIRD_CALL Unload(void* context) {
    delete static_cast<Ctx*>(context);
}

void CABBIRD_CALL Update(void* context, double /*delta_seconds*/) {
    try {
        Ctx* ctx = static_cast<Ctx*>(context);
        if (!ctx || !ctx->il2cpp || !ctx->il2cpp->with_runtime) return;

        const CabbirdStatusV1 st = ctx->il2cpp->with_runtime(ctx->il2cpp->user, runtime_tick, ctx);
        if (st.code != CABBIRD_STATUS_V1_OK) {
            if (ctx->logged_error != 100 + (int)st.code) {
                const std::string status = std::to_string(st.code);
                const std::string_view arguments[]{status};
                Log(*ctx, 2, ctx->text.Format("log.runtime_failed", "No Skill Cooldown: runtime access failed ({0})", arguments));
                ctx->logged_error = 100 + (int)st.code;
            }
        }
    } catch (...) {}
}

void CABBIRD_CALL Draw(void* /*context*/, const CabbirdUiServiceV1* /*ui*/) {
    // No UI window: the effect follows the host's enable/disable of this plugin.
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
        StringView("NEKONIKO / CarolBicsi"),
        StringView("1.0.1"),
        Load, Start, Stop, Unload, Update, Draw};
    return Ok();
}
