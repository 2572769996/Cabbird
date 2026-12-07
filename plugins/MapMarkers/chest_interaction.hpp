#pragma once

bool ChestAction(std::string_view name) {
    return name == "Azur.Gameplay.World.WorldInteract.DefaultWorldInteractAction" ||
        name == "Azur.Gameplay.World.WorldInteract.DirectSendMessageAction" ||
        name == "Azur.Gameplay.World.WorldInteract.SetWorldObjComplete" ||
        name == "Azur.Gameplay.World.WorldInteract.RandomChestAction";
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

// Use the same entry as the game's manual interaction button. It prepares the
// action before invoking a default action callback; calling only that callback
// does not prepare a newly streamed interaction.
enum class ChestButtonStage : std::uint32_t {
    Accepted, ManagerMissing, InteractionMissing, ActionMissing, Inactive, Disabled, NotReady, Rejected, Unavailable
};

struct ChestButtonResult {
    ChestButtonStage stage;
    std::string detail;
};

ChestButtonResult PressChestButton(const Runtime& runtime, NativeRuntime& native, Egg& chest) {
    constexpr auto objectType = "Azur.Gameplay.World.WorldInteract.WorldInteractObject";
    constexpr auto managerType = "Azur.Gameplay.World.WorldInteract.WorldInteractManager";
    std::string_view operation = "AzurWorld.get_InteractMgr";
    try {
        auto* manager = native.Invoke(native.Method("Lens.Gameplay.Modules.Azur.AzurWorld", "get_InteractMgr",
            managerType, {}, true));
        if (!manager) return {ChestButtonStage::ManagerMissing, "interaction manager unavailable"};
        operation = "WorldInteractManager.GetAllWorldInteracts parameter type";
        const auto* getAll = native.Method(managerType, "GetAllWorldInteracts", "System.Void",
            {"System.Collections.Generic.List<Azur.Gameplay.World.WorldInteract.WorldInteractObject>&"});
        auto* listType = native.Api().il2cpp_class_from_type(native.Api().v1.il2cpp_method_get_param(getAll, 0));
        // This ref parameter is an input buffer: the game clears and fills it,
        // and throws on null. Resolve its actual closed generic class from the
        // checked method parameter; inflated types need not appear in image lists.
        operation = "List<WorldInteractObject>..ctor";
        Object* objects = native.New(listType);
        operation = "WorldInteractManager.GetAllWorldInteracts";
        native.Invoke(getAll, manager, {&objects});
        ChestButtonResult result{ChestButtonStage::InteractionMissing, "no matching loaded interaction"};
        operation = "List<WorldInteractObject> enumeration";
        for (auto* object : native.Items(objects)) {
            if (!object) continue;
            operation = "WorldInteractObject.get_Host";
            auto* host = native.Invoke(native.Method(objectType, "get_Host",
                "Azur.Gameplay.World.WorldInteract.WorldInteractHost"), object);
            operation = "WorldInteractHost identity";
            if (!host || ChestHostObjectId(runtime, host) != chest.objectId) continue;
            operation = "WorldInteractObject.GetAction";
            auto* action = native.Invoke(native.Method(objectType, "GetAction",
                "Azur.Gameplay.World.WorldInteract.WorldInteractActionBase"), object);
            if (!action || !ChestAction(native.TypeName(action))) {
                if (result.stage == ChestButtonStage::InteractionMissing)
                    result = {ChestButtonStage::ActionMissing, "no chest action on the matching interaction"};
                continue;
            }
            operation = "WorldInteractObject.GetWorldPosition";
            const auto point = native.Value<Vector3>(native.Invoke(native.Method(objectType,
                "GetWorldPosition", "UnityEngine.Vector3"), object), "UnityEngine.Vector3");
            if (std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z)) {
                chest.position = point;
                chest.hasPosition = true;
            }
            operation = "WorldInteractObject.GetSID";
            auto sid = native.Value<std::int32_t>(native.Invoke(native.Method(objectType, "GetSID", "System.Int32"), object));
            operation = "WorldInteractManager.TryTriggerButtonClick";
            if (native.Value<bool>(native.Invoke(native.Method(managerType, "TryTriggerButtonClick",
                    "System.Boolean", {"System.Int32"}), manager, {&sid})))
                return {ChestButtonStage::Accepted, "interaction accepted, sid=" + std::to_string(sid)};
            const auto read = [&](const char* name) {
                operation = name;
                return native.Value<bool>(native.Invoke(native.Method(objectType, name, "System.Boolean"), object));
            };
            const auto identity = ", sid=" + std::to_string(sid);
            operation = "WorldInteractManager.IsInteractActive";
            if (!native.Value<bool>(native.Invoke(native.Method(managerType, "IsInteractActive",
                    "System.Boolean", {"System.Int32"}), manager, {&sid}))) {
                result = {ChestButtonStage::Inactive, "interaction is not active" + identity};
            } else if (!read("get_IsEnabled")) {
                result = {ChestButtonStage::Disabled, "interaction is disabled" + identity};
            } else if (!read("get_CanTrigger")) {
                operation = "WorldInteractActionInvoker.GetPlayerStatus";
                auto status = native.Value<std::int32_t>(native.Invoke(native.Method(
                    "Azur.Gameplay.World.WorldInteract.WorldInteractActionInvoker", "GetPlayerStatus",
                    "Azur.Gameplay.World.WorldInteract.PlayerInteractStatus", {}, true)));
                operation = "WorldInteractObject.IsActionInvokerInvokable";
                const bool invokable = native.Value<bool>(native.Invoke(native.Method(objectType,
                    "IsActionInvokerInvokable", "System.Boolean", {"Azur.Gameplay.World.WorldInteract.PlayerInteractStatus"}),
                    object, {&status}));
                result = {ChestButtonStage::NotReady, "interaction not ready" + identity +
                    ", playerStatus=" + std::to_string(status) + ", angle=" + std::to_string(read("isAngleValid")) +
                    ", playerCanInteract=" + std::to_string(invokable)};
            } else result = {ChestButtonStage::Rejected, "TryTriggerButtonClick returned false" + identity};
        }
        return result;
    } catch (const std::exception& error) {
        return {ChestButtonStage::Unavailable, "interaction unavailable at " + std::string(operation) + ": " + error.what()};
    } catch (...) {
        return {ChestButtonStage::Unavailable, "interaction call failed at " + std::string(operation)};
    }
}
