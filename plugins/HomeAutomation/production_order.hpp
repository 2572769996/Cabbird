#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace cabbird::plugins::mill {
struct ProductionEntry {
    std::uint32_t guid{}, product{};
    std::uint64_t units{};
};

// A stock change may come from another producer. Confirm only additional units
// of the requested product in the destination building, including finished ones.
inline bool OrderAdded(const std::vector<ProductionEntry>& before, const std::vector<ProductionEntry>& after,
                       std::uint32_t product, std::uint32_t units) {
    if (units == 0) return false;
    std::uint64_t added{};
    for (const auto& entry : after) {
        if (entry.product != product) continue;
        const auto old = std::find_if(before.begin(), before.end(), [&](const auto& previous) {
            return previous.guid == entry.guid && previous.product == product;
        });
        const auto previous = old == before.end() ? 0 : old->units;
        if (entry.units > previous) added += entry.units - previous;
    }
    return added >= units;
}
} // namespace cabbird::plugins::mill
