// Plugin origin: CarolBicsi.
// Source: https://github.com/CarolBcsi/Cabbird/tree/37642c8
// MapMarkers -- 显示大地图上的标记，并按种类筛选。
//
// Derived from the Cabbird RarityScan plugin (AGPL-3.0-only, CabbirdAP/Cabbird).
// Reads map nodes and egg refresh data from the active client. Egg collection
// runs as a user-started queue on the game thread.
//
// The map keeps its markers in separate lists, one per kind. Which list holds
// which kind is found by reading the lists themselves, so the list can be
// matched to the name the player sees on the map.

#include "cabbird/sdk/plugin.h"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/plugin_support/native_runtime.hpp"
#include "cabbird/plugin_support/native_reply.hpp"
#include "cabbird/plugin_support/xlua_values.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/sdk/config_save_queue.hpp"
#include "cabbird/sdk/services/core.h"
#include "cabbird/sdk/services/platform.h"
#include "cabbird/sdk/services/plugin_state.h"
#include "cabbird/sdk/services/ui.h"
#include "cabbird/sdk/services/ui_resources.h"
#include "cabbird/sdk/services/unity.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {
using namespace cabbird::sdk;
using Json = nlohmann::json;
using Object = CabbirdIl2CppObjectV1;
using Class = CabbirdIl2CppClassV1;
using Method = CabbirdMethodInfoV1;
using Field = CabbirdFieldInfoV1;
using Runtime = il2cpp::Context;
using NativeRuntime = cabbird::plugins::native::Runtime;

struct Vector3 {
    float x{}, y{}, z{};
};

constexpr std::int32_t kChestKind = 1002;
constexpr std::int32_t kEggKind = 1001;
constexpr std::int32_t kChestObjectTypes[] = {11, 18, 30, 32, 33, 34, 35, 52};
constexpr std::int32_t kNodeBudget = 64;
constexpr std::size_t kMarkerBudget = 32;

bool OpenableChest(std::int32_t type) {
    switch (type) {
        case 30:
        case 32:
        case 33:
        case 34:
        case 35:
            return true;
        default:
            return false;
    }
}

#include "eggs_types.hpp"

bool EggInWorld(const Egg& egg) {
    return egg.id > 0 && egg.live && egg.objectId > 0 && egg.hasPosition;
}

enum class PickupPhase { Travel, Move, Result };

struct Bag {
    std::int64_t total{-1}, kinds{-1};
    bool operator==(const Bag&) const = default;
};

struct PickupState {
    std::vector<Egg> queue;
    std::uint32_t index{}, success{}, skipped{}, attempts{};
    PickupPhase phase{PickupPhase::Travel};
    std::uint64_t moveSequence{};
    double started{}, lastMove{}, interacted{}, nextPoll{};
    bool active{}, transferRequested{}, teleportRequested{}, arrivalPending{}, interactionRequested{};
    bool chests{};
    bool daily{}, all{};
    std::set<std::int32_t> dailyListedScenes;
    std::set<std::pair<std::int32_t, std::int32_t>> visitedObjects;
    double spawnStarted{-1}, openDeadline{}, holdNext{};
    std::uint32_t answerPolls{}, diagnosticStages{};
    bool cancellationRequested{};
    Bag bagBefore;
    bool replyReported{};
};

struct ManualMove {
    Vector3 position{};
    std::int32_t sceneId{};
    double started{};
    std::uint64_t requestSequence{};
    bool active{}, transferRequested{}, teleportRequested{};
    std::int32_t targetId{};
    bool nodeTransferRequested{};
};

// The name of a big map, by the number the game uses.
//
// The name is a message of the plugin, so the game running in English falls
// back to the English name of the map.
std::string MapName(const cabbird::sdk::Localizer& text, std::int32_t mapId) {
    switch (mapId) {
        case 100: return std::string(text.Text("map.sprout", "Sprout Valley"));
        case 101: return std::string(text.Text("map.flis", "Flis City"));
        case 200: return std::string(text.Text("map.halo", "Halo Village"));
        default: return "";
    }
}

// The kinds of marker the map holds.
//
// The game names every marker with a number, and the number is on the marker
// itself. The names below are the ones the player reads on the map.
struct Kind {
    // The key of the message that names the kind.
    const char* name;
    // The English name of the kind, used when the game runs in English.
    const char* label;
    // The number the game gives the kind.
    std::int32_t type;
};

const Kind kKinds[] = {
    {"challenge", "Exploration challenge", 22},
    {"explore", "Puzzle solve", 23},
    {"wumi", "Wild pet", 25},
    {"starlaw", "Star law", 90},
    {"starvein", "Star vein", 2},
    {"starbound", "Star bond", 11},
    {"build", "Bonus building", 9},
    {"elite", "Elite enemy", 26},
    {"elite2", "Enemy challenge", 28},
    {"photo", "Photo spot", 34},
    {"chest", "Chest", kChestKind},
    {"egg", "Kibo egg", kEggKind},
    {"specialpet", "Special kibo", 44},
    {"mythicalpet", "Mythical kibo", 96},
    {"kiboduel", "Kibo duel", 5},
    {"duelcenter", "Kibo duel centre", 40},
    {"npc", "NPC", 3},
    {"entrust", "Entrust", 19},
};

// The kinds the player asked for. They come first, in this order.
constexpr std::int32_t kWanted[] = {
    23,  // 奇波解密
    22,  // 探索挑战
    25,  // 乌咪
    90,  // 星律
    2,   // 星脉激活
    11,  // 星结奇波
    9,   // 建造增效设施
    26,  // 强敌挑战
    28,  // 强敌挑战
    34,  // 拍照点
    kChestKind, // 宝箱
    44,  // 特殊奇波
    96,  // 神话奇波
    5,   // 奇波对决
    40,  // 奇波对决中心
    3,   // NPC
    19,  // 委托
};


// ---------------------------------------------------------------------------
// Small helpers over the game's objects
// ---------------------------------------------------------------------------

inline bool Invoke(const Runtime& runtime, const Method* method, Object* object, void** args, Object*& result) {
    return runtime.Invoke(method, object, args, &result);
}

template <class T>
bool Value(const Runtime& runtime, const Method* method, Object* object, void** args, T& value) {
    Object* result{};
    if (!Invoke(runtime, method, object, args, result) || !result) return false;
    const auto* storage = runtime.Functions().il2cpp_object_unbox(result);
    if (!storage) return false;
    std::memcpy(&value, storage, sizeof(value));
    return true;
}

// A member method of an object, by its name and its parameters.
const Method* Member(const Runtime& runtime, Object* object, const char* name,
    std::initializer_list<const char*> parameters, std::string_view result = {}) {
    if (!object) return nullptr;
    const auto* method = runtime.FindMethodBySignature(
        const_cast<Class*>(runtime.Functions().il2cpp_object_get_class(object)), name, parameters);
    if (!method) return nullptr;
    if (!result.empty() && runtime.TypeName(runtime.Functions().il2cpp_method_get_return_type(method)) != result)
        return nullptr;
    std::uint32_t implementation{};
    return (runtime.Functions().il2cpp_method_get_flags(method, &implementation) & 0x10u) == 0 ? method : nullptr;
}

// A method of a class, by its name and its parameters.
const Method* Static(const Runtime& runtime, Class* klass, const char* name,
    std::initializer_list<const char*> parameters, std::string_view result = {}) {
    if (!klass) return nullptr;
    const auto* method = runtime.FindMethodBySignature(klass, name, parameters);
    if (!method) return nullptr;
    if (!result.empty() && runtime.TypeName(runtime.Functions().il2cpp_method_get_return_type(method)) != result)
        return nullptr;
    std::uint32_t implementation{};
    return (runtime.Functions().il2cpp_method_get_flags(method, &implementation) & 0x10u) ? method : nullptr;
}

// A value type's method: the receiver is the data behind the boxed object.
inline bool StructInvoke(const Runtime& runtime, const Method* method, Object* boxed, Object*& output) {
    auto* receiver = boxed ? runtime.Functions().il2cpp_object_unbox(boxed) : nullptr;
    return receiver && Invoke(runtime, method, reinterpret_cast<Object*>(receiver), nullptr, output);
}

template <class T>
bool StructValue(const Runtime& runtime, const Method* method, Object* boxed, T& output) {
    auto* receiver = boxed ? runtime.Functions().il2cpp_object_unbox(boxed) : nullptr;
    return receiver && Value(runtime, method, reinterpret_cast<Object*>(receiver), nullptr, output);
}

// A field of an object, read into a value.
bool ReadInt(const Runtime& runtime, Object* object, const char* name, std::int32_t& out) {
    if (!object) return false;
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (!field) return false;
    if (runtime.TypeName(runtime.Functions().il2cpp_field_get_type(field)) != "System.Int32") return false;
    if (runtime.Functions().il2cpp_field_get_flags(field) & 0x10u) return false;
    runtime.Functions().il2cpp_field_get_value(object, field, &out);
    return true;
}

bool ReadBool(const Runtime& runtime, Object* object, const char* name, bool& out) {
    if (!object) return false;
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (!field) return false;
    if (runtime.TypeName(runtime.Functions().il2cpp_field_get_type(field)) != "System.Boolean") return false;
    if (runtime.Functions().il2cpp_field_get_flags(field) & 0x10u) return false;
    runtime.Functions().il2cpp_field_get_value(object, field, &out);
    return true;
}

bool ReadVector(const Runtime& runtime, Object* object, const char* name, Vector3& out) {
    if (!object) return false;
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (!field) return false;
    if (runtime.TypeName(runtime.Functions().il2cpp_field_get_type(field)) != "UnityEngine.Vector3") return false;
    if (runtime.Functions().il2cpp_field_get_flags(field) & 0x10u) return false;
    runtime.Functions().il2cpp_field_get_value(object, field, &out);
    return true;
}

bool ReadText(const Runtime& runtime, Object* object, const char* name, std::string& out) {
    if (!object) return false;
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (!field) return false;
    if (runtime.TypeName(runtime.Functions().il2cpp_field_get_type(field)) != "System.String") return false;
    if (runtime.Functions().il2cpp_field_get_flags(field) & 0x10u) return false;
    Object* text{};
    runtime.Functions().il2cpp_field_get_value(object, field, &text);
    if (!text) return false;
    const auto value = runtime.ReadString(text, 256);
    if (!value) return false;
    out = *value;
    return true;
}



// A rooted handle, so the object survives while it is used.
class Root final {
public:
    Root(const Runtime& runtime, Object* object)
        : api_(runtime.Functions()), handle_(object ? api_.il2cpp_gchandle_new(object, false) : nullptr) {}
    ~Root() { if (handle_) api_.il2cpp_gchandle_free(handle_); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
    Object* get() const {
        if (!handle_) return nullptr;
        return api_.il2cpp_gchandle_get_target(handle_);
    }
private:
    const CabbirdIl2CppApiV1& api_;
    CabbirdIl2CppGCHandleV1 handle_{};
};

// Walk a dictionary whose key is an int, and hand every pair to the visitor.
template <class Fn>
bool ForEachIntDictionary(const Runtime& runtime, Object* dictionary, Fn&& visit) {
    if (!dictionary) return false;
    const auto* enumerator = Member(runtime, dictionary, "GetEnumerator", {});
    if (!enumerator) return false;
    Object* enumeratorObject{};
    if (!Invoke(runtime, enumerator, dictionary, nullptr, enumeratorObject) || !enumeratorObject) return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {});
    if (!moveNext || !current) return false;
    const auto& api = runtime.Functions();
    for (std::uint32_t guard = 0; guard < 200000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        auto* pairClass = const_cast<Class*>(api.il2cpp_object_get_class(pair));
        auto* keyField = pairClass ? runtime.FindField(pairClass, "key") : nullptr;
        auto* valueField = pairClass ? runtime.FindField(pairClass, "value") : nullptr;
        if (!keyField || !valueField) break;
        auto* unboxed = reinterpret_cast<Object*>(api.il2cpp_object_unbox(pair));
        (void)unboxed;
        std::int32_t key{};
        // The pair is a boxed value type, so its fields are read through the
        // box itself.
        api.il2cpp_field_get_value(pair, keyField, &key);
        Object* value{};
        api.il2cpp_field_get_value(pair, valueField, &value);
        if (!visit(key, value)) break;
    }
    return true;
}
// Walk a dictionary whose key is an int, and hand every pair to the visitor.

// ---------------------------------------------------------------------------
// The map's markers
// ---------------------------------------------------------------------------

// One marker on the map.
// A goal of the game: one thing the player can do in one area.
struct Marker {
    std::int32_t kind{};        // which list it came from
    std::int32_t mapId{};       // the map it stands on
    std::int32_t id{};
    std::int32_t objectType{};
    bool daily{};
    std::int32_t spawnerId{};
    std::int32_t expandId{};
    std::int32_t param{};
    std::int32_t sceneId{};
    std::int32_t worldMapId{};
    std::int32_t type{};
    Vector3 position{};
    bool hasPosition{};
    // The place of the marker on the screen, as the map draws it. The map
    // puts its markers in a canvas, so the icon itself knows where it is.
    float screenX{}, screenY{};
    bool unlocked{};
    bool shown{};
    std::string name;
    std::string desc;
    // The name of the map the marker stands in, as the game writes it.
    std::string areaName;
    // The area of the map the marker stands in.
    std::string area;
    // The class of the node in the game.
    std::string nodeClass;
    // The number the game uses for the area the marker stands in.
    std::int32_t markId{};
    // The area the marker stands in, as the game counts it.
    std::int32_t cityId{};
    // The number the server knows the marker by.
    std::int32_t entityId{};
    // The number of the place the marker stands in, as the game names it.
    std::int32_t spawnMapId{};
    std::int32_t bossType{};
    std::int32_t mapNodeId{};
    bool hideNode{};
    // The picture of the icon, which the game changes for a finished goal.
    std::string sprite;
    // Whether the goal is done, as the game counts it.
    bool complete{};
    bool hasProgress{};
    std::string icon;
};
// for it.

