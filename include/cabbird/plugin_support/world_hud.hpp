#pragma once

#include "cabbird/plugin_support/native_runtime.hpp"
#include "cabbird/plugin_support/camera_projection.hpp"
#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/plugin_support/world_hud_icons.hpp"
#include "cabbird/sdk/services/game_lifecycle.h"
#include "cabbird/sdk/services/ui_resources.h"

#include <chrono>
#include <limits>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace cabbird::plugins::world_hud {
using native::Object;
using native::Runtime;
using Clock = std::chrono::steady_clock;
constexpr auto kInt = "System.Int32";
constexpr auto kBool = "System.Boolean";
constexpr auto kString = "System.String";
constexpr auto kVector = "UnityEngine.Vector3";
constexpr auto kWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
constexpr auto kObjectKind = "Lens.Gameplay.Modules.Azur.EWorldObjectType";
constexpr auto kIds = "System.Collections.Generic.List<System.Int32>";
constexpr auto kUnit = "Azur.Gameplay.Units.World.WorldUnit";
constexpr auto kObjectData = "Azur.Gameplay.World.Service.Map.ObjectServerData";
constexpr auto kMapRow = "Azur.Gameplay.Table.TDWorldmap";

struct Point { float x{}, y{}, z{}; };
static_assert(sizeof(Point) == 3 * sizeof(float));

template<class T> T Get(Runtime& r, Object* o, std::string_view name, std::string_view type = native::ScalarName<T>(),
                        std::initializer_list<std::string_view> signature = {}, std::initializer_list<void*> args = {}) {
    return r.Value<T>(r.Invoke(r.Method(r.Api().v1.il2cpp_object_get_class(o), name, type, signature), o, args), type);
}

inline Object* Ref(Runtime& r, Object* o, std::string_view name, std::string_view type,
                   std::initializer_list<std::string_view> signature = {}, std::initializer_list<void*> args = {}) {
    return r.Invoke(r.Method(r.Api().v1.il2cpp_object_get_class(o), name, type, signature), o, args);
}

inline Object* Static(Runtime& r, std::string_view owner, std::string_view name, std::string_view type,
                      std::initializer_list<std::string_view> signature = {}, std::initializer_list<void*> args = {}) {
    return r.Invoke(r.Method(owner, name, type, signature, true), nullptr, args);
}

inline Object* TableRow(Runtime& r, std::string_view table, std::string_view row, std::int32_t id) {
    bool printError{};
    const auto* getter = r.TryMethod(table, "GetData", row, {kInt}, true);
    if (getter) return r.Invoke(getter, nullptr, {&id});
    return Static(r, table, "GetData", row, {kInt, kBool}, {&id, &printError});
}

// The game's table reader may own the ID list, leaving m_DataOffset empty.
// GetKeysEnumerator covers both table storage formats.
inline std::vector<std::int32_t> TableIds(Runtime& r, std::string_view type) {
    bool optional{};
    auto* table = Static(r, type, "GetInstance", type, {kBool}, {&optional});
    if (!table) return {};
    auto* keys = Ref(r, table, "GetKeysEnumerator", "@value");
    native::Require(keys != nullptr, "World HUD table keys unavailable");
    auto* cls = r.Api().v1.il2cpp_object_get_class(keys);
    const auto* next = r.Method(cls, "MoveNext", kBool);
    const auto* current = r.Method(cls, "get_Current", kInt);
    std::vector<std::int32_t> ids;
    while (r.Value<bool>(r.Invoke(next, keys)))
        ids.push_back(r.Value<std::int32_t>(r.Invoke(current, keys)));
    return ids;
}

inline std::string Name(Runtime& r, Object* row) {
    auto* name = Ref(r, row, "get_name", "Lens.Gameplay.Modules.BigWorld.Config.LangString");
    auto* value = name ? Ref(r, name, "get_value", kString) : nullptr;
    return value ? r.View().ReadString(value).value_or(std::string{}) : std::string{};
}

inline bool Valid(Point p) {
    const double position[]{p.x, p.y, p.z};
    return ValidVector(position);
}

inline double SquareDistance(Point p, const double origin[3]) {
    const double x = p.x - origin[0], y = p.y - origin[1], z = p.z - origin[2];
    return x*x + y*y + z*z;
}

