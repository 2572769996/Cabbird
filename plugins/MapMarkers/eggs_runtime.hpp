#pragma once

Object* EggMapService(const Runtime& runtime) {
    auto* world = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    Object* service{};
    if (!Invoke(runtime, Static(runtime, world, "get_service", {},
            "Azur.Gameplay.World.Service.SceneService"), nullptr, nullptr, service) || !service)
        return nullptr;
    Root root(runtime, service);
    const auto& api = runtime.Functions();
    auto* field = runtime.FindField(api.il2cpp_object_get_class(root.get()), "map");
    if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) !=
            "Azur.Gameplay.World.Service.Map.MapService" ||
        (api.il2cpp_field_get_flags(field) & 0x10u)) return nullptr;
    Object* map{};
    api.il2cpp_field_get_value(root.get(), field, &map);
    return map;
}

bool EggObjectType(const Runtime& runtime, std::int32_t& value) {
    auto* klass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "EWorldObjectType");
    auto* field = klass ? runtime.FindField(klass, "KiboEgg") : nullptr;
    const auto& api = runtime.Functions();
    auto* underlying = klass ? runtime.FindField(klass, "value__") : nullptr;
    if (!field || !underlying || runtime.TypeName(api.il2cpp_field_get_type(underlying)) != "System.Int32" ||
        runtime.TypeName(api.il2cpp_field_get_type(field)) != "Lens.Gameplay.Modules.Azur.EWorldObjectType" ||
        !(api.il2cpp_field_get_flags(field) & 0x40u)) return false;
    api.il2cpp_field_static_get_value(field, &value);
    return true;
}

std::vector<std::int32_t> EggNumbers(const Runtime& runtime, Object* collection) {
    std::vector<std::int32_t> result;
    if (!collection) return result;
    Root collectionRoot(runtime, collection);
    Object* enumerator{};
    if (!Invoke(runtime, Member(runtime, collectionRoot.get(), "GetEnumerator", {}),
            collectionRoot.get(), nullptr, enumerator) || !enumerator) return result;
    Root root(runtime, enumerator);
    const auto* next = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {}, "System.Int32");
    const auto& api = runtime.Functions();
    auto* parent = api.il2cpp_class_get_parent(api.il2cpp_object_get_class(root.get()));
    const bool valueType = parent && runtime.TypeName(api.il2cpp_class_get_type(parent)) == "System.ValueType";
    if (!next || !current) return result;
    for (;;) {
        bool more{};
        const bool advanced = valueType ? StructValue(runtime, next, root.get(), more)
            : Value(runtime, next, root.get(), nullptr, more);
        if (!advanced || !more) break;
        std::int32_t id{};
        const bool read = valueType ? StructValue(runtime, current, root.get(), id)
            : Value(runtime, current, root.get(), nullptr, id);
        if (!read) break;
        result.push_back(id);
    }
    return result;
}

std::vector<std::int32_t> EggObjectIds(const Runtime& runtime, Object* map,
    std::int32_t kind, std::int32_t sceneId = 0) {
    Object* list{};
    void* args[]{&sceneId, &kind};
    const auto* method = sceneId
        ? Member(runtime, map, "GetObjectsIdByType", {"System.Int32", "Lens.Gameplay.Modules.Azur.EWorldObjectType"},
            "System.Collections.Generic.List<System.Int32>")
        : Member(runtime, map, "GetObjectsIdByTypeFromRebornPos", {"Lens.Gameplay.Modules.Azur.EWorldObjectType"},
            "System.Collections.Generic.List<System.Int32>");
    if (!Invoke(runtime, method, map, sceneId ? args : args + 1, list)) return {};
    return EggNumbers(runtime, list);
}

Object* EggTableRow(const Runtime& runtime, const char* table, const char* type, std::int32_t id) {
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", table);
    Object* row{};
    void* args[]{&id};
    if (!Invoke(runtime, Static(runtime, klass, "GetData", {"System.Int32"}, type), nullptr, args, row))
        return nullptr;
    std::int32_t offset{};
    return ReadInt(runtime, row, "rowOffset", offset) && offset ? row : nullptr;
}

