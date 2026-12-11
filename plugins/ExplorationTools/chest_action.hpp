#pragma once

#include <cstdint>
#include <set>
#include <string_view>

namespace exploration_farm {
inline bool IsChestInteractionAction(std::string_view action) noexcept {
    const auto endsWith = [&](std::string_view suffix) { return action.ends_with(suffix); };
    if (endsWith("ChestTipsAction") || endsWith("DungeonChestAction") ||
        endsWith("WorldBossChestAction") || endsWith("SuYaDungeonChestAction"))
        return false;
    if (action == "Azur.Gameplay.World.WorldInteract.DefaultWorldInteractAction" ||
        action == "Azur.Gameplay.World.WorldInteract.DirectSendMessageAction" ||
        action == "Azur.Gameplay.World.WorldInteract.SetWorldObjComplete")
        return true;
    return endsWith("ChestAction") || endsWith("ChestEnemyAction");
}

inline bool IsSpecificChestInteractionAction(std::string_view action) noexcept {
    if (!IsChestInteractionAction(action)) return false;
    return action.ends_with("ChestAction") || action.ends_with("ChestEnemyAction") ||
        action.ends_with("RandomChestAction");
}

inline bool IsChestModelName(std::string_view name) noexcept {
    for (std::size_t index{}; index + 5 <= name.size(); ++index) {
        const auto lower = [](char value) {
            return value >= 'A' && value <= 'Z' ? static_cast<char>(value + ('a' - 'A')) : value;
        };
        if (lower(name[index]) == 'c' && lower(name[index + 1]) == 'h' &&
            lower(name[index + 2]) == 'e' && lower(name[index + 3]) == 's' &&
            lower(name[index + 4]) == 't') return true;
    }
    return false;
}

inline bool IsGenericChestInteractionAction(std::string_view action) noexcept {
    return action == "Azur.Gameplay.World.WorldInteract.DefaultWorldInteractAction" ||
        action == "Azur.Gameplay.World.WorldInteract.DirectSendMessageAction" ||
        action == "Azur.Gameplay.World.WorldInteract.SetWorldObjComplete";
}

inline bool IsChestTargetId(std::int32_t id, const std::set<std::int32_t>& chestIds) noexcept {
    return id > 0 && chestIds.contains(id);
}

inline bool IsChestInteractionTarget(std::int32_t id, const std::set<std::int32_t>& chestIds,
                                     std::string_view action, bool knownChestPlace,
                                     bool namedChest) noexcept {
    if (!IsChestInteractionAction(action)) return false;
    return IsChestTargetId(id, chestIds) || knownChestPlace || namedChest ||
        IsSpecificChestInteractionAction(action);
}
} // namespace exploration_farm