struct Scene {
    std::int32_t id{};
    Object* map{};
    Object* manager{};
    std::string_view hidden{"loading"};
    Object* units{};
};
inline Scene CurrentScene(Runtime& r) {
    auto* world = Static(r, kWorld, "get_Instance", kWorld);
    if (!world || !Get<bool>(r, world, "get_inGame")) return {0, nullptr, nullptr, "outside_game"};
    auto* proxy = Static(r, kWorld, "get_proxyCenter", "Azur.Gameplay.World.Proxy.ProxyManager");
    constexpr auto worldType = "Azur.Gameplay.World.Proxy.EWorldType";
    if (!proxy || !Get<bool>(r, proxy, "get_worldStarted")) return {0, nullptr, nullptr, "world_start"};
    if (Get<std::int32_t>(r, proxy, "get_curWorldType", worldType) != r.Enum(worldType, "World"))
        return {0, nullptr, nullptr, "outside_world"};
    auto* service = Static(r, kWorld, "get_service", "Azur.Gameplay.World.Service.SceneService");
    if (!service || !Get<bool>(r, service, "get_inScene")) return {0, nullptr, nullptr, "scene_start"};
    auto* map = r.Ref(service, "map", "Azur.Gameplay.World.Service.Map.MapService");
    if (!map || !Get<bool>(r, map, "get_IsScenePrepared")) return {0, nullptr, nullptr, "map_prepare"};
    constexpr auto maskType = "Lens.Gameplay.UI.BlackMask.BlackMaskManager";
    auto* mask = Static(r, maskType, "get_Instance", maskType);
    if (mask && Get<bool>(r, mask, "get_IsAnyShowing")) return {0, nullptr, nullptr, "black_mask"};
    constexpr auto group = "Azur.Gameplay.EUIGroup";
    auto stack = r.Enum(group, "Stack");
    auto* page = Static(r, "Azur.Gameplay.UI.UIManager", "GetShowedTopPage", "Azur.Gameplay.UI.Page", {group}, {&stack});
    if (!page || r.TypeName(page) != "Lens.Gameplay.UI.PageMainCity")
        return {0, nullptr, nullptr, "other_page"};
    auto* manager = Static(r, kWorld, "get_WorldMapMgr", "Azur.Gameplay.World.WorldMapMgr");
    return {Get<std::int32_t>(r, world, "get_CurWorldId"), map, manager};
}

inline Object* MapIds(Runtime& r, const Scene& scene, std::int32_t kind, bool dynamic) {
    return Ref(r, scene.map, dynamic ? "GetObjectsIdByTypeFromRebornPos" : "GetObjectsIdByType", kIds,
               {kObjectKind}, {&kind});
}

inline std::vector<std::int32_t> CopyIds(Runtime& r, Object* collection) {
    if (!collection) return {};
    auto count = Get<std::int32_t>(r, collection, "get_Count");
    if (count == 0) return {};
    native::Require(count > 0 && count <= 100000, "World ID collection size is invalid");
    auto* values = r.Array(r.Class(kInt), static_cast<std::size_t>(count));
    std::int32_t start{};
    Ref(r, collection, "CopyTo", "System.Void", {"System.Int32[]", kInt}, {values, &start});
    std::vector<std::int32_t> result(static_cast<std::size_t>(count));
    // Marshal.Copy validates the managed array and writes to this vector only.
    // This avoids two managed calls and a boxed integer for every ID.
    auto destination = reinterpret_cast<std::uintptr_t>(result.data());
    Static(r, "System.Runtime.InteropServices.Marshal", "Copy", "System.Void",
        {"System.Int32[]", kInt, "System.IntPtr", kInt}, {values, &start, &destination, &count});
    return result;
}

inline Object* Unit(Runtime& r, const Scene& scene, std::int32_t id) {
    if (scene.units) {
        if (!Get<bool>(r, scene.units, "ContainsKey", kBool, {kInt}, {&id})) return nullptr;
        return Ref(r, scene.units, "get_Item", kUnit, {kInt}, {&id});
    }
    return scene.manager ? Ref(r, scene.manager, "GetWorldMapUnit", kUnit, {kInt}, {&id}) : nullptr;
}
inline Object* ActiveServerRecord(Runtime& r, const Scene& scene, std::int32_t id) {
    auto* server = Ref(r, scene.map, "GetServerData", kObjectData, {kInt}, {&id});
    return server && r.Read<bool>(server, "active", kBool) && !r.Read<bool>(server, "complete", kBool) ? server : nullptr;
}
inline Object* MapRow(Runtime& r, const Scene& scene, std::int32_t id) {
    auto world = scene.id;
    auto* row = Static(r, "Azur.Gameplay.Table.TDWorldmapTable", "GetData", kMapRow, {kInt, kInt}, {&id, &world});
    return row && Get<std::int32_t>(r, row, "get_id") == id ? row : nullptr;
}

struct Mark {
    std::int32_t id{};
    Point position{};
    std::string name;
    int have{}, limit{}, quality{};
    bool estimated{}, special{};
    std::string icon;
    int captionMetres{-1};
    std::string caption;
};

struct Candidate { double square; Mark* mark; };
// Scan::ready owns the marks. Rebuild the species index only when that list changes.
struct Selection {
    std::array<double, 3> origin{};
    double radius{-1};
    std::vector<Mark*> order;
    std::vector<Candidate> candidates;

    template<bool UniqueSpecies>
    const std::vector<Candidate>& Get(std::vector<Mark>& marks, const double position[3], double range) {
        if (range == radius && std::equal(origin.begin(), origin.end(), position)) return candidates;
        if (radius < 0) {
            order.reserve(marks.size());
            candidates.reserve(marks.size());
            for (auto& mark : marks) order.push_back(&mark);
            if constexpr (UniqueSpecies)
                std::stable_sort(order.begin(), order.end(), [](const Mark* a, const Mark* b) { return a->id < b->id; });
        }
        candidates.clear();
        for (auto* mark : order) {
            const auto square = SquareDistance(mark->position, position);
            if (!(square <= range * range)) continue;
            if constexpr (UniqueSpecies) {
                if (!candidates.empty() && candidates.back().mark->id == mark->id) {
                    auto& previous = candidates.back();
                    if (square < previous.square ||
                        (square == previous.square && previous.mark->estimated && !mark->estimated))
                        previous = {square, mark};
                    continue;
                }
            }
            candidates.push_back({square, mark});
        }
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            return a.square == b.square ? a.mark->id < b.mark->id : a.square < b.square;
        });
        std::copy_n(position, 3, origin.begin());
        radius = range;
        return candidates;
    }
};

