#pragma once

#include "cabbird/plugin_support/native_runtime.hpp"
#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/sdk/services/ui_resources.h"

#include <chrono>
#include <limits>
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

struct Scene { std::int32_t id{}; Object* map{}; Object* manager{}; };
inline Scene CurrentScene(Runtime& r) {
    auto* world = Static(r, kWorld, "get_Instance", kWorld);
    if (!world || !Get<bool>(r, world, "get_inGame")) return {};
    auto* proxy = Static(r, kWorld, "get_proxyCenter", "Azur.Gameplay.World.Proxy.ProxyManager");
    constexpr auto worldType = "Azur.Gameplay.World.Proxy.EWorldType";
    if (!proxy || !Get<bool>(r, proxy, "get_worldStarted") ||
        Get<std::int32_t>(r, proxy, "get_curWorldType", worldType) != r.Enum(worldType, "World")) return {};
    auto* service = Static(r, kWorld, "get_service", "Azur.Gameplay.World.Service.SceneService");
    if (!service || !Get<bool>(r, service, "get_inScene")) return {};
    auto* map = r.Ref(service, "map", "Azur.Gameplay.World.Service.Map.MapService");
    if (!map || !Get<bool>(r, map, "get_IsScenePrepared")) return {};
    constexpr auto maskType = "Lens.Gameplay.UI.BlackMask.BlackMaskManager";
    auto* mask = Static(r, maskType, "get_Instance", maskType);
    if (mask && Get<bool>(r, mask, "get_IsAnyShowing")) return {};
    constexpr auto group = "Azur.Gameplay.EUIGroup";
    auto stack = r.Enum(group, "Stack");
    auto* page = Static(r, "Azur.Gameplay.UI.UIManager", "GetShowedTopPage", "Azur.Gameplay.UI.Page", {group}, {&stack});
    if (!page || r.TypeName(page) != "Lens.Gameplay.UI.PageMainCity") return {};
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
};

struct Projected { Point viewport; std::string caption; std::uint32_t ink{}; bool special{}, egg{}; };
using Overlay = std::vector<Projected>;

struct Scan {
    std::size_t category{};
    std::size_t index{};
    Clock::time_point next{};
    std::vector<Mark> pending, ready;
    std::unordered_set<std::int32_t> seen;
    std::vector<std::int32_t> ids;
};

