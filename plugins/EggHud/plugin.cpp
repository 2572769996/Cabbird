#include "cabbird/plugin_support/world_hud.hpp"

namespace {
using namespace cabbird::plugins;
using namespace cabbird::plugins::world_hud;

constexpr auto kEggRow = "Azur.Gameplay.Table.TDPetEgg";
constexpr auto kEggTable = "Azur.Gameplay.Table.TDPetEggTable";
constexpr auto kSpawnerRow = "Azur.Gameplay.Table.TDWorldSpawner";
constexpr auto kDynamicRow = "Azur.Gameplay.Table.WorldMapObjCfgData";

struct Style { std::string name; int quality{}; bool special{}; };

// These are game strings, not UI labels: only the prefix before the egg name counts.
bool IsSpecial(std::string_view name) {
    constexpr std::string_view prefixes[]{
        "\u72EC\u7279\u306A", "\u8F1D\u304F", "\u8B0E\u306E",
        "\u5947\u7279", "\u7A00\u6709", "\u73CD\u7A00", "\u7F55\u89C1", "\u7F55\u898B",
        "\u7279\u6B8A", "\u5065\u5EB7", "\u795E\u79D8", "\u661F\u5F69",
        "\u95EA\u8000", "\u9583\u8000", "\u95EA\u5149", "\u9583\u5149",
        "\u6052\u5149", "\u6046\u5149", "\u5F02\u8272", "\u7570\u8272"};
    return std::any_of(std::begin(prefixes), std::end(prefixes), [&](auto prefix) { return name.starts_with(prefix); });
}

class EggHud final {
public:
    static constexpr auto pluginId = "cabbird.egg-hud";
    static constexpr auto title = "Wild Egg HUD";
    static constexpr std::array kinds{"KiboEgg"};
    static constexpr auto interval = std::chrono::milliseconds(900);
    static constexpr float defaultRange = 5000, maxRange = 50000;
    static constexpr bool uniqueSpecies = false;

    static std::string Title(const cabbird::sdk::Localizer& text) { return text.Text("window.title", "Wild Egg HUD"); }
    static std::string RangeLabel(const cabbird::sdk::Localizer& text) { return text.Text("range.label", "Range (m)"); }
    static std::string DebugLabel(const cabbird::sdk::Localizer& text) { return text.Text("debug.label", "Log scan results"); }
    static std::uint32_t Color(const Mark& mark) {
        constexpr std::array<std::uint32_t, 7> color{0xffc2b5abu, 0xfff5f2f0u, 0xff94ed7au, 0xffffc46bu,
            0xffff94c7u, 0xff4dc4ffu, 0xff6b78ffu};
        return color[static_cast<std::size_t>(std::clamp(mark.quality, 0, 6))];
    }
    static std::string Caption(const cabbird::sdk::Localizer& text, const Mark& mark, double distance) {
        const auto label = mark.name.empty() ? text.Text("mark.egg", "Wild Kibo Egg") : mark.name;
        const auto metres = Number(distance, 0);
        if (mark.estimated) return Format(text, "mark.estimated", "{0}  ~{1} m", {label, metres});
        return Format(text, "mark.live", "{0}  {1} m", {label, metres});
    }

    void OnSceneChange() {}
    void OnScanComplete() {}

    // Loaded units may reach the scene before their map record is published.
    // The loaded-unit scan shares the same per-frame budget as the map lists.
    static Object* LoadedIds(Runtime& r, const Scene& scene) {
        if (!scene.manager) return nullptr;
        auto* units = r.Ref(scene.manager, "m_AllWorldMapUnits",
            "System.Collections.Generic.Dictionary<System.Int32,Azur.Gameplay.Units.World.WorldUnit>");
        if (!units) return nullptr;
        // Dictionary keys are read from a stable snapshot per scan. This only
        // copies native integer IDs; engine objects never survive the callback.
        return Ref(r, units, "get_Keys", "@ref");
    }
    static bool MatchesLoaded(Runtime& r, const Scene& scene, std::int32_t id, std::int32_t kind) {
        auto* unit = Unit(r, scene, id);
        return unit && r.Read<std::int32_t>(unit, "ObjectType", kObjectKind) == kind &&
            Get<bool>(r, unit, "get_LogicActive");
    }