// Compare the first marker with the active Unity camera before using either
// matrix for the other markers in this frame.
class Viewport {
    using Matrix = camera_projection::Matrix4;
    Matrix view_, projection_;
    bool batched_{};
public:
    Point Project(Runtime& r, Object* camera, Point point, bool check) {
        if (batched_) return camera_projection::ProjectPoint(point, view_, projection_, 1, 1);
        const auto actual = Get<Point>(r, camera, "WorldToViewportPoint", kVector, {kVector}, {&point});
        if (check) {
            view_ = Get<Matrix>(r, camera, "get_worldToCameraMatrix", "UnityEngine.Matrix4x4");
            projection_ = Get<Matrix>(r, camera, "get_projectionMatrix", "UnityEngine.Matrix4x4");
            const auto test = camera_projection::ProjectPoint(point, view_, projection_, 1, 1);
            batched_ = std::abs(actual.x-test.x) < 0.0001f && std::abs(actual.y-test.y) < 0.0001f &&
                       std::abs(actual.z-test.z) < 0.01f;
        }
        return actual;
    }
    bool Batched() const { return batched_; }
};

struct Projected { Point viewport; std::string caption; std::uint32_t ink{}; bool special{}, egg{}; HudIcon icon; };
using Overlay = std::vector<Projected>;
struct Display {
    Overlay rows;
    std::size_t records{};
    std::size_t completedPoints{};
    std::size_t inRange{};
};

struct Scan {
    std::size_t category{};
    std::size_t index{};
    Clock::time_point next{};
    std::vector<Mark> pending, ready;
    Selection selection;
    std::unordered_set<std::int32_t> seen;
    std::vector<std::int32_t> ids;
    std::size_t mapIds{}, rebornIds{}, loadedIds{}, loadedMatches{};
    std::string mapError;
};

template<class Scanner>
bool Step(Runtime& r, Scene scene, Scan& scan, Scanner& scanner, Clock::time_point now) {
    if (now < scan.next) return false;
    // Only native IDs cross callbacks. Both lookups use this frame's live dictionary.
    if (scene.manager) {
        if (auto* field = r.TryField(r.Api().v1.il2cpp_object_get_class(scene.manager), "m_AllWorldMapUnits",
                "System.Collections.Generic.Dictionary<System.Int32,Azur.Gameplay.Units.World.WorldUnit>"))
            scene.units = r.Read<Object*>(scene.manager, field);
    }
    auto remaining = 24;
    const auto deadline = Clock::now() + std::chrono::microseconds(450);
    constexpr auto kinds = Scanner::kinds;
    constexpr bool hasLoaded = requires { scanner.LoadedIds(r, scene, now); };
    constexpr std::size_t mapLists = kinds.size() * 2;
    while (scan.category < mapLists + hasLoaded && remaining && Clock::now() < deadline) {
        const bool loaded = scan.category == mapLists;
        auto kind = r.Enum(kObjectKind, kinds[loaded ? 0 : scan.category / 2]);
        if (scan.index == 0 && scan.ids.empty()) {
            if (scan.category == 0) scan.mapError.clear();
            if constexpr (hasLoaded) {
                if (loaded) {
                    auto units = scanner.LoadedIds(r, scene, now);
                    // Revisit map IDs even between full unit scans. Live positions override estimates.
                    scan.ids.assign(scan.seen.begin(), scan.seen.end());
                    for (auto id : units)
                        if (!scan.seen.contains(id)) scan.ids.push_back(id);
                    scan.loadedIds = scan.ids.size();
                    scan.loadedMatches = 0;
                }
            }
            if (!loaded) {
                const bool reborn = (scan.category & 1) != 0;
                if constexpr (hasLoaded) {
                    // A failure in the optional map list must not hide loaded eggs.
                    try {
                        scan.ids = CopyIds(r, MapIds(r, scene, kind, reborn));
                        if (!reborn && scan.ids.empty()) {
                            auto world = scene.id;
                            scan.ids = CopyIds(r, Ref(r, scene.map, "GetObjectsIdByType", kIds,
                                {kInt, kObjectKind}, {&world, &kind}));
                        }
                    } catch (const std::runtime_error& error) { scan.mapError = error.what(); }
                    (reborn ? scan.rebornIds : scan.mapIds) = scan.ids.size();
                } else scan.ids = CopyIds(r, MapIds(r, scene, kind, reborn));
            }
        }
        while (scan.index < scan.ids.size() && remaining && Clock::now() < deadline) {
            --remaining;
            const auto id = scan.ids[scan.index++];
            if (id <= 0) continue;
            if constexpr (hasLoaded) {
                if (loaded) {
                    try {
                        if (scanner.ReadLoaded(r, scene, scan.pending, id, kind)) ++scan.loadedMatches;
                    } catch (const std::runtime_error& error) { scan.mapError = error.what(); }
                    continue;
                }
                if (!scan.seen.insert(id).second) continue;
                try { scanner.Read(r, scene, scan.pending, id, kind); }
                catch (const std::runtime_error& error) { scan.mapError = error.what(); }
            } else if (scan.seen.insert(id).second) scanner.Read(r, scene, scan.pending, id, kind);
        }
        if (scan.index < scan.ids.size()) return false;
        ++scan.category;
        scan.index = 0;
        scan.ids.clear();
    }
    if (scan.category < mapLists + hasLoaded) return false;
    scan.selection = {};
    scan.pending.swap(scan.ready);
    scan.pending.clear();
    scan.category = 0;
    scan.seen.clear();
    scan.next = now + Scanner::interval;
    scanner.OnScanComplete();
    return true;
}

