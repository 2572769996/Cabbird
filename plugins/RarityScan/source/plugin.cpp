// RarityScan -- 只扫描指定稀有度的收集物，并给出单点传送。
//
// Derived from the Cabbird Collectibles plugin (AGPL-3.0-only, CabbirdAP/Cabbird).
// The catalogue and map-walk mechanics are reimplemented here without the
// Collectibles profile, without the reward-receipt hook and without any
// collection interaction: this plugin READS the game and MOVES the player.
//
// Why a separate plugin: Collectibles resolves a map object to a catalogue row
// through the object's spawner id, and a spawner may carry several catalogue
// rows. Collectibles refuses to guess in that case and drops the label, so every
// such target shows up as the generic "catalog collectible" row. This plugin
// keeps the candidate set, matches the rarity keywords against the localized
// category name and the localized item name, and only then keeps the target.

#include "cabbird/sdk/plugin.h"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/il2cpp.hpp"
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
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#define HAS_UI_FIELD(uiPtr, fieldName) \
    ((uiPtr) != nullptr && \
     (uiPtr)->struct_size >= offsetof(CabbirdUiServiceV1, fieldName) + sizeof((uiPtr)->fieldName) && \
     (uiPtr)->fieldName != nullptr)

namespace {
using namespace cabbird::sdk;
using Runtime = il2cpp::Context;
using Object = CabbirdIl2CppObjectV1;
using Class = CabbirdIl2CppClassV1;
using Method = CabbirdMethodInfoV1;
using Field = CabbirdFieldInfoV1;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Vector3 { float x{}, y{}, z{}; };

struct MapMemberPoint {
    std::int32_t petId{};
    Vector3 position{};
};

constexpr auto kConfig = "settings";
constexpr auto kDefaultKeywords = "\xe6\x98\x9f\xe5\xbd\xa9,\xe5\xbc\x82\xe8\x89\xb2,\xe9\x97\xaa\xe5\x85\x89,\xe5\xa5\x87\xe6\xb3\xa2"; // 星彩,异色,闪光,奇波
constexpr auto kSchema = R"({"type":"object","required":["keywords"],"additionalProperties":false,"properties":{"keywords":{"type":"string","minLength":1,"maxLength":255},"page":{"type":"integer","minimum":0,"maximum":1000000},"collectibles":{"type":"integer","minimum":0,"maximum":1},"categories":{"type":"array","items":{"type":"integer","minimum":0,"maximum":5},"maxItems":16},"showTaken":{"type":"integer","minimum":0,"maximum":1},"nameFilter":{"type":"string","maxLength":128},"currentMapOnly":{"type":"integer","minimum":0,"maximum":1},"showOtherMaps":{"type":"integer","minimum":0,"maximum":1},"states":{"type":"array","items":{"type":"string","maxLength":64},"maxItems":8},"sources":{"type":"array","items":{"type":"string","maxLength":64},"maxItems":8},"maps":{"type":"array","items":{"type":"integer","minimum":0,"maximum":999},"maxItems":8},"progress":{"type":"array","items":{"type":"integer","minimum":0,"maximum":2},"maxItems":3},"preferUnowned":{"type":"integer","minimum":0,"maximum":1},"netLog":{"type":"integer","minimum":0,"maximum":1},"scanKey":{"type":"integer","minimum":0,"maximum":255}}})";

// EMonsterSpecialType has six values. The filter offers one category each.
constexpr std::int32_t kRarityCount = 6;

CabbirdStatusV1 Status(std::uint32_t code) { return {code, 0, {nullptr, 0}}; }

// ---------------------------------------------------------------------------
// Managed shapes
// ---------------------------------------------------------------------------

constexpr auto kWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
constexpr auto kScene = "Azur.Gameplay.World.Service.SceneService";
constexpr auto kMapService = "Azur.Gameplay.World.Service.Map.MapService";
constexpr auto kLocalMap = "Azur.Gameplay.World.Service.Map.LocalMap";
constexpr auto kServerMap = "Azur.Gameplay.World.Service.Map.ServerMap";
constexpr auto kMapManager = "Azur.Gameplay.World.WorldMapMgr";
constexpr auto kObjectType = "Lens.Gameplay.Modules.Azur.EWorldObjectType";
constexpr auto kLangString = "Lens.Gameplay.Modules.BigWorld.Config.LangString";
constexpr auto kList = "System.Collections.Generic.List<System.Int32>";

// Object-type enum members, as they appear in the game's metadata. The whole
// enum is walked because the pet kinds are not known ahead of time: the sync
// data of a map object tells whether it is a pet group at all.
inline const char* const kKindCandidates[] = {
    "None", "Npc", "NpcKiBo", "Item", "Environment", "BreakableItem", "PuzzleItem",
    "RepairItem", "VehicleItem", "PlatformItem", "MoveVehicleItem", "PuzzleChestItem",
    "RepairVehicleItem", "TransferPointSmall", "TransferPointSecondary", "TransferMargin",
    "STP", "Chest", "KiboEgg", "ChestWooden", "ChestSilver", "ChestIron", "ChestGold",
    "PlayableBreakableItem", "Oculus", "FixedEnemies", "RandomEnemies", "ChestEnemies",
    "AffixBoss", "CollisionAirWall", "CommonAirWall", "LocalWeatherTrigger", "AreaBuffTrigger",
    "DungeonBgmPlayer", "AudioTriggerArea", "AreaTrigger", "AutoTrigger", "AreaTriggerWorldMap",
    "Playable", "EMP", "PopperPartySkillCard", "PopperPartyBow", "PopperPartyRotatingFan",
    "PopperPartySpringPunch", "PopperPartyUpdraft", "PopperPartySpeedFlower", "PopperPartySpeedEffect",
    "PopperPartyVoltDoll", "PopperPartyStunEffect", "PopperPartyLavaArmadillo",
    "PopperPartyWildBoarBoss", "BounceItem", "PetPuzzleAttrItem", "PetPuzzleTalkItem", "Wumi",
    "GuideNavigator", "HomeTypeStart", "HomeBarrier", "HomeTerrain", "HomePet", "HomeStrollRole",
    "HomeDormRole", "HomeDormFurniture", "SystemTypeStart", "SuYaDungeonEntry", "WorkingPoint",
    "DungeonTransfer", "DungeonRewardPoint", "DungeonFallBox", "DungeonMonitorPoint",
    "StochasticTaskArea", "WeeklyBossEntrance", "FishingPoint", "WildBuffPoint", "NestCoopPoint",
    "KiboArea", "ActiveDoor", "RebornDoor",
};

// Classes whose accessors decide how a rarity is read. Their method
// signatures are dumped so the exact getter names are known.
struct ClassProbe { const char* namespaze; const char* name; };
inline const ClassProbe kClassProbes[] = {
    {"Azur.Gameplay.Table", "TDWorldmap"},
    {"Azur.Gameplay.Table", "TDWorldCollecting"},
    {"Azur.Gameplay.Table", "TDWorldCollectingType"},
    {"Azur.Gameplay.Table", "TDPet"},
    {"Azur.Gameplay.Table", "TDPetRare"},
    {"Azur.Gameplay.Table", "TDPetColor"},
    {"Azur.Gameplay.Table", "TDPetGrade"},
    {"Lens.Gameplay.UI", "StoreManager"},
    {"Lens.Gameplay.UI", "PetStore"},
    {"Lens.Gameplay.UI", "PetData"},
    {"Lens.Gameplay.UI", "MapStore"},
    {"Lens.Gameplay.UI", "BaseStore"},
    {"Azur.Gameplay.Table", "TDPetSkin"},
    {"Azur.Gameplay.Table", "TDEnemy"},
    {"Azur.Gameplay.Table", "TDEnemyPack"},
    {"Azur.Gameplay.Table", "TDEnemyGroup"},
    {"Azur.Gameplay.Table", "TDWorldEnemyGroup"},
    {"Azur.Gameplay.Table", "TDPetTable"},
    {"Azur.Gameplay.Table", "TDEnemyTable"},
    {"Azur.Gameplay.Table", "TDEnemyPackTable"},
    {"Azur.Gameplay.Table", "TDPetSpecial"},
    {"Azur.Gameplay.Table", "TDPetRace"},
    {"Azur.Gameplay.Table", "TDPetFeature"},
    {"Azur.Gameplay.Table", "TDPetDna"},
    {"Azur.Gameplay.Table", "TDPetDnagrade"},
    {"Azur.Gameplay.Table", "TDPetCatchitem"},
    {"Azur.Gameplay.Table", "TDPetCatchitemWorld"},
    {"Azur.Gameplay.Table", "TDPetCatchFactor"},
    {"Lens.Gameplay.Modules.Azur", "EWorldObjectType"},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld"},
    {"Azur.Gameplay.World.WorldInteract", "WorldInteractObject"},
    {"Azur.Gameplay.Units.World", "WorldUnit"},
    {"Lens.Gameplay.Modules.BigWorld", "WorldEntity"},
    {"Azur.Gameplay.Core.Table", "TableMgr"},
};

enum class Call : std::size_t {
    World, WorldId, Scene, MapManager, Prepared, Objects, Position, Completion,
    MapRow, MapSpawner, MapPosition, MapExpandId, CollectId, CollectType, CollectName, CollectSpawners,
    CategoryId, CategoryName, CategoryShow, LangValue, TableReady, ServerData, Count
};

struct Shape {
    const char* namespaze;
    const char* klass;
    const char* method;
    const char* result;
    bool isStatic{};
    std::initializer_list<const char*> parameters;
};

inline const Shape kShapes[] = {
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_Instance", kWorld, true, {}},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_CurWorldId", "System.Int32", false, {}},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_service", kScene, true, {}},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_WorldMapMgr", kMapManager, true, {}},
    {"Azur.Gameplay.World.Service.Map", "MapService", "get_IsScenePrepared", "System.Boolean", false, {}},
    {"Azur.Gameplay.World.Service.Map", "LocalMap", "GetObjectsIdByType", kList, false, {kObjectType}},
    {"Azur.Gameplay.World", "WorldMapMgr", "GetWorldMapCreatePos", "System.Boolean", false, {"System.Int32", "UnityEngine.Vector3&"}},
    {"Azur.Gameplay.World.Service.Map", "ServerMap", "GetObjectServerCompleteState", "Azur.Gameplay.World.Service.Map.EObjectServerCompleteState", false, {"System.Int32"}},
    {"Azur.Gameplay.Table", "TDWorldmapTable", "GetData", "Azur.Gameplay.Table.TDWorldmap", true, {"System.Int32", "System.Int32"}},
    {"Azur.Gameplay.Table", "TDWorldmap", "get_spawnerId", "System.Int32", false, {}},
    // The position the static map table holds for the object. It is the spot
    // the big map puts its icon on.
    {"Azur.Gameplay.Table", "TDWorldmap", "get_Position", "UnityEngine.Vector3", false, {}},
    // The id of the group's configuration, which names the pets in it.
    {"Azur.Gameplay.Table", "TDWorldmap", "get_expandId", "System.Int32", false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollecting", "get_id", "System.Int32", false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollecting", "get_type", "System.Int32", false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollecting", "get_name", kLangString, false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollecting", "get_spawnerId", kList, false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollectingType", "get_id", "System.Int32", false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollectingType", "get_name", kLangString, false, {}},
    {"Azur.Gameplay.Table", "TDWorldCollectingType", "get_show", "System.Int32", false, {}},
    {"Lens.Gameplay.Modules.BigWorld.Config", "LangString", "get_value", "System.String", false, {}},
    {"Azur.Gameplay.Core.Table", "TableMgr", "TableLoadReady", "System.Boolean", true, {}},
    // The server-authoritative state of one map object. The rarity roll of a
    // wild pet lives in the sync data this returns.
    {"Azur.Gameplay.World.Service.Map", "MapService", "GetServerData",
        "Azur.Gameplay.World.Service.Map.ObjectServerData", false, {"System.Int32"}},
};
static_assert(std::size(kShapes) == static_cast<std::size_t>(Call::Count));

// ---------------------------------------------------------------------------
// IL2CPP helpers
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

inline const Method* Member(const Runtime& runtime, Object* object, const char* name,
    std::initializer_list<const char*> parameters, std::string_view result = {}) {
    if (!object) return nullptr;
    const auto* method = runtime.FindMethodBySignature(runtime.Functions().il2cpp_object_get_class(object), name, parameters);
    if (!method) return nullptr;
    if (!result.empty() && runtime.TypeName(runtime.Functions().il2cpp_method_get_return_type(method)) != result) return nullptr;
    std::uint32_t implementation{};
    return (runtime.Functions().il2cpp_method_get_flags(method, &implementation) & 0x10u) == 0 ? method : nullptr;
}

inline bool StructInvoke(const Runtime& runtime, const Method* method, Object* boxed, Object*& output) {
    auto* receiver = boxed ? runtime.Functions().il2cpp_object_unbox(boxed) : nullptr;
    return receiver && Invoke(runtime, method, reinterpret_cast<Object*>(receiver), nullptr, output);
}

template <class T>
bool StructValue(const Runtime& runtime, const Method* method, Object* boxed, T& output) {
    auto* receiver = boxed ? runtime.Functions().il2cpp_object_unbox(boxed) : nullptr;
    return receiver && Value(runtime, method, reinterpret_cast<Object*>(receiver), nullptr, output);
}

class Root final {
public:
    Root(const Runtime& runtime, Object* object)
        : api_(runtime.Functions()), handle_(object ? api_.il2cpp_gchandle_new(object, false) : nullptr) {}
    ~Root() { if (handle_) api_.il2cpp_gchandle_free(handle_); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
    Object* get() const { return handle_ ? api_.il2cpp_gchandle_get_target(handle_) : nullptr; }
private:
    const CabbirdIl2CppApiV1& api_;
    CabbirdIl2CppGCHandleV1 handle_{};
};

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

struct Settings {
    std::string keywords{kDefaultKeywords};
    std::uint32_t page{};
    // The collectible catalogue is a second, independent scan. It is off by
    // default: the pet rarity scan does not need it, and it is the expensive one.
    int collectibles{0};
    // Enabled rarity categories (EMonsterSpecialType values). Empty means
    // "every category", the same convention the Collectibles plugin uses.
    std::vector<std::int32_t> categories;
    // The pets the server has marked as taken are hidden by default: a pet
    // that was caught is not something to walk to again.
    int showTaken{0};
    // Only the pets of the map the player is standing in. The other maps have
    // their own coordinates, so their pets cannot be walked to from here.
    int currentMapOnly{1};
    // Show the pets of the other maps as well. Their coordinates are right,
    // so they can be walked to as well.
    int showOtherMaps{1};
    // A search over the pet names. Empty means every pet is listed.
    std::string nameFilter;
    std::vector<std::string> states;
    std::vector<std::string> sources;
    std::vector<std::int32_t> maps;
    std::vector<std::int32_t> progress;
    int preferUnowned{0};
    int netLog{0};
    std::uint32_t scanKey{0};
    bool operator==(const Settings&) const = default;
};

void to_json(Json& j, const Settings& s) {
    j = {{"keywords", s.keywords}, {"page", s.page}, {"collectibles", s.collectibles},
        {"categories", s.categories}, {"showTaken", s.showTaken}, {"nameFilter", s.nameFilter},
        {"currentMapOnly", s.currentMapOnly}, {"showOtherMaps", s.showOtherMaps},
        {"states", s.states}, {"sources", s.sources}, {"maps", s.maps}, {"progress", s.progress},
        {"preferUnowned", s.preferUnowned}, {"netLog", s.netLog}, {"scanKey", s.scanKey}};
}

template <typename T>
void ReadBoundedArray(const Json& j, const char* key, std::vector<T>& out, std::size_t max) {
    out.clear();
    const auto found = j.find(key);
    if (found == j.end() || !found->is_array()) return;
    for (const auto& value : *found) {
        if (out.size() >= max) break;
        if constexpr (std::is_same_v<T, std::string>) {
            if (value.is_string() && value.get_ref<const std::string&>().size() <= 64)
                out.push_back(value.get<std::string>());
        } else if (value.is_number_integer()) {
            out.push_back(value.get<T>());
        }
    }
}

void from_json(const Json& j, Settings& s) {
    s.keywords = j.value("keywords", std::string(kDefaultKeywords));
    s.page = j.value("page", 0u);
    s.collectibles = j.value("collectibles", 0);
    s.showTaken = j.value("showTaken", 0);
    s.nameFilter = j.value("nameFilter", std::string());
    s.currentMapOnly = j.value("currentMapOnly", 1);
    s.showOtherMaps = j.value("showOtherMaps", 1);
    s.preferUnowned = j.value("preferUnowned", 0);
    s.netLog = j.value("netLog", 0);
    s.scanKey = j.value("scanKey", 0u);
    ReadBoundedArray(j, "states", s.states, 8);
    ReadBoundedArray(j, "sources", s.sources, 8);
    ReadBoundedArray(j, "maps", s.maps, 8);
    ReadBoundedArray(j, "progress", s.progress, 3);
    s.categories.clear();
    if (const auto found = j.find("categories"); found != j.end() && found->is_array())
        for (const auto& id : *found)
            if (id.is_number_integer()) {
                const auto value = id.get<std::int32_t>();
                if (value >= 0 && value < kRarityCount) s.categories.push_back(value);
            }
}
bool Valid(const Settings& s) {
    return !s.keywords.empty() && s.keywords.size() <= 255 && s.page <= 1000000 &&
        (s.collectibles == 0 || s.collectibles == 1) && s.categories.size() <= 16 &&
        (s.showTaken == 0 || s.showTaken == 1) && s.nameFilter.size() <= 128 &&
        (s.currentMapOnly == 0 || s.currentMapOnly == 1) &&
        (s.showOtherMaps == 0 || s.showOtherMaps == 1) &&
        (s.preferUnowned == 0 || s.preferUnowned == 1) &&
        (s.netLog == 0 || s.netLog == 1) && s.scanKey <= 255;
}

// The pinyin of the characters the pet names use.
//
// The overlay does not take Chinese input on every machine, so a search in
// pinyin has to work: "xiao" finds 小浮蝶 and "xfd" finds it as well. The
// game offers no pinyin index, so the table is part of the plugin. The names
// are few and they do not change, so the table covers all of them.
struct PinyinEntry {
    const char* hanzi;
    char initial;
    const char* full;
};
inline const PinyinEntry kPinyin[] = {
    {"\u62c9", 'l', "la"},
    {"\u52a0", 'j', "jia"},
    {"\u91ce", 'y', "ye"},
    {"\u732a", 'z', "zhu"},
    {"\u7ea2", 'h', "hong"},
    {"\u5b9d", 'b', "bao"},
    {"\u866b", 'c', "chong"},
    {"\u5c0f", 'x', "xiao"},
    {"\u96ea", 'x', "xue"},
    {"\u72fc", 'l', "lang"},
    {"\u874e", 'x', "xie"},
    {"\u87af", 'a', "ao"},
    {"\u66b4", 'b', "bao"},
    {"\u5f92", 't', "tu"},
    {"\u5154", 't', "tu"},
    {"\u8033", 'e', "er"},
    {"\u9cd0", 'y', "yao"},
    {"\u98ce", 'f', "feng"},
    {"\u526a", 'j', "jian"},
    {"\u9e70", 'y', "ying"},
    {"\u8c1c", 'm', "mi"},
    {"\u8513", 'm', "man"},
    {"\u7075", 'l', "ling"},
    {"\u5076", 'o', "ou"},
    {"\u6eda", 'g', "gun"},
    {"\u5730", 'd', "di"},
    {"\u72b0", 'q', "qiu"},
    {"\u7130", 'y', "yan"},
    {"\u7fce", 'l', "ling"},
    {"\u9f99", 'l', "long"},
    {"\u5384", 'e', "e"},
    {"\u5352", 'z', "zu"},
    {"\u675c", 'd', "du"},
    {"\u561f", 'd', "du"},
    {"\u565c", 'l', "lu"},
    {"\u5c3e", 'w', "wei"},
    {"\u706b", 'h', "huo"},
    {"\u7f8a", 'y', "yang"},
    {"\u51b0", 'b', "bing"},
    {"\u8fc5", 'x', "xun"},
    {"\u9eef", 'a', "an"},
    {"\u94c1", 't', "tie"},
    {"\u7403", 'q', "qiu"},
    {"\u8725", 'x', "xi"},
    {"\u4e09", 's', "san"},
    {"\u89d2", 'j', "jiao"},
    {"\u6597", 'd', "dou"},
    {"\u79cb", 'q', "qiu"},
    {"\u65e5", 'r', "ri"},
    {"\u5b88", 's', "shou"},
    {"\u671b", 'w', "wang"},
    {"\u8005", 'z', "zhe"},
    {"\u5ca9", 'y', "yan"},
    {"\u7532", 'j', "jia"},
    {"\u96f7", 'l', "lei"},
    {"\u51a0", 'g', "guan"},
    {"\u7266", 'm', "mao"},
    {"\u7535", 'd', "dian"},
    {"\u97f3", 'y', "yin"},
    {"\u82b1", 'h', "hua"},
    {"\u563b", 'x', "xi"},
    {"\u54c8", 'h', "ha"},
    {"\u8760", 'f', "fu"},
    {"\u76ee", 'm', "mu"},
    {"\u7ed2", 'r', "rong"},
    {"\u68ee", 's', "sen"},
    {"\u5883", 'j', "jing"},
    {"\u9e7f", 'l', "lu"},
    {"\u94bb", 'z', "zuan"},
    {"\u5c71", 's', "shan"},
    {"\u73af", 'h', "huan"},
    {"\u7334", 'h', "hou"},
    {"\u5c9a", 'l', "lan"},
    {"\u66ae", 'm', "mu"},
    {"\u9e2e", 'x', "xiao"},
    {"\u6d6e", 'f', "fu"},
    {"\u8776", 'd', "die"},
    {"\u722a", 'z', "zhua"},
    {"\u63a0", 'l', "lue"},
    {"\u593a", 'd', "duo"},
    {"\u70c8", 'l', "lie"},
    {"\u8c79", 'b', "bao"},
    {"\u5fc3", 'x', "xin"},
    {"\u5e03", 'b', "bu"},
    {"\u91cc", 'l', "li"},
    {"\u5c3c", 'n', "ni"},
    {"\u708e", 'y', "yan"},
    {"\u9b03", 'z', "zong"},
    {"\u9738", 'b', "ba"},
    {"\u4e3b", 'z', "zhu"},
    {"\u67ef", 'k', "ke"},
    {"\u745e", 'r', "rui"},
    {"\u590f", 'x', "xia"},
    {"\u963f", 'a', "a"},
    {"\u739b", 'm', "ma"},
    {"\u5c14", 'e', "er"},
    {"\u8482", 'd', "di"},
    {"\u4e9a", 'y', "ya"},
    {"\u84dd", 'l', "lan"},
    {"\u7fbd", 'y', "yu"},
    {"\u897f", 'x', "xi"},
    {"\u683c", 'g', "ge"},
    {"\u6676", 'j', "jing"},
    {"\u523a", 'c', "ci"},
    {"\u9762", 'm', "mian"},
    {"\u608d", 'h', "han"},
    {"\u730e", 'l', "lie"},
    {"\u71c3", 'r', "ran"},
    {"\u72c2", 'k', "kuang"},
    {"\u9ca8", 's', "sha"},
    {"\u5229", 'l', "li"},
    {"\u7259", 'y', "ya"},
    {"\u864e", 'h', "hu"},
    {"\u6697", 'a', "an"},
    {"\u591c", 'y', "ye"},
    {"\u5f69", 'c', "cai"},
    {"\u5de8", 'j', "ju"},
    {"\u51f6", 'x', "xiong"},
    {"\u9e1f", 'n', "niao"},
    {"\u661f", 'x', "xing"},
    {"\u4e91", 'y', "yun"},
    {"\u4f0a", 'y', "yi"},
    {"\u6b27", 'o', "ou"},
    {"\u5bab", 'g', "gong"},
    {"\u62a4", 'h', "hu"},
    {"\u54e8", 's', "shao"},
    {"\u536b", 'w', "wei"},
    {"\u602f", 'q', "qie"},
    {"\u5f71", 'y', "ying"},
    {"\u4e4b", 'z', "zhi"},
    {"\u7ffc", 'y', "yi"},
    {"\u96c0", 'q', "que"},
    {"\u83c7", 'g', "gu"},
    {"\u83dc", 'c', "cai"},
    {"\u9e21", 'j', "ji"},
    {"\u9ec4", 'h', "huang"},
    {"\u6bd4", 'b', "bi"},
    {"\u86d9", 'w', "wa"},
    {"\u8424", 'y', "ying"},
    {"\u6728", 'm', "mu"},
    {"\u82de", 'b', "bao"},
    {"\u677e", 's', "song"},
    {"\u58eb", 's', "shi"},
    {"\u80c6", 'd', "dan"},
    {"\u7684", 'd', "de"},
    {"\u8d64", 'c', "chi"},
    {"\u56e2", 't', "tuan"},
    {"\u6210", 'c', "cheng"},
    {"\u5458", 'y', "yuan"},
    {"\u57c3", 'a', "ai"},
    {"\u5947", 'q', "qi"},
    {"\u5965", 'a', "ao"},
    {"\u6e90", 'y', "yuan"},
    {"\u5343", 'q', "qian"},
    {"\u4ee3", 'd', "dai"},
    {"\u6c34", 's', "shui"},
    {"\u4e50", 'l', "le"},
    {"\u8fa3", 'l', "la"},
    {"\u843d", 'l', "luo"},
    {"\u732b", 'm', "mao"},
    {"\u82d7", 'm', "miao"},
    {"\u4f36", 'l', "ling"},
    {"\u591a", 'd', "duo"},
    {"\u6735", 'd', "duo"},
    {"\u9ed1", 'h', "hei"},
    {"\u767d", 'b', "bai"},
    {"\u98de", 'f', "fei"},
    {"\u4ed4", 'z', "zai"},
    {"\u8036", 'y', "ye"},
    {"\u7f57", 'l', "luo"},
    {"\u8fbe", 'd', "da"},
    {"\u53e4", 'g', "gu"},
    {"\u529b", 'l', "li"},
    {"\u7a7f", 'c', "chuan"},
    {"\u67d4", 'r', "rou"},
    {"\u65cb", 'x', "xuan"},
    {"\u9a6e", 't', "tuo"},
    {"\u849c", 's', "suan"},
    {"\u53f6", 'y', "ye"},
    {"\u9a7c", 't', "tuo"},
    {"\u5145", 'c', "chong"},
    {"\u6ee1", 'm', "man"},
    {"\u6028", 'y', "yuan"},
    {"\u6c14", 'q', "qi"},
    {"\u7206", 'b', "bao"},
    {"\u9f20", 's', "shu"},
    {"\u7b11", 'x', "xiao"},
    {"\u6c50", 'x', "xi"},
    {"\u7c92", 'l', "li"},
    {"\u624e", 'z', "zha"},
    {"\u5fb7", 'd', "de"},
    {"\u7194", 'r', "rong"},
    {"\u96fe", 'w', "wu"},
    {"\u8fdb", 'j', "jin"},
    {"\u5316", 'h', "hua"},
    {"\u6559", 'j', "jiao"},
    {"\u6d3e", 'p', "pai"},
    {"\u5973", 'n', "nv"},
    {"\u796d", 'j', "ji"},
    {"\u53f8", 's', "si"},
    {"\u5e7b", 'h', "huan"},
    {"\u65ad", 'd', "duan"},
    {"\u517d", 's', "shou"},
    {"\u7c98", 'z', "zhan"},
    {"\u76fe", 'd', "dun"},
    {"\u5e15", 'p', "pa"},
    {"\u83ab", 'm', "mo"},
    {"\u5575", 'b', "bo"},
    {"\u4e01", 'd', "ding"},
    {"\u4fe1", 'x', "xin"},
    {"\u8338", 'r', "rong"},
    {"\u6469", 'm', "mo"},
    {"\u7a7a", 'k', "kong"},
    {"\u547c", 'h', "hu"},
    {"\u59c6", 'm', "mu"},
    {"\u6797", 'l', "lin"},
    {"\u84ec", 'p', "peng"},
    {"\u95ea", 's', "shan"},
    {"\u55b5", 'm', "miao"},
    {"\u68d5", 'z', "zong"},
    {"\u707c", 'z', "zhuo"},
    {"\u515c", 'd', "dou"},
    {"\u957f", 'c', "chang"},
    {"\u557e", 'j', "jiu"},
    {"\u6912", 'j', "jiao"},
    {"\u52c7", 'y', "yong"},
    {"\u91cd", 'z', "zhong"},
    {"\u8e44", 't', "ti"},
    {"\u9c81", 'l', "lu"},
    {"\u8986", 'f', "fu"},
    {"\u567c", 'p', "pi"},
    {"\u556a", 'p', "pa"},
    {"\u666e", 'p', "pu"},
    {"\u9686", 'l', "long"},
    {"\u78d0", 'p', "pan"},
    {"\u5e93", 'k', "ku"},
    {"\u514b", 'k', "ke"},
    {"\u8df3", 't', "tiao"},
    {"\u7a3b", 'd', "dao"},
    {"\u8349", 'c', "cao"},
    {"\u4eba", 'r', "ren"},
    {"\u82bd", 'y', "ya"},
    {"\u72d0", 'h', "hu"},
    {"\u54a9", 'm', "mie"},
    {"\u55f7", 'a', "ao"},
    {"\u5927", 'd', "da"},
    {"\u738b", 'w', "wang"},
    {"\u549a", 'd', "dong"},
    {"\u731b", 'm', "meng"},
    {"\u5c16", 'j', "jian"},
    {"\u7a1a", 'z', "zhi"},
    {"\u8ff7", 'm', "mi"},
};
// The table as a map, built once.
const std::unordered_map<std::string, std::pair<char, std::string>>& PinyinTable() {
    static const std::unordered_map<std::string, std::pair<char, std::string>> table = [] {
        std::unordered_map<std::string, std::pair<char, std::string>> built;
        built.reserve(sizeof(kPinyin) / sizeof(kPinyin[0]));
        for (const auto& entry : kPinyin) {
            built.emplace(std::string(entry.hanzi),
                std::make_pair(entry.initial, std::string(entry.full)));
        }
        return built;
    }();
    return table;
}

// The pinyin of a name: the whole syllables and their initials. What is not a
// Chinese character is carried over as it is.
bool PinyinOf(const std::string& name, std::string& full, std::string& initials) {
    const auto& table = PinyinTable();
    bool found = false;
    for (std::size_t index = 0; index < name.size();) {
        const auto byte = static_cast<unsigned char>(name[index]);
        std::size_t length = 1;
        if ((byte & 0xE0u) == 0xC0u) length = 2;
        else if ((byte & 0xF0u) == 0xE0u) length = 3;
        else if ((byte & 0xF8u) == 0xF0u) length = 4;
        if (index + length > name.size()) break;
        const auto piece = name.substr(index, length);
        const auto entry = table.find(piece);
        if (entry != table.end()) {
            found = true;
            full += entry->second.second;
            initials += entry->second.first;
        } else {
            full += piece;
            initials += piece;
        }
        index += length;
    }
    return found;
}

// A search made of latin letters is a search in pinyin.
bool IsLatinSearch(const std::string& filter) {
    if (filter.empty()) return false;
    for (const auto character : filter) {
        const bool letter = (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z');
        if (!letter) return false;
    }
    return true;
}

// A name search matches a part of the pet's name. The text is UTF-8, so the
// comparison is a byte search: a Chinese character is three bytes, and a
// partial character never matches because both sides are whole characters.
//
// A search in latin letters is also matched against the pinyin of the name:
// the whole syllables and their initials.
bool NameMatches(const std::string& filter, const std::string& name) {
    if (filter.empty()) return true;
    if (name.empty()) return false;
    if (name.find(filter) != std::string::npos) return true;
    if (!IsLatinSearch(filter)) return false;
    std::string full, initials;
    if (!PinyinOf(name, full, initials)) return false;
    return full.find(filter) != std::string::npos ||
        initials.find(filter) != std::string::npos;
}

// A category is enabled when the set is empty (every category) or when it is
// listed.
bool RarityEnabled(const Settings& settings, std::int32_t rarity) {
    if (settings.categories.empty()) return true;
    return std::find(settings.categories.begin(), settings.categories.end(), rarity) != settings.categories.end();
}

std::vector<std::string> SplitKeywords(const std::string& text) {
    std::vector<std::string> out;
    std::string current;
    const auto flush = [&] {
        while (!current.empty() && (current.back() == ' ' || current.back() == '\t')) current.pop_back();
        if (!current.empty()) out.push_back(current);
        current.clear();
    };
    for (const char c : text) {
        if (c == ',' || c == ';' || c == '|' || c == '\n' || c == '\r' || c == '\t' || c == ' ') { flush(); continue; }
        // A full-width comma is three UTF-8 bytes; treat the byte 0xEF as the
        // separator start so the keyword list can be typed with Chinese punctuation.
        if (static_cast<unsigned char>(c) == 0xEF) { flush(); continue; }
        current.push_back(c);
    }
    flush();
    return out;
}

bool Contains(const std::string& haystack, const std::string& needle) {
    return !needle.empty() && haystack.find(needle) != std::string::npos;
}

bool Contains(const std::string& haystack, const std::vector<std::string>& needles) {
    for (const auto& needle : needles)
        if (Contains(haystack, needle)) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Catalogue
// ---------------------------------------------------------------------------

struct TypeRow {
    std::int32_t id{};
    std::int32_t show{};
    std::string name;
};

struct EntryRow {
    std::int32_t collectionId{};
    std::int32_t typeId{};
    std::string name;
    std::vector<std::int32_t> spawners;
};

struct Target {
    std::int32_t mapId{};
    std::int32_t objectId{};
    std::int32_t petId{};
    std::int32_t groupId{};
    // The world this target stands in. The game has several big maps and each
    // one has its own coordinates, so a pet of another world cannot be walked
    // to from here.
    std::int32_t worldId{};
    // The point on the big map the target stands on. The game travels to a
    // point, not to a place.
    std::int32_t pointId{};
    std::int32_t specialType{};
    std::int32_t specialValue{};
    std::int32_t colorfulId{};
    std::uint32_t caughtCount{}, caughtLimit{};
    double position[3]{};
    std::int32_t typeId{};
    std::string category;
    std::string name;
    // The bare name of the pet, without the ids that are shown next to it. It
    // is what a name search matches against.
    std::string petName;
    std::string rarity;
    std::string kind;
    std::string completion{"\u672a\u77e5"};
    bool matchedByType{true};
    // The live entity behind this target, when the game has it loaded. It is
    // the address of the pet's data object, and it is only good inside the
    // frame it was read in.
    std::uint64_t entityId{};
};

// EMonsterSpecialType: Normal, Color, Flash, FlashAndColor, Colorful,
// FlashAndColorful. The names are the game's own localized strings, found
// verbatim in the metadata: 普通奇波 / 异色奇波 / 闪光奇波 / 闪光异色奇波 /
// 星彩奇波 / 闪光星彩奇波.
std::string RarityLabel(std::int32_t specialType) {
    switch (specialType) {
        case 1: return "\u5f02\u8272\u5947\u6ce2";
        case 2: return "\u95ea\u5149\u5947\u6ce2";
        case 3: return "\u95ea\u5149\u5f02\u8272\u5947\u6ce2";
        case 4: return "\u661f\u5f69\u5947\u6ce2";
        case 5: return "\u95ea\u5149\u661f\u5f69\u5947\u6ce2";
        default: return "\u666e\u901a\u5947\u6ce2";
    }
}

// The rarity categories the filter offers, in the game's own order.
inline const char* const kRarityNames[kRarityCount] = {
    "\u666e\u901a\u5947\u6ce2", "\u5f02\u8272\u5947\u6ce2", "\u95ea\u5149\u5947\u6ce2", "\u95ea\u5149\u5f02\u8272\u5947\u6ce2", "\u661f\u5f69\u5947\u6ce2", "\u95ea\u5149\u661f\u5f69\u5947\u6ce2"};

// The catalogue stage walks the two game tables the Collectibles plugin reads:
//   TDWorldCollectingType  -> the rarity/category rows (id, show, localized name)
//   TDWorldCollecting      -> the item rows      (id, type, localized name, spawner ids)
// A spawner can carry several item rows, so the spawner index keeps every
// candidate instead of collapsing them: that is the difference between this
// plugin and Collectibles, which drops the label when the candidates disagree.
class Catalog final {
public:
    enum class Stage { Types, Collections, Done };

    void Begin(const std::vector<std::string>& keywords) {
        entries_.clear();
        types_.clear();
        matchedTypes_.clear();
        keywords_ = keywords;
        stage_ = Stage::Types;
        typeRows_ = collectionRows_ = missingNames_ = 0;
        typesReady_ = rowsReady_ = false;
        detail_.clear();
        current_ = EntryRow{};
        spawnerIndex_ = 0;
        spawnerCount_ = 0;
    }
    bool Pending() const { return stage_ != Stage::Done; }
    bool Ready() const { return rowsReady_; }
    std::size_t TypeCount() const { return types_.size(); }
    std::size_t EntryCount() const { return entries_.size(); }
    std::uint32_t TypeRows() const { return typeRows_; }
    std::uint32_t CollectionRows() const { return collectionRows_; }
    std::uint32_t MissingNames() const { return missingNames_; }
    const std::map<std::int32_t, TypeRow>& Types() const { return types_; }
    const std::map<std::int32_t, std::vector<EntryRow>>& Entries() const { return entries_; }
    std::string Detail() const { return detail_; }

    const std::vector<EntryRow>* Candidates(std::int32_t spawner) const {
        const auto found = entries_.find(spawner);
        return found == entries_.end() ? nullptr : &found->second;
    }

    void Step(const Runtime& runtime, const Method* const* methods) {
        langValue_ = methods[static_cast<std::size_t>(Call::LangValue)];
        tableReady_ = methods[static_cast<std::size_t>(Call::TableReady)];
        std::uint32_t budget = 32;
        while (budget && stage_ != Stage::Done) {
            if (spawnerHandle_) {
                auto* list = runtime.Functions().il2cpp_gchandle_get_target(spawnerHandle_);
                while (budget && spawnerIndex_ < spawnerCount_) {
                    auto index = spawnerIndex_++; --budget;
                    std::int32_t spawner{};
                    void* args[]{&index};
                    if (!Value(runtime, Member(runtime, list, "get_Item", {"System.Int32"}, "System.Int32"), list, args, spawner)) {
                        Stop(runtime, "spawner list invocation failed");
                        break;
                    }
                    if (spawner > 0) {
                        auto& bucket = entries_[spawner];
                        bucket.push_back(current_);
                        ++entriesBySpawner_;
                    }
                }
                if (spawnerHandle_ && spawnerIndex_ == spawnerCount_) {
                    runtime.Functions().il2cpp_gchandle_free(spawnerHandle_);
                    spawnerHandle_ = nullptr;
                }
                if (!budget || spawnerHandle_) continue;
            }
            const bool typeStage = stage_ == Stage::Types;
            const auto* tableName = typeStage ? "TDWorldCollectingTypeTable" : "TDWorldCollectingTable";
            const auto* rowType = typeStage ? "Azur.Gameplay.Table.TDWorldCollectingType" : "Azur.Gameplay.Table.TDWorldCollecting";
            if (!enumerator_) {
                auto* table = PreparedTable(runtime, tableName, methods[static_cast<std::size_t>(Call::TableReady)]);
                if (!table) { Stop(runtime, std::string(tableName) + " not prepared in memory: " + prepareFailure_); continue; }
                if (!StartEnumerator(runtime, table, rowType)) { Stop(runtime, std::string(tableName) + " enumerator unavailable"); continue; }
            }
            auto* iterator = runtime.Functions().il2cpp_gchandle_get_target(enumerator_);
            bool more{};
            if (!StructValue(runtime, move_, iterator, more)) { Stop(runtime, std::string(tableName) + " MoveNext failed"); continue; }
            if (!more) {
                if (typeStage) typesReady_ = true; else rowsReady_ = true;
                runtime.Functions().il2cpp_gchandle_free(enumerator_);
                enumerator_ = nullptr;
                stage_ = typeStage ? Stage::Collections : Stage::Done;
                continue;
            }
            --budget;
            Object* pair{};
            if (!StructInvoke(runtime, currentMethod_, runtime.Functions().il2cpp_gchandle_get_target(enumerator_), pair) || !pair) {
                Stop(runtime, "catalogue get_Current failed");
                continue;
            }
            Root pairRoot(runtime, pair);
            Object* row{};
            const auto* value = Member(runtime, pairRoot.get(), "get_Value", {}, rowType);
            if (!StructInvoke(runtime, value, pairRoot.get(), row) || !row) { Stop(runtime, "catalogue pair.get_Value failed"); continue; }
            Root rowRoot(runtime, row);
            if (typeStage) {
                std::int32_t id{}, show{};
                if (!StructValue(runtime, methods[static_cast<std::size_t>(Call::CategoryId)], rowRoot.get(), id) ||
                    !StructValue(runtime, methods[static_cast<std::size_t>(Call::CategoryShow)], rowRoot.get(), show)) {
                    Stop(runtime, "TDWorldCollectingType getters failed");
                    continue;
                }
                ++typeRows_;
                TypeRow entry;
                entry.id = id;
                entry.show = show;
                // Every type row is kept, including show == 0: a rarity that the
                // game hides from its own catalogue tab must still be findable.
                entry.name = RowName(runtime, rowRoot.get(), methods[static_cast<std::size_t>(Call::CategoryName)]);
                types_[id] = std::move(entry);
                // A category whose localized name carries a keyword is a rarity
                // hit; the item walk then only needs names for those types.
                if (Contains(types_[id].name, keywords_)) matchedTypes_.insert(id);
            } else {
                EntryRow entry;
                if (!StructValue(runtime, methods[static_cast<std::size_t>(Call::CollectId)], rowRoot.get(), entry.collectionId) ||
                    !StructValue(runtime, methods[static_cast<std::size_t>(Call::CollectType)], rowRoot.get(), entry.typeId)) {
                    Stop(runtime, "TDWorldCollecting getters failed");
                    continue;
                }
                ++collectionRows_;
                // Resolving a localized item name costs a language-table lookup.
                // When a category already carries the rarity, only those items
                // need a name; when no category matched, every item name has to
                // be read because the rarity may live on the item itself.
                const bool needName = matchedTypes_.empty() || matchedTypes_.contains(entry.typeId);
                entry.name = needName ? RowName(runtime, rowRoot.get(), methods[static_cast<std::size_t>(Call::CollectName)]) : std::string{};
                Object* list{};
                if (!StructInvoke(runtime, methods[static_cast<std::size_t>(Call::CollectSpawners)], rowRoot.get(), list)) {
                    Stop(runtime, "TDWorldCollecting.get_spawnerId failed");
                    continue;
                }
                if (!list) continue;
                Root listRoot(runtime, list);
                std::int32_t count{};
                if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count) || count < 0) {
                    Stop(runtime, "TDWorldCollecting spawner count failed");
                    continue;
                }
                spawnerHandle_ = runtime.Functions().il2cpp_gchandle_new(listRoot.get(), false);
                if (!spawnerHandle_) { Stop(runtime, "TDWorldCollecting spawner handle unavailable"); continue; }
                current_ = std::move(entry);
                spawnerIndex_ = 0;
                spawnerCount_ = count;
            }
        }
    }

private:
    static bool FieldObject(const Runtime& runtime, Object* object, const char* name, std::string_view type, Object*& output) {
        if (!object) return false;
        const auto& api = runtime.Functions();
        auto* field = runtime.FindField(api.il2cpp_object_get_class(object), name);
        if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != type || (api.il2cpp_field_get_flags(field) & 0x10u)) return false;
        api.il2cpp_field_get_value(object, field, &output);
        return true;
    }