// The fields of one marker.
//
// The frame is plain data, so the guard around it may not build anything
// that needs unwinding.
struct NodeFrame {
    const Runtime* runtime;
    Object* node;
    Marker* marker;
};
std::string ReadSprite(const Runtime& runtime, Object* node) {
    const auto& api = runtime.Functions();
    auto* imageField = runtime.FindField(api.il2cpp_object_get_class(node), "imgNode");
    Object* image{};
    if (!imageField) return {};
    api.il2cpp_field_get_value(node, imageField, &image);
    if (!image) return {};
    // The sprite of the image.
    const auto* getSprite = runtime.FindMethodBySignature(api.il2cpp_object_get_class(image),
        "get_sprite", {});
    Object* sprite{};
    if (!getSprite || !Invoke(runtime, getSprite, image, nullptr, sprite) || !sprite) return {};
    // The name of the sprite.
    const auto* getName = runtime.FindMethodBySignature(api.il2cpp_object_get_class(sprite),
        "get_name", {});
    Object* name{};
    if (!getName || !Invoke(runtime, getName, sprite, nullptr, name) || !name) return {};
    const auto value = runtime.ReadString(name, 256);
    return value ? *value : std::string{};
}
// Whether the game shows the marker as done.
//
// The map keeps a picture for the goals that are finished, and it is shown
// when the goal is done. That is the truth about the goal.
bool ReadDone(const Runtime& runtime, Object* node) {
    const auto& api = runtime.Functions();
    auto* doneField = runtime.FindField(api.il2cpp_object_get_class(node), "isDoneGo");
    Object* done{};
    if (!doneField) return false;
    api.il2cpp_field_get_value(node, doneField, &done);
    if (!done) return false;
    // Whether the picture is shown.
    const auto* isActive = runtime.FindMethodBySignature(api.il2cpp_object_get_class(done),
        "get_activeSelf", {});
    bool active{};
    if (!isActive || !Value(runtime, isActive, done, nullptr, active)) return false;
    return active;
}
void ReadNodeFields(void* raw) {
    const auto& frame = *static_cast<const NodeFrame*>(raw);
    const auto& runtime = *frame.runtime;
    auto& marker = *frame.marker;
    Object* node = frame.node;
    ReadInt(runtime, node, "id", marker.id);
    ReadInt(runtime, node, "param", marker.param);
    ReadInt(runtime, node, "sceneId", marker.sceneId);
    ReadInt(runtime, node, "worldMapId", marker.worldMapId);
    ReadInt(runtime, node, "filterMarkId", marker.markId);
    ReadInt(runtime, node, "m_worldMapId", marker.spawnMapId);
    ReadInt(runtime, node, "_mapNodeID", marker.mapNodeId);
    {
        const auto& api = runtime.Functions();
        marker.nodeClass = runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(node)));
    }
    ReadInt(runtime, node, "cityId", marker.cityId);
    ReadInt(runtime, node, "entityId", marker.entityId);
    ReadInt(runtime, node, "bossType", marker.bossType);
    ReadInt(runtime, node, "_mapNodeID", marker.mapNodeId);
    ReadBool(runtime, node, "hideNode", marker.hideNode);
    marker.sprite = ReadSprite(runtime, node);
    // The game knows which goals are finished.
    if (ReadDone(runtime, node)) {
        marker.complete = true;
        marker.hasProgress = true;
    }
    bool conditionDone{};
    if (ReadBool(runtime, node, "isCompletedCondition", conditionDone)) {
        marker.complete = marker.complete || conditionDone;
        marker.hasProgress = true;
    }
    ReadInt(runtime, node, "type", marker.type);
    ReadBool(runtime, node, "isUnlock", marker.unlocked);
    ReadBool(runtime, node, "isShow", marker.shown);
    ReadText(runtime, node, "name", marker.name);
    ReadText(runtime, node, "desc", marker.desc);
    ReadText(runtime, node, "mapAreaName", marker.areaName);
    ReadText(runtime, node, "iconPath", marker.icon);
    if (ReadVector(runtime, node, "configPos", marker.position)) marker.hasPosition = true;
}

// One node, under the guard that keeps a fault in the game's memory from
// taking the game down. A node that faults is left out.
bool ReadNodeGuarded(const Runtime& runtime, Object* node, Marker& marker) noexcept {
    NodeFrame frame{&runtime, node, &marker};
    __try {
        ReadNodeFields(&frame);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The kinds the player can switch on and off.
struct KindState {
    bool enabled{true};
    std::uint32_t count{};
};

struct Settings {
    // Which kinds are shown.
    std::map<std::int32_t, int> enabled;
    std::uint32_t page{};
    // Whether only the map the player is in is listed.
    bool currentMapOnly{false};
    // Whether the goals that are finished are left out.
    bool hideDone{true};
    bool valid() const { return page <= 1000000; }
    Json to_json() const {
        Json kinds = Json::object();
        for (const auto& [id, on] : enabled) kinds[std::to_string(id)] = on;
        return {{"kinds", std::move(kinds)}, {"page", page}, {"currentMapOnly", currentMapOnly}, {"hideDone", hideDone}};
    }
    static Settings from_json(const Json& j) {
        Settings s;
        s.page = j.value("page", 0u);
        s.currentMapOnly = j.value("currentMapOnly", false);
        s.hideDone = j.value("hideDone", true);
        if (const auto found = j.find("kinds"); found != j.end() && found->is_object())
            for (const auto& entry : found->items())
                if (entry.value().is_number_integer())
                    s.enabled[std::stoi(entry.key())] = entry.value().get<int>();
        return s;
    }
};

constexpr auto kConfig = "settings";
constexpr auto kSchema = R"({"type":"object","required":["kinds"],"additionalProperties":false,"properties":{"kinds":{"type":"object"},"page":{"type":"integer","minimum":0,"maximum":1000000},"currentMapOnly":{"type":"boolean"},"hideDone":{"type":"boolean"}}})";

bool Visible(const Settings& settings, std::int32_t scene, std::int32_t kind,
    bool complete, std::int32_t currentScene) {
    const auto enabled = settings.enabled.find(kind);
    return (!settings.currentMapOnly || !currentScene || scene == currentScene) &&
        (!settings.hideDone || !complete) &&
        (enabled == settings.enabled.end() || enabled->second != 0);
}

enum class Phase { Stopped, Binding, Scanning, Ready, Unavailable };
enum class Command { None, Scan, Walk };

// The result of one step of the work.
enum class Walk { InProgress, Retry, Complete, Fatal };
enum class ScanStage { Nodes, MapDetails, Progress, Playables, Eggs, Chests, Completion, Publish };

// ---------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------

struct TracedTarget {
    std::string name;
    double position[3]{};
    std::int32_t nodeType{};
    std::int32_t worldMapId{};
    std::int32_t sceneId{};
    bool hasPosition{};
    // Where the target came from, so the list can show it.
    const char* source{};
};

struct Model {
    Phase phase{Phase::Stopped};
    std::string failure;
    std::vector<Marker> markers;
    std::map<std::int32_t, KindState> kinds;
    // The targets the player traces in the game.
    std::vector<TracedTarget> traced;
    std::uint32_t total{};
    std::vector<Egg> eggs;
    std::map<std::int32_t, std::string> mapNames;
    std::int32_t worldId{};
    bool picking{};
    bool pickingChests{};
    std::uint32_t dailyPlaces{}, dailyLive{}, dailyCandidates{};
    std::uint32_t openableChestCount{};
    std::uint32_t pickIndex{}, pickCount{}, pickSuccess{};
};

std::string MapName(const Localizer& text, const std::map<std::int32_t, std::string>& names,
    std::int32_t scene) {
    const auto found = names.find(scene);
    if (found != names.end()) return found->second;
    auto name = MapName(text, scene);
    return name.empty() ? std::to_string(scene) : name;
}

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    const CabbirdCoreServiceV1* core{};
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdConfigServiceV1* config{};
    const CabbirdIl2CppServiceV2* il2cpp{};
    const CabbirdUnityPlayerServiceV1* player{};
    const CabbirdUnityPlayerTeleportServiceV1* teleport{};
    const CabbirdSchedulerServiceV1* scheduler{};
    std::filesystem::path dumpPath;
    std::mutex dumpMutex;
    std::string pendingDump;
    bool dumpScheduled{};
    Localizer text;
    ConfigSaveQueue saves;
    Settings settings;
    std::mutex settingsMutex;
    Phase phase_{Phase::Stopped};
    std::string detail_;
    std::atomic<std::int32_t> command{static_cast<std::int32_t>(Command::None)};
    std::atomic_bool publishRequested{false};
    std::atomic_bool manualRequested{false};
    std::atomic<std::int32_t> manualTarget{0};
    std::atomic<std::int32_t> manualScene{0};
    std::atomic<std::int32_t> eggPickRequested{0};
    std::atomic<std::int32_t> chestPickRequested{0};
    std::atomic<std::int32_t> chestPickMap{0};
    std::atomic<std::int32_t> dailyPickRequested{0};
    std::atomic<std::int32_t> eggTeleportRequested{0};
    std::atomic<bool> eggStopRequested{false};
    PickupState pickup;
    cabbird::plugins::native::ReplyInbox pickupReply;
    std::int32_t pickupReplyObjectId{};
    cabbird::plugins::native::Cache nativeCache;
    ManualMove manualMove;
    double elapsed{};
    double scanRetryAt{};
    double bagNextPoll{};
    double bagSampleAt{-1};
    Bag bagLast;
    // The place of the marker the player wants to be moved to.
    std::atomic<std::array<double, 3>> manualPosition{{0.0, 0.0, 0.0}};
    std::atomic<std::shared_ptr<const Model>> model{std::make_shared<Model>()};
    std::vector<Marker> markers_;
    std::vector<Egg> eggs_;
    std::vector<Egg> dailyChests_;
    EggScanState eggScan_;
    // The progress of every goal of the game: how many of its parts are
    // done and whether it is finished.
    std::map<std::int32_t, std::pair<std::int32_t, bool>> progress_;
    // The node of every goal, by the number of the goal.
    std::map<std::int32_t, std::int32_t> goalNode_;
    // Whether a node is finished, by the number of the node.
    std::map<std::int32_t, bool> nodeDone_;
    // The pet of every goal.
    std::map<std::int32_t, std::int32_t> goalPet_;
    // The table of the goals is read once, because it never changes.
    bool goalsRead_{};
    std::vector<std::int32_t> scanMapIds_;
    std::vector<std::int32_t> scanBucketIds_;
    std::map<std::int32_t, std::string> mapNames_;
    std::size_t scanMapIndex_{};
    std::size_t scanKindIndex_{};
    std::int32_t scanNodeIndex_{};
    std::int32_t scanDetailIndex_{};
    std::size_t scanCompleteIndex_{};
    std::int32_t scanWorldId_{};
    ScanStage scanStage_{ScanStage::Nodes};
    std::set<std::tuple<std::int32_t, std::int32_t, std::int32_t>> scanSeenNodes_;
    bool scanBigMap_{};
    bool scanInitialized_{};
    // The live page of the big map, when a node of the map knows it.
    CabbirdIl2CppGCHandleV1 pageBigMap_{};
    // The last state of the panel of the game, as it was told in the log.
    std::string panelState_;
    // The state of every kind of the map: whether it is shown and how many
    // of its markers there are.
    std::map<std::int32_t, KindState> kinds_;
    // The targets the player traces in the game.
    std::vector<TracedTarget> traced_;
    // Whether the traced targets are read again.
    std::atomic<bool> tracedRequested{false};
    std::int32_t worldId_{};
    std::uint32_t mapId_{};
    Json probeJson = Json::object();
    // The lists whose system was not ready.
    std::vector<const char*> broken_;
    // The area every marker stands in, by the number the game uses.
    std::map<std::int32_t, std::int32_t> markerArea_;
    // Where the scan was when it faulted. A plain buffer, because the guard
    // around the scan may not build anything that needs unwinding.
    char step_[64]{};
    bool faulted_{};
    // How many frames until the map is read again. The map moves while the
    // player pans it, so the places of the markers are read again and again.
    int rescanIn_{};
    CabbirdGenerationHandleV1 window{};
};

void ResetScan(Context& c) {
    c.scanInitialized_ = false;
    c.scanMapIds_.clear();
    c.scanBucketIds_.clear();
    c.scanMapIndex_ = c.scanKindIndex_ = c.scanCompleteIndex_ = 0;
    c.scanNodeIndex_ = c.scanDetailIndex_ = c.scanWorldId_ = 0;
    c.scanBigMap_ = false;
    c.scanStage_ = ScanStage::Nodes;
    c.scanSeenNodes_.clear();
}

void WrappedText(Context& c, std::string_view text) {
    if (c.ui->struct_size >= offsetof(CabbirdUiServiceV1, text_wrapped) + sizeof(c.ui->text_wrapped) &&
        c.ui->text_wrapped)
        c.ui->text_wrapped(c.ui->user, StringView(text));
    else c.ui->text(c.ui->user, StringView(text));
}

Object* BigMapPage(const Runtime& runtime, const Context& c) {
    return c.pageBigMap_ ? runtime.Functions().il2cpp_gchandle_get_target(c.pageBigMap_) : nullptr;
}
void SetBigMapPage(const Runtime& runtime, Context& c, Object* page) {
    if (BigMapPage(runtime, c) == page) return;
    const auto next = page ? runtime.Functions().il2cpp_gchandle_new(page, false) : nullptr;
    if (page && !next) throw std::runtime_error("Big map page GC root is unavailable");
    if (c.pageBigMap_) runtime.Functions().il2cpp_gchandle_free(c.pageBigMap_);
    c.pageBigMap_ = next;
}

bool Succeeded(const CabbirdStatusV1& status) {
    return status.code == CABBIRD_STATUS_V1_OK;
}

CabbirdStatusV1 Ok() { return {CABBIRD_STATUS_V1_OK, 0, {nullptr, 0}}; }
CabbirdStatusV1 Status(std::uint32_t code) { return {code, 0, {nullptr, 0}}; }

// ---------------------------------------------------------------------------
// Reading the map
// ---------------------------------------------------------------------------

// The map manager of the game. It holds the lists of the markers.
Object* MapManager(const Runtime& runtime, Context&) {
    const auto* worldClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    const auto* getMapMgr = worldClass
        ? runtime.FindMethodBySignature(const_cast<Class*>(worldClass), "get_MapMgr", {}) : nullptr;
    Object* manager{};
    if (getMapMgr && Invoke(runtime, getMapMgr, nullptr, nullptr, manager) && manager) return manager;
    // The old name of the manager.
    auto* managerClass = runtime.FindClassAnyImage("Azur.Gameplay.MapManager", "MapManager");
    const auto* getInstance = managerClass
        ? runtime.FindMethodBySignature(const_cast<Class*>(managerClass), "get_Instance", {}) : nullptr;
    if (getInstance && Invoke(runtime, getInstance, nullptr, nullptr, manager) && manager) return manager;
    return nullptr;
}

// Read one list of markers.
// Read the whole node set of the map.
//
// The manager holds the nodes of the map in one dictionary, and the key of a
// node is the kind of node it is. That is the same division the map itself
// shows, so the kinds here are the kinds the player sees.
bool ReadNodes(const Runtime& runtime, Context& c, Object* manager,
    std::int32_t mapId, bool isBigMap, std::int32_t kind) {
    auto* managerClass = const_cast<Class*>(runtime.Functions().il2cpp_object_get_class(manager));
    const auto* getDic = managerClass
        ? runtime.FindMethodBySignature(managerClass, "GetMapNodeDic", {"System.Int32", "System.Boolean"}) : nullptr;
    if (!getDic) {
        c.detail_ = "the map nodes are unavailable";
        return true;
    }
    const auto modeKey = std::to_string(mapId) + (isBigMap ? ":big-map" : ":scene-map");
    auto id = mapId;
    void* args[]{&id, &isBigMap};
    Object* dictionary{};
    if (!Invoke(runtime, getDic, manager, args, dictionary) || !dictionary) return true;
    Root dictionaryRoot(runtime, dictionary);
    const auto* getItem = Member(runtime, dictionaryRoot.get(), "get_Item",
        {"Azur.Gameplay.MapManager.mapSievingType"},
        "System.Collections.Generic.List<Lens.Gameplay.UI.MapNodeBase>");
    const auto* getItemInt = getItem ? nullptr : Member(runtime, dictionaryRoot.get(), "get_Item",
        {"System.Int32"}, "System.Collections.Generic.List<Lens.Gameplay.UI.MapNodeBase>");
    const auto* indexer = getItem ? getItem : getItemInt;
    std::snprintf(c.step_, sizeof(c.step_), "indexer:%s", indexer ? (getItem ? "enum" : "int") : "none");
    Json sample = Json::array();
    std::uint32_t taken = 0;
    bool finished = true;
    if (indexer) {
        const auto readSelectedKind = [&] {
            std::snprintf(c.step_, sizeof(c.step_), "kind %d", kind);
            void* keyArgs[]{&kind};
            Object* list{};
            if (!Invoke(runtime, indexer, dictionaryRoot.get(), keyArgs, list) || !list) return;
            std::snprintf(c.step_, sizeof(c.step_), "count %d", kind);
            Root listRoot(runtime, list);
            const auto* countMethod = Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32");
            std::int32_t count{};
            if (!countMethod || !Value(runtime, countMethod, listRoot.get(), nullptr, count) || count <= 0)
                return;
            const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
                "Lens.Gameplay.UI.MapNodeBase");
            if (!item) return;
            auto index = c.scanNodeIndex_;
            for (std::int32_t budget = kNodeBudget; index < count && budget > 0; ++index, --budget) {
                std::snprintf(c.step_, sizeof(c.step_), "node %d", kind);
                Object* node{};
                void* indexArgs[]{&index};
                // The node is an object, so the call itself hands it over.
                // A value would have to be unpacked, and an object must
                // not be.
                if (!Invoke(runtime, item, listRoot.get(), indexArgs, node) || !node) continue;
                std::snprintf(c.step_, sizeof(c.step_), "fields %d", kind);
                Marker marker;
                marker.kind = kind;
                marker.mapId = mapId;
                // One node, under the guard. A node that faults is left
                // out, and the rest of the list is still read.
                if (!ReadNodeGuarded(runtime, node, marker)) continue;
                // Some nodes of the map know the live page of the big
                // map, and the page holds the panel of the explorations.
                if (!c.pageBigMap_) {
                    const auto& api = runtime.Functions();
                    for (const auto* fieldName : {"_pageBigMap", "m_pageBigMap",
                             "pageBigMap", "page"}) {
                        auto* field = runtime.FindField(api.il2cpp_object_get_class(node),
                            fieldName);
                        if (!field) continue;
                        Object* held{};
                        api.il2cpp_field_get_value(node, field, &held);
                        if (!held) continue;
                        const auto name = runtime.TypeName(api.il2cpp_class_get_type(
                            api.il2cpp_object_get_class(held)));
                        if (name == "Lens.Gameplay.UI.PageBigMap") {
                            SetBigMapPage(runtime, c, held);
                            break;
                        }
                    }
                }
                // The marker is grouped by the kind the node names.
                marker.kind = marker.type;
                if (!c.scanSeenNodes_.emplace(marker.kind, marker.mapId, marker.id).second) continue;
                if (sample.size() < 6)
                    sample.push_back({{"name", marker.name}, {"icon", marker.icon},
                        {"desc", marker.desc}, {"area", marker.area}, {"markId", marker.markId}, {"nodeClass", marker.nodeClass}, {"wmId", marker.spawnMapId}, {"cityId", marker.cityId}, {"entityId", marker.entityId}, {"bossType", marker.bossType}, {"mapNodeId", marker.mapNodeId}, {"hideNode", marker.hideNode}, {"sprite", marker.sprite}, {"mapArea", marker.areaName}, {"complete", marker.complete}, {"hasProgress", marker.hasProgress},
                        {"id", marker.id}, {"param", marker.param}, {"type", marker.type},
                        {"unlocked", marker.unlocked}});
                // The fields of one node of every kind, so the number the
                // goal carries can be found in them.
                if (c.probeJson.find("fields") == c.probeJson.end()) {
                    Json fields = Json::object();
                    const auto& api = runtime.Functions();
                    const auto read = [&](const char* fieldName) {
                        auto* field = runtime.FindField(
                            api.il2cpp_object_get_class(node), fieldName);
                        std::int32_t value{};
                        if (field) api.il2cpp_field_get_value(node, field, &value);
                        return value;
                    };
                    fields["filterMarkId"] = read("filterMarkId");
                    fields["bossPosId"] = read("bossPosId");
                    fields["birthPosId"] = read("birthPosId");
                    fields["locationIndex"] = read("locationIndex");
                    fields["id"] = marker.id;
                    fields["param"] = marker.param;
                    fields["worldMapId"] = marker.worldMapId;
                    fields["sceneId"] = marker.sceneId;
                    fields["type"] = marker.type;
                    fields["name"] = marker.name;
                    c.probeJson["fields"] = std::move(fields);
                }
                c.markers_.push_back(std::move(marker));
                ++taken;
            }
            finished = index >= count;
            c.scanNodeIndex_ = finished ? 0 : index;
        };
        readSelectedKind();
    }

    auto& nodes = c.probeJson["nodes"];
    if (!nodes.is_object()) nodes = Json::object();
    if (!nodes.contains(modeKey) || !nodes[modeKey].is_object()) nodes[modeKey] = Json::object();
    auto& row = nodes[modeKey][std::to_string(kind)];
    if (!row.is_object()) row = {{"count", 0u}, {"sample", Json::array()}};
    row["count"] = row.value("count", 0u) + taken;
    for (auto& entry : sample)
        if (row["sample"].size() < 6) row["sample"].push_back(std::move(entry));
    auto& nodeCounts = c.probeJson["nodeCountsByMode"];
    if (!nodeCounts.is_object()) nodeCounts = Json::object();
    const auto previousCount = nodeCounts.value(modeKey, 0u);
    nodeCounts[modeKey] = previousCount + taken;
    return finished;
}

