#pragma once

#include "cabbird/plugin_support/native_runtime.hpp"
#include "cabbird/sdk/services/ui_resources.h"

#include <chrono>
#include <cmath>
#include <map>
#include <optional>

namespace cabbird::plugins::world_hud {

inline std::string IconPath(native::Runtime& runtime, native::Object* row, std::string_view getter,
                            std::string_view prefix) noexcept {
    try {
        const auto* method = runtime.TryMethod(runtime.Api().v1.il2cpp_object_get_class(row), getter, "System.String[]");
        auto* paths = method ? runtime.Invoke(method, row) : nullptr;
        if (!paths || runtime.Api().v1.il2cpp_array_length(paths) == 0) return {};
        auto path = runtime.View().ReadString(runtime.ArrayGet(paths, 0), 256).value_or(std::string{});
        return path.starts_with(prefix) ? std::move(path) : std::string{};
    } catch (...) { return {}; }
}

struct HudIcon {
    CabbirdGenerationHandleV1 handle{};
    float aspect{1};
};

class HudIcons {
    using Runtime = native::Runtime;
    using Object = native::Object;
    using Time = std::chrono::steady_clock::time_point;
    static constexpr auto kGameObject = "UnityEngine.GameObject";
    static constexpr auto kImage = "Lens.Framework.UI.LImage";
    static constexpr auto kLoadType = "Azur.Gameplay.UI.ELImageLoadType";
    static constexpr auto kRender = "UnityEngine.RenderTexture";
    static constexpr auto kTexture = "UnityEngine.Texture";
    static constexpr int kIconSize = 48;
    static constexpr auto kRequest = "UnityEngine.Rendering.AsyncGPUReadbackRequest";
    static constexpr auto kFormat = "UnityEngine.TextureFormat";
    static constexpr auto kInt = "System.Int32";
    static constexpr auto kCallback = "System.Action<UnityEngine.Rendering.AsyncGPUReadbackRequest>";

    struct Entry { HudIcon icon; Time last_used; };
    struct Pending {
        std::string path;
        Time deadline;
        std::optional<native::Root> object, image, readback;
        float aspect{1};
        int retries{};
    };

public:
    void OnSceneChange() {
        next_.clear();
        failures_ = 0;
        lastFailure_ = "none";
        std::erase_if(entries_, [](const auto& item) { return !item.second.icon.handle.id; });
    }

    bool HasWork() const { return pending_.has_value() || !next_.empty(); }
    void CancelQueued() { next_.clear(); }
    std::string Statistics() const {
        return " icon_cache=" + std::to_string(entries_.size()) + " icon_pending=" + std::to_string(HasWork()) +
            " icon_failures=" + std::to_string(failures_) + " last_failure=" + lastFailure_;
    }

    HudIcon Find(std::string_view path, Time now) {
        if (path.empty()) return {};
        if (const auto it = entries_.find(path); it != entries_.end()) {
            it->second.last_used = now;
            return it->second.icon;
        }
        if (next_.empty() && (!pending_ || pending_->path != path)) next_ = path;
        return {};
    }

    void Tick(Runtime& r, const CabbirdTextureServiceV1& textures, Time now) {
        if (!pending_) {
            if (next_.empty()) return;
            pending_.emplace(Pending{std::exchange(next_, {}), now + std::chrono::seconds(3)});
        }
        HudIcon icon;
        try {
            if (now >= pending_->deadline)
                Failed(pending_->readback ? "gpu_timeout" : "sprite_timeout");
            else if (!Advance(r, textures, icon)) return;
        } catch (const std::exception&) {
            Failed("exception");
            Finish(r, textures, {}, now);
            throw;
        }
        Finish(r, textures, icon, now);
    }

    [[nodiscard]] bool NeedsCleanup() const { return surface_ || (pending_ && pending_->object); }
    void Stop(Runtime& r) {
        ReleaseAsset(r);
        if (surface_) {
            r.Invoke(r.Method("UnityEngine.Object", "Destroy", "System.Void", {"UnityEngine.Object"}, true),
                     nullptr, {surface_->Get()});
            surface_.reset();
        }
    }

private:
    bool Failed(const char* reason) {
        ++failures_;
        lastFailure_ = reason;
        return true; // This request is complete. Do not retry it every frame.
    }