struct Rect { float x{}, y{}, w{}, h{}; };
inline bool Overlap(const Rect& a, const Rect& b) {
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}

inline void DrawEgg(const CabbirdUiServiceV1& ui, float x, float y, std::uint32_t ink) {
    constexpr std::array<std::array<float, 2>, 12> outline{{
        {0, -6}, {2, -5}, {4, -2}, {5, 1}, {4, 4}, {2, 6},
        {-2, 6}, {-4, 4}, {-5, 1}, {-4, -2}, {-2, -5}, {0, -6}
    }};
    for (std::size_t i = 1; i < outline.size(); ++i)
        ui.overlay_line(ui.user, x + outline[i - 1][0], y + outline[i - 1][1], x + outline[i][0], y + outline[i][1], ink, 1.5f);
}

struct MarkerLayout {
    struct Size {
        std::string caption;
        float font{}, width{}, height{};
    };
    std::vector<Size> sizes;
    std::vector<Rect> occupied;
};

inline std::size_t DrawMarkers(const CabbirdUiServiceV1& ui, const CabbirdTextureServiceV1* textures,
                               const Overlay& rows, MarkerLayout& layout, float fontPercent = 100.f) {
    float width{}, height{};
    ui.overlay_viewport_size(ui.user, &width, &height);
    if (width < 160 || height < 100) return 0;
    std::size_t iconsDrawn{};
    const float scale = std::clamp(height / 1080.0f, 0.75f, 1.75f);
    auto& occupied = layout.occupied;
    occupied.clear();
    occupied.reserve(rows.size());
    layout.sizes.resize(rows.size());
    for (const auto& row : rows) {
        auto dx = (row.viewport.x - 0.5f) * width;
        auto dy = (0.5f - row.viewport.y) * height;
        const bool behind = row.viewport.z <= 0;
        if (behind) { dx = -dx; dy = -dy; }
        const float inset = row.egg ? 180.0f : (dx >= 0 ? 330.0f : 160.0f);
        const float mx = std::max(1.0f, width / 2 - inset * scale);
        const float my = std::max(1.0f, height / 2 - (row.egg ? 48 : 65) * scale);
        const float edge = std::max(std::abs(dx) / mx, std::abs(dy) / my);
        const bool arrow = behind || edge > 1;
        if (arrow) {
            if (edge > 0) { dx /= edge; dy /= edge; }
            else { dx = 0; dy = my; }
        } else {
            dy = std::clamp(dy + (row.egg ? -22 : 24) * scale, -my, my);
        }
        const float font = std::round(15 * scale * (row.egg ? fontPercent / 100.f : 1.f));
        auto& size = layout.sizes[occupied.size()];
        if (size.font != font || size.caption != row.caption) {
            size.font = font;
            size.caption = row.caption;
            ui.overlay_measure_text(ui.user, StringView(row.caption), font, &size.width, &size.height);
        }
        const float tw = size.width, th = size.height;
        const float gap = row.egg ? std::max(21.f * scale, th + 4.f * scale) : 24.f * scale;
        const float icon = (row.egg ? 20 : 21) * scale;
        const float padding = (arrow ? 39 : 25) * scale;
        const float left = std::clamp(width / 2 + dx - padding, 2.f, std::max(2.f, width - tw - padding - 2));
        const float limit = height / 2 - (row.egg ? 48 : 58) * scale;
        Rect bounds{left, 0, std::max(tw + padding, (row.egg ? 86 : 180) * scale), gap - 0.1f};
        const float top = height / 2 - limit - gap / 2, bottom = height / 2 + limit - gap / 2;
        bounds.y = std::clamp(height / 2 + dy - gap / 2, top, bottom);
        // Work outwards from the target in both directions. Labels gathered
        // on a screen edge can easily fill more than five rows.
        auto above = bounds, below = bounds;
        for (const auto& rect : occupied)
            if (Overlap(below, rect)) below.y = rect.y + rect.h + 0.1f;
        if (below.y != bounds.y) {
            for (auto it = occupied.rbegin(); it != occupied.rend(); ++it)
                if (Overlap(above, *it)) above.y = it->y - gap;
            if (below.y <= bottom && (above.y < top || below.y - bounds.y <= bounds.y - above.y))
                bounds = below;
            else if (above.y >= top)
                bounds = above;
        }
        occupied.insert(std::lower_bound(occupied.begin(), occupied.end(), bounds.y,
            [](const Rect& r, float y) { return r.y < y; }), bounds);
        const float x = left + icon / 2, y = bounds.y + gap / 2;
        const float iw = icon * std::min(1.0f, row.icon.aspect), ih = icon / std::max(1.0f, row.icon.aspect);
        const auto drawn = textures && row.icon.handle.id && Succeeded(textures->draw_overlay(textures->user,
            row.icon.handle, x - iw / 2, y - ih / 2, iw, ih, 0xffffffffu));
        if (drawn) ++iconsDrawn;
        if (!drawn && row.egg) DrawEgg(ui, x, y, row.ink);
        if (!drawn && !row.egg) ui.overlay_circle(ui.user, x, y, 4 * scale, row.ink, 2);
        if (arrow) {
            const float angle = std::atan2(dy, dx);
            const float hx = left + (30 + 5 * std::cos(angle)) * scale, hy = y + 5 * scale * std::sin(angle);
            for (float branch : {angle + 2.45f, angle - 2.45f})
                ui.overlay_line(ui.user, hx, hy, hx + 8 * scale * std::cos(branch), hy + 8 * scale * std::sin(branch), row.ink, 2);
        }
        const float tx = std::round(left + padding), ty = std::round(y - th / 2);
        const auto outline = row.special ? 0xfaf5579cu : row.egg ? 0xf2050d14u : 0xfa12140au;
        const float stroke = row.special ? 1.15f : 1.0f;
        if (!row.egg && ui.overlay_rect_filled) {
            ui.overlay_rect_filled(ui.user, tx - 3, ty - 2, tw + 6, th + 4, 0xb52b2118, 3);
        } else {
            for (float ox : {-stroke, stroke})
                for (float oy : {-stroke, stroke})
                    ui.overlay_text(ui.user, tx + ox, ty + oy, StringView(row.caption), outline, font);
        }
        ui.overlay_text(ui.user, tx, ty, StringView(row.caption), row.ink, font);
    }
    return iconsDrawn;
}