void FinalizeNodeDiagnostics(Context& c) {
    Json byType = Json::object();
    // The icons the game uses for each kind.
    std::map<std::int32_t, std::map<std::string, std::uint32_t>> iconCount;
    std::map<std::string, Json> countsByArea;
    // And by the area they stand in: the panel of the game counts them per
    // area, so the areas tell the kinds apart.
    Json byScene = Json::object();
    for (const auto& marker : c.markers_) {
        const auto key = std::to_string(marker.type);
        if (!byType.contains(key)) byType[key] = {{"count", 0}, {"sample", Json::array()}, {"kinds", Json::array()}};
        auto& row = byType[key];
        row["count"] = row["count"].get<std::uint32_t>() + 1;
        if (row["sample"].size() < 5)
            row["sample"].push_back({{"name", marker.name}, {"icon", marker.icon},
                {"area", marker.area}, {"markId", marker.markId}, {"nodeClass", marker.nodeClass}, {"wmId", marker.spawnMapId}, {"cityId", marker.cityId}, {"entityId", marker.entityId}, {"bossType", marker.bossType}, {"mapNodeId", marker.mapNodeId}, {"hideNode", marker.hideNode}, {"sprite", marker.sprite}, {"mapArea", marker.areaName}, {"complete", marker.complete}, {"hasProgress", marker.hasProgress}, {"id", marker.id}, {"kind", marker.kind}});
        if (row["kinds"].size() < 6) row["kinds"].push_back(marker.kind);
        ++iconCount[marker.kind][marker.icon];
        const auto sceneKey = std::to_string(marker.mapId) + ":" + std::to_string(marker.worldMapId);
        if (!byScene.contains(sceneKey)) byScene[sceneKey] = Json::object();
        const auto typeKey = std::to_string(marker.type);
        byScene[sceneKey][typeKey] = byScene[sceneKey].contains(typeKey)
            ? byScene[sceneKey][typeKey].get<std::uint32_t>() + 1 : 1;
        // The node of the star vein carries the name of the area.
        if (marker.type == 2 && !marker.name.empty()) byScene[sceneKey]["area"] = marker.name;
    }
    // The count of every kind in every area, the way the game counts it.
    for (const auto& marker : c.markers_) {
        const auto key = marker.area + "|" + std::to_string(marker.kind);
        if (!countsByArea.contains(key)) countsByArea[key] = {{"total", 0}, {"done", 0}};
        auto& entry = countsByArea[key];
        entry["total"] = entry["total"].get<std::uint32_t>() + 1;
        if (marker.complete) entry["done"] = entry["done"].get<std::uint32_t>() + 1;
    }
    c.probeJson["byType"] = std::move(byType);
    // The icons of every kind.
    {
        Json rows = Json::object();
        for (const auto& [kind, list] : iconCount) {
            Json entry = Json::object();
            for (const auto& [icon, number] : list) entry[icon] = number;
            rows[std::to_string(kind)] = std::move(entry);
        }
        c.probeJson["icons"] = std::move(rows);
    }
    c.probeJson["byScene"] = std::move(byScene);
    // The counts of every kind in every area.
    {
        Json areas = Json::object();
        for (const auto& [key, entry] : countsByArea) areas[key] = entry;
        c.probeJson["countsByArea"] = std::move(areas);
    }
}

// The same, under the guard that keeps a fault in the game's memory from
// taking the game down.
bool ReadNodesGuarded(const Runtime& runtime, Context& c, Object* manager,
    std::int32_t mapId, bool isBigMap, std::int32_t kind) noexcept {
    __try {
        return ReadNodes(runtime, c, manager, mapId, isBigMap, kind);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        c.faulted_ = true;
        return true;
    }
}

// Walk a dictionary whose key is an object, and hand every value to the
// visitor. The value is the object itself.
template <class Fn>
bool ForEachObjectValue(const Runtime& runtime, Object* dictionary, Fn&& visit) {
    if (!dictionary) return false;
    const auto* enumerator = Member(runtime, dictionary, "GetEnumerator", {});
    if (!enumerator) return false;
    Object* enumeratorObject{};
    if (!Invoke(runtime, enumerator, dictionary, nullptr, enumeratorObject) || !enumeratorObject) return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {});
    if (!moveNext || !current) return false;
    const auto& api = runtime.Functions();
    for (std::uint32_t guard = 0; guard < 200000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        auto* pairClass = const_cast<Class*>(api.il2cpp_object_get_class(pair));
        auto* valueField = pairClass ? runtime.FindField(pairClass, "value") : nullptr;
        if (!valueField) break;
        // The pair is a boxed value type, so its fields are read through the
        // box itself.
        Object* value{};
        api.il2cpp_field_get_value(pair, valueField, &value);
        if (!visit(value)) break;
    }
    return true;
}

// Enumerate one of the game's tables and hand every row to the visitor.
template <class Fn>
bool WalkTable(const Runtime& runtime, Context& c, const char* tableName, const char* rowType,
    Fn&& visit) {
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", tableName);
    if (!klass) return false;
    const auto& api = runtime.Functions();
    const std::string type = std::string("Azur.Gameplay.Table.") + tableName;
    // The game's own instance, when it has already loaded the table.
    Object* table{};
    {
        auto* field = runtime.FindField(klass, "s_Instance");
        if (field && runtime.TypeName(api.il2cpp_field_get_type(field)) == type)
            api.il2cpp_field_static_get_value(field, &table);
    }
    if (!table) {
        const auto* get = runtime.FindMethodBySignature(klass, "GetInstance", {"System.Boolean"});
        if (!get) return false;
        bool force{};
        void* args[]{&force};
        if (!Invoke(runtime, get, nullptr, args, table) || !table) return false;
    }
    Root tableRoot(runtime, table);
    Object* enumeratorObject{};
    if (!Invoke(runtime, Member(runtime, tableRoot.get(), "GetEnumerator", {}), tableRoot.get(), nullptr,
            enumeratorObject) || !enumeratorObject) return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {},
        std::string("System.Collections.Generic.KeyValuePair<System.Int32,") + rowType + '>');
    if (!moveNext || !current) return false;
    std::uint32_t rows = 0;
    for (std::uint32_t guard = 0; guard < 100000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        // The value lives on the key-value pair itself.
        Root pairRoot(runtime, pair);
        const auto* value = Member(runtime, pairRoot.get(), "get_Value", {}, rowType);
        if (!value) break;
        Object* row{};
        if (!StructInvoke(runtime, value, pairRoot.get(), row) || !row) break;
        ++rows;
        if (!visit(row)) break;
    }
    return rows > 0;
}

// The exploration table of the game.
//
// Every exploration goal of the game is a row of this table. The row knows
// which area it stands in and which kind of goal it is.
// The panel of the game, which knows what is finished.
void ReadPanel(const Runtime& runtime, Context& c);
void ReadPanelData(const Runtime& runtime, Context& c, Object* data);

// Count one more under a name.
void Count(Json& object, const std::string& key) {
    auto& entry = object[key];
    if (!entry.is_number()) entry = 0;
    entry = entry.get<std::uint32_t>() + 1;
}

// Walk a dictionary whose key is a number and whose value is an object.
template <class Fn>
bool ForEachIntObjectDictionary(const Runtime& runtime, Object* dictionary, Fn&& visit) {
    if (!dictionary) return false;
    const auto* enumerator = Member(runtime, dictionary, "GetEnumerator", {});
    if (!enumerator) return false;
    Object* enumeratorObject{};
    if (!Invoke(runtime, enumerator, dictionary, nullptr, enumeratorObject) || !enumeratorObject)
        return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {});
    if (!moveNext || !current) return false;
    const auto& api = runtime.Functions();
    for (std::uint32_t guard = 0; guard < 100000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        auto* pairClass = const_cast<Class*>(api.il2cpp_object_get_class(pair));
        auto* keyField = pairClass ? runtime.FindField(pairClass, "key") : nullptr;
        auto* valueField = pairClass ? runtime.FindField(pairClass, "value") : nullptr;
        if (!keyField || !valueField) break;
        // The pair is a boxed value type, so its fields are read through the
        // box itself.
        std::int32_t key{};
        Object* value{};
        api.il2cpp_field_get_value(pair, keyField, &key);
        api.il2cpp_field_get_value(pair, valueField, &value);
        if (!visit(key, value)) break;
    }
    return true;
}

// The name of a kind of goal of the game.
//
// The kinds of the goals are the ones the game shows at the top of its panel.
// The goals of the game, from its own table.
void ReadExploreTable(const Runtime& runtime, Context& c);
// The targets the player traces in the game.
void ReadTracedTargets(const Runtime& runtime, Context& c);

