// Scoped native hooks, installed only after complete runtime method/field validation.
// This file is included after Context inside plugin.cpp's anonymous namespace.
std::atomic<Context*> activeContext{};
struct Callback {
    Context& c;
    CabbirdGenerationHandleV1 lease{};
    explicit Callback(Context& c, const MethodHook& hook) : c(c) {
        if (!Succeeded(c.hooks->begin_callback(c.hooks->user, hook.info.handle, &lease))) lease = {};
    }
    ~Callback() { if (lease.id) static_cast<void>(c.hooks->end_callback(c.hooks->user, lease)); }
    explicit operator bool() const { return lease.id != 0; }
};
bool Matches(const MethodHook& hook, const Method* method) noexcept {
    return !(hook.info.flags & CABBIRD_UNITY_METHOD_HOOK_V1_INTERPRETED) || hook.method == method;
}
bool ControlledStillCurrent(Context& c) noexcept {
    CabbirdUnityPlayerSnapshotV1 snapshot{sizeof(snapshot)};
    return Succeeded(c.player->snapshot(c.player->user, &snapshot)) && PlayerValid(snapshot) &&
        snapshot.entity_id == c.controlledData.load(std::memory_order_acquire);
}
template<class T> bool NativeRead(Context& c, std::uintptr_t object, std::uint32_t offset, T& value) noexcept {
    return object && Succeeded(c.core->read_memory(c.core->user, object + offset,
        {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}
template<class T> bool NativeWrite(Context& c, std::uintptr_t object, std::uint32_t offset, T value) noexcept {
    return object && Succeeded(c.core->write_memory(c.core->user, object + offset,
        {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}));
}
std::uintptr_t NativeData(Context& c, Object* object, const DataRoute& route) noexcept {
    auto value = reinterpret_cast<std::uintptr_t>(object);
    if (route.kind == 1) return value;
    if (route.kind == 3 && !NativeRead(c, value, route.entityOffset, value)) return 0;
    if (route.kind >= 2 && !NativeRead(c, value, route.dataOffset, value)) return 0;
    return route.kind ? value : 0;
}
void __fastcall DodgeDetour(Object* handle, std::int32_t state, const Method* method) noexcept {
    auto* c = activeContext.load(std::memory_order_acquire);
    if (!c) return;
    const auto& hook = c->methodHooks[0];
    using Fn = void(__fastcall*)(Object*, std::int32_t, const Method*);
    const auto original = reinterpret_cast<Fn>(hook.info.original);
    Callback callback(*c, hook);
    if (callback && Matches(hook, method) && c->sprintEnabled.load() && GetCurrentThreadId() == c->gameThread.load() && ControlledStillCurrent(*c) &&
        NativeData(*c, handle, c->handleRoute) == c->controlledData.load()) return;
    try { original(handle, state, method); } catch (...) {}
}
void Stamina(Context& c, std::size_t index, Object* self, float value, const Method* method) {
    const auto& hook = c.methodHooks[index];
    using Fn = void(__fastcall*)(Object*, float, const Method*);
    const auto original = reinterpret_cast<Fn>(hook.info.original);
    Callback callback(c, hook);
    if (callback && Matches(hook, method) && c.sprintEnabled.load() && GetCurrentThreadId() == c.gameThread.load() && ControlledStillCurrent(c) &&
        reinterpret_cast<std::uintptr_t>(self) == c.controlledData.load()) {
        float current{}, maximum = c.maximumStamina.load();
        const auto raw = reinterpret_cast<std::uintptr_t>(self);
        if (index == 1) {
            std::uintptr_t property{};
            if (NativeRead(c, raw, c.mountPropertyOffset, property)) NativeRead(c, property, c.maximumStaminaOffset, maximum);
            NativeRead(c, raw, c.currentMountStaminaOffset, current);
        } else NativeRead(c, raw, c.currentPetStaminaOffset, current);
        if (std::isfinite(value) && value > maximum && value < 100000) c.maximumStamina.store(maximum = value);
        if (std::isfinite(current) && current > maximum && current < 100000) c.maximumStamina.store(maximum = current);
        if (std::isfinite(maximum)) value = std::max(value, maximum);
    }
    original(self, value, method);
}
void __fastcall MountStaminaDetour(Object* self, float value, const Method* method) noexcept {
    if (auto* c = activeContext.load(std::memory_order_acquire)) try { Stamina(*c, 1, self, value, method); } catch (...) {}
}
void __fastcall PetStaminaDetour(Object* self, float value, const Method* method) noexcept {
    if (auto* c = activeContext.load(std::memory_order_acquire)) try { Stamina(*c, 2, self, value, method); } catch (...) {}
}
bool __fastcall BreakLogicDetour(const Method* method) noexcept {
    auto* c = activeContext.load(std::memory_order_acquire); if (!c) return false;
    const auto& hook = c->methodHooks[3];
    using Fn = bool(__fastcall*)(const Method*);
    const auto original = reinterpret_cast<Fn>(hook.info.original);
    Callback callback(*c, hook);
    if (callback && Matches(hook, method) && c->breakEnabled.load() && GetCurrentThreadId() == c->gameThread.load() && c->breaking) return true;
    try { return original(method); } catch (...) { return false; }
}
struct DamageObjects { Context& c; Object *element, *source, *target, *owner; bool valid{}; };
CabbirdStatusV1 CABBIRD_CALL ValidateDamageObjects(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
    try {
        auto& w = *static_cast<DamageObjects*>(raw);
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 2 || !w.element || !w.target)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const auto& v1 = api->v1;
        const auto numeric = [&](Object* value) {
            return !value || v1.il2cpp_class_is_assignable_from(w.c.numericEntityClass, v1.il2cpp_object_get_class(value));
        };
        // GetOutput accepts interfaces. Only the verified concrete game entity
        // and damage element families carry the field layouts used below.
        w.valid = v1.il2cpp_class_is_assignable_from(w.c.damageClass, v1.il2cpp_object_get_class(w.element)) &&
            numeric(w.source) && numeric(w.target) && numeric(w.owner);
        if (w.valid) {
            Runtime runtime(*api, *w.c.core, *w.c.metadata, w.c.cache);
            auto* data = runtime.Read<Object*>(w.target, "data", DataType);
            const auto found = w.c.breaks.find(reinterpret_cast<std::uintptr_t>(data));
            w.valid = found != w.c.breaks.end() && Current(runtime, found->second);
        }
        return Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}
void* __fastcall OutputDetour(void* output, Object* element, Object* source, Object* target, Object* owner,
                              std::int32_t a, std::int32_t b, std::int32_t d, const Method* method) noexcept {
    auto* c = activeContext.load(std::memory_order_acquire); if (!c) return output;
    const auto& hook = c->methodHooks[4];
    using Fn = void*(__fastcall*)(void*, Object*, Object*, Object*, Object*, std::int32_t, std::int32_t, std::int32_t, const Method*);
    const auto original = reinterpret_cast<Fn>(hook.info.original);
    Callback callback(*c, hook);
    bool previous{};
    bool override{};
    const auto address = reinterpret_cast<std::uintptr_t>(element);
    if (callback && Matches(hook, method) && c->breakEnabled.load() && GetCurrentThreadId() == c->gameThread.load() && ControlledStillCurrent(*c) && !c->breaking) {
        DamageObjects objects{*c, element, source, target, owner};
        const auto validated = c->hooks->with_runtime(c->hooks->user, callback.lease, ValidateDamageObjects, &objects);
        const auto controlled = c->controlledData.load();
        const auto victim = Succeeded(validated) && objects.valid ? NativeData(*c, target, c->targetRoute) : 0;
        if (controlled && victim && c->breaks.contains(victim) &&
            (NativeData(*c, source, c->sourceRoute) == controlled || NativeData(*c, owner, c->ownerRoute) == controlled) &&
            NativeRead(*c, address, c->oneBreakOffset, previous)) {
            override = NativeWrite(*c, address, c->oneBreakOffset, true);
        }
    }
    struct Reset {
        Context& c; std::uintptr_t object; bool value, enabled;
        ~Reset(){ if (enabled) { NativeWrite(c, object, c.oneBreakOffset, value); c.breaking = false; } }
    } reset{*c, address, previous, override};
    if (override) c->breaking = true;
    try { return original(output, element, source, target, owner, a, b, d, method); } catch (...) { return output; }
}

std::uint32_t FieldOffset(Context& c, const char* owner, const char* name, const char* type, std::uint32_t size) {
    CabbirdUnityFieldRequestV1 request{sizeof(request), size, StringView(owner), StringView(name), StringView(type)};
    CabbirdUnityFieldResultV1 result{sizeof(result)};
    Require(Succeeded(c.metadata->resolve_instance_field(c.metadata->user, &request, &result)) && result.storage_size == size,
        std::string("Native field shape unavailable: ") + owner + "." + name);
    return result.offset;
}
DataRoute Route(Context& c, Runtime& r, Class* type) {
    const auto derives = [&](const char* name){ return r.api.il2cpp_class_is_assignable_from(r.FindClass(BigWorld, name), type); };
    if (derives("BaseData")) return {1, 0, 0};
    DataRoute route;
    if (derives("Entity")) route.kind = 2;
    else if (derives("EntityHandle")) {
        route.kind = 3;
        route.entityOffset = FieldOffset(c, HandleType, "<entity>k__BackingField", EntityType, sizeof(void*));
    } else throw std::runtime_error("Damage argument is not an entity, handle or data object");
    route.dataOffset = FieldOffset(c, EntityType, "data", DataType, sizeof(void*));
    return route;
}
void Install(Context& c, Runtime& r, std::size_t index, Class* cls, const char* name,
             const std::vector<std::string>& parameters, const std::string& result, bool isStatic, void* detour, const Method* method) {
    auto& hook = c.methodHooks[index];
    if (hook.info.handle.id) {
        Require(Succeeded(c.hooks->refresh(c.hooks->user, hook.info.handle)), "Method hook dispatch ownership changed"); return;
    }
    std::vector<CabbirdStringViewV1> args;
    for (const auto& value : parameters) args.push_back(StringView(value));
    const auto owner = r.TypeName(cls);
    CabbirdUnityMethodHookRequestV1 request{sizeof(request)};
    request.method = {sizeof(request.method), static_cast<std::uint32_t>(isStatic ? CABBIRD_UNITY_METHOD_V1_STATIC : CABBIRD_UNITY_METHOD_V1_INSTANCE),
        StringView("GameAssembly.dll"), StringView(owner), StringView(name), StringView(result), args.data(), args.size()};
    request.detour = detour;
    request.passthrough = &hook.info.original;
    const std::string label = "combat-tools-" + std::to_string(index);
    request.label = StringView(label);
    hook.method = method;
    Require(Succeeded(c.hooks->create(c.hooks->user, &request, &hook.info)), std::string("Method hook unavailable: ") + name);
}
void EnsureSprintHooks(Context& c, Runtime& r) {
    try {
        c.handleRoute = Route(c, r, r.FindClass(BigWorld, "EntityHandle"));
        c.mountPropertyOffset = FieldOffset(c, "Lens.Gameplay.Modules.BigWorld.MountData", "<mountProperty>k__BackingField", "Lens.Gameplay.Modules.BigWorld.BaseMountProperty", sizeof(void*));
        c.maximumStaminaOffset = FieldOffset(c, "Lens.Gameplay.Modules.BigWorld.BaseMountProperty", "<paragliderMaxStamina>k__BackingField", "System.Single", 4);
        c.currentMountStaminaOffset = FieldOffset(c, "Lens.Gameplay.Modules.BigWorld.MountData", "<paragliderStamina>k__BackingField", "System.Single", 4);
        c.currentPetStaminaOffset = FieldOffset(c, "Lens.Gameplay.Modules.BigWorld.PetData", "<paragliderStamina>k__BackingField", "System.Single", 4);
        auto* utility = r.FindClass(BigWorld, "MountControlUtility");
        const auto* dodge = r.Function(utility, "SetDodgeCoolDown", {HandleType, "Lens.Gameplay.Modules.BigWorld.EFsmStateType"}, "System.Void", true);
        Install(c, r, 0, utility, "SetDodgeCoolDown", {HandleType, "Lens.Gameplay.Modules.BigWorld.EFsmStateType"}, "System.Void", true, reinterpret_cast<void*>(DodgeDetour), dodge);
        for (std::size_t i = 1; i <= 2; ++i) {
            auto* cls = r.FindClass(BigWorld, i == 1 ? "MountData" : "PetData");
            const auto* method = r.Function(cls, "SetParagliderStamina", {"System.Single"}, "System.Void");
            Install(c, r, i, cls, "SetParagliderStamina", {"System.Single"}, "System.Void", false,
                i == 1 ? reinterpret_cast<void*>(MountStaminaDetour) : reinterpret_cast<void*>(PetStaminaDetour), method);
        }
    } catch (...) { c.sprintEnabled.store(false); throw; }
}
void EnsureBreakHooks(Context& c, Runtime& r) {
    try {
        auto* cls = r.FindClass("Lens.Framework.Utility", "CombatNumericalCalculationUtility");
        const Method* output{};
        std::vector<std::string> parameters;
        std::string result;
        void* iterator{};
        while (const auto* method = r.api.il2cpp_class_get_methods(cls, &iterator)) {
            auto* name = r.api.il2cpp_method_get_name(method);
            if (!name || std::strcmp(name, "GetOutput") || r.api.il2cpp_method_get_param_count(method) != 7) continue;
            std::uint32_t flags{};
            if (!(r.api.il2cpp_method_get_flags(method, &flags) & 0x10U)) continue;
            auto* valueType = r.api2.il2cpp_class_from_type(r.api.il2cpp_method_get_return_type(method));
            std::uint32_t alignment{};
            if (!valueType || !r.api2.il2cpp_class_is_valuetype(valueType) || r.api2.il2cpp_class_value_size(valueType, &alignment) <= 8) continue;
            std::vector<std::string> types;
            bool same = true;
            for (std::uint32_t i = 0; i < 7; ++i) {
                const auto* parameter = r.api.il2cpp_method_get_param(method, i);
                auto* type = r.api2.il2cpp_class_from_type(parameter);
                if (!type || r.api2.il2cpp_type_is_byref(parameter)) { same = false; break; }
                if (i < 4 && r.api2.il2cpp_class_is_valuetype(type)) { same = false; break; }
                if (i >= 4 && !(r.view.TypeName(parameter) == "System.Int32" || (r.api2.il2cpp_class_is_enum(type) && r.api2.il2cpp_class_value_size(type, &alignment) == 4))) { same = false; break; }
                types.push_back(r.view.TypeName(parameter));
            }
            if (!same) continue;
            Require(!output, "GetOutput has ambiguous native shapes");
            output = method; parameters = std::move(types); result = r.TypeName(valueType);
        }
        Require(output != nullptr, "GetOutput native ABI shape unavailable");
        const auto parameterClass = [&](std::uint32_t i){ return r.api2.il2cpp_class_from_type(r.api.il2cpp_method_get_param(output, i)); };
        c.damageClass = r.FindClass(BigWorld, "DamageElementBase");
        c.numericEntityClass = r.FindClass(BigWorld, "AliveEntity");
        Require(r.api.il2cpp_class_is_assignable_from(parameterClass(0), c.damageClass), "GetOutput element interface mismatch");
        for (std::uint32_t i = 1; i <= 3; ++i)
            Require(r.api.il2cpp_class_is_assignable_from(parameterClass(i), c.numericEntityClass), "GetOutput entity interface mismatch");
        c.sourceRoute = c.targetRoute = c.ownerRoute = Route(c, r, c.numericEntityClass);
        c.oneBreakOffset = FieldOffset(c, "Lens.Gameplay.Modules.BigWorld.DamageElementBase", "<useOneBreak>k__BackingField", "System.Boolean", 1);
        auto* weak = r.FindClass(BigWorld, "WeakBreakSystem");
        const auto* local = r.Function(weak, "get_UseLocalBreakLogic", {}, "System.Boolean", true);
        Install(c, r, 3, weak, "get_UseLocalBreakLogic", {}, "System.Boolean", true, reinterpret_cast<void*>(BreakLogicDetour), local);
        Install(c, r, 4, cls, "GetOutput", parameters, result, true, reinterpret_cast<void*>(OutputDetour), output);
    } catch (...) { c.breakEnabled.store(false); throw; }
}
