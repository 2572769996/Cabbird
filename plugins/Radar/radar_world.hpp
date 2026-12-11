#pragma once

#include "radar_data.hpp"
#include "cabbird/plugin_support/world_hud.hpp"

#include <set>
#include <tuple>

namespace radar {
namespace managed = cabbird::plugins::world_hud;

class WorldReader {
    using Runtime = managed::Runtime;
    using Object = managed::Object;
    using Point = managed::Point;
    using Clock = managed::Clock;
    using Scene = managed::Scene;

    static constexpr auto kMapManager = "Azur.Gameplay.MapManager.MapManager";
    static constexpr auto kMapNode = "Lens.Gameplay.UI.MapNodeBase";
    static constexpr auto kMapNodes = "System.Collections.Generic.List<Lens.Gameplay.UI.MapNodeBase>";
    static constexpr auto kSpawner = "Azur.Gameplay.Table.TDWorldSpawner";
    static constexpr auto kSpawnerTable = "Azur.Gameplay.Table.TDWorldSpawnerTable";
    static constexpr auto kBookStore = "Lens.Gameplay.UI.LibraryBookStore";
    static constexpr auto kDynamic = "Azur.Gameplay.Table.WorldMapObjCfgData";
    struct Kind { std::string_view name; CategoryId group; };
    static constexpr std::array kinds{
        Kind{"KiboEgg", CategoryId::egg}, Kind{"Chest", CategoryId::chest}, Kind{"ChestWooden", CategoryId::chest},
        Kind{"ChestSilver", CategoryId::chest}, Kind{"ChestIron", CategoryId::chest}, Kind{"ChestGold", CategoryId::chest},
        Kind{"ChestEnemies", CategoryId::chest}, Kind{"PuzzleChestItem", CategoryId::chest},
        Kind{"Oculus", CategoryId::astraxiom}, Kind{"PuzzleItem", CategoryId::puzzle},
        Kind{"PetPuzzleAttrItem", CategoryId::puzzle}, Kind{"PetPuzzleTalkItem", CategoryId::puzzle},
        Kind{"RepairItem", CategoryId::repair}, Kind{"RepairVehicleItem", CategoryId::repair},
        Kind{"Wumi", CategoryId::wumi}, Kind{"Playable", CategoryId::challenge}, Kind{"Item", CategoryId::book},
    };
public:
    std::int32_t scene{};
    std::vector<WorldTarget> ready;