// The progress of the account.
//
// The game receives the progress of the explorations from the server and
// keeps it in its own store. Every entry is one goal of the game, with the
// number of its parts that are done and whether it is finished.
void ReadProgress(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    // The store manager keeps the game's stores by type.
    auto* managerClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "StoreManager");
    if (!managerClass) return;
    Object* manager{};
    for (const auto* name : {"get_Instance", "get_instance"}) {
        const auto* getInstance = runtime.FindMethodBySignature(managerClass, name, {});
        if (getInstance && Invoke(runtime, getInstance, nullptr, nullptr, manager) && manager) break;
    }
    if (!manager) {
        for (const auto* fieldName : {"m_instance", "s_Instance", "Instance"}) {
            auto* field = runtime.FindField(managerClass, fieldName);
            if (!field) continue;
            api.il2cpp_field_static_get_value(field, &manager);
            if (manager) break;
        }
    }
    if (!manager) return;
    // The store of the explorations.
    Object* store{};
    {
        auto* dictField = runtime.FindField(api.il2cpp_object_get_class(manager), "m_typeDict");
        Object* dictionary{};
        if (dictField) api.il2cpp_field_get_value(manager, dictField, &dictionary);
        if (dictionary) {
            ForEachObjectValue(runtime, dictionary, [&](Object* value) -> bool {
                if (!value) return true;
                const auto name = runtime.TypeName(api.il2cpp_class_get_type(
                    api.il2cpp_object_get_class(value)));
                if (name == "Lens.Gameplay.UI.worldExplore.WorldExploreStore") {
                    store = value;
                    return false;
                }
                return true;
            });
        }
    }
    if (!store) {
        c.probeJson["exploreStore"] = "not found";
        return;
    }
    c.probeJson["exploreStore"] = "found";
    // The goals of the account, with the number of parts that are done.
    auto* infoField = runtime.FindField(api.il2cpp_object_get_class(store), "m_missionInfo");
    Object* info{};
    if (infoField) api.il2cpp_field_get_value(store, infoField, &info);
    c.probeJson["missionDict"] = info != nullptr;
    if (info) {
        std::uint32_t count = 0;
        ForEachIntObjectDictionary(runtime, info, [&](std::int32_t key, Object* value) -> bool {
            ++count;
            std::int32_t num{};
            bool complete{};
            if (value) {
                ReadInt(runtime, value, "explorationId", num);
                std::int32_t done{};
                ReadInt(runtime, value, "num", done);
                ReadBool(runtime, value, "complete", complete);
                c.progress_[key] = {done, complete};
            }
            return true;
        });
        c.probeJson["missionCount"] = count;
    }
    // The goals of the game, from its own table.
    ReadExploreTable(runtime, c);
    // The panel of the game, which knows every goal and its state.
    ReadPanel(runtime, c);
    // The targets the player traces in the game.
    ReadTracedTargets(runtime, c);
}

// The goals of the game, from its own table.
//
// The table holds a goal for every thing the player can do in every area.
// The progress of the account says how far the player has come with each of
// them.
void ReadExploreTable(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    auto* tableClass = runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDExploreTable");
    if (!tableClass) return;
    Object* table{};
    {
        auto* field = runtime.FindField(tableClass, "s_Instance");
        if (field) api.il2cpp_field_static_get_value(field, &table);
    }
    if (!table) {
        const auto* get = runtime.FindMethodBySignature(tableClass, "GetInstance", {"System.Boolean"});
        bool force{};
        void* args[]{&force};
        if (get) Invoke(runtime, get, nullptr, args, table);
    }
    if (!table) return;
    auto* mapDataField = runtime.FindField(api.il2cpp_object_get_class(table), "mapData");
    Object* mapData{};
    if (mapDataField) api.il2cpp_field_get_value(table, mapDataField, &mapData);
    if (!mapData) return;
    const auto read = [&](Object* row, const char* getter) {
        auto* method = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row), getter, {});
        std::int32_t value{};
        if (!method) return value;
        StructValue(runtime, method, row, value);
        return value;
    };
    // Every area and every kind of goal in it.
    std::map<std::int32_t, std::map<std::int32_t, std::array<std::uint32_t, 5>>> perArea;
    Json sample = Json::array();
    ForEachIntObjectDictionary(runtime, mapData, [&](std::int32_t, Object* list) -> bool {
        if (!list) return true;
        Root listRoot(runtime, list);
        const auto* countMethod = Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32");
        std::int32_t count{};
        if (!countMethod || !Value(runtime, countMethod, listRoot.get(), nullptr, count)) return true;
        const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
            "Azur.Gameplay.Table.TDExplore");
        if (!item) return true;
        for (std::int32_t index = 0; index < count; ++index) {
            Object* row{};
            void* rowArgs[]{&index};
            if (!Invoke(runtime, item, listRoot.get(), rowArgs, row) || !row) continue;
            const auto id = read(row, "get_id");
            const auto area = read(row, "get_areaid");
            const auto type = read(row, "get_exploreType");
            // The pictures of the goal. They are the pictures the map shows
            // for this kind of goal.
            std::string icon;
            {
                auto* method = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row),
                    "get_exploreIcon", {});
                Object* array{};
                if (method && Invoke(runtime, method, row, nullptr, array) && array) {
                    const auto length = api.il2cpp_array_length(array);
                    if (length) {
                        const auto header = api.il2cpp_array_object_header_size();
                        auto* base = reinterpret_cast<Object**>(
                            reinterpret_cast<char*>(array) + header);
                        for (std::uint32_t iconIndex = 0; iconIndex < length; ++iconIndex) {
                            Object* text = base[iconIndex];
                            if (!text) continue;
                            const auto held = runtime.ReadString(text, 256);
                            if (!held) continue;
                            if (!icon.empty()) icon += ",";
                            icon += *held;
                        }
                    }
                }
            }
            // The kibo of the goal. Their numbers are the numbers of the map
            // nodes, so a goal can be tied to the place it stands in.
            Json kibo = Json::array();
            {
                auto* method = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row),
                    "get_kibo", {});
                Object* kiboList{};
                if (method && Invoke(runtime, method, row, nullptr, kiboList) && kiboList) {
                    Root kiboRoot(runtime, kiboList);
                    const auto* kiboCountMethod = Member(runtime, kiboRoot.get(), "get_Count", {},
                        "System.Int32");
                    std::int32_t kiboCount{};
                    if (kiboCountMethod) {
                        Value(runtime, kiboCountMethod, kiboRoot.get(), nullptr, kiboCount);
                    }
                    const auto* kiboItem = Member(runtime, kiboRoot.get(), "get_Item", {"System.Int32"},
                        "System.Int32");
                    if (kiboItem) {
                        for (std::int32_t kiboIndex = 0; kiboIndex < kiboCount && kiboIndex < 40;
                             ++kiboIndex) {
                            Object* number{};
                            void* numberArgs[]{&kiboIndex};
                            if (!Invoke(runtime, kiboItem, kiboRoot.get(), numberArgs, number)) continue;
                            std::int32_t value{};
                            if (!StructValue(runtime, kiboItem, kiboRoot.get(), value)) continue;
                            if (kibo.size() < 40) kibo.push_back(value);
                        }
                    }
                }
            }
            auto& entry = perArea[area][type];
            ++entry[0];
            entry[4] += static_cast<std::uint32_t>(kibo.size());
            const auto found = c.progress_.find(id);
            if (found != c.progress_.end()) {
                entry[1] += static_cast<std::uint32_t>(found->second.first);
                if (found->second.second) ++entry[2];
                ++entry[3];
            }
            if (sample.size() < 12)
                sample.push_back({id, area, type, found != c.progress_.end()
                    ? found->second.first : -1,
                    found != c.progress_.end() && found->second.second, kibo, icon});
        }
        return true;
    });
    Json summary = Json::object();
    for (const auto& [area, types] : perArea) {
        Json entry = Json::object();
        for (const auto& [type, counts] : types) {
            entry[std::to_string(type)] = {counts[0], counts[1], counts[2], counts[3], counts[4]};
        }
        summary[std::to_string(area)] = std::move(entry);
    }
    c.probeJson["explorePerArea"] = std::move(summary);
    c.probeJson["exploreSample"] = std::move(sample);
    c.probeJson["progressCount"] = c.progress_.size();
    // The template of the goals. The template knows the name and the picture
    // of every kind of goal.
    {
        Json templates = Json::array();
        auto* kindClass = runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDExploreTable");
        const auto* tpl = kindClass ? runtime.FindMethodBySignature(kindClass,
            "GetExploreTplByMapId", {"System.Int32", "System.Nullable<System.Int32>"}) : nullptr;
        if (tpl) {
            for (std::int32_t mapId = 0; mapId < 320; mapId += 1) {
                if (mapId != 100 && mapId != 101) continue;
                std::int32_t area = 100003;
                void* args[]{&mapId, &area};
                Object* list{};
                if (!Invoke(runtime, tpl, nullptr, args, list) || !list) continue;
                Root listRoot(runtime, list);
                const auto* countMethod = Member(runtime, listRoot.get(), "get_Count", {},
                    "System.Int32");
                std::int32_t count{};
                if (!countMethod || !Value(runtime, countMethod, listRoot.get(), nullptr, count)) continue;
                const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
                    "Azur.Gameplay.Table.TDExplore");
                if (!item) continue;
                for (std::int32_t index = 0; index < count && index < 6; ++index) {
                    Object* row{};
                    void* rowArgs[]{&index};
                    if (!Invoke(runtime, item, listRoot.get(), rowArgs, row) || !row) continue;
                    std::int32_t id{};
                    StructValue(runtime, runtime.FindMethodBySignature(
                        api.il2cpp_object_get_class(row), "get_id", {}), row, id);
                    std::string name;
                    {
                        auto* method = runtime.FindMethodBySignature(
                            api.il2cpp_object_get_class(row), "get_exploreName", {});
                        Object* lang{};
                        if (method && Invoke(runtime, method, row, nullptr, lang) && lang) {
                            auto* value = runtime.FindMethodBySignature(
                                api.il2cpp_object_get_class(lang), "get_value", {});
                            Object* text{};
                            if (value && Invoke(runtime, value, lang, nullptr, text) && text) {
                                const auto held = runtime.ReadString(text, 256);
                                if (held) name = *held;
                            }
                        }
                    }
                    std::string icon;
                    {
                        auto* method = runtime.FindMethodBySignature(
                            api.il2cpp_object_get_class(row), "get_exploreIcon", {});
                        Object* text{};
                        if (method && Invoke(runtime, method, row, nullptr, text) && text) {
                            const auto held = runtime.ReadString(text, 256);
                            if (held) icon = *held;
                        }
                    }
                    templates.push_back({id, name, icon});
                }
            }
        }
        c.probeJson["goalTemplates"] = std::move(templates);
    }
    // The kinds of goals. Every kind has a picture, and the picture is the
    // one the map shows for that kind.
    {
        // The world map node of a goal. The game can tell it, and it is the
        // node that stands for the goal on the map.
        auto* helperClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "ModuleMapExplorationInfo");
        const auto* worldMapOf = helperClass ? runtime.FindMethodBySignature(helperClass,
            "TryGetExploreConditionWorldmapId",
            {"Azur.Gameplay.Table.TDExplore", "System.Int32&"}) : nullptr;
        const auto* petOf = helperClass ? runtime.FindMethodBySignature(helperClass,
            "TryGetExploreConditionPetId",
            {"Azur.Gameplay.Table.TDExplore", "System.Int32&"}) : nullptr;
        c.probeJson["worldMapOf"] = worldMapOf != nullptr;
        c.probeJson["petOf"] = petOf != nullptr;
        Json joins = Json::array();
        if (worldMapOf) {
            ForEachIntObjectDictionary(runtime, mapData, [&](std::int32_t mapId, Object* list) -> bool {
                if (!list) return true;
                Root listRoot(runtime, list);
                const auto* countMethod = Member(runtime, listRoot.get(), "get_Count", {},
                    "System.Int32");
                std::int32_t count{};
                if (!countMethod || !Value(runtime, countMethod, listRoot.get(), nullptr, count))
                    return true;
                const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
                    "Azur.Gameplay.Table.TDExplore");
                if (!item) return true;
                for (std::int32_t index = 0; index < count; ++index) {
                    Object* row{};
                    void* rowArgs[]{&index};
                    if (!Invoke(runtime, item, listRoot.get(), rowArgs, row) || !row) continue;
                    std::int32_t id{};
                    StructValue(runtime, runtime.FindMethodBySignature(
                        api.il2cpp_object_get_class(row), "get_id", {}), row, id);
                    // The node of the goal. The game can name it in two ways,
                    // and the one that gives a number is the right one.
                    std::int32_t nodeId = 0;
                    {
                        auto* data = reinterpret_cast<void*>(api.il2cpp_object_unbox(row));
                        for (const auto* method : {worldMapOf, petOf}) {
                            if (!method) continue;
                            std::int32_t value{};
                            void* args[]{data, &value};
                            bool found{};
                            if (!Value(runtime, method, nullptr, args, found) || !found) continue;
                            if (value <= 1) continue;
                            nodeId = value;
                            break;
                        }
                    }
                    if (!nodeId) continue;
                    const auto found2 = c.progress_.find(id);
                    const bool done = found2 != c.progress_.end() && found2->second.second;
                    if (joins.size() < 400) joins.push_back({id, nodeId, done});
                    c.goalNode_[id] = nodeId;
                    c.nodeDone_[nodeId] = done;
                }
                return true;
            });
        }
        c.probeJson["goalNodes"] = std::move(joins);
        // The markers that are finished. The game names the node of every
        // goal, and the account says which goals are finished.
        std::uint32_t matched = 0;
        std::uint32_t finished = 0;
        for (auto& marker : c.markers_) {
            if (!marker.worldMapId) continue;
            const auto found = c.nodeDone_.find(marker.worldMapId);
            if (found == c.nodeDone_.end()) continue;
            ++matched;
            marker.hasProgress = true;
            marker.complete = marker.complete || found->second;
            if (found->second) ++finished;
        }
        c.probeJson["nodeMatched"] = matched;
        c.probeJson["nodeFinished"] = finished;
    }
    {
        Json kinds = Json::array();
        auto* kindClass = runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDExploreTypeTable");
        Object* kindTable{};
        if (kindClass) {
            auto* field = runtime.FindField(kindClass, "s_Instance");
            if (field) api.il2cpp_field_static_get_value(field, &kindTable);
        }
        if (!kindTable && kindClass) {
            const auto* get = runtime.FindMethodBySignature(kindClass, "GetInstance",
                {"System.Boolean"});
            bool force{};
            void* args[]{&force};
            if (get) Invoke(runtime, get, nullptr, args, kindTable);
        }
        if (kindTable) {
            Object* enumeratorObject{};
            if (Invoke(runtime, Member(runtime, kindTable, "GetEnumerator", {}), kindTable, nullptr,
                    enumeratorObject) && enumeratorObject) {
                Root root(runtime, enumeratorObject);
                const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
                const auto* current = Member(runtime, root.get(), "get_Current", {},
                    "System.Collections.Generic.KeyValuePair<System.Int32,Azur.Gameplay.Table.TDExploreType>");
                for (std::uint32_t guard = 0; guard < 100 && moveNext && current; ++guard) {
                    bool more{};
                    if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
                    Object* pair{};
                    if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
                    Root pairRoot(runtime, pair);
                    const auto* value = Member(runtime, pairRoot.get(), "get_Value", {},
                        "Azur.Gameplay.Table.TDExploreType");
                    if (!value) break;
                    Object* row{};
                    if (!StructInvoke(runtime, value, pairRoot.get(), row) || !row) break;
                    std::string icon;
                    {
                        auto* method = runtime.FindMethodBySignature(
                            api.il2cpp_object_get_class(row), "get_exploreIcon", {});
                        Object* text{};
                        if (method && Invoke(runtime, method, row, nullptr, text) && text) {
                            const auto held = runtime.ReadString(text, 256);
                            if (held) icon = *held;
                        }
                    }
                    std::int32_t id{};
                    StructValue(runtime, runtime.FindMethodBySignature(
                        api.il2cpp_object_get_class(row), "get_id", {}), row, id);
                    kinds.push_back({id, icon});
                }
            }
        }
        c.probeJson["goalKinds"] = std::move(kinds);
    }
}

