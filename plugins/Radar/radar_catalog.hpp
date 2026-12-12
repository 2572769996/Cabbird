// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "radar_data.hpp"
#include "radar_species.hpp"
#include "cabbird/plugin_support/world_hud.hpp"

#include <set>
#include <tuple>

namespace radar {
namespace managed = cabbird::plugins::world_hud;

// Only native values survive a tick. The game replaces its lists on world reloads.
class MapCatalog {
    using Runtime = managed::Runtime;
    using Object = managed::Object;
    using Clock = managed::Clock;
    using Scene = managed::Scene;
    static constexpr auto nodeType = "Lens.Gameplay.UI.MapNodeBase";
    static constexpr auto listType = "System.Collections.Generic.List<Lens.Gameplay.UI.MapNodeBase>";
    static constexpr auto kindType = "Azur.Gameplay.MapManager.mapSievingType";
    static constexpr auto resourceTable = "Azur.Gameplay.Table.TDWorldCollectingTable";
    struct Layer { CategoryId category; const char* key; const char* getter{}; };
    static constexpr std::array layers{
        Layer{CategoryId::transfer, "transfer", "GetAllTransferNode"},
        Layer{CategoryId::subTransfer, "subTransfer", "GetAllSubTransferNode"},
        Layer{CategoryId::rebornDoor, "rebornDoor"},
        Layer{CategoryId::crossing, "sceneBorderTransfer"},
        Layer{CategoryId::areaLevel, "areaLevel"},
        Layer{CategoryId::buff, "wildBuffBuild", "GetAllWildBuffBuildNode"},
        Layer{CategoryId::building, "collection", "GetAllCollectionNode"},
        Layer{CategoryId::elite, "eliteBoss"},
        Layer{CategoryId::boss, "boss"},
        Layer{CategoryId::monsterBoss, "monsterBoss"},
        Layer{CategoryId::mythical, "mythicalPet", "GetAllMythicalPetNode"},
        Layer{CategoryId::swarm, "manyKiboAppear", "GetAllManyKiboAppearNode"},
        Layer{CategoryId::duelGroup, "kiboduelGroup"},
        Layer{CategoryId::duel, "kiboDuel", "GetAllKiboDuelNode"},
        Layer{CategoryId::arena, "kiboDuelPvp"},
        Layer{CategoryId::dungeon, "dungeon"},
        Layer{CategoryId::dynamicDungeon, "dynamicDungeon", "GetAllDynamicDungeonNode"},
        Layer{CategoryId::dungeonBoss, "dungeonBoss"},
        Layer{CategoryId::task, "task", "GetAllTaskNode"},
        Layer{CategoryId::taskNpc, "taskNpc", "GetAllTaskNpcNode"},
        Layer{CategoryId::entrust, "entrustTaskNpc"},
        Layer{CategoryId::journey, "journey"},
        Layer{CategoryId::fishing, "fish"},
        Layer{CategoryId::wood, "wood"},
        Layer{CategoryId::ore, "ore"},
        Layer{CategoryId::stone, "stone"},
        Layer{CategoryId::gem, "gem"},
        Layer{CategoryId::gather, "mapCollectionItem"},
        Layer{CategoryId::ownPin, "selfNode"},
    };
    struct Resource { CategoryId kind; std::int32_t id; std::string name; };
    std::map<int, std::vector<Resource>> resources_;
    std::vector<int> keys_, objects_;
    std::size_t keyIndex_{}, objectIndex_{}, layer_{}, cursor_{}, habitat_{};
    std::vector<std::uint32_t> species_;
    std::uint64_t mask_{};
    unsigned visited_{}, invalid_{}, otherScene_{};
    std::size_t nodeCount_{}, skipped_{}, crossScene_{};
    Clock::time_point next_{}, nextResources_{};
    std::set<std::tuple<CategoryId, std::uint32_t, float, float>> positions_;
    std::vector<WorldTarget> pending_, materials_;
    bool Enabled(CategoryId k) const { return (mask_ >> static_cast<unsigned>(k)) & 1; }

    void ReadNode(Runtime& r, Object* o, int scene, CategoryId category, std::uint32_t species) {
        using namespace managed;
        const auto world = r.Read<int>(o, "sceneId", kInt);
        ++visited_;
        if (world > 0 && world != scene) { ++otherScene_; return; }
        const auto pos = r.Read<managed::Point>(o, "configPos", kVector);
        if (!Valid(pos) || (pos.x == 0 && pos.y == 0 && pos.z == 0)) { ++invalid_; return; }
        if (!positions_.emplace(category, species, pos.x, pos.z).second) return;
        const auto text = [&](const char* field) {
            auto* s = r.Ref(o, field, kString);
            return s ? r.View().ReadString(s, 128).value_or(std::string{}) : std::string{};
        };
        auto name = text("name");
        auto area = text("mapAreaName");
        if (name.empty()) name = area;
        else if (!area.empty() && area != name) name += " / " + area;
        // A habitat is a potential spawn area, never a live sighting.
        pending_.push_back({category, 0, species, pos.x, pos.y, pos.z, std::move(name),
            species != 0, false, 0, species});
    }

