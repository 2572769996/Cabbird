#pragma once

// Community MapMarkers completion/viewpoint discovery, using the current
// client's named metadata before falling back to icon completion hints.
void ReadCityName(const Runtime& runtime, Context& c, std::int32_t scene) {
    if (c.mapNames_.contains(scene)) return;
    Object* row{};
    void* args[]{&scene};
    if (!Invoke(runtime, Static(runtime, runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDWorldCityTable"),
            "GetData", {"System.Int32"}, "Azur.Gameplay.Table.TDWorldCity"), nullptr, args, row) || !row) return;
    Root rowRoot(runtime, row);
    Object* language{};
    if (!StructInvoke(runtime, Member(runtime, rowRoot.get(), "get_city", {},
            "Lens.Gameplay.Modules.BigWorld.Config.LangString"), rowRoot.get(), language) || !language) return;
    Root languageRoot(runtime, language);
    Object* text{};
    if (Invoke(runtime, Member(runtime, languageRoot.get(), "get_value", {}, "System.String"),
            languageRoot.get(), nullptr, text) && text) {
        if (auto name = runtime.ReadString(text); name && !name->empty()) c.mapNames_[scene] = std::move(*name);
    }
}

Object* ReadReference(const Runtime& runtime, Object* object, const char* name,
    std::string_view type) {
    if (!object) return nullptr;
    const auto& api = runtime.Functions();
    auto* field = runtime.FindField(api.il2cpp_object_get_class(object), name);
    if (!field || (api.il2cpp_field_get_flags(field) & 0x10u)) return nullptr;
    const auto actual = runtime.TypeName(api.il2cpp_field_get_type(field));
    if (actual != type && !(type.ends_with('<') && actual.starts_with(type))) return nullptr;
    Object* result{};
    api.il2cpp_field_get_value(object, field, &result);
    return result;
}

bool NodeComplete(const Runtime& runtime, Object* row, std::int32_t id, bool currentScene,
    bool* known = nullptr) {
    if (known) *known = false;
    const Method* method{};
    for (const auto* owner : {"MiniMapTraceNodeOverlayFeature", "ModuleMainMiniMap"}) {
        method = Static(runtime, runtime.FindClassAnyImage("Lens.Gameplay.UI", owner),
            "IsTraceWorldMapNodeComplete",
            {"Azur.Gameplay.Table.TDWorldmap", "System.Int32", "System.Boolean"}, "System.Boolean");
        if (method) break;
    }
    auto* data = row ? runtime.Functions().il2cpp_object_unbox(row) : nullptr;
    if (!method || !data) return false;
    void* args[]{data, &id, &currentScene};
    bool complete{};
    const bool read = Value(runtime, method, nullptr, args, complete);
    if (known) *known = read;
    return read && complete;
}

// Called once per scene during the existing incremental node scan. The row
// lookup and playable-type lookup are shared by both map modes.
void ReadMapDetails(const Runtime& runtime, Context& c, std::int32_t scene) {
    ReadCityName(runtime, c, scene);
    auto* table = runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDWorldmapTable");
    const auto* allData = Static(runtime, table, "GetAllData", {"System.Int32"},
        "System.Collections.Generic.List<Azur.Gameplay.Table.TDWorldmap>");
    Object* list{};
    void* args[]{&scene};
    if (!Invoke(runtime, allData, nullptr, args, list) || !list) return;
    Root root(runtime, list);
    std::int32_t count{};
    if (!Value(runtime, Member(runtime, root.get(), "get_Count", {}, "System.Int32"),
            root.get(), nullptr, count) || count <= 0) return;
    const auto* item = Member(runtime, root.get(), "get_Item", {"System.Int32"},
        "Azur.Gameplay.Table.TDWorldmap");
    if (!item) return;

    std::map<std::int32_t, std::vector<std::size_t>> nodes;
    for (std::size_t i{}; i < c.markers_.size(); ++i)
        if (c.markers_[i].mapId == scene) nodes[c.markers_[i].id].push_back(i);
    auto* playableTable = runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDPlayableTable");
    const auto* getPlay = Static(runtime, playableTable, "GetData", {"System.Int32"},
        "Azur.Gameplay.Table.TDPlayable");
    std::map<std::int32_t, bool> viewpoints;
    for (std::int32_t i{}; i < count; ++i) {
        Object* row{};
        void* element[]{&i};
        if (!Invoke(runtime, item, root.get(), element, row) || !row) continue;
        Root rowRoot(runtime, row);
        std::int32_t id{}, expand{};
        if (!StructValue(runtime, Member(runtime, rowRoot.get(), "get_id", {}, "System.Int32"),
                rowRoot.get(), id)) continue;
        StructValue(runtime, Member(runtime, rowRoot.get(), "get_expandId", {}, "System.Int32"),
            rowRoot.get(), expand);
        auto found = nodes.find(id);
        if (expand > 0 && getPlay) {
            if (!viewpoints.contains(expand)) {
                Object* play{};
                void* playArgs[]{&expand};
                std::int32_t type{};
                bool viewpoint{};
                if (Invoke(runtime, getPlay, nullptr, playArgs, play) && play) {
                    Root playRoot(runtime, play);
                    viewpoint = StructValue(runtime, Member(runtime, playRoot.get(), "get_type", {},
                        "System.Int32"), playRoot.get(), type) && type == 22;
                }
                viewpoints.emplace(expand, viewpoint);
            }
            const bool listed = found != nodes.end() &&
                std::any_of(found->second.begin(), found->second.end(), [&](std::size_t index) {
                    return c.markers_[index].kind == kPhotoKind;
                });
            if (viewpoints.at(expand) && !listed) {
                Marker marker;
                marker.id = marker.worldMapId = id;
                marker.kind = marker.type = kPhotoKind;
                marker.mapId = marker.sceneId = scene;
                marker.hasPosition = StructValue(runtime, Member(runtime, rowRoot.get(), "get_Position", {},
                    "UnityEngine.Vector3"), rowRoot.get(), marker.position);
                if (marker.hasPosition) {
                    const auto number = std::to_string(expand);
                    const std::string_view values[]{number};
                    marker.name = c.text.Format("name.viewpoint", "Viewpoint {0}", values);
                    nodes[id].push_back(c.markers_.size());
                    c.markers_.push_back(std::move(marker));
                    found = nodes.find(id);
                }
            }
        }
        if (found == nodes.end()) continue;
        bool known{};
        const bool complete = NodeComplete(runtime, rowRoot.get(), id, scene == c.worldId_, &known);
        for (const auto index : found->second) {
            auto& marker = c.markers_[index];
            marker.expandId = expand;
            marker.hasProgress = marker.hasProgress || known;
            if (complete) { marker.complete = true; marker.hasProgress = true; }
        }
    }
}