// The goals of an area, by the game's own table.
//
// The game keeps the goals of every area in its table, and it can hand out
// the goals of one map and one area.
// The progress of the explorations.
//
// The game keeps the progress of every exploration goal in its own store, and
// the store knows which goals are finished. The store is asked about every
// goal of the table of the game, so the goals that are finished are known by
// their own number.
// Read the data of the panel of the game.
//
// The panel holds every goal of the area the player is in, with the state of
// it. That is the truth about what is finished.
void ReadPanelData(const Runtime& runtime, Context& c, Object* data) {
    const auto& api = runtime.Functions();
    // The title of the area.
    {
        const auto* titleGetter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(data),
            "get_Title", {});
        Object* title{};
        if (titleGetter && Invoke(runtime, titleGetter, data, nullptr, title) && title) {
            const auto value = runtime.ReadString(title, 256);
            if (value) c.probeJson["panelTitle"] = *value;
        }
    }
    // The goals of the panel are told in the log, so they can be seen without
    // the dump.
    const auto tell = [&](const std::string& text) {
        if (!c.core || !c.core->log) return;
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(text));
    };
    tell("MapMarkers: the panel of the game is open: " +
        (c.probeJson["panelTitle"].is_string() ? c.probeJson["panelTitle"].get<std::string>()
            : std::string()));
    // The groups of goals: the four at the top and the sections below.
    const auto readGroup = [&](const char* fieldName) {
        auto* field = runtime.FindField(api.il2cpp_object_get_class(data), fieldName);
        Object* list{};
        if (!field) return;
        api.il2cpp_field_get_value(data, field, &list);
        if (!list) return;
        Root listRoot(runtime, list);
        const auto* countMethod = Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32");
        std::int32_t count{};
        if (!countMethod || !Value(runtime, countMethod, listRoot.get(), nullptr, count)) return;
        const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
            "Lens.Gameplay.UI.MapExplorationSummaryCellData");
        const auto* itemSection = item ? nullptr : Member(runtime, listRoot.get(), "get_Item",
            {"System.Int32"}, "Lens.Gameplay.UI.MapExplorationSectionCellData");
        const auto* getter = item ? item : itemSection;
        if (!getter) return;
        Json groups = Json::array();
        for (std::int32_t index = 0; index < count; ++index) {
            Object* group{};
            void* args[]{&index};
            if (!Invoke(runtime, getter, listRoot.get(), args, group) || !group) continue;
            Json entry = Json::object();
            const auto readText = [&](const char* name) {
                auto* textField = runtime.FindField(api.il2cpp_object_get_class(group), name);
                Object* text{};
                if (!textField) return std::string{};
                api.il2cpp_field_get_value(group, textField, &text);
                if (!text) return std::string{};
                const auto value = runtime.ReadString(text, 128);
                return value ? *value : std::string{};
            };
            entry["name"] = readText("Name");
            entry["title"] = readText("Title");
            std::int32_t current{}, total{};
            ReadInt(runtime, group, "Current", current);
            ReadInt(runtime, group, "Total", total);
            entry["current"] = current;
            entry["total"] = total;
            // The kind of the group is told, so the numbers can be read.
            tell("MapMarkers:   " + entry["title"].get<std::string>() + "  " +
                std::to_string(current) + "/" + std::to_string(total) +
                "  goals=" + std::to_string(entry["name"].get<std::string>().size()));
            // The goals of the group.
            Json goals = Json::array();
            for (const auto* bodyField : {"BodyData", "data"}) {
                auto* bodyHolder = runtime.FindField(api.il2cpp_object_get_class(group), bodyField);
                Object* body{};
                if (!bodyHolder) continue;
                api.il2cpp_field_get_value(group, bodyHolder, &body);
                if (!body) continue;
                for (const auto* listField : {"BigPetItems", "CommonPetItems", "BigBossItems",
                         "EliteBossItems", "BuildItems", "PhotoItems", "BigTransferItems",
                         "LittleTransferItems", "Items"}) {
                    auto* itemsField = runtime.FindField(api.il2cpp_object_get_class(body), listField);
                    Object* itemsList{};
                    if (!itemsField) continue;
                    api.il2cpp_field_get_value(body, itemsField, &itemsList);
                    if (!itemsList) continue;
                    Root itemsRoot(runtime, itemsList);
                    const auto* itemsCount = Member(runtime, itemsRoot.get(), "get_Count", {}, "System.Int32");
                    std::int32_t itemsCountValue{};
                    if (!itemsCount || !Value(runtime, itemsCount, itemsRoot.get(), nullptr, itemsCountValue))
                        continue;
                    const auto* itemsItem = Member(runtime, itemsRoot.get(), "get_Item", {"System.Int32"},
                        "Lens.Gameplay.UI.MapExplorationCommonItemData");
                    if (!itemsItem) continue;
                    for (std::int32_t itemIndex = 0; itemIndex < itemsCountValue; ++itemIndex) {
                        Object* goal{};
                        void* itemArgs[]{&itemIndex};
                        if (!Invoke(runtime, itemsItem, itemsRoot.get(), itemArgs, goal) || !goal) continue;
                        std::int32_t id{};
                        bool finished{};
                        ReadInt(runtime, goal, "Id", id);
                        ReadBool(runtime, goal, "Finished", finished);
                        std::string goalName;
                        {
                            auto* nameField = runtime.FindField(api.il2cpp_object_get_class(goal), "Name");
                            Object* text{};
                            if (nameField) {
                                api.il2cpp_field_get_value(goal, nameField, &text);
                                if (text) {
                                    const auto value = runtime.ReadString(text, 128);
                                    if (value) goalName = *value;
                                }
                            }
                        }
                        if (goals.size() < 500)
                            goals.push_back({id, finished, goalName, std::string(listField)});
                    }
                }
            }
            entry["goals"] = std::move(goals);
            groups.push_back(std::move(entry));
        }
        c.probeJson[fieldName] = std::move(groups);
    };
    readGroup("SummaryItems");
    readGroup("SectionItems");
}

// The panel of the game.
//
// The game shows a panel with the progress of the exploration of the area the
// player is in. That panel holds every goal of the area with the state of it,
// so it is the truth about what is finished and what is not.
// Tell the state of the panel of the game.
//
// The state is told in the log, so it can be seen without the dump.
void PanelState(Context& c, const char* state) {
    c.probeJson["panel"] = state;
    if (state == c.panelState_) return;
    c.panelState_ = state;
    if (!c.core || !c.core->log) return;
    const std::string detail = "MapMarkers: the panel of the game is " + c.panelState_;
    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
}

void ReadPanel(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    // The pages the game keeps. The big map is one of them.
    auto* managerClass = runtime.FindClassAnyImage("Azur.Gameplay.UI", "UIManager");
    if (!managerClass) {
        PanelState(c, "no ui manager");
        return;
    }
    Object* pool{};
    {
        auto* field = runtime.FindField(managerClass, "m_referencePool");
        if (!field) {
            PanelState(c, "no page pool");
            return;
        }
        api.il2cpp_field_static_get_value(field, &pool);
    }
    if (!pool) {
        PanelState(c, "no page pool value");
        return;
    }
    // The pages of the pool, and the fields of the big map.
    {
        Json pages = Json::array();
        Json names = Json::array();
        ForEachObjectValue(runtime, pool, [&](Object* value) -> bool {
            if (!value) return true;
            const auto name = runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(value)));
            if (names.size() < 40) names.push_back(name);
            // The page of the big map. The game keeps it in the pool of the
            // pages.
            if (name == "Lens.Gameplay.UI.PageBigMap" && !c.pageBigMap_) SetBigMapPage(runtime, c, value);
            // The modules of the page. One of them knows the live page of
            // the big map.
            Object* modules{};
            for (const auto* fieldName : {"<modules>k__BackingField", "modules"}) {
                auto* field = runtime.FindField(api.il2cpp_object_get_class(value), fieldName);
                if (!field) continue;
                api.il2cpp_field_get_value(value, field, &modules);
                if (modules) break;
            }
            if (!modules) return true;
            ForEachObjectValue(runtime, modules, [&](Object* module) -> bool {
                if (!module) return true;
                Object* page{};
                for (const auto* fieldName : {"pageBigMap", "<pageBigMap>k__BackingField"}) {
                    auto* field = runtime.FindField(api.il2cpp_object_get_class(module), fieldName);
                    if (!field) continue;
                    api.il2cpp_field_get_value(module, field, &page);
                    if (page) break;
                }
                if (!page) return true;
                const auto type = runtime.TypeName(api.il2cpp_class_get_type(
                    api.il2cpp_object_get_class(page)));
                if (type == "Lens.Gameplay.UI.PageBigMap") {
                    SetBigMapPage(runtime, c, page);
                    return false;
                }
                return true;
            });
            return true;
        });
        c.probeJson["poolNames"] = std::move(names);
        c.probeJson["bigMapPages"] = std::move(pages);
        // The pages of the pool are told, so the search can be followed.
        {
            std::string list;
            for (const auto& entry : c.probeJson["poolNames"]) {
                if (!list.empty()) list += ", ";
                list += entry.get<std::string>();
            }
            if (c.core && c.core->log) {
                const std::string detail = "MapMarkers: the pages of the game are " + list;
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
            }
        }
        // The groups of the game. Every group holds the pages it shows.
        auto* groupField = runtime.FindField(managerClass, "m_groupMode");
        Object* groups{};
        if (groupField) api.il2cpp_field_static_get_value(groupField, &groups);
        if (!groups) {
            PanelState(c, "no groups");
            return;
        }
        Json allPages = Json::array();
        // The live big map page. The game keeps it in a place that is not
        // open to the outside, so the game's own search is used.
        {
            auto* bigMapClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "PageBigMap");
            Object* found = BigMapPage(runtime, c);
            // The top page of every group of the game.
            for (std::int32_t group = 0; group < 4 && !found; ++group) {
                for (const auto* getter : {"GetShowedTopPage", "GetTopPage", "GetPreTopPage",
                         "GetRootPage"}) {
                    const auto* method = runtime.FindMethodBySignature(managerClass, getter,
                        {"Azur.Gameplay.EUIGroup"});
                    if (!method) continue;
                    void* args[]{&group};
                    Object* page{};
                    if (!Invoke(runtime, method, nullptr, args, page) || !page) continue;
                    const auto type = runtime.TypeName(api.il2cpp_class_get_type(
                        api.il2cpp_object_get_class(page)));
                    if (type == "Lens.Gameplay.UI.PageBigMap") {
                        found = page;
                        break;
                    }
                }
            }
            if (!found) {
                PanelState(c, "no live big map");
            } else {
                SetBigMapPage(runtime, c, found);
                // The module of the panel.
                Object* module{};
                auto* moduleField = runtime.FindField(api.il2cpp_object_get_class(found),
                    "moduleMapExplorationInfo");
                if (moduleField) api.il2cpp_field_get_value(found, moduleField, &module);
                if (!module) {
                    PanelState(c, "no module");
                } else {
                    Object* data{};
                    auto* dataField = runtime.FindField(api.il2cpp_object_get_class(module),
                        "m_pageData");
                    if (dataField) api.il2cpp_field_get_value(module, dataField, &data);
                    if (!data) {
                        PanelState(c, "no data");
                    } else {
                        PanelState(c, "found");
                        ReadPanelData(runtime, c, data);
                    }
                }
            }
        }
    }
}

// The areas of a map.
//
// The map gives every marker the number of the area it stands in, and every
// area has a star vein node that names it. The numbers are used, so a marker
// is in the area the game says it is.
void AssignAreas(Context& c) {
    // The number of every area, by the name of its star vein node.
    std::map<std::int32_t, std::string> names;
    for (const auto& marker : c.markers_) {
        if (marker.kind != 2 || !marker.markId) continue;
        std::string name = marker.name;
        const auto dot = name.find("·");
        if (dot != std::string::npos) name = name.substr(0, dot);
        if (name.empty()) continue;
        names[marker.markId] = name;
    }
    for (auto& marker : c.markers_) {
        if (!marker.markId) continue;
        const auto found = names.find(marker.markId);
        if (found != names.end()) marker.area = found->second;
    }
}

// ---------------------------------------------------------------------------
// The targets the player traces in the game
// ---------------------------------------------------------------------------

// A target the player traces in the game.
//
// The game keeps its traced targets in several places, and each of them
// holds a place in the world. The plugin reads all of them, so a target can
// be reached no matter which kind of tracing the player used.

// The store of the map of the game.
Object* FindMapStore(const Runtime& runtime) {
    const auto& api = runtime.Functions();
    auto* managerClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "StoreManager");
    if (!managerClass) return nullptr;
    Object* manager{};
    for (const auto* name : {"get_Instance", "get_instance"}) {
        const auto* getInstance = runtime.FindMethodBySignature(managerClass, name, {});
        if (getInstance && Invoke(runtime, getInstance, nullptr, nullptr, manager) && manager) break;
    }
    if (!manager) {
        for (const auto* fieldName : {"m_instance", "s_Instance", "Instance"}) {
            auto* field = runtime.FindField(managerClass, fieldName);
            if (!field) continue;
            api.il2cpp_field_static_get_value(field, &manager);
            if (manager) break;
        }
    }
    if (!manager) return nullptr;
    auto* dictField = runtime.FindField(api.il2cpp_object_get_class(manager), "m_typeDict");
    Object* dictionary{};
    if (dictField) api.il2cpp_field_get_value(manager, dictField, &dictionary);
    if (!dictionary) return nullptr;
    Object* found{};
    ForEachObjectValue(runtime, dictionary, [&](Object* value) -> bool {
        if (!value) return true;
        const auto name = runtime.TypeName(api.il2cpp_class_get_type(
            api.il2cpp_object_get_class(value)));
        if (name == "Lens.Gameplay.UI.MapStore") {
            found = value;
            return false;
        }
        return true;
    });
    return found;
}

// Read the name of a traced target.
std::string ReadTargetName(const Runtime& runtime, Object* target) {
    const auto& api = runtime.Functions();
    auto* field = runtime.FindField(api.il2cpp_object_get_class(target), "name");
    Object* text{};
    if (!field) return {};
    api.il2cpp_field_get_value(target, field, &text);
    if (!text) return {};
    const auto value = runtime.ReadString(text, 128);
    return value ? *value : std::string{};
}