    void Load(Runtime& r) {
        auto* object = r.New(kGameObject, false);
        r.Invoke(r.Method(kGameObject, ".ctor", "System.Void", {"System.String"}), object, {r.String("Cabbird HUD icon")});
        pending_->object.emplace(r, object);
        auto* image = r.Invoke(r.Method(kGameObject, "AddComponent", "UnityEngine.Component", {"System.Type"}),
            object, {r.SystemType(kImage)});
        native::Require(image, "World HUD image loader is unavailable");
        pending_->image.emplace(r, image);
        auto loadType = r.Enum(kLoadType, "ForceAsync");
        bool atlas = true;
        r.Invoke(r.Method(kImage, "LoadSprite", "System.Void", {"System.String", "System.Boolean", kLoadType, "System.Action"}),
            image, {r.String(pending_->path), &atlas, &loadType, nullptr});
    }

    Object* BeginReadback(Runtime& r, Object* sprite) {
        auto rotation = r.Value<std::int32_t>(r.Invoke(r.Method("UnityEngine.Sprite", "get_packingRotation",
            "UnityEngine.SpritePackingRotation"), sprite), "UnityEngine.SpritePackingRotation");
        if (rotation != r.Enum("UnityEngine.SpritePackingRotation", "None")) return nullptr;
        struct Region { float x, y, width, height; };
        const auto rect = r.Value<Region>(r.Invoke(r.Method("UnityEngine.Sprite", "get_textureRect", "UnityEngine.Rect"), sprite),
            "UnityEngine.Rect");
        auto* texture = r.Invoke(r.Method("UnityEngine.Sprite", "get_texture", "UnityEngine.Texture2D"), sprite);
        if (!texture || !(rect.x >= 0 && rect.x <= 16384 && rect.y >= 0 && rect.y <= 16384 &&
            rect.width >= 1 && rect.width <= 512 && rect.height >= 1 && rect.height <= 512)) return nullptr;
        const auto width = r.Value<int>(r.Invoke(r.Method(kTexture, "get_width", kInt), texture));
        const auto height = r.Value<int>(r.Invoke(r.Method(kTexture, "get_height", kInt), texture));
        if (rect.x + rect.width > width || rect.y + rect.height > height) return nullptr;

        // JP's BC3 atlases cannot be read back directly. Sample just this sprite
        // into a small, reusable RGBA surface; only one request runs at a time.
        if (!surface_) {
            auto* target = r.New(kRender, false);
            int side = kIconSize, depth = 0;
            auto format = r.Enum("UnityEngine.RenderTextureFormat", "ARGB32");
            r.Invoke(r.Method(kRender, ".ctor", "System.Void",
                {kInt, kInt, kInt, "UnityEngine.RenderTextureFormat"}), target, {&side, &side, &depth, &format});
            surface_.emplace(r, target);
        }
        auto* target = surface_->Get();
        pending_->aspect = rect.width / rect.height;
        // Unity sprite rectangles are bottom-origin. The HUD consumes top-down RGBA.
        struct UV { float x, y; };
        UV scale{rect.width / width, -rect.height / height};
        UV offset{rect.x / width, (rect.y + rect.height) / height};
        const auto* blit = r.Method("UnityEngine.Graphics", "Blit", "System.Void",
            {kTexture, kRender, "UnityEngine.Vector2", "UnityEngine.Vector2"}, true);
        const auto* restore = r.Method(kRender, "set_active", "System.Void", {kRender}, true);
        auto* previous = r.Invoke(r.Method(kRender, "get_active", kRender, {}, true), nullptr);
        try { r.Invoke(blit, nullptr, {texture, target, &scale, &offset}); }
        catch (...) { r.Invoke(restore, nullptr, {previous}); throw; }
        r.Invoke(restore, nullptr, {previous});
        return RequestPixels(r, target);
    }

