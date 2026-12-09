#pragma once

#include "home_scan.hpp"

#include <nlohmann/json.hpp>
#include <charconv>
#include <set>
#include <string>
#include <string_view>

namespace home_kibo::game {
using cabbird::plugins::native::Object;
using cabbird::plugins::native::Runtime;
using cabbird::plugins::native::Require;
using Json = nlohmann::ordered_json;

inline constexpr auto HomeStore = "Lens.Gameplay.UI.Home.HomeStore";
inline constexpr auto BuildData = "Lens.Gameplay.UI.Home.HomeBuildData";
inline constexpr auto RanchData = "Lens.Gameplay.UI.Home.HomeRanchData";
inline constexpr auto AutoData = "Lens.Gameplay.UI.Home.HomeBuildAutoData";
inline constexpr auto PetData = "Lens.Gameplay.UI.PetData";
inline constexpr auto PetStore = "Lens.Gameplay.UI.PetStore";
inline constexpr auto World = "Lens.Gameplay.Modules.Azur.AzurWorld";
inline constexpr auto Callback = "Azur.Gameplay.Core.Net.OnNetMsgCallback";
inline constexpr auto LangString = "Lens.Gameplay.Modules.BigWorld.Config.LangString";

inline Object* Call(Runtime& r, Object* object, std::string_view name, std::string_view result,
                    std::initializer_list<std::string_view> parameters = {},
                    std::initializer_list<void*> arguments = {}) {
    Require(object != nullptr, "no-store");
    return r.Invoke(r.Method(r.Api().v1.il2cpp_object_get_class(object), name, result, parameters), object, arguments);
}

inline Object* Store(Runtime& r) {
    auto* value = r.Invoke(r.Method(HomeStore, "GetStore", HomeStore, {}, true));
    Require(value != nullptr, "no-store");
    return value;
}

inline Object* Pets(Runtime& r) {
    auto* manager = r.Invoke(r.Method(World, "get_playerMgr", "Azur.Gameplay.PlayerModule.PlayerManager", {}, true));
    Require(manager != nullptr, "no-manager");
    auto* player = Call(r, manager, "get_myPlayerData", "Azur.Gameplay.PlayerModule.MyPlayerData");
    Require(player != nullptr, "no-player");
    auto* store = Call(r, player, "get_petData", PetStore);
    Require(store != nullptr, "no-pet-store");
    return store;
}

inline Object* Pet(Runtime& r, std::uint64_t guid) {
    bool create = false;
    auto* value = Call(r, Pets(r), "GetPet", PetData, {"System.UInt64", "System.Boolean"}, {&guid, &create});
    Require(value != nullptr, "pet-status");
    return value;
}

inline Object* Build(Runtime& r, unsigned guid) {
    auto* value = Call(r, Store(r), "GetBuildData", BuildData, {"System.UInt32"}, {&guid});
    Require(value != nullptr, "no-build");
    return value;
}

inline Object* Ranch(Runtime& r, unsigned block) {
    auto* value = Call(r, Store(r), "GetRanchData", RanchData, {"System.UInt32"}, {&block});
    Require(value != nullptr, "no-ranch");
    return value;
}

inline std::uint64_t Guid(std::string_view text) {
    std::uint64_t value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    Require(!text.empty() && result.ec == std::errc{} && result.ptr == text.data() + text.size() && value, "step");
    return value;
}

inline std::string Text(Runtime& r, Object* value) {
    if (!value) return {};
    const auto text = r.View().ReadString(value);
    Require(text.has_value(), "Game text is unavailable");
    return *text;
}

inline std::string Name(Runtime& r, Object* row, std::string_view field) {
    if (!row) return {};
    auto* name = Call(r, row, field, LangString);
    return name ? Text(r, Call(r, name, "get_value", "System.String")) : std::string{};
}

inline Object* Row(Runtime& r, std::string_view table, std::int32_t id) {
    if (id <= 0) return nullptr;
    bool errors = false;
    const auto type = "Azur.Gameplay.Table." + std::string(table);
    auto* row = r.Invoke(r.Method(type + "Table", "GetData", type,
        {"System.Int32", "System.Boolean"}, true), nullptr, {&id, &errors});
    return row && r.Read<std::int32_t>(row, "rowOffset", "System.Int32") > 0 ? row : nullptr;
}

inline std::string IntList(Runtime& r, Object* values) {
    std::string result;
    for (auto value : r.Ints(values, 4096)) {
        if (!result.empty()) result += '|';
        result += std::to_string(value);
    }
    return result;
}

struct Occupancy {
    std::set<std::string> assigned;
    std::string direct, shown;
    bool vacant{};
};

inline Occupancy Occupants(Runtime& r, Object* build) {
    Occupancy result;
    result.direct = std::to_string(r.Read<std::uint64_t>(build, "petGuid", "System.UInt64"));
    result.shown = std::to_string(r.Read<std::uint64_t>(build, "showPetGuid", "System.UInt64"));
    if (result.direct != "0") result.assigned.insert(result.direct);
    auto* list = Call(r, build, "GetStationedPetGuidList", "System.Collections.Generic.List<System.UInt64>");
    Require(list != nullptr, "Building assignments are unavailable");
    for (auto* item : r.Items(list, 4096)) {
        const auto guid = r.Value<std::uint64_t>(item);
        if (guid) result.assigned.insert(std::to_string(guid));
    }
    // HomeBuildProductData is a production queue, with no petGuid field in the
    // supported clients. Stationed workers are owned by the building itself.
    result.vacant = result.assigned.empty() && result.shown == "0";
    return result;
}

inline Json Hub(Runtime& r, Object* store) {
    auto* values = Call(r, store, "GetHomeHubStationedPetGuidList", "System.Collections.Generic.List<System.UInt64>");
    Require(values != nullptr, "capacity-unavailable");
    Json result = Json::array();
    std::set<std::uint64_t> seen;
    for (auto* value : r.Items(values, 100000)) {
        const auto guid = r.Value<std::uint64_t>(value);
        Require(guid && seen.insert(guid).second, "Hub membership is invalid");
        result.push_back(std::to_string(guid));
    }
    return result;
}

inline std::optional<Json> RanchSlots(Runtime& r, Object* ranch) {
    Json slots = Json::array();
    auto* dictionary = r.Ref(ranch, "productPets",
        "System.Collections.Generic.Dictionary<System.UInt32,Lens.Gameplay.UI.Home.HomeRanchProductPetInfo>");
    if (!dictionary) return {};
    for (auto* key : r.Keys(dictionary, 4096)) {
        auto index = r.Value<std::uint32_t>(key);
        auto* info = Call(r, dictionary, "get_Item", "Lens.Gameplay.UI.Home.HomeRanchProductPetInfo",
            {"System.UInt32"}, {&index});
        Require(info != nullptr, "Ranch slot is unavailable");
        slots.push_back(Json{{"i", index}, {"pet", std::to_string(r.Read<std::uint64_t>(info, "petGuid", "System.UInt64"))}});
    }
    return slots;
}

inline void Reply(Runtime& r, NativeState& state, Json& output) {
    const auto reply = state.reply.Poll(r);
    output["called"] = reply.has_value();
    output["code"] = reply ? reply->code : -1;
    if (reply && reply->code != 0) {
        const auto reason = "server-" + std::to_string(reply->code);
        state.reply.Reset(r);
        throw std::runtime_error(reason);
    }
}

inline Object* BeginRequest(Runtime& r, NativeState& state) {
    state.reply.Reset(r);
    state.reply.Create(r);
    return state.reply.Callback(r);
}

template<class Work> bool Run(const CabbirdIl2CppApiV2& api, NativeState& state,
                              std::string& output, std::string& error, Work&& work) {
    output.clear();
    error.clear();
    try {
        Runtime runtime(api, &state.cache);
        auto result = work(runtime);
        output = result.dump();
        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
    } catch (...) {
        error = "native-exception";
    }
    output = Json{{"ok", false}, {"error", error}}.dump();
    return false;
}
}  // namespace home_kibo::game