    public: static Object* ExistingInstance(const Runtime& runtime, Class* klass, std::string_view type, const char* fieldName = "s_Instance") {
        if (!klass) return nullptr;
        const auto& api = runtime.Functions();
        auto* field = runtime.FindField(klass, fieldName);
        if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != type || (api.il2cpp_field_get_flags(field) & 0x10u) == 0) return nullptr;
        Object* instance{};
        api.il2cpp_field_static_get_value(field, &instance);
        return instance;
    }

    static bool MappedStream(const Runtime& runtime, Object* file) {
        if (!file) return false;
        const auto& api = runtime.Functions();
        if (runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(file))) != "Azur.Core.MMap.LittleEndianStream") return false;
        bool memory{};
        if (!Value(runtime, Member(runtime, file, "get_readFromMemory", {}, "System.Boolean"), file, nullptr, memory)) return false;
        if (memory) return true;
        Object* stream{};
        if (!FieldObject(runtime, file, "m_Stream", "System.IO.Stream", stream) || !stream ||
            runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(stream))) !=
                "System.IO.MemoryMappedFiles.MemoryMappedViewStream") return false;
        auto* open = runtime.FindField(api.il2cpp_object_get_class(stream), "_isOpen");
        if (!open || runtime.TypeName(api.il2cpp_field_get_type(open)) != "System.Boolean" ||
            (api.il2cpp_field_get_flags(open) & 0x10u)) return false;
        bool isOpen{};
        api.il2cpp_field_get_value(stream, open, &isOpen);
        return isOpen;
    }

    static bool MemoryReader(const Runtime& runtime, Object* reader) {
        if (!reader) return false;
        const auto& api = runtime.Functions();
        const auto type = runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(reader)));
        if (type == "Azur.Gameplay.Core.Table.DataStreamReaderXCData" || type == "Azur.Gameplay.Core.Table.DataStreamReaderTxt") return true;
        Object* file{};
        return type == "Azur.Gameplay.Core.Table.DataStreamReaderXCMMap" &&
            FieldObject(runtime, reader, "m_File", "Azur.Core.MMap.IMMapViewStream", file) && MappedStream(runtime, file);
    }

    static const Method* Static(const Runtime& runtime, Class* klass, const char* name,
        std::initializer_list<const char*> parameters, std::string_view result) {
        if (!klass) return nullptr;
        const auto* method = runtime.FindMethodBySignature(klass, name, parameters);
        std::uint32_t implementation{};
        return method && runtime.TypeName(runtime.Functions().il2cpp_method_get_return_type(method)) == result &&
            (runtime.Functions().il2cpp_method_get_flags(method, &implementation) & 0x10u) ? method : nullptr;
    }

    static Object* MappedTableReader(const Runtime& runtime, Class* manager, Object* key, bool language) {
        const auto& api = runtime.Functions();
        auto* instance = ExistingInstance(runtime, manager, "Azur.Gameplay.Core.Table.TableMgr", "p_instance");
        Object* stream{};
        if (!FieldObject(runtime, instance, "m_MMaptream", "Azur.Core.MMap.IMMapViewStream", stream) || !MappedStream(runtime, stream)) return nullptr;
        Object* languageTag{};
        if (language) {
            const auto* currentLanguage = Static(runtime,
                runtime.FindClassAnyImage("Lens.Gameplay.Managers.I18NManager", "I18NManager"),
                "get_CurLanguageTag", {}, "System.String");
            if (!Invoke(runtime, currentLanguage, nullptr, nullptr, languageTag) || !languageTag) return nullptr;
        }
        Root languageRoot(runtime, languageTag);
        Object* offset{};
        void* offsetArgs[]{key, languageRoot.get()};
        const auto* lookup = Static(runtime, manager, "GetTableOffset", {"System.String", "System.String"}, "System.Int32");
        if (!Invoke(runtime, lookup, nullptr, offsetArgs, offset) || !offset) return nullptr;
        Root offsetRoot(runtime, offset);
        const auto* value = static_cast<const std::int32_t*>(api.il2cpp_object_unbox(offsetRoot.get()));
        if (!value || *value <= 0) return nullptr;
        auto* objectClass = runtime.FindClassAnyImage("System", "Object");
        auto* readerClass = runtime.FindClassAnyImage("Azur.Gameplay.Core.Table", "DataStreamReaderXCMMap");
        if (!objectClass || !readerClass) return nullptr;
        Root objectType(runtime, api.il2cpp_type_get_object(api.il2cpp_class_get_type(objectClass)));
        Root readerType(runtime, api.il2cpp_type_get_object(api.il2cpp_class_get_type(readerClass)));
        std::int32_t length = 2;
        Object* arguments{};
        void* arrayArgs[]{objectType.get(), &length};
        const auto* createArray = Static(runtime, runtime.FindClassAnyImage("System", "Array"), "CreateInstance",
            {"System.Type", "System.Int32"}, "System.Array");
        if (!Invoke(runtime, createArray, nullptr, arrayArgs, arguments) || !arguments) return nullptr;
        Root argumentsRoot(runtime, arguments);
        const auto* set = Member(runtime, argumentsRoot.get(), "SetValue", {"System.Object", "System.Int32"}, "System.Void");
        Object* ignored{};
        std::int32_t index{};
        void* first[]{stream, &index};
        if (!Invoke(runtime, set, argumentsRoot.get(), first, ignored)) return nullptr;
        index = 1;
        void* second[]{offsetRoot.get(), &index};
        if (!Invoke(runtime, set, argumentsRoot.get(), second, ignored)) return nullptr;
        const auto* create = Static(runtime, runtime.FindClassAnyImage("System", "Activator"), "CreateInstance",
            {"System.Type", "System.Object[]"}, "System.Object");
        Object* reader{};
        void* args[]{readerType.get(), argumentsRoot.get()};
        if (!Invoke(runtime, create, nullptr, args, reader) || !reader) return nullptr;
        Root readerRoot(runtime, reader);
        return MemoryReader(runtime, readerRoot.get()) ? readerRoot.get() : nullptr;
    }

    public: static bool PreparedObject(const Runtime& runtime, Object* table, std::string_view keyType = "System.Int32", std::string* failure = nullptr) {
        const auto fail = [&](const char* reason) {
            if (failure) *failure = reason;
            return false;
        };
        Object *columns{}, *reader{}, *offsets{};
        if (!FieldObject(runtime, table, "m_ColOffsets", "System.Int32[]", columns) || !columns) return fail("m_ColOffsets unavailable");
        if (!FieldObject(runtime, table, "m_DataR", "Azur.Gameplay.Core.Table.IDataStreamReader", reader) || !MemoryReader(runtime, reader))
            return fail("m_DataR is not an open memory reader");
        bool hasIdList{};
        if (!Value(runtime, Member(runtime, reader, "get_hasIdList", {}, "System.Boolean"), reader, nullptr, hasIdList))
            return fail("IDataStreamReader.get_hasIdList failed");
        if (hasIdList) return true;
        const auto offsetType = "System.Collections.Generic.Dictionary<" + std::string(keyType) + ",System.Int32>";
        return (FieldObject(runtime, table, "m_DataOffset", offsetType, offsets) && offsets) ||
            fail("m_DataOffset unavailable for reader without ID list");
    }

    static bool CachedMemoryReader(const Runtime& runtime, const char* fieldName, Object* key) {
        if (!key) return false;
        const auto& api = runtime.Functions();
        auto* manager = runtime.FindClassAnyImage("Azur.Gameplay.Core.Table", "TableMgr");
        auto* field = manager ? runtime.FindField(manager, fieldName) : nullptr;
        if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) !=
                "System.Collections.Generic.Dictionary<System.String,Azur.Gameplay.Core.Table.IDataStreamReader>" ||
            (api.il2cpp_field_get_flags(field) & 0x10u) == 0) return false;
        Object* cache{};
        api.il2cpp_field_static_get_value(field, &cache);
        if (!cache) return false;
        Root cacheRoot(runtime, cache);
        Object* reader{};
        bool found{};
        void* args[]{key, &reader};
        const auto* lookup = Member(runtime, cacheRoot.get(), "TryGetValue",
            {"System.String", "Azur.Gameplay.Core.Table.IDataStreamReader&"}, "System.Boolean");
        if (!Value(runtime, lookup, cacheRoot.get(), args, found)) return false;
        if (found) return MemoryReader(runtime, reader);
        const bool language = std::strcmp(fieldName, "m_LangTableCacheDict") == 0;
        if (!language && std::strcmp(fieldName, "m_TableCacheDict") != 0) return false;
        reader = MappedTableReader(runtime, manager, key, language);
        if (!reader) return false;
        Root readerRoot(runtime, reader);
        Object* ignored{};
        void* addArgs[]{key, readerRoot.get()};
        return Invoke(runtime, Member(runtime, cacheRoot.get(), "Add",
            {"System.String", "Azur.Gameplay.Core.Table.IDataStreamReader"}, "System.Void"), cacheRoot.get(), addArgs, ignored);
    }

    Object* PreparedTable(const Runtime& runtime, const char* name, const Method* tableReady) {
        prepareFailure_.clear();
        const auto unavailable = [&](std::string reason) -> Object* {
            prepareFailure_ = std::move(reason);
            return nullptr;
        };
        const auto type = std::string("Azur.Gameplay.Table.") + name;
        auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", name);
        if (!klass) return unavailable("table class unavailable");
        auto* instance = ExistingInstance(runtime, klass, type);
        if (instance && PreparedObject(runtime, instance)) return instance;
        bool ready{};
        if (!Value(runtime, tableReady, nullptr, nullptr, ready) || !ready) return unavailable("TableMgr is not ready");
        const auto& api = runtime.Functions();
        const auto* key = std::strcmp(name, "TDWorldCollectingTypeTable") == 0 ? "world_collecting_type" : "world_collecting";
        Root keyRoot(runtime, api.il2cpp_string_new(key));
        if (!CachedMemoryReader(runtime, "m_TableCacheDict", keyRoot.get())) return unavailable("cached memory reader unavailable");
        const auto* get = runtime.FindMethodBySignature(klass, "GetInstance", {"System.Boolean"});
        std::uint32_t implementation{};
        if (!get || runtime.TypeName(api.il2cpp_method_get_return_type(get)) != type ||
            (api.il2cpp_method_get_flags(get, &implementation) & 0x10u) == 0)
            return unavailable("GetInstance shape mismatch");
        bool force{};
        void* args[]{&force};
        Object* result{};
        if (!Invoke(runtime, get, nullptr, args, result) || !result) return unavailable("GetInstance invocation failed");
        Root tableRoot(runtime, result);
        Object* iterator{};
        if (!Invoke(runtime, Member(runtime, tableRoot.get(), "GetEnumerator", {}), tableRoot.get(), nullptr, iterator) || !iterator)
            return unavailable("GetEnumerator invocation failed");
        std::string preparedFailure;
        if (!PreparedObject(runtime, tableRoot.get(), "System.Int32", &preparedFailure))
            return unavailable("cached table initialization: " + preparedFailure);
        return tableRoot.get();
    }

    bool StartEnumerator(const Runtime& runtime, Object* table, std::string_view rowType) {
        Object* object{};
        if (!Invoke(runtime, Member(runtime, table, "GetEnumerator", {}), table, nullptr, object) || !object) return false;
        Root root(runtime, object);
        const auto currentType = "System.Collections.Generic.KeyValuePair<System.Int32," + std::string(rowType) + '>';
        move_ = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
        currentMethod_ = Member(runtime, root.get(), "get_Current", {}, currentType);
        if (!move_ || !currentMethod_) return false;
        enumerator_ = runtime.Functions().il2cpp_gchandle_new(root.get(), false);
        return enumerator_ != nullptr;
    }

    std::string RowName(const Runtime& runtime, Object* row, const Method* getter) {
        Object* lang{};
        if (!getter || !StructInvoke(runtime, getter, row, lang) || !lang) { ++missingNames_; return {}; }
        Root root(runtime, lang);
        Object* group{};
        if (!FieldObject(runtime, root.get(), "group", "System.String", group) || !group) { ++missingNames_; return {}; }
        const auto name = runtime.ReadString(group, 256);
        if (!name || (!readyGroups_.contains(*name) && (absentGroups_.contains(*name) || !LanguageReady(runtime, group)))) {
            if (name) absentGroups_.insert(*name);
            ++missingNames_;
            return {};
        }
        readyGroups_.insert(*name);
        Object* text{};
        if (!Invoke(runtime, langValue_, root.get(), nullptr, text)) { ++missingNames_; return {}; }
        const auto value = runtime.ReadString(text, 1024);
        if (!value || value->empty()) { ++missingNames_; return {}; }
        return *value;
    }

    bool LanguageReady(const Runtime& runtime, Object* group) const {
        bool ready{};
        if (!Value(runtime, tableReady_, nullptr, nullptr, ready) || !ready) return false;
        auto* manager = ExistingInstance(runtime, runtime.FindClassAnyImage("Azur.Gameplay.Core.Table", "TableMgr"),
            "Azur.Gameplay.Core.Table.TableMgr", "p_instance");
        Object* tables{};
        if (!manager || !FieldObject(runtime, manager, "m_LangTables",
                "System.Collections.Generic.Dictionary<System.String,Azur.Gameplay.Table.TDLangCommonTable>", tables) || !tables)
            return false;
        Object* table{};
        bool found{};
        void* args[]{group, &table};
        const auto* lookup = Member(runtime, tables, "TryGetValue",
            {"System.String", "Azur.Gameplay.Table.TDLangCommonTable&"}, "System.Boolean");
        if (!Value(runtime, lookup, tables, args, found)) return false;
        if (!found || !table) return CachedMemoryReader(runtime, "m_LangTableCacheDict", group);
        auto* loaded = runtime.FindField(runtime.Functions().il2cpp_object_get_class(table), "m_IsLoaded");
        if (!loaded || runtime.TypeName(runtime.Functions().il2cpp_field_get_type(loaded)) != "System.Boolean" ||
            (runtime.Functions().il2cpp_field_get_flags(loaded) & 0x10u)) return false;
        bool isLoaded{};
        runtime.Functions().il2cpp_field_get_value(table, loaded, &isLoaded);
        return (isLoaded && PreparedObject(runtime, table, "System.Int64")) ||
            CachedMemoryReader(runtime, "m_LangTableCacheDict", group);
    }

    void Stop(const Runtime& runtime, std::string detail) {
        if (!detail_.empty()) detail_ += ';';
        detail_ += detail;
        if (enumerator_) { runtime.Functions().il2cpp_gchandle_free(enumerator_); enumerator_ = nullptr; }
        if (spawnerHandle_) { runtime.Functions().il2cpp_gchandle_free(spawnerHandle_); spawnerHandle_ = nullptr; }
        if (stage_ == Stage::Collections) entries_.clear();
        else types_.clear();
        stage_ = stage_ == Stage::Types ? Stage::Collections : Stage::Done;
    }

    Stage stage_{Stage::Done};
    const Method *move_{}, *currentMethod_{}, *langValue_{}, *tableReady_{};
    CabbirdIl2CppGCHandleV1 enumerator_{}, spawnerHandle_{};
    EntryRow current_;
    std::int32_t spawnerIndex_{}, spawnerCount_{};
    std::map<std::int32_t, TypeRow> types_;
    std::map<std::int32_t, std::vector<EntryRow>> entries_;
    std::unordered_set<std::int32_t> matchedTypes_;
    std::vector<std::string> keywords_;
    std::unordered_set<std::string> readyGroups_, absentGroups_;
    std::uint32_t typeRows_{}, collectionRows_{}, missingNames_{}, entriesBySpawner_{};
    bool typesReady_{}, rowsReady_{};
    std::string detail_, prepareFailure_;
};

// ---------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------

enum class Phase { Stopped, Binding, Catalogue, Scanning, Ready, Unavailable };
enum class Completion { Unknown, Incomplete, Complete };
enum class Command { None, Scan, Export, Query, ClearMap };

struct CategoryRow {
    std::int32_t id{};
    std::string label;
    std::uint32_t count{};
    bool operator==(const CategoryRow&) const = default;
};

// One pet name and how many of it the map holds. The names are listed so the
// player can pick one without having to type it: typing Chinese into the
// overlay is not always possible.
struct NameRow {
    std::string label;
    std::uint32_t count{};
    bool operator==(const NameRow&) const = default;
};

// One area of the map. The server sends an area's objects only once, so the
// coverage of every area is what tells the player where the map is still
// unknown.
struct AreaRow {
    std::int32_t sceneId{}, type{};
    std::int64_t areaId{};
    std::string kind;
    std::uint32_t total{}, known{}, unknown{};
    Vector3 center{};
    bool hasCenter{};
    // One object of this area the server has not told us about yet. The
    // sweep goes there, because that is where the missing data is.
    std::int32_t unknownObject{};
    Vector3 unknownPosition{};
    bool hasUnknown{};
    bool operator==(const AreaRow&) const = default;
};

struct Model {
    Phase phase{Phase::Stopped};
    std::string failure;
    std::vector<Target> targets;
    std::vector<CategoryRow> categories;
    std::vector<NameRow> names;
    // The map the player is standing in, and the maps that were scanned.
    std::int32_t worldId{};
    std::vector<std::int32_t> worldIds;
    // The name of the map the player is standing in.
    std::string worldName;
    std::uint32_t entities{}, matched{}, types{}, entries{};
    std::uint32_t typeRows{}, collectionRows{}, missingNames{};
    std::uint32_t remoteGroups{}, remoteRareGroups{}, storePets{}, mapIdCount{};
    std::uint32_t mapObjects{}, mapKnown{}, mapRare{};
    std::uint32_t rareTotal{}, rareTaken{};
    std::uint32_t mapDataGroups{}, mapDataWithPets{}, mapDataEmpty{};
    std::string mapDataDate;
    std::uint32_t petTotal{}, petKnown{};
    std::vector<AreaRow> areas{};
    std::vector<std::string> kindRows;
    bool operator==(const Model&) const = default;
};

// The map's node list, indexed by the object id it marks. A node carries the
// localized name and the position of the object, which is what a rare pet
// needs to show up in the list and to be teleported to.
struct MapNode {
    std::string name;
    Vector3 position{};
    bool hasPosition{};
    // The point on the big map. The game travels to a point of the map, so
    // this is what a travel needs.
    std::int32_t pointId{};
    // The group's own appearance roll, as the map reads it.
    std::int32_t specialType{}, specialIndex{}, color{}, colorful{};
    bool hasAppearance{};
};

// The layout of the game's own group appearance record.
struct GroupAppearance {
    std::int32_t specialIndex{};
    std::int32_t specialType{};
    std::int32_t color{};
    std::int32_t colorful{};
};

// The automatic sweep: the plugin walks the map on its own, because the
// server only sends an area's objects once and the map is too big to cover by
// hand.
enum class Sweep : std::uint8_t { Idle, Teleport, Wait, Scan };

struct SweepPoint {
    std::int64_t cellId{};
    double position[3]{};
};

// The rarities as three flags, the one shape both sides agree on.
struct RarityFlags {
    bool special{}, flash{}, color{};
};

