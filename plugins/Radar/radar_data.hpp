#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace radar {
enum class CategoryId { other, player, monster, npc, world, special, egg, daily, chest, astraxiom, puzzle, repair, wumi, challenge, book, tracked,
    transfer, subTransfer, rebornDoor, crossing, areaLevel, buff, building,
    elite, boss, monsterBoss, mythical, swarm, habitat, duelGroup,
    duel, arena, dungeon, dynamicDungeon, dungeonBoss, task, taskNpc,
    entrust, journey, photo, fishing, wood, ore, stone,
    gem, fibre, berry, herb, flower, food, otherMaterial,
    gather, ownPin, count };

struct WorldTarget {
    CategoryId category{};
    std::uint64_t id{};
    std::uint32_t member{};
    double x{}, y{}, z{};
    std::string name;
    bool estimated{}, unplaced{};
    std::uint32_t trait{};
    std::uint32_t species{};
    bool operator==(const WorldTarget&) const = default;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_ONLY_SERIALIZE(WorldTarget, category, id, member, x, y, z, name, estimated, unplaced, trait, species)
    friend void from_json(const nlohmann::json& row, WorldTarget& target) {
        row.at("category").get_to(target.category);
        row.at("id").get_to(target.id);
        row.at("member").get_to(target.member);
        row.at("x").get_to(target.x);
        row.at("y").get_to(target.y);
        row.at("z").get_to(target.z);
        row.at("name").get_to(target.name);
        row.at("estimated").get_to(target.estimated);
        row.at("unplaced").get_to(target.unplaced);
        target.trait = row.value("trait", std::uint32_t{});
        target.species = row.value("species", std::uint32_t{});
    }
};

// Map table parameters are separated by '|'; Handbook ID uses the exact key 30.
inline std::int32_t BookId(std::string_view parameters) {
    while (!parameters.empty()) {
        const auto separator = parameters.find('|');
        auto param = parameters.substr(0, separator);
        if (param.starts_with("30#")) {
            param.remove_prefix(3);
            std::int32_t id{};
            const auto [end, error] = std::from_chars(param.data(), param.data() + param.size(), id);
            if (error == std::errc{} && end == param.data() + param.size() && id > 0) return id;
        }
        if (separator == parameters.npos) break;
        parameters.remove_prefix(separator + 1);
    }
    return 0;
}

struct WorldIdentity {
    std::uint64_t owner{}, channel{};
    bool operator==(const WorldIdentity&) const = default;
};

class SceneMemory {
public:
    void UpdateWorld(WorldIdentity next) {
        if (world_ == next) return;
        world_ = next;
        scenes_.clear();
    }
    void Remember(std::int32_t scene, const std::vector<WorldTarget>& targets) {
        if (!world_.owner) return;
        auto& saved = scenes_[scene];
        saved.clear();
        for (auto mark : targets) {
            if (mark.category != CategoryId::special || mark.unplaced) continue;
            mark.estimated = true;
            saved.push_back(std::move(mark));
        }
    }
    std::vector<WorldTarget> Restore(std::int32_t scene) const {
        const auto found = scenes_.find(scene);
        return found == scenes_.end() ? std::vector<WorldTarget>{} : found->second;
    }
private:
    WorldIdentity world_{};
    std::map<std::int32_t, std::vector<WorldTarget>> scenes_;
};

struct Frame {
    std::uint32_t ms{};
    std::int32_t scene{};
    std::array<double, 3> origin{};
    std::vector<WorldTarget> targets;
    bool origin_known{true};
    std::uint32_t world_epoch{}; // In-memory packet replay boundary
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(Frame, ms, scene, origin, targets)
};

struct Recording {
    static constexpr std::size_t kFrameLimit = 180;
    static constexpr std::size_t kTargetLimit = 600;
    static constexpr std::size_t kByteLimit = 4U * 1024U * 1024U;
    std::vector<Frame> frames;
    bool incomplete{};

