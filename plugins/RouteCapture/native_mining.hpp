#pragma once
#include "cabbird/plugin_support/native_capture.hpp"
#include <optional>
#include <set>
#include <vector>

// Kibo waiting-period mining, without a script runtime or another plugin.
// Selection and completion use the current map's authoritative object identity.
namespace route_capture {
class Mining final {
    using Runtime = cabbird::plugins::native::Runtime;
    using Object = cabbird::plugins::native::Object;
    using Vec3 = cabbird::plugins::native::CapturePosition;
    static constexpr auto kWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
    static constexpr auto kMap = "Azur.Gameplay.World.Service.Map.MapService";
    static constexpr auto kService = "Azur.Gameplay.World.Service.SceneService";
    static constexpr auto kInteract = "Azur.Gameplay.World.WorldInteract.WorldInteractObject";
    struct Node { std::int32_t id{}; Vec3 position{}; };
public:
    struct Next { bool scanning{}; std::optional<Vec3> position; };
    Next Advance(Runtime& r, std::int32_t city, Vec3 origin) {
        if (scene_ != city) { Cancel(); visited_.clear(); scene_ = city; }
        auto* map = Map(r);
        target_.reset();
        if (!scanning_ && candidates_.empty()) {
            auto type = r.Enum("Lens.Gameplay.Modules.Azur.EWorldObjectType", "BreakableItem");
            auto* list = r.Invoke(r.Method(kMap, "GetObjectsIdByType", "System.Collections.Generic.List<System.Int32>",
                {"System.Int32", "Lens.Gameplay.Modules.Azur.EWorldObjectType"}), map, {&city, &type});
            ids_ = r.Ints(list); index_ = 0; scanning_ = true;
        }
        unsigned budget{};
        for (; index_ < ids_.size() && budget < 64; ++index_, ++budget) {
            auto id = ids_[index_];
            if (id <= 0 || visited_.contains(id) || !Pending(r, map, id)) continue;
            auto* row = r.Invoke(r.Method("Azur.Gameplay.Table.TDWorldmapTable", "GetData", "Azur.Gameplay.Table.TDWorldmap",
                {"System.Int32", "System.Int32"}, true), nullptr, {&id, &city});
            Vec3 position{}; std::int32_t spawner{};
            if (row && Get<std::int32_t>(r, row, "id", "System.Int32") == id &&
                Get<std::int32_t>(r, row, "cityId", "System.Int32") == city) {
                position = r.Value<Vec3>(Property(r, row, "Position", "UnityEngine.Vector3"), "UnityEngine.Vector3");
                spawner = Get<std::int32_t>(r, row, "spawnerId", "System.Int32");
            } else {
                auto* dynamic = r.Invoke(r.Method(kMap, "GetDynamicData", "Azur.Gameplay.Table.WorldMapObjCfgData",
                    {"System.Int32"}), map, {&id});
                if (!dynamic || r.Read<std::int32_t>(dynamic, "worldMapId", "System.Int32") != id ||
                    r.Read<std::int32_t>(dynamic, "mapId", "System.Int32") != city) continue;
                position = r.Value<Vec3>(r.FieldBox(dynamic, "pos", "UnityEngine.Vector3"), "UnityEngine.Vector3");
                spawner = r.Read<std::int32_t>(dynamic, "spawnerId", "System.Int32");
            }
            if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) && Mineral(r, spawner))
                candidates_.push_back({id, position});
        }
        if (index_ < ids_.size()) return {true, {}};
        scanning_ = false;
        double best = std::numeric_limits<double>::infinity();
        for (const auto& node : candidates_) {
            if (visited_.contains(node.id) || !Pending(r, map, node.id)) continue;
            const auto distance = Squared(node.position, origin);
            if (distance < best) { best = distance; target_ = node; }
        }
        if (!target_) { ids_.clear(); candidates_.clear(); return {}; }
        visited_.insert(target_->id); hit_at_ = {};
        return {false, target_->position};
    }
    bool Complete(Runtime& r, std::int32_t city, Vec3 origin) {
        if (!target_ || city != scene_) { Cancel(); return true; }
        auto* map = Map(r);
        if (!Pending(r, map, target_->id)) { target_.reset(); return true; }
        const auto now = std::chrono::steady_clock::now();
        if (Squared(origin, target_->position) > 40 * 40 || now < hit_at_) return false;
        auto* manager = r.Invoke(r.Method(kWorld, "get_InteractMgr",
            "Azur.Gameplay.World.WorldInteract.WorldInteractManager", {}, true));
        cabbird::plugins::native::Require(manager != nullptr, "World interactions are unavailable");
        const auto* get_all = r.Method("Azur.Gameplay.World.WorldInteract.WorldInteractManager", "GetAllWorldInteracts", "System.Void",
            {"System.Collections.Generic.List<Azur.Gameplay.World.WorldInteract.WorldInteractObject>&"});
        // The game clears and fills this ref list; it does not allocate it, so a null list throws inside the game.
        Object* list = r.New(r.Api().il2cpp_class_from_type(r.Api().v1.il2cpp_method_get_param(get_all, 0)));
        r.Invoke(get_all, manager, {&list});
        r.Keep(list);
        for (auto* object : r.Items(list)) {
            auto* action = object ? r.Invoke(r.Method(kInteract, "GetAction",
                "Azur.Gameplay.World.WorldInteract.WorldInteractActionBase"), object) : nullptr;
            if (!action || r.TypeName(action) != "Azur.Gameplay.World.WorldInteract.HitCollectionAction") continue;
            auto* host = Property(r, object, "Host", "Azur.Gameplay.World.WorldInteract.WorldInteractHost");
            auto* entity = host ? r.Invoke(r.Method("Azur.Gameplay.World.WorldInteract.WorldInteractHost", "GetWorldEntity",
                "Lens.Gameplay.Modules.BigWorld.WorldEntity"), host) : nullptr;
            const auto id = entity ? r.Value<std::int32_t>(r.Invoke(r.Method("Lens.Gameplay.Modules.BigWorld.WorldEntity",
                "GetWorldGuid", "System.Int32"), entity)) : r.Value<std::int32_t>(r.Invoke(r.Method(kInteract, "GetSID", "System.Int32"), object));
            if (id != target_->id) continue;
            auto current = id;
            auto* unit = r.Invoke(r.Method("Azur.Gameplay.World.WorldInteract.HitCollectionAction", "GetBreakableItem",
                "Azur.Gameplay.Units.World.BreakableItem", {"System.Int32"}), action, {&current});
            if (!unit) unit = r.Invoke(r.Method("Azur.Gameplay.World.WorldInteract.HitCollectionAction", "GetBreakableItemByGuid",
                "Azur.Gameplay.Units.World.BreakableItem", {"System.Int32"}), action, {&current});
            if (unit) {
                auto position = target_->position;
                r.Invoke(r.Method("Azur.Gameplay.Units.World.BreakableItem", "OnDamageToDestroy", "System.Void",
                    {"UnityEngine.Vector3"}), unit, {&position});
                hit_at_ = now + std::chrono::milliseconds(500);
            }
            break;
        }
        return false;
    }
    void Cancel() noexcept { target_.reset(); ids_.clear(); candidates_.clear(); index_ = 0; scanning_ = false; }