template<class Scanner>
struct Plugin {
    struct Context {
        explicit Context(const CabbirdHostApiV1* host) : text(host) {}
        sdk::Localizer text;
        ConfigStore config;
        const CabbirdCoreServiceV1* core{};
        const CabbirdUiServiceV1* ui{};
        const CabbirdWindowServiceV1* windows{};
        const CabbirdUnityPlayerServiceV1* player{};
        const CabbirdIl2CppServiceV2* runtime{};
        const CabbirdTextureServiceV1* textures{};
        const CabbirdGameLifecycleServiceV1* lifecycle{};
        CabbirdGenerationHandleV1 window{}, cleanup{};
        native::Cache metadata;
        Scanner scanner;
        Scan scan;
        HudIcons icons;
        MarkerLayout layout;
        std::atomic_bool portraits{true};
        int portraitSetting{1};
        std::atomic<std::shared_ptr<const Display>> overlay;
        std::atomic<float> range{Scanner::defaultRange};
        std::atomic_bool debug{};
        std::atomic_bool nearest{};
        int nearestSetting{};
        std::atomic_size_t iconsDrawn{};
        std::atomic<std::uint64_t> drawMicros{}, drawCount{};
        Clock::time_point sampleStart{};
        std::uint64_t totalMicros{}, peakMicros{}, updates{};
        float rangeSetting{Scanner::defaultRange};
        float fontPercent{125.f};
        int debugSetting{};
        std::int32_t scene{};
        std::uint64_t generation{};
        Clock::time_point nextDraw{}, retry{}, lastPlayer{};
        std::string error, iconError, lastReport, mapWarning;
    };

    static void Log(Context& c, std::string_view message, std::uint32_t level) noexcept {
        if (c.core && c.core->log) c.core->log(c.core->user, level, StringView(message));
    }

    static void Report(Context& c, std::string message) {
        if (message == c.lastReport) return;
        c.lastReport = std::move(message);
        Log(c, std::string(Scanner::pluginId) + " " + c.lastReport, CABBIRD_CORE_LOG_LEVEL_V1_INFO);
    }

    static std::string Counts(const Context& c) {
        auto value = "scene=" + std::to_string(c.scene) + " records=" + std::to_string(c.scan.ready.size());
        if constexpr (!Scanner::uniqueSpecies)
            value += " static_ids=" + std::to_string(c.scan.mapIds) + " dynamic_ids=" + std::to_string(c.scan.rebornIds) +
                " units_checked=" + std::to_string(c.scan.loadedIds) + " matched=" + std::to_string(c.scan.loadedMatches);
        return value + c.scanner.Statistics();
    }

