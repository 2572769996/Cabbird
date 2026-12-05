#pragma once

#include <cstdint>

namespace cabbird::damage_replay {

enum class SourceGroup : std::uint8_t { Local, Other, Unselected };

struct SourceIdentity {
    std::int32_t entity{};
    std::int32_t player{};
    std::int32_t attacker{};
};

struct ControlledIdentity {
    std::int32_t entity{};
    std::int32_t player{};
};

struct Config {
    bool self_enabled{};
    std::uint32_t self_calls{1};
    bool others_enabled{};
    std::uint32_t other_calls{1};
};

constexpr SourceGroup ClassifySource(SourceIdentity source, ControlledIdentity controlled) noexcept {
    if (source.player != 0) {
        if (source.player == controlled.entity ||
            (controlled.player != 0 && source.player == controlled.player))
            return SourceGroup::Local;
        return SourceGroup::Other;
    }
    return source.entity == controlled.entity || source.attacker == controlled.entity
        ? SourceGroup::Local : SourceGroup::Unselected;
}

constexpr std::uint32_t CallsFor(SourceGroup group, const Config& config) noexcept {
    switch (group) {
    case SourceGroup::Local:
        return config.self_enabled && config.self_calls > 1 ? config.self_calls : 1;
    case SourceGroup::Other:
        return config.others_enabled && config.other_calls > 1 ? config.other_calls : 1;
    case SourceGroup::Unselected:
        return 1;
    }
    return 1;
}

} // namespace cabbird::damage_replay
