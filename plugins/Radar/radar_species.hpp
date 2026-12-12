#pragma once
#include "species_names.hpp"
#include <iterator>

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace radar {
inline const SpeciesNames* Aliases(std::uint32_t id) {
    const auto end = std::end(kSpeciesNames);
    const auto it = std::lower_bound(std::begin(kSpeciesNames), end, id,
        [](const SpeciesNames& names, std::uint32_t key) { return names.id < key; });
    return it != end && it->id == id ? it : nullptr;
}
struct Species {
    std::uint32_t id{};
    std::string name;
    std::vector<std::int32_t> elements;

    bool MatchesName(std::string_view query) const {
        if (name.find(query) != name.npos || std::to_string(id).find(query) != name.npos) return true;
        const auto it = Aliases(id);
        return it &&
               (it->chinese.find(query) != query.npos || it->japanese.find(query) != query.npos);
    }

    bool HasElement(std::int32_t element) const {
        return element < 0 || std::find(elements.begin(), elements.end(), element) != elements.end();
    }
};

struct Watchlist {
    std::string legacy_names;
    std::set<std::uint32_t> species;

    bool Matches(std::uint32_t id, std::string_view name) const {
        if (species.contains(id)) return true;
        if (name.empty()) return false;
        std::string_view names(legacy_names);
        while (!names.empty()) {
            const auto comma = names.find(',');
            const auto entry = names.substr(0, comma);
            const auto first = entry.find_first_not_of(" \t");
            if (first != entry.npos && entry.substr(first, entry.find_last_not_of(" \t") - first + 1) == name)
                return true;
            if (comma == names.npos) break;
            names.remove_prefix(comma + 1);
        }
        return false;
    }
};

inline std::vector<Species> BundledSpecies(bool japanese) {
    std::vector<Species> rows;
    rows.reserve(std::size(kSpeciesNames));
    for (const auto& entry : kSpeciesNames) {
        auto& row = rows.emplace_back(Species{entry.id, std::string(
            japanese && !entry.japanese.empty() ? entry.japanese : entry.chinese), {entry.first}});
        if (entry.second >= 0) row.elements.push_back(entry.second);
    }
    return rows;
}
}  // namespace radar