// The rarities one pet was caught with. A pet can be caught more than once,
// with a different rarity each time, so every rarity is kept.
struct CaughtRarity {
    std::vector<RarityFlags> list;
    bool known{};
    bool Has(RarityFlags want) const {
        for (const auto& entry : list)
            if (entry.special == want.special && entry.flash == want.flash && entry.color == want.color)
                return true;
        return false;
    }
};

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    Localizer text;
    const CabbirdCoreServiceV1* core{};
    // The host's state directory for this plugin. It is the right place for
    // the accumulated list, because the host owns it and keeps it across
    // sessions. The host only answers this outside the game and render
    // callbacks, so it is read once while the plugin loads.
    const CabbirdPluginStateServiceV1* state{};
    std::wstring stateDirectory_;
    std::wstring pluginDirectory_;
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdConfigServiceV1* config{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdUnityPlayerServiceV1* player{};
    const CabbirdUnityPlayerTeleportServiceV1* teleport{};
    const CabbirdInputServiceV1* input{};
    ConfigSaveQueue saves;
    Settings settings;
    std::array<char, 256> keywordBuffer{};
    // The name the player searches for.
    std::array<char, 128> nameBuffer{};
    std::atomic<std::shared_ptr<const Settings>> options;
    std::atomic<std::shared_ptr<const Model>> model;
    std::atomic<Command> command{Command::None};
    std::atomic_bool clearMapRequested{false};
    CabbirdGenerationHandleV1 scanHotkey{};
    std::uint32_t captureTarget{};
    CabbirdInputSnapshotV1 captureInput{sizeof(CabbirdInputSnapshotV1)};
    bool hotkeyError{};
    // Set when the list has to be rebuilt because the search changed.
    // Whether the scan hit a fault and must not run again.
    bool faulted_{};
    std::atomic_bool publishRequested{false};
    // The names of the areas, by the scene they belong to. They tell the
    // maps apart, which the bare numbers of the world ids do not.
    std::map<std::int32_t, std::string> areaNames_;
    // The name of the map the player is in.
    std::string worldName_;
    std::atomic_bool manualRequested{false};
    std::atomic<std::int32_t> manualTarget{0};
    std::atomic_bool areaTeleportRequested{false};
    std::atomic<std::array<double, 3>> areaTeleport{{0.0, 0.0, 0.0}};
    std::atomic_bool exportRequested{false};
    CabbirdGenerationHandleV1 window{};
    Catalog catalog;
    std::array<const Method*, static_cast<std::size_t>(Call::Count)> methods_{};
    Field *mapField_{}, *localField_{}, *serverField_{}, *syncField_{}, *bornPositionField_{};
    std::int32_t worldId_{};
    std::int32_t completeState_{}, incompleteState_{};
    std::vector<std::int32_t> kinds_;
    std::vector<std::string> kindNames_;
    std::map<std::int32_t, std::uint32_t> kindCounts_;
    // The kinds that can hold a rare pet. The other kinds are the town's
    // ordinary npcs and chests: the server never tracks them one by one, so
    // they would never become known and they would keep the coverage from
    // ever reaching a hundred percent.
    bool IsPetKind(std::int32_t type) const {
        const auto name = kindNameFor(type);
        return name == "FixedEnemies" || name == "RandomEnemies" || name == "ChestEnemies";
    }

    // The name of an object type, by its enum value.
    std::string kindNameFor(std::int32_t type) const {
        for (std::size_t index = 0; index < kindNames_.size(); ++index)
            if (kinds_[index] == type) return kindNames_[index];
        return "object";
    }
    std::map<std::int32_t, std::vector<std::int32_t>> kindIds_;
    std::vector<std::int32_t> entityIds_;
    std::size_t kindIndex_{}, entityIndex_{};
    bool entityLoaded_{};
    std::unordered_set<std::int32_t> seen_;
    std::vector<std::string> keywords_;
    std::vector<Target> targets_;
    Phase phase_{Phase::Stopped};
    std::uint32_t entities_{};
    std::uint32_t tick_{}, stalls_{};
    std::uint32_t remoteGroups_{}, remoteRareGroups_{}, storePets_{}, mapIdCount_{}, probeMaps_{};
    std::vector<std::string> probe_;
    Json probeJson = Json::object();
    // The whole-map pet walk.
    std::vector<std::size_t> wholeMapKinds_;
    std::vector<std::int32_t> wholeMapIds_;
    std::set<std::int32_t> wholeMapIdsSet_;
    std::uint32_t wholeMapIdCount_{};
    std::size_t wholeMapKindIndex_{}, wholeMapIndex_{};
    bool wholeMapGathering_{true}, wholeMapDone_{};
    bool entitiesScanned_{}, specialScanned_{};
    // The pet that is to be brought to the player, named rather than pointed
    // at: a managed object does not survive between the frames, so the pet is
    // looked up again when the time comes.
    // The pets whose name could not be resolved, and why.
    Json noNameDetail_ = Json::array();
    std::uint32_t noNameCount_{};
    std::uint32_t wholeMapScanned_{}, wholeMapWithServer_{}, wholeMapNoServer_{}, wholeMapNoSync_{},
        wholeMapWithSpecial_{}, wholeMapRare_{}, wholeMapHaveSpecial_{}, wholeMapWithResults_{},
        wholeMapCompleted_{}, wholeMapIncomplete_{}, wholeMapInactive_{}, wholeMapActive_{};
    std::map<std::int32_t, std::uint32_t> wholeMapStates_;
    std::map<std::string, std::uint32_t> wholeMapSyncClasses_;
    std::map<std::int32_t, std::uint32_t> wholeMapResultValues_;
    std::map<std::int32_t, MapNode> nodes_;
    std::set<std::int32_t> appearanceSeen_;
    std::set<std::int32_t> rareSeen_;
    // The objects the server has marked as taken.
    std::set<std::int32_t> takenIds_;
    bool petStoreProbed_{};
    // Every caught pet id and the feature it carries.
    std::set<std::int32_t> caughtConfigIds_;
    std::map<std::int32_t, std::uint32_t> caughtCounts_;
    std::map<std::int32_t, std::uint32_t> caughtFeatures_;
    // How many caught pets carry each feature.
    std::map<std::uint32_t, std::uint32_t> featureCounts_;
    // How many caught pets carry each rarity.
    std::map<std::uint32_t, std::uint32_t> specialCounts_;
    Json caughtRareList_ = Json::array();
    // The rarity flags of every caught pet, by the pet's id.
    std::map<std::int32_t, CaughtRarity> caughtRarityFlags_;
    std::set<std::int32_t> mapTargetsSeen_;
    // Every pet the server has ever told us about, kept across scans: the
    // server sends an area's objects only once, so the list of the whole map
    // is built by walking the map.
    // The pets the server has told us about. The key carries the map as well
    // as the object: the same object id stands for a different pet on another
    // map, and one must not overwrite the other.
    std::map<std::pair<std::int32_t, std::int32_t>, Target> known_;
    // How many of the known pets the server has marked as taken.
    std::uint32_t rareGone_{};
    std::vector<Target> nodeTargets_;
    std::map<std::int32_t, Vector3> positionCache_;
    std::map<std::pair<std::int32_t, std::int32_t>, std::vector<MapMemberPoint>> mapData_;
    std::uint32_t mapDataGroups_{}, mapDataWithPets_{}, mapDataEmpty_{};
    std::string mapDataDate_;
    // The object type of every object of the map, by its id.
    std::map<std::int32_t, std::int32_t> objectKind_;
    // Every pet object the map has revealed. The map streams in, so this grows
    // while the player moves and the count is only meaningful accumulated.
    std::set<std::int32_t> petIds_;
    std::uint32_t petTotal_{}, petKnown_{};
    // The index of the kind an object belongs to, or -1.
    std::int32_t kindIndexOf(std::int32_t objectId) const {
        const auto found = objectKind_.find(objectId);
        if (found == objectKind_.end()) return -1;
        for (std::size_t index = 0; index < kinds_.size(); ++index)
            if (kinds_[index] == found->second) return static_cast<std::int32_t>(index);
        return -1;
    }
    std::vector<AreaRow> areas_;
    std::vector<AreaRow> cells_;
    Sweep sweep_{Sweep::Idle};
    std::vector<SweepPoint> sweepPoints_;
        // How often every area was visited: an area that is still not covered
    // after a visit gets a second chance.
    std::map<std::int64_t, std::uint32_t> sweepVisits_;
    std::size_t sweepIndex_{};
    std::uint32_t sweepWait_{};
    std::uint32_t sweepLastKnown_{}, sweepIdle_{};
    bool sweepMissingOnly_{true};
    std::map<std::int32_t, std::string> enemyNames_;
    std::map<std::int32_t, std::vector<std::int32_t>> groupEnemies_;
    std::map<std::int32_t, std::int32_t> enemyBasePet_;
    // The enemy that stands on a unit, by the unit's id.
    std::map<std::int32_t, std::int32_t> enemyUnit_;
    // The enemy an enemy pack stands for.
    std::map<std::int32_t, std::int32_t> enemyPackEnemy_;
    std::map<std::int32_t, std::string> petNames_;
    std::map<std::int32_t, std::uint32_t> petReportTimes_;
    bool tablesReady_{};
    bool knownLoaded_{}, areasDone_{};
    bool recheckPending_{};
    // The follow-up scan runs once per scan the player asked for.
    bool recheckUsed_{};
    // Set when the plugin asks for a scan itself, so that the follow-up is
    // not armed again.
    bool internalScan_{};
    std::uint32_t recheckWait_{};
    std::vector<std::string> wholeMapIdKinds_;
    std::string kindName_;
    std::vector<Object*> nodeLists_;    Json rareDetail_ = Json::array();
    std::uint32_t appearanceNodes_{};
    bool nodesReady_{};
    bool exportPending_{};
    std::string detail_;
};

const MapMemberPoint* FindMapMember(const Context& c, std::int32_t worldId, std::int32_t objectId,
                                    std::int32_t petId, std::int32_t memberIndex);

void ReadPetProgress(const Context& c, Target& target) {
    const auto caught = c.caughtCounts_.find(target.petId);
    target.caughtCount = caught == c.caughtCounts_.end() ? 0 : caught->second;
    const auto limit = c.petReportTimes_.find(target.petId);
    target.caughtLimit = limit == c.petReportTimes_.end() ? 0 : limit->second;
}

// ---------------------------------------------------------------------------
// Runtime binding
// ---------------------------------------------------------------------------

bool ResolveMethods(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    for (std::size_t i{}; i < std::size(kShapes); ++i) {
        const auto& shape = kShapes[i];
        auto* klass = runtime.FindClassAnyImage(shape.namespaze, shape.klass);
        const auto* method = klass ? runtime.FindMethodBySignature(klass, shape.method, shape.parameters) : nullptr;
        std::uint32_t implementation{};
        if (!method || runtime.TypeName(api.il2cpp_method_get_return_type(method)) != shape.result ||
            (((api.il2cpp_method_get_flags(method, &implementation) & 0x10u) != 0) != shape.isStatic)) {
            std::ostringstream detail;
            detail << shape.namespaze << '.' << shape.klass << '.' << shape.method << " shape mismatch";
            c.detail_ = detail.str();
            return false;
        }
        c.methods_[i] = method;
    }
    const auto bind = [&](const char* ns, const char* klass, const char* name, const char* type, Field*& out) {
        auto* k = runtime.FindClassAnyImage(ns, klass);
        auto* f = k ? runtime.FindField(k, name) : nullptr;
        if (!f || runtime.TypeName(api.il2cpp_field_get_type(f)) != type || (api.il2cpp_field_get_flags(f) & 0x10u)) {
            c.detail_ = std::string(ns) + '.' + klass + '.' + name + " field unavailable";
            return false;
        }
        out = f;
        return true;
    };
    return bind("Azur.Gameplay.World.Service", "SceneService", "map", kMapService, c.mapField_) &&
        bind("Azur.Gameplay.World.Service.Map", "MapService", "m_Local", kLocalMap, c.localField_) &&
        bind("Azur.Gameplay.World.Service.Map", "MapService", "m_Server", kServerMap, c.serverField_) &&
        bind("Azur.Gameplay.World.Service.Map", "ObjectServerData", "_syncData",
            "Azur.Gameplay.World.Service.Map.SyncData", c.syncField_) &&
        bind("Azur.Gameplay.World.Service.Map", "ObjectServerData", "bornPosition",
            "UnityEngine.Vector3", c.bornPositionField_);
}

// The object-type enum is probed by name: the IL2CPP surface offers
// field lookup by name but no field enumeration, and the pet kinds are not
// known ahead of time. The class-method dump below shows the real names.
bool ResolveKinds(const Runtime& runtime, Context& c) {
    auto* kind = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "EWorldObjectType");
    if (!kind) { c.detail_ = "EWorldObjectType class unavailable"; return false; }
    const auto& api = runtime.Functions();
    for (const auto* name : kKindCandidates) {
        auto* field = runtime.FindField(kind, name);
        if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != kObjectType ||
            (api.il2cpp_field_get_flags(field) & 0x40u) == 0) continue;
        std::int32_t value{};
        api.il2cpp_field_static_get_value(field, &value);
        c.kinds_.push_back(value);
        c.kindNames_.emplace_back(name);
    }
    if (c.kinds_.empty()) { c.detail_ = "EWorldObjectType has no known literal member"; return false; }
    return true;
}

bool ResolveCompletion(const Runtime& runtime, Context& c) {
    auto* state = runtime.FindClassAnyImage("Azur.Gameplay.World.Service.Map", "EObjectServerCompleteState");
    if (!state) { c.detail_ = "EObjectServerCompleteState class unavailable"; return false; }
    const auto& api = runtime.Functions();
    auto* complete = runtime.FindField(state, "Complete");
    auto* incomplete = runtime.FindField(state, "UnComplete");
    if (!complete || !incomplete || (api.il2cpp_field_get_flags(complete) & 0x40u) == 0 ||
        (api.il2cpp_field_get_flags(incomplete) & 0x40u) == 0) {
        c.detail_ = "EObjectServerCompleteState literals unavailable";
        return false;
    }
    api.il2cpp_field_static_get_value(complete, &c.completeState_);
    api.il2cpp_field_static_get_value(incomplete, &c.incompleteState_);
    return true;
}

bool WorldState(const Runtime& runtime, Context& c, Object*& world, Object*& map, Object*& local, Object*& server, Object*& manager) {
    const auto& api = runtime.Functions();
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::World)], nullptr, nullptr, world) || !world) {
        c.detail_ = "AzurWorld.get_Instance unavailable";
        return false;
    }
    Object* scene{};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Scene)], nullptr, nullptr, scene) || !scene) {
        c.detail_ = "AzurWorld.get_service unavailable";
        return false;
    }
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapManager)], nullptr, nullptr, manager) || !manager) {
        c.detail_ = "AzurWorld.get_WorldMapMgr unavailable";
        return false;
    }
    api.il2cpp_field_get_value(scene, c.mapField_, &map);
    if (!map) { c.detail_ = "SceneService.map is null"; return false; }
    bool prepared{};
    if (!Value(runtime, c.methods_[static_cast<std::size_t>(Call::Prepared)], map, nullptr, prepared) || !prepared) {
        c.detail_ = "MapService.get_IsScenePrepared is false";
        return false;
    }
    api.il2cpp_field_get_value(map, c.localField_, &local);
    if (!local) { c.detail_ = "MapService.m_Local is null"; return false; }
    api.il2cpp_field_get_value(map, c.serverField_, &server);
    if (!server) { c.detail_ = "MapService.m_Server is null"; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// Map walk
// ---------------------------------------------------------------------------

bool LoadKind(const Runtime& runtime, Context& c, Object* local) {
    c.entityIds_.clear();
    c.entityIndex_ = 0;
    std::int32_t kind = c.kinds_[c.kindIndex_];
    void* args[]{&kind};
    Object* ids{};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Objects)], local, args, ids) || !ids) {
        c.detail_ = "LocalMap.GetObjectsIdByType failed";
        return false;
    }
    Root root(runtime, ids);
    std::int32_t count{};
    if (!root.get() || !Value(runtime, Member(runtime, root.get(), "get_Count", {}, "System.Int32"), root.get(), nullptr, count) || count < 0) {
        c.detail_ = "LocalMap object list get_Count failed";
        return false;
    }
    const auto* item = Member(runtime, root.get(), "get_Item", {"System.Int32"}, "System.Int32");
    for (std::int32_t i{}; i < count; ++i) {
        std::int32_t id{};
        void* indexArgs[]{&i};
        if (!Value(runtime, item, root.get(), indexArgs, id)) break;
        if (id > 0) c.entityIds_.push_back(id);
    }
    c.entities_ += static_cast<std::uint32_t>(count);
    c.kindCounts_[kind] += static_cast<std::uint32_t>(count);
    // The first ids of every kind are kept so the catalogue export can show
    // WHICH kind is which without a second run.
    auto& kept = c.kindIds_[kind];
    for (const auto id : c.entityIds_) {
        if (kept.size() >= 64) break;
        kept.push_back(id);
    }
    c.entityLoaded_ = true;
    return true;
}

const TypeRow* TypeOf(const Catalog& catalog, std::int32_t typeId) {
    const auto& types = catalog.Types();
    const auto found = types.find(typeId);
    return found == types.end() ? nullptr : &found->second;
}

// The walk reports three outcomes: it made progress, it hit a transient
// condition (the map is not ready yet), or it hit a fatal one. A transient
// condition is retried; a fatal one ends the run with its reason. Neither may
// stall silently -- the UI shows whatever the last published state says.
enum class Walk { Progress, Retry, Fatal };

// The rarity of a wild pet is rolled per individual and lives on the entity's
// own data object (MonsterData). The host's entity set publishes that object's
// address together with the entity's name and world position, so the rarity is
// one managed getter away -- and no map row has to be walked at all.
// The whole-map list. The game's own map UI keeps it: MapStore.m_specialPets
// holds one entry per rare wild pet on the current map, with the map object
// id, the rolled rarity type and the pet id -- no loading of the object
// needed, which is what makes it a MAP list instead of a visible-area list.
//
// The store lives in the UI store registry (StoreManager's type dictionary),
// and StoreManager is a singleton, so both are reachable by name.
template <class Fn>
bool ForEachIntDictionary(const Runtime& runtime, Object* dictionary, Fn&& visit);

Walk ScanRemoteSpecialPets(const Runtime& runtime, Context& c, Object* mapService, Object* mapManager);
Walk ReadSpecialPetList(const Runtime& runtime, Context& c);
Walk ReadSpecialPetNodes(const Runtime& runtime, Context& c);
void BuildNameTables(const Runtime& runtime, Context& c);
std::string RarePetName(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex);
std::string PetName(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex);
std::int32_t RarePetId(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex,
    Json* chain);
std::int32_t ResolveRareEnemy(const Runtime& runtime, Context& c, std::int32_t objectId,
    std::int32_t specialIndex, Json* chain);
RarityFlags FlagsOfMapRarity(std::int32_t rarity);
CaughtRarity RarityOf(const Context& c, std::int32_t petId);
void ProbePetStores(const Runtime& runtime, Context& c);

Walk ScanSpecialPets(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *mapManager{};
    if (!WorldState(runtime, c, world, map, local, server, mapManager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    // (1) the server's whole-map object cache: the authoritative roll.
    const auto remote = ScanRemoteSpecialPets(runtime, c, map, mapManager);
    if (remote == Walk::Fatal) return remote;
    // (2) the game's own map list of rare wild pets.
    if (ReadSpecialPetList(runtime, c) == Walk::Fatal) {
        c.detail_ = "map store unavailable: " + c.detail_;
    }
    // (2b) the same list as map nodes: names and positions included.
    if (ReadSpecialPetNodes(runtime, c) == Walk::Fatal) {
        c.detail_ = "map nodes unavailable: " + c.detail_;
    }
    // (3) the map list carries ids, not positions. The map manager knows where
    // an object is created, so the position comes from there.
    for (auto& target : c.targets_) {
        if (target.position[0] != 0.0 || target.position[1] != 0.0 || target.position[2] != 0.0) continue;
        if (!target.objectId) continue;
        std::int32_t id = target.objectId;
        Vector3 position{};
        bool found{};
        void* positionArgs[]{&id, &position};
        if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], mapManager, positionArgs, found) && found &&
            std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)) {
            target.position[0] = position.x;
            target.position[1] = position.y;
            target.position[2] = position.z;
        }
    }
    return Walk::Progress;
}

// Walk a dictionary of int keys and object values.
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
        std::int32_t key{};
        api.il2cpp_field_get_value(unboxed, keyField, &key);
        Object* value{};
        api.il2cpp_field_get_value(unboxed, valueField, &value);
        if (!visit(key, value)) break;
    }
    return true;
}

Walk ScanRemoteSpecialPets(const Runtime& runtime, Context& c, Object* mapService, Object* mapManager) {
    const auto& api = runtime.Functions();
    auto* serviceClass = const_cast<Class*>(api.il2cpp_object_get_class(mapService));
    auto* cacheField = runtime.FindField(serviceClass, "m_RemoteServerDataCache");
    if (!cacheField) { c.detail_ = "MapService.m_RemoteServerDataCache unavailable"; return Walk::Fatal; }
    Object* cache{};
    api.il2cpp_field_get_value(mapService, cacheField, &cache);
    if (!cache) { c.detail_ = "MapService.m_RemoteServerDataCache is null"; return Walk::Fatal; }

    std::uint32_t groups = 0, rareGroups = 0;
    ForEachIntDictionary(runtime, cache, [&](std::int32_t mapId, Object* inner) -> bool {
        if (!inner) return true;
        ForEachIntDictionary(runtime, inner, [&](std::int32_t objectId, Object* serverData) -> bool {
            if (!serverData) return true;
            ++groups;
            Object* sync{};
            api.il2cpp_field_get_value(serverData, c.syncField_, &sync);
            if (!sync) return true;
            auto* syncClass = const_cast<Class*>(api.il2cpp_object_get_class(sync));
            const auto* specialTypeMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialType", {});
            if (!specialTypeMethod) return true;
            std::int32_t specialType{};
            if (!Value(runtime, specialTypeMethod, sync, nullptr, specialType) || specialType == 0) return true;
            ++rareGroups;

            std::int32_t specialIndex{}, specialValue{}, colorfulId{};
            const auto* indexMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialIndex", {});
            const auto* valueMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialValue", {});
            const auto* colorfulMethod = runtime.FindMethodBySignature(syncClass, "get_ColorfulId", {});
            if (indexMethod) Value(runtime, indexMethod, sync, nullptr, specialIndex);
            if (valueMethod) Value(runtime, valueMethod, sync, nullptr, specialValue);
            if (colorfulMethod) Value(runtime, colorfulMethod, sync, nullptr, colorfulId);

            // The rare one is the group member at SpecialIndex.
            std::int32_t rareId = 0;
            const auto* allMethod = runtime.FindMethodBySignature(syncClass, "get_AllEnemies", {});
            Object* list{};
            if (allMethod && Invoke(runtime, allMethod, sync, nullptr, list) && list) {
                Root listRoot(runtime, list);
                std::int32_t count{};
                Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
                const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                if (item && specialIndex >= 0 && specialIndex < count) {
                    std::int32_t member{};
                    void* indexArgs[]{&specialIndex};
                    if (Value(runtime, item, listRoot.get(), indexArgs, member)) rareId = member;
                }
            }
            if (rareId <= 0) return true;

            Vector3 position{};
            bool found{};
            void* positionArgs[]{&rareId, &position};
            if (!Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], mapManager, positionArgs, found) || !found) return true;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) return true;

            Target target;
            target.mapId = static_cast<std::int32_t>(c.targets_.size() + 1);
            target.objectId = rareId;
            target.groupId = objectId;
    target.worldId = c.worldId_;
            target.groupId = objectId;
            target.specialType = specialType;
            target.specialValue = specialValue;
            target.colorfulId = colorfulId;
            target.rarity = RarityLabel(specialType);
            target.category = target.rarity;
            target.kind = "map";
            target.name = "objId=" + std::to_string(rareId) + " group=" + std::to_string(objectId) +
                " value=" + std::to_string(specialValue) + " colorful=" + std::to_string(colorfulId);
            target.position[0] = position.x;
            target.position[1] = position.y;
            target.position[2] = position.z;
            c.nodeTargets_.push_back(std::move(target));
            ++c.entities_;
            return true;
        });
        return true;
    });
    c.remoteGroups_ = groups;
    c.remoteRareGroups_ = rareGroups;
    return Walk::Progress;
}

// Read the special-pet list into the target table. The static chain the game
// itself uses: AzurWorld.get_MapMgr() -> MapManager.GetMapStore() ->
// MapStore.m_specialPets.
Walk ReadSpecialPetList(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
    Object* manager{};
    if (!getMapMgr || !Invoke(runtime, getMapMgr, nullptr, nullptr, manager) || !manager) {
        c.detail_ = "AzurWorld.get_MapMgr unavailable";
        return Walk::Fatal;
    }
    auto* managerClass = const_cast<Class*>(api.il2cpp_object_get_class(manager));
    const auto* getStore = runtime.FindMethodBySignature(managerClass, "GetMapStore", {});
    Object* mapStore{};
    if (getStore) Invoke(runtime, getStore, manager, nullptr, mapStore);
    if (!mapStore) {
        const auto* getStoreProperty = runtime.FindMethodBySignature(managerClass, "get_mapStore", {});
        if (getStoreProperty) Invoke(runtime, getStoreProperty, manager, nullptr, mapStore);
    }
    if (!mapStore) { c.detail_ = "MapManager.GetMapStore returned null"; return Walk::Fatal; }
    auto* mapStoreClass = const_cast<Class*>(api.il2cpp_object_get_class(mapStore));
    Object* list{};
    auto* listField = runtime.FindField(mapStoreClass, "m_specialPets");
    if (listField) api.il2cpp_field_get_value(mapStore, listField, &list);
    if (!list) {
        listField = runtime.FindField(mapStoreClass, "m_specialPets_sunc");
        if (listField) api.il2cpp_field_get_value(mapStore, listField, &list);
    }
    if (!list) { c.detail_ = "MapStore.m_specialPets is null"; return Walk::Fatal; }

    Root listRoot(runtime, list);
    std::int32_t count{};
    if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count) || count < 0) {
        c.detail_ = "special pet list get_Count failed";
        return Walk::Fatal;
    }
    const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "Protocal.Cs.WorldSpecialMonster");
    if (!item) { c.detail_ = "special pet list get_Item unavailable"; return Walk::Fatal; }
    c.storePets_ = count;

    for (std::int32_t index = 0; index < count; ++index) {
        Object* monster{};
        void* indexArgs[]{&index};
        if (!Value(runtime, item, listRoot.get(), indexArgs, monster) || !monster) continue;
        auto* monsterClass = const_cast<Class*>(api.il2cpp_object_get_class(monster));
        std::uint32_t objectId{}, specialType{}, petId{}, mapId{}, groupId{}, memberIndex{};
        const auto read = [&](const char* name, std::uint32_t& out) {
            const auto* getter = runtime.FindMethodBySignature(monsterClass, name, {});
            if (getter) Value(runtime, getter, monster, nullptr, out);
        };
        read("get_objId", objectId);
        read("get_specialType", specialType);
        read("get_petId", petId);
        read("get_mapId", mapId);
        read("get_groupId", groupId);
        read("get_index", memberIndex);
        if (!specialType) continue;

        // Every pet the server has state for is listed, ordinary ones too: the
        // rarity is what the filter is for, and the whole list is what makes
        // the rarity readable against the game.
        if (!c.mapTargetsSeen_.insert(objectId).second) continue;

        Target target;
        target.mapId = static_cast<std::int32_t>(c.targets_.size() + 1);
        target.objectId = static_cast<std::int32_t>(objectId);
        target.petId = static_cast<std::int32_t>(petId);
    target.worldId = c.worldId_;
        target.petId = static_cast<std::int32_t>(petId);
        ReadPetProgress(c, target);
        target.groupId = static_cast<std::int32_t>(groupId);
        target.specialType = static_cast<std::int32_t>(specialType);
        target.rarity = RarityLabel(static_cast<std::int32_t>(specialType));
        target.category = target.rarity;
        target.kind = "map";
        target.name = "petId=" + std::to_string(petId) + " objId=" + std::to_string(objectId) +
            " group=" + std::to_string(groupId) + " idx=" + std::to_string(memberIndex) +
            " mapId=" + std::to_string(mapId);
        c.nodeTargets_.push_back(std::move(target));
        ++c.entities_;
    }
    return Walk::Progress;
}

