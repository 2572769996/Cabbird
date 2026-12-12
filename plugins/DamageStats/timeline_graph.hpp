// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "encounter.hpp"

#include <algorithm>
#include <cstddef>
#include <span>

namespace damage_stats {
inline constexpr std::size_t kTimelineWidth = 640, kTimelineHeight = 80;
inline constexpr std::size_t kUnitLaneHeight = 32;

// Re-bin selected hits instead of cropping whole-fight columns. A single
// old column can straddle a range boundary or mix targets.
struct HitBins {
    double from{}, to{};
    std::array<std::uint64_t, 40> damage{};

    void Add(const Timeline& row) {
        if (row.kind != "hit" || !row.amount || !row.seconds ||
            *row.seconds < from || *row.seconds > to || to <= from) return;
        const auto fraction = (*row.seconds - from) / (to - from);
        const auto index = static_cast<std::size_t>(fraction * damage.size());
        damage[std::min(index, damage.size() - 1)] += *row.amount;
    }
};

inline std::vector<std::uint32_t> MakeTimelineGraph(std::span<const std::uint64_t> damage,
    std::span<const Timeline* const> events, std::span<const BuffRange* const> buffs,
    double duration, double from, double to, std::optional<double> anchor = {},
    std::uint64_t comparisonPeak = 0, double damageStart = 0) {
    constexpr std::uint32_t base = 0xfffbf6f4, grid = 0xffece3df, hit = 0xffe37100;
    constexpr std::uint32_t action = 0xffd65168, gap = 0xff6527d9, observed = 0xff6b8600, partial = 0xff005ebf;
    std::vector<std::uint32_t> pixels(kTimelineWidth * kTimelineHeight, base);
    const auto plot = [&](std::size_t left, std::size_t right, std::size_t top, std::size_t bottom, std::uint32_t color) {
        for (auto y = top; y < bottom; ++y)
            std::fill(pixels.begin() + static_cast<std::ptrdiff_t>(y * kTimelineWidth + left),
                      pixels.begin() + static_cast<std::ptrdiff_t>(y * kTimelineWidth + right), color);
    };
    if (to <= from) return pixels;
    const auto x = [&](double time) {
        return static_cast<std::size_t>(std::clamp((time - from) / (to - from), 0.0, 1.0) * (kTimelineWidth - 1));
    };
    for (std::size_t i = 0; i <= 8; ++i) {
        const auto column = i * (kTimelineWidth - 1) / 8;
        plot(column, column + 1, 0, kTimelineHeight, grid);
    }
    if (anchor && *anchor >= from && *anchor <= to)
        plot(x(*anchor), x(*anchor) + 1, 0, kTimelineHeight, 0xff655b55);
    plot(0, kTimelineWidth, 36, 37, grid);
    plot(0, kTimelineWidth, 53, 54, grid);
    if (!damage.empty() && duration > 0) {
        const auto peak = std::max(comparisonPeak, *std::max_element(damage.begin(), damage.end()));
        const auto step = duration / static_cast<double>(damage.size());
        for (std::size_t i = 0; i < damage.size() && peak; ++i) {
            const double start = damageStart + static_cast<double>(i) * step, end = start + step;
            if (!damage[i] || start >= to || end <= from) continue;
            const auto height = static_cast<std::size_t>(33.0 * static_cast<double>(damage[i]) / static_cast<double>(peak));
            plot(x(start), x(end) + 1, 35 - height, 36, hit);
        }
    }
    for (const auto* event : events) {
        if (!event->seconds || *event->seconds < from || *event->seconds > to) continue;
        const auto column = x(*event->seconds);
        if (event->kind == "hit") {
            plot(column, std::min(column + 3, kTimelineWidth), 48, 53, hit);
            continue;
        }
        plot(column, std::min(column + 2, kTimelineWidth), 39, 51, event->kind == "gap" ? gap : action);
    }
    std::array<int, kTimelineWidth + 1> closed{}, open{};
    for (const auto* buff : buffs) {
        if (buff->from >= to || buff->to <= from) continue;
        auto& coverage = buff->open_boundary ? open : closed;
        ++coverage[x(buff->from)];
        --coverage[x(buff->to) + 1];
    }
    int observed_count{}, partial_count{};
    for (std::size_t i = 0; i < kTimelineWidth; ++i) {
        observed_count += closed[i];
        partial_count += open[i];
        if (observed_count) plot(i, i + 1, 57, 65, observed);
        if (partial_count) plot(i, i + 1, 61, 69, partial);
    }
    return pixels;
}

inline std::vector<std::uint32_t> MakeUnitLane(const Encounter& encounter, const UnitTrack& unit,
    double from, double to) {
    std::vector<const Timeline*> events;
    std::vector<const BuffRange*> buffs;
    events.reserve(unit.events.size());
    buffs.reserve(unit.buff_ranges.size());
    for (const auto index : unit.events) events.push_back(&encounter.timeline.at(index));
    for (const auto index : unit.buff_ranges) buffs.push_back(&encounter.buff_ranges.at(index));

    // Use the same event and buff bands as the overview, omitting total damage.
    auto graph = MakeTimelineGraph({}, events, buffs, 0, from, to);
    const auto first = graph.begin() + 38 * kTimelineWidth;
    return {first, first + kUnitLaneHeight * kTimelineWidth};
}
} // namespace damage_stats
