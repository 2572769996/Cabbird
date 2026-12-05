#pragma once

enum class NativeChestAction { None, Callback, Button };

NativeChestAction ChestAction(std::string_view name) {
    if (name == "Azur.Gameplay.World.WorldInteract.DefaultWorldInteractAction")
        return NativeChestAction::Callback;
    if (name == "Azur.Gameplay.World.WorldInteract.DirectSendMessageAction" ||
        name == "Azur.Gameplay.World.WorldInteract.SetWorldObjComplete" ||
        name == "Azur.Gameplay.World.WorldInteract.RandomChestAction")
        return NativeChestAction::Button;
    return NativeChestAction::None;
}

std::int32_t ChestHostObjectId(const Runtime& runtime, Object* host) {
    bool valid{};
    if (!Value(runtime, Member(runtime, host, "IsHostValid", {}, "System.Boolean"),
            host, nullptr, valid) || !valid) return 0;
    Object* entity{};
    std::int32_t id{};
    if (Invoke(runtime, Member(runtime, host, "GetWorldEntity", {},
            "Lens.Gameplay.Modules.BigWorld.WorldEntity"), host, nullptr, entity) && entity) {
        Root entityRoot(runtime, entity);
        if (Value(runtime, Member(runtime, entityRoot.get(), "GetWorldGuid", {}, "System.Int32"),
                entityRoot.get(), nullptr, id) && id > 0) return id;
    }

    // Scene objects can be hosted by a WorldInstance instead of WorldEntity.
    // This is the same named identity path used by Collectibles.
    Root go(runtime, ReadReference(runtime, host, "m_Go", "UnityEngine.GameObject"));
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Units.World", "WorldInstance");
    const auto& api = runtime.Functions();
    if (!go.get() || !klass || !api.il2cpp_type_get_object) return 0;
    auto* type = api.il2cpp_type_get_object(api.il2cpp_class_get_type(klass));
    bool inactive = true;
    void* args[]{const_cast<Object*>(type), &inactive};
    Object* instance{};
    if (!type || !Invoke(runtime, Member(runtime, go.get(), "GetComponentInParent",
            {"System.Type", "System.Boolean"}, "UnityEngine.Component"),
            go.get(), args, instance) || !instance) return 0;
    Root instanceRoot(runtime, instance);
    if (!api.il2cpp_class_is_assignable_from(klass, api.il2cpp_object_get_class(instanceRoot.get()))) return 0;
    std::uint64_t unitId{};
    if (!Value(runtime, Member(runtime, instanceRoot.get(), "get_worldUnitID", {}, "System.UInt64"),
            instanceRoot.get(), nullptr, unitId) || !unitId) return 0;
    auto* world = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    Object* manager{};
    if (!Invoke(runtime, Static(runtime, world, "get_worldUnitMgr", {},
            "Azur.Gameplay.Units.WorldUnitMgr"), nullptr, nullptr, manager) || !manager) return 0;
    Root managerRoot(runtime, manager);
    Object* unit{};
    void* unitArgs[]{&unitId};
    if (!Invoke(runtime, Member(runtime, managerRoot.get(), "GetWorldUnit", {"System.UInt64"},
            "Azur.Gameplay.Units.World.WorldUnit"), managerRoot.get(), unitArgs, unit) || !unit) return 0;
    Root unitRoot(runtime, unit);
    return Value(runtime, Member(runtime, unitRoot.get(), "get_WorldMapId", {}, "System.Int32"),
        unitRoot.get(), nullptr, id) ? id : 0;
}

bool ChestButtonReason(const Runtime& runtime, const Method* click, std::int32_t& reason) {
    const auto& api = runtime.Functions();
    if (!click || !api.il2cpp_type_get_object) return false;
    auto* type = api.il2cpp_type_get_object(api.il2cpp_method_get_param(click, 0));
    Root name(runtime, api.il2cpp_string_new("BtnClick"));
    auto* klass = runtime.FindClassAnyImage("System", "Enum");
    void* args[]{const_cast<Object*>(type), name.get()};
    Object* result{};
    if (!type || !name.get() || !Invoke(runtime, Static(runtime, klass, "Parse",
            {"System.Type", "System.String"}, "System.Object"), nullptr, args, result) || !result)
        return false;
    Root root(runtime, result);
    return ReadInt(runtime, root.get(), "value__", reason);
}