// The game's own whole-map list of special pets: MapManager.GetAllSpecialPetNode
// returns the map nodes for the rare wild pets, and a map node already carries
// the localized name and the map position.
Walk ReadSpecialPetNodes(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
    Object* manager{};
    if (!getMapMgr || !Invoke(runtime, getMapMgr, nullptr, nullptr, manager) || !manager) {
        c.detail_ = "AzurWorld.get_MapMgr unavailable";
        return Walk::Fatal;
    }
    auto* managerClass = const_cast<Class*>(api.il2cpp_object_get_class(manager));
    const auto* getNodes = runtime.FindMethodBySignature(managerClass, "GetAllSpecialPetNode",
        {"System.Int32", "System.Boolean"});
    if (!getNodes) { c.detail_ = "MapManager.GetAllSpecialPetNode unavailable"; return Walk::Fatal; }

    // Which map id the big map passes is a Lua-side detail. The map store's
    // own mark dictionary is keyed by map id, so its keys are the real ids.
    std::vector<std::int32_t> candidates{0};
    {
        Object *world{}, *map{}, *local{}, *server{}, *mapManager{};
        if (WorldState(runtime, c, world, map, local, server, mapManager)) {
            std::int32_t worldId{};
            if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::WorldId)], world, nullptr, worldId) && worldId > 0)
                candidates.push_back(worldId);
        }
    }
    // The map store's mark dictionary: its keys are the map ids the game knows.
    Object* mapStore{};
    {
        auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
        const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
        Object* manager{};
        if (getMapMgr && Invoke(runtime, getMapMgr, nullptr, nullptr, manager) && manager) {
            auto* managerClass = const_cast<Class*>(api.il2cpp_object_get_class(manager));
            const auto* getStore = runtime.FindMethodBySignature(managerClass, "GetMapStore", {});
            if (getStore) Invoke(runtime, getStore, manager, nullptr, mapStore);
            if (!mapStore) {
                const auto* getStoreProperty = runtime.FindMethodBySignature(managerClass, "get_mapStore", {});
                if (getStoreProperty) Invoke(runtime, getStoreProperty, manager, nullptr, mapStore);
            }
        }
    }
    if (mapStore) {
        auto* storeClass = const_cast<Class*>(api.il2cpp_object_get_class(mapStore));
        auto* markField = runtime.FindField(storeClass, "m_markInfoDic");
        Object* marks{};
        if (markField) api.il2cpp_field_get_value(mapStore, markField, &marks);
        c.probeJson["mapStoreReachable"] = true;
        if (marks) {
            Json markProbe = Json::object();
            ForEachIntDictionary(runtime, marks, [&](std::int32_t mapId, Object* inner) -> bool {
                std::int32_t count = 0;
                if (inner) {
                    Root innerRoot(runtime, inner);
                    Value(runtime, Member(runtime, innerRoot.get(), "get_Count", {}, "System.Int32"), innerRoot.get(), nullptr, count);
                }
                markProbe[std::to_string(mapId)] = count;
                candidates.push_back(mapId);
                return true;
            });
            c.probeJson["marks"] = std::move(markProbe);
        }
        // The mythical-pet list and the store's own special list.
        for (const auto* name : {"m_mythicalPets", "m_specialPets", "m_specialPets_sunc", "m_manyKiboAppears"}) {
            auto* field = runtime.FindField(storeClass, name);
            Object* list{};
            if (field) api.il2cpp_field_get_value(mapStore, field, &list);
            std::int32_t count = 0;
            if (list) {
                Root listRoot(runtime, list);
                Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
            }
            c.probeJson[name] = count;
        }
    } else {
        c.probeJson["mapStoreReachable"] = false;
    }
    // Distinct, and capped: the mark dictionary can hold many maps.
    {
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        if (candidates.size() > 256) candidates.resize(256);
    }
    c.mapIdCount_ = static_cast<std::uint32_t>(candidates.size());

    std::size_t total = 0;
    Json nodeProbe = Json::object();
    for (const auto candidate : candidates) {
        for (int flag = 0; flag < 2; ++flag) {
            auto mapId = candidate;
            auto showAll = flag != 0;
            void* args[]{&mapId, &showAll};
            // The NPC list is the control: this map has thousands of npc nodes, so
            // a non-empty NPC list proves the map id is the right one. Without it
            // an empty result cannot be told apart from a wrong id.
            std::int32_t npcCount = 0;
            Object* npcList{};
            {
                const auto* getNpc = runtime.FindMethodBySignature(managerClass, "GetAllNpcNode",
                    {"System.Int32", "System.Boolean"});
                if (getNpc && Invoke(runtime, getNpc, manager, args, npcList) && npcList) {
                    Root npcRoot(runtime, npcList);
                    Value(runtime, Member(runtime, npcRoot.get(), "get_Count", {}, "System.Int32"), npcRoot.get(), nullptr, npcCount);
                }
            }
            std::int32_t specialCount = 0;
            Object* specialList{};
            {
                if (Invoke(runtime, getNodes, manager, args, specialList) && specialList) {
                    Root specialRoot(runtime, specialList);
                    Value(runtime, Member(runtime, specialRoot.get(), "get_Count", {}, "System.Int32"), specialRoot.get(), nullptr, specialCount);
                }
            }
            const auto key = std::to_string(mapId) + (showAll ? ":true" : ":false");
            nodeProbe[key] = {{"npc", npcCount}, {"special", specialCount}};
            if (npcCount > 0 && specialCount == 0 && !showAll) {
                c.probe_.push_back(key + " npc=" + std::to_string(npcCount) + " special=0");
                ++c.probeMaps_;
            }
            if (specialCount == 0) continue;
            total += static_cast<std::size_t>(specialCount);

            Root specialRoot(runtime, specialList);
            const auto* item = Member(runtime, specialRoot.get(), "get_Item", {"System.Int32"}, "Lens.Gameplay.UI.MapNodeBase");
            if (!item) continue;

            // One point of this map is enough to travel to it: the game needs

            for (std::int32_t index = 0; index < specialCount; ++index) {
                Object* node{};
                void* indexArgs[]{&index};
                if (!Value(runtime, item, specialRoot.get(), indexArgs, node) || !node) continue;
                auto* nodeClass = const_cast<Class*>(api.il2cpp_object_get_class(node));

                const auto readInt = [&](const char* name) -> std::int32_t {
                    auto* field = runtime.FindField(nodeClass, name);
                    if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != "System.Int32" ||
                        (api.il2cpp_field_get_flags(field) & 0x10u)) return 0;
                    std::int32_t value{};
                    api.il2cpp_field_get_value(node, field, &value);
                    return value;
                };
                const auto readText = [&](const char* name) -> std::string {
                    auto* field = runtime.FindField(nodeClass, name);
                    if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != "System.String" ||
                        (api.il2cpp_field_get_flags(field) & 0x10u)) return {};
                    Object* text{};
                    api.il2cpp_field_get_value(node, field, &text);
                    if (!text) return {};
                    const auto value = runtime.ReadString(text, 256);
                    return value ? *value : std::string{};
                };
                const auto readVector = [&](const char* name, Vector3& out) -> bool {
                    auto* field = runtime.FindField(nodeClass, name);
                    if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != "UnityEngine.Vector3" ||
                        (api.il2cpp_field_get_flags(field) & 0x10u)) return false;
                    api.il2cpp_field_get_value(node, field, &out);
                    return true;
                };

                Target target;
                target.mapId = static_cast<std::int32_t>(c.targets_.size() + 1);
                target.objectId = readInt("id");
                target.petId = readInt("param");
    target.worldId = c.worldId_;
                target.petId = readInt("param");
                target.specialType = readInt("type");
                target.groupId = readInt("sceneId");
                target.rarity = RarityLabel(target.specialType);
                target.category = target.rarity;
                target.kind = "node";
                target.name = readText("name");
                if (target.name.empty()) target.name = readText("desc");
                const auto extra = "id=" + std::to_string(target.objectId) + " param=" + std::to_string(target.petId) +
                    " type=" + std::to_string(target.specialType) + " sceneId=" + std::to_string(target.groupId);
                if (!target.name.empty()) target.name += "  " + extra; else target.name = extra;
                Vector3 position{};
                if (readVector("configPos", position) && std::isfinite(position.x)) {
                    target.position[0] = position.x;
                    target.position[1] = position.y;
                    target.position[2] = position.z;
                }
                c.nodeTargets_.push_back(std::move(target));
                ++c.entities_;
            }
        }
    }
    c.probeJson["nodes"] = std::move(nodeProbe);
    c.storePets_ = static_cast<std::uint32_t>(total);
    return Walk::Progress;
}


// The map's node list, indexed by the object id it marks. A node carries the
// localized name and the position of the object, which is what a rare pet
// needs to show up in the list and to be teleported to.
// The pets that are alive around the player.
//
// The host publishes an entity set, but its reader looks for a field the game
// does not have in this build, so the set stays empty. The game keeps its own
// list of the pets that are alive, and that list is read here instead.
//
//   EntityManager.p_instance -> m_kiBoEntityList -> EntityHandle

// The map's node list, indexed by the object id it marks. A node carries the
// localized name and the position of the object, which is what a rare pet
// needs to show up in the list and to be teleported to.
bool BuildNodeIndex(const Runtime& runtime, Context& c, Object* mapManager, std::int32_t mapId) {
    if (c.nodesReady_) return true;
    c.nodesReady_ = true;
    // The method is found on the runtime class of the instance: the namespace
    // in the metadata dump does not always match the running build.
    const auto& api = runtime.Functions();
    auto* managerClass = api.il2cpp_object_get_class(mapManager);
    // Every node of the map, grouped by the kind the map shows it as. This is
    // the only place that holds the icon position of an object.
    const auto* getDict = runtime.FindMethodBySignature(managerClass, "GetMapNodeDic",
        {"System.Int32", "System.Boolean"});
    if (!getDict) { c.detail_ = "MapManager.GetMapNodeDic unavailable"; return false; }
    Object* dict{};
    bool showAll = false;
    void* args[]{&mapId, &showAll};
    if (!Invoke(runtime, getDict, mapManager, args, dict) || !dict) {
        showAll = true;
        void* other[]{&mapId, &showAll};
        if (!Invoke(runtime, getDict, mapManager, other, dict) || !dict) {
            // The grouped dictionary is not always available; the per-kind
            // node lists still carry the same nodes.
            for (const auto* listName : {"GetAllNpcNode", "GetAllSpecialPetNode", "GetAllMythicalPetNode",
                     "GetAllCollectionNode"}) {
                const auto* getList = runtime.FindMethodBySignature(managerClass, listName,
                    {"System.Int32", "System.Boolean"});
                if (!getList) continue;
                Object* list{};
                void* listArgs[]{&mapId, &showAll};
                if (Invoke(runtime, getList, mapManager, listArgs, list) && list) {
                    c.nodeLists_.push_back(list);
                    Root listRoot(runtime, list);
                    std::int32_t count{};
                    Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"),
                        listRoot.get(), nullptr, count);
                    c.probeJson[std::string("nodeList:") + listName] = count;
                }
            }
            if (c.nodeLists_.empty()) { c.detail_ = "MapManager.GetMapNodeDic returned null"; return false; }
        }
    }

    const auto* item = Member(runtime, dict, "get_Item", {"System.Int32"}, "Lens.Gameplay.UI.MapNodeBase");
    const auto readNodes = [&](Object* list) {
        if (!list) return;
        Root listRoot(runtime, list);
        std::int32_t count{};
        if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(),
                nullptr, count) || count <= 0) return;
        const auto* listItem = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
            "Lens.Gameplay.UI.MapNodeBase");
        if (!listItem) return;
        for (std::int32_t index = 0; index < count; ++index) {
            Object* node{};
            void* indexArgs[]{&index};
            if (!Value(runtime, listItem, listRoot.get(), indexArgs, node) || !node) continue;
            auto* nodeClass = const_cast<Class*>(api.il2cpp_object_get_class(node));
            MapNode entry;
            auto* nameField = runtime.FindField(nodeClass, "name");
            if (nameField && runtime.TypeName(api.il2cpp_field_get_type(nameField)) == "System.String" &&
                !(api.il2cpp_field_get_flags(nameField) & 0x10u)) {
                Object* text{};
                api.il2cpp_field_get_value(node, nameField, &text);
                if (text) {
                    const auto value = runtime.ReadString(text, 256);
                    if (value) entry.name = *value;
                }
            }
            auto* posField = runtime.FindField(nodeClass, "configPos");
            if (posField && runtime.TypeName(api.il2cpp_field_get_type(posField)) == "UnityEngine.Vector3" &&
                !(api.il2cpp_field_get_flags(posField) & 0x10u)) {
                api.il2cpp_field_get_value(node, posField, &entry.position);
                entry.hasPosition = std::isfinite(entry.position.x) && std::isfinite(entry.position.y) &&
                    std::isfinite(entry.position.z);
            }
            // The node's own id is the point on the big map. It is kept apart
            // from the ids the node is reachable under.
            {
                auto* ownField = runtime.FindField(nodeClass, "id");
                if (ownField && runtime.TypeName(api.il2cpp_field_get_type(ownField)) == "System.Int32" &&
                    !(api.il2cpp_field_get_flags(ownField) & 0x10u)) {
                    std::int32_t own{};
                    api.il2cpp_field_get_value(node, ownField, &own);
                    entry.pointId = own;
                }
            }
            // A node is reachable under several ids: its own, the object it
            // marks, and the scene it belongs to.
            for (const auto* name : {"id", "param", "entityId"}) {
                auto* idField = runtime.FindField(nodeClass, name);
                if (!idField || runtime.TypeName(api.il2cpp_field_get_type(idField)) != "System.Int32" ||
                    (api.il2cpp_field_get_flags(idField) & 0x10u)) continue;
                std::int32_t id{};
                api.il2cpp_field_get_value(node, idField, &id);
                if (id <= 0) continue;
                auto& slot = c.nodes_[id];
                if (slot.name.empty()) slot.name = entry.name;
                if (!slot.hasPosition && entry.hasPosition) {
                    slot.position = entry.position;
                    slot.hasPosition = true;
                }
                if (!slot.pointId && entry.pointId) slot.pointId = entry.pointId;
            }
        }
    };

    // The dictionary maps a map kind to the node list of that kind.
    if (dict) {
        ForEachIntDictionary(runtime, dict, [&](std::int32_t, Object* value) -> bool {
            readNodes(value);
            return true;
        });
    }
    for (auto* list : c.nodeLists_) readNodes(list);

    // The map decides a group's icon by asking the game for the group's own
    // appearance record. The same call says which group holds a rare pet, and
    // it works for the whole map, not only for the loaded area.
    auto* appearanceClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.BigWorld",
        "EnemyGroupCustomAppearanceData");
    const auto* getAppearance = appearanceClass
        ? runtime.FindMethodBySignature(appearanceClass, "GetGroupCustomAppearanceData",
            {"System.Int32", "Lens.Gameplay.Modules.BigWorld.EnemyGroupCustomAppearanceData&"})
        : nullptr;
    if (getAppearance) {
        for (auto& entry : c.nodes_) {
            GroupAppearance appearance{};
            auto id = entry.first;
            void* args[]{&id, &appearance};
            bool found{};
            if (!Value(runtime, getAppearance, nullptr, args, found) || !found) continue;
            entry.second.hasAppearance = true;
            entry.second.specialType = appearance.specialType;
            entry.second.specialIndex = appearance.specialIndex;
            entry.second.color = appearance.color;
            entry.second.colorful = appearance.colorful;
            ++c.appearanceNodes_;
        }
        c.probeJson["appearanceNodes"] = c.appearanceNodes_;
    } else {
        c.probeJson["appearanceNodes"] = -1;
    }
    c.probeJson["nodeCount"] = c.nodes_.size();
    return true;
}

// The whole-map pet scan.
//
// The map object list is the same source the Collectibles plugin walks: the
// local map holds every object of the scene, grouped by object type. A wild
// pet is an enemy group; the group's server state carries the rolled rarity
// (SpecialType), which member of the group is the rare one (SpecialIndex),
// the group's members (AllEnemies) and the star colour (ColorfulId).
//
// The position comes from the server data's own born position, which is where
// the object sits on the map.
Walk ScanWholeMapPets(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    const auto& api = runtime.Functions();

    // The current world id, needed to look the object's map row up. The game
    // has several big maps and each one has its own coordinates, so the walk
    // starts over when the player changes map.
    {
        std::int32_t worldId{};
        if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::WorldId)], world, nullptr, worldId) &&
            worldId > 0 && worldId != c.worldId_) {
            const auto before = c.worldId_;
            c.worldId_ = worldId;
            if (c.core && c.core->log) {
                const std::string detail = "RarityScan: the map changed, " + std::to_string(before) +
                    " -> " + std::to_string(worldId);
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
            }
            // Another map: the ids that were gathered belong to the old one.
            c.wholeMapIds_.clear();
            c.wholeMapIdsSet_.clear();
            c.wholeMapKinds_.clear();
            c.wholeMapGathering_ = true;
            c.wholeMapDone_ = false;
            c.wholeMapIndex_ = 0;
            c.wholeMapKindIndex_ = 0;
            c.wholeMapIdCount_ = 0;
            c.wholeMapWithServer_ = 0;
            c.wholeMapRare_ = 0;
        }
    }

    // The tables that name the pets.
    BuildNameTables(runtime, c);

    // The player's caught pets, and the game's own rare pet list.
    ProbePetStores(runtime, c);

    // The enemy-group object types. A pet can also stand in the world as a
    // plain npc, so those kinds are walked too.
    static const char* const kPetKinds[] = {
        "FixedEnemies", "RandomEnemies", "ChestEnemies", "Npc", "NpcKiBo"};
    if (c.wholeMapKinds_.empty()) {
        for (std::size_t index = 0; index < c.kindNames_.size(); ++index) {
            for (const auto* wanted : kPetKinds) {
                if (c.kindNames_[index] == wanted) { c.wholeMapKinds_.push_back(index); break; }
            }
        }
        if (c.wholeMapKinds_.empty()) {
            c.detail_ = "no enemy-group object type found";
            return Walk::Fatal;
        }
    }

    // The map's node list, so a rare pet gets its name. The node lists live on
    // the big-map manager, which is a different object from the world map
    // manager that answers the position query.
    std::int32_t worldId{};
    if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::WorldId)], world, nullptr, worldId) && worldId > 0) {
        auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
        const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
        Object* mapMgr{};
        if (getMapMgr && Invoke(runtime, getMapMgr, nullptr, nullptr, mapMgr) && mapMgr)
            BuildNodeIndex(runtime, c, mapMgr, worldId);
    }

    // The map's own answer: every node whose group carries a rare member.
    // This is the whole-map list the game itself draws on the big map.
    for (const auto& entry : c.nodes_) {
        if (!entry.second.hasAppearance || !entry.second.specialType) continue;
        const auto& node = entry.second;
        if (c.appearanceSeen_.count(entry.first)) continue;
        c.appearanceSeen_.insert(entry.first);
        Target target;
        target.mapId = static_cast<std::int32_t>(c.targets_.size() + 1);
        target.objectId = entry.first;
        target.petId = node.specialIndex;
    target.worldId = c.worldId_;
        target.petId = node.specialIndex;
        target.groupId = node.specialIndex;
        target.specialType = node.specialType;
        target.colorfulId = node.colorful;
        target.specialValue = node.color;
        target.rarity = RarityLabel(node.specialType);
        target.category = target.rarity;
        target.kind = "node";
        target.name = node.name.empty() ? std::string("") : node.name + "  ";
        target.name += "node=" + std::to_string(entry.first) + " idx=" + std::to_string(node.specialIndex) +
            " color=" + std::to_string(node.color) + " colorful=" + std::to_string(node.colorful) +
            " pos=node";
        target.position[0] = node.position.x;
        target.position[1] = node.position.y;
        target.position[2] = node.position.z;
        c.nodeTargets_.push_back(std::move(target));
        ++c.entities_;
    }

    // The object ids of every pet kind, gathered first.
    if (c.wholeMapGathering_) {
        const auto kindIndex = c.wholeMapKindIndex_ < c.wholeMapKinds_.size() ? c.wholeMapKinds_[c.wholeMapKindIndex_] : 0;
        std::int32_t kind = kindIndex < c.kinds_.size() ? c.kinds_[kindIndex] : 0;
        void* args[]{&kind};
        Object* ids{};
        if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Objects)], local, args, ids) && ids) {
            Root idsRoot(runtime, ids);
            std::int32_t count{};
            if (Value(runtime, Member(runtime, idsRoot.get(), "get_Count", {}, "System.Int32"), idsRoot.get(), nullptr, count) && count > 0) {
                const auto* item = Member(runtime, idsRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                if (item) {
                    for (std::int32_t index = 0; index < count; ++index) {
                        std::int32_t id{};
                        void* indexArgs[]{&index};
                        // An object can be listed under more than one kind, so
                        // the ids are unique: a pet listed twice must not show
                        // up twice in the result.
                        if (Value(runtime, item, idsRoot.get(), indexArgs, id) && id > 0 &&
                            c.wholeMapIdsSet_.insert(id).second) {
                            c.wholeMapIds_.push_back(id);
                            c.wholeMapIdKinds_.push_back(kindIndex < c.kindNames_.size()
                                ? c.kindNames_[kindIndex] : std::string("pet"));
                            c.objectKind_[id] = kind;
                            ++c.wholeMapIdCount_;
                        }
                    }
                }
            }
        }
        ++c.wholeMapKindIndex_;
        if (c.wholeMapKindIndex_ >= c.wholeMapKinds_.size()) {
            c.wholeMapGathering_ = false;
            c.wholeMapIndex_ = 0;
            c.probeJson["wholeMapKinds"] = Json::array();
            for (const auto index : c.wholeMapKinds_) {
                if (index < c.kindNames_.size()) c.probeJson["wholeMapKinds"].push_back(c.kindNames_[index]);
            }
            c.probeJson["wholeMapIds"] = c.wholeMapIds_.size();
        }
        return Walk::Progress;
    }

    // The whole-map walk.
    std::uint32_t budget = 1500;
    while (budget && c.wholeMapIndex_ < c.wholeMapIds_.size()) {
        --budget;
        const auto objectId = c.wholeMapIds_[c.wholeMapIndex_++];
        c.kindName_ = c.wholeMapIndex_ <= c.wholeMapIdKinds_.size() ? c.wholeMapIdKinds_[c.wholeMapIndex_ - 1]
            : std::string("pet");
        ++c.wholeMapScanned_;
        std::int32_t id = objectId;
        void* serverArgs[]{&id};
        Object* serverData{};
        if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::ServerData)], map, serverArgs, serverData) || !serverData) {
            ++c.wholeMapNoServer_;
            continue;
        }
        ++c.wholeMapWithServer_;
        // The server marks a group complete once it is resolved: the pets were
        // caught, or the encounter is over. Such a group is not on the map any
        // more, so it must not be listed. The accumulated list has to forget
        // it as well: a pet that was caught must disappear from the list.
        {
            bool done = false;
            Object* state{};
            std::int32_t completionId = objectId;
            void* completionArgs[]{&completionId};
            if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Completion)], server, completionArgs, state) && state) {
                const auto* storage = api.il2cpp_object_unbox(state);
                if (storage) {
                    std::int32_t raw{};
                    std::memcpy(&raw, storage, sizeof(raw));
                    c.wholeMapStates_[raw]++;
                    if (raw == c.completeState_) { ++c.wholeMapCompleted_; done = true; }
                    if (raw == c.incompleteState_) ++c.wholeMapIncomplete_;
                }
            }
            if (!done) {
                // The object data carries its own flag; it is the one that
                // turns true the moment the pet is caught.
                auto* completeField = runtime.FindField(api.il2cpp_object_get_class(serverData), "complete");
                if (completeField && runtime.TypeName(api.il2cpp_field_get_type(completeField)) == "System.Boolean" &&
                    !(api.il2cpp_field_get_flags(completeField) & 0x10u)) {
                    bool complete{false};
                    api.il2cpp_field_get_value(serverData, completeField, &complete);
                    if (complete) { ++c.wholeMapCompleted_; done = true; }
                }
            }
            if (done) {
                // The pet is gone, but the record of it stays: the list has to
                // show that a rare pet was here and that it is taken. The
                // rarity itself is read further down, so the object is kept
                // and only marked.
                //
                // The server's flag is about the group, not about one pet
                // inside it. Only a rare pet can be gone because of it: an
                // ordinary pet in a settled group is simply wild, and marking
                // it as taken would hide it from the list.
                ++c.rareGone_;
                const auto known = c.known_.find(std::make_pair(c.worldId_, objectId));
                if (known != c.known_.end()) {
                    if (known->second.specialType) known->second.completion = "\u5df2\u5b8c\u6210";
                } else {
                    c.takenIds_.insert(objectId);
                }
            } else {
                c.takenIds_.erase(objectId);
            }
        }
        // A group the server holds as inactive is not in the world either, but
        // that is also true of every group far from the player, so it is only
        // counted: the completion state is the one that means "gone".
        {
            auto* activeField = runtime.FindField(api.il2cpp_object_get_class(serverData), "active");
            if (activeField && runtime.TypeName(api.il2cpp_field_get_type(activeField)) == "System.Boolean" &&
                !(api.il2cpp_field_get_flags(activeField) & 0x10u)) {
                bool active{true};
                api.il2cpp_field_get_value(serverData, activeField, &active);
                if (!active) ++c.wholeMapInactive_; else ++c.wholeMapActive_;
            }
        }
        Object* sync{};
        api.il2cpp_field_get_value(serverData, c.syncField_, &sync);
        if (!sync) { ++c.wholeMapNoSync_; continue; }
        auto* syncClass = api.il2cpp_object_get_class(sync);
        const auto className = runtime.TypeName(api.il2cpp_class_get_type(syncClass));
        ++c.wholeMapSyncClasses_[className];

        const auto* specialTypeMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialType", {});
        const auto* haveSpecialMethod = runtime.FindMethodBySignature(syncClass, "get_HaveSpecial", {});
        if (haveSpecialMethod) {
            bool haveSpecial{};
            if (Value(runtime, haveSpecialMethod, sync, nullptr, haveSpecial) && haveSpecial) ++c.wholeMapHaveSpecial_;
        }
        const auto* randomResults = runtime.FindMethodBySignature(syncClass, "get_RandomResults", {});
        if (randomResults) {
            Object* results{};
            if (Invoke(runtime, randomResults, sync, nullptr, results) && results) {
                Root resultsRoot(runtime, results);
                std::int32_t count{};
                if (Value(runtime, Member(runtime, resultsRoot.get(), "get_Count", {}, "System.Int32"),
                        resultsRoot.get(), nullptr, count) && count > 0) {
                    ++c.wholeMapWithResults_;
                    const auto* pair = Member(runtime, resultsRoot.get(), "get_Current", {});
                    const auto* enumerator = Member(runtime, resultsRoot.get(), "GetEnumerator", {});
                    Object* enumeratorObject{};
                    if (enumerator && Invoke(runtime, enumerator, resultsRoot.get(), nullptr, enumeratorObject) &&
                        enumeratorObject) {
                        Root enumeratorRoot(runtime, enumeratorObject);
                        const auto* moveNext = Member(runtime, enumeratorRoot.get(), "MoveNext", {}, "System.Boolean");
                        const auto* current = Member(runtime, enumeratorRoot.get(), "get_Current", {});
                        for (std::int32_t guard = 0; guard < 64 && moveNext && current; ++guard) {
                            bool more{};
                            if (!StructValue(runtime, moveNext, enumeratorRoot.get(), more) || !more) break;
                            Object* entry{};
                            if (!StructInvoke(runtime, current, enumeratorRoot.get(), entry) || !entry) break;
                            auto* entryClass = const_cast<Class*>(api.il2cpp_object_get_class(entry));
                            auto* valueField = runtime.FindField(entryClass, "value");
                            if (!valueField) continue;
                            auto* unboxed = reinterpret_cast<Object*>(api.il2cpp_object_unbox(entry));
                            std::int32_t value{};
                            api.il2cpp_field_get_value(unboxed, valueField, &value);
                            ++c.wholeMapResultValues_[value];
                        }
                    }
                }
            }
        }
        if (!specialTypeMethod) continue;
        ++c.wholeMapWithSpecial_;
        std::int32_t specialType{};
        if (!Value(runtime, specialTypeMethod, sync, nullptr, specialType)) continue;
        if (specialType) ++c.wholeMapRare_;

        // The rare member of the group.
        std::int32_t specialIndex{}, colorfulId{}, specialValue{};
        const auto* indexMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialIndex", {});
        const auto* valueMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialValue", {});
        const auto* colorfulMethod = runtime.FindMethodBySignature(syncClass, "get_ColorfulId", {});
        if (indexMethod) Value(runtime, indexMethod, sync, nullptr, specialIndex);
        if (valueMethod) Value(runtime, valueMethod, sync, nullptr, specialValue);
        if (colorfulMethod) Value(runtime, colorfulMethod, sync, nullptr, colorfulId);
        if (c.settings.netLog && c.core && c.core->log) {
            char detail[192]{};
            std::snprintf(detail, sizeof(detail),
                "RarityScan server map sync: map=%d object=%d type=%d member=%d",
                c.worldId_, objectId, specialType, specialIndex);
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
        }

        // The group members: the visible ones and the whole group.
        std::int32_t memberId = 0;
        const auto memberAt = [&](const char* listName) -> std::int32_t {
            const auto* allMethod = runtime.FindMethodBySignature(syncClass, listName, {});
            Object* list{};
            if (!allMethod || !Invoke(runtime, allMethod, sync, nullptr, list) || !list) return 0;
            Root listRoot(runtime, list);
            std::int32_t count{};
            Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
            const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
            if (!item || count <= 0) return 0;
            auto index = specialIndex;
            if (index < 0 || index >= count) index = 0;
            std::int32_t member{};
            void* indexArgs[]{&index};
            if (Value(runtime, item, listRoot.get(), indexArgs, member)) return member;
            return 0;
        };
        memberId = memberAt("get_AllEnemies");
        if (!memberId) memberId = memberAt("get_VisibleEnemies");
        if (!memberId) {
            // Record what the lists hold, so an empty list is visible in the
            // dump instead of being indistinguishable from a failed read.
            std::string sample;
            for (const auto* listName : {"get_AllEnemies", "get_VisibleEnemies"}) {
                const auto* allMethod = runtime.FindMethodBySignature(syncClass, listName, {});
                Object* list{};
                if (!allMethod || !Invoke(runtime, allMethod, sync, nullptr, list) || !list) continue;
                Root listRoot(runtime, list);
                std::int32_t count{};
                Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
                sample += std::string(listName) + "=" + std::to_string(count) + " ";
                const auto* listItem = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                if (!listItem) continue;
                for (std::int32_t index = 0; index < count && index < 6; ++index) {
                    std::int32_t value{};
                    void* indexArgs[]{&index};
                    if (Value(runtime, listItem, listRoot.get(), indexArgs, value))
                        sample += std::to_string(value) + ",";
                }
            }
            c.probeJson["rareGroups"] = sample;
        }

        // The position. The server data's born position is only set for the
        // objects near the player, so the map's own spawn position is the
        // fallback that works for the whole map.
        Vector3 position{};
        std::string positionSource;
        api.il2cpp_field_get_value(serverData, c.bornPositionField_, &position);
        if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
            (position.x != 0.0 || position.y != 0.0 || position.z != 0.0)) {
            positionSource = "born";
        } else {
            position = Vector3{};
            // The static map table knows where the object stands; this is the
            // spot the big map draws its icon on.
            {
                Object* row{};
                std::int32_t rowId = objectId;
                std::int32_t world = c.worldId_;
                void* rowArgs[]{&rowId, &world};
                if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapRow)], nullptr, rowArgs, row) && row) {
                    Root rowRoot(runtime, row);
                    Vector3 mapped{};
                    if (StructValue(runtime, c.methods_[static_cast<std::size_t>(Call::MapPosition)], rowRoot.get(), mapped) &&
                        std::isfinite(mapped.x) && (mapped.x != 0.0 || mapped.y != 0.0 || mapped.z != 0.0)) {
                        position = mapped;
                        positionSource = "table";
                    }
                }
            }
            if (positionSource.empty()) {
                for (const auto candidateValue : {memberId, objectId}) {
                    auto candidate = candidateValue;
                    if (!candidate) continue;
                    bool found{};
                    Vector3 spawn{};
                    void* positionArgs[]{&candidate, &spawn};
                    if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager, positionArgs, found) &&
                        found && std::isfinite(spawn.x) && std::isfinite(spawn.y) && std::isfinite(spawn.z)) {
                        position = spawn;
                        positionSource = "spawn";
                        break;
                    }
                }
            }
        }

        // The point on the big map the target stands on. The game travels to
        // a point of the map, so this is what a travel needs. The map's nodes
        // know it.
        std::int32_t pointId = 0;
        for (const auto candidateId : {objectId, memberId}) {
            if (!candidateId) continue;
            const auto found = c.nodes_.find(candidateId);
            if (found == c.nodes_.end()) continue;
            if (found->second.pointId) {
                pointId = found->second.pointId;
                break;
            }
        }

        // The pet's own id, which is how the caught pets are listed. The chain
        // that leads to it is kept, so a step that fails is visible.
        Json petChain = Json::object();
        const auto petId = RarePetId(runtime, c, objectId, specialIndex, &petChain);

        // Everything the server knows about this object, so the right field
        // for the position can be picked from data instead of by guesswork.
        // Only the rare ones are worth the dump space.
        try {
            if (specialType) {
            Json detail = Json::object();
            detail["objectId"] = objectId;
            detail["memberId"] = memberId;
            detail["specialIndex"] = specialIndex;
            detail["specialType"] = specialType;
            detail["specialValue"] = specialValue;
            detail["colorfulId"] = colorfulId;
            detail["positionSource"] = positionSource;
            detail["position"] = {position.x, position.y, position.z};
            const auto readFlag = [&](const char* name) {
                auto* field = runtime.FindField(api.il2cpp_object_get_class(serverData), name);
                if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != "System.Boolean" ||
                    (api.il2cpp_field_get_flags(field) & 0x10u)) return;
                bool value{};
                api.il2cpp_field_get_value(serverData, field, &value);
                detail[name] = value;
            };
            readFlag("active");
            readFlag("complete");
            readFlag("dirty");
            readFlag("hasBornPositionSet");
            // Every known field of the sync data, so the one that marks a
            // caught member can be found in the data instead of by guesswork.
            if (sync) {
                Json syncFields = Json::object();
                auto* syncClass = api.il2cpp_object_get_class(sync);
                static const char* const kSyncFields[] = {
                    "SpecialType", "SpecialIndex", "SpecialValue", "ColorfulId", "HaveSpecial",
                    "IsActive", "IsComplete", "IsLocalObjectActive", "Alive", "Dead", "Captured",
                    "Caught", "State", "StateData", "EntityId", "ObjId", "MemberId", "Index",
                    "RandomResults", "EnemyIds", "AllEnemies", "VisibleEnemies", "Complete",
                    "completeState", "m_Complete", "m_Active", "m_State", "m_Index", "m_Id",
                };
                for (const auto* name : kSyncFields) {
                    auto* field = runtime.FindField(syncClass, name);
                    if (!field) continue;
                    const auto typeName = runtime.TypeName(api.il2cpp_field_get_type(field));
                    const auto flags = api.il2cpp_field_get_flags(field);
                    if (flags & 0x10u) continue;    // static
                    if (typeName == "System.Boolean") {
                        bool value{};
                        api.il2cpp_field_get_value(sync, field, &value);
                        syncFields[name] = value;
                    } else if (typeName == "System.Int32") {
                        std::int32_t value{};
                        api.il2cpp_field_get_value(sync, field, &value);
                        syncFields[name] = value;
                    } else if (typeName == "System.UInt32") {
                        std::uint32_t value{};
                        api.il2cpp_field_get_value(sync, field, &value);
                        syncFields[name] = value;
                    } else if (typeName == "System.Int64") {
                        std::int64_t value{};
                        api.il2cpp_field_get_value(sync, field, &value);
                        syncFields[name] = value;
                    } else if (typeName == "System.UInt64") {
                        std::uint64_t value{};
                        api.il2cpp_field_get_value(sync, field, &value);
                        syncFields[name] = value;
                    } else {
                        syncFields[name] = std::string(typeName);
                    }
                }
                detail["sync"] = std::move(syncFields);
            }
            Vector3 born{};
            api.il2cpp_field_get_value(serverData, c.bornPositionField_, &born);
            detail["bornPosition"] = {born.x, born.y, born.z};
            // The spawn position of the group and of its rare member.
            for (const auto candidateValue : {objectId, memberId}) {
                auto candidate = candidateValue;
                if (!candidate) continue;
                bool found{};
                Vector3 spawn{};
                void* positionArgs[]{&candidate, &spawn};
                const auto ok = Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager,
                    positionArgs, found);
                detail[std::string("spawn") + std::to_string(candidate)] = {
                    ok ? (found ? 1 : 2) : 0, spawn.x, spawn.y, spawn.z};
            }
            // The map's own state for this object.
            for (const auto* name : {"IsObjectActive", "IsLocalObjectActive", "IsObjectComplete"}) {
                const auto* method = runtime.FindMethodBySignature(api.il2cpp_object_get_class(map), name,
                    {"System.Int32"});
                if (!method) continue;
                bool value{};
                void* methodArgs[]{&id};
                if (Value(runtime, method, map, methodArgs, value)) detail[name] = value;
            }
            // The chain that leads to the pet's id, so a step that fails is
            // visible in the dump.
            for (const auto& entry : petChain.items()) detail[entry.key()] = entry.value();
            c.rareDetail_.push_back(std::move(detail));
            }
        } catch (...) {}

        // The map node knows the name and the position of the object.
        std::string petName;
        {
            const auto found = c.nodes_.find(objectId);
            if (found != c.nodes_.end()) {
                if (!found->second.name.empty()) petName = found->second.name;
                if (positionSource.empty() && found->second.hasPosition) {
                    position = found->second.position;
                    positionSource = "node";
                }
            }
        }
        // The name of the pet itself, from the group's configuration.
        if (petName.empty()) petName = PetName(runtime, c, objectId, specialIndex);
        // A pet whose name could not be resolved is worth a record: the chain
        // that leads to the name is kept, so the step that fails is visible.
        if (petName.empty() && c.noNameCount_ < 8) {
            Json chain = Json::object();
            const auto enemyId = ResolveRareEnemy(runtime, c, objectId, specialIndex, &chain);
            chain["objectId"] = objectId;
            chain["specialType"] = specialType;
            chain["specialIndex"] = specialIndex;
            chain["enemyId"] = enemyId;
            c.noNameDetail_.push_back(std::move(chain));
            ++c.noNameCount_;
        }

        Target target;
        target.mapId = static_cast<std::int32_t>(c.targets_.size() + 1);
        target.objectId = objectId;
        target.petId = petId ? petId : memberId;
        ReadPetProgress(c, target);
        target.groupId = specialIndex;
        // The map this pet stands in. A pet of another map cannot be walked
        // to from here: every map has its own coordinates.
        target.worldId = c.worldId_;
        target.pointId = pointId;
        target.specialType = specialType;
        target.specialValue = specialValue;
        target.colorfulId = colorfulId;
        target.rarity = RarityLabel(specialType);
        target.category = target.rarity;
        target.kind = c.kindName_;
        target.completion = "\u672a\u5b8c\u6210";
        target.name = petName.empty() ? std::string("") : petName + "  ";
        target.petName = petName;
        target.name += "obj=" + std::to_string(objectId) +
            " idx=" + std::to_string(specialIndex);
        if (positionSource != "born") {
            if (const auto* mapPoint = FindMapMember(c, target.worldId, target.objectId, target.petId, specialIndex)) {
                position = mapPoint->position;
                positionSource = "map-data";
            }
        }
        target.position[0] = position.x;
        target.position[1] = position.y;
        target.position[2] = position.z;
        // The list accumulates: a scan adds what the server has told us since
        // the last one and never removes what it told us before.
        {
            auto& slot = c.known_[std::make_pair(target.worldId, objectId)];
            // A rare pet that was caught keeps its state, but everything else
            // about it is refreshed: the name and the pet id are learned over
            // time. An ordinary pet never keeps a taken state: the server's
            // flag is about the group, not about one pet in it.
            const auto wasTaken = slot.completion == "\u5df2\u5b8c\u6210" && target.specialType != 0;
            slot = target;
            // The player's own list is the authority. The same kind of pet can
            // be caught with different rarities, so the rarity has to match:
            // a caught ordinary pet says nothing about the star coloured one
            // standing next to it.
            if (petId && c.caughtConfigIds_.count(petId)) {
                const auto caught = RarityOf(c, petId);
                if (caught.known) {
                    // The map's numbering and the client's one differ, so both
                    // are brought to the same three flags before they are
                    // compared.
                    const auto want = FlagsOfMapRarity(specialType);
                    slot.completion = caught.Has(want) ? "\u5df2\u5b8c\u6210" : "\u672a\u5b8c\u6210";
                } else {
                    slot.completion = wasTaken ? "\u5df2\u5b8c\u6210" : "\u672a\u5b8c\u6210";
                }
            } else if (specialType) {
                // A settled group covers the whole group, so it is only used
                // for the rare pets, where it means the rare one is gone.
                // An ordinary pet in a settled group is simply wild.
                slot.completion = c.takenIds_.count(objectId) ? "\u5df2\u5b8c\u6210" : "\u672a\u5b8c\u6210";
            } else {
                slot.completion = "\u91ce\u751f";
            }
        }
        ++c.entities_;
    }
    if (c.wholeMapIndex_ >= c.wholeMapIds_.size()) {
        c.wholeMapDone_ = true;
        Json classes = Json::object();
        std::uint32_t shown = 0;
        for (const auto& entry : c.wholeMapSyncClasses_) {
            if (shown++ >= 12) break;
            classes[entry.first] = entry.second;
        }
        c.probeJson["wholeMap"] = {{"scanned", c.wholeMapScanned_}, {"withServer", c.wholeMapWithServer_},
            {"noServer", c.wholeMapNoServer_}, {"noSync", c.wholeMapNoSync_},
            {"withSpecialType", c.wholeMapWithSpecial_}, {"rare", c.wholeMapRare_},
            {"haveSpecial", c.wholeMapHaveSpecial_}, {"withRandomResults", c.wholeMapWithResults_},
            {"completed", c.wholeMapCompleted_}, {"incomplete", c.wholeMapIncomplete_},
            {"inactive", c.wholeMapInactive_}, {"active", c.wholeMapActive_}, {"states", c.wholeMapStates_},
            {"ids", c.wholeMapIdCount_},
            {"resultValues", c.wholeMapResultValues_}, {"syncClasses", std::move(classes)}};
        c.probeJson["wholeMapIds"] = c.wholeMapIds_.size();
    }
    return Walk::Progress;
}

