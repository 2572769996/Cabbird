// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "encounter.hpp"
#include <algorithm>

namespace damage_stats {
struct TimelineArt {
    static constexpr int width = 960, laneHeight = 34, buffHeight = 22, pageRows = 24;
    std::array<std::vector<std::uint32_t>, 6> lanes;
    std::array<std::vector<const Timeline*>, 6> actions;
    std::vector<std::uint32_t> bands;
    int rows{}, totalRows{};
};
class ReportIcons;
struct Fight;
TimelineArt PaintTimeline(const Encounter&, const Formation&, const nlohmann::json&, const ReportIcons&,
    std::span<const Timeline* const>, std::span<const BuffRange* const>, double from, double to, int page);
struct ReportLabels {
    std::string title, damage, dps, hits, time, player, share, hero, pet, skill, source, target, partial, map;
    std::string timeline, buffs;
    std::string trend, composition, peak, other, noTiming;
    std::string team, breakdown, cumulative;
};
struct ReportSlice {
    std::string name;
    std::uint64_t damage{}, hits{};
    std::string key;
};

struct ReportComposition {
    std::vector<ReportSlice> slices;
    std::size_t distinct{};
    std::vector<std::size_t> detailSlices;
    int LegendStep() const { return slices.size() <= 3 ? 54 : 34; }
    int LegendTop() const { return 371 - LegendStep() * static_cast<int>(slices.size()) / 2; }
};
struct ReportLayout {
    int players{},skills{},top{},teamSize{},detailSize{},detailTop{};
    int trendY{}, ringX{}, ringY{}, detailX{};
    bool compact{}, charts{};
    explicit ReportLayout(const Encounter& e,bool exportAll=false,bool narrow=false) : compact(narrow) {
        players = static_cast<int>(std::min<std::size_t>(e.players.size(),exportAll?16:3));
        skills = static_cast<int>(std::min<std::size_t>(e.details.size(),exportAll?12:4));
        charts = e.damage && (!e.damage_curve.empty() || skills);
        top = charts ? 504 : 224;
        if (players) teamSize=68+(players==1?176:players*92);
        if (skills) detailSize=68+skills*64;
        if (compact) {
            // Offsets also drive hit testing and motion in the scrolled window.
            trendY=190;
            ringX=-608;
            ringY=trendY+281;
            detailX=-496;
            top=charts ? 504+ringY : 223+trendY;
        } else if (players && skills) {
            teamSize=detailSize=std::max(teamSize,detailSize);
        }
        detailTop=top+(compact && players ? teamSize+18 : 0);
    }
    int Width() const {return compact ? 786 : 1280;}
    int Height() const {return skills ? detailTop+detailSize+18 : players ? top+teamSize+18 : top;}
};
inline int OverviewHeight(const Encounter& e) { return ReportLayout(e).Height(); }
std::vector<std::uint8_t> OverviewPng(const Encounter&, const HistoryLabel&, const ReportLabels&, const ReportIcons&, const Fight* live=nullptr, ReportComposition* composition=nullptr, bool compact=false);
Error SavePng(const Encounter&, const HistoryLabel&, const ReportLabels&, const std::filesystem::path&,
              const nlohmann::json&, const ReportIcons&);
}