    static CabbirdStatusV1 CABBIRD_CALL Read(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
        auto& c = *static_cast<Context*>(raw);
        try {
            if (!api) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
            const auto now = Clock::now();
            Runtime r(*api, &c.metadata);
            const bool portraits = c.textures && c.portraits.load();
            if (c.textures) {
                // Complete a readback already in flight, but don't start the next one after disabling portraits.
                if (!portraits) c.icons.CancelQueued();
                try { c.icons.Tick(r, *c.textures, now); }
                catch (const std::exception& e) {
                    if (c.iconError != e.what()) {
                        c.iconError = e.what();
                        Log(c, c.iconError, CABBIRD_CORE_LOG_LEVEL_V1_WARNING);
                    }
                }
            }
            if (now < c.scan.next && (c.scan.ready.empty() || now < c.nextDraw)) return sdk::Ok();
            const auto p = ReadPlayer(c.player);
            const bool valid = PlayerValid(p);
            // During login the world classes are not loaded yet. The player
            // snapshot is already maintained by the host, so check it first.
            if (!valid) {
                if (c.scene && now - c.lastPlayer < std::chrono::milliseconds(150)) return sdk::Ok();
                c.overlay.store({});
                c.retry = now + std::chrono::milliseconds(100);
                if (c.debug.load()) Report(c, "hidden reason=player_unavailable");
                return sdk::Ok();
            }
            const auto scene = CurrentScene(r);
            c.lastPlayer = now;
            if (!scene.id || scene.id != c.scene || p.generation != c.generation) {
                if (c.scene) { c.scan = {}; c.scanner.OnSceneChange(); c.icons.OnSceneChange(); }
                c.overlay.store({});
                c.scene = scene.id;
                c.generation = p.generation;
            }
            const bool debug = c.debug.load();
            if (!debug) c.lastReport.clear();
            if (!scene.id) {
                c.overlay.store({});
                if (debug) Report(c, "hidden reason=" + std::string(scene.hidden));
                return sdk::Ok();
            }
            if constexpr (requires { c.scanner.Prepare(r); }) {
                if (!c.scanner.Prepare(r)) return sdk::Ok();
            }
            const auto completed = Step(r, scene, c.scan, c.scanner, now);
            if constexpr (!Scanner::uniqueSpecies) {
                if (completed && c.mapWarning != c.scan.mapError) {
                    c.mapWarning = c.scan.mapError;
                    if (!c.mapWarning.empty()) Log(c, "Egg HUD scan: " + c.mapWarning, CABBIRD_CORE_LOG_LEVEL_V1_WARNING);
                }
            }
            if (!completed && now < c.nextDraw) return sdk::Ok();
            c.nextDraw = now + std::chrono::milliseconds(Scanner::uniqueSpecies ? 33 : 16);
            if (c.scan.ready.empty()) {
                if (completed) {
                    auto display = std::make_shared<Display>();
                    if constexpr (!Scanner::uniqueSpecies) display->completedPoints = c.scanner.CompletedPoints();
                    c.overlay.store(std::move(display));
                }
                if (debug && completed) Report(c, Counts(c) + " displayed=0");
                return sdk::Ok();
            }
            auto* camera = Static(r, "UnityEngine.Camera", "get_main", "UnityEngine.Camera");
            if (!camera) { c.overlay.store({}); return sdk::Ok(); }
            const auto range = static_cast<double>(c.range.load());
            auto display = std::make_shared<Display>();
            display->records = c.scan.ready.size();
            if constexpr (!Scanner::uniqueSpecies) display->completedPoints = c.scanner.CompletedPoints();
            auto& next = display->rows;
            const auto& candidates = c.scan.selection.Get<Scanner::uniqueSpecies>(c.scan.ready, p.position, range);
            display->inRange = candidates.size();
            const auto visible = Scanner::uniqueSpecies && c.nearest.load() ?
                std::min<std::size_t>(8, candidates.size()) : candidates.size();
            next.reserve(visible);
            std::size_t estimated{}, known{}, petIcons{}, highlighted{}, paths{}, uploaded{};
            std::string progress;
            Viewport viewport;
            bool check = visible > 3;
            for (const auto& [square, mark] : std::span(candidates).first(visible)) {
                const auto view = viewport.Project(r, camera, mark->position, std::exchange(check, false));
                if (!std::isfinite(view.x) || !std::isfinite(view.y) || !std::isfinite(view.z)) continue;
                auto icon = portraits ? c.icons.Find(mark->icon, now) : HudIcon{};
                if constexpr (!Scanner::uniqueSpecies) {
                    if (portraits && !icon.handle.id)
                        icon = c.icons.Find("UI/Icon/MapNode/tex_icon_mapnode_kiboegg.png", now);
                }
                const auto metres = static_cast<int>(std::sqrt(square) + 0.5);
                if (metres != mark->captionMetres) {
                    mark->caption = Scanner::Caption(c.text, *mark, metres);
                    mark->captionMetres = metres;
                }
                next.push_back({view, mark->caption, Scanner::Color(*mark),
                    mark->special, !Scanner::uniqueSpecies, icon});
                if (debug && completed) {
                    paths += !mark->icon.empty();
                    uploaded += icon.handle.id != 0;
                    estimated += mark->estimated;
                    if constexpr (Scanner::uniqueSpecies) {
                        progress += " " + mark->name + " " + std::to_string(mark->have) + "/" + std::to_string(mark->limit);
                    } else {
                        known += mark->quality > 0;
                        petIcons += mark->icon.starts_with("UI/Icon/Pet/");
                        highlighted += mark->special;
                    }
                }
            }
            if (debug && completed) {
                auto report = Counts(c) + " range_m=" + Number(range, 0) + " displayed=" + std::to_string(next.size()) +
                    " in_range=" + std::to_string(display->inRange) + " batched=" + std::to_string(viewport.Batched()) +
                    " portraits=" + std::to_string(portraits) + " icon_paths=" + std::to_string(paths) + " uploaded=" + std::to_string(uploaded) +
                    " previous_frame_icons=" + std::to_string(c.iconsDrawn.load()) + c.icons.Statistics();
                if constexpr (Scanner::uniqueSpecies)
                    report += " group_positions=" + std::to_string(estimated) + progress;
                else
                    report += " map_only=" + std::to_string(estimated) + " quality_known=" + std::to_string(known) +
                        " quality_unknown=" + std::to_string(next.size() - known) +
                        " species_icons=" + std::to_string(petIcons) + " highlighted=" + std::to_string(highlighted);
                Report(c, std::move(report));
            }
            c.overlay.store(std::move(display));
            c.error.clear();
            return sdk::Ok();
        } catch (const std::exception& e) {
            c.overlay.store({});
            c.scan = {};
            c.scanner.OnSceneChange();
            c.retry = Clock::now() + std::chrono::seconds(2);
            try {
                if (c.error != e.what()) {
                    c.error = e.what();
                    Log(c, c.error, CABBIRD_CORE_LOG_LEVEL_V1_WARNING);
                }
            } catch (...) {}
        } catch (...) {
            c.overlay.store({});
        }
        return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
    }

