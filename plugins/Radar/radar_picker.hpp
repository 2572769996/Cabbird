// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "radar_species.hpp"

#include <windows.h>
#include <memory>

namespace radar {

// Keep the localized sort order and the two aliases until the catalog changes.
// Filtering and reordering only run on a user edit or a catalog refresh.
struct SpeciesPicker {
    std::shared_ptr<const std::vector<Species>> catalog;
    std::vector<const Species*> results;
    bool dirty{true};

    template<class ExtraMatch>
    void Filter(std::shared_ptr<const std::vector<Species>> source, std::string_view search, int element,
                bool selected_only, const std::set<std::uint32_t>& selected, ExtraMatch extra) {
        results.clear();
        if (catalog != source) {
            catalog = std::move(source);
            rows.clear();
            rows.reserve(catalog->size());
            for (const auto& item : *catalog) {
                auto& row = rows.emplace_back(Row{&item, Wide(item.name)});
                if (const auto* alias = Aliases(item.id)) {
                    if (item.name != alias->chinese) row.zh = Wide(alias->chinese);
                    if (item.name != alias->japanese) row.ja = Wide(alias->japanese);
                }
            }
            std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
                const auto result = CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE,
                    a.name.c_str(), -1, b.name.c_str(), -1, nullptr, nullptr, 0);
                return result == CSTR_EQUAL ? a.item->id < b.item->id : result == CSTR_LESS_THAN;
            });
        }
        const auto text = Wide(search);
        const auto first = text.find_first_not_of(L" \t\r\n\u3000");
        const auto query = first == text.npos ? std::wstring_view{} :
            std::wstring_view(text).substr(first, text.find_last_not_of(L" \t\r\n\u3000") - first + 1);
        const auto matches = [&](const std::wstring& name) {
            return !name.empty() && FindNLSStringEx(L"ja-JP", FIND_FROMSTART | NORM_IGNORECASE |
                NORM_IGNOREKANATYPE | NORM_IGNOREWIDTH | NORM_IGNORENONSPACE,
                name.data(), static_cast<int>(name.size()), query.data(), static_cast<int>(query.size()),
                nullptr, nullptr, nullptr, 0) >= 0;
        };
        for (const auto& row : rows) {
            const auto& item = *row.item;
            if (!item.HasElement(element) || (selected_only && !selected.contains(item.id))) continue;
            if (!query.empty() && !item.MatchesName(search) && !matches(row.name) && !matches(row.zh) &&
                !matches(row.ja) && !matches(std::to_wstring(item.id)) && !extra(item.name)) continue;
            results.push_back(&item);
        }
        if (!selected_only && !selected.empty())
            std::stable_partition(results.begin(), results.end(), [&](auto* item) { return selected.contains(item->id); });
        dirty = false;
    }

  private:
    struct Row {
        const Species* item;
        std::wstring name, zh, ja;
    };
    std::vector<Row> rows;

    static std::wstring Wide(std::string_view value) {
        if (value.empty()) return {};
        const auto size = static_cast<int>(value.size());
        const int n = MultiByteToWideChar(CP_UTF8, 0, value.data(), size, nullptr, 0);
        std::wstring text(n, 0);
        if (n) MultiByteToWideChar(CP_UTF8, 0, value.data(), size, text.data(), n);
        // Japanese name searches often use small ya/yu/yo for a full-size
        // kana in the catalog (e.g. species 500045). NLS distinguishes them
        // even with IGNOREKANATYPE. Fold the search copy, not display text.
        constexpr std::wstring_view small = L"\u3083\u3085\u3087\u30e3\u30e5\u30e7\uff6c\uff6d\uff6e";
        constexpr std::wstring_view large = L"\u3084\u3086\u3088\u30e4\u30e6\u30e8\uff94\uff95\uff96";
        for (auto& ch : text) {
            const auto at = small.find(ch);
            if (at != small.npos) ch = large[at];
        }
        return text;
    }
};

}  // namespace radar