bool EggRebornRow(const Runtime& runtime, Context& c, Object* row, Egg& egg) {
    Root root(runtime, row);
    if (!StructValue(runtime, Member(runtime, root.get(), "get_id", {}, "System.Int32"), root.get(), egg.id) ||
        !StructValue(runtime, Member(runtime, root.get(), "get_groupId", {}, "System.Int32"), root.get(), egg.groupId) ||
        !StructValue(runtime, Member(runtime, root.get(), "get_sceneId", {}, "System.Int32"), root.get(), egg.sceneId))
        return false;
    Object* position{};
    if (!StructInvoke(runtime, Member(runtime, root.get(), "get_position", {},
            "System.Collections.Generic.List<System.Single>"), root.get(), position) || !position) return false;
    Root positionRoot(runtime, position);
    std::int32_t count{};
    if (!Value(runtime, Member(runtime, positionRoot.get(), "get_Count", {}, "System.Int32"),
            positionRoot.get(), nullptr, count) || count < 3) return false;
    const auto* item = Member(runtime, positionRoot.get(), "get_Item", {"System.Int32"}, "System.Single");
    float coordinates[3]{};
    for (std::int32_t i = 0; i < 3; ++i) {
        void* args[]{&i};
        if (!Value(runtime, item, positionRoot.get(), args, coordinates[i])) return false;
    }
    egg.position = {coordinates[0], coordinates[1], coordinates[2]};
    egg.hasPosition = true;
    egg.refreshPosId = egg.id;
    egg.name = MapName(c.text, egg.sceneId);
    return egg.id > 0;
}

bool EggDynamicData(const Runtime& runtime, Object* map, Egg& egg) {
    Object* data{};
    void* args[]{&egg.objectId};
    if (!Invoke(runtime, Member(runtime, map, "GetDynamicData", {"System.Int32"},
            "Azur.Gameplay.Table.WorldMapObjCfgData"), map, args, data) || !data) return false;
    Root root(runtime, data);
    std::int32_t objectId{};
    if (!ReadInt(runtime, root.get(), "worldMapId", objectId) || objectId != egg.objectId) return false;
    std::int32_t scene{};
    ReadInt(runtime, root.get(), "mapId", scene);
    if (scene) egg.sceneId = scene;
    ReadInt(runtime, root.get(), "spawnerId", egg.spawnerId);
    ReadInt(runtime, root.get(), "dynamicRefreshPosId", egg.refreshPosId);
    egg.hasPosition = ReadVector(runtime, root.get(), "pos", egg.position);
    return true;
}

void EggStaticPosition(const Runtime& runtime, Egg& egg) {
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDWorldmapTable");
    Object* row{};
    void* args[]{&egg.objectId, &egg.sceneId};
    if (!Invoke(runtime, Static(runtime, klass, "GetData", {"System.Int32", "System.Int32"},
            "Azur.Gameplay.Table.TDWorldmap"), nullptr, args, row) || !row) return;
    Root root(runtime, row);
    std::int32_t offset{};
    if (!ReadInt(runtime, root.get(), "rowOffset", offset) || !offset) return;
    egg.hasPosition = StructValue(runtime, Member(runtime, root.get(), "get_Position", {},
        "UnityEngine.Vector3"), root.get(), egg.position);
    StructValue(runtime, Member(runtime, root.get(), "get_spawnerId", {}, "System.Int32"), root.get(), egg.spawnerId);
}

void EggObjectState(const Runtime& runtime, Object* map, Egg& egg) {
    egg.active = false;
    egg.complete = false;
    egg.serverKnown = false;
    if (!egg.objectId) return;
    void* args[]{&egg.objectId};
    Value(runtime, Member(runtime, map, "IsObjectComplete", {"System.Int32"}, "System.Boolean"),
        map, args, egg.complete);
    Object* server{};
    if (Invoke(runtime, Member(runtime, map, "GetServerData", {"System.Int32"},
            "Azur.Gameplay.World.Service.Map.ObjectServerData"), map, args, server) && server) {
        Root root(runtime, server);
        bool complete{};
        egg.serverKnown = ReadBool(runtime, root.get(), "active", egg.active) &&
            ReadBool(runtime, root.get(), "complete", complete);
        egg.complete = egg.complete || complete;
        bool hasBorn{};
        if (!egg.hasPosition && ReadBool(runtime, root.get(), "hasBornPositionSet", hasBorn) && hasBorn)
            egg.hasPosition = ReadVector(runtime, root.get(), "bornPosition", egg.position);
    }
    if (!egg.serverKnown)
        Value(runtime, Member(runtime, map, "IsObjectActive", {"System.Int32"}, "System.Boolean"),
            map, args, egg.active);
}