// Walk a dictionary of 64-bit keys and object values.
template <class Fn>
bool ForEachLongDictionary(const Runtime& runtime, Object* dictionary, Fn&& visit) {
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
        auto* keyField = runtime.FindField(pairClass, "key");
        auto* valueField = runtime.FindField(pairClass, "value");
        if (!keyField || !valueField) break;
        auto* unboxed = reinterpret_cast<Object*>(api.il2cpp_object_unbox(pair));
        std::int64_t key{};
        api.il2cpp_field_get_value(unboxed, keyField, &key);
        Object* value{};
        api.il2cpp_field_get_value(unboxed, valueField, &value);
        if (!visit(key, value)) break;
    }
    return true;
}

// The area map. The server groups the objects of the map by area, and the
// areas are what has to be walked for the whole map to become known.
// The names of the areas, by the scene they belong to.
std::map<std::int32_t, std::string> BuildAreaNames(const Runtime& runtime, Context& c);

Walk ScanAreas(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    const auto& api = runtime.Functions();
    auto* mapClass = api.il2cpp_object_get_class(map);
    auto* cacheField = runtime.FindField(mapClass, "m_SceneTypeAreaObjectCache");
    Object* cache{};
    if (cacheField) api.il2cpp_field_get_value(map, cacheField, &cache);
    if (!cache) {
        c.detail_ = "MapService.m_SceneTypeAreaObjectCache unavailable";
        return Walk::Fatal;
    }
    // The names of the areas, so the map can be named.
    if (c.areaNames_.empty()) c.areaNames_ = BuildAreaNames(runtime, c);

    ForEachIntDictionary(runtime, cache, [&](std::int32_t sceneId, Object* byType) -> bool {
        // The name of the map this scene belongs to. The names of the areas
        // tell the maps apart.
        if (c.worldName_.empty()) {
            const auto found = c.areaNames_.find(sceneId);
            if (found != c.areaNames_.end() && !found->second.empty()) {
                c.worldName_ = found->second;
                if (c.core && c.core->log) {
                    const std::string detail = "RarityScan: the map is " + c.worldName_ +
                        " (world " + std::to_string(c.worldId_) + ")";
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
                }
            }
        }
        ForEachIntDictionary(runtime, byType, [&](std::int32_t type, Object* byArea) -> bool {
            ForEachLongDictionary(runtime, byArea, [&](std::int64_t areaId, Object* ids) -> bool {
                if (!ids) return true;
                Root idsRoot(runtime, ids);
                std::int32_t count{};
                if (!Value(runtime, Member(runtime, idsRoot.get(), "get_Count", {}, "System.Int32"),
                        idsRoot.get(), nullptr, count) || count <= 0) return true;
                const auto* item = Member(runtime, idsRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                if (!item) return true;
                AreaRow row;
                row.sceneId = sceneId;
                row.type = type;
                row.areaId = areaId;
                row.kind = c.kindNameFor(type);
                Vector3 sum{};
                std::uint32_t sampled = 0;
                for (std::int32_t index = 0; index < count; ++index) {
                    std::int32_t id{};
                    void* indexArgs[]{&index};
                    if (!Value(runtime, item, idsRoot.get(), indexArgs, id)) continue;
                    ++row.total;
                    const auto known = c.known_.find(std::make_pair(c.worldId_, id));
                    if (known != c.known_.end()) {
                        ++row.known;
                        continue;
                    }
                    ++row.unknown;
                    // The centre of the area comes from a few of its objects.
                    if (sampled >= 6) continue;
                    bool found{};
                    Vector3 position{};
                    void* positionArgs[]{&id, &position};
                    if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager,
                            positionArgs, found) && found && std::isfinite(position.x)) {
                        sum.x += position.x;
                        sum.y += position.y;
                        sum.z += position.z;
                        ++sampled;
                    }
                }
                if (sampled) {
                    row.center = {sum.x / sampled, sum.y / sampled, sum.z / sampled};
                    row.hasCenter = true;
                }
                c.areas_.push_back(std::move(row));
                return true;
            });
            return true;
        });
        return true;
    });
    std::sort(c.areas_.begin(), c.areas_.end(), [](const AreaRow& left, const AreaRow& right) {
        if (left.unknown != right.unknown) return left.unknown > right.unknown;
        return left.areaId < right.areaId;
    });
    return Walk::Progress;
}

// The coverage of the map, as a grid over the object's positions.
//
// The server sends an area's objects only once, so the map becomes known by
// walking it. The grid does not depend on the game's own area bookkeeping: it
// is built from the position of every object the map holds, and it says which
// parts of the map the server has not told us about yet.
Walk ScanCoverage(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    constexpr double kCell = 600.0;
    struct Cell {
        std::int32_t x{}, z{};
        std::uint32_t total{}, known{}, unknown{};
        Vector3 sum{};
        std::int32_t unknownObject{};
        Vector3 unknownPosition{};
        bool hasUnknown{};
    };
    std::map<std::pair<std::int32_t, std::int32_t>, Cell> cells;
    for (const auto objectId : c.wholeMapIds_) {
        auto id = objectId;
        // The position of an object does not change, so it is read once and
        // kept: a sweep scans many times, and this is the expensive part.
        Vector3 position{};
        bool found = false;
        const auto cached = c.positionCache_.find(objectId);
        if (cached != c.positionCache_.end()) {
            position = cached->second;
            found = true;
        } else {
            void* positionArgs[]{&id, &position};
            if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager, positionArgs, found) &&
                found && std::isfinite(position.x))
                c.positionCache_[objectId] = position;
            else
                found = false;
            if (!found) {
                const auto map = c.mapData_.find({c.worldId_, objectId});
                if (map != c.mapData_.end() && !map->second.empty()) {
                    position = map->second.front().position;
                    c.positionCache_[objectId] = position;
                    found = true;
                }
            }
        }
        if (!found) continue;
        const auto kindIndex = c.kindIndexOf(objectId);
        const bool pet = kindIndex >= 0 && c.IsPetKind(c.kinds_[kindIndex]);
        if (pet) {
            c.petIds_.insert(objectId);
        }
        const auto cellX = static_cast<std::int32_t>(std::floor(position.x / kCell));
        const auto cellZ = static_cast<std::int32_t>(std::floor(position.z / kCell));
        auto& cell = cells[{cellX, cellZ}];
        cell.x = cellX;
        cell.z = cellZ;
        cell.sum.x += position.x;
        cell.sum.y += position.y;
        cell.sum.z += position.z;
        // Only the pet groups are counted: the town's ordinary npcs are never
        // known, and counting them would keep the coverage from ever being
        // complete.
        if (!pet) continue;
        ++cell.total;
        if (c.known_.count(std::make_pair(c.worldId_, objectId))) {
            ++cell.known;
        } else {
            ++cell.unknown;
            // The first unknown object of the area is where the sweep goes.
            if (!cell.hasUnknown) {
                cell.hasUnknown = true;
                cell.unknownObject = objectId;
                cell.unknownPosition = position;
            }
        }
    }
    c.cells_.clear();
    for (const auto& entry : cells) {
        const auto& cell = entry.second;
        if (!cell.total) continue;   // nothing of interest in this part of the map
        AreaRow row;
        row.areaId = static_cast<std::int64_t>(cell.x) * 100000 + cell.z;
        row.sceneId = cell.x;
        row.type = cell.z;
        row.kind = "grid";
        row.total = cell.total;
        row.known = cell.known;
        row.unknown = cell.unknown;
        row.center = {cell.sum.x / cell.total, cell.sum.y / cell.total, cell.sum.z / cell.total};
        row.hasCenter = true;
        row.unknownObject = cell.unknownObject;
        row.unknownPosition = cell.unknownPosition;
        row.hasUnknown = cell.hasUnknown;
        c.cells_.push_back(std::move(row));
    }
    std::sort(c.cells_.begin(), c.cells_.end(), [](const AreaRow& left, const AreaRow& right) {
        if (left.unknown != right.unknown) return left.unknown > right.unknown;
        return left.areaId < right.areaId;
    });
    // The coverage of the map: the pets the server has told us about, against
    // the pets the map holds. The map streams in, so the total grows while
    // the player moves.
    c.petTotal_ = static_cast<std::uint32_t>(c.petIds_.size());
    c.petKnown_ = 0;
    for (const auto id : c.petIds_) if (c.known_.count(std::make_pair(c.worldId_, id))) ++c.petKnown_;
    c.probeJson["coverage"] = {{"petTotal", c.petTotal_}, {"petKnown", c.petKnown_},
        {"petUnknown", c.petTotal_ > c.petKnown_ ? c.petTotal_ - c.petKnown_ : 0}};
    return Walk::Progress;
}


// The name of a pet or an enemy, read from the row's localized name.
std::string LocalizedName(const Runtime& runtime, Context& c, Object* row, const Method* getter) {
    Object* lang{};
    if (!getter || !StructInvoke(runtime, getter, row, lang) || !lang) return {};
    Root root(runtime, lang);
    Object* text{};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::LangValue)], root.get(), nullptr, text) ||
        !text) return {};
    const auto value = runtime.ReadString(text, 256);
    return value ? *value : std::string{};
}
template <class Fn>
bool WalkTable(const Runtime& runtime, Context& c, const char* tableName, const char* rowType,
    Fn&& visit, std::string* failure = nullptr) {
    const auto fail = [&](const char* reason) {
        if (failure) *failure = reason;
        return false;
    };
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", tableName);
    if (!klass) return fail("table class unavailable");
    const auto& api = runtime.Functions();
    const std::string type = std::string("Azur.Gameplay.Table.") + tableName;
    // The game's own instance, when it has already loaded the table.
    Object* table = Catalog::ExistingInstance(runtime, klass, type);
    if (!table) {
        const auto* get = runtime.FindMethodBySignature(klass, "GetInstance", {"System.Boolean"});
        if (!get) return fail("GetInstance unavailable");
        bool force{};
        void* args[]{&force};
        if (!Invoke(runtime, get, nullptr, args, table) || !table) return fail("GetInstance failed");
    }
    Root tableRoot(runtime, table);
    if (!Catalog::PreparedObject(runtime, tableRoot.get(), "System.Int32")) return fail("table data not loaded");
    Object* enumeratorObject{};
    if (!Invoke(runtime, Member(runtime, tableRoot.get(), "GetEnumerator", {}), tableRoot.get(), nullptr,
            enumeratorObject) || !enumeratorObject) return fail("GetEnumerator failed");
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {},
        std::string("System.Collections.Generic.KeyValuePair<System.Int32,") + rowType + '>');
    if (!moveNext) return fail("MoveNext unavailable");
    if (!current) return fail("get_Current unavailable");
    std::uint32_t rows = 0;
    for (std::uint32_t guard = 0; guard < 100000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        // The value lives on the key-value pair itself.
        Root pairRoot(runtime, pair);
        const auto* value = Member(runtime, pairRoot.get(), "get_Value", {}, rowType);
        if (!value) return fail("pair get_Value unavailable");
        Object* row{};
        if (!StructInvoke(runtime, value, pairRoot.get(), row) || !row) break;
        ++rows;
        const auto* idGetter = runtime.FindMethodBySignature(
            api.il2cpp_object_get_class(row), "get_id", {});
        std::int32_t id{};
        if (!idGetter || !StructValue(runtime, idGetter, row, id)) continue;
        if (!visit(id, row)) break;
    }
    if (failure) *failure = "rows=" + std::to_string(rows);
    return rows > 0;
}

// The names of the big maps.
//
// The game keeps three of them apart, and each one has its own coordinates.
// The names are the game's own, so the list says which map a pet stands in.
const char* WorldName(std::int32_t worldId) {
    switch (worldId) {
        case 100: return "\u65b0\u82bd\u5c71\u8c37";
        case 101: return "\u5f17\u5229\u65af\u57ce\u90a6";
        case 200: return "\u590f\u9732\u9732\u6751";
        default: return nullptr;
    }
}

// The names of the areas of every map.
//
// The game keeps its big maps apart, and each of them holds areas with a
// Chinese name of their own. The names tell the maps apart, which the bare
// numbers of the world ids do not.
std::map<std::int32_t, std::string> BuildAreaNames(const Runtime& runtime, Context& c) {
    std::map<std::int32_t, std::string> names;
    std::string failure;
    WalkTable(runtime, c, "TDWorldAreaTable", "Azur.Gameplay.Table.TDWorldArea",
        [&](std::int32_t id, Object* row) -> bool {
            const auto& api = runtime.Functions();
            auto* rowClass = api.il2cpp_object_get_class(row);
            const auto* sceneGetter = runtime.FindMethodBySignature(rowClass, "get_sceneId", {});
            std::int32_t sceneId{};
            if (!sceneGetter || !Value(runtime, sceneGetter, row, nullptr, sceneId) || !sceneId) return true;
            // The name of the area, and the name of the city it belongs to.
            std::string name;
            const auto* nameGetter = runtime.FindMethodBySignature(rowClass, "get_name", {});
            name = LocalizedName(runtime, c, row, nameGetter);
            std::string city;
            const auto* cityGetter = runtime.FindMethodBySignature(rowClass, "get_multiPlayerCityName", {});
            if (cityGetter) city = LocalizedName(runtime, c, row, cityGetter);
            if (!city.empty()) {
                names[sceneId] = city;
            } else if (name.empty() || names.count(sceneId)) {
                if (!name.empty() && !names.count(sceneId)) names[sceneId] = name;
            } else {
                names[sceneId] = name;
            }
            return true;
        }, &failure);
    return names;
}

// Enumerate one of the game's tables and hand every row to the visitor.

// The tables that name the pets: the enemy table gives the name of an enemy,
// the enemy group table gives the enemies of a group.
void BuildNameTables(const Runtime& runtime, Context& c) {
    if (c.tablesReady_) return;
    c.tablesReady_ = true;
    const auto& api = runtime.Functions();
    std::string enemyFailure, groupFailure, petFailure;
    if (c.core && c.core->log) {
        const std::string detail = "RarityScan: reading the enemy table";
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
    }
    WalkTable(runtime, c, "TDEnemyTable", "Azur.Gameplay.Table.TDEnemy", [&](std::int32_t id, Object* row) -> bool {
        const auto* getter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row), "get_name", {});
        const auto name = LocalizedName(runtime, c, row, getter);
        if (!name.empty()) c.enemyNames_[id] = name;
        // The pet this enemy is: the caught pets are listed by that id.
        const auto* base = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row),
            "GetBasePetId", {});
        std::int32_t petId{};
        if (base && StructValue(runtime, base, row, petId) && petId) c.enemyBasePet_[id] = petId;
        // The unit the enemy stands on. The group's list holds ids of that
        // kind, so the enemy is found through it as well.
        const auto* unit = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row),
            "get_unitId", {});
        std::int32_t unitId{};
        if (unit && StructValue(runtime, unit, row, unitId) && unitId) {
            c.enemyUnit_[unitId] = id;
            if (!name.empty()) c.enemyNames_[unitId] = name;
            if (petId) c.enemyBasePet_[unitId] = petId;
        }
        return true;
    }, &enemyFailure);
    WalkTable(runtime, c, "TDWorldEnemyGroupTable", "Azur.Gameplay.Table.TDWorldEnemyGroup",
        [&](std::int32_t id, Object* row) -> bool {
            const auto* getter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row),
                "GetEnemyList", {});
            Object* list{};
            if (!getter || !StructInvoke(runtime, getter, row, list) || !list) return true;
            Root listRoot(runtime, list);
            std::int32_t count{};
            if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"),
                    listRoot.get(), nullptr, count) || count <= 0) return true;
            const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
            if (!item) return true;
            std::vector<std::int32_t> enemies;
            for (std::int32_t index = 0; index < count; ++index) {
                std::int32_t enemy{};
                void* indexArgs[]{&index};
                if (Value(runtime, item, listRoot.get(), indexArgs, enemy)) enemies.push_back(enemy);
            }
            c.groupEnemies_[id] = std::move(enemies);
            return true;
        }, &groupFailure);
    c.probeJson["enemyNames"] = c.enemyNames_.size();
    c.probeJson["enemyGroups"] = c.groupEnemies_.size();
    c.probeJson["enemyTable"] = enemyFailure;
    c.probeJson["groupTable"] = groupFailure;

    // The group's enemy list holds ids of their own kind. The enemy pack
    // table links them to the enemy they stand for.
    std::string packFailure;
    WalkTable(runtime, c, "TDEnemyPackTable", "Azur.Gameplay.Table.TDEnemyPack",
        [&](std::int32_t id, Object* row) -> bool {
            const auto* getter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row),
                "get_enemyId", {});
            std::int32_t enemyId{};
            if (getter && StructValue(runtime, getter, row, enemyId) && enemyId)
                c.enemyPackEnemy_[id] = enemyId;
            return true;
        }, &packFailure);
    c.probeJson["enemyPacks"] = c.enemyPackEnemy_.size();
    c.probeJson["enemyPackTable"] = packFailure;
    Json packSample = Json::array();
    for (const auto& entry : c.enemyPackEnemy_) {
        if (packSample.size() >= 6) break;
        packSample.push_back({{"pack", entry.first}, {"enemy", entry.second}});
    }
    c.probeJson["enemyPackSample"] = std::move(packSample);

    // The pet table: the pets by their own id, so a caught pet can be matched.
    if (c.core && c.core->log) {
        const std::string detail = "RarityScan: reading the pet table";
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
    }
    WalkTable(runtime, c, "TDPetTable", "Azur.Gameplay.Table.TDPet", [&](std::int32_t id, Object* row) -> bool {
        const auto* getter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row), "get_name", {});
        const auto name = LocalizedName(runtime, c, row, getter);
        if (!name.empty()) c.petNames_[id] = name;
        auto* rowClass = api.il2cpp_object_get_class(row);
        for (const auto* member : {"get_iconographyreporttimes", "get_reportTimes"}) {
            const auto* limitGetter = runtime.FindMethodBySignature(rowClass, member, {});
            if (!limitGetter) continue;
            const auto resultType = runtime.TypeName(api.il2cpp_method_get_return_type(limitGetter));
            std::int32_t limit{};
            if (resultType == "System.Int32" && Value(runtime, limitGetter, row, nullptr, limit) && limit > 0)
                c.petReportTimes_[id] = static_cast<std::uint32_t>(limit);
            else if (resultType == "System.UInt32") {
                std::uint32_t unsignedLimit{};
                if (Value(runtime, limitGetter, row, nullptr, unsignedLimit) && unsignedLimit > 0)
                    c.petReportTimes_[id] = unsignedLimit;
            }
            if (c.petReportTimes_.count(id)) break;
        }
        return true;
    }, &petFailure);
    c.probeJson["petNames"] = c.petNames_.size();
    c.probeJson["petTable"] = petFailure;
    // A sample of the pet ids, so the range can be compared with the enemy's.
    Json petSample = Json::array();
    for (const auto& entry : c.petNames_) {
        if (petSample.size() >= 8) break;
        Json row = Json::object();
        row["id"] = entry.first;
        row["name"] = entry.second;
        petSample.push_back(std::move(row));
    }
    c.probeJson["petSample"] = std::move(petSample);
    Json enemySample = Json::array();
    for (const auto& entry : c.enemyBasePet_) {
        if (enemySample.size() >= 8) break;
        Json row = Json::object();
        row["enemy"] = entry.first;
        row["basePet"] = entry.second;
        const auto name = c.enemyNames_.find(entry.first);
        if (name != c.enemyNames_.end()) row["name"] = name->second;
        enemySample.push_back(std::move(row));
    }
    c.probeJson["enemyBasePetSample"] = std::move(enemySample);
}

// The enemy of the rare member of a group, by the enemy's own id.
//
// The group's enemy list holds ids of their own kind, so a group entry is
// resolved in two steps: the list gives the pack, and the pack names the
// enemy. The chain that led there is kept, so a step that fails is visible.
std::int32_t ResolveRareEnemy(const Runtime& runtime, Context& c, std::int32_t objectId,
    std::int32_t specialIndex, Json* chain) {
    const auto fail = [&](const char* where) {
        if (chain) (*chain)["enemyFail"] = where;
        return std::int32_t{0};
    };
    if (!c.worldId_) return fail("no world id");
    Object* row{};
    std::int32_t rowId = objectId;
    std::int32_t world = c.worldId_;
    void* rowArgs[]{&rowId, &world};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapRow)], nullptr, rowArgs, row) || !row)
        return fail("no map row");
    Root rowRoot(runtime, row);
    std::int32_t expandId{};
    if (!StructValue(runtime, c.methods_[static_cast<std::size_t>(Call::MapExpandId)], rowRoot.get(), expandId))
        return fail("no expand id");
    if (chain) (*chain)["expandId"] = expandId;
    if (!expandId) return fail("expand id is zero");
    const auto group = c.groupEnemies_.find(expandId);
    if (group == c.groupEnemies_.end()) return fail("group not in table");
    if (chain) (*chain)["groupEnemies"] = static_cast<std::int32_t>(group->second.size());
    if (group->second.empty()) return fail("group has no enemies");
    auto index = specialIndex;
    if (index < 0 || index >= static_cast<std::int32_t>(group->second.size())) index = 0;
    const auto listed = group->second[static_cast<std::size_t>(index)];
    if (chain) (*chain)["listedId"] = listed;
    // The listed id is the pack's id, so the enemy is one step further.
    const auto pack = c.enemyPackEnemy_.find(listed);
    if (pack != c.enemyPackEnemy_.end()) {
        if (chain) (*chain)["packEnemy"] = pack->second;
        // The pack names the enemy's unit; the unit names the enemy.
        const auto unit = c.enemyUnit_.find(pack->second);
        if (unit != c.enemyUnit_.end()) {
            if (chain) (*chain)["unitEnemy"] = unit->second;
            return unit->second;
        }
        return pack->second;
    }
    // It may be the enemy's own id, or its unit's.
    if (c.enemyNames_.count(listed) || c.enemyBasePet_.count(listed)) return listed;
    const auto unit = c.enemyUnit_.find(listed);
    if (unit != c.enemyUnit_.end()) {
        if (chain) (*chain)["unitEnemy"] = unit->second;
        return unit->second;
    }
    return fail("pack not in table");
}

// The name of the rare pet of a group, from the group's configuration.
std::string RarePetName(const Runtime& runtime, Context& c, std::int32_t objectId,
    std::int32_t specialIndex) {
    const auto enemyId = ResolveRareEnemy(runtime, c, objectId, specialIndex, nullptr);
    if (!enemyId) return {};
    const auto enemy = c.enemyNames_.find(enemyId);
    if (enemy == c.enemyNames_.end()) return {};
    return enemy->second;
}

// The pet of the rare member of a group, by the pet's own id. The caught pets
// are listed by that id, so this is what tells a caught pet from a free one.
std::int32_t RarePetId(const Runtime& runtime, Context& c, std::int32_t objectId,
    std::int32_t specialIndex, Json* chain) {
    const auto enemyId = ResolveRareEnemy(runtime, c, objectId, specialIndex, chain);
    if (!enemyId) return {};
    const auto base = c.enemyBasePet_.find(enemyId);
    if (base == c.enemyBasePet_.end()) {
        if (chain) (*chain)["petIdFail"] = "enemy has no base pet";
        return {};
    }
    if (chain) (*chain)["basePet"] = base->second;
    return base->second;
}

// The name of any pet of a group: the rare one at the special index, or the
// first one of the group.
std::string PetName(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex) {
    const auto rare = RarePetName(runtime, c, objectId, specialIndex);
    if (!rare.empty()) return rare;
    return RarePetName(runtime, c, objectId, 0);
}

// Walk a dictionary whose keys and values are both objects.
template <class Fn>
bool ForEachObjectDictionary(const Runtime& runtime, Object* dictionary, Fn&& visit) {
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
        auto* keyField = runtime.FindField(pairClass, "key");
        auto* valueField = runtime.FindField(pairClass, "value");
        if (!keyField || !valueField) break;
        // The pair is a boxed value type, so its fields are read through the
        // box itself.
        Object* key{};
        Object* value{};
        api.il2cpp_field_get_value(pair, keyField, &key);
        api.il2cpp_field_get_value(pair, valueField, &value);
        if (!visit(key, value)) break;
    }
    return true;
}