    void Step(const CabbirdIl2CppApiV2& api, Clock::time_point now) {
        Runtime r(api, &metadata_);
        auto* world = managed::Static(r, managed::kWorld, "get_Instance", managed::kWorld);
        if (!world || !managed::Get<bool>(r, world, "get_inGame")) {
            identity_ = {};
            memory_.UpdateWorld(identity_);
            Reset(0);
            return;
        }
        auto* proxy = managed::Static(r, managed::kWorld, "get_proxyCenter", "Azur.Gameplay.World.Proxy.ProxyManager");
        constexpr auto worldType = "Azur.Gameplay.World.Proxy.EWorldType";
        if (!proxy || !managed::Get<bool>(r, proxy, "get_worldStarted") ||
            managed::Get<std::int32_t>(r, proxy, "get_curWorldType", worldType) != r.Enum(worldType, "World")) {
            Reset(0);
            return;
        }
        auto* service = managed::Static(r, managed::kWorld, "get_service", "Azur.Gameplay.World.Service.SceneService");
        auto* map = service ? r.Ref(service, "map", "Azur.Gameplay.World.Service.Map.MapService") : nullptr;
        const auto current = managed::Get<std::int32_t>(r, world, "get_CurWorldId");
        if (!current || !service || !managed::Get<bool>(r, service, "get_inScene") ||
            !map || !managed::Get<bool>(r, map, "get_IsScenePrepared")) { Reset(0); return; }

        constexpr auto sceneMode = "Protocal.Cs.SceneMode";
        const auto mode = managed::Get<std::int32_t>(r, world, "get_OnlineMode", sceneMode);
        // Solo zones have no peer owner/channel. Never reuse cached positions in a shared world.
        const bool solo = mode == r.Enum(sceneMode, "SceneModeSingleWorld");
        std::uint64_t owner{};
        if (solo) {
            constexpr auto playerManager = "Azur.Gameplay.PlayerModule.PlayerManager";
            auto* players = managed::Static(r, managed::kWorld, "get_playerMgr", playerManager);
            if (players) owner = managed::Get<std::uint32_t>(r, players, "get_myPlayerId");
        }
        const WorldIdentity identity{owner, 0};
        if (identity != identity_) {
            identity_ = identity;
            memory_.UpdateWorld(identity);
            Reset(0);
        }
        if (current != scene) Reset(current);
        if (now < next_) return;

        const auto deadline = Clock::now() + std::chrono::microseconds(950);
        int budget = 20;
        if (phase_ == 0) {
            auto* maps = managed::Static(r, managed::kWorld, "get_MapMgr", kMapManager);
            auto mutableScene = scene;
            bool bigMap = true;
            auto* nodes = maps ? managed::Ref(r, maps, "GetAllSpecialPetNode", kMapNodes,
                {managed::kInt, managed::kBool}, {&mutableScene, &bigMap}) : nullptr;
            if (nodes && !Visit(r, nodes, kMapNode, budget, deadline, [&](Object* node) { ReadSpecial(r, node); })) return;
            if (nodes) {
                memory_.Remember(scene, pending_);
                std::erase_if(ready, [](const WorldTarget& mark) { return mark.category == CategoryId::special; });
                ready.insert(ready.end(), pending_.begin(), pending_.end());
            } else {
                pending_ = memory_.Restore(scene);
            }
            ++phase_;
            cursor_ = 0;
            if (!budget || Clock::now() >= deadline) return;
        }
        const Scene currentScene{scene, map, nullptr};
        while (phase_ <= kinds.size() && budget && Clock::now() < deadline) {
            const auto& kind = kinds[phase_ - 1];
            if (ids_.empty() && !cursor_) {
                const auto value = r.Enum(managed::kObjectKind, kind.name);
                ids_ = managed::CopyIds(r, managed::MapIds(r, currentScene, value, dynamic_));
            }
            while (cursor_ < ids_.size() && budget && Clock::now() < deadline) {
                --budget;
                const auto id = ids_[cursor_++];
                if (id > 0) {
                    const auto group = dynamic_ && kind.group == CategoryId::chest && kind.name != "PuzzleChestItem"
                        ? CategoryId::daily : kind.group;
                    ReadObject(r, currentScene, group, id, dynamic_);
                }
            }
            if (cursor_ < ids_.size()) return;
            ids_.clear();
            cursor_ = 0;
            if (dynamic_ || kind.group == CategoryId::book) { ++phase_; dynamic_ = false; }
            else dynamic_ = true;
        }
        if (phase_ <= kinds.size()) return;
        ready.swap(pending_);
        pending_.clear();
        seen_.clear();
        phase_ = 0;
        next_ = now + std::chrono::seconds(3);
    }

    void Reset(std::int32_t current) {
        scene = current;
        ready = memory_.Restore(scene);
        pending_.clear();
        seen_.clear();
        ids_.clear();
        phase_ = cursor_ = 0;
        dynamic_ = false;
        next_ = {};
    }

private:
    template<class VisitRow>
    bool Visit(Runtime& r, Object* list, std::string_view element, int& budget, Clock::time_point deadline, VisitRow visit) {
        const auto count = managed::Get<std::int32_t>(r, list, "get_Count");
        while (count > 0 && cursor_ < static_cast<std::size_t>(count) && budget > 0 && Clock::now() < deadline) {
            --budget;
            auto index = static_cast<std::int32_t>(cursor_++);
            if (auto* row = managed::Ref(r, list, "get_Item", element, {managed::kInt}, {&index})) visit(row);
        }
        return count <= 0 || cursor_ >= static_cast<std::size_t>(count);
    }

    void Push(CategoryId category, std::int32_t id, Point point, std::string name, bool estimated, std::uint32_t member = 0) {
        if (id > 0 && managed::Valid(point) && seen_.emplace(category, id, member).second)
            pending_.push_back({category, static_cast<std::uint64_t>(id), member, point.x, point.y, point.z,
                std::move(name), estimated});
    }

    static std::string String(Runtime& r, Object* value) {
        return value ? r.View().ReadString(value, 128).value_or(std::string{}) : std::string{};
    }

    void ReadSpecial(Runtime& r, Object* node) {
        const auto id = r.Read<std::int32_t>(node, "id", managed::kInt);
        const auto pet = r.Read<std::int32_t>(node, "param", managed::kInt);
        const auto point = r.Read<Point>(node, "configPos", managed::kVector);
        auto name = String(r, r.Ref(node, "name", managed::kString));
        const auto species = pet > 0 ? static_cast<std::uint32_t>(pet) : 0;
        if (point.x == 0 && point.y == 0 && point.z == 0 && id > 0) {
            if (seen_.emplace(CategoryId::special, id, species).second)
                pending_.push_back({CategoryId::special, static_cast<std::uint64_t>(id), species, 0, 0, 0,
                    std::move(name), false, true});
        } else Push(CategoryId::special, id, point, std::move(name), false, species);
    }