void RefreshEgg(const Runtime& runtime, Context& c, Egg& egg) {
    if (egg.objectId > 0) egg.lastObjectId = egg.objectId;
    Root map(runtime, EggMapService(runtime));
    egg.active = false;
    egg.complete = false;
    egg.serverKnown = false;
    if (!map.get()) {
        egg.live = false;
        if (egg.refreshPosId > 0) egg.objectId = 0;
        return;
    }
    if (egg.refreshPosId > 0) {
        const auto rebornId = egg.refreshPosId;
        egg.objectId = 0;
        egg.live = false;
        std::int32_t kind{};
        if (!EggObjectType(runtime, kind)) return;
        for (const auto id : EggObjectIds(runtime, map.get(), kind)) {
            Egg dynamic;
            dynamic.objectId = id;
            if (!EggDynamicData(runtime, map.get(), dynamic) || dynamic.refreshPosId != rebornId) continue;
            egg.objectId = dynamic.objectId;
            egg.lastObjectId = dynamic.objectId;
            egg.spawnerId = dynamic.spawnerId;
            egg.sceneId = dynamic.sceneId;
            if (dynamic.hasPosition) { egg.position = dynamic.position; egg.hasPosition = true; }
            egg.live = true;
            break;
        }
        if (!egg.live) {
            Egg previous;
            previous.objectId = egg.lastObjectId;
            EggObjectState(runtime, map.get(), previous);
            egg.complete = previous.complete;
            egg.serverKnown = previous.serverKnown;
            return;
        }
    } else {
        egg.live = egg.objectId > 0;
        if (!EggDynamicData(runtime, map.get(), egg)) EggStaticPosition(runtime, egg);
    }
    EggObjectState(runtime, map.get(), egg);
    egg.name = MapName(c.text, egg.sceneId);
}