bool PressChestButton(const Runtime& runtime, std::int32_t objectId) {
    auto* world = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    Object* manager{};
    if (!Invoke(runtime, Static(runtime, world, "get_InteractMgr", {},
            "Azur.Gameplay.World.WorldInteract.WorldInteractManager"), nullptr, nullptr, manager) || !manager)
        return false;
    Root managerRoot(runtime, manager);
    Root dictionary(runtime, ReadReference(runtime, managerRoot.get(), "m_AllWorldInteracts",
        "System.Collections.Generic.Dictionary<"));
    bool pressed{};
    ForEachIntObjectDictionary(runtime, dictionary.get(), [&](std::int32_t, Object* object) {
        Root objectRoot(runtime, object);
        Object* host{};
        if (!Invoke(runtime, Member(runtime, objectRoot.get(), "get_Host", {},
                "Azur.Gameplay.World.WorldInteract.WorldInteractHost"), objectRoot.get(), nullptr, host) || !host)
            return true;
        Root hostRoot(runtime, host);
        if (ChestHostObjectId(runtime, hostRoot.get()) != objectId) return true;
        Object* action{};
        if (!Invoke(runtime, Member(runtime, objectRoot.get(), "GetAction", {},
                "Azur.Gameplay.World.WorldInteract.WorldInteractActionBase"), objectRoot.get(), nullptr, action) || !action)
            return true;
        Root actionRoot(runtime, action);
        const auto& api = runtime.Functions();
        const auto kind = ChestAction(runtime.TypeName(api.il2cpp_class_get_type(
            api.il2cpp_object_get_class(actionRoot.get()))));
        if (kind == NativeChestAction::None) return true;
        if (kind == NativeChestAction::Callback) {
            bool hasAction{};
            std::int32_t process{}, version{};
            if (!Value(runtime, Member(runtime, objectRoot.get(), "get_HasInteractionAction", {}, "System.Boolean"),
                    objectRoot.get(), nullptr, hasAction) || !hasAction ||
                !ReadInt(runtime, actionRoot.get(), "m_InteractAnimProcessID", process) || process != -1 ||
                !ReadInt(runtime, actionRoot.get(), "m_InteractionActionVersion", version)) return true;
            void* args[]{&version};
            Object* ignored{};
            pressed = Invoke(runtime, Member(runtime, actionRoot.get(), "InvokeInteractionAction",
                {"System.Int32"}, "System.Void"), actionRoot.get(), args, ignored);
            return !pressed;
        }
        bool enabled{};
        std::int32_t sid{};
        if (!Value(runtime, Member(runtime, objectRoot.get(), "get_IsEnabled", {}, "System.Boolean"),
                objectRoot.get(), nullptr, enabled) ||
            !Value(runtime, Member(runtime, objectRoot.get(), "GetSID", {}, "System.Int32"),
                objectRoot.get(), nullptr, sid)) return true;
        void* args[]{&sid};
        if (enabled) Value(runtime, Member(runtime, managerRoot.get(), "TryTriggerButtonClick",
            {"System.Int32"}, "System.Boolean"), managerRoot.get(), args, pressed);
        if (!pressed) {
            const auto* click = Member(runtime, objectRoot.get(), "TriggerInteractEvt",
                {"Azur.Gameplay.World.WorldInteract.WorldInteractActionInvoker.InteractReason"}, "System.Void");
            std::int32_t reason{};
            if (ChestButtonReason(runtime, click, reason)) {
                void* clickArgs[]{&reason};
                Object* ignored{};
                pressed = Invoke(runtime, click, objectRoot.get(), clickArgs, ignored);
            }
        }
        return !pressed;
    });
    return pressed;
}