// The pet store: the player's caught pets. The pet data holds the rarity the
// pet was caught with, which is what tells a caught pet from a free one.
void ProbePetStores(const Runtime& runtime, Context& c) {
    if (c.petStoreProbed_) return;
    c.petStoreProbed_ = true;
    const auto& api = runtime.Functions();

    // The store manager keeps the game's stores by type.
    auto* storeManagerClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "StoreManager");
    c.probeJson["storeManagerClass"] = storeManagerClass != nullptr;
    Object* manager{};
    if (storeManagerClass) {
        for (const auto* name : {"get_Instance", "get_instance"}) {
            const auto* getInstance = runtime.FindMethodBySignature(storeManagerClass, name, {});
            if (getInstance && Invoke(runtime, getInstance, nullptr, nullptr, manager) && manager) break;
        }
        if (!manager) {
            // The manager may live in a static field.
            for (const auto* fieldName : {"m_instance", "s_Instance", "Instance"}) {
                auto* field = runtime.FindField(storeManagerClass, fieldName);
                if (!field) continue;
                api.il2cpp_field_static_get_value(field, &manager);
                if (manager) break;
            }
        }
    }
    c.probeJson["storeManagerFound"] = manager != nullptr;

    Object* petStore{};
    Object* mapStore{};
    if (manager) {
        auto* dictField = runtime.FindField(api.il2cpp_object_get_class(manager), "m_typeDict");
        Object* dict{};
        if (dictField) api.il2cpp_field_get_value(manager, dictField, &dict);
        c.probeJson["storeDictFound"] = dict != nullptr;
        Json storeNames = Json::array();
        ForEachObjectDictionary(runtime, dict, [&](Object*, Object* store) -> bool {
            if (!store) {
                storeNames.push_back(std::string("null"));
                return true;
            }
            const auto className = runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(store)));
            storeNames.push_back(className);
            if (className == "Lens.Gameplay.UI.PetStore") petStore = store;
            if (className == "Lens.Gameplay.UI.MapStore") mapStore = store;
            return true;
        });
        c.probeJson["stores"] = std::move(storeNames);
    }
    c.probeJson["petStoreFound"] = petStore != nullptr;
    c.probeJson["mapStoreFound"] = mapStore != nullptr;

    // The caught pets.
    if (petStore) {
        auto* petStoreClass = api.il2cpp_object_get_class(petStore);
        Object* dict{};
        const auto* getOwn = runtime.FindMethodBySignature(petStoreClass, "GetOwnPetDic", {});
        if (getOwn) Invoke(runtime, getOwn, petStore, nullptr, dict);
        c.probeJson["ownPetDic"] = dict != nullptr;
        if (dict) {
            // Every pet the player owns, with the rarity it was caught with.
            std::uint32_t caught = 0, rare = 0;
            Json sample = Json::array();
            // The game's own rarity check: it says whether a pet is special,
            // whether it flashes and whether it has the other colour.
            const auto* isSpecial = runtime.FindMethodBySignature(petStoreClass, "GetIsSpecial", {"System.UInt64"});
            const auto* isFlash = runtime.FindMethodBySignature(petStoreClass, "GetIsFlash", {"System.UInt64"});
            const auto* isColor = runtime.FindMethodBySignature(petStoreClass, "GetIsColor", {"System.UInt64"});
            c.probeJson["hasIsSpecial"] = isSpecial != nullptr;
            c.probeJson["hasIsFlash"] = isFlash != nullptr;
            c.probeJson["hasIsColor"] = isColor != nullptr;
            ForEachObjectDictionary(runtime, dict, [&](Object* key, Object* pet) -> bool {
                if (!pet) return true;
                ++caught;
                auto* petClass = api.il2cpp_object_get_class(pet);
                std::int32_t configId{};
                std::uint32_t feature{}, special{};
                std::uint64_t guid{};
                const auto readField = [&](const char* name, auto& out) {
                    auto* field = runtime.FindField(petClass, name);
                    if (!field) return;
                    api.il2cpp_field_get_value(pet, field, &out);
                };
                readField("configId", configId);
                readField("feature", feature);
                readField("special", special);
                readField("guid", guid);
                // The rarity the pet carries.
                if (special || feature) ++rare;
                if (sample.size() < 12) {
                    Json row = Json::object();
                    row["configId"] = configId;
                    row["feature"] = feature;
                    row["special"] = special;
                    row["guid"] = guid;
                    // The game's own answer about this pet.
                    const auto ask = [&](const Method* method) -> int {
                        if (!method || !guid) return -1;
                        bool answer{};
                        void* args[]{&guid};
                        if (!Value(runtime, method, petStore, args, answer)) return -1;
                        return answer ? 1 : 0;
                    };
                    row["isSpecial"] = ask(isSpecial);
                    row["isFlash"] = ask(isFlash);
                    row["isColor"] = ask(isColor);
                    sample.push_back(std::move(row));
                }
                // Every caught pet id, so a pet on the map can be matched.
                c.caughtConfigIds_.insert(configId);
                if (configId > 0) ++c.caughtCounts_[configId];
                c.caughtFeatures_[configId] = feature;
                // The features in use, so the rarity they stand for can be
                // learned from the pets the player has.
                ++c.featureCounts_[feature];
                // The rarity the pet carries, as the game reports it.
                {
                    const auto ask = [&](const Method* method) -> bool {
                        if (!method || !guid) return false;
                        bool answer{};
                        void* args[]{&guid};
                        if (!Value(runtime, method, petStore, args, answer)) return false;
                        return answer;
                    };
                    // A pet can be caught more than once, with a different
                    // rarity each time, so every rarity it was seen with is
                    // kept.
                    auto& slot = c.caughtRarityFlags_[configId];
                    slot.known = true;
                    slot.list.push_back({ask(isSpecial), ask(isFlash), ask(isColor)});
                }
                // The rare pets the player owns: their rarity and the game's
                // own answer about it.
                if (special) {
                    ++c.specialCounts_[special];
                    const auto ask = [&](const Method* method) -> int {
                        if (!method || !guid) return -1;
                        bool answer{};
                        void* args[]{&guid};
                        if (!Value(runtime, method, petStore, args, answer)) return -1;
                        return answer ? 1 : 0;
                    };
                    if (c.caughtRareList_.size() < 40) {
                        Json row = Json::object();
                        row["configId"] = configId;
                        row["feature"] = feature;
                        row["special"] = special;
                        row["isSpecial"] = ask(isSpecial);
                        row["isFlash"] = ask(isFlash);
                        row["isColor"] = ask(isColor);
                        c.caughtRareList_.push_back(std::move(row));
                    }
                }
                return true;
            });
            c.probeJson["caughtPets"] = caught;
            c.probeJson["caughtRare"] = rare;
            c.probeJson["caughtSample"] = std::move(sample);
            Json features = Json::object();
            for (const auto& entry : c.featureCounts_) features[std::to_string(entry.first)] = entry.second;
            c.probeJson["featureCounts"] = std::move(features);
            Json specials = Json::object();
            for (const auto& entry : c.specialCounts_) specials[std::to_string(entry.first)] = entry.second;
            c.probeJson["specialCounts"] = std::move(specials);
            c.probeJson["caughtRareList"] = c.caughtRareList_;
        }
    }

    // The game's own list of the rare pets on the map.
    if (mapStore) {
        auto* mapStoreClass = api.il2cpp_object_get_class(mapStore);
        for (const auto* name : {"m_specialPets", "m_specialPets_sunc"}) {
            auto* listField = runtime.FindField(mapStoreClass, name);
            Object* list{};
            if (listField) api.il2cpp_field_get_value(mapStore, listField, &list);
            std::int32_t count{};
            if (list) {
                Root listRoot(runtime, list);
                Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
            }
            c.probeJson[std::string(name) + "Count"] = count;
        }
    }
}

// The rarity a caught pet carries, by the flags the game reports.
CaughtRarity RarityOf(const Context& c, std::int32_t petId) {
    CaughtRarity result;
    const auto found = c.caughtRarityFlags_.find(petId);
    if (found == c.caughtRarityFlags_.end()) return result;
    return found->second;
}

// The flags of a rarity in the map's numbering.
//
// The client's own enum for a caught pet does not run in the same order as the
// one the map data uses, so the three flags the game answers with are what
// tell the rarities apart. The mapping was read off the caught pets: every
// combination with the three flags produced one value, and no other.
//
//   flags (special, flash, colour) -> the rarity
//     none                            0  ordinary
//     colour                          1  the other colour
//     flash                           2  the flashing one
//     flash and colour                3  both
//     special                         4  the star coloured one
//     special and flash               5  the star coloured flashing one
RarityFlags FlagsOfMapRarity(std::int32_t rarity) {
    switch (rarity) {
        case 1: return {false, false, true};   // the other colour
        case 2: return {false, true, false};   // the flashing one
        case 3: return {false, true, true};    // both
        case 4: return {true, false, false};   // the star coloured one
        case 5: return {true, true, false};    // the star coloured flashing one
        default: return {};
    }
}

// The collectible map walk: the object list per type, the catalogue match and
// the world position. It is the optional, slow half of the scan.
Walk ScanStep(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) return Walk::Retry;
    std::int32_t worldId{};
    if (!Value(runtime, c.methods_[static_cast<std::size_t>(Call::WorldId)], world, nullptr, worldId) || !worldId) {
        c.detail_ = "AzurWorld.get_CurWorldId unavailable";
        return Walk::Retry;
    }
    c.worldId_ = worldId;
    std::uint32_t budget = 24;
    while (budget && c.kindIndex_ < c.kinds_.size()) {
        if (!c.entityLoaded_) {
            if (!LoadKind(runtime, c, local)) {
                // One unreadable kind must not end the walk: skip it and keep going.
                ++c.kindIndex_;
                c.entityLoaded_ = false;
                continue;
            }
        }
        if (c.entityIndex_ >= c.entityIds_.size()) {
            ++c.kindIndex_;
            c.entityLoaded_ = false;
            continue;
        }
        std::int32_t id = c.entityIds_[c.entityIndex_++];
        --budget;
        if (!c.seen_.insert(id).second) continue;

        // ---- the rarity roll -------------------------------------------------
        // A wild pet's rarity is rolled per individual and lives in the
        // server state of its map object: the sync data names the special
        // member of the group (SpecialIndex), its rarity (SpecialType), the
        // rarity's value (SpecialValue) and the star colour (ColorfulId).
        Object* serverData{};
        std::int32_t objectId = id;
        void* serverArgs[]{&objectId};
        if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::ServerData)], server, serverArgs, serverData) && serverData) {
            const auto& api = runtime.Functions();
            Object* sync{};
            api.il2cpp_field_get_value(serverData, c.syncField_, &sync);
            if (sync) {
                auto* syncClass = api.il2cpp_object_get_class(sync);
                const auto* specialTypeMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialType", {});
                std::int32_t specialType{};
                if (specialTypeMethod && Value(runtime, specialTypeMethod, sync, nullptr, specialType) && specialType != 0) {
                    std::int32_t specialIndex{}, specialValue{}, colorfulId{};
                    const auto* indexMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialIndex", {});
                    const auto* valueMethod = runtime.FindMethodBySignature(syncClass, "get_SpecialValue", {});
                    const auto* colorfulMethod = runtime.FindMethodBySignature(syncClass, "get_ColorfulId", {});
                    if (indexMethod) Value(runtime, indexMethod, sync, nullptr, specialIndex);
                    if (valueMethod) Value(runtime, valueMethod, sync, nullptr, specialValue);
                    if (colorfulMethod) Value(runtime, colorfulMethod, sync, nullptr, colorfulId);

                    // The rare one is the member at SpecialIndex of the group.
                    std::int32_t rareId = 0;
                    const auto* allMethod = runtime.FindMethodBySignature(syncClass, "get_AllEnemies", {});
                    Object* list{};
                    if (allMethod && Invoke(runtime, allMethod, sync, nullptr, list) && list) {
                        Root listRoot(runtime, list);
                        std::int32_t count{};
                        Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
                        const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                        if (item && specialIndex >= 0 && specialIndex < count) {
                            std::int32_t member{};
                            void* indexArgs[]{&specialIndex};
                            if (Value(runtime, item, listRoot.get(), indexArgs, member)) rareId = member;
                        }
                    }
                    if (rareId <= 0) rareId = id;
                    Vector3 position{};
                    bool found{};
                    void* positionArgs[]{&rareId, &position};
                    if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager, positionArgs, found) && found &&
                        std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)) {
                        Target target;
                        target.mapId = rareId;
                        target.groupId = id;
                        target.specialType = specialType;
    target.worldId = c.worldId_;
                        target.specialType = specialType;
                        target.specialValue = specialValue;
                        target.colorfulId = colorfulId;
                        target.rarity = RarityLabel(specialType);
                        target.category = target.rarity;
                        target.name = "type=" + std::to_string(specialType) + " value=" + std::to_string(specialValue) +
                            " colorful=" + std::to_string(colorfulId) + " group=" + std::to_string(id);
                        target.kind = c.kindIndex_ < c.kindNames_.size() ? c.kindNames_[c.kindIndex_] : std::string("enemy");
                        target.position[0] = position.x;
                        target.position[1] = position.y;
                        target.position[2] = position.z;
                        c.nodeTargets_.push_back(std::move(target));
                    }
                }
            }
        }

        // The collectible catalogue is optional and the rarity scan does not
        // need it; without it there is nothing else to look up here.
        if (!c.catalog.Ready()) continue;

        // The map row of this object carries the spawner that produced it.
        Object* row{};
        void* rowArgs[]{&id, &worldId};
        if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapRow)], nullptr, rowArgs, row) || !row) {
            c.detail_ = "TDWorldmapTable.GetData failed";
            return Walk::Fatal;
        }
        Root rowRoot(runtime, row);
        std::int32_t spawner{};
        if (!StructValue(runtime, c.methods_[static_cast<std::size_t>(Call::MapSpawner)], rowRoot.get(), spawner)) {
            c.detail_ = "TDWorldmap.get_spawnerId failed";
            return Walk::Fatal;
        }
        const auto* candidates = c.catalog.Candidates(spawner);
        if (!candidates || candidates->empty()) continue;

        // A spawner may carry several catalogue rows. The rarity is the reason
        // the target is kept, so a row matches when the localized CATEGORY name
        // contains a keyword; a row whose ITEM name contains a keyword is the
        // fallback for the case where the rarity is per item, not per category.
        const EntryRow* chosen{};
        bool byCategory = true;
        const EntryRow* byItem{};
        for (const auto& entry : *candidates) {
            const auto* type = TypeOf(c.catalog, entry.typeId);
            if (type && Contains(type->name, c.keywords_)) { chosen = &entry; byCategory = true; break; }
            if (!byItem && Contains(entry.name, c.keywords_)) byItem = &entry;
        }
        if (!chosen) { chosen = byItem; byCategory = false; }
        if (!chosen) continue;

        Target target;
        target.mapId = id;
        target.typeId = chosen->typeId;
        target.matchedByType = byCategory;
        const auto* type = TypeOf(c.catalog, chosen->typeId);
        target.category = type ? type->name : std::string("type ") + std::to_string(chosen->typeId);
        target.name = chosen->name;
        target.kind = "catalog";

        // Server completion state: an object the server already calls complete is
        // either collected or an empty registration, so it is not worth listing.
        Object* state{};
        std::int32_t completionId = id;
        void* completionArgs[]{&completionId};
        Completion completion = Completion::Unknown;
        if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Completion)], server, completionArgs, state) && state) {
            const auto* storage = runtime.Functions().il2cpp_object_unbox(state);
            if (storage) {
                std::int32_t raw{};
                std::memcpy(&raw, storage, sizeof(raw));
                if (raw == c.completeState_) completion = Completion::Complete;
                else if (raw == c.incompleteState_) completion = Completion::Incomplete;
            }
        }
        if (completion == Completion::Complete) continue;
        target.completion = completion == Completion::Incomplete ? "\u672a\u5b8c\u6210" : "\u672a\u77e5";

        Vector3 position{};
        bool found{};
        void* positionArgs[]{&id, &position};
        if (!Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager, positionArgs, found) || !found) continue;
        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) continue;
        target.position[0] = position.x;
        target.position[1] = position.y;
        target.position[2] = position.z;
        c.nodeTargets_.push_back(std::move(target));
    }
    return Walk::Progress;
}
// ---------------------------------------------------------------------------
// Model publishing
// ---------------------------------------------------------------------------

void WriteDump(const Runtime& runtime, Context& c);
void LoadKnown(Context& c);
void SaveKnown(Context& c);

void Publish(Context& c) {
    Model model;
    model.phase = c.phase_;
    model.failure = c.detail_;
    // The table is rebuilt from what the server has told us so far, so the
    // list of the whole map grows as the map is walked.
    c.targets_.clear();
    std::uint32_t rareTotal = 0, rareTaken = 0;
    for (const auto& entry : c.known_) {
        const auto& target = entry.second;
        if (target.specialType) {
            ++rareTotal;
            if (target.completion == "\u5df2\u5b8c\u6210") ++rareTaken;
        }
        // The pets that are taken are hidden unless the player asks for them.
        // Only a rare pet can be taken: an ordinary pet in a settled group is
        // wild, whatever the server's flag says.
        const bool taken = target.completion == "\u5df2\u5b8c\u6210" && target.specialType != 0;
        if (taken && !c.settings.showTaken) continue;
        // The game has several big maps, and they share one set of
        // coordinates: a pet of another map can be walked to, the game loads
        // the area that is there. A pet whose map is not known (an old
        // record) is left out, because its coordinates cannot be trusted.
        if (c.settings.currentMapOnly) {
            if (!target.worldId) continue;
            if (c.worldId_ && target.worldId != c.worldId_ &&
                !c.settings.showOtherMaps) continue;
        }
        c.targets_.push_back(target);
    }
    model.rareTotal = rareTotal;
    model.rareTaken = rareTaken;
    model.mapDataGroups = c.mapDataGroups_;
    model.mapDataWithPets = c.mapDataWithPets_;
    model.mapDataEmpty = c.mapDataEmpty_;
    model.mapDataDate = c.mapDataDate_;
    // The map the player is in, and every map the list holds pets of.
    model.worldId = c.worldId_;
    model.worldName = c.worldName_;
    {
        std::set<std::int32_t> worlds;
        for (const auto& entry : c.known_) {
            if (entry.second.worldId) worlds.insert(entry.second.worldId);
        }
        model.worldIds.assign(worlds.begin(), worlds.end());
    }
    // The map's own nodes are listed too: they carry the names the game put
    // on the map.
    for (const auto& target : c.nodeTargets_) c.targets_.push_back(target);
    // The name search narrows the list. It runs over the pets' own names, so
    // a part of a name is enough.
    const auto& filter = c.settings.nameFilter;
    if (!filter.empty()) {
        std::vector<Target> kept;
        kept.reserve(c.targets_.size());
        for (const auto& target : c.targets_)
            if (NameMatches(filter, target.petName) || NameMatches(filter, target.name)) kept.push_back(target);
        c.targets_ = std::move(kept);
    }
    // The rarest first: the rare pets are what the scan is for.
    std::stable_sort(c.targets_.begin(), c.targets_.end(),
        [](const Target& left, const Target& right) {
            if (left.specialType != right.specialType) return left.specialType > right.specialType;
            return left.objectId < right.objectId;
        });
    std::uint32_t index = 0;
    for (auto& target : c.targets_) target.mapId = static_cast<std::int32_t>(++index);
    model.targets = c.targets_;
    model.entities = static_cast<std::uint32_t>(model.targets.size());
    for (const auto& target : model.targets) if (target.specialType) ++model.matched;
    model.entities = c.entities_;
    model.matched = static_cast<std::uint32_t>(c.targets_.size());
    model.types = static_cast<std::uint32_t>(c.catalog.TypeCount());
    model.entries = static_cast<std::uint32_t>(c.catalog.EntryCount());
    model.typeRows = c.catalog.TypeRows();
    model.collectionRows = c.catalog.CollectionRows();
    model.missingNames = c.catalog.MissingNames();
    // The rarity categories with their counts, the way the collectible plugin
    // shows its categories.
    std::map<std::int32_t, std::uint32_t> counts;
    for (const auto& target : c.targets_) ++counts[target.specialType];
    for (std::int32_t rarity = 0; rarity < kRarityCount; ++rarity) {
        const auto found = counts.find(rarity);
        if (found == counts.end()) continue;
        CategoryRow row;
        row.id = rarity;
        row.label = kRarityNames[rarity];
        row.count = found->second;
        model.categories.push_back(std::move(row));
    }
    // The pet names of the map, with their counts. They are listed so the
    // player can pick one by name without typing it: the overlay does not
    // always take Chinese input.
    {
        std::map<std::string, std::uint32_t> names;
        for (const auto& entry : c.known_) {
            const auto& name = entry.second.petName;
            if (name.empty()) continue;
            // A name that is really the ids of an object is not a name.
            if (name.rfind("obj=", 0) == 0 || name.rfind("objId=", 0) == 0) continue;
            ++names[name];
        }
        for (const auto& [name, count] : names) {
            NameRow row;
            row.label = name;
            row.count = count;
            model.names.push_back(std::move(row));
        }
        // The names that are on the map most often come first.
        std::stable_sort(model.names.begin(), model.names.end(),
            [](const NameRow& left, const NameRow& right) {
                if (left.count != right.count) return left.count > right.count;
                return left.label < right.label;
            });
    }
    model.remoteGroups = c.remoteGroups_;
    model.remoteRareGroups = c.remoteRareGroups_;
    model.storePets = c.storePets_;
    model.mapIdCount = c.mapIdCount_;
    model.mapObjects = c.wholeMapIdCount_;
    model.mapKnown = c.wholeMapWithServer_;
    model.mapRare = c.wholeMapRare_;
    // The rare pets of the map, counted over everything the scans have found,
    // so the two numbers in the summary cannot disagree.
    std::uint32_t mapRareTotal = 0;
    for (const auto& entry : c.known_) if (entry.second.specialType) ++mapRareTotal;
    model.mapRare = mapRareTotal;
    model.petTotal = c.petTotal_;
    model.petKnown = c.petKnown_;
    model.areas = c.areas_.empty() ? c.cells_ : c.areas_;
    // The object-type breakdown: which kinds are on this map and how many.
    for (std::size_t index = 0; index < c.kinds_.size(); ++index) {
        const auto value = c.kinds_[index];
        const auto found = c.kindCounts_.find(value);
        if (found == c.kindCounts_.end() || found->second == 0) continue;
        const auto name = index < c.kindNames_.size() ? c.kindNames_[index] : std::string("kind");
        model.kindRows.push_back(name + "=" + std::to_string(found->second));
    }
    c.model.store(std::make_shared<Model>(std::move(model)));
}

void Fail(Context& c, const std::string& reason) {
    c.detail_ = reason;
    c.phase_ = Phase::Unavailable;
    if (c.core && c.core->log) {
        const std::string detail = "RarityScan: " + reason;
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
    }
    Publish(c);
}

// One frame of the scan, in a form the guard can call.
//
// The scan reads the game's memory. A read of a field that is not what it
// looks like can fault, and a fault inside the game takes the game down. The
// work is therefore done inside a guard: a fault is caught here, the scan
// stops, and the game keeps running.
struct StepFrame {
    Context* c;
    const Runtime* runtime;
};

void ScanStepBody(void* raw) {
    auto& frame = *static_cast<StepFrame*>(raw);
    auto& c = *frame.c;
    const Runtime& runtime = *frame.runtime;
    switch (c.phase_) {
        case Phase::Binding: {
            if (!ResolveMethods(runtime, c)) { Fail(c, c.detail_); return; }
            if (!ResolveKinds(runtime, c)) { Fail(c, c.detail_); return; }
            if (!ResolveCompletion(runtime, c)) { Fail(c, c.detail_); return; }
            if (c.settings.collectibles == 0) {
                // The pet rarity scan needs no catalogue, and the catalogue walk
                // over two game tables is the slow one.
                c.phase_ = Phase::Scanning;
                c.seen_.clear();
                c.kindIndex_ = 0;
                c.entityIndex_ = 0;
                c.entityLoaded_ = false;
                c.entities_ = 0;
                c.targets_.clear();
                c.stalls_ = 0;
                Publish(c);
                break;
            }
            c.catalog.Begin(c.keywords_);
            c.phase_ = Phase::Catalogue;
            Publish(c);
            break;
        }
        case Phase::Catalogue: {
            c.catalog.Step(runtime, c.methods_.data());
            if (!c.catalog.Pending()) {
                c.phase_ = Phase::Scanning;
                c.seen_.clear();
                c.kindIndex_ = 0;
                c.entityIndex_ = 0;
                c.entityLoaded_ = false;
                c.entities_ = 0;
                c.targets_.clear();
                c.stalls_ = 0;
                Publish(c);
            } else if (++c.tick_ % 15 == 0) {
                // The catalogue is a long walk over two game tables. Without a
                // published counter the window would sit on one line and look
                // frozen even while it is making progress.
                Publish(c);
            }
            break;
        }
        case Phase::Scanning: {
            // The whole-map list: every pet object of the scene, with the rarity
            // the server rolled for it.
            // The walk is long, so it reports itself now and then.
            if (c.core && c.core->log && (c.wholeMapIndex_ % 200 == 0)) {
                const std::string detail = "RarityScan: scanning, whole map step " +
                    std::to_string(c.wholeMapIndex_) + " of " + std::to_string(c.wholeMapIds_.size());
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
            }
            const auto whole = ScanWholeMapPets(runtime, c);
            if (whole == Walk::Fatal) { Fail(c, c.detail_); return; }
            // The game's own map UI list, when the client has it. It runs once:
            // a scan appends to the target list, so a second run would double
            // every row.
            if (!c.specialScanned_) {
                if (c.core && c.core->log) {
                    const std::string detail = "RarityScan: reading the game's own pet list";
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
                }
                const auto specials = ScanSpecialPets(runtime, c);
                if (specials == Walk::Fatal) { Fail(c, c.detail_); return; }
                c.specialScanned_ = true;
            }
            if (!c.wholeMapDone_) {
                if (++c.tick_ % 10 == 0) Publish(c);
                break;
            }
            // The area coverage, once the map walk is done.
            if (!c.areasDone_) {
                const auto areas = ScanAreas(runtime, c);
                if (areas == Walk::Fatal) { c.detail_ = "map areas unavailable"; }
                const auto cells = ScanCoverage(runtime, c);
                if (cells == Walk::Fatal) { Fail(c, c.detail_); return; }
                c.areasDone_ = true;
                Publish(c);
                break;
            }
            // The collectible catalogue walk is optional and independent.
            if (c.settings.collectibles != 0 && c.catalog.Ready()) {
                const auto walk = ScanStep(runtime, c);
                if (walk == Walk::Fatal) { Fail(c, c.detail_); return; }
                if (walk == Walk::Retry) {
                    ++c.stalls_;
                    if (c.stalls_ > 120) { Fail(c, "map not ready: " + c.detail_); return; }
                    if (c.stalls_ % 30 == 0) Publish(c);
                    break;
                }
                c.stalls_ = 0;
                if (c.kindIndex_ < c.kinds_.size()) {
                    if (++c.tick_ % 15 == 0) Publish(c);
                    break;
                }
            }
            c.phase_ = Phase::Ready;
            Publish(c);
            // The dump is written automatically: it is the fastest way to see
            // what the game actually returned.
            c.exportPending_ = true;
            // A pet that was caught a moment ago is still in the client's copy
            // of the server state, so the scan is repeated once after a short
            // wait to let that state arrive. It happens once per scan the
            // player asked for, never on its own.
            if (!c.recheckUsed_ && !c.recheckPending_) {
                c.recheckUsed_ = true;
                c.recheckPending_ = true;
                c.recheckWait_ = 120;
            }
            break;
        }
        default: break;
    }
}

// The guard around the scan. It reports what faulted and where.
bool GuardedStep(void* raw) noexcept {
    auto& frame = *static_cast<StepFrame*>(raw);
    auto& c = *frame.c;
    __try {
        ScanStepBody(raw);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // The message is built in a plain buffer: a fault must not allocate.
        char message[192]{};
        std::snprintf(message, sizeof(message), "RarityScan: a fault in the scan, phase %d, it stops here",
            static_cast<int>(c.phase_));
        if (c.core && c.core->log)
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_ERROR, StringView(message));
        c.faulted_ = true;
        return false;
    }
}

// The game's callback. It runs the scan under the guard, so that a fault in
// the game's memory does not take the game down.
CabbirdStatusV1 CABBIRD_CALL RuntimeWork(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    auto& c = *static_cast<Context*>(user);
    const Runtime runtime(*api);
    if (c.clearMapRequested.exchange(false)) {
        c.known_.clear();
        c.knownLoaded_ = true;
        c.petIds_.clear();
        c.petTotal_ = c.petKnown_ = 0;
        SaveKnown(c);
    }
    LoadKnown(c);
    if (c.exportPending_) {
        c.exportPending_ = false;
        WriteDump(runtime, c);
        SaveKnown(c);
    }
    StepFrame frame{&c, &runtime};
    if (!GuardedStep(&frame)) {
        // The scan is over: the game is still alive, so the plugin says what
        // happened and stops asking for more.
        Fail(c, "the scan stopped on a fault in the game's memory");
        return Ok();
    }
    return Ok();
}

// ---------------------------------------------------------------------------
// Catalogue export
// ---------------------------------------------------------------------------

// The state directory of the plugin, as the host manages it.
//
// Cabbird 1.1 maps the plugin image into the process by hand instead of
// letting the Windows loader do it, so the image is not in the loader's module
// list and the address of a function in it cannot be turned into a module
// handle. The host knows where the package and the plugin's state live, so it
// is asked instead. The module handle path is kept as a fallback for hosts
// that do not answer.
// A wide path as text, for the log.
std::string Narrow(const std::wstring& path) {
    if (path.empty()) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), static_cast<int>(path.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string text(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), static_cast<int>(path.size()),
        text.data(), size, nullptr, nullptr);
    return text;
}

std::wstring HostDirectory(const CabbirdCoreServiceV1* core, const CabbirdPluginStateServiceV1* state,
    bool stateDirectory) {
    // The two services answer in the same shape: a UTF-8 path and its size.
    const auto widen = [](const std::string& path) -> std::wstring {
        if (path.empty()) return {};
        // The host counts the terminating null in the size it reports, and a
        // multi-byte character is three bytes in UTF-8 but one in UTF-16. So
        // the nulls are dropped first and the width is asked for separately.
        std::string text = path;
        while (!text.empty() && text.back() == '\0') text.pop_back();
        if (text.empty()) return {};
        const auto characters = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
            nullptr, 0);
        if (characters <= 0) return {};
        std::wstring wide(static_cast<std::size_t>(characters), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
            wide.data(), characters);
        while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
        while (wide.size() > 1 && (wide.back() == L'\\' || wide.back() == L'/')) wide.pop_back();
        if (wide.empty()) return {};
        wide.push_back(L'\\');
        return wide;
    };
    if (stateDirectory) {
        if (state && state->directory) {
            std::vector<char> buffer(4096);
            size_t size = buffer.size();
            const auto status = state->directory(state->user, buffer.data(), &size);
            if (status.code == CABBIRD_STATUS_V1_OK && size > 0 && size < buffer.size())
                return widen(std::string(buffer.data(), size));
        }
    } else if (core && core->plugin_directory) {
        std::vector<char> buffer(4096);
        size_t size = buffer.size();
        const auto status = core->plugin_directory(core->user, buffer.data(), &size);
        if (status.code == CABBIRD_STATUS_V1_OK && size > 0 && size < buffer.size())
            return widen(std::string(buffer.data(), size));
    }
    // The older path: the plugin's own module tells where it sits.
    HMODULE module{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&HostDirectory), &module)) return {};
    std::vector<wchar_t> buffer(MAX_PATH * 4);
    const auto length = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) return {};
    std::wstring path(buffer.data(), length);
    const auto slash = path.find_last_of(L'\\');
    if (slash == std::wstring::npos) return {};
    path.resize(slash + 1);
    return path;
}