    bool Nodes(Runtime& r, int scene, Clock::time_point until, const std::set<std::uint32_t>& ids) {
        using namespace managed;
        auto* mgr = Static(r, kWorld, "get_MapMgr", "Azur.Gameplay.MapManager.MapManager");
        if (!mgr) return false;
        const bool habitats = Enabled(CategoryId::habitat);
        if (habitats && (species_.size() != ids.size() || !std::equal(ids.begin(), ids.end(), species_.begin()))) {
            species_.assign(ids.begin(), ids.end());
            habitat_ = cursor_ = layer_ = 0;
            pending_.clear();
            positions_.clear();
            visited_ = invalid_ = otherScene_ = 0;
            std::erase_if(points, [](const auto& t) { return t.category == CategoryId::habitat; });
            next_ = {};
        }
        if (Clock::now() < next_) return false;
        Object* dictionary{};
        int budget = 20;
        while (budget && Clock::now() < until) {
            Object* list{};
            CategoryId category{};
            std::uint32_t species{};
            if (layer_ < layers.size()) {
                const auto& entry = layers[layer_];
                category = entry.category;
                if (!Enabled(category)) { ++layer_; continue; }
                if (entry.getter) {
                    bool big = true;
                    list = Ref(r, mgr, entry.getter, listType, {kInt,kBool}, {&scene,&big});
                } else {
                    if (!dictionary) {
                        bool big = false;
                        dictionary = Ref(r, mgr, "GetMapNodeDic", "@ref", {kInt,kBool}, {&scene,&big});
                    }
                    auto k = r.Enum(kindType, entry.key);
                    if (dictionary && Get<bool>(r,dictionary,"ContainsKey",kBool,{kindType},{&k}))
                        list = Ref(r,dictionary,"get_Item",listType,{kindType},{&k});
                }
            } else if (habitats && habitat_ < species_.size() * 2) {
                category = CategoryId::habitat;
                species = species_[habitat_ / 2];
                auto pet = static_cast<int>(species);
                bool night = (habitat_ % 2) != 0, big = true, fixed = false;
                list = Ref(r, mgr, "getCurKiBoHabitatNode", listType, {kInt,kInt,kBool,kBool,kBool},
                           {&scene,&pet,&night,&big,&fixed});
            } else {
                nodeCount_ = visited_;
                skipped_ = invalid_;
                crossScene_ = otherScene_;
                visited_ = invalid_ = otherScene_ = 0;
                points.swap(pending_);
                pending_.clear();
                positions_.clear();
                layer_ = habitat_ = 0;
                next_ = Clock::now() + std::chrono::seconds(15);
                return true;
            }
            const auto count = list ? Get<int>(r, list, "get_Count") : 0;
            while (count > 0 && cursor_ < static_cast<std::size_t>(count)) {
                if (!budget || (budget < 20 && Clock::now() >= until)) return false;
                --budget;
                int index = static_cast<int>(cursor_++);
                if (auto* o = Ref(r, list, "get_Item", nodeType, {kInt}, {&index}))
                    ReadNode(r, o, scene, category, species);
            }
            cursor_ = 0;
            if (layer_ < layers.size()) ++layer_;
            else ++habitat_;
        }
        return false;
    }

    static CategoryId Material(int type, int item) {
        switch (type) {
        case 1: return CategoryId::berry;
        case 2: return CategoryId::herb;
        case 3: return CategoryId::flower;
        case 4: return CategoryId::food;
        case 5:
            // Item families from the JP WorldCollecting table.
            switch (item / 1000) {
            case 300: return CategoryId::wood;
            case 301: return CategoryId::stone;
            case 303: case 312: return CategoryId::ore;
            case 305: case 317: return CategoryId::fibre;
            }
        }
        return CategoryId::otherMaterial;
    }