void ReadEggs(const Runtime& runtime, Context& c) {
    c.eggs_.clear();
    c.eggScan_.failure.clear();
    Root map(runtime, EggMapService(runtime));
    std::int32_t kind{};
    if (!map.get() || !EggObjectType(runtime, kind)) {
        c.eggScan_.failure = "The map service or KiboEgg object type is unavailable";
        return;
    }
    if (c.worldId_ > 0) c.eggScan_.sceneIds.insert(c.worldId_);
    for (const auto& marker : c.markers_)
        if (marker.mapId > 0) c.eggScan_.sceneIds.insert(marker.mapId);
    auto* world = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    Object* manager{};
    Invoke(runtime, Static(runtime, world, "get_KiboAreaManager", {},
        "Lens.Gameplay.KiboArea.KiboAreaManager"), nullptr, nullptr, manager);
    Root areas(runtime, manager);
    Object* scenes{};
    if (Invoke(runtime, Member(runtime, areas.get(), "GetAllSceneIds", {},
            "System.Collections.Generic.IEnumerable<System.Int32>"), areas.get(), nullptr, scenes))
        for (const auto scene : EggNumbers(runtime, scenes)) c.eggScan_.sceneIds.insert(scene);

    std::map<std::int32_t, Egg> entries;
    for (const auto scene : c.eggScan_.sceneIds) {
        for (const auto id : EggObjectIds(runtime, map.get(), kind, scene)) {
            Egg egg;
            egg.id = egg.objectId = id;
            egg.sceneId = scene;
            egg.live = true;
            EggStaticPosition(runtime, egg);
            EggObjectState(runtime, map.get(), egg);
            egg.name = MapName(c.text, scene);
            entries.emplace(id, std::move(egg));
        }
    }
    std::vector<Egg> dynamicEggs;
    std::set<std::int32_t> newGroups;
    for (const auto id : EggObjectIds(runtime, map.get(), kind)) {
        Egg egg;
        egg.id = egg.objectId = id;
        egg.sceneId = c.worldId_;
        egg.live = true;
        EggDynamicData(runtime, map.get(), egg);
        EggObjectState(runtime, map.get(), egg);
        egg.name = MapName(c.text, egg.sceneId);
        if (egg.refreshPosId > 0) {
            Object* row = EggTableRow(runtime, "TDWorldRebornPosTable", "Azur.Gameplay.Table.TDWorldRebornPos", egg.refreshPosId);
            Egg candidate;
            if (row && EggRebornRow(runtime, c, row, candidate)) {
                egg.groupId = candidate.groupId;
                if (!c.eggScan_.rebornGroups.count(egg.groupId)) newGroups.insert(egg.groupId);
            }
        }
        dynamicEggs.push_back(std::move(egg));
    }
    if (!newGroups.empty()) {
        WalkTable(runtime, c, "TDWorldRebornPosTable", "Azur.Gameplay.Table.TDWorldRebornPos", [&](Object* row) {
            std::int32_t group{};
            if (!StructValue(runtime, Member(runtime, row, "get_groupId", {}, "System.Int32"), row, group) ||
                !newGroups.count(group)) return true;
            Egg candidate;
            if (EggRebornRow(runtime, c, row, candidate))
                c.eggScan_.rebornGroups[group].push_back(std::move(candidate));
            return true;
        });
    }
    std::set<std::int32_t> boundObjects;
    for (const auto& [group, candidates] : c.eggScan_.rebornGroups) {
        for (auto candidate : candidates) {
            for (const auto& dynamic : dynamicEggs) {
                if (dynamic.refreshPosId != candidate.refreshPosId) continue;
                const auto rebornId = candidate.id;
                candidate = dynamic;
                candidate.id = rebornId;
                boundObjects.insert(dynamic.objectId);
                entries.erase(dynamic.objectId);
                break;
            }
            entries.emplace(candidate.id, std::move(candidate));
        }
    }
    for (auto& egg : dynamicEggs)
        if (!boundObjects.count(egg.objectId)) entries.insert_or_assign(egg.id, std::move(egg));

    for (auto scene : c.eggScan_.sceneIds) {
        Object* dictionary{};
        void* args[]{&scene};
        if (!Invoke(runtime, Member(runtime, areas.get(), "GetKiboAreaDataBySceneId", {"System.Int32"},
                "System.Collections.Generic.Dictionary<System.Int32,Lens.Gameplay.KiboArea.KiboAreaData>"),
                areas.get(), args, dictionary) || !dictionary) continue;
        Root dictionaryRoot(runtime, dictionary);
        ForEachIntObjectDictionary(runtime, dictionaryRoot.get(), [&](std::int32_t areaKey, Object* area) {
            Root areaRoot(runtime, area);
            Egg egg;
            egg.id = areaKey;
            if (!Value(runtime, Member(runtime, areaRoot.get(), "get_WorldMapId", {}, "System.Int32"),
                    areaRoot.get(), nullptr, egg.objectId) || egg.objectId <= 0 || entries.count(egg.id)) return true;
            egg.sceneId = scene;
            Value(runtime, Member(runtime, areaRoot.get(), "get_SceneId", {}, "System.Int32"),
                areaRoot.get(), nullptr, egg.sceneId);
            egg.hasPosition = Value(runtime, Member(runtime, areaRoot.get(), "get_WorldPosition", {},
                "UnityEngine.Vector3"), areaRoot.get(), nullptr, egg.position);
            Value(runtime, Member(runtime, areaRoot.get(), "get_worldRebornPosConfigId", {}, "System.Int32"),
                areaRoot.get(), nullptr, egg.refreshPosId);
            egg.name = MapName(c.text, egg.sceneId);
            entries.emplace(egg.id, std::move(egg));
            return true;
        });
    }
    for (auto& [id, egg] : entries) c.eggs_.push_back(std::move(egg));
}