    static void CABBIRD_CALL Update(void* raw, double) noexcept {
        auto& c = *static_cast<Context*>(raw);
        const auto start = Clock::now();
        if (start < c.retry) return;
        if (start < c.scan.next && (c.scan.ready.empty() || start < c.nextDraw) && !c.icons.HasWork()) return;
        const auto status = c.runtime->with_runtime_v2(c.runtime->user, Read, &c);
        if (!Succeeded(status)) c.overlay.store({});
        if (!c.debug.load()) { c.sampleStart = {}; return; }
        const auto end = Clock::now();
        if (c.sampleStart == Clock::time_point{}) c.sampleStart = start;
        const std::uint64_t us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
        c.totalMicros += us;
        c.peakMicros = std::max(c.peakMicros, us);
        ++c.updates;
        if (end - c.sampleStart >= std::chrono::seconds(10)) {
            const auto draws = c.drawCount.exchange(0);
            const auto drawing = c.drawMicros.exchange(0);
            char line[240]{};
            std::snprintf(line, sizeof(line), "%s sample updates=%llu game_us=%llu peak_us=%llu frames=%llu draw_us=%llu textures=%d",
                Scanner::pluginId, c.updates, c.totalMicros/c.updates, c.peakMicros, draws, draws ? drawing/draws : 0,
                c.textures != nullptr);
            Log(c, line, CABBIRD_CORE_LOG_LEVEL_V1_INFO);
            c.totalMicros = c.peakMicros = c.updates = 0;
            c.sampleStart = end;
        }
    }

    static void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
        auto& c = *static_cast<Context*>(raw);
        try {
            const auto overlay = c.overlay.load();
            const bool drawing = overlay && !overlay->rows.empty();
            const bool measure = c.debug.load() && drawing;
            const auto start = measure ? Clock::now() : Clock::time_point{};
            c.iconsDrawn.store(drawing ? DrawMarkers(*c.ui, c.portraits.load() ? c.textures : nullptr, overlay->rows, c.layout, c.fontPercent) : 0);
            if (measure) {
                c.drawMicros.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
                ++c.drawCount;
            }
            CabbirdWindowStateV1 state{sizeof(state)};
            if (!Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
            std::int32_t visible{};
            if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
            struct End {
                Context& c;
                ~End() { c.windows->end(c.windows->user, c.window); }
            } end{c};
            if (!visible) return;
            const auto changed = c.ui->slider_float(c.ui->user, StringView(Scanner::RangeLabel(c.text)), &c.rangeSetting,
                50, Scanner::maxRange);
            bool fontChanged{};
            if constexpr (requires { Scanner::FontLabel(c.text); })
                fontChanged = c.ui->slider_float(c.ui->user, StringView(Scanner::FontLabel(c.text)),
                    &c.fontPercent, 75.f, 220.f) != 0;
            bool limitChanged{};
            if constexpr (Scanner::uniqueSpecies)
                limitChanged = c.ui->checkbox(c.ui->user, StringView(Scanner::NearestLabel(c.text)), &c.nearestSetting) != 0;
            const bool portraitChanged = c.textures && c.ui->checkbox(c.ui->user,
                StringView(Scanner::IconLabel(c.text)), &c.portraitSetting);
            const auto debugChanged = c.ui->checkbox(c.ui->user, StringView(Scanner::DebugLabel(c.text)), &c.debugSetting);
            if (overlay && c.ui->text_wrapped)
                c.ui->text_wrapped(c.ui->user, StringView(Scanner::Summary(c.text, *overlay)));
            if (!changed && !fontChanged && !debugChanged && !limitChanged && !portraitChanged) return;
            c.range.store(c.rangeSetting);
            c.portraits.store(c.portraitSetting != 0);
            c.debug.store(c.debugSetting != 0);
            Json value{{"range_m", c.rangeSetting}, {"debug", c.debugSetting}, {"portraits", c.portraitSetting}};
            if constexpr (requires { Scanner::FontLabel(c.text); }) value["font_percent"] = c.fontPercent;
            if constexpr (Scanner::uniqueSpecies) {
                c.nearest.store(c.nearestSetting != 0);
                value["nearest"] = c.nearestSetting;
            }
            if (!c.config.Queue(std::move(value)))
                Log(c, "Could not queue world HUD settings", CABBIRD_CORE_LOG_LEVEL_V1_WARNING);
        } catch (...) {}
    }