template<class Scanner>
bool Step(Runtime& r, const Scene& scene, Scan& scan, Scanner& scanner, Clock::time_point now) {
    if (now < scan.next) return false;
    auto remaining = 24;
    const auto deadline = Clock::now() + std::chrono::microseconds(900);
    constexpr auto kinds = Scanner::kinds;
    constexpr bool hasLoaded = requires { scanner.LoadedIds(r, scene); };
    constexpr std::size_t mapLists = kinds.size() * 2;
    while (scan.category < mapLists + hasLoaded && remaining && Clock::now() < deadline) {
        const bool loaded = scan.category == mapLists;
        const auto kind = r.Enum(kObjectKind, kinds[loaded ? 0 : scan.category / 2]);
        if (scan.index == 0 && scan.ids.empty()) {
            if constexpr (hasLoaded)
                if (loaded) scan.ids = CopyIds(r, scanner.LoadedIds(r, scene));
            if (!loaded) scan.ids = CopyIds(r, MapIds(r, scene, kind, (scan.category & 1) != 0));
        }
        while (scan.index < scan.ids.size() && remaining && Clock::now() < deadline) {
            --remaining;
            const auto id = scan.ids[scan.index++];
            if (id <= 0 || !scan.seen.insert(id).second) continue;
            if constexpr (hasLoaded)
                if (loaded && !scanner.MatchesLoaded(r, scene, id, kind)) continue;
            scanner.Read(r, scene, scan.pending, id, kind);
        }
        if (scan.index < scan.ids.size()) return false;
        ++scan.category;
        scan.index = 0;
        scan.ids.clear();
    }
    if (scan.category < mapLists + hasLoaded) return false;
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

inline void DrawMarkers(const CabbirdUiServiceV1& ui, const Overlay& rows) {
    float width{}, height{};
    ui.overlay_viewport_size(ui.user, &width, &height);
    if (width < 160 || height < 100) return;
    std::array<Rect, 64> occupied{};
    std::size_t count{};
    for (const auto& row : rows) {
        auto dx = (row.viewport.x - 0.5f) * width;
        auto dy = (0.5f - row.viewport.y) * height;
        const bool behind = row.viewport.z <= 0;
        if (behind) { dx = -dx; dy = -dy; }
        float tw{}, th{};
        ui.overlay_measure_text(ui.user, StringView(row.caption), 0, &tw, &th);
        Rect bounds{0, 0, tw + 30.0f, th + 8.0f};
        const auto mx = (width - bounds.w) * 0.5f - 6;
        const auto my = (height - bounds.h) * 0.5f - 6;
        if (mx <= 0 || my <= 0) continue;
        const auto edge = std::max(std::abs(dx) / mx, std::abs(dy) / my);
        const bool arrow = behind || edge > 1;
        if (arrow) {
            if (edge > 0.001f) { dx /= edge; dy /= edge; }
            else { dx = 0; dy = my; }
        }
        const auto baseY = (height - bounds.h) * 0.5f + dy;
        bounds.x = (width - bounds.w) * 0.5f + dx;
        bool vacant{};
        for (int step : {0, 1, -1, 2, -2, 3, -3}) {
            bounds.y = std::clamp(baseY + step * (bounds.h + 3), 6.0f, height - bounds.h - 6.0f);
            if (std::none_of(occupied.begin(), occupied.begin() + count, [&](const auto& b) { return Overlap(bounds, b); })) {
                vacant = true; break;
            }
        }
        if (!vacant || count == occupied.size()) continue;
        occupied[count++] = bounds;
        if (row.special)
            ui.overlay_rect_filled(ui.user, bounds.x - 1, bounds.y - 1, bounds.w + 2, bounds.h + 2, 0xffff79b4u, 8);
        ui.overlay_rect_filled(ui.user, bounds.x, bounds.y, bounds.w, bounds.h, 0xe8221c20u, 7);
        const auto x = bounds.x + 12, y = bounds.y + bounds.h * 0.5f;
        if (arrow) {
            const float angle = std::atan2(dy, dx);
            const float hx = x + 5 * std::cos(angle), hy = y + 5 * std::sin(angle);
            for (float branch : {angle + 2.45f, angle - 2.45f})
                ui.overlay_line(ui.user, hx, hy, hx + 8 * std::cos(branch), hy + 8 * std::sin(branch), row.ink, 2);
        } else if (row.egg) {
            DrawEgg(ui, x, y, row.ink);
        } else {
            ui.overlay_circle(ui.user, x, y, 4, row.ink, 2);
        }
        ui.overlay_text(ui.user, bounds.x + 23, bounds.y + 4, StringView(row.caption), row.ink, 0);
    }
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
        CabbirdGenerationHandleV1 window{};
        native::Cache metadata;
        Scanner scanner;
        Scan scan;
        std::atomic<std::shared_ptr<const Overlay>> overlay;
        std::atomic<float> range{Scanner::defaultRange};
        std::atomic_bool debug{};
        float rangeSetting{Scanner::defaultRange};
        int debugSetting{};
        std::int32_t scene{};
        std::uint64_t generation{};
        Clock::time_point nextDraw{}, retry{};
        std::string error;
    };

    static void Log(Context& c, std::string_view message, std::uint32_t level) noexcept {
        if (c.core && c.core->log) c.core->log(c.core->user, level, StringView(message));
    }

    static CabbirdStatusV1 CABBIRD_CALL Read(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
        auto& c = *static_cast<Context*>(raw);
        try {
            if (!api) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
            const auto now = Clock::now();
            Runtime r(*api, &c.metadata);
            const auto p = ReadPlayer(c.player);
            const auto scene = PlayerValid(p) ? CurrentScene(r) : Scene{};
            if (!scene.id || scene.id != c.scene || p.generation != c.generation) {
                if (c.scene) { c.scan = {}; c.scanner.OnSceneChange(); }
                c.overlay.store({});
                c.scene = scene.id;
                c.generation = p.generation;
            }
            if (!scene.id) return sdk::Ok();
            if constexpr (requires { c.scanner.Prepare(r); }) {
                if (!c.scanner.Prepare(r)) return sdk::Ok();
            }
            const auto completed = Step(r, scene, c.scan, c.scanner, now);
            if (completed && c.debug.load())
                Log(c, "World HUD records: " + std::to_string(c.scan.ready.size()), CABBIRD_CORE_LOG_LEVEL_V1_INFO);
            if (now < c.nextDraw) return sdk::Ok();
            c.nextDraw = now + std::chrono::milliseconds(33);
            if (c.scan.ready.empty()) { c.overlay.store({}); return sdk::Ok(); }
            auto* camera = Static(r, "UnityEngine.Camera", "get_main", "UnityEngine.Camera");
            if (!camera) { c.overlay.store({}); return sdk::Ok(); }
            const auto range = static_cast<double>(c.range.load());
            auto next = std::make_shared<Overlay>();
            std::vector<std::pair<double, const Mark*>> candidates;
            for (const auto& mark : c.scan.ready) {
                const auto square = SquareDistance(mark.position, p.position);
                if (square <= range * range) candidates.emplace_back(square, &mark);
            }
            std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
                return a.first < b.first;
            });
            std::unordered_set<std::int32_t> species;
            for (const auto& [square, mark] : candidates) {
                if (next->size() == 64) break;
                if constexpr (Scanner::uniqueSpecies)
                    if (!species.insert(mark->id).second) continue;
                auto pos = mark->position;
                const auto view = Get<Point>(r, camera, "WorldToViewportPoint", kVector, {kVector}, {&pos});
                if (!std::isfinite(view.x) || !std::isfinite(view.y) || !std::isfinite(view.z)) continue;
                next->push_back({view, Scanner::Caption(c.text, *mark, std::sqrt(square)), Scanner::Color(*mark),
                    mark->special, !Scanner::uniqueSpecies});
            }
            c.overlay.store(std::move(next));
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
        if (Clock::now() >= c.retry) {
            const auto status = c.runtime->with_runtime_v2(c.runtime->user, Read, &c);
            if (!Succeeded(status)) c.overlay.store({});
        }
    }

    static void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
        auto& c = *static_cast<Context*>(raw);
        try {
            if (const auto overlay = c.overlay.load()) DrawMarkers(*c.ui, *overlay);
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
            const auto debugChanged = c.ui->checkbox(c.ui->user, StringView(Scanner::DebugLabel(c.text)), &c.debugSetting);
            if (!changed && !debugChanged) return;
            c.range.store(c.rangeSetting);
            c.debug.store(c.debugSetting != 0);
            if (!c.config.Queue({{"range_m", c.rangeSetting}, {"debug", c.debugSetting}}))
                Log(c, "Could not queue world HUD settings", CABBIRD_CORE_LOG_LEVEL_V1_WARNING);
        } catch (...) {}
    }

    static CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
        if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
        *output = nullptr;
        try {
            auto c = std::make_unique<Context>(host);
            c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
            c->ui = Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID);
            c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
            c->player = Query<CabbirdUnityPlayerServiceV1>(host, CABBIRD_UNITY_PLAYER_SERVICE_V1_ID);
            const auto runtime = sdk::Host(host).Query<CabbirdIl2CppServiceV2>(CABBIRD_IL2CPP_SERVICE_V2_ID, 2);
            if (runtime && runtime->struct_size >= sizeof(CabbirdIl2CppServiceV2)) c->runtime = runtime.get();
            if (!c->runtime || !c->runtime->with_runtime_v2 || !c->player || !c->player->snapshot ||
                !c->ui || !c->ui->slider_float || !c->ui->checkbox || !c->ui->overlay_viewport_size ||
                !c->ui->overlay_circle || !c->ui->overlay_line || !c->ui->overlay_rect_filled ||
                !c->ui->overlay_measure_text || !c->ui->overlay_text || !c->windows || !c->windows->state ||
                !c->windows->begin || !c->windows->end || !c->windows->register_window || !c->windows->release_window)
                return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
            const auto status = c->config.Bind(host, Scanner::pluginId, ObjectSchema({
                {"range_m", NumberSchema(50, Scanner::maxRange)}, {"debug", ToggleSchema()}}));
            if (!Succeeded(status)) return status;
            try {
                if (const auto v = c->config.Read()) {
                    const auto range = v->value("range_m", Scanner::defaultRange);
                    const auto debug = v->value("debug", 0);
                    if (Range(range, 50, Scanner::maxRange)) c->rangeSetting = range;
                    if (Toggle(debug)) c->debugSetting = debug;
                }
            } catch (const Json::exception&) {}
            c->range.store(c->rangeSetting);
            c->debug.store(c->debugSetting != 0);
            *output = c.release();
            return sdk::Ok();
        } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
    }

    static CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
        auto& c = *static_cast<Context*>(raw);
        try {
            const auto title = Scanner::Title(c.text);
            CabbirdWindowSpecV1 spec{};
            spec.struct_size = sizeof(spec);
            spec.id = StringView(Scanner::pluginId);
            spec.title = StringView(title);
            spec.initial_width = 430;
            spec.initial_height = 165;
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
