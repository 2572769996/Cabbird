// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <compare>
#include <string>
#include <vector>
#include <utility>

namespace damage_stats {
struct HitKey {
    std::uint64_t id;
    int version;
    std::uint32_t index;
    bool operator==(const HitKey&) const = default;
};

class HitWindow {
    bool primed{};
    std::vector<HitKey> previous;
public:
    std::vector<std::size_t> Update(const std::vector<HitKey>& current) {
        std::vector<std::size_t> fresh;
        if (primed) {
            for (std::size_t i = 0; i < current.size(); ++i) {
                if (std::find(previous.begin(), previous.end(), current[i]) == previous.end())
                    fresh.push_back(i);
            }
        }
        previous = current;
        primed = true;
        return fresh;
    }
};

struct LiveDetail {
    double damage{};
    unsigned hits{};
    std::string target;
};
enum class SourceKind { Unknown, Hero, Pet };
struct LiveSource {
    std::string actor;
    int skill{};
    std::string target;
    SourceKind kind{};
    std::uint64_t targetId{};
    auto operator<=>(const LiveSource&) const = default;
};
struct LiveRow {
    int player{};
    std::string name;
    double hero{}, pet{};
    int latestSkill{};
    void Credit(SourceKind kind, int skill, double amount) {
        if (kind == SourceKind::Hero) hero += amount;
        if (kind == SourceKind::Pet) pet += amount;
        if (skill > 0) latestSkill = skill;
        total += amount;
        ++hits;
    }
    double total{};
    unsigned hits{};
    std::map<LiveSource, LiveDetail> sources;
};

inline constexpr std::size_t kDamageBins = 40;
// Include the last hit in the last bin. Use the same boundaries for live data and replays.
inline std::size_t DamageBin(std::uint64_t offset, std::uint64_t duration) {
    return (std::min)(static_cast<std::size_t>(double(offset) * kDamageBins / double(duration)), kDamageBins - 1);
}
struct Fight {
    unsigned number{};
    double seconds{}, total{};
    std::vector<LiveRow> rows;
    std::int64_t started{};
    std::array<std::uint64_t,kDamageBins> curve{};
};
using Fights = std::vector<std::shared_ptr<const Fight>>;
struct LiveHit {
    std::int64_t time;
    int player, skill;
    std::string actor, target;
    double amount;
    SourceKind kind{};
    std::string playerName;
    std::uint64_t targetId{};
};
struct Recording {
    std::vector<LiveHit> hits;
    std::string reason;
    int map{};
    std::map<std::uint64_t, std::string> targetLabels;
};

class Meter {
public:
    using Clock = std::chrono::steady_clock;
    void Scene(int id) {
        if (world != id) {
            Finish("map_change");
            world = id;
        }
    }
    void Record(Clock::time_point now, int player, const std::string& actor, int skill, double damage,
                const std::string& target = {}, SourceKind kind = SourceKind::Unknown,
                const std::string& playerName = {}, std::uint64_t targetId = 0) {
        // The archive stores whole points per hit. Use the same unit for
        // rankings, source totals and the live graph before aggregating.
        damage = std::round(damage);
        if (player <= 0 || !std::isfinite(damage) || damage <= 0) return;
        Expire(now);
        if (players.empty()) {
            first = now;
            ++number;
            started = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
        }
        // Entity labels can arrive after the first hit and several monsters
        // can have the same name. Keep identity separate from display text.
        if (targetId) {
            auto& label = targets[targetId];
            if (!label.ordinal) label.ordinal = targets.size();
            if (label.name.empty() && !target.empty()) {
                label.name = target;
                ++targetCounts[target];
            }
        }
        const auto fallback = targetId ? std::string{} : target;
        hits.push_back({started + std::chrono::duration_cast<std::chrono::nanoseconds>(now - first).count(),
                        player, skill, actor, fallback, damage, kind, playerName, targetId});
        last = now;
        auto& row = players[player];
        row.player = player;
        if (!playerName.empty()) row.name = playerName;
        row.Credit(kind, skill, damage);
        auto& detail = row.sources[{actor, skill, fallback, kind, targetId}];
        detail.damage += damage;
        ++detail.hits;
    }
    std::vector<LiveRow> Snapshot() const {
        std::vector<LiveRow> rows;
        for (const auto& pair : players) {
            auto& row = rows.emplace_back(pair.second);
            for (auto& [key, detail] : row.sources)
                detail.target = key.targetId ? TargetLabel(key.targetId) : key.target;
        }
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            return a.total != b.total ? a.total > b.total : a.player < b.player;
        });
        return rows;
    }
    Fights History() const {
        auto result = history;
        if (!players.empty()) result.push_back(Current());
        return result;
    }
private:
    std::string TargetLabel(std::uint64_t id) const {
        const auto& label = targets.at(id);
        if (label.name.empty()) return "#" + std::to_string(label.ordinal);
        if (targetCounts.at(label.name) == 1) return label.name;
        return label.name + " #" + std::to_string(label.ordinal);
    }
    std::shared_ptr<const Fight> Current() const {
        Fight fight{number, std::chrono::duration<double>(last - first).count(), 0, Snapshot()};
        fight.started = started;
        if (!hits.empty() && hits.back().time > started) {
            const auto duration=hits.back().time-started;
            for(const auto& hit:hits) {
                fight.curve[DamageBin(hit.time-started,duration)]+=static_cast<std::uint64_t>(hit.amount);
            }
        }
        for (const auto& row : fight.rows) fight.total += row.total;
        return std::make_shared<const Fight>(std::move(fight));
    }
public:
    void Expire(Clock::time_point now) {
        if (!players.empty() && now - last >= std::chrono::seconds(12)) Finish("timeout");
    }
    std::vector<Recording> Take() { return std::exchange(completed, {}); }
    bool DiscardExpired(std::chrono::system_clock::time_point now) {
        const auto cutoff = std::chrono::duration_cast<std::chrono::nanoseconds>(
            (now - std::chrono::hours(24)).time_since_epoch()).count();
        return std::erase_if(history, [&](const auto& fight) {
            return fight->started + static_cast<std::int64_t>(fight->seconds * 1e9) <= cutoff;
        }) != 0;
    }
    void Finish(const char* reason) {
        if (players.empty()) return;
        if (history.size() == 32) history.erase(history.begin());
        history.push_back(Current());
        // Resolve each name once. The archive worker joins it to the hits.
        auto& recording = completed.emplace_back(Recording{std::exchange(hits, {}), reason, world, {}});
        for (const auto& entry : targets)
            recording.targetLabels.emplace(entry.first, TargetLabel(entry.first));
        players.clear();
        targets.clear();
        targetCounts.clear();
    }
private:
    std::int64_t started{};
    std::vector<LiveHit> hits;
    std::vector<Recording> completed;
    unsigned number{};
    Clock::time_point first{};
    Fights history;
    int world{};
    Clock::time_point last{};
    std::map<int, LiveRow> players;
    struct Target { std::string name; std::size_t ordinal{}; };
    std::map<std::uint64_t, Target> targets;
    std::map<std::string, std::size_t> targetCounts;
};
} // namespace damage_stats