// The original plugin recognizes a changed icon when a kind overwhelmingly
// shares one icon. A named completion answer takes precedence over that hint.
void MarkFinished(Context& c) {
    constexpr std::int32_t kinds[]{23, 22, 25, 90, 2, 9, 26};
    std::map<std::int32_t, std::map<std::string, std::uint32_t>> counts;
    std::map<std::int32_t, std::uint32_t> totals;
    for (const auto& marker : c.markers_) {
        if (std::find(std::begin(kinds), std::end(kinds), marker.kind) == std::end(kinds)) continue;
        ++counts[marker.kind][marker.icon];
        ++totals[marker.kind];
    }
    for (auto& marker : c.markers_) {
        if (marker.hasProgress || marker.complete) continue;
        const auto found = counts.find(marker.kind);
        if (found == counts.end() || found->second.size() < 2) continue;
        const auto usual = std::max_element(found->second.begin(), found->second.end(),
            [](const auto& left, const auto& right) { return left.second < right.second; });
        if (usual->second * 5 < totals.at(marker.kind) * 4 || marker.icon == usual->first) continue;
        marker.complete = marker.hasProgress = true;
    }
}

void ReadFinishedPlayables(const Runtime& runtime, Context& c) {
    auto* klass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "StoreManager");
    Object* manager{};
    for (const auto* name : {"get_Instance", "get_instance"})
        if (Invoke(runtime, Static(runtime, klass, name, {}), nullptr, nullptr, manager) && manager) break;
    Root managerRoot(runtime, manager);
    Root dictionary(runtime, ReadReference(runtime, managerRoot.get(), "m_typeDict",
        "System.Collections.Generic.Dictionary<"));
    Object* store{};
    ForEachObjectValue(runtime, dictionary.get(), [&](Object* value) {
        const auto& api = runtime.Functions();
        if (value && runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(value))) ==
                "Lens.Gameplay.UI.PlayableStore") {
            store = value;
            return false;
        }
        return true;
    });
    Root storeRoot(runtime, store);
    Root plays(runtime, ReadReference(runtime, storeRoot.get(), "m_FinishPlays",
        "System.Collections.Generic.Dictionary<"));
    if (!plays.get()) return;
    const auto* contains = Member(runtime, plays.get(), "ContainsKey", {"System.UInt32"}, "System.Boolean");
    if (!contains) contains = Member(runtime, plays.get(), "ContainsKey", {"System.Int32"}, "System.Boolean");
    if (!contains) return;
    std::map<std::int32_t, bool> finished;
    for (auto& marker : c.markers_) {
        if (marker.expandId <= 0 || marker.complete) continue;
        if (!finished.contains(marker.expandId)) {
            auto id = marker.expandId;
            void* args[]{&id};
            bool complete{};
            Value(runtime, contains, plays.get(), args, complete);
            finished.emplace(id, complete);
        }
        if (finished.at(marker.expandId)) { marker.complete = true; marker.hasProgress = true; }
    }
}
