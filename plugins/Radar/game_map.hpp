// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "cabbird/plugin_support/world_hud.hpp"
#include "radar_view.hpp"
#include <cstdio>

namespace radar {

// Pixel coordinates are in Unity's screen space converted to a top-left origin.
// Only this numeric frame crosses from Game to Render.
struct GameMap {
    struct XY { float x, y; };
    int scene{}, width{}, height{};
    XY center{}, east{}, north{};
    float radius{};
    bool large{};
    XY half{}, shift{};
    double playerX{}, playerZ{};
    std::chrono::steady_clock::time_point sampled{};

    Point Project(double x, double z, float inset) const {
        const double dx = x - playerX, dz = z - playerZ;
        const double u = east.x * dx + north.x * dz, v = east.y * dx + north.y * dz;
        if (large) {
            const float px = static_cast<float>(u) + shift.x;
            const float py = static_cast<float>(v) + shift.y;
            return {px, py, std::abs(px) + inset >= half.x || std::abs(py) + inset >= half.y};
        }
        const double d = std::hypot(u, v);
        const bool edge = d > radius - inset;
        const double f = edge ? (radius - inset) / d : 1.0;
        return {static_cast<float>(u * f), static_cast<float>(v * f), edge};
    }
};

class GameMapReader {
    using XY = GameMap::XY;
    using Vec = cabbird::plugins::world_hud::Point;
    using Object = cabbird::plugins::native::Object;
    using Runtime = cabbird::plugins::native::Runtime;
    static constexpr auto kRect = "UnityEngine.RectTransform";
    static constexpr auto kVec = "UnityEngine.Vector3";
    static constexpr auto kModule = "Lens.Gameplay.UI.ModuleMainMiniMap";
    static constexpr auto kCanvas = "UnityEngine.Canvas";
    cabbird::plugins::native::Cache cache_;
    std::array<bool,2> reported_{};
    std::string moduleKey_;
    Object* MapModule(Runtime& r, Object* page) {
        using namespace cabbird::plugins::world_hud;
        auto* ctrl = r.Ref(page, "moduleCtrl", "Azur.Gameplay.UI.UIModulesCtrl");
        if (!ctrl) return nullptr;
        auto* modules = r.Ref(ctrl, "curModules",
            "System.Collections.Generic.Dictionary<System.String,Azur.Gameplay.UI.UISubModule>");
        if (!modules) return nullptr;
        const auto lookup = [&](Object* key) -> Object* {
            auto* sub = Ref(r, modules, "get_Item", "Azur.Gameplay.UI.UISubModule", {"System.String"}, {key});
            auto* script = sub ? r.Ref(sub, "script", "Azur.Gameplay.UI.UIModule") : nullptr;
            return script && r.TypeName(script) == kModule ? script : nullptr;
        };
        // Cache the module's logical key only. Its object changes on scene and HUD rebuilds.
        if (!moduleKey_.empty()) {
            auto* key = r.String(moduleKey_);
            if (Get<bool>(r, modules, "ContainsKey", kBool, {"System.String"}, {key}))
                return lookup(key);
        }
        for (auto* key : r.Keys(modules)) {
            if (auto* script = lookup(key)) {
                moduleKey_ = r.View().ReadString(key, 256).value_or("");
                return script;
            }
        }
        state = "map submodule not active (" + std::to_string(Get<int>(r, modules, "get_Count")) + ")";
        return nullptr;
    }
public:
    std::string state;