    bool Prepare(Runtime& r) {
        if (qualityReady_) return true;
        bool optional{};
        auto* table = Static(r, kEggTable, "GetInstance", kEggTable, {kBool}, {&optional});
        if (!table) return false;
        auto* enumerator = Ref(r, table, "GetKeysEnumerator", "@value");
        if (!enumerator) return false;
        for (int skip{}; skip < qualityRows_; ++skip)
            if (!Get<bool>(r, enumerator, "MoveNext")) return FinishQuality();
        for (int rows{}; rows < 12; ++rows) {
            if (!Get<bool>(r, enumerator, "MoveNext")) return FinishQuality();
            ++qualityRows_;
            const auto id = Get<std::int32_t>(r, enumerator, "get_Current");
            auto* row = TableRow(r, kEggTable, kEggRow, id);
            if (!row || Get<std::int32_t>(r, row, "get_id") != id) continue;
            const auto item = Get<std::int32_t>(r, row, "get_worldItemId");
            const auto quality = Get<std::int32_t>(r, row, "get_rarity");
            if (item <= 0) continue;
            const auto [q, inserted] = quality_.try_emplace(item, quality);
            if (!inserted && q->second != quality) q->second = 0;
        }
        return false;
    }

    void Read(Runtime& r, const Scene& scene, std::vector<Mark>& pending, std::int32_t id, std::int32_t kind) {
        auto* unit = Unit(r, scene, id);
        if (unit && r.Read<std::int32_t>(unit, "ObjectType", kObjectKind) == kind &&
            Get<bool>(r, unit, "get_LogicActive")) {
            Append(r, pending, id, Get<Point>(r, unit, "get_logicPosition", kVector),
                Get<std::int32_t>(r, unit, "get_SpawnerId"), false);
            return;
        }
        auto* server = ActiveServerRecord(r, scene, id);
        if (!server) return;
        Point position{};
        std::int32_t spawner{};
        auto* dynamic = Ref(r, scene.map, "GetDynamicData", kDynamicRow, {kInt}, {&id});
        if (dynamic && r.Read<std::int32_t>(dynamic, "worldMapId", kInt) == id) {
            const auto map = r.Read<std::int32_t>(dynamic, "mapId", kInt);
            if (map > 0 && map != scene.id) return;
            spawner = r.Read<std::int32_t>(dynamic, "spawnerId", kInt);
            position = r.Read<Point>(dynamic, "pos", kVector);
        } else {
            auto* row = MapRow(r, scene, id);
            if (!row) return;
            spawner = Get<std::int32_t>(r, row, "get_spawnerId");
            position = Get<Point>(r, row, "get_Position", kVector);
        }
        if (r.Read<bool>(server, "hasBornPositionSet", kBool))
            position = r.Read<Point>(server, "bornPosition", kVector);
        Append(r, pending, id, position, spawner, true);
    }

private:
    bool FinishQuality() { qualityReady_ = true; return true; }

    void Append(Runtime& r, std::vector<Mark>& pending, std::int32_t id, Point point, std::int32_t spawnerId, bool estimated) {
        if (!Valid(point)) return;
        auto style = styles_.find(spawnerId);
        if (style == styles_.end()) {
            Style next{};
            auto resourceId = spawnerId;
            if (spawnerId > 0) {
                auto* row = TableRow(r, "Azur.Gameplay.Table.TDWorldSpawnerTable", kSpawnerRow, spawnerId);
                if (row && Get<std::int32_t>(r, row, "get_id") == spawnerId) {
                    next.name = Name(r, row);
                    next.special = IsSpecial(next.name);
                    resourceId = Get<std::int32_t>(r, row, "get_resourceId");
                }
            }
            if (const auto found = quality_.find(resourceId); found != quality_.end()) next.quality = found->second;
            style = styles_.emplace(spawnerId, std::move(next)).first;
        }
        pending.push_back({id, point, style->second.name, 0, 0, style->second.quality, estimated, style->second.special});
    }

    std::unordered_map<std::int32_t, Style> styles_;
    std::unordered_map<std::int32_t, int> quality_;
    int qualityRows_{};
    bool qualityReady_{};
};
} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    return Plugin<EggHud>::Entry(descriptor);
}
