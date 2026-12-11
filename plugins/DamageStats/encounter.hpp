// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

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
};

struct Detail : Total {
    std::string player;
    std::string player_name;
    bool attributed{};
    std::string source;
    std::string skill;
    std::string target;
};

struct Timeline {
    std::optional<double> seconds;
    std::string kind;
    std::string source;
    std::string label;
    std::string target;
};

struct Official {
    std::string player;
    std::string unit;
    std::optional<std::uint64_t> damage;
    std::optional<std::uint64_t> boss_damage;
    std::optional<std::uint64_t> healing;
    std::optional<std::uint64_t> damage_taken;
};

struct Build {
    std::optional<double> seconds;
    std::string player;
    std::string data;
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
};

struct Encounter : Total {
    std::optional<double> seconds;
    std::size_t gaps{};
    std::size_t estimated_hits{};
    bool partial{};
    bool legacy_mixed_damage{};
    std::vector<Player> players;
    std::vector<Detail> details;
    std::vector<Timeline> timeline;
    std::vector<Official> official;
    std::vector<Build> builds;
    std::vector<Buff> buffs;
    std::vector<std::uint64_t> damage_curve;
};

struct Result {
    Error error{Error::None};
    Encounter encounter;
};

using Cancelled = bool (*)(const void*) noexcept;
Result ReadEncounter(const std::filesystem::path& path, Cancelled cancelled = nullptr,
                     const void* user = nullptr);
Error ExportEncounter(const std::filesystem::path& source, const std::filesystem::path& output,
                      Cancelled cancelled = nullptr, const void* user = nullptr);

} // namespace damage_stats