    static Object* RequestPixels(Runtime& r, Object* target) {
        std::int32_t mip{};
        auto format = r.Enum(kFormat, "RGBA32");
        return r.Invoke(r.Method("UnityEngine.Rendering.AsyncGPUReadback", "Request", kRequest,
            {kTexture, kInt, kFormat, kCallback}, true), nullptr, {target, &mip, &format, nullptr});
    }

    bool Advance(Runtime& r, const CabbirdTextureServiceV1& textures, HudIcon& icon) {
        if (!pending_->image) {
            Load(r);
            return false;
        }
        if (!pending_->readback) {
            auto* sprite = r.Invoke(r.Method("UnityEngine.UI.Image", "get_sprite", "UnityEngine.Sprite"), pending_->image->Get());
            if (!sprite) return false;
            auto* request = BeginReadback(r, sprite);
            if (!request) return Failed("sprite_region");
            pending_->readback.emplace(r, request);
            return false;
        }
        auto* request = pending_->readback->Get();
        if (!r.Value<bool>(r.Invoke(r.Method(kRequest, "get_done", "System.Boolean"), request))) return false;
        if (r.Value<bool>(r.Invoke(r.Method(kRequest, "get_hasError", "System.Boolean"), request))) {
            // Unity also reports hasError when Game missed the one-frame result.
            // Retry the existing 48px surface only, within the original deadline.
            if (pending_->retries >= 2) return Failed("gpu_readback");
            auto* retry = RequestPixels(r, surface_->Get());
            if (!retry) return Failed("gpu_readback");
            ++pending_->retries;
            pending_->readback->Reset(retry);
            return false;
        }
        const auto width = r.Value<std::int32_t>(r.Invoke(r.Method(kRequest, "get_width", kInt), request));
        const auto height = r.Value<std::int32_t>(r.Invoke(r.Method(kRequest, "get_height", kInt), request));
        const auto size = r.Value<std::int32_t>(r.Invoke(r.Method(kRequest, "get_layerDataSize", kInt), request));
        if (width != kIconSize || height != kIconSize || size != width * height * 4) return Failed("pixel_format");
        std::int32_t layer{};
        const auto pointer = r.Value<std::uintptr_t>(r.Invoke(r.Method(kRequest, "GetDataRaw", "System.IntPtr", {kInt}),
            request, {&layer}), "System.IntPtr");
        if (!pointer) return Failed("empty_pixels");
        CabbirdTextureRequestV1 upload{sizeof(upload)};
        upload.format = CABBIRD_TEXTURE_FORMAT_V1_RGBA8;
        upload.width = static_cast<std::uint32_t>(width);
        upload.height = static_cast<std::uint32_t>(height);
        upload.encoded_bytes = {reinterpret_cast<const std::uint8_t*>(pointer), static_cast<std::size_t>(size)};
        // The texture service copies the bytes before Unity disposes this frame's readback.
        if (!sdk::Succeeded(textures.request(textures.user, &upload, &icon.handle))) return Failed("texture_upload");
        icon.aspect = pending_->aspect;
        return true;
    }

    void ReleaseAsset(Runtime& r) {
        if (!pending_) return;
        if (pending_->object)
            r.Invoke(r.Method("UnityEngine.Object", "Destroy", "System.Void", {"UnityEngine.Object"}, true),
                nullptr, {pending_->object->Get()});
        pending_.reset();
    }

    void Finish(Runtime& r, const CabbirdTextureServiceV1& textures, HudIcon icon, Time now) {
        auto path = std::move(pending_->path);
        ReleaseAsset(r);
        if (entries_.size() == 64) {
            const auto oldest = std::ranges::min_element(entries_, {}, [](const auto& entry) { return entry.second.last_used; });
            if (oldest->second.icon.handle.id) textures.release(textures.user, oldest->second.icon.handle);
            entries_.erase(oldest);
        }
        entries_.emplace(std::move(path), Entry{icon, now});
    }

    std::map<std::string, Entry, std::less<>> entries_;
    std::optional<Pending> pending_;
    std::optional<native::Root> surface_;
    std::string next_;
    std::size_t failures_{};
    const char* lastFailure_{"none"};
};
} // namespace cabbird::plugins::world_hud