    bool Resources(Runtime& r, const Scene& scene, Clock::time_point until) {
        using namespace managed;
        if (Clock::now() < nextResources_) return false;
        if (keys_.empty()) keys_ = TableIds(r, resourceTable);
        while (keyIndex_ < keys_.size()) {
            if (Clock::now() >= until) return false;
            const auto id = keys_[keyIndex_++];
            auto* row = TableRow(r, resourceTable, "Azur.Gameplay.Table.TDWorldCollecting", id);
            if (!row) continue;
            const auto item = Get<int>(r, row, "get_itemId");
            Resource material{Material(Get<int>(r, row, "get_type"), item),item,Name(r,row)};
            for (const auto spawner : CopyIds(r, Ref(r, row, "get_spawnerId", kIds)))
                resources_[spawner].push_back(material);
        }
        if (objects_.empty())
            objects_ = CopyIds(r, MapIds(r, scene, r.Enum(kObjectKind, "BreakableItem"), false));
        int budget = 32;
        while (objectIndex_ < objects_.size()) {
            if (!budget-- || Clock::now() >= until) return false;
            auto id = objects_[objectIndex_++];
            auto* row = MapRow(r, scene, id);
            if (!row || Get<int>(r,row,"get_isstory")) continue;
            auto it = resources_.find(Get<int>(r,row,"get_spawnerId"));
            if (it == resources_.end() || std::none_of(it->second.begin(), it->second.end(),
                    [&](const Resource& material){ return Enabled(material.kind); })) continue;
            auto* server = Ref(r, scene.map, "GetServerData", kObjectData, {kInt}, {&id});
            if (server ? (!r.Read<bool>(server,"active",kBool) || r.Read<bool>(server,"complete",kBool)) :
                (!Get<bool>(r, scene.map, "IsObjectActive", kBool, {kInt}, {&id}) ||
                  Get<bool>(r, scene.map, "IsObjectComplete", kBool, {kInt}, {&id}))) continue;
            const auto pos = Get<managed::Point>(r,row,"get_Position", kVector);
            if (!Valid(pos)) continue;
            for (const auto& resource : it->second)
                if (Enabled(resource.kind))
                    materials_.push_back({resource.kind, static_cast<std::uint64_t>(id), static_cast<std::uint32_t>(resource.id),
                        pos.x,pos.y,pos.z,resource.name,!server});
        }
        materials.swap(materials_);
        materials_.clear();
        objectIndex_ = 0;
        nextResources_ = Clock::now() + std::chrono::seconds(30);
        return true;
    }
public:
    std::vector<WorldTarget> points, materials;
    std::string error, status;
    std::string Progress() const {
        return " layer=" + std::to_string(layer_) + " index=" + std::to_string(cursor_) +
            " visited=" + std::to_string(visited_) + " resources=" + std::to_string(objectIndex_) +
            "/" + std::to_string(objects_.size());
    }
    void Step(Runtime& r, const Scene& scene, std::uint64_t mask, const Watchlist* watch) {
        if (mask != mask_) {
            mask_ = mask;
            pending_.clear();
            materials_.clear();
            positions_.clear();
            cursor_ = layer_ = habitat_ = objectIndex_ = 0;
            visited_ = invalid_ = otherScene_ = 0;
            next_ = nextResources_ = {};
            std::erase_if(points,[&](const auto& x) { return !Enabled(x.category); });
            std::erase_if(materials,[&](const auto& x) { return !Enabled(x.category); });
        }
        if (!mask || !watch) return;
        const auto until = Clock::now() + std::chrono::microseconds(850);
        bool changed{};
        try {
            if (Clock::now() >= next_ || (Enabled(CategoryId::habitat) &&
                (species_.size() != watch->species.size() || !std::equal(species_.begin(), species_.end(), watch->species.begin()))))
                changed = Nodes(r, scene.id, until, watch->species);
        } catch (const std::exception& e) {
            error = std::string("Radar map locations: ") + e.what();
            next_ = Clock::now() + std::chrono::seconds(15);
        }
        if (Clock::now() < until && (Enabled(CategoryId::wood) || Enabled(CategoryId::ore) || Enabled(CategoryId::stone) ||
            Enabled(CategoryId::fibre) || Enabled(CategoryId::berry) || Enabled(CategoryId::herb) || Enabled(CategoryId::flower) ||
            Enabled(CategoryId::food) || Enabled(CategoryId::otherMaterial))) {
            try { changed |= Resources(r, scene, until); }
            catch (const std::exception& e) {
                error = std::string("Radar resources: ") + e.what();
                nextResources_ = Clock::now() + std::chrono::seconds(30);
            }
        }
        if (changed)
            status = "Radar: locations=" + std::to_string(points.size()) + " habitats=" +
                std::to_string(std::count_if(points.begin(), points.end(), [](const auto& m) { return m.species != 0; })) +
                " resources=" + std::to_string(materials.size()) + " selected_species=" + std::to_string(species_.size()) +
                " nodes=" + std::to_string(nodeCount_) + " missing_pos=" + std::to_string(skipped_) +
                " elsewhere=" + std::to_string(crossScene_) + " resource_ids=" + std::to_string(objects_.size()) +
                " spawners=" + std::to_string(resources_.size());
    }
};
} // namespace radar