    void Add(Frame frame) {
        if (frames.size() >= kFrameLimit || (!frames.empty() && frame.ms <= frames.back().ms)) return;
        if (frame.targets.size() > kTargetLimit) {
            incomplete = true;
            frame.targets.resize(kTargetLimit);
        }
        frames.push_back(std::move(frame));
    }
    [[nodiscard]] const Frame& At(std::uint32_t milliseconds) const {
        const auto upper = std::upper_bound(frames.begin(), frames.end(), milliseconds,
            [](std::uint32_t time, const Frame& frame) { return time < frame.ms; });
        return upper == frames.begin() ? frames.front() : *std::prev(upper);
    }
    std::string Encode() const {
        if (frames.empty()) throw std::runtime_error("Empty radar recording");
        // Keep a single frame's JSON in memory. Null reuses the same slot of
        // the preceding stored frame, never a slot from another scene.
        for (std::size_t stride = 1; ; stride *= 2) {
            std::string out = R"({"schemaVersion":2,"incomplete":)";
            out += incomplete || stride > 1 ? "true" : "false";
            out += R"(,"frames":[)";
            const Frame* previous{};
            for (std::size_t i = 0; i < frames.size(); ++i) {
                if (i % stride && i + 1 != frames.size()) continue;
                const auto& frame = frames[i];
                auto targets = nlohmann::json::array();
                for (std::size_t j = 0; j < frame.targets.size(); ++j) {
                    if (previous && previous->scene == frame.scene && j < previous->targets.size() &&
                        previous->targets[j] == frame.targets[j]) targets.push_back(nullptr);
                    else targets.push_back(frame.targets[j]);
                }
                nlohmann::json row{{"ms",frame.ms},{"scene",frame.scene},{"origin",frame.origin},
                                   {"origin_known",frame.origin_known}};
                row["targets"] = std::move(targets);
                if (previous) out.push_back(',');
                out += row.dump();
                if (out.size() + 2 > kByteLimit) break;
                previous = &frame;
            }
            if (out.size() + 2 <= kByteLimit) { out += "]}"; return out; }
            if (stride >= frames.size()) throw std::runtime_error("Radar recording exceeds storage limit");
        }
    }
    static Recording Parse(std::string_view bytes) {
        if (bytes.size() > kByteLimit) throw std::runtime_error("Radar recording exceeds storage limit");
        const auto json = nlohmann::json::parse(bytes);
        const auto& rows = json.at("frames");
        const bool delta = json.at("schemaVersion") == 2;
        if ((!delta && json.at("schemaVersion") != 1) || !rows.is_array() || rows.empty() || rows.size() > kFrameLimit)
            throw std::runtime_error("Radar recording header is invalid");
        Recording result;
        result.incomplete = json.value("incomplete", false);
        result.frames.reserve(rows.size());
        for (const auto& row : rows) {
            if (!row.at("ms").is_number_unsigned() || row.at("ms").get<std::uint64_t>() > 600000 ||
                !row.at("targets").is_array() || row.at("targets").size() > kTargetLimit)
                throw std::runtime_error("Radar frame is invalid");
            Frame frame;
            row.at("ms").get_to(frame.ms);
            row.at("scene").get_to(frame.scene);
            row.at("origin").get_to(frame.origin);
            frame.origin_known = row.value("origin_known", true);
            frame.targets.reserve(row.at("targets").size());
            for (const auto& value : row.at("targets")) {
                if (delta && value.is_null()) {
                    if (result.frames.empty() || frame.scene != result.frames.back().scene)
                        throw std::runtime_error("Radar frame reference crosses scene boundary");
                    frame.targets.push_back(result.frames.back().targets.at(frame.targets.size()));
                } else frame.targets.push_back(value.get<WorldTarget>());
            }
            const auto valid = [](double v) { return std::isfinite(v) && std::abs(v) <= 1e6; };
            if ((!result.frames.empty() && frame.ms <= result.frames.back().ms) ||
                !std::all_of(frame.origin.begin(), frame.origin.end(), valid))
                throw std::runtime_error("Radar frame time or origin is invalid");
            for (const auto& target : frame.targets) {
                if (target.category < CategoryId::other || target.category >= CategoryId::count ||
                    !valid(target.x) || !valid(target.y) || !valid(target.z) || target.name.size() > 512)
                    throw std::runtime_error("Radar frame target is invalid");
            }
            result.frames.push_back(std::move(frame));
        }
        return result;
    }
};
}  // namespace radar