    static CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
        if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
        *output = nullptr;
        try {
            auto c = std::make_unique<Context>(host);
            c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
            const auto ui = sdk::Host(host).Query<CabbirdUiServiceV1>(CABBIRD_UI_SERVICE_V1_ID);
            if (ui && ui->struct_size >= offsetof(CabbirdUiServiceV1, overlay_glass_ring_sector))
                c->ui = ui.get();
            c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
            c->player = Query<CabbirdUnityPlayerServiceV1>(host, CABBIRD_UNITY_PLAYER_SERVICE_V1_ID);
            const auto* textures = Query<CabbirdTextureServiceV1>(host, CABBIRD_TEXTURE_SERVICE_V1_ID);
            c->lifecycle = Query<CabbirdGameLifecycleServiceV1>(host, CABBIRD_GAME_LIFECYCLE_SERVICE_V1_ID);
            if (textures && textures->struct_size >= sizeof(*textures) && textures->request && textures->release &&
                textures->draw_overlay && c->lifecycle && c->lifecycle->register_stop_cleanup && c->lifecycle->unregister_stop_cleanup)
                c->textures = textures;
            const auto runtime = sdk::Host(host).Query<CabbirdIl2CppServiceV2>(CABBIRD_IL2CPP_SERVICE_V2_ID, 2);
            if (runtime && runtime->struct_size >= sizeof(CabbirdIl2CppServiceV2)) c->runtime = runtime.get();
            if (!c->runtime || !c->runtime->with_runtime_v2 || !c->player || !c->player->snapshot ||
                !c->ui || !c->ui->slider_float || !c->ui->checkbox || !c->ui->overlay_viewport_size ||
                !c->ui->overlay_circle || !c->ui->overlay_line || !c->ui->overlay_rect_filled ||
                !c->ui->overlay_measure_text || !c->ui->overlay_text || !c->windows || !c->windows->state ||
                !c->windows->begin || !c->windows->end || !c->windows->register_window || !c->windows->release_window)
                return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
            auto schema = ObjectSchema({{"range_m", NumberSchema(50, Scanner::maxRange)}, {"debug", ToggleSchema()}});
            schema["properties"]["portraits"] = ToggleSchema();
            if constexpr (requires { Scanner::FontLabel(c->text); })
                schema["properties"]["font_percent"] = NumberSchema(75, 220);
            if constexpr (Scanner::uniqueSpecies) schema["properties"]["nearest"] = ToggleSchema();
            const auto status = c->config.Bind(host, Scanner::pluginId, schema);
            if (!Succeeded(status)) return status;
            try {
                if (const auto v = c->config.Read()) {
                    const auto range = v->value("range_m", Scanner::defaultRange);
                    const auto debug = v->value("debug", 0);
                    const auto portraits = v->value("portraits", 1);
                    if (Toggle(portraits)) c->portraitSetting = portraits;
                    if constexpr (requires { Scanner::FontLabel(c->text); }) {
                        const float percent = v->value("font_percent", c->fontPercent);
                        if (Range(percent, 75, 220)) c->fontPercent = percent;
                    }
                    if (Range(range, 50, Scanner::maxRange)) c->rangeSetting = range;
                    if (Toggle(debug)) c->debugSetting = debug;
                    if constexpr (Scanner::uniqueSpecies) {
                        const auto nearest = v->value("nearest", 0);
                        if (Toggle(nearest)) c->nearestSetting = nearest;
                        c->nearest.store(c->nearestSetting != 0);
                    }
                }
            } catch (const Json::exception&) {}
            c->range.store(c->rangeSetting);
            c->portraits.store(c->portraitSetting != 0);
            c->debug.store(c->debugSetting != 0);
            *output = c.release();
            return sdk::Ok();
        } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
    }

    static CabbirdStatusV1 CABBIRD_CALL CleanupIcons(void* raw) noexcept {
        auto& c = *static_cast<Context*>(raw);
        if (!c.icons.NeedsCleanup()) return sdk::Ok();
        return c.runtime->with_runtime_v2(c.runtime->user, [](void* data, const CabbirdIl2CppApiV2* api) noexcept {
            auto& context = *static_cast<Context*>(data);
            try {
                Runtime runtime(*api, &context.metadata);
                context.icons.Stop(runtime);
                return sdk::Ok();
            } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
        }, raw);
    }

    static CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
        auto& c = *static_cast<Context*>(raw);
        try {
            if (c.textures) {
                const auto status = c.lifecycle->register_stop_cleanup(c.lifecycle->user, CleanupIcons, &c, &c.cleanup);
                if (!Succeeded(status)) c.textures = nullptr;
            }
            const auto title = Scanner::Title(c.text);
            CabbirdWindowSpecV1 spec{};
            spec.struct_size = sizeof(spec);
            spec.id = StringView(Scanner::pluginId);
            spec.title = StringView(title);
            spec.initial_width = 430;
            spec.initial_height = Scanner::uniqueSpecies ? 282 : 193;
            spec.minimum_width = 220;
            spec.minimum_height = 100;
            spec.maximum_width = 1200;
            spec.maximum_height = 800;
            spec.default_open = 1;
            return c.windows->register_window(c.windows->user, &spec, &c.window);
        } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
    }
    static CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
        auto& c = *static_cast<Context*>(raw);
        if (!c.config.Stop()) return Status(CABBIRD_STATUS_V1_FAILED);
        if (c.cleanup.id) {
            const auto status = c.lifecycle->unregister_stop_cleanup(c.lifecycle->user, c.cleanup);
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) return status;
            c.cleanup = {};
        }
        if (!c.window.id) return sdk::Ok();
        const auto result = c.windows->release_window(c.windows->user, c.window);
        if (!Succeeded(result) && result.code != CABBIRD_STATUS_V1_NOT_FOUND) return result;
        c.window = {};
        return sdk::Ok();
    }
    static void CABBIRD_CALL Unload(void* raw) noexcept { delete static_cast<Context*>(raw); }
    static CabbirdStatusV1 Entry(CabbirdPluginDescriptorV1* d) noexcept {
        if (!d || d->struct_size < sizeof(*d)) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
        *d = {sizeof(*d), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR, StringView(Scanner::pluginId),
            StringView(Scanner::title), StringView("CarolBicsi"), StringView("1.0.0"), Load, Start, Stop, Unload, Update, Draw};
        return sdk::Ok();
    }
};
} // namespace cabbird::plugins::world_hud