    bool Read(const CabbirdIl2CppApiV2& api, int scene, const double* position, GameMap& map) {
        using namespace cabbird::plugins::world_hud;
        Runtime r(api, &cache_);
        state.clear();
        constexpr auto group = "Azur.Gameplay.EUIGroup";
        auto stack = r.Enum(group, "Stack");
        auto* page = Static(r, "Azur.Gameplay.UI.UIManager", "GetShowedTopPage", "Azur.Gameplay.UI.Page", {group}, {&stack});
        if (!page) return false;
        const auto name = r.TypeName(page);
        map.large = name == "Lens.Gameplay.UI.PageBigMap";
        constexpr auto builder = "Lens.Gameplay.UI.Map.MapBuilderData";
        Object *data{}, *layer{}, *mask{}, *player{};
        if (map.large) {
            data = r.Ref(page, "mapData", builder);
            layer = r.Ref(page, "m_imgMap", kRect);
            mask = r.Ref(page, "m_mapShowRect", kRect);
            if (!data || !layer || !mask) { state = "big map layout incomplete"; return false; }
            const auto shown = r.Read<int>(data, "sceneId", kInt);
            if (shown != scene) {
                state = "big map scene=" + std::to_string(shown) + " active=" + std::to_string(scene);
                return false;
            }
        } else {
            if (name != "Lens.Gameplay.UI.PageMainCity") return false;
            auto* module = MapModule(r, page);
            if (!module) {
                if (state.empty()) state = "map module not loaded";
                return false;
            }
            auto* gameObject = Ref(r, module, "get_gameObject", "UnityEngine.GameObject");
            if (!gameObject || !Get<bool>(r, gameObject, "get_activeInHierarchy")) return false;
            data = r.Ref(module, "m_MapData", builder);
            layer = r.Ref(module, "_rectMap", kRect);
            auto* feature = r.Ref(module, "_runtimeFeature", "Lens.Gameplay.UI.MiniMapRuntimeFeature");
            mask = feature ? r.Ref(feature, "_rectMapMask", kRect) : nullptr;
            player = r.Ref(module, "_rectPlayer", kRect);
            if (!data || !layer || !mask || !player) { state = "main map layout incomplete"; return false; }
        }
        auto* maskObject = Ref(r, mask, "get_gameObject", "UnityEngine.GameObject");
        if (!maskObject || !Get<bool>(r, maskObject, "get_activeInHierarchy")) return false;

        auto* canvas = Ref(r, page, "get_canvas", kCanvas);
        auto* root = canvas ? Ref(r, canvas, "get_rootCanvas", kCanvas) : nullptr;
        if (!root) { state = "map canvas missing"; return false; }
        constexpr auto mode = "UnityEngine.RenderMode";
        const bool overlay = Get<int>(r, root, "get_renderMode", mode) == r.Enum(mode, "ScreenSpaceOverlay");
        auto* camera = overlay ? nullptr : Ref(r, root, "get_worldCamera", "UnityEngine.Camera");
        if (!overlay && !camera) { state = "map canvas camera unavailable"; return false; }
        map.width = r.Value<int>(Static(r, "UnityEngine.Screen", "get_width", kInt));
        map.height = r.Value<int>(Static(r, "UnityEngine.Screen", "get_height", kInt));
        if (map.width <= 0 || map.height <= 0) return false;
        const auto* screen = r.Method("UnityEngine.RectTransformUtility", "WorldToScreenPoint",
            "UnityEngine.Vector2", {"UnityEngine.Camera", kVec}, true);
        const auto* transform = r.Method("UnityEngine.Transform", "TransformPoint", kVec, {kVec});
        const auto pixel = [&](Object* owner, Vec local) {
            auto world = r.Value<Vec>(r.Invoke(transform, owner, {&local}), kVec);
            auto p = r.Value<XY>(r.Invoke(screen, nullptr, {camera, &world}), "UnityEngine.Vector2");
            return XY{p.x, static_cast<float>(map.height) - p.y};
        };
        struct Rect { float x, y, w, h; };
        const auto rect = Get<Rect>(r, mask, "get_rect", "UnityEngine.Rect");
        const Vec mid{rect.x + rect.w * .5f, rect.y + rect.h * .5f, 0};
        map.center = pixel(mask, mid);
        const auto right = pixel(mask, {rect.x + rect.w, mid.y, 0});
        const auto top = pixel(mask, {mid.x, rect.y + rect.h, 0});
        const auto distance = [](XY a, XY b) { return std::hypot(a.x - b.x, a.y - b.y); };
        map.half = {distance(map.center, right), distance(map.center, top)};
        map.radius = std::min(map.half.x, map.half.y);
        if (!(map.radius > 12 && (map.large || map.radius < map.height * .5f))) { state = "map mask not visible"; return false; }

        // Project the two world axes through the live map and its rotating
        // transform once, rather than invoking Unity separately for each target.
        const auto at = [&](float dx, float dz) {
            Vec pos{static_cast<float>(position[0]) + dx, static_cast<float>(position[1]),
                    static_cast<float>(position[2]) + dz};
            const auto local = Get<Vec>(r, data, "WorldToLocal", kVec, {kVec}, {&pos});
            return pixel(layer, local);
        };
        const auto anchor = at(0, 0);
        const auto axis = [&](XY v) { return XY{(v.x - anchor.x) / 32.f, (v.y - anchor.y) / 32.f}; };
        map.east = axis(at(32, 0));
        map.north = axis(at(0, 32));
        // Unlike the minimap, the full map can be panned independently of the player.
        if (map.large) map.shift = {anchor.x - map.center.x, anchor.y - map.center.y};
        const auto marker = player ? pixel(player, {}) : anchor;
        const float sx = distance(map.east, {}), sz = distance(map.north, {});
        const float alignment = distance(anchor, marker);
        if (!reported_[map.large]) {
            char line[208];
            std::snprintf(line, sizeof(line),
                "%s projection viewport=%dx%d center=%.1f,%.1f radius=%.1f px/m=%.3f,%.3f player_offset=%.1f axis_error=%.1f",
                map.large ? "big map" : "minimap", map.width, map.height, map.center.x, map.center.y, map.radius, sx, sz,
                distance(marker, map.center), alignment);
            state = line;
            reported_[map.large] = true;
        }
        if (!(sx > 0 && sz > 0 && std::isfinite(sx + sz) && std::isfinite(alignment))) return false;
        map.scene = scene;
        map.playerX = position[0];
        map.playerZ = position[2];
        map.sampled = std::chrono::steady_clock::now();
        return true;
    }
};
} // namespace radar