// Read a traced target of the map.
//
// The target is a node of the map that the player follows, and it knows
// where it stands.
void ReadNodeTarget(const Runtime& runtime, Object* target, const char* source,
    std::vector<TracedTarget>& out) {
    const auto& api = runtime.Functions();
    if (!target) return;
    TracedTarget result;
    result.source = source;
    result.name = ReadTargetName(runtime, target);
    // The place of the target.
    {
        auto* field = runtime.FindField(api.il2cpp_object_get_class(target), "pos");
        if (field) {
            float value[3]{};
            api.il2cpp_field_get_value(target, field, value);
            result.position[0] = value[0];
            result.position[1] = value[1];
            result.position[2] = value[2];
            result.hasPosition = value[0] != 0.0f || value[1] != 0.0f || value[2] != 0.0f;
        }
    }
    ReadInt(runtime, target, "nodeType", result.nodeType);
    ReadInt(runtime, target, "worldMapId", result.worldMapId);
    ReadInt(runtime, target, "sceneId", result.sceneId);
    out.push_back(std::move(result));
}

// Read every target the player traces in the game.
//
// The game keeps the targets in four places, and a target that is traced in
// one of them can be reached.
void ReadTracedTargets(const Runtime& runtime, Context& c) {
    c.traced_.clear();
    auto* store = FindMapStore(runtime);
    if (!store) {
        c.probeJson["traced"] = "no map store";
        return;
    }
    const auto& api = runtime.Functions();
    // The one target the game follows at the moment.
    {
        auto* field = runtime.FindField(api.il2cpp_object_get_class(store), "curTargetInfo");
        Object* target{};
        if (field) api.il2cpp_field_get_value(store, field, &target);
        if (target) ReadNodeTarget(runtime, target, "current", c.traced_);
    }
    // The targets of the explorations.
    for (const auto* listField : {"exploreNodeTargetInfos", "battleExploreTraceInfos"}) {
        auto* field = runtime.FindField(api.il2cpp_object_get_class(store), listField);
        Object* list{};
        if (!field) continue;
        api.il2cpp_field_get_value(store, field, &list);
        if (!list) continue;
        Root listRoot(runtime, list);
        const auto* countMethod = Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32");
        std::int32_t count{};
        if (!countMethod || !Value(runtime, countMethod, listRoot.get(), nullptr, count)) continue;
        const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
            "Lens.Gameplay.UI.NodeTargetInfo");
        if (!item) continue;
        for (std::int32_t index = 0; index < count; ++index) {
            Object* target{};
            void* args[]{&index};
            if (!Invoke(runtime, item, listRoot.get(), args, target) || !target) continue;
            ReadNodeTarget(runtime, target, listField, c.traced_);
        }
    }
    // The marks of the map, which is where the traced tasks stand.
    {
        auto* field = runtime.FindField(api.il2cpp_object_get_class(store), "m_markInfoDic");
        Object* dictionary{};
        if (!field) return;
        api.il2cpp_field_get_value(store, field, &dictionary);
        if (!dictionary) return;
        ForEachIntObjectDictionary(runtime, dictionary, [&](std::int32_t, Object* mapValue) {
            if (!mapValue) return true;
            Root mapRoot(runtime, mapValue);
            ForEachIntObjectDictionary(runtime, mapRoot.get(), [&](std::int32_t markKey, Object* mark) {
                if (!mark) return true;
                TracedTarget result;
                result.source = "mark";
                const auto number = std::to_string(static_cast<std::uint32_t>(markKey));
                result.name = c.text.Format("traced.mark", "Mark {0}", std::array<std::string_view, 1>{number});
                auto* posField = runtime.FindField(api.il2cpp_object_get_class(mark), "pos");
                if (posField) {
                    float value[3]{};
                    api.il2cpp_field_get_value(mark, posField, value);
                    result.position[0] = value[0];
                    result.position[1] = value[1];
                    result.position[2] = value[2];
                    result.hasPosition = value[0] != 0.0f || value[1] != 0.0f ||
                        value[2] != 0.0f;
                }
                ReadInt(runtime, mark, "mapId", result.sceneId);
                c.traced_.push_back(std::move(result));
                return true;
            });
            return true;
        });
    }
}

std::string TracedSourceText(const Localizer& text, const char* source) {
    if (!source) return {};
    const std::string_view name(source);
    if (name == "current") return text.Text("traced.source.current", "Current trace");
    if (name == "exploreNodeTargetInfos") return text.Text("traced.source.explore", "Exploration");
    if (name == "battleExploreTraceInfos") return text.Text("traced.source.battle", "Battle exploration");
    if (name == "mark") return text.Text("traced.source.mark", "Map mark");
    return {};
}

// ---------------------------------------------------------------------------
// Model publishing
// ---------------------------------------------------------------------------

void Publish(Context& c) {
    Settings settings;
    {
        std::scoped_lock lock(c.settingsMutex);
        settings = c.settings;
    }
    Model model;
    model.phase = c.phase_;
    model.failure = c.detail_;
    model.traced = c.traced_;
    model.mapNames = c.mapNames_;
    model.worldId = c.worldId_;
    for (const auto& egg : c.eggs_)
        if (EggInWorld(egg) && Visible(settings, egg.sceneId, kEggKind, egg.complete, c.worldId_))
            model.eggs.push_back(egg);
    model.picking = c.pickup.active;
    model.pickingChests = c.pickup.active && c.pickup.chests;
    for (const auto& chest : c.dailyChests_) {
        if (!Visible(settings, chest.sceneId, kChestKind, chest.complete, c.worldId_)) continue;
        ++model.dailyPlaces;
        if (chest.live && OpenableChest(chest.objectType)) ++model.dailyLive;
        if (chest.hasPosition && !chest.complete && chest.objectType != 52) ++model.dailyCandidates;
    }
    model.pickIndex = c.pickup.index;
    model.pickCount = static_cast<std::uint32_t>(c.pickup.queue.size());
    model.pickSuccess = c.pickup.success;
    for (const auto& marker : c.markers_)
        if (marker.kind == kChestKind && !marker.daily && OpenableChest(marker.objectType) &&
            marker.hasPosition && !marker.complete &&
            Visible(settings, marker.mapId, marker.kind, marker.complete, c.worldId_))
            ++model.openableChestCount;
    // The kinds the player has switched off are left out, and so are the
    // kinds that were not asked for.
    std::vector<Marker> kept;
    kept.reserve(c.markers_.size());
    // Only the goals the player has not finished yet.
    for (const auto& marker : c.markers_) {
        bool wanted = false;
        for (const auto index : kWanted) if (index == marker.kind) { wanted = true; break; }
        if (!wanted) continue;
        if (marker.kind == kChestKind &&
            (marker.id <= 0 || !OpenableChest(marker.objectType) || !marker.hasPosition)) continue;
        // Only the map the player is in.
        if (settings.currentMapOnly && c.worldId_ && marker.mapId != c.worldId_) continue;
        // Only the goals that are not finished yet.
        if (settings.hideDone && marker.complete) continue;
        const auto found = settings.enabled.find(marker.kind);
        if (found != settings.enabled.end() && found->second == 0) continue;
        kept.push_back(marker);
    }
    model.markers = std::move(kept);
    model.total = static_cast<std::uint32_t>(model.markers.size());
    // Counts reflect the rows left after the map, completion and kind filters.
    std::map<std::int32_t, std::uint32_t> counts;
    for (const auto& marker : model.markers) ++counts[marker.kind];
    counts[kEggKind] = static_cast<std::uint32_t>(model.eggs.size());
    for (const auto& kind : kKinds) {
        KindState state;
        state.count = counts[kind.type];
        const auto found = settings.enabled.find(kind.type);
        state.enabled = found == settings.enabled.end() ? true : found->second != 0;
        model.kinds[kind.type] = state;
    }
    // The markers are listed by the kind they belong to, in the order the
    // player asked for.
    std::stable_sort(model.markers.begin(), model.markers.end(),
        [&](const Marker& left, const Marker& right) {
            // The map the player is in comes first.
            const auto place = [&](std::int32_t mapId) {
                return c.worldId_ && mapId == c.worldId_ ? 0 : 1;
            };
            const auto a = place(left.mapId);
            const auto b = place(right.mapId);
            if (a != b) return a < b;
            if (left.mapId != right.mapId) return left.mapId < right.mapId;
            if (left.area != right.area) return left.area < right.area;
            const auto kind = [](std::int32_t type) {
                for (std::size_t index = 0; index < std::size(kWanted); ++index)
                    if (kWanted[index] == type) return static_cast<std::int32_t>(index);
                return static_cast<std::int32_t>(std::size(kWanted));
            };
            const auto ka = kind(left.kind);
            const auto kb = kind(right.kind);
            if (ka != kb) return ka < kb;
            return left.id < right.id;
        });
    c.model.store(std::make_shared<const Model>(std::move(model)));
}

#include "exploration.hpp"
#include "eggs_runtime.hpp"
#include "dump.hpp"
#include "travel.hpp"
#include "chest_interaction.hpp"
#include "daily_chests.hpp"
#include "pickup.hpp"
#include "eggs_ui.hpp"

std::vector<std::int32_t> MapIds(const Runtime& runtime, Context& c) {
    std::set<std::int32_t> ids;
    WalkTable(runtime, c, "TDWorldCityTable", "Azur.Gameplay.Table.TDWorldCity", [&](Object* row) {
        Root root(runtime, row);
        std::int32_t id{}, bigWorld{};
        if (StructValue(runtime, Member(runtime, root.get(), "get_id", {}, "System.Int32"), root.get(), id) &&
            StructValue(runtime, Member(runtime, root.get(), "get_isBigWorld", {}, "System.Int32"),
                root.get(), bigWorld) && id > 0 && bigWorld != 0) ids.insert(id);
        return true;
    });
    if (c.worldId_ > 0) ids.insert(c.worldId_);
    return {ids.begin(), ids.end()};
}

void ReadChests(const Runtime& runtime, Context& c) {
    ReadDailyChests(runtime, c);
    Root map(runtime, EggMapService(runtime));
    if (!map.get()) return;

    for (const auto city : MapIds(runtime, c)) {
        for (const auto type : kChestObjectTypes) {
            const char* key = "chest.plain";
            const char* fallback = "Chest";
            if (type == 32) { key = "chest.wood"; fallback = "Wooden chest"; }
            else if (type == 33) { key = "chest.silver"; fallback = "Silver chest"; }
            else if (type == 34) { key = "chest.iron"; fallback = "Iron chest"; }
            else if (type == 35) { key = "chest.gold"; fallback = "Gold chest"; }

            for (const auto id : EggObjectIds(runtime, map.get(), type, city)) {
                if (id <= 0) continue;
                Egg chest;
                chest.id = chest.objectId = id;
                chest.sceneId = city;
                EggStaticPosition(runtime, chest);
                if (city == c.worldId_ && WorldCreatePosition(runtime, id, chest.position))
                    chest.hasPosition = true;
                EggObjectState(runtime, map.get(), chest);
                if (!chest.hasPosition) continue;

                Marker marker;
                marker.kind = kChestKind;
                marker.mapId = city;
                marker.sceneId = city;
                marker.id = id;
                marker.objectType = type;
                marker.spawnerId = chest.spawnerId;
                marker.position = chest.position;
                marker.hasPosition = true;
                marker.complete = chest.complete;
                marker.hasProgress = chest.serverKnown || chest.complete;
                marker.name = c.text.Text(key, fallback);
                c.markers_.push_back(std::move(marker));
            }
        }
    }
    for (const auto& chest : c.dailyChests_) {
        if (!chest.objectId || !OpenableChest(chest.objectType)) continue;
        auto found = std::find_if(c.markers_.begin(), c.markers_.end(), [&](const Marker& marker) {
            return marker.kind == kChestKind && marker.id == chest.objectId && marker.mapId == chest.sceneId;
        });
        if (found == c.markers_.end()) {
            Marker marker;
            marker.id = chest.objectId;
            marker.kind = kChestKind;
            marker.mapId = marker.sceneId = chest.sceneId;
            marker.name = c.text.Text("kind.chest", "Chest");
            c.markers_.push_back(std::move(marker));
            found = std::prev(c.markers_.end());
        }
        found->daily = true;
        found->objectType = chest.objectType;
        found->spawnerId = chest.spawnerId;
        found->position = chest.position;
        found->hasPosition = chest.hasPosition;
        found->complete = chest.complete;
        found->hasProgress = chest.serverKnown;
    }
}

bool ReadMarkerServerCompletion(const Runtime& runtime, Context& c) {
    Root map(runtime, EggMapService(runtime));
    if (!map.get()) return true;
    std::size_t budget = kMarkerBudget;
    for (; c.scanCompleteIndex_ < c.markers_.size() && budget > 0; ++c.scanCompleteIndex_, --budget) {
        auto& marker = c.markers_[c.scanCompleteIndex_];
        // Server object IDs belong to the loaded scene and can repeat in other scenes.
        if (marker.daily || marker.complete || marker.mapId != c.worldId_) continue;
        for (const auto id : {marker.id, marker.worldMapId}) {
            if (id <= 0) continue;
            Egg object;
            object.objectId = id;
            EggObjectState(runtime, map.get(), object);
            if (object.complete) { marker.complete = true; marker.hasProgress = true; break; }
        }
    }
    return c.scanCompleteIndex_ == c.markers_.size();
}
// ---------------------------------------------------------------------------
// The scan
// ---------------------------------------------------------------------------

