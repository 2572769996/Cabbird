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
enum class CategoryId { other, player, monster, npc, world, special, egg, daily, chest, astraxiom, puzzle, repair, wumi, challenge, book, tracked, count };

struct WorldTarget {
    CategoryId category{};
    std::uint64_t id{};
    std::uint32_t member{};
    double x{}, y{}, z{};
    std::string name;
    bool estimated{}, unplaced{};
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(WorldTarget, category, id, member, x, y, z, name, estimated, unplaced)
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
    NLOHMANN_DEFINE_TYPE_INTRUSIVE(Frame, ms, scene, origin, targets)
};

struct Recording {
    static constexpr std::size_t kFrameLimit = 180;
    static constexpr std::size_t kTargetLimit = 600;
    static constexpr std::size_t kByteLimit = 4U * 1024U * 1024U;
    std::vector<Frame> frames;

    void Add(Frame frame) {
        if (frames.size() >= kFrameLimit || (!frames.empty() && frame.ms <= frames.back().ms)) return;
        if (frame.targets.size() > kTargetLimit) frame.targets.resize(kTargetLimit);
        frames.push_back(std::move(frame));
    }
    [[nodiscard]] const Frame& At(std::uint32_t milliseconds) const {
        const auto upper = std::upper_bound(frames.begin(), frames.end(), milliseconds,
            [](std::uint32_t time, const Frame& frame) { return time < frame.ms; });
        return upper == frames.begin() ? frames.front() : *std::prev(upper);
    }
    std::string Encode() const {
        auto json = nlohmann::json{{"schemaVersion", 1}, {"frames", frames}};
        auto out = json.dump();
        auto& rows = json["frames"];
        while (out.size() > kByteLimit && rows.size() > 2) {
            auto sparse = nlohmann::json::array();
            for (std::size_t i = 0; i + 1 < rows.size(); i += 2) sparse.push_back(std::move(rows[i]));
            sparse.push_back(std::move(rows.back()));
            rows = std::move(sparse);
            out = json.dump();
        }
        if (out.size() > kByteLimit) throw std::runtime_error("Radar recording exceeds storage limit");
        return out;
    }
    static Recording Parse(std::string_view bytes) {
        if (bytes.size() > kByteLimit) throw std::runtime_error("Radar recording exceeds storage limit");
        const auto json = nlohmann::json::parse(bytes);
        const auto& rows = json.at("frames");
        if (json.at("schemaVersion") != 1 || !rows.is_array() || rows.empty() || rows.size() > kFrameLimit)
            throw std::runtime_error("Radar recording header is invalid");
        Recording result;
        for (const auto& row : rows) {
            if (!row.at("ms").is_number_unsigned() || row.at("ms").get<std::uint64_t>() > 600000 ||
                !row.at("targets").is_array() || row.at("targets").size() > kTargetLimit)
                throw std::runtime_error("Radar frame is invalid");
            auto frame = row.get<Frame>();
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