private:
    static double Squared(Vec3 a, Vec3 b) { const double x=a.x-b.x,y=a.y-b.y,z=a.z-b.z; return x*x+y*y+z*z; }
    static Object* Property(Runtime& r, Object* object, const char* name, const char* type) {
        return r.Invoke(r.Method(r.Api().v1.il2cpp_object_get_class(object), std::string("get_") + name, type), object);
    }
    template<class T> static T Get(Runtime& r, Object* object, const char* name, const char* type) {
        return r.Value<T>(Property(r, object, name, type), type);
    }
    static Object* Map(Runtime& r) {
        auto* service = r.Invoke(r.Method(kWorld, "get_service", kService, {}, true));
        cabbird::plugins::native::Require(service && Get<bool>(r, service, "inScene", "System.Boolean"), "World map is unavailable");
        auto* map = r.Ref(service, "map", kMap);
        cabbird::plugins::native::Require(map != nullptr, "World map is unavailable"); return map;
    }
    static bool Pending(Runtime& r, Object* map, std::int32_t id) {
        return !r.Value<bool>(r.Invoke(r.Method(kMap, "IsObjectComplete", "System.Boolean", {"System.Int32"}), map, {&id})) &&
            r.Value<bool>(r.Invoke(r.Method(kMap, "IsObjectActive", "System.Boolean", {"System.Int32"}), map, {&id}));
    }
    static Object* Table(Runtime& r, const char* owner, const char* type, std::int32_t id) {
        if (id <= 0) return nullptr;
        auto* row = r.Invoke(r.Method(owner, "GetData", type, {"System.Int32"}, true), nullptr, {&id});
        return row && Get<std::int32_t>(r, row, "id", "System.Int32") == id ? row : nullptr;
    }
    static bool Mineral(Runtime& r, std::int32_t spawner) {
        auto* spawn = Table(r, "Azur.Gameplay.Table.TDWorldSpawnerTable", "Azur.Gameplay.Table.TDWorldSpawner", spawner);
        auto* item = spawn ? Table(r, "Azur.Gameplay.Table.TDWorldItemTable", "Azur.Gameplay.Table.TDWorldItem",
            Get<std::int32_t>(r, spawn, "resourceId", "System.Int32")) : nullptr;
        auto* row = item ? Table(r, "Azur.Gameplay.Table.TDWorldBreakableTemplateTable", "Azur.Gameplay.Table.TDWorldBreakableTemplate",
            Get<std::int32_t>(r, item, "templateId", "System.Int32")) : nullptr;
        if (!row) return false;
        auto tool = Get<std::int32_t>(r, row, "toolTypeID", "System.Int32");
        auto* overwrite = Table(r, "Azur.Gameplay.Table.TDWorldBreakableOverwriteTable", "Azur.Gameplay.Table.TDWorldBreakableOverwrite",
            Get<std::int32_t>(r, item, "overwriteId", "System.Int32"));
        if (overwrite) { const auto replacement = Get<std::int32_t>(r, overwrite, "toolTypeID", "System.Int32"); if (replacement) tool = replacement; }
        return tool == r.Enum("Azur.Gameplay.World.DropItems.EDropSourceToolType", "ToolPickaxe");
    }
    std::int32_t scene_{};
    std::vector<std::int32_t> ids_;
    std::vector<Node> candidates_;
    std::set<std::int32_t> visited_;
    std::optional<Node> target_;
    std::size_t index_{};
    bool scanning_{};
    std::chrono::steady_clock::time_point hit_at_{};
};
}
