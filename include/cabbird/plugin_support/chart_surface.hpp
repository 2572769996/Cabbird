// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "cabbird/sdk/services/ui.h"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cmath>

namespace cabbird::plugins {
// Window-local accent layer over a submitted texture. Position, clipping and
// input belong to the last widget. No allocation or texture refresh for motion.
class ChartSurface {
    const CabbirdUiServiceV1& ui_;
    float scale_;
    std::array<CabbirdUiScreenPrimitiveV1, 96> ops_;
    std::size_t used_{};
    void Add(std::uint32_t kind, float px, float py, float w, float h, std::uint32_t color, float pen) {
        if (used_ == ops_.size()) return;
        ops_[used_++] = {sizeof(CabbirdUiScreenPrimitiveV1),
                         kind,
                         color,
                         scale_ * px,
                         scale_ * py,
                         scale_ * w,
                         scale_ * h,
                         scale_ * pen};
    }

  public:
    bool hover{}, pressed{};
    float x{}, y{};
    explicit ChartSurface(const CabbirdUiServiceV1& ui, float scale) : ui_(ui), scale_(scale) {
        if (ui.struct_size < offsetof(CabbirdUiServiceV1, item_pointer) + sizeof(ui.item_pointer) ||
            !ui.item_pointer || scale <= 0)
            return;
        std::int32_t click{};
        hover = ui.item_pointer(ui.user, &x, &y, &click) != 0;
        pressed = hover && click;
        x /= scale;
        y /= scale;
    }
    bool Available() const {
        return ui_.struct_size >= offsetof(CabbirdUiServiceV1, item_pointer) && ui_.draw_item_primitives;
    }
    static float Phase(double seconds) {
        const auto t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return static_cast<float>(std::fmod(t, seconds) / seconds);
    }
    void Line(float x1, float y1, float x2, float y2, std::uint32_t ink, float pen = 1.f) {
        Add(CABBIRD_UI_SCREEN_PRIMITIVE_V1_LINE, x1, y1, x2, y2, ink, pen);
    }
    void Ring(float cx, float cy, float radius, std::uint32_t ink, float pen = 1.f) {
        Add(CABBIRD_UI_SCREEN_PRIMITIVE_V1_OUTLINE_CIRCLE, cx, cy, radius, 0, ink, pen);
    }
    void Dot(float cx, float cy, float radius, std::uint32_t ink) {
        Add(CABBIRD_UI_SCREEN_PRIMITIVE_V1_FILLED_CIRCLE, cx, cy, radius, 0, ink, 0);
    }
    void Paint() const {
        if (used_ && Available()) ui_.draw_item_primitives(ui_.user, ops_.data(), used_);
    }
};
} // namespace cabbird::plugins