// The accessors of one class. The IL2CPP surface has no field enumeration,
// but the method list is readable, and a table row's getters ARE its fields.
Json ClassMethods(const Runtime& runtime, const char* namespaze, const char* name) {
    Json out = Json::array();
    auto* klass = runtime.FindClassAnyImage(namespaze, name);
    if (!klass) return out;
    const auto& api = runtime.Functions();
    void* iterator{};
    while (const auto* method = api.il2cpp_class_get_methods(klass, &iterator)) {
        const auto* methodName = api.il2cpp_method_get_name(method);
        if (!methodName) continue;
        std::string signature = methodName;
        signature += "(";
        for (std::uint32_t index{}; index < api.il2cpp_method_get_param_count(method); ++index) {
            if (index) signature += ",";
            signature += runtime.TypeName(api.il2cpp_method_get_param(method, index));
        }
        signature += ") -> ";
        signature += runtime.TypeName(api.il2cpp_method_get_return_type(method));
        out.push_back(std::move(signature));
    }
    return out;
}

// The host loads plugins from a per-session cache directory, so the dump and
// the accumulated list are written to the host's own state directory, which
// survives a session and is not watched as a plugin package.
//
// The host keeps a state directory per plugin, so the list is kept there. The
// older location, next to the host's own files, is used when the host does not
// provide one.
std::wstring RuntimeRoot(Context& c) {
    // The directory the host handed over while the plugin loaded.
    if (!c.stateDirectory_.empty()) return c.stateDirectory_;
    const auto own = HostDirectory(c.core, c.state, true);
    if (!own.empty()) {
        c.stateDirectory_ = own;
        return own;
    }
    // Without that service the directory next to the host's own files is used.
    // The plugin's own package directory is never used: the host watches it.
    auto path = HostDirectory(c.core, c.state, false);
    if (path.empty()) return {};
    // The directory ends with a separator; drop it so the last component can
    // be removed while walking up.
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    for (int level = 0; level < 12; ++level) {
        const auto candidate = path + L"\\Cabbird.Core.dll";
        if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
            const auto stateDirectory = path + L"\\state\\RarityScan\\";
            CreateDirectoryW(stateDirectory.c_str(), nullptr);
            return stateDirectory;
        }
        const auto slash = path.find_last_of(L'\\');
        if (slash == std::wstring::npos || slash < 3) break;
        path.resize(slash);
    }
    return {};
}

void LoadMapData(Context& c) {
    c.pluginDirectory_ = HostDirectory(c.core, c.state, false);
    if (c.pluginDirectory_.empty()) {
        if (c.core && c.core->log)
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                StringView("RarityScan: the plugin directory is unavailable"));
        return;
    }

    const auto directory = Narrow(c.pluginDirectory_);
    if (c.core && c.core->log) {
        const std::string detail = "RarityScan: the plugin is in " + directory;
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
    }
    const auto path = c.pluginDirectory_ + L"assets\\map-data.txt";
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        const std::string detail = "RarityScan: the path of the map of the plugin is not read: " +
            Narrow(path);
        if (c.core && c.core->log) c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        return;
    }

    std::string line;
    while (std::getline(file, line)) {
        std::istringstream row(line);
        std::int32_t worldId{}, objectId{};
        if (!(row >> worldId >> objectId) || worldId <= 0 || objectId <= 0) continue;
        ++c.mapDataGroups_;
        auto& points = c.mapData_[{worldId, objectId}];
        std::string token;
        while (row >> token) {
            MapMemberPoint point;
            if (sscanf_s(token.c_str(), "%d:%f,%f,%f", &point.petId,
                    &point.position.x, &point.position.y, &point.position.z) != 4 || point.petId <= 0 ||
                !std::isfinite(point.position.x) || !std::isfinite(point.position.y) ||
                !std::isfinite(point.position.z)) continue;
            points.push_back(point);
        }
        if (points.empty()) ++c.mapDataEmpty_;
        else ++c.mapDataWithPets_;
    }

    SYSTEMTIME local{};
    GetLocalTime(&local);
    char date[32]{};
    std::snprintf(date, sizeof(date), "%04u-%02u-%02u %02u:%02u",
        local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute);
    c.mapDataDate_ = date;
}

const MapMemberPoint* FindMapMember(const Context& c, std::int32_t worldId, std::int32_t objectId,
                                    std::int32_t petId, std::int32_t memberIndex) {
    const auto found = c.mapData_.find({worldId, objectId});
    if (found == c.mapData_.end()) return nullptr;
    const auto& points = found->second;
    if (memberIndex >= 0 && static_cast<std::size_t>(memberIndex) < points.size() &&
        (!petId || points[static_cast<std::size_t>(memberIndex)].petId == petId))
        return &points[static_cast<std::size_t>(memberIndex)];
    const MapMemberPoint* onlyMatch{};
    for (const auto& point : points) {
        if (point.petId != petId) continue;
        if (onlyMatch) return nullptr;
        onlyMatch = &point;
    }
    return onlyMatch;
}

// The accumulated list survives a restart: the server sends an area's objects
// only once, so the map's list is built over many sessions.
void LoadKnown(Context& c) {
    if (c.knownLoaded_) return;
    c.knownLoaded_ = true;
    const auto directory = RuntimeRoot(c);
    if (directory.empty()) return;
    const auto path = directory + L"rarity-scan-cache.json";
    std::ifstream file(path, std::ios::binary);
    if (!file) return;
    try {
        Json cache = Json::parse(file);
        if (!cache.is_object() || !cache.contains("pets") || !cache["pets"].is_object()) return;
        for (const auto& entry : cache["pets"].items()) {
            if (!entry.value().is_object()) continue;
            Target target;
            target.objectId = entry.value().value("objectId", 0);
            target.specialType = entry.value().value("specialType", 0);
            target.specialValue = entry.value().value("specialValue", 0);
            target.colorfulId = entry.value().value("colorfulId", 0);
            target.caughtCount = entry.value().value("caughtCount", 0u);
            target.caughtLimit = entry.value().value("caughtLimit", 0u);
            target.groupId = entry.value().value("groupId", 0);
            target.petId = entry.value().value("petId", 0);
            target.rarity = RarityLabel(target.specialType);
            target.category = target.rarity;
            target.kind = entry.value().value("kind", std::string("map"));
            target.name = entry.value().value("name", std::string());
            // The bare name is kept beside the shown one: the search runs over
            // it, and it is what a live entity is matched with.
            target.petName = entry.value().value("petName", std::string());
            // A record from an older version carries the ids in the name, and
            // sometimes in the name field of its own. A name that starts with
            // the id of an object is not a name.
            if (target.petName.rfind("obj=", 0) == 0 ||
                target.petName.rfind("objId=", 0) == 0) {
                target.petName.clear();
            }
            if (target.petName.empty()) {
                // A record from an older version has the name with the ids
                // appended. The bare name is what is before the first gap, and
                // a record that only carries ids has no name at all.
                const auto gap = target.name.find("  ");
                if (gap != std::string::npos) {
                    target.petName = target.name.substr(0, gap);
                } else if (target.name.rfind("obj=", 0) == 0) {
                    target.petName.clear();
                } else {
                    target.petName = target.name;
                }
            }
            target.completion = entry.value().value("completion", std::string("\u672a\u5b8c\u6210"));
            target.worldId = entry.value().value("worldId", 0);
            target.pointId = entry.value().value("pointId", 0);
            // An ordinary pet that a settled group once covered was never
            // really caught, so it is wild. The rare ones keep their state.
            if (!target.specialType && target.completion == "\u5df2\u5b8c\u6210") target.completion = "\u91ce\u751f";
            if (entry.value().contains("position") && entry.value()["position"].is_array()) {
                const auto& values = entry.value()["position"];
                for (std::size_t index = 0; index < values.size() && index < 3; ++index)
                    target.position[index] = values[index].get<double>();
            }
            if (target.objectId > 0) {
                c.known_[std::make_pair(target.worldId, target.objectId)] = std::move(target);
            }
        }
    } catch (...) {}
}

void SaveKnown(Context& c) {
    const auto directory = RuntimeRoot(c);
    if (directory.empty()) return;
    const auto path = directory + L"rarity-scan-cache.json";
    try {
    Json cache = Json::object();
    Json pets = Json::object();
    for (const auto& entry : c.known_) {
        const auto& target = entry.second;
        // The key carries the map as well: the same object id stands for a
        // different pet on another map.
        pets[std::to_string(target.worldId) + ":" + std::to_string(target.objectId)] =
            {{"objectId", target.objectId}, {"specialType", target.specialType},
            {"specialValue", target.specialValue}, {"colorfulId", target.colorfulId}, {"groupId", target.groupId},
            {"caughtCount", target.caughtCount}, {"caughtLimit", target.caughtLimit},
            {"petId", target.petId}, {"kind", target.kind}, {"name", target.name},
            {"petName", target.petName},
            {"completion", target.completion},
            {"worldId", target.worldId}, {"pointId", target.pointId},
            {"position", {target.position[0], target.position[1], target.position[2]}}};
    }
    cache["pets"] = std::move(pets);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return;
    file << cache.dump(2);
    } catch (...) {
        // A cache that cannot be written is not worth stopping for.
    }
}

void WriteDump(const Runtime& runtime, Context& c) {
    try {
    Json dump;
    dump["keywords"] = c.keywords_;
    // The name search, and what it found. This is the quickest way to see
    // whether the search itself works.
    dump["nameFilter"] = c.settings.nameFilter;
    {
        std::uint32_t matching = 0, named = 0, withName = 0;
        for (const auto& entry : c.known_) {
            const auto& target = entry.second;
            if (!target.petName.empty()) ++withName;
            if (!c.settings.nameFilter.empty() &&
                (NameMatches(c.settings.nameFilter, target.petName) ||
                 NameMatches(c.settings.nameFilter, target.name))) ++matching;
            if (target.completion == "\u5df2\u5b8c\u6210") ++named;
        }
        dump["filterMatches"] = matching;
        dump["knownWithName"] = withName;
        dump["knownTaken"] = named;
    }
    dump["failure"] = c.detail_;
    dump["entities"] = c.entities_;
    Json types = Json::array();
    for (const auto& [id, row] : c.catalog.Types()) {
        types.push_back({{"id", id}, {"show", row.show}, {"name", row.name}});
    }
    dump["types"] = std::move(types);
    // Every object-type enum member, its value and how many map objects carry
    // it. The pet kinds are not known ahead of time, so the enum is the ground
    // truth for "what else is on this map".
    Json kinds = Json::array();
    for (std::size_t index = 0; index < c.kinds_.size(); ++index) {
        const auto value = c.kinds_[index];
        const auto name = index < c.kindNames_.size() ? c.kindNames_[index] : std::string{};
        const auto count = c.kindCounts_.find(value) == c.kindCounts_.end() ? 0u : c.kindCounts_.at(value);
        Json ids = Json::array();
        const auto found = c.kindIds_.find(value);
        if (found != c.kindIds_.end()) for (const auto id : found->second) ids.push_back(id);
        kinds.push_back({{"name", name}, {"value", value}, {"count", count}, {"ids", std::move(ids)}});
    }
    dump["kinds"] = std::move(kinds);
    // The accessors of the classes that decide how a rarity is read. A table
    // row's getters ARE its fields, so this is the table schema.
    Json classes = Json::object();
    for (const auto& probe : kClassProbes) {
        const auto key = std::string(probe.namespaze) + "." + probe.name;
        classes[key] = ClassMethods(runtime, probe.namespaze, probe.name);
    }
    dump["classes"] = std::move(classes);
    Json entries = Json::array();
    for (const auto& [spawner, rows] : c.catalog.Entries()) {
        for (const auto& row : rows) {
            entries.push_back({{"spawner", spawner}, {"collectionId", row.collectionId},
                {"typeId", row.typeId}, {"name", row.name}});
        }
    }
    dump["entries"] = std::move(entries);
    Json targets = Json::array();
    for (const auto& target : c.targets_) {
        targets.push_back({{"mapId", target.mapId}, {"objectId", target.objectId}, {"petId", target.petId},
            {"groupId", target.groupId}, {"specialType", target.specialType}, {"rarity", target.rarity},
            {"kind", target.kind}, {"category", target.category}, {"name", target.name},
            {"completion", target.completion}, {"colorfulId", target.colorfulId},
            {"worldId", target.worldId}, {"pointId", target.pointId},
            {"position", {target.position[0], target.position[1], target.position[2]}}});
    }
    dump["targets"] = std::move(targets);
    // The map the player is in, and how the list is spread over the maps. The
    // range of the coordinates of every map shows whether the maps share one
    // coordinate system or not.
    {
        Json maps = Json::object();
        for (const auto& entry : c.known_) {
            const auto& target = entry.second;
            const auto key = std::to_string(target.worldId);
            if (!maps.contains(key)) {
                maps[key] = {{"count", 0}, {"min", {1e30, 1e30, 1e30}}, {"max", {-1e30, -1e30, -1e30}}};
            }
            auto& row = maps[key];
            row["count"] = row["count"].get<std::uint32_t>() + 1;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (target.position[axis] < row["min"][axis]) row["min"][axis] = target.position[axis];
                if (target.position[axis] > row["max"][axis]) row["max"][axis] = target.position[axis];
            }
        }
        dump["currentWorldId"] = c.worldId_;
        dump["worldName"] = c.worldName_;
        dump["maps"] = std::move(maps);
        // The names of the areas, so the map of every world can be checked.
        {
            Json areas = Json::object();
            for (const auto& [scene, name] : c.areaNames_) areas[std::to_string(scene)] = name;
            dump["areaNames"] = std::move(areas);
        }
    }
    dump["diagnostics"] = {{"storePets", c.storePets_}, {"remoteGroups", c.remoteGroups_},
        {"remoteRareGroups", c.remoteRareGroups_}, {"entities", c.entities_},
        {"mapIdCount", c.mapIdCount_}, {"probeMaps", c.probeMaps_}, {"probe", c.probe_},
        {"catalogTypes", c.catalog.TypeCount()}, {"catalogEntries", c.catalog.EntryCount()},
        {"typeRows", c.catalog.TypeRows()}, {"collectionRows", c.catalog.CollectionRows()},
        {"missingNames", c.catalog.MissingNames()}};
    dump["probe"] = c.probeJson;
    dump["rareDetail"] = c.rareDetail_;
    dump["noNameDetail"] = c.noNameDetail_;

    const auto text = dump.dump(2);
    // Only the host's own state directory is written to. The plugin package
    // directory is watched by the host, so a file written there would make it
    // reload the plugin again and again.
    std::vector<std::wstring> directories;
    const auto root = RuntimeRoot(c);
    if (!root.empty()) directories.push_back(root);
    if (directories.empty()) { Fail(c, "plugin directory unknown"); return; }
    bool written = false;
    for (const auto& directory : directories) {
        const auto path = directory + L"rarity-scan-dump.json";
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        if (!file) {
            if (c.core && c.core->log) {
                const auto detail = "RarityScan: cannot write " + Narrow(path);
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
            continue;
        }
        file << text;
        file.close();
        written = true;
    }
    if (!written) { Fail(c, "dump file could not be opened"); return; }
    if (c.core && c.core->log) {
        std::string detail = "RarityScan: dump written to rarity-scan-dump.json";
        for (const auto& directory : directories) detail += " | " + Narrow(directory);
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
    }
    } catch (...) {
        if (c.core && c.core->log) {
            const std::string detail = "RarityScan: the dump could not be written";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
    }
}

// ---------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------

std::string PositionText(const Target& target) {
    char buffer[128]{};
    std::snprintf(buffer, sizeof(buffer), "%.1f, %.1f, %.1f", target.position[0], target.position[1], target.position[2]);
    return buffer;
}

std::string PositionText(const Vector3& position) {
    char buffer[128]{};
    std::snprintf(buffer, sizeof(buffer), "%.1f, %.1f, %.1f", position.x, position.y, position.z);
    return buffer;
}

bool KeyDown(const CabbirdInputSnapshotV1& snapshot, std::uint32_t key) noexcept {
    return key < 256U && (snapshot.keys[key / 8U] & (1U << (key % 8U))) != 0;
}

std::string KeyName(const Context& c, std::uint32_t key) {
    if (!key) return c.text.Text("hotkey.none", "Unassigned");
    const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    const auto lparam = static_cast<LONG>(((scan & 0xFFU) << 16U) |
        ((scan & 0xFF00U) ? (1U << 24U) : 0U));
    wchar_t name[64]{};
    if (GetKeyNameTextW(lparam, name, static_cast<int>(std::size(name))) > 0) {
        const int size = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
        if (size > 1) {
            std::string result(static_cast<std::size_t>(size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, name, -1, result.data(), size, nullptr, nullptr);
            result.pop_back();
            return result;
        }
    }
    const std::string number = std::to_string(key);
    const std::string_view args[]{number};
    return c.text.Format("hotkey.key", "Key {0}", args);
}

void CABBIRD_CALL OnScanHotkey(void* raw, CabbirdGenerationHandleV1 handle,
                               const CabbirdInputSnapshotV1*) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (handle.id != c.scanHotkey.id || c.captureTarget != 0) return;
        c.command.store(Command::Scan);
        if (c.core && c.core->log)
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                StringView("RarityScan: the scan key fired"));
    } catch (...) {}
}

CabbirdStatusV1 BindScanHotkey(Context& c, std::uint32_t key) {
    CabbirdGenerationHandleV1 next{};
    if (key && c.input && c.input->register_hotkey) {
        const std::string id = std::string("rarity-scan.scan.") + std::to_string(key);
        CabbirdHotkeySpecV1 spec{sizeof(spec)};
        spec.id = StringView(id);
        spec.virtual_key = key;
        spec.flags = CABBIRD_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS;
        const auto status = c.input->register_hotkey(c.input->user, &spec, OnScanHotkey, &c, &next);
        if (!Succeeded(status)) return status;
    }
    if (c.scanHotkey.id && c.input && c.input->release_hotkey) {
        const auto status = c.input->release_hotkey(c.input->user, c.scanHotkey);
        if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) {
            if (next.id) static_cast<void>(c.input->release_hotkey(c.input->user, next));
            return status;
        }
    }
    c.scanHotkey = next;
    return Status(CABBIRD_STATUS_V1_OK);
}

void PollScanHotkeyCapture(Context& c) {
    if (!c.captureTarget || !c.input || !c.input->snapshot) return;
    if (HAS_UI_FIELD(c.ui, frame_state) &&
        !(c.ui->frame_state(c.ui->user) & CABBIRD_UI_FRAME_V1_WINDOW_FOCUSED)) {
        c.captureTarget = 0;
        if (c.core && c.core->log) c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
            StringView("RarityScan: the scan key capture was cancelled, the window is not focused"));
        return;
    }
    CabbirdInputSnapshotV1 snapshot{sizeof(snapshot)};
    if (!Succeeded(c.input->snapshot(c.input->user, &snapshot))) {
        if (c.core && c.core->log) c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
            StringView("RarityScan: the input of the game could not be read, the scan key is not set"));
        return;
    }
    for (std::uint32_t key = 8; key < 256; ++key) {
        if (!KeyDown(snapshot, key) || KeyDown(c.captureInput, key)) continue;
        c.captureTarget = 0;
        if (key == VK_ESCAPE) break;
        const auto next = key == VK_BACK ? 0U : key;
        const auto status = BindScanHotkey(c, next);
        c.hotkeyError = !Succeeded(status);
        if (!c.hotkeyError) c.settings.scanKey = next;
        if (c.core && c.core->log) {
            const std::string detail = c.hotkeyError ? std::string("RarityScan: the scan key could not be bound") :
                std::string("RarityScan: the scan key is now ") + KeyName(c, next);
            c.core->log(c.core->user, c.hotkeyError ? CABBIRD_CORE_LOG_LEVEL_V1_WARNING : CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                StringView(detail));
        }
        break;
    }
    c.captureInput = snapshot;
}

bool HasStringFilter(const std::vector<std::string>& values, std::string_view value) {
    return values.empty() || std::find(values.begin(), values.end(), value) != values.end();
}

bool HasIntFilter(const std::vector<std::int32_t>& values, std::int32_t value) {
    return values.empty() || std::find(values.begin(), values.end(), value) != values.end();
}

bool FilterButton(Context& c, const std::string& label, bool selected) {
    if (HAS_UI_FIELD(c.ui, button_selected))
        return c.ui->button_selected(c.ui->user, StringView(label), 0, 0, selected ? 1 : 0, 1) != 0;
    const std::string fallback = std::string(selected ? "[x] " : "[ ] ") + label;
    return c.ui->button_enabled(c.ui->user, StringView(fallback), 0, 0, 1) != 0;
}

template <typename T>
void ToggleFilter(std::vector<T>& selected, const std::vector<T>& all, const T& value) {
    const bool active = selected.empty() || std::find(selected.begin(), selected.end(), value) != selected.end();
    if (active) {
        if (selected.empty()) selected = all;
        selected.erase(std::remove(selected.begin(), selected.end(), value), selected.end());
    } else {
        selected.push_back(value);
        if (selected.size() == all.size()) selected.clear();
    }
}

int ProgressOf(const Target& target) {
    if (target.caughtCount == 0) return 0;
    if (target.caughtLimit && target.caughtCount >= target.caughtLimit) return 2;
    return 1;
}