Walk Scan(const Runtime& runtime, Context& c) {
    c.detail_.clear();
    c.worldId_ = CurrentWorldId(runtime);
    if (c.worldId_ <= 0) {
        ResetScan(c);
        return Walk::Retry;
    }

    Object* manager = MapManager(runtime, c);
    if (!manager) {
        ResetScan(c);
        return Walk::Retry;
    }
    if (c.scanInitialized_ && c.scanWorldId_ != c.worldId_) ResetScan(c);

    if (!c.scanInitialized_) {
        SetBigMapPage(runtime, c, nullptr);
        c.scanMapIds_ = MapIds(runtime, c);
        if (c.scanMapIds_.empty()) return Walk::Retry;
        c.scanMapIndex_ = 0;
        c.scanKindIndex_ = 0;
        c.scanNodeIndex_ = c.scanDetailIndex_ = 0;
        c.scanCompleteIndex_ = 0;
        c.scanWorldId_ = c.worldId_;
        c.scanStage_ = ScanStage::Nodes;
        c.scanSeenNodes_.clear();
        c.scanBigMap_ = false;
        c.scanInitialized_ = true;
        c.markers_.clear();
        c.kinds_.clear();
        c.broken_.clear();
        Json ids = Json::array();
        for (const auto id : c.scanMapIds_) ids.push_back(id);
        c.probeJson["mapIds"] = std::move(ids);
        c.probeJson["nodes"] = Json::object();
        c.probeJson["nodeCountsByMode"] = Json::object();
        return Walk::InProgress;
    }

    if (c.scanStage_ == ScanStage::MapDetails) {
        if (!ReadMapDetails(runtime, c, c.scanMapIds_[c.scanMapIndex_])) return Walk::InProgress;
        c.scanBigMap_ = false;
        ++c.scanMapIndex_;
        c.scanStage_ = c.scanMapIndex_ < c.scanMapIds_.size() ? ScanStage::Nodes : ScanStage::Progress;
        return Walk::InProgress;
    }
    if (c.scanStage_ == ScanStage::Progress) {
        AssignAreas(c);
        ReadProgress(runtime, c);
        c.scanStage_ = ScanStage::Playables;
        return Walk::InProgress;
    }
    if (c.scanStage_ == ScanStage::Playables) {
        ReadFinishedPlayables(runtime, c);
        c.scanStage_ = ScanStage::Eggs;
        return Walk::InProgress;
    }
    if (c.scanStage_ == ScanStage::Eggs) {
        ReadEggs(runtime, c);
        c.scanStage_ = ScanStage::Chests;
        return Walk::InProgress;
    }
    if (c.scanStage_ == ScanStage::Chests) {
        ReadChests(runtime, c);
        c.scanStage_ = ScanStage::Completion;
        return Walk::InProgress;
    }
    if (c.scanStage_ == ScanStage::Completion) {
        if (ReadMarkerServerCompletion(runtime, c)) c.scanStage_ = ScanStage::Publish;
        return Walk::InProgress;
    }
    if (c.scanStage_ == ScanStage::Publish) {
        // Only unmanaged snapshots are walked during final diagnostics.
        std::set<std::tuple<std::int32_t, std::int32_t, std::int32_t>> seen;
        std::vector<Marker> unique;
        unique.reserve(c.markers_.size());
        for (auto& marker : c.markers_) {
            if (seen.emplace(marker.kind, marker.mapId, marker.id).second)
                unique.push_back(std::move(marker));
        }
        c.markers_ = std::move(unique);
        FinalizeNodeDiagnostics(c);
        QueueDump(c);
        if (c.core && c.core->log) {
            std::string detail = "MapMarkers: read " + std::to_string(c.markers_.size()) + " markers";
            if (!c.broken_.empty()) {
                detail += "; not ready: ";
                for (const auto* name : c.broken_) detail += std::string(name) + " ";
            }
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
        }
        return Walk::Complete;
    }

    c.faulted_ = false;
    bool finished = true;
    try {
        if (!c.scanKindIndex_ && !c.scanNodeIndex_) {
            c.scanBucketIds_.clear();
            Object* dictionary{};
            void* args[]{&c.scanMapIds_[c.scanMapIndex_], &c.scanBigMap_};
            if (Invoke(runtime, Member(runtime, manager, "GetMapNodeDic", {"System.Int32", "System.Boolean"}),
                    manager, args, dictionary) && dictionary) {
                Root root(runtime, dictionary);
                ForEachIntObjectDictionary(runtime, root.get(), [&](std::int32_t key, Object*) {
                    c.scanBucketIds_.push_back(key);
                    return true;
                });
            }
        }
        if (c.scanKindIndex_ < c.scanBucketIds_.size())
            finished = ReadNodesGuarded(runtime, c, manager, c.scanMapIds_[c.scanMapIndex_], c.scanBigMap_,
                c.scanBucketIds_[c.scanKindIndex_]);
    } catch (...) {
        // The game threw: the nodes are not ready.
        c.broken_.push_back("GetMapNodeDic");
    }
    if (c.faulted_) {
        c.probeJson["fault"] = c.step_;
        c.broken_.push_back("GetMapNodeDic");
    }
    if (!finished) return Walk::InProgress;
    c.scanNodeIndex_ = 0;

    if (++c.scanKindIndex_ >= c.scanBucketIds_.size()) {
        c.scanKindIndex_ = 0;
        if (c.scanBigMap_) {
            c.scanStage_ = ScanStage::MapDetails;
        } else {
            c.scanBigMap_ = true;
        }
    }
    return Walk::InProgress;
}

