// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json.hpp>

namespace damage_stats {

enum class Error { None, File, Invalid, TooLarge, Cancelled, Exists };

struct Total {
    std::uint64_t damage{};
    std::uint64_t hits{};
};

struct Player : Total {
    std::string id;
    std::string name;
    bool attributed{};
    std::optional<std::uint64_t> official_damage;
    std::optional<std::uint64_t> official_boss_damage;
};

struct Detail : Total {
    std::string player;
    std::string player_name;
    bool attributed{};
    std::string source;
    std::string skill;
    std::string target;
    std::string skill_id;
    static std::string SkillKey(const std::string& id, const std::string& label) {
        return id.empty() || id == "0" ? "=" + label : "#" + id;
    }
};

void PrepareDetails(std::vector<Detail>& details);

struct Action : Total {
    std::string player, player_name, source_id, source, skill_id, skill;
    std::size_t executions{};
    std::optional<double> damage_per_execution;
    std::optional<double> mean_interval;
    std::uint64_t on_field{}, off_field{}, unknown_field{};
};

enum class BuffOp { Unknown, Gap, Baseline, Add, Change, Remove };

struct Timeline {
    std::string actor_kind;
    std::optional<double> seconds;
    std::string kind;
    std::string source;
    std::string label;
    std::string target;
    std::string source_id;
    std::string target_id;
    std::string player;
    std::string player_name;
    std::string skill_id;
    std::optional<std::uint64_t> amount, sequence, direction, route;
    std::optional<bool> on_field;
    std::string execution, other_player;
    std::uint64_t timestamp{};
    bool preparation{};
    std::string unowned_source;
    static bool Earlier(const Timeline& a, const Timeline& b) {
        if (a.seconds != b.seconds) return a.seconds && (!b.seconds || *a.seconds < *b.seconds);
        return a.sequence < b.sequence;
    }
    BuffOp operation{};
    std::optional<std::uint64_t> stacks;
};

enum class TimeAnchor { Start, FirstBreak, Clear };
double AnchorOffset(std::span<const Timeline> events, TimeAnchor anchor) noexcept;

struct Official {
    std::string player;
    std::string unit;
    std::optional<std::uint64_t> damage;
    std::optional<std::uint64_t> boss_damage;
    std::optional<std::uint64_t> healing;
    std::optional<std::uint64_t> damage_taken;
};

struct Settlement {
    std::string player;
    std::optional<std::uint64_t> observed, damage, boss, sequence;
    std::vector<std::size_t> units;
};

struct BuildAttribute {
    std::uint32_t id{};
    double value{};
    bool percent{};
    bool raw{};
};

struct BuildContribution {
    std::uint32_t module{};
    std::vector<BuildAttribute> attributes;
};

struct BuildSkill {
    std::string id, name, level;
    std::uint32_t position{};
    std::uint64_t rarity{};
};

enum class GearOrigin { Recorded, Module, Catalog, Base };

struct BuildGear {
    std::uint32_t slot{};
    std::string id, name, level, grade, instance;
    std::vector<BuildAttribute> main, bonus;
    std::string rank;
    std::vector<BuildSkill> skills;
    GearOrigin origin{};
    std::uint64_t rarity{};
    bool inferred_level{}, inferred_grade{};
};

struct BuildUnit {
    std::size_t slot{};
    bool companion{};
    std::string id, name, config_id, level, rank, attunement;
    std::vector<std::string> gifts, talents;
    std::vector<BuildAttribute> attributes;
    std::vector<BuildContribution> contributions;
    std::vector<BuildSkill> skills, genes;
    std::vector<BuildGear> equipment;
    std::vector<BuildAttribute> set_bonus;
    std::vector<unsigned> elements;
    std::uint64_t rarity{};
    bool combined_attributes{};
    std::array<bool, 6> empty_slots{};
};

struct Build {
    std::optional<double> seconds;
    std::string player;
    std::string data;
    std::string player_id;
    std::vector<BuildUnit> units;
    bool same_as_previous{};
};

struct UnitTrack {
    std::string id;
    std::string name;
    std::vector<std::size_t> events;
    std::vector<std::size_t> buff_ranges;
};

struct Formation {
    std::string player_id;
    std::string name;
    std::array<UnitTrack, 6> units;
    bool observed{};
};

struct BuffRange {
    std::string target_id;
    std::string buff_id;
    std::string target;
    std::string source;
    double from{};
    double to{};
    std::uint64_t stacks{};
    bool open_boundary{};
    std::size_t group{};
};

struct Buff {
    std::string id;
    std::string player;
    std::string target;
    std::string source;
    double seconds{};
    double percent{};
    std::uint64_t stacks{};
    bool open_boundary{};
    std::uint64_t dealt{}, taken{};
    std::string player_id, other_player, target_id, source_id;
};

struct Encounter : Total {
    bool local_observation{};
    double duration{};
    std::optional<double> seconds;
    std::size_t gaps{};
    std::size_t estimated_hits{};
    bool partial{};
    bool legacy_mixed_damage{};
    std::vector<Player> players;
    std::vector<Detail> details;
    std::vector<Action> actions;
    std::vector<Timeline> timeline;
    std::vector<Official> official;
    std::vector<Settlement> settlements;
    // These records belong in the log only. Replaying them as hits would
    // double-count confirmed damage and extend the action tracks.
    std::vector<Timeline> notices;
    std::vector<Build> builds;
    std::vector<Buff> buffs;
    std::vector<BuffRange> buff_ranges;
    std::vector<Formation> formations;
    UnitTrack unassigned;
    std::vector<std::uint64_t> damage_curve;
    std::map<std::string, std::string> targets, participant_names;
};

struct ComparisonRow {
    std::string name;
    std::optional<std::uint64_t> current, other;
};

struct ComparisonData {
    std::vector<ComparisonRow> rows;
    double current_seconds{}, other_seconds{};
};

ComparisonData Compare(const Encounter& current, const Encounter& other, TimeAnchor anchor,
                       std::optional<std::pair<double, double>> range = {});

// The time interval and hit target are shared by the four history tabs.
// Keep the originating cast for an included hit even if the cast has no target.
struct EventScope {
    double from{}, to{}, duration{};
    std::string target;
    std::set<std::pair<std::string, std::string>> executions;
    void Select(const Encounter& encounter, double begin, double end, std::string selected);
    bool Includes(const Timeline& row) const;
    bool Whole() const { return from == 0 && to == 0 && target.empty(); }
};

std::vector<Action> SummarizeActions(const Encounter& encounter, const EventScope& scope);
std::vector<Buff> BuffCoverage(const Encounter& encounter, double from, double to, std::string_view target = {});

struct Result {
    Error error{Error::None};
    Encounter encounter;
};

using Cancelled = bool (*)(const void*) noexcept;
struct HistoryLabel {
    std::string date, map, players;
    bool partial{};
};
HistoryLabel DescribeHistory(const std::filesystem::path& path);
std::size_t PruneRecordings(const std::filesystem::path& folder, std::chrono::system_clock::time_point now,
                            std::vector<std::filesystem::path>* removedPaths = nullptr);
struct HistoryResult {
    Error error{Error::None};
    std::vector<std::filesystem::path> entries;
    std::vector<HistoryLabel> labels;
};

HistoryResult ListHistory(const std::filesystem::path& root, Cancelled cancelled = nullptr,
                          const void* user = nullptr);
nlohmann::json LoadNames(const std::filesystem::path& assets, std::string_view locale);
Result ReadEncounter(const std::filesystem::path& path, Cancelled cancelled = nullptr,
                     const void* user = nullptr, const nlohmann::json* names = nullptr);
struct Recording;
Error SaveRecording(const Recording& recording, const std::filesystem::path& folder,
                    std::filesystem::path* saved = nullptr);
Error ExportEncounter(const std::filesystem::path& source, const std::filesystem::path& output,
                      Cancelled cancelled = nullptr, const void* user = nullptr);

} // namespace damage_stats