bool TargetVisible(const Settings& settings, const Target& target) {
    const auto state = target.completion == "\u5df2\u5b8c\u6210" ? "done" :
        target.completion == "\u672a\u5b8c\u6210" ? "pending" :
        target.completion == "\u91ce\u751f" ? "wild" : "unknown";
    return HasStringFilter(settings.states, state) &&
        HasStringFilter(settings.sources, target.kind) &&
        HasIntFilter(settings.maps, target.worldId) &&
        HasIntFilter(settings.progress, ProgressOf(target));
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!c.window.id || !Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        int visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct End { Context& c; ~End() { c.windows->end(c.windows->user, c.window); } } end{c};
        if (!visible) return;

        PollScanHotkeyCapture(c);

        const auto model = c.model.load();
        const bool busy = model && (model->phase == Phase::Binding || model->phase == Phase::Catalogue ||
            model->phase == Phase::Scanning);

        c.ui->text(c.ui->user, StringView(c.text.Text("settings.keywords_label",
            "Rarity keywords (comma separated, matched against the localized category and item name)")));
        c.ui->input_text(c.ui->user, StringView(c.text.Text("settings.keywords", "Keywords")),
            c.keywordBuffer.data(), c.keywordBuffer.size(), 0);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.collectibles",
            "Also scan the collectible catalogue (slow, off by default)")), &c.settings.collectibles);

        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.show_taken",
            "Also show the pets that were already taken")), &c.settings.showTaken);
        // The game has several big maps. They share one set of coordinates,
        // so a pet of another map can be walked to as well.
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.current_map",
            "Only the pets of this map")), &c.settings.currentMapOnly);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.other_maps",
            "Also show the pets of the other maps")), &c.settings.showOtherMaps);
        if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("action.scan", "Scan")), 0, 0, !busy))
            c.command.store(Command::Scan);
        if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("action.export", "Export catalogue")), 0, 0, !busy))
            c.exportRequested.store(true);

        if (c.input && c.input->snapshot && c.input->register_hotkey) {
            const std::string keyLabel = c.captureTarget
                ? c.text.Text("hotkey.capture", "Press a key...")
                : c.text.Format("hotkey.scan", "Scan key: {0}",
                    std::array<std::string_view, 1>{KeyName(c, c.settings.scanKey)});
            const std::string buttonLabel = keyLabel + "###rarity-scan.scan-key";
            if (c.ui->button_enabled(c.ui->user, StringView(buttonLabel), 0, 0, 1)) {
                if (c.captureTarget) {
                    c.captureTarget = 0;
                } else if (Succeeded(c.input->snapshot(c.input->user, &c.captureInput))) {
                    c.captureTarget = 1;
                    c.hotkeyError = false;
                }
            }
            if (c.captureTarget) c.ui->text(c.ui->user,
                StringView(c.text.Text("hotkey.hint", "Backspace clears; Esc cancels.")));
            if (c.hotkeyError) c.ui->text(c.ui->user,
                StringView(c.text.Text("hotkey.error", "Could not bind the scan key.")));
        }

        // Empty selections mean all values. Clicking one of the selected
        // options first materializes the complete set, then removes it.
        const std::vector<std::string> allStates{"done", "pending", "wild", "unknown"};
        const std::vector<std::int32_t> allProgress{0, 1, 2};
        const auto toggleString = [&](std::vector<std::string>& selected, const std::vector<std::string>& all,
                                      const std::string& value, std::string label, std::string_view id) {
            const bool active = selected.empty() || std::find(selected.begin(), selected.end(), value) != selected.end();
            label += "##rs-filter-";
            label.append(id);
            if (FilterButton(c, label, active)) ToggleFilter(selected, all, value);
        };
        c.ui->text(c.ui->user, StringView(c.text.Text("filter.state", "State")));
        toggleString(c.settings.states, allStates, "done", c.text.Text("state.caught", "Caught"), "state-done");
        toggleString(c.settings.states, allStates, "pending",
            c.text.Text("filter.progress_open", "Still gives experience"), "state-pending");
        toggleString(c.settings.states, allStates, "wild",
            c.text.Text("filter.progress_none", "Never caught"), "state-wild");
        toggleString(c.settings.states, allStates, "unknown",
            c.text.Text("state.unknown", "Unknown"), "state-unknown");

        std::vector<std::string> allSources;
        if (model) for (const auto& target : model->targets)
            if (std::find(allSources.begin(), allSources.end(), target.kind) == allSources.end())
                allSources.push_back(target.kind);
        c.ui->text(c.ui->user, StringView(c.text.Text("filter.source", "Source")));
        for (const auto& source : allSources) {
            const auto label = source == "entity" ? c.text.Text("source.live", "Nearby") : source;
            toggleString(c.settings.sources, allSources, source, label, source);
        }

        std::vector<std::int32_t> allMaps = model ? model->worldIds : std::vector<std::int32_t>{};
        if (model && model->worldId && std::find(allMaps.begin(), allMaps.end(), model->worldId) == allMaps.end())
            allMaps.push_back(model->worldId);
        c.ui->text(c.ui->user, StringView(c.text.Text("filter.map", "Map")));
        for (const auto mapId : allMaps) {
            const auto* mapName = WorldName(mapId);
            const std::string label = (mapName ? std::string(mapName) : std::to_string(mapId)) +
                "##rs-filter-map-" + std::to_string(mapId);
            const bool active = HasIntFilter(c.settings.maps, mapId);
            if (FilterButton(c, label, active)) ToggleFilter(c.settings.maps, allMaps, mapId);
        }

        c.ui->text(c.ui->user, StringView(c.text.Text("filter.progress", "Progress")));
        const std::pair<std::int32_t, std::string> progressLabels[]{
            {0, c.text.Text("filter.progress_none", "Never caught")},
            {1, c.text.Text("filter.progress_open", "Still gives experience")},
            {2, c.text.Text("filter.progress_done", "Already full")}};
        for (const auto& [progress, labelText] : progressLabels) {
            const bool active = HasIntFilter(c.settings.progress, progress);
            const std::string label = labelText + "##rs-filter-progress-" + std::to_string(progress);
            if (FilterButton(c, label, active)) ToggleFilter(c.settings.progress, allProgress, progress);
        }
        if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("filter.all", "All")), 0, 0, 1)) {
            c.settings.states.clear();
            c.settings.sources.clear();
            c.settings.maps.clear();
            c.settings.progress.clear();
        }
        if (c.ui->checkbox) c.ui->checkbox(c.ui->user,
            StringView(c.text.Text("settings.prefer_unowned", "Prefer pets that are not caught full")), &c.settings.preferUnowned);
        if (c.ui->checkbox) c.ui->checkbox(c.ui->user,
            StringView(c.text.Text("settings.net_log", "Write received game messages to its log (debug)")), &c.settings.netLog);

        if (model) {
            switch (model->phase) {
                case Phase::Binding: c.ui->text(c.ui->user, StringView(c.text.Text("state.binding", "Binding to the game..."))); break;
                case Phase::Catalogue: c.ui->text(c.ui->user, StringView(c.text.Text("state.catalogue", "Reading the collectible catalogue..."))); break;
                case Phase::Scanning: c.ui->text(c.ui->user, StringView(c.text.Text("state.scanning", "Scanning the map..."))); break;
                case Phase::Ready: break;
                case Phase::Unavailable:
                    c.ui->text(c.ui->user, StringView(c.text.Text("state.unavailable", "Unavailable")));
                    if (!model->failure.empty()) {
                        if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(model->failure));
                        else c.ui->text(c.ui->user, StringView(model->failure));
                    }
                    break;
                default: break;
            }
            if (model->phase == Phase::Ready) {
                const std::string entities = std::to_string(model->entities), matched = std::to_string(model->matched),
                    types = std::to_string(model->types), entries = std::to_string(model->entries);
                const std::string_view args[]{entities, matched, types, entries};
                c.ui->text(c.ui->user, StringView(c.text.Format("state.summary",
                    "{0} map objects scanned; {1} rarity matches; {2} categories, {3} catalogue entries", args)));
            }            if (model->phase == Phase::Catalogue || model->phase == Phase::Scanning || model->phase == Phase::Ready) {
                const std::string typeRows = std::to_string(model->typeRows), collectionRows = std::to_string(model->collectionRows),
                    objects = std::to_string(model->entities), hits = std::to_string(model->matched);
                const std::string_view args[]{typeRows, collectionRows, objects, hits};
                c.ui->text(c.ui->user, StringView(c.text.Format("state.progress",
                    "catalogue: {0} types / {1} entries; map: {2} objects / {3} hits", args)));
                if (!model->failure.empty() && model->phase != Phase::Ready) {
                    if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(model->failure));
                    else c.ui->text(c.ui->user, StringView(model->failure));
                }
                // The diagnostic line comes first: it says which data source
                // answered, and it must not be pushed out of the window.
                if (model->remoteGroups || model->storePets || model->phase == Phase::Ready ||
                    model->phase == Phase::Catalogue || model->phase == Phase::Scanning) {
                    const std::string objects = std::to_string(model->remoteGroups),
                        rare = std::to_string(model->remoteRareGroups), store = std::to_string(model->storePets);
                    const std::string_view args[]{objects, rare, store};
                    c.ui->text(c.ui->user, StringView(c.text.Format("state.mapdata",
                        "server map cache: {0} objects, {1} rare groups; map list: {2}", args)));
                }
                // The whole-map walk: how many objects the map holds, how many
                // the server has state for, and how many of those are rare.
                if (model->mapObjects) {
                    const std::string objects = std::to_string(model->mapObjects),
                        known = std::to_string(model->mapKnown), rare = std::to_string(model->mapRare),
                        unknown = std::to_string(model->mapObjects > model->mapKnown
                            ? model->mapObjects - model->mapKnown : 0);
                    const std::string_view args[]{objects, known, rare, unknown};
                    c.ui->text(c.ui->user, StringView(c.text.Format("state.wholemap",
                        "whole map: {0} objects, {1} with server state, {2} rare, {3} unknown", args)));
                }
                // The rare pets of the map, and how many of them are taken.
                if (model->rareTotal || model->rareTaken) {
                    const std::string total = std::to_string(model->rareTotal),
                        taken = std::to_string(model->rareTaken),
                        left = std::to_string(model->rareTotal - model->rareTaken);
                    const std::string_view args[]{total, left, taken};
                    c.ui->text(c.ui->user, StringView(c.text.Format("state.rare",
                        "rare pets: {0} in total, {1} still there, {2} taken", args)));
                }
                // The object-type breakdown tells which kinds this map holds --
                // including the pet kinds, which are not known ahead of time.
                if (!model->kindRows.empty()) {
                    std::string line;
                    for (std::size_t index = 0; index < model->kindRows.size() && index < 24; ++index) {
                        if (index) line += "  ";
                        line += model->kindRows[index];
                    }
                    if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(line));
                    else c.ui->text(c.ui->user, StringView(line));
                }
            }
        }

        if (model && model->mapDataGroups) {
            const std::string withPets = std::to_string(model->mapDataWithPets),
                groups = std::to_string(model->mapDataGroups), empty = std::to_string(model->mapDataEmpty);
            const std::string_view args[]{withPets, groups, empty, model->mapDataDate};
            c.ui->text(c.ui->user, StringView(c.text.Format("state.map_data",
                "Map data: {0} of {1} groups have pets, {2} empty; recorded {3}", args)));
        }

        if (model && !model->categories.empty()) {
            // The rarity categories, the way the collectible plugin shows its
            // own: a checkbox per category with its count.
            c.ui->text(c.ui->user, StringView(c.text.Text("settings.rarity_categories",
                "Rarity categories (all selected by default)")));
            for (const auto& row : model->categories) {
                const bool all = c.settings.categories.empty();
                const bool on = all || std::find(c.settings.categories.begin(), c.settings.categories.end(), row.id) !=
                    c.settings.categories.end();
                int checked = on ? 1 : 0;
                const std::string label = row.label + " (" + std::to_string(row.count) + ")";
                c.ui->checkbox(c.ui->user, StringView(label), &checked);
                if ((checked != 0) == on) continue;
                // Leaving "all" makes the set explicit, so one category can be switched off.
                if (all)
                    for (const auto& other : model->categories) c.settings.categories.push_back(other.id);
                auto& ids = c.settings.categories;
                if (checked != 0) {
                    if (std::find(ids.begin(), ids.end(), row.id) == ids.end()) ids.push_back(row.id);
                } else {
                    ids.erase(std::remove(ids.begin(), ids.end(), row.id), ids.end());
                }
            }
            if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("settings.categories_all", "Select all")),
                    0, 0, !c.settings.categories.empty()))
                c.settings.categories.clear();
        }

        // The name search. It runs over the pets' own names, so typing part of
        // a name lists every pet that carries it.
        c.ui->text(c.ui->user, StringView(c.text.Text("settings.name_filter",
            "Search by pet name (Chinese works, leave empty for every pet)")));
        c.ui->input_text(c.ui->user, StringView(c.text.Text("settings.name_filter_short", "Name")),
            c.nameBuffer.data(), c.nameBuffer.size(), 0);

        // The names of the map as a list of buttons. The overlay does not
        // always take Chinese input, so the name can be picked instead of
        // typed. Clicking a name searches for it; clicking it again clears it.
        if (model && !model->names.empty()) {
            c.ui->text(c.ui->user, StringView(c.text.Text("settings.name_picker",
                "Pet names (click one to search for it)")));
            // The list follows the search: with a name in the box only the
            // names that carry it are listed, so the list stays short.
            const auto& filter = c.settings.nameFilter;
            constexpr std::size_t kNameColumns = 4;
            constexpr float kNameBoxHeight = 180.0f;
            std::size_t shown = 0;
            // The names sit in a box of their own, so the panel does not grow
            // with them and the list can be scrolled through. A child is
            // always closed, even when it does not open: the host checks the
            // balance of its own stack.
            const bool opened = c.ui->begin_child(c.ui->user, StringView("rarity-scan-names"),
                0.0f, kNameBoxHeight, CABBIRD_UI_CHILD_V1_NONE);
            if (opened) {
                if (c.ui->begin_table(c.ui->user, StringView("rarity-scan-names-grid"),
                        static_cast<int>(kNameColumns), CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                    std::size_t column = 0;
                    for (const auto& row : model->names) {
                        if (!filter.empty() && !NameMatches(filter, row.label)) continue;
                        if (column == 0) c.ui->table_next_row(c.ui->user);
                        column = (column + 1) % kNameColumns;
                        c.ui->table_next_column(c.ui->user);
                        // The label carries the count, so a pet the map holds
                        // only once still stands out.
                        std::string label = row.label + " (" + std::to_string(row.count) + ")";
                        const bool active = filter == row.label;
                        if (c.ui->button_enabled(c.ui->user, StringView(label), 0, 0, true)) {
                            if (active) {
                                c.settings.nameFilter.clear();
                                c.nameBuffer[0] = '\0';
                            } else {
                                c.settings.nameFilter = row.label;
                                std::snprintf(c.nameBuffer.data(), c.nameBuffer.size(), "%s", row.label.c_str());
                            }
                            c.publishRequested.store(true);
                            c.exportPending_ = true;
                        }
                        ++shown;
                    }
                    c.ui->end_table(c.ui->user);
                }
            }
            c.ui->end_child(c.ui->user);
            if (!filter.empty()) {
                if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("settings.name_clear",
                    "Clear the name search")), 0, 0, true)) {
                    c.settings.nameFilter.clear();
                    c.nameBuffer[0] = '\0';
                    c.publishRequested.store(true);
                    c.exportPending_ = true;
                }
            }
        }

        if (model && !model->areas.empty()) {
            // The coverage of the map: the areas the server has not told us
            // about yet are the ones still to be walked. Only the pet groups
            // are counted: the town's ordinary npcs never become known.
            std::uint32_t missing = 0, total = 0;
            for (const auto& area : model->areas) {
                if (area.kind != "grid") continue;
                missing += area.unknown;
                total += area.total;
            }
            const std::string missingText = std::to_string(missing), totalText = std::to_string(total),
                areaText = std::to_string(model->areas.size());
            const std::string_view areaArgs[]{missingText, totalText, areaText};
            c.ui->text(c.ui->user, StringView(c.text.Format("state.areas",
                "areas: {0}, {1} objects, {2} still unknown", areaArgs)));
            if (model->petTotal) {
                const std::string known = std::to_string(model->petKnown),
                    pets = std::to_string(model->petTotal);
                const std::string_view petArgs[]{known, pets};
                c.ui->text(c.ui->user, StringView(c.text.Format("state.pets",
                    "pets of the map: {0}/{1} known", petArgs)));
            }
            // The automatic sweep walks the map on its own.
            const bool sweeping = c.sweep_ != Sweep::Idle;
            const auto startSweep = [&](bool missingOnly) {
                c.sweepMissingOnly_ = missingOnly;
                c.sweepPoints_.clear();
                c.sweepVisits_.clear();
                for (const auto& area : model->areas) {
                    if (missingOnly && !area.unknown) continue;
                    const auto visits = c.sweepVisits_[area.areaId];
                    if (visits >= 2) continue;
                    SweepPoint point;
                    point.cellId = area.areaId;
                    if (area.hasUnknown) {
                        point.position[0] = area.unknownPosition.x;
                        point.position[1] = area.unknownPosition.y;
                        point.position[2] = area.unknownPosition.z;
                    } else if (area.hasCenter) {
                        point.position[0] = area.center.x;
                        point.position[1] = area.center.y;
                        point.position[2] = area.center.z;
                    } else {
                        continue;
                    }
                    c.sweepPoints_.push_back(point);
                }
                c.sweepIndex_ = 0;
                c.sweep_ = c.sweepPoints_.empty() ? Sweep::Idle : Sweep::Teleport;
            };
            const auto sweepLabel = sweeping
                ? c.text.Text("action.sweep_stop", "Stop the sweep")
                : c.text.Text("action.sweep_start", "Sweep the whole map");
            if (c.ui->button_enabled(c.ui->user,
                    StringView(sweepLabel), 0, 0, true)) {
                if (sweeping) {
                    c.sweep_ = Sweep::Idle;
                    c.sweepPoints_.clear();
                    c.sweepVisits_.clear();
                    c.sweepIndex_ = 0;
                    c.sweepLastKnown_ = c.petKnown_;
                    c.sweepIdle_ = 0;
                } else {
                    startSweep(false);
                }
            }
            if (!sweeping && c.ui->button_enabled(c.ui->user,
                    StringView(c.text.Text("action.sweep_missing", "Scan only unread groups")), 0, 0, true))
                startSweep(true);
            if (c.ui->button_enabled(c.ui->user,
                    StringView(c.text.Text("action.clear_map", "Clear map record and rescan")), 0, 0, 1))
                c.command.store(Command::ClearMap);
            if (sweeping) {
                const std::string done = std::to_string(c.sweepIndex_),
                    count = std::to_string(c.sweepPoints_.size());
                const std::string_view sweepArgs[]{done, count};
                c.ui->text(c.ui->user, StringView(c.text.Format("state.sweep",
                    "sweeping: {0}/{1} areas", sweepArgs)));
            }
        }

        if (model && !model->targets.empty()) {
            // The list shows the targets of the selected categories only.
            std::vector<const Target*> view;
            for (const auto& target : model->targets)
                if (RarityEnabled(c.settings, target.specialType) && TargetVisible(c.settings, target)) view.push_back(&target);
            if (c.settings.preferUnowned) {
                std::stable_sort(view.begin(), view.end(), [](const Target* left, const Target* right) {
                    const auto lp = ProgressOf(*left), rp = ProgressOf(*right);
                    if (lp != rp) return lp < rp;
                    return left->mapId < right->mapId;
                });
            }
            constexpr std::size_t kRowsPerPage = 20;
            if (view.empty()) {
                c.ui->text(c.ui->user, StringView(c.text.Text("table.filtered_empty",
                    "No target in the selected categories")));
            } else {
            const std::size_t pages = (view.size() + kRowsPerPage - 1) / kRowsPerPage;
            const auto page = std::min<std::size_t>(c.settings.page, pages - 1);
            c.settings.page = static_cast<std::uint32_t>(page);
            const std::string pageNumber = std::to_string(page + 1), pageCount = std::to_string(pages);
            const std::string_view pageArgs[]{pageNumber, pageCount};
            c.ui->text(c.ui->user, StringView(c.text.Format("table.page", "Page {0}/{1}", pageArgs)));
            if (c.ui->begin_table(c.ui->user, StringView("rarity-scan-results"), 9, CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                const auto cell = [&](std::string_view text) {
                    c.ui->table_next_column(c.ui->user);
                    if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(text));
                    else c.ui->text(c.ui->user, StringView(text));
                };
                c.ui->table_next_row(c.ui->user);
                cell(c.text.Text("table.kind", "Category")); cell(c.text.Text("table.name", "Name"));
                cell(c.text.Text("table.id", "Map ID")); cell(c.text.Text("table.position", "World coordinates"));
                cell(c.text.Text("table.completion", "Completion"));
                cell(c.text.Text("table.caught", "Caught {0}/{1}"));
                cell(c.text.Text("table.source", "Source")); cell(c.text.Text("table.map", "Map"));
                cell(c.text.Text("table.action", "Action"));
                const auto first = page * kRowsPerPage;
                for (std::size_t index = first; index < std::min(view.size(), first + kRowsPerPage); ++index) {
                    const auto& target = *view[index];
                    c.ui->table_next_row(c.ui->user);
                    cell(target.category); cell(target.name);
                    cell(std::to_string(target.mapId)); cell(PositionText(target));
                    // Persisted completion identifiers retain their original spelling for cache matching.
                    const auto& completion = target.completion;
                    cell(completion == "\u5df2\u5b8c\u6210" ? c.text.Text("completion.done", "Completed") :
                         completion == "\u672a\u5b8c\u6210" ? c.text.Text("completion.pending", "Incomplete") :
                         completion == "\u91ce\u751f" ? c.text.Text("completion.wild", "Wild") :
                         c.text.Text("state.unknown", "Unknown"));
                    const std::string caught = std::to_string(target.caughtCount),
                        limit = target.caughtLimit ? std::to_string(target.caughtLimit) : "?";
                    const std::string_view caughtArgs[]{caught, limit};
                    cell(c.text.Format("table.caught", "Caught {0}/{1}", caughtArgs));
                    cell(target.kind == "entity" ? c.text.Text("source.live", "Nearby")
                                                 : target.kind);
                    // The map the pet stands in. The maps share one set of
                    // coordinates, so a pet of another map can be walked to
                    // as well: the game loads the area that is there.
                    const bool here = !c.worldId_ || !target.worldId || target.worldId == c.worldId_;
                    if (here) {
                        const auto* name = WorldName(c.worldId_);
                        cell(name ? name : c.text.Text("table.map_here", "Here"));
                    } else {
                        const auto* name = WorldName(target.worldId);
                        cell(name ? name : std::to_string(target.worldId));
                    }
                    c.ui->table_next_column(c.ui->user);
                    // Only the pets of the map the player is in can be walked
                    // to: the game keeps one map loaded at a time.
                    const std::string label = std::string(c.text.Text("action.teleport", "Teleport")) +
                        "##teleport" + std::to_string(target.mapId);
                    if (c.ui->button_enabled(c.ui->user, StringView(label), 0, 0, here)) {
                        c.manualTarget.store(target.mapId);
                        c.manualRequested.store(true);
                    }
                }
                c.ui->end_table(c.ui->user);
            }
            if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("table.previous", "Previous page")), 0, 0, page > 0))
                c.settings.page = static_cast<std::uint32_t>(page - 1);
            if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("table.next", "Next page")), 0, 0, page + 1 < pages))
                c.settings.page = static_cast<std::uint32_t>(page + 1);
            }
        }
    } catch (...) {}
}

// ---------------------------------------------------------------------------
// Plugin lifecycle
// ---------------------------------------------------------------------------

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** out) noexcept {
    if (!host || !out) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *out = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->core = Host(host).Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID).get();
        // The state directory is optional: without it the plugin falls back to
        // the directory next to the host's own files.
        c->state = Host(host).Query<CabbirdPluginStateServiceV1>(CABBIRD_PLUGIN_STATE_SERVICE_V1_ID).get();
        // The host only answers the state directory outside the game and the
        // render callbacks, so it is read here, while the plugin loads.
        if (c->state && c->state->directory) {
            std::vector<char> buffer(4096);
            size_t size = buffer.size();
            const auto status = c->state->directory(c->state->user, buffer.data(), &size);
            if (status.code == CABBIRD_STATUS_V1_OK && size > 0 && size < buffer.size()) {
                std::string text(buffer.data(), size);
                while (!text.empty() && text.back() == '\0') text.pop_back();
                const auto characters = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                    nullptr, 0);
                if (characters > 0) {
                    std::wstring wide(static_cast<std::size_t>(characters), L'\0');
                    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                        wide.data(), characters);
                    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
                    while (wide.size() > 1 && (wide.back() == L'\\' || wide.back() == L'/')) wide.pop_back();
                    if (!wide.empty()) c->stateDirectory_ = wide + L'\\';
                }
            }
        }
        LoadMapData(*c);
        c->ui = Host(host).Query<CabbirdUiServiceV1>(CABBIRD_UI_SERVICE_V1_ID).get();
        c->windows = Host(host).Query<CabbirdWindowServiceV1>(CABBIRD_WINDOW_SERVICE_V1_ID).get();
        c->config = Host(host).Query<CabbirdConfigServiceV1>(CABBIRD_CONFIG_SERVICE_V1_ID).get();
        c->input = Host(host).Query<CabbirdInputServiceV1>(CABBIRD_INPUT_SERVICE_V1_ID).get();
        c->il2cpp = Host(host).Query<CabbirdIl2CppServiceV1>(CABBIRD_IL2CPP_SERVICE_V1_ID).get();
        c->player = Host(host).Query<CabbirdUnityPlayerServiceV1>(CABBIRD_UNITY_PLAYER_SERVICE_V1_ID).get();
        c->teleport = Host(host).Query<CabbirdUnityPlayerTeleportServiceV1>(CABBIRD_UNITY_PLAYER_TELEPORT_SERVICE_V1_ID).get();
        if (!c->ui || !c->ui->text || !c->ui->input_text || !c->ui->button_enabled || !c->ui->begin_table ||
            !c->ui->table_next_row || !c->ui->table_next_column || !c->ui->end_table ||
            !c->windows || !c->windows->register_window || !c->windows->release_window || !c->windows->state ||
            !c->windows->begin || !c->windows->end ||
            !c->config || !c->config->register_schema || !c->config->read ||
            !c->il2cpp || !c->il2cpp->with_runtime || !c->il2cpp->release_handles ||
            !c->player || !c->player->snapshot || !c->teleport || !c->teleport->teleport)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);

        CabbirdGenerationHandleV1 schema{};
        const auto registered = c->config->register_schema(c->config->user, StringView(kConfig), 1,
            {reinterpret_cast<const std::uint8_t*>(kSchema), std::strlen(kSchema)}, &schema);
        if (!Succeeded(registered)) return registered;

        std::size_t size{};
        std::uint32_t version{};
        const auto reading = c->config->read(c->config->user, StringView(kConfig), &version, {}, &size);
        if ((Succeeded(reading) || reading.code == CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) && size && size <= 4096 && version == 1) {
            std::vector<std::uint8_t> bytes(size);
            if (Succeeded(c->config->read(c->config->user, StringView(kConfig), &version, {bytes.data(), bytes.size()}, &size)) &&
                version == 1 && size <= bytes.size()) {
                try {
                    const auto stored = Json::parse(bytes.begin(), bytes.begin() + size);
                    const auto settings = stored.get<Settings>();
                    if (Valid(settings)) c->settings = settings;
                } catch (...) {}
            }
        }
        c->saves.Bind(host, c->config, kConfig, 1);
        c->options.store(std::make_shared<Settings>(c->settings));
        std::snprintf(c->keywordBuffer.data(), c->keywordBuffer.size(), "%s", c->settings.keywords.c_str());
        // The name search is shown in its own box, so the box starts with the
        // name that was stored. Without this the box would be empty while the
        // list is still filtered, and the first frame would clear the filter.
        std::snprintf(c->nameBuffer.data(), c->nameBuffer.size(), "%s", c->settings.nameFilter.c_str());
        c->keywords_ = SplitKeywords(c->settings.keywords);
        Publish(*c);
        *out = c.release();
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        const auto title = c.text.Text("window.title", "Rarity Scan");
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("rarity-scan");
        spec.title = StringView(title);
        spec.initial_width = 860;
        spec.initial_height = 480;
        spec.minimum_width = 100;
        spec.minimum_height = 100;
        spec.maximum_width = 8192;
        spec.maximum_height = 8192;
        spec.default_open = 1;
        const auto status = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (!Succeeded(status)) return status;
        if (c.input && c.input->register_hotkey && c.input->release_hotkey && c.settings.scanKey) {
            const auto bound = BindScanHotkey(c, c.settings.scanKey);
            c.hotkeyError = !Succeeded(bound);
        }
        return status;
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        c.command.store(Command::None);
        c.phase_ = Phase::Stopped;
        if (c.scanHotkey.id && c.input && c.input->release_hotkey) {
            static_cast<void>(c.input->release_hotkey(c.input->user, c.scanHotkey));
            c.scanHotkey = {};
        }
        if (!c.saves.Flush() && c.core && c.core->log) {
            const std::string detail = "RarityScan stop: settings flush refused";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
        if (c.window.id) {
            const auto status = c.windows->release_window(c.windows->user, c.window);
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND && status.code != CABBIRD_STATUS_V1_UNAVAILABLE) {
                // A teardown race, not a leak: the host revokes the window anyway.
            }
            c.window = {};
        }
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

void CABBIRD_CALL Unload(void* raw) noexcept {
    try { delete static_cast<Context*>(raw); } catch (...) {}
}

void CABBIRD_CALL Update(void* raw, double) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        // The keyword buffer is the user's input; the keyword list follows it.
        const std::string typed = c.keywordBuffer.data();
        if (typed != c.settings.keywords) {
            c.settings.keywords = typed;
            c.keywords_ = SplitKeywords(typed);
        }
        // The name search follows its own buffer, and the list is rebuilt when
        // it changes, so the filter is live while the player types.
        const auto typedName = c.nameBuffer.data();
        if (typedName != c.settings.nameFilter) {
            c.settings.nameFilter = typedName;
            c.publishRequested.store(true);
            // The dump follows the search, so what it found can be seen
            // without scanning again.
            c.exportPending_ = true;
        }

        const auto previous = c.options.load();
        if (!previous || *previous != c.settings) {
            c.options.store(std::make_shared<Settings>(c.settings));
            static_cast<void>(c.saves.Queue(Json(c.settings)));
        }
        if (c.publishRequested.exchange(false)) Publish(c);
        auto command = c.command.exchange(Command::None);
        if (command == Command::ClearMap) {
            c.clearMapRequested.store(true);
            command = Command::Scan;
        }
        if (command == Command::Scan) {
            // A scan the player asked for arms the follow-up scan; a scan the
            // plugin asked for does not.
            if (!c.internalScan_) c.recheckUsed_ = false;
            c.internalScan_ = false;
            c.phase_ = Phase::Binding;
            c.detail_.clear();
            c.targets_.clear();
            c.nodeTargets_.clear();
            c.entities_ = 0;
            c.seen_.clear();
            c.kindIndex_ = 0;
            c.entityIndex_ = 0;
            c.entityLoaded_ = false;
            // The whole-map walk and the one-shot scans start from scratch.
            c.wholeMapKinds_.clear();
            c.wholeMapIds_.clear();
            c.wholeMapKindIndex_ = 0;
            c.wholeMapIndex_ = 0;
            c.wholeMapGathering_ = true;
            c.wholeMapDone_ = false;
            c.wholeMapScanned_ = 0;
            c.wholeMapWithServer_ = 0;
            c.wholeMapNoServer_ = 0;
            c.wholeMapNoSync_ = 0;
            c.wholeMapWithSpecial_ = 0;
            c.wholeMapRare_ = 0;
            c.wholeMapHaveSpecial_ = 0;
            c.wholeMapWithResults_ = 0;
            c.wholeMapResultValues_.clear();
            c.wholeMapSyncClasses_.clear();
            c.nodes_.clear();
            c.nodesReady_ = false;
            c.appearanceSeen_.clear();
            c.appearanceNodes_ = 0;
            c.rareSeen_.clear();
            c.areas_.clear();
            c.cells_.clear();
            c.areasDone_ = false;
            c.recheckPending_ = false;
            c.recheckWait_ = 0;
            c.mapTargetsSeen_.clear();
            c.wholeMapIdKinds_.clear();
            c.rareDetail_ = Json::array();
            c.nodeLists_.clear();
            c.wholeMapIdsSet_.clear();
            c.wholeMapIdCount_ = 0;
            c.wholeMapCompleted_ = 0;
            c.wholeMapIncomplete_ = 0;
            c.wholeMapInactive_ = 0;
            c.wholeMapActive_ = 0;
            c.wholeMapStates_.clear();
            c.entitiesScanned_ = false;
            c.specialScanned_ = false;
            Publish(c);
        }
        if (c.exportRequested.exchange(false)) c.exportPending_ = true;
        if (c.manualRequested.exchange(false)) {
            const auto requested = c.manualTarget.exchange(0);
            const auto found = std::find_if(c.targets_.begin(), c.targets_.end(),
                [&](const Target& item) { return item.mapId == requested; });
            std::string failure;
            if (found == c.targets_.end()) failure = "not in the list";
            else if (!c.teleport) failure = "teleport service unavailable";
            else {
                CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
                const auto status = c.player->snapshot(c.player->user, &player);
                if (!Succeeded(status)) failure = "player snapshot failed";
                else {
                    CabbirdUnityPlayerWriteRequestV1 request{sizeof(request)};
                    request.entity_id = player.entity_id;
                    std::copy(found->position, found->position + 3, request.position);
                    const auto moved = c.teleport->teleport(c.teleport->user, &request);
                    if (!Succeeded(moved)) failure = "teleport failed=" + std::to_string(moved.code);
                }
            }
            if (!failure.empty() && c.core && c.core->log) {
                const std::string detail = "RarityScan teleport rejected: " + failure;
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
        }
        // The automatic sweep. It runs in the game thread: it teleports to the
        // next area the map still hides, waits for the server to send that
        // area's objects, and scans again from there.
        if (c.recheckPending_ && c.recheckWait_ > 0) {
            if (--c.recheckWait_ == 0) {
                c.recheckPending_ = false;
                c.internalScan_ = true;
                c.command.store(Command::Scan);
            }
        }
        if (c.sweep_ != Sweep::Idle) {
            switch (c.sweep_) {
                case Sweep::Teleport: {
                    if (c.sweepIndex_ >= c.sweepPoints_.size()) { c.sweep_ = Sweep::Idle; break; }
                    const auto& point = c.sweepPoints_[c.sweepIndex_];
                    bool moved = false;
                    if (c.teleport && c.player) {
                        CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
                        if (Succeeded(c.player->snapshot(c.player->user, &player))) {
                            CabbirdUnityPlayerWriteRequestV1 request{sizeof(request)};
                            request.entity_id = player.entity_id;
                            request.position[0] = point.position[0];
                            request.position[1] = point.position[1];
                            request.position[2] = point.position[2];
                            moved = Succeeded(c.teleport->teleport(c.teleport->user, &request));
                        }
                    }
                    if (moved) {
                        ++c.sweepVisits_[point.cellId];
                        c.sweepWait_ = 90;   // a second and a half for the server
                        c.sweep_ = Sweep::Wait;
                        if (c.core && c.core->log) {
                            char buffer[160]{};
                            std::snprintf(buffer, sizeof(buffer),
                                "RarityScan: sweep to %.0f, %.0f, %.0f (%zu/%zu) coverage %u/%u",
                                point.position[0], point.position[1], point.position[2],
                                c.sweepIndex_ + 1, c.sweepPoints_.size(), c.petKnown_, c.petTotal_);
                            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(buffer));
                        }
                    } else {
                        // This area cannot be reached; do not come back to it.
                        ++c.sweepVisits_[point.cellId];
                        ++c.sweepIndex_;
                        if (c.core && c.core->log) {
                            const std::string detail = "RarityScan: sweep teleport failed at " +
                                std::to_string(point.cellId);
                            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
                        }
                    }
                    break;
                }
                case Sweep::Wait: {
                    if (c.sweepWait_ > 0) { --c.sweepWait_; break; }
                    c.internalScan_ = true;
                    c.command.store(Command::Scan);
                    c.sweep_ = Sweep::Scan;
                    break;
                }
                case Sweep::Scan: {
                    if (c.phase_ != Phase::Ready) break;
                    ++c.sweepIndex_;
                    // The server never sends every object, so the coverage can
                    // not reach a hundred percent. The sweep is done when a few
                    // visits in a row bring nothing new.
                    const auto added = c.petKnown_ > c.sweepLastKnown_
                        ? c.petKnown_ - c.sweepLastKnown_ : 0;
                    c.sweepLastKnown_ = c.petKnown_;
                    c.sweepIdle_ = added ? 0 : c.sweepIdle_ + 1;
                    if (c.core && c.core->log) {
                        char buffer[200]{};
                        std::snprintf(buffer, sizeof(buffer),
                            "RarityScan: sweep step %zu, coverage %u/%u, %u new",
                            c.sweepIndex_, c.petKnown_, c.petTotal_, added);
                        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(buffer));
                    }
                    if (c.sweepIdle_ >= 3) {
                        if (c.core && c.core->log) {
                            char buffer[200]{};
                            std::snprintf(buffer, sizeof(buffer),
                                "RarityScan: sweep finished after %zu steps, coverage %u/%u",
                                c.sweepIndex_, c.petKnown_, c.petTotal_);
                            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(buffer));
                        }
                        c.sweep_ = Sweep::Idle;
                        c.sweepPoints_.clear();
                        break;
                    }
                    // The coverage the scan just produced decides what is still
                    // missing, so the sweep skips the areas that are done.
                    const auto model = c.model.load();
                    if (model) {
                        std::vector<SweepPoint> remaining;
                        for (const auto& area : model->areas) {
                            if (c.sweepMissingOnly_ && !area.unknown) continue;
                            const auto visits = c.sweepVisits_[area.areaId];
                            if (visits >= 2) continue;
                            SweepPoint point;
                            point.cellId = area.areaId;
                            if (area.hasUnknown) {
                                point.position[0] = area.unknownPosition.x;
                                point.position[1] = area.unknownPosition.y;
                                point.position[2] = area.unknownPosition.z;
                            } else if (area.hasCenter) {
                                point.position[0] = area.center.x;
                                point.position[1] = area.center.y;
                                point.position[2] = area.center.z;
                            } else {
                                continue;
                            }
                            remaining.push_back(point);
                        }
                        c.sweepPoints_ = std::move(remaining);
                    }
                    // The sweep is done when every pet of the map is known.
                    if (c.petTotal_ && c.petKnown_ >= c.petTotal_) {
                        if (c.core && c.core->log) {
                            char buffer[160]{};
                            std::snprintf(buffer, sizeof(buffer),
                                "RarityScan: sweep finished after %zu steps, coverage %u/%u",
                                c.sweepIndex_, c.petKnown_, c.petTotal_);
                            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(buffer));
                        }
                        c.sweep_ = Sweep::Idle;
                        c.sweepPoints_.clear();
                        break;
                    }
                    if (c.sweepIndex_ >= c.sweepPoints_.size()) c.sweepIndex_ = 0;
                    c.sweep_ = Sweep::Teleport;
                    break;
                }
                default: break;
            }
        }
        if (c.areaTeleportRequested.exchange(false)) {
            const auto area = c.areaTeleport.exchange({0.0, 0.0, 0.0});
            std::string failure;
            if (!c.teleport) failure = "teleport service unavailable";
            else {
                CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
                const auto status = c.player->snapshot(c.player->user, &player);
                if (!Succeeded(status)) failure = "player snapshot failed";
                else {
                    CabbirdUnityPlayerWriteRequestV1 request{sizeof(request)};
                    request.entity_id = player.entity_id;
                    request.position[0] = area[0];
                    request.position[1] = area[1];
                    request.position[2] = area[2];
                    const auto moved = c.teleport->teleport(c.teleport->user, &request);
                    if (!Succeeded(moved)) failure = "teleport failed=" + std::to_string(moved.code);
                    else {
                        // The server sends the new area's objects on arrival, so
                        // the scan has to run again from there.
                        c.command.store(Command::Scan);
                    }
                }
            }
            if (!failure.empty() && c.core && c.core->log) {
                const std::string detail = "RarityScan area teleport rejected: " + failure;
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
        }
        if (c.phase_ == Phase::Binding || c.phase_ == Phase::Catalogue || c.phase_ == Phase::Scanning ||
            c.exportPending_) {
            if (!Succeeded(c.il2cpp->with_runtime(c.il2cpp->user, RuntimeWork, &c))) Fail(c, "runtime callback failed");
        }
        static_cast<void>(c.options.load());
    } catch (...) {}
}

} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor)) return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
        cabbird::sdk::StringView("cabbird.rarity-scan"), cabbird::sdk::StringView("Rarity Scan"),
        cabbird::sdk::StringView("Cabbird"), cabbird::sdk::StringView("1.1.0"), Load, Start, Stop, Unload, Update, Draw};
    return {CABBIRD_STATUS_V1_OK, 0, {nullptr, 0}};
}