    void ReadObject(Runtime& r, const Scene& current, CategoryId category, std::int32_t id, bool dynamic) {
        using namespace managed;
        auto* server = Ref(r, current.map, "GetServerData", kObjectData, {kInt}, {&id});
        if (category != CategoryId::book && (server ? (!r.Read<bool>(server, "active", kBool) ||
            r.Read<bool>(server, "complete", kBool)) : (dynamic ||
                !Get<bool>(r, current.map, "IsObjectActive", kBool, {kInt}, {&id}) ||
                 Get<bool>(r, current.map, "IsObjectComplete", kBool, {kInt}, {&id})))) return;

        Point point{};
        std::int32_t spawnerId{};
        if (dynamic) {
            auto* row = Ref(r, current.map, "GetDynamicData", kDynamic, {kInt}, {&id});
            if (!row || r.Read<std::int32_t>(row, "worldMapId", kInt) != id ||
                r.Read<std::int32_t>(row, "mapId", kInt) != scene) return;
            point = r.Read<Point>(row, "pos", kVector);
            spawnerId = r.Read<std::int32_t>(row, "spawnerId", kInt);
            if (server && r.Read<bool>(server, "hasBornPositionSet", kBool)) point = r.Read<Point>(server, "bornPosition", kVector);
        } else {
            auto* row = MapRow(r, current, id);
            if (!row) return;
            if (category == CategoryId::egg && Get<std::int32_t>(r, row, "get_isstory") != 0) return;
            if (category == CategoryId::book) {
                auto book = BookId(String(r, Ref(r, row, "get_interactOverrideParams", kString)));
                if (!book) return;
                const auto options = CopyIds(r, Ref(r, row, "get_interactOptions", kIds));
                // Handbook collection's configured action ID (not an object ID or memory layout).
                constexpr auto kCollectBookAction = 4150;
                if (std::find(options.begin(), options.end(), kCollectBookAction) == options.end()) return;
                auto* store = Static(r, kBookStore, "GetStore", kBookStore);
                if (!store || Get<bool>(r, store, "IsLibraryBookCollect", kBool, {kInt}, {&book})) return;
                spawnerId = Get<std::int32_t>(r, row, "get_spawnerId");
                Push(category, id, Get<Point>(r, row, "get_Position", kVector), SpawnerName(r, spawnerId), false,
                    static_cast<std::uint32_t>(book));
                return;
            }
            if (category == CategoryId::challenge || category == CategoryId::puzzle || category == CategoryId::repair ||
                category == CategoryId::wumi || category == CategoryId::astraxiom) {
                bool currentMap = true;
                constexpr auto owner = "Lens.Gameplay.UI.MiniMapTraceNodeOverlayFeature";
                auto* complete = r.TryMethod(owner, "IsTraceWorldMapNodeComplete", kBool, {kMapRow, kInt, kBool}, true);
                if (complete && r.Value<bool>(r.Invoke(complete, nullptr, {r.Payload(row), &id, &currentMap}))) return;
            }
            point = Get<Point>(r, row, "get_Position", kVector);
            spawnerId = Get<std::int32_t>(r, row, "get_spawnerId");
        }
        Push(category, id, point, SpawnerName(r, spawnerId), !server);
    }

    std::string SpawnerName(Runtime& r, std::int32_t id) {
        if (id <= 0) return {};
        if (const auto found = names_.find(id); found != names_.end()) return found->second;
        auto* row = managed::TableRow(r, kSpawnerTable, kSpawner, id);
        auto value = row && managed::Get<std::int32_t>(r, row, "get_id") == id ? managed::Name(r, row) : std::string{};
        return names_.emplace(id, std::move(value)).first->second;
    }

    cabbird::plugins::native::Cache metadata_;
    WorldIdentity identity_{};
    SceneMemory memory_;
    std::map<std::int32_t, std::string> names_;
    std::set<std::tuple<CategoryId, std::int32_t, std::uint32_t>> seen_;
    std::vector<WorldTarget> pending_;
    std::vector<std::int32_t> ids_;
    std::size_t phase_{}, cursor_{};
    bool dynamic_{};
    Clock::time_point next_{};
};
}  // namespace radar
