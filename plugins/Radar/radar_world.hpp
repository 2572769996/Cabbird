#pragma once

#include "radar_data.hpp"
#include "radar_catalog.hpp"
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
    std::string ecology_error;
    MapCatalog catalog;

    void Step(const CabbirdIl2CppApiV2& api, Clock::time_point now, std::uint64_t mask, const Watchlist* watch) {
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
        if (now < next_) {
            catalog.Step(r, Scene{scene, map, nullptr}, mask, watch);
            return;
        }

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
            Object* plays{};
            if (!dynamic_ && kind.group == CategoryId::challenge && !ids_.empty())
                plays = FinishedPlays(r);
            // If resolving the store used up this slice, advance one row anyway.
            const auto first = cursor_;
            while (cursor_ < ids_.size() && budget && (first == cursor_ || Clock::now() < deadline)) {
                --budget;
                const auto id = ids_[cursor_++];
                if (id > 0) {
                    const auto group = dynamic_ && kind.group == CategoryId::chest && kind.name != "PuzzleChestItem"
                        ? CategoryId::daily : kind.group;
                    ReadObject(r, currentScene, group, id, dynamic_, plays);
                }
            }
            if (cursor_ < ids_.size()) return;
            ids_.clear();
            cursor_ = 0;
            if (dynamic_ || kind.group == CategoryId::book) { ++phase_; dynamic_ = false; }
            else dynamic_ = true;
        }
        if (phase_ <= kinds.size()) return;
        if (!budget || Clock::now() >= deadline) return;
        try {
            if (!ReadEcology(r, budget, deadline)) return;
            ecology_error.clear();
        } catch (const std::exception& error) {
            ecology_error = error.what();
        }
        ready.swap(pending_);
        pending_.clear();
        seen_.clear();
        phase_ = cursor_ = 0;
        next_ = now + std::chrono::seconds(3);
    }

    std::string Progress() const {
        return "Radar: phase=" + std::to_string(phase_) + " cursor=" + std::to_string(cursor_) +
            "/" + std::to_string(ids_.size()) + " ready=" + std::to_string(ready.size()) + catalog.Progress();
    }

    void Reset(std::int32_t current) {
        if (scene != current) catalog = {};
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
    struct EggReward {
        std::int32_t id{};
        std::string name;
    };

    EggReward ReadEggReward(Runtime& r, std::int32_t templateId) {
        using namespace managed;
        constexpr auto eventTemplate = "Azur.Gameplay.Table.TDWorldEepTemplate";
        constexpr auto eventTable = "Azur.Gameplay.Table.TDWorldEepTemplateTable";
        constexpr auto dropTable = "Azur.Gameplay.Table.TDDropTable";
        constexpr auto dropRow = "Azur.Gameplay.Table.TDDrop";
        constexpr auto eggTable = "Azur.Gameplay.Table.TDPetEggTable";
        constexpr auto eggRow = "Azur.Gameplay.Table.TDPetEgg";
        auto* data = TableRow(r, eventTable, eventTemplate, templateId);
        if (!data || Get<std::int32_t>(r, data, "get_id") != templateId) return {};
        auto* groups = Ref(r, data, "get_dropID", kIds);
        if (!groups || Get<std::int32_t>(r, groups, "get_Count") != 1) return {};
        auto zero = std::int32_t{};
        auto group = Get<std::int32_t>(r, groups, "get_Item", kInt, {kInt}, {&zero});
        if (group <= 0) return {};
        const auto* listDropRows = r.Method(dropTable, "TryGetDropList", "System.Void", {kInt, kIds}, true);
        auto* listClass = r.Api().il2cpp_class_from_type(r.Api().v1.il2cpp_method_get_param(listDropRows, 1));
        auto* drops = r.New(listClass);
        r.Invoke(listDropRows, nullptr, {&group, drops});
        std::int32_t eggId{};
        for (auto id : CopyIds(r, drops)) {
            auto* row = TableRow(r, dropTable, dropRow, id);
            if (!row || Get<std::int32_t>(r, row, "get_id") != id ||
                Get<std::int32_t>(r, row, "get_dropId") != group) return {};
            const auto item = Get<std::int32_t>(r, row, "get_itemId");
            if (item <= 0 || (eggId && eggId != item)) return {};
            eggId = item;
        }
        if (!eggId) return {};
        auto* egg = TableRow(r, eggTable, eggRow, eggId);
        return egg && Get<std::int32_t>(r, egg, "get_id") == eggId ? EggReward{eggId, Name(r, egg)} : EggReward{};
    }

    bool ReadEcology(Runtime& r, int& budget, Clock::time_point deadline) {
        using namespace managed;
        constexpr auto manager = "Azur.Gameplay.EEP.EEPManager";
        constexpr auto unit = "Azur.Gameplay.EEP.EEPUnit";
        constexpr auto units = "System.Collections.Generic.List<Azur.Gameplay.EEP.EEPUnit>";
        constexpr auto dataType = "Azur.Gameplay.EEP.EEPCreateData";
        constexpr auto points = "System.Collections.Generic.List<UnityEngine.Vector3>";
        auto* eep = Static(r, kWorld, "get_EEPMgr", manager);
        if (!eep) return true;
        auto* running = Ref(r, eep, "GetRunningEEPUnits", units);
        return !running || Visit(r, running, unit, budget, deadline, [&](Object* event) {
            if (!Get<bool>(r, event, "get_isLoaded") || Get<bool>(r, event, "get_isEnded")) return;
            auto* data = Ref(r, event, "get_createData", dataType);
            if (!data) return;
            const auto id = Get<std::int32_t>(r, data, "get_eepID");
            const auto templateId = Get<std::int32_t>(r, data, "get_templateID");
            if (id <= 0 || templateId <= 0) return;
            auto* positions = Ref(r, data, "get_pointList", points);
            if (!positions || Get<std::int32_t>(r, positions, "get_Count") != 3) return;
            auto reward = egg_rewards_.find(templateId);
            if (reward == egg_rewards_.end())
                reward = egg_rewards_.emplace(templateId, ReadEggReward(r, templateId)).first;
            if (!reward->second.id) return;
            // Ecology egg templates place two parents before the egg.
            auto eggIndex = std::int32_t{2};
            const auto point = Get<Point>(r, positions, "get_Item", kVector, {kInt}, {&eggIndex});
            Push(CategoryId::egg, id, point, reward->second.name, false, static_cast<std::uint32_t>(reward->second.id));
        });
    }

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
        } else {
            const auto before = pending_.size();
            Push(CategoryId::special, id, point, std::move(name), false, species);
            if (pending_.size() != before) pending_.back().species = species;
        }
    }

    static Object* FinishedPlays(Runtime& r) {
        using namespace managed;
        constexpr auto manager = "Lens.Gameplay.UI.StoreManager";
        constexpr auto store = "Lens.Gameplay.UI.PlayableStore";
        const auto* instance = r.TryMethod(manager, "get_Instance", "@ref", {}, true);
        if (!instance) return nullptr;
        auto* owner = r.Invoke(instance, nullptr);
        auto* dict = owner ? r.Ref(owner, "m_typeDict", "System.Collections.Generic.Dictionary<System.Type,Lens.Gameplay.UI.BaseStore>") : nullptr;
        auto* type = r.SystemType(store);
        if (!dict || !Get<bool>(r,dict,"ContainsKey",kBool,{"System.Type"},{type})) return nullptr;
        auto* value = Ref(r,dict,"get_Item","Lens.Gameplay.UI.BaseStore",{"System.Type"},{type});
        return value && r.TypeName(value) == store ? value : nullptr;
    }

    void ReadObject(Runtime& r, const Scene& current, CategoryId category, std::int32_t id, bool dynamic, Object* plays) {
        using namespace managed;
        auto* server = Ref(r, current.map, "GetServerData", kObjectData, {kInt}, {&id});
        if (category != CategoryId::book) {
            if (server) {
                if (!r.Read<bool>(server,"active",kBool) || r.Read<bool>(server,"complete",kBool)) return;
            } else if (dynamic || !Get<bool>(r,current.map,"IsObjectActive",kBool,{kInt},{&id})) return;
            // A daily respawn has its own current server record. A completed
            // static placement must not hide a newly created daily chest.
            if (!dynamic && Get<bool>(r,current.map,"IsObjectComplete",kBool,{kInt},{&id})) return;
        }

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
            if (category == CategoryId::chest || category == CategoryId::challenge || category == CategoryId::puzzle || category == CategoryId::repair ||
                category == CategoryId::wumi || category == CategoryId::astraxiom) {
                bool currentMap = true;
                constexpr auto owner = "Lens.Gameplay.UI.MiniMapTraceNodeOverlayFeature";
                auto* complete = r.TryMethod(owner, "IsTraceWorldMapNodeComplete", kBool, {kMapRow, kInt, kBool}, true);
                if (!complete) complete = r.TryMethod("Lens.Gameplay.UI.ModuleMainMiniMap",
                    "IsTraceWorldMapNodeComplete", kBool, {kMapRow, kInt, kBool}, true);
                if (complete && r.Value<bool>(r.Invoke(complete, nullptr, {r.Payload(row), &id, &currentMap}))) return;
            }
            if (category == CategoryId::challenge) {
                const auto expand = Get<int>(r, row, "get_expandId");
                if (expand > 0) {
                    auto playId = static_cast<std::uint32_t>(expand);
                    if (plays && Get<bool>(r, plays, "CheckIsCompleted", kBool, {"System.UInt32"}, {&playId})) return;
                    auto* playable = TableRow(r, "Azur.Gameplay.Table.TDPlayableTable", "Azur.Gameplay.Table.TDPlayable", expand);
                    if (playable && Get<int>(r, playable, "get_type") == 22) category = CategoryId::photo;
                }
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
    std::map<std::int32_t, EggReward> egg_rewards_;
    std::set<std::tuple<CategoryId, std::int32_t, std::uint32_t>> seen_;
    std::vector<WorldTarget> pending_;
    std::vector<std::int32_t> ids_;
    std::size_t phase_{}, cursor_{};
    bool dynamic_{};
    Clock::time_point next_{};
};

class SpeciesReader {
    static constexpr auto kPet = "Azur.Gameplay.Table.TDPet";
    static constexpr auto kPetTable = "Azur.Gameplay.Table.TDPetTable";
    static constexpr auto kEnemy = "Azur.Gameplay.Table.TDEnemy";
public:
    struct Live { std::uint32_t species{}, trait{}; };

    Live Inspect(const CabbirdIl2CppApiV2& api, std::uint64_t address) {
        using namespace managed;
        Runtime r(api, &metadata_);
        cabbird::plugins::native::Root data(r, reinterpret_cast<Object*>(static_cast<std::uintptr_t>(address)));
        auto* object = data.Get();
        if (!object) return {};
        const auto type = r.TypeName(object);
        const bool monster = type == "Lens.Gameplay.Modules.BigWorld.MonsterData";
        if (!monster && type != "Lens.Gameplay.Modules.BigWorld.KiBoMonsterData") return {};
        auto* enemy = Ref(r, object, "get_config", kEnemy);
        if (!enemy || !Get<bool>(r, enemy, "CanCatchPet")) return {};
        const auto id = Get<std::int32_t>(r, enemy, "GetBasePetId");
        if (id <= 0) return {};
        std::uint32_t trait{};
        if (monster) {
            constexpr auto special = "Lens.Gameplay.Modules.BigWorld.EMonsterSpecialType";
            constexpr std::array names{"Color", "Flash", "FlashAndColor", "Colorful", "FlashAndColorful"};
            auto* cls = r.Api().v1.il2cpp_object_get_class(object);
            if (const auto* getSpecial = r.TryMethod(cls, "get_SpecialTypeParam", special)) {
                if (!special_values_) {
                    std::array<std::int32_t, names.size()> values{};
                    for (std::size_t i = 0; i < names.size(); ++i) values[i] = r.Enum(special, names[i]);
                    special_values_ = values;
                }
                const auto value = r.Value<std::int32_t>(r.Invoke(getSpecial, object), special);
                const auto match = std::find(special_values_->begin(), special_values_->end(), value);
                if (match != special_values_->end()) trait = static_cast<std::uint32_t>(match - special_values_->begin() + 1);
            }
        }
        return {static_cast<std::uint32_t>(id), trait};
    }

    std::shared_ptr<const std::vector<Species>> ReadCatalog(const CabbirdIl2CppApiV2& api) {
        using namespace managed;
        Runtime r(api, &metadata_);
        if (ids_.empty()) {
            ids_ = TableIds(r, kPetTable);
            std::erase_if(ids_, [](std::int32_t id) { return id <= 0; });
            if (ids_.empty()) return {};
            std::sort(ids_.begin(), ids_.end());
            rows_.reserve(ids_.size());
            return {};
        }
        const auto deadline = Clock::now() + std::chrono::microseconds(650);
        for (unsigned n{}; n < 16 && cursor_ < ids_.size() && (n == 0 || Clock::now() < deadline); ++n) {
            const auto id = ids_[cursor_++];
            auto* row = TableRow(r, kPetTable, kPet, id);
            if (!row || Get<std::int32_t>(r, row, "get_id") != id) continue;
            auto name = Name(r, row);
            if (name.empty()) continue;
            auto elements = CopyIds(r, Ref(r, row, "get_element", kIds));
            rows_.push_back({static_cast<std::uint32_t>(id), std::move(name), std::move(elements)});
        }
        if (cursor_ < ids_.size()) return {};
        return std::make_shared<const std::vector<Species>>(std::move(rows_));
    }

private:
    cabbird::plugins::native::Cache metadata_;
    std::optional<std::array<std::int32_t, 5>> special_values_;
    std::vector<std::int32_t> ids_;
    std::vector<Species> rows_;
    std::size_t cursor_{};
};
}  // namespace radar