// ---------------------------------------------------------------------------
// Plugin lifecycle
// ---------------------------------------------------------------------------

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** out) {
    try {
        if (!host || !out) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
        auto c = std::make_unique<Context>(host);
        c->core = Host(host).Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID).get();
        c->ui = Host(host).Query<CabbirdUiServiceV1>(CABBIRD_UI_SERVICE_V1_ID).get();
        c->windows = Host(host).Query<CabbirdWindowServiceV1>(CABBIRD_WINDOW_SERVICE_V1_ID).get();
        c->config = Host(host).Query<CabbirdConfigServiceV1>(CABBIRD_CONFIG_SERVICE_V1_ID).get();
        c->il2cpp = Host(host).Query<CabbirdIl2CppServiceV2>(CABBIRD_IL2CPP_SERVICE_V2_ID, 2).get();
        c->player = Host(host).Query<CabbirdUnityPlayerServiceV1>(CABBIRD_UNITY_PLAYER_SERVICE_V1_ID).get();
        c->teleport = Host(host).Query<CabbirdUnityPlayerTeleportServiceV1>(
            CABBIRD_UNITY_PLAYER_TELEPORT_SERVICE_V1_ID).get();
        c->scheduler = Host(host).Query<CabbirdSchedulerServiceV1>(CABBIRD_SCHEDULER_SERVICE_V1_ID).get();
        const auto state = Host(host).Query<CabbirdPluginStateServiceV1>(CABBIRD_PLUGIN_STATE_SERVICE_V1_ID);
        if (!c->ui || c->ui->struct_size < offsetof(CabbirdUiServiceV1, same_line) + sizeof(c->ui->same_line) ||
            !c->ui->text || !c->ui->checkbox || !c->ui->button_enabled || !c->ui->same_line || !c->ui->begin_table ||
            !c->ui->table_next_row || !c->ui->table_next_column || !c->ui->end_table ||
            !c->windows || c->windows->struct_size < offsetof(CabbirdWindowServiceV1, end) + sizeof(c->windows->end) ||
            !c->windows->register_window || !c->windows->release_window || !c->windows->state ||
            !c->windows->begin || !c->windows->end ||
            !c->config || c->config->struct_size < offsetof(CabbirdConfigServiceV1, write_atomic) + sizeof(c->config->write_atomic) ||
            !c->config->register_schema || !c->config->read || !c->config->write_atomic ||
            !c->scheduler || c->scheduler->struct_size < offsetof(CabbirdSchedulerServiceV1, schedule) + sizeof(c->scheduler->schedule) ||
            !c->scheduler->schedule || !state ||
            state->struct_size < offsetof(CabbirdPluginStateServiceV1, directory) + sizeof(state->directory) || !state->directory ||
            !c->il2cpp || c->il2cpp->struct_size < sizeof(CabbirdIl2CppServiceV2) ||
            !c->il2cpp->with_runtime_v2 || !c->il2cpp->release_handles ||
            !c->player || c->player->struct_size < offsetof(CabbirdUnityPlayerServiceV1, snapshot) + sizeof(c->player->snapshot) ||
            !c->player->snapshot || !c->teleport ||
            c->teleport->struct_size < offsetof(CabbirdUnityPlayerTeleportServiceV1, state) + sizeof(c->teleport->state) ||
            !c->teleport->teleport || !c->teleport->state)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);

        std::size_t directorySize{};
        auto directoryStatus = state->directory(state->user, nullptr, &directorySize);
        if (directoryStatus.code != CABBIRD_STATUS_V1_BUFFER_TOO_SMALL && !Succeeded(directoryStatus))
            return directoryStatus;
        std::string directory(directorySize, '\0');
        directoryStatus = state->directory(state->user, directory.data(), &directorySize);
        if (!Succeeded(directoryStatus)) return directoryStatus;
        while (!directory.empty() && directory.back() == '\0') directory.pop_back();
        c->dumpPath = std::filesystem::u8path(directory) / "map-markers-dump.json";

        CabbirdGenerationHandleV1 schema{};
        const auto registered = c->config->register_schema(c->config->user, StringView(kConfig), 1,
            {reinterpret_cast<const std::uint8_t*>(kSchema), std::strlen(kSchema)}, &schema);
        if (!Succeeded(registered)) return registered;

        std::size_t size{};
        std::uint32_t version{};
        const auto reading = c->config->read(c->config->user, StringView(kConfig), &version, {}, &size);
        if ((Succeeded(reading) || reading.code == CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) && size && size <= 4096 && version == 1) {
            std::vector<std::uint8_t> bytes(size);
            if (Succeeded(c->config->read(c->config->user, StringView(kConfig), &version,
                    {bytes.data(), bytes.size()}, &size)) && version == 1 && size <= bytes.size()) {
                try {
                    const auto stored = Json::parse(bytes.begin(), bytes.begin() + size);
                    const auto settings = Settings::from_json(stored);
                    if (settings.valid()) c->settings = settings;
                } catch (...) {}
            }
        }
        c->saves.Bind(host, c->config, kConfig, 1);
        *out = c.release();
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        const auto title = c.text.Text("window.title", "Map Markers");
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("map-markers");
        spec.title = StringView(title);
        spec.initial_width = 860;
        spec.initial_height = 480;
        spec.minimum_width = 100;
        spec.minimum_height = 100;
        spec.maximum_width = 8192;
        spec.maximum_height = 8192;
        spec.default_open = 1;
        const auto registered = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (!Succeeded(registered)) return registered;
        c.phase_ = Phase::Binding;
        c.scanRetryAt = 0;
        c.command.store(static_cast<std::int32_t>(Command::Scan));
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        c.command.store(static_cast<std::int32_t>(Command::None));
        if (!c.pickupReply.Release(c.il2cpp)) return Status(CABBIRD_STATUS_V1_FAILED);
        c.pickup = {};
        c.pickupReplyObjectId = 0;
        ResetScan(c);
        c.scanRetryAt = 0;
        c.bagNextPoll = 0;
        c.bagLast = {};
        c.manualMove = {};
        c.manualRequested.store(false);
        c.eggPickRequested.store(0);
        c.chestPickRequested.store(0);
        c.chestPickMap.store(0);
        c.dailyPickRequested.store(0);
        c.eggTeleportRequested.store(0);
        c.eggStopRequested.store(false);
        c.phase_ = Phase::Stopped;
        if (c.pageBigMap_) {
            const auto released = c.il2cpp->release_handles(c.il2cpp->user, &c.pageBigMap_, 1);
            if (!Succeeded(released)) return released;
            c.pageBigMap_ = nullptr;
        }
        WriteDump(&c, {});
        if (!c.saves.Flush()) {
            if (c.core && c.core->log) c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                StringView("MapMarkers stop: settings flush refused"));
            return Status(CABBIRD_STATUS_V1_FAILED);
        }
        if (c.window.id) {
            const auto status = c.windows->release_window(c.windows->user, c.window);
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND &&
                status.code != CABBIRD_STATUS_V1_UNAVAILABLE)
                LogFailure(c, "the map window could not be released");
            c.window = {};
        }
        Publish(c);
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL RuntimeWork(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        NativeRuntime native(*api, &c.nativeCache);
        const Runtime& runtime = native.View();
        const auto previousPickup = std::tuple{c.pickup.active, c.pickup.index, c.pickup.success};
        bool publish{};
        if (c.phase_ == Phase::Ready) {
            const auto world = CurrentWorldId(runtime);
            publish = world != c.worldId_;
            c.worldId_ = world;
            TickBagWatch(native, c);
        }
        if ((c.phase_ == Phase::Binding || c.phase_ == Phase::Scanning) && c.elapsed >= c.scanRetryAt) {
            const auto previousPhase = c.phase_;
            const auto walk = Scan(runtime, c);
            if (walk == Walk::Fatal) {
                c.phase_ = Phase::Unavailable;
                c.detail_ = "the map could not be read";
                if (c.core && c.core->log) {
                    const std::string detail = "MapMarkers: the map could not be read: " + c.detail_;
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
                }
            } else if (walk == Walk::Retry) {
                c.phase_ = Phase::Binding;
                c.scanRetryAt = c.elapsed + 1.0;
            } else if (walk == Walk::InProgress) {
                c.phase_ = Phase::Scanning;
            } else {
                c.phase_ = Phase::Ready;
            }
            publish = previousPhase != c.phase_ || walk == Walk::Complete;
        }
        // The traced targets are read again, on their own.
        if (c.tracedRequested.exchange(false)) {
            ReadTracedTargets(runtime, c);
            publish = true;
            if (c.core && c.core->log) {
                const std::string detail = "MapMarkers: " + std::to_string(c.traced_.size()) +
                    " traced targets were read";
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
            }
        }
        const auto pick = c.eggPickRequested.exchange(0);
        if (pick) {
            if (c.pickup.interactionRequested) ClearEggInteraction(native, c);
            c.manualMove = {};
            StartPickup(c, pick);
        }
        const auto chestPick = c.chestPickRequested.exchange(0);
        if (chestPick) {
            if (c.pickup.interactionRequested) ClearEggInteraction(native, c);
            c.manualMove = {};
            const auto mapId = c.chestPickMap.exchange(0);
            StartChestPickup(c, chestPick, mapId);
        }
        const auto dailyPick = c.dailyPickRequested.exchange(0);
        if (dailyPick) {
            PickupLog(c, "daily-flow-v2: received daily chest action=" + std::to_string(dailyPick));
            if (c.pickup.interactionRequested) ClearEggInteraction(native, c);
            c.manualMove = {};
            ReadDailyChests(runtime, c);
            StartDailyPickup(c, dailyPick, c.chestPickMap.exchange(0));
            PickupLog(c, "daily chest queue started: targets=" + std::to_string(c.pickup.queue.size()) +
                ", currentScene=" + std::to_string(c.worldId_));
        }
        const auto eggTeleport = c.eggTeleportRequested.exchange(0);
        if (eggTeleport) {
            const auto egg = std::find_if(c.eggs_.begin(), c.eggs_.end(),
                [&](const Egg& item) { return item.id == eggTeleport; });
            if (egg != c.eggs_.end() && egg->hasPosition) {
                if (c.pickup.active) c.pickup.cancellationRequested = true;
                c.manualMove = {egg->position, egg->sceneId, c.elapsed, 0, true, false, false};
            }
        }
        if (c.manualRequested.exchange(false)) {
            const auto requestedScene = c.manualScene.load();
            const auto scene = requestedScene > 0 ? requestedScene : CurrentWorldId(runtime);
            if (scene <= 0) {
                c.manualRequested.store(true);
            } else {
                if (c.pickup.active) c.pickup.cancellationRequested = true;
                const auto position = c.manualPosition.load();
                c.manualMove = {{static_cast<float>(position[0]), static_cast<float>(position[1]),
                    static_cast<float>(position[2])}, scene, c.elapsed, 0, true, false, false};
                c.manualMove.targetId = c.manualTarget.load();
            }
        }
        TickManualMove(runtime, c);
        TickPickup(runtime, native, c);
        if (publish || previousPickup != std::tuple{c.pickup.active, c.pickup.index, c.pickup.success})
            Publish(c);
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        // The markers on the map. They are drawn over the game, under the
        // windows of the plugins.
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!c.window.id || !Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        int visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct End { Context& c; ~End() { c.windows->end(c.windows->user, c.window); } } end{c};
        if (!visible) return;

        std::scoped_lock settingsLock(c.settingsMutex);

        const auto model = c.model.load();
        if (c.ui->button_enabled(c.ui->user,
                StringView(c.text.Text("action.refresh", "Refresh")), 0, 0, true)) {
            c.command.store(static_cast<std::int32_t>(Command::Scan));
        }
        c.ui->same_line(c.ui->user, 0, 6);
        if (c.ui->button_enabled(c.ui->user,
                StringView(c.text.Text("action.refresh_traced", "Refresh traced targets")), 0, 0, true)) {
            c.tracedRequested.store(true);
        }

        if (model && (model->openableChestCount || model->pickingChests)) {
            c.ui->same_line(c.ui->user, 0, 6);
            if (model->pickingChests) {
                if (c.ui->button_enabled(c.ui->user,
                        StringView(c.text.Text("action.stop_chests", "Stop") + "##stop_chests"),
                        0, 0, true))
                    c.eggStopRequested.store(true);
                c.ui->same_line(c.ui->user, 0, 6);
                const auto index = std::to_string(std::min(model->pickIndex + 1, model->pickCount));
                const auto count = std::to_string(model->pickCount);
                const auto opened = std::to_string(model->pickSuccess);
                const std::string_view arguments[]{index, count, opened};
                c.ui->text(c.ui->user, StringView(c.text.Format("state.picking_chests",
                    "Opening chests {0}/{1}, {2} opened", arguments)));
            } else if (c.ui->button_enabled(c.ui->user,
                    StringView(c.text.Text("action.pick_chests", "Open every chest") + "##pick_chests"),
                    0, 0, !model->picking && model->openableChestCount > 0)) {
                c.chestPickMap.store(0);
                c.chestPickRequested.store(-1);
            }
        }

        if (model && model->dailyPlaces) {
            const auto places = std::to_string(model->dailyPlaces);
            const auto live = std::to_string(model->dailyLive);
            const std::string_view arguments[]{places, live};
            c.ui->text(c.ui->user, StringView(c.text.Format("state.daily_chests",
                "Daily chests: {0} places, {1} in the world", arguments)));
            if (c.ui->button_enabled(c.ui->user,
                    StringView(c.text.Text("action.pick_daily_chests", "Open daily chests") + "##pick_daily"),
                    0, 0, !model->picking && model->dailyCandidates > 0)) {
                c.chestPickMap.store(0);
                c.dailyPickRequested.store(-1);
            }
        }

        if (model && (model->phase == Phase::Binding || model->phase == Phase::Scanning))
            c.ui->text(c.ui->user, StringView(c.text.Text("state.scanning", "Scanning map markers...")));
        if (model && model->phase == Phase::Unavailable) {
            c.ui->text(c.ui->user, StringView(c.text.Text("state.unavailable", "Map data unavailable")));
            if (!model->failure.empty()) {
                WrappedText(c, model->failure);
            }
        }

        c.ui->text(c.ui->user, StringView(c.text.Text("section.categories", "Categories")));
        if (model) {
            if (c.ui->begin_table(c.ui->user, StringView("map-markers-categories"), 3,
                    CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                std::size_t column = 0;
                for (const auto& kind : kKinds) {
                    if (column == 0) c.ui->table_next_row(c.ui->user);
                    c.ui->table_next_column(c.ui->user);
                    column = (column + 1) % 3;
                    const auto found = model->kinds.find(kind.type);
                    const auto count = found != model->kinds.end() ? found->second.count : 0;
                    const bool enabled = found == model->kinds.end() || found->second.enabled;
                    const auto name = c.text.Text(std::string("kind.") + kind.name, kind.label);
                    const auto number = std::to_string(count);
                    const auto label = c.text.Format("label.count", "{0} ({1})", std::array<std::string_view, 2>{name, number}) +
                        "##kind" + std::to_string(kind.type);
                    int on = enabled ? 1 : 0;
                    if (c.ui->checkbox(c.ui->user, StringView(label), &on)) {
                        c.settings.enabled[kind.type] = on;
                        c.settings.page = 0;
                        c.publishRequested.store(true);
                        c.saves.Queue(c.settings.to_json().dump());
                    }
                }
                c.ui->end_table(c.ui->user);
            }
        }

        // Whether only the map the player is in is listed.
        {
            int on = c.settings.currentMapOnly ? 1 : 0;
            if (c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.current_map",
                    "Only the map I am in")), &on)) {
                c.settings.currentMapOnly = on != 0;
                c.settings.page = 0;
                c.publishRequested.store(true);
                c.saves.Queue(c.settings.to_json().dump());
            }
        }

        // Whether only the goals that are not finished are listed.
        {
            int on = c.settings.hideDone ? 1 : 0;
            if (c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.hide_done",
                    "Only what is not finished")), &on)) {
                c.settings.hideDone = on != 0;
                c.settings.page = 0;
                c.publishRequested.store(true);
                c.saves.Queue(c.settings.to_json().dump());
            }
        }

        // The targets the player traces in the game.
        //
        // The game keeps the traced targets in several places, and the plugin
        // lists all of them, so every traced target can be reached.
        if (model && !model->traced.empty()) {
            const auto cell = [&](std::string_view text) {
                c.ui->table_next_column(c.ui->user);
                WrappedText(c, text);
            };
            if (c.ui->begin_table(c.ui->user, StringView("map-markers-traced"), 4,
                    CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                c.ui->table_next_row(c.ui->user);
                cell(c.text.Text("table.traced_name", "Traced target"));
                cell(c.text.Text("table.traced_source", "Kind"));
                cell(c.text.Text("table.position", "World coordinates"));
                cell(c.text.Text("table.action", "Action"));
                for (std::size_t index = 0; index < model->traced.size(); ++index) {
                    const auto& target = model->traced[index];
                    c.ui->table_next_row(c.ui->user);
                    cell(target.name.empty() ? std::string("-") : target.name);
                    cell(TracedSourceText(c.text, target.source));
                    cell(std::to_string(target.position[0]) + ", " +
                        std::to_string(target.position[1]) + ", " +
                        std::to_string(target.position[2]));
                    c.ui->table_next_column(c.ui->user);
                    const auto button = std::string(c.text.Text("action.teleport", "Teleport")) +
                        "##tracked" + std::to_string(index);
                    if (c.ui->button_enabled(c.ui->user, StringView(button), 0, 0,
                            target.hasPosition)) {
                        c.manualPosition.store({target.position[0], target.position[1],
                            target.position[2]});
                        c.manualTarget.store(0);
                        c.manualScene.store(target.sceneId);
                        c.manualRequested.store(true);
                    }
                }
                c.ui->end_table(c.ui->user);
            }
        }

        // The markers, grouped by the map they stand in, and by the kind they
        // belong to. The map the player is in comes first.
        if (model && !model->markers.empty()) {
            constexpr std::size_t pageSize = 100;
            const auto pageCount = (model->markers.size() + pageSize - 1) / pageSize;
            const auto oldPage = c.settings.page;
            c.settings.page = static_cast<std::uint32_t>(std::min<std::size_t>(c.settings.page, pageCount - 1));
            if (c.ui->button_enabled(c.ui->user,
                    StringView(c.text.Text("action.previous_page", "Previous") + "##previous_page"),
                    0, 0, c.settings.page > 0)) --c.settings.page;
            c.ui->same_line(c.ui->user, 0, 6);
            if (c.ui->button_enabled(c.ui->user,
                    StringView(c.text.Text("action.next_page", "Next") + "##next_page"),
                    0, 0, c.settings.page + 1 < pageCount)) ++c.settings.page;
            c.ui->same_line(c.ui->user, 0, 6);
            const auto pageText = std::to_string(c.settings.page + 1);
            const auto countText = std::to_string(pageCount);
            const auto totalText = std::to_string(model->markers.size());
            const std::string_view pageArgs[]{pageText, countText, totalText};
            c.ui->text(c.ui->user, StringView(c.text.Format("page.summary",
                "Page {0}/{1} ({2} markers)", pageArgs)));
            if (oldPage != c.settings.page) c.saves.Queue(c.settings.to_json().dump());
            const auto pageBegin = c.settings.page * pageSize;
            const auto pageEnd = std::min(model->markers.size(), pageBegin + pageSize);
            std::string previous;
            std::string previousArea;
            std::int32_t previousMap = -1;
            const auto cell = [&](std::string_view text) {
                c.ui->table_next_column(c.ui->user);
                WrappedText(c, text);
            };
            if (c.ui->begin_table(c.ui->user, StringView("map-markers-results"), 3,
                    CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                c.ui->table_next_row(c.ui->user);
                cell(c.text.Text("table.name", "Name"));
                cell(c.text.Text("table.position", "World coordinates"));
                cell(c.text.Text("table.action", "Action"));
                for (std::size_t index = pageBegin; index < pageEnd; ++index) {
                    const auto& marker = model->markers[index];
                    // The map and the area the marker stands in. They are the
                    // title of the rows that follow.
                    if (marker.mapId != previousMap || marker.area != previousArea) {
                        c.ui->table_next_row(c.ui->user);
                        const auto mapName = MapName(c.text, model->mapNames, marker.mapId);
                        std::string title = mapName.empty() ? std::to_string(marker.mapId)
                            : mapName;
                        if (!marker.area.empty()) title += " · " + marker.area;
                        cell(std::string(title));
                        cell("");
                        cell("");
                        previousMap = marker.mapId;
                        previousArea = marker.area;
                        previous.clear();
                    }
                    const Kind* entry = nullptr;
                    for (const auto& candidate : kKinds)
                        if (candidate.type == marker.kind) { entry = &candidate; break; }
                    const auto label = entry ? c.text.Text(std::string("kind.") + entry->name,
                        std::string(entry->label)) : std::to_string(marker.kind);
                    if (label != previous) {
                        c.ui->table_next_row(c.ui->user);
                        cell(label);
                        cell("");
                        cell("");
                        previous = label;
                    }
                    c.ui->table_next_row(c.ui->user);
                    std::string markerName = marker.name.empty() ? marker.area : marker.name;
                    if (marker.hasProgress && marker.complete)
                        markerName += " (" + c.text.Text("state.done", "done") + ")";
                    cell(markerName);
                    cell(std::to_string(marker.position.x) + ", " + std::to_string(marker.position.y) +
                        ", " + std::to_string(marker.position.z));
                    c.ui->table_next_column(c.ui->user);
                    const std::string button = std::string(c.text.Text("action.teleport", "Teleport")) +
                        "##teleport" + std::to_string(marker.mapId) + "_" +
                        std::to_string(marker.id) + "_" + std::to_string(marker.kind);
                    if (c.ui->button_enabled(c.ui->user, StringView(button), 0, 0, marker.hasPosition)) {
                        c.manualTarget.store(marker.id);
                        c.manualScene.store(marker.mapId);
                        c.manualPosition.store({marker.position.x, marker.position.y, marker.position.z});
                        c.manualRequested.store(true);
                    }
                    if (marker.kind == kChestKind && OpenableChest(marker.objectType)) {
                        c.ui->same_line(c.ui->user, 0, 6);
                        const std::string openButton = std::string(c.text.Text("action.open_chest", "Open")) +
                            "##open_chest" + std::to_string(marker.mapId) + "_" + std::to_string(marker.id);
                        if (c.ui->button_enabled(c.ui->user, StringView(openButton), 0, 0,
                                !model->picking && marker.hasPosition && !marker.complete)) {
                            c.chestPickMap.store(marker.mapId);
                            if (marker.daily) c.dailyPickRequested.store(marker.id);
                            else c.chestPickRequested.store(marker.id);
                        }
                    }
                }
                c.ui->end_table(c.ui->user);
            }
        }
        if (model) DrawEggs(c, *model);
    } catch (...) {}
}

void CABBIRD_CALL Update(void* raw, double delta) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (std::isfinite(delta) && delta > 0) c.elapsed += delta;
        if (c.publishRequested.exchange(false)) Publish(c);
        if (c.eggStopRequested.exchange(false)) {
            if (c.pickup.active) c.pickup.cancellationRequested = true;
            c.eggPickRequested.store(0);
            c.chestPickRequested.store(0);
            c.dailyPickRequested.store(0);
            c.chestPickMap.store(0);
            Publish(c);
        }
        if (c.command.exchange(static_cast<std::int32_t>(Command::None)) ==
            static_cast<std::int32_t>(Command::Scan)) {
            if (c.pickup.active) c.pickup.cancellationRequested = true;
            c.manualMove = {};
            c.phase_ = Phase::Binding;
            c.scanRetryAt = 0;
            ResetScan(c);
            c.markers_.clear();
            c.probeJson = Json::object();
            Publish(c);
        }
        // The host reloads a plugin without starting it again, so the scan
        // begins on the first frame that runs, not on the start.
        if (c.phase_ == Phase::Stopped) {
            c.phase_ = Phase::Binding;
            ResetScan(c);
            c.markers_.clear();
            c.probeJson = Json::object();
            if (c.core && c.core->log) {
                const std::string detail = "MapMarkers: the first frame, the scan begins";
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
            }
        }
        // The map is read when the player asks for it with the refresh
        // button, and once when the plugin starts. The traced targets are
        // read when the player asks for them.
        if (c.phase_ == Phase::Binding || c.phase_ == Phase::Scanning || c.tracedRequested.load() ||
            (c.phase_ == Phase::Ready && c.elapsed >= c.bagNextPoll) ||
            c.pickup.active || c.manualMove.active || c.manualRequested.load() ||
            c.eggPickRequested.load() || c.chestPickRequested.load() || c.dailyPickRequested.load() ||
            c.eggTeleportRequested.load()) {
            const auto status = c.il2cpp->with_runtime_v2(c.il2cpp->user, RuntimeWork, &c);
            if (!Succeeded(status)) {
                c.phase_ = Phase::Unavailable;
                c.pickup.active = false;
                c.manualMove = {};
                Publish(c);
                if (c.core && c.core->log) {
                    const std::string detail = "MapMarkers: the game's own code could not be reached, code " +
                        std::to_string(status.code);
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
                }
            }
        }
    } catch (...) {}
}

void CABBIRD_CALL Unload(void* raw) noexcept {
    try { delete static_cast<Context*>(raw); } catch (...) {}
}

const CabbirdPluginDescriptorV1 kDescriptor = {
    sizeof(CabbirdPluginDescriptorV1),
    CABBIRD_PLUGIN_API_V1_MAJOR,
    CABBIRD_PLUGIN_API_V1_MINOR,
    cabbird::sdk::StringView("carolbicsi.map-markers"),
    cabbird::sdk::StringView("Map Markers"),
    cabbird::sdk::StringView("CarolBicsi"),
    cabbird::sdk::StringView("1.4.1"),
    Load,
    Start,
    Stop,
    Unload,
    Update,
    Draw,
};

}  // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor))
        return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = kDescriptor;
    return {CABBIRD_STATUS_V1_OK, 0, {nullptr, 0}};
}
