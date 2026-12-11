// SPDX-License-Identifier: AGPL-3.0-only
#include "encounter.hpp"
#include "cabbird/sdk/config_save_queue.hpp"
#include "cabbird/sdk/localization.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {
using cabbird::sdk::StringView;
using cabbird::sdk::Succeeded;
using cabbird::sdk::Ok;
using Json = nlohmann::json;

struct Document {
    std::string name;
    std::filesystem::path path;
    damage_stats::Encounter encounter;
    std::map<std::pair<bool, std::string_view>, const damage_stats::Player*> player_index;
};

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    cabbird::sdk::ConfigSaveQueue save;
    const CabbirdCoreServiceV1* core{};
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdSchedulerServiceV1* scheduler{};
    CabbirdGenerationHandleV1 window{};
    std::atomic_bool stopping{false};
    std::mutex mutex;
    std::string pending_path;
    std::filesystem::path export_path;
    std::shared_ptr<const Document> imported;
    std::vector<std::shared_ptr<const Document>> history;
    bool importing{};
    bool exporting{};
    damage_stats::Error error{};
    damage_stats::Error export_error{};
    bool exported{};
    std::array<char, 4096> path{};
    std::array<char, 4096> destination{};
    std::size_t selected{}, comparison{}, players_page{}, details_page{}, timeline_page{}, official_page{}, compare_page{}, build{};
    std::size_t buffs_page{};
    std::optional<std::size_t> player;
    std::vector<const damage_stats::Detail*> filtered_details;
    bool select_details{};
    int compare{};
};

CabbirdStatusV1 Status(std::uint32_t code) { return {code, 0, {}}; }

template<typename T>
const T* Query(const CabbirdHostApiV1* host, std::string_view id) {
    const auto value = cabbird::sdk::Host(host).Query<T>(id);
    return value && value->struct_size >= sizeof(T) ? value.get() : nullptr;
}

std::string T(Context& c, std::string_view key, std::string_view english) {
    return c.text.Text(key, english);
}

void Text(Context& c, std::string_view value) { c.ui->text(c.ui->user, StringView(value)); }

std::string Number(double value) {
    char bytes[64]{};
    std::snprintf(bytes, sizeof(bytes), "%.2f", value);
    return bytes;
}

std::string Time(const std::optional<double>& value) {
    return value ? Number(*value) : std::string("-");
}

std::string Dps(const damage_stats::Total& row, const damage_stats::Encounter& encounter) {
    return encounter.seconds ? Number(static_cast<double>(row.damage) / *encounter.seconds) : std::string("-");
}

bool Button(Context& c, std::string_view key, std::string_view english, bool enabled = true) {
    return c.ui->button_enabled(c.ui->user, StringView(T(c, key, english)), 0, 0, enabled) != 0;
}

void Cell(Context& c, std::string_view value) {
    c.ui->table_next_column(c.ui->user);
    Text(c, value);
}

void Header(Context& c, std::initializer_list<std::pair<std::string_view, std::string_view>> columns) {
    c.ui->table_next_row(c.ui->user);
    for (const auto& [key, english] : columns) Cell(c, T(c, key, english));
}

bool Table(Context& c, std::string_view id, int columns) {
    return c.ui->begin_table(c.ui->user, StringView(id), columns, 0, 0, 0) != 0;
}

void Log(Context& c, std::string_view value) noexcept {
    try {
        if (c.core && c.core->log)
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_ERROR, StringView(value));
    } catch (...) {}
}

void ResetSelection(Context& c) {
    c.player.reset();
    c.filtered_details.clear();
    c.players_page = c.details_page = c.timeline_page = c.official_page = c.compare_page = 0;
    c.build = 0;
    c.buffs_page = 0;
}

bool Cancelled(const void* raw) noexcept {
    return static_cast<const Context*>(raw)->stopping.load();
}

std::string_view PathText(std::string_view path) {
    if (path.size() >= 2 && path.front() == '"' && path.back() == '"') {
        path.remove_prefix(1); path.remove_suffix(1);
    }
    return path;
}

std::filesystem::path Utf8Path(std::string_view path) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size()));
}

void CABBIRD_CALL Import(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        std::string pending;
        {
            std::scoped_lock lock(c.mutex);
            pending = std::move(c.pending_path);
        }
        const auto path = Utf8Path(pending);
        auto result = damage_stats::ReadEncounter(path, Cancelled, &c);
        std::shared_ptr<Document> document;
        if (result.error == damage_stats::Error::None) {
            document = std::make_shared<Document>();
            document->path = path;
            const auto file = path.filename().u8string();
            document->name.assign(reinterpret_cast<const char*>(file.data()), file.size());
            document->encounter = std::move(result.encounter);
            for (const auto& player : document->encounter.players)
                document->player_index.emplace(std::pair{player.attributed, std::string_view(player.id)}, &player);
        }
        std::scoped_lock lock(c.mutex);
        c.error = result.error;
        c.importing = false;
        c.imported = std::move(document);
    } catch (...) {
        {
            std::scoped_lock lock(c.mutex);
            c.error = damage_stats::Error::Invalid;
            c.importing = false;
        }
        Log(c, "DamageStats archive import failed");
    }
}

void RequestImport(Context& c) {
    const auto path = PathText(c.path.data());
    if (path.empty()) return;
    {
        std::scoped_lock lock(c.mutex);
        if (c.importing || c.exporting) return;
        c.pending_path = path;
        c.importing = true;
        c.error = {};
    }
    CabbirdGenerationHandleV1 task{};
    const auto status = c.scheduler->schedule(c.scheduler->user, 0, Import, &c, &task);
    if (!Succeeded(status) || !task.id) {
        {
            std::scoped_lock lock(c.mutex);
            c.pending_path.clear();
            c.importing = false;
            c.error = damage_stats::Error::File;
        }
        Log(c, "DamageStats could not schedule archive import");
    }
}

void CABBIRD_CALL Export(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    auto error = damage_stats::Error::File;
    try {
        std::filesystem::path source;
        std::string output;
        {
            std::scoped_lock lock(c.mutex);
            source = std::move(c.export_path);
            output = std::move(c.pending_path);
        }
        error = damage_stats::ExportEncounter(source, Utf8Path(output), Cancelled, &c);
    } catch (...) { Log(c, "DamageStats archive export failed"); }
    std::scoped_lock lock(c.mutex);
    c.exporting = false;
    c.exported = error == damage_stats::Error::None;
    c.export_error = error;
}

void RequestExport(Context& c, const Document& document) {
    const auto path = PathText(c.destination.data());
    if (path.empty()) return;
    {
        std::scoped_lock lock(c.mutex);
        if (c.importing || c.exporting) return;
        c.export_path = document.path;
        c.pending_path = path;
        c.exporting = true;
        c.exported = false;
        c.export_error = {};
    }
    CabbirdGenerationHandleV1 task{};
    const auto status = c.scheduler->schedule(c.scheduler->user, 0, Export, &c, &task);
    if (!Succeeded(status) || !task.id) {
        std::scoped_lock lock(c.mutex);
        c.pending_path.clear();
        c.export_path.clear();
        c.exporting = false;
        c.export_error = damage_stats::Error::File;
    }
}

void Failures(Context& c, damage_stats::Error error) {
    switch (error) {
    case damage_stats::Error::None: case damage_stats::Error::Cancelled: break;
    case damage_stats::Error::File:
        Text(c, T(c, "error.file", "Could not open the archive")); break;
    case damage_stats::Error::Invalid:
        Text(c, T(c, "error.invalid", "Invalid or unsupported encounter file")); break;
    case damage_stats::Error::TooLarge:
        Text(c, T(c, "error.large", "Archive exceeds the supported size")); break;
    case damage_stats::Error::Exists:
        Text(c, T(c, "error.exists", "The output file already exists")); break;
    }
}

std::pair<std::size_t, std::size_t> Page(Context& c, std::size_t& page, std::size_t count) {
    constexpr std::size_t per_page = 100;
    const auto last = count ? (count - 1) / per_page : 0;
    page = (std::min)(page, last);
    if (last) {
        if (Button(c, "page.previous", "Previous page", page > 0)) --page;
        c.ui->same_line(c.ui->user, 0, -1);
        if (Button(c, "page.next", "Next page", page < last)) ++page;
        c.ui->same_line(c.ui->user, 0, -1);
        const auto current = std::to_string(page + 1), total = std::to_string(last + 1);
        Text(c, c.text.Format("page.count", "{0} / {1}", std::array<std::string_view, 2>{current, total}));
    }
    return {page * per_page, (std::min)(count, (page + 1) * per_page)};
}

void Summary(Context& c, const damage_stats::Encounter& e) {
    if (Table(c, "damage-summary", 4)) {
        Header(c, {{"column.damage", "Damage"}, {"column.hits", "Hits"},
                   {"column.seconds", "Seconds"}, {"column.dps", "DPS"}});
        c.ui->table_next_row(c.ui->user);
        Cell(c, std::to_string(e.damage)); Cell(c, std::to_string(e.hits));
        Cell(c, Time(e.seconds)); Cell(c, Dps(e, e));
        c.ui->end_table(c.ui->user);
    }
    if (e.partial) Text(c, T(c, "warning.partial", "Incomplete encounter"));
    if (e.legacy_mixed_damage) Text(c, T(c, "warning.mixed", "Legacy archive mixes damage sources"));
    if (e.gaps) {
        const auto count = std::to_string(e.gaps);
        Text(c, c.text.Format("warning.gaps", "Data gaps: {0}", std::array<std::string_view, 1>{count}));
    }
    if (e.estimated_hits) {
        const auto count = std::to_string(e.estimated_hits);
        Text(c, c.text.Format("warning.estimates", "Estimated hits: {0}", std::array<std::string_view, 1>{count}));
    }
}

void Players(Context& c, const damage_stats::Encounter& e) {
    if (Button(c, "filter.all", "All players")) {
        c.player.reset(); c.filtered_details.clear(); c.details_page = 0;
    }
    const auto [first, last] = Page(c, c.players_page, e.players.size());
    if (!Table(c, "damage-players", 5)) return;
    Header(c, {{"column.player", "Player"}, {"column.damage", "Damage"}, {"column.hits", "Hits"},
               {"column.share", "Share %"}, {"column.dps", "DPS"}});
    for (auto i = first; i < last; ++i) {
        const auto& p = e.players[i];
        c.ui->table_next_row(c.ui->user);
        c.ui->table_next_column(c.ui->user);
        const auto name = (p.name.empty() ? T(c, "value.unknown", "Unknown") : p.name) + "###damage-player-" + std::to_string(i);
        if (c.ui->button(c.ui->user, StringView(name), 0, 0) && c.player != i) {
            c.player = i;
            c.select_details = true;
            c.details_page = 0;
            c.filtered_details.clear();
            for (const auto& row : e.details)
                if (row.player == p.id && row.attributed == p.attributed) c.filtered_details.push_back(&row);
        }
        Cell(c, std::to_string(p.damage)); Cell(c, std::to_string(p.hits));
        Cell(c, e.damage ? Number(100.0 * static_cast<double>(p.damage) / static_cast<double>(e.damage)) : "-");
        Cell(c, Dps(p, e));
    }
    c.ui->end_table(c.ui->user);
}

void Details(Context& c, const damage_stats::Encounter& e) {
    if (c.player) {
        const auto& p = e.players[*c.player];
        const auto name = p.name.empty() ? T(c, "value.unknown", "Unknown") : p.name;
        Text(c, c.text.Format("filter.player", "Showing: {0}", std::array<std::string_view, 1>{name}));
        c.ui->same_line(c.ui->user, 0, -1);
        if (Button(c, "filter.all", "All players")) {
            c.player.reset(); c.filtered_details.clear(); c.details_page = 0;
        }
    }
    const auto [first, last] = Page(c, c.details_page, c.player ? c.filtered_details.size() : e.details.size());
    if (!Table(c, "damage-details", 7)) return;
    Header(c, {{"column.player", "Player"}, {"column.source", "Source"}, {"column.action", "Action"},
               {"column.target", "Target"}, {"column.damage", "Damage"}, {"column.hits", "Hits"}, {"column.dps", "DPS"}});
    for (auto i = first; i < last; ++i) {
        const auto& row = c.player ? *c.filtered_details[i] : e.details[i];
        c.ui->table_next_row(c.ui->user);
        Cell(c, row.player_name); Cell(c, row.source); Cell(c, row.skill); Cell(c, row.target);
        Cell(c, std::to_string(row.damage)); Cell(c, std::to_string(row.hits)); Cell(c, Dps(row, e));
    }
    c.ui->end_table(c.ui->user);
}

std::string Kind(Context& c, std::string_view kind) {
    if (kind == "action") return T(c, "kind.action", "Action");
    if (kind == "action_stop") return T(c, "kind.stop", "Action end");
    if (kind == "release") return T(c, "kind.release", "Release");
    if (kind == "swap") return T(c, "kind.swap", "Swap");
    if (kind == "death") return T(c, "kind.death", "Death");
    if (kind == "clear") return T(c, "kind.clear", "Clear");
    if (kind == "gap") return T(c, "kind.gap", "Data gap");
    if (kind == "buff_baseline") return T(c, "kind.baseline", "Initial buff");
    return T(c, "kind.buff", "Buff");
}

void Timeline(Context& c, const damage_stats::Encounter& e) {
    if (!e.damage_curve.empty()) {
        const auto peak = *std::max_element(e.damage_curve.begin(), e.damage_curve.end());
        if (peak) {
            constexpr std::array<std::string_view, 9> bars{" ", "\u2581", "\u2582", "\u2583", "\u2584", "\u2585", "\u2586", "\u2587", "\u2588"};
            std::string curve;
            for (const auto value : e.damage_curve) {
                const auto level = value ? 1 + static_cast<std::size_t>(7.0 * static_cast<double>(value) / static_cast<double>(peak)) : 0;
                curve += bars[level];
            }
            const auto seconds = Time(e.seconds);
            Text(c, c.text.Format("timeline.span", "Damage · 0–{0} s", std::array<std::string_view, 1>{seconds}));
            Text(c, curve);
        }
    }
    const auto [first, last] = Page(c, c.timeline_page, e.timeline.size());
    if (!Table(c, "damage-timeline", 5)) return;
    Header(c, {{"column.seconds", "Seconds"}, {"column.event", "Event"}, {"column.source", "Source"},
               {"column.action", "Action"}, {"column.target", "Target"}});
    for (auto i = first; i < last; ++i) {
        const auto& row = e.timeline[i];
        c.ui->table_next_row(c.ui->user);
        Cell(c, Time(row.seconds)); Cell(c, Kind(c, row.kind)); Cell(c, row.source); Cell(c, row.label); Cell(c, row.target);
    }
    c.ui->end_table(c.ui->user);
}

void Buffs(Context& c, const damage_stats::Encounter& e) {
    const auto [first, last] = Page(c, c.buffs_page, e.buffs.size());
    if (!Table(c, "damage-buffs", 8)) return;
    Header(c, {{"column.buff", "Buff"}, {"column.player", "Player"}, {"column.target", "Target"},
               {"column.source", "Source"}, {"column.seconds", "Seconds"}, {"column.uptime", "Uptime %"},
               {"column.stacks", "Peak stacks"}, {"column.coverage", "Coverage"}});
    for (auto i = first; i < last; ++i) {
        const auto& row = e.buffs[i];
        c.ui->table_next_row(c.ui->user);
        Cell(c, row.id); Cell(c, row.player); Cell(c, row.target); Cell(c, row.source);
        Cell(c, Number(row.seconds)); Cell(c, Number(row.percent)); Cell(c, std::to_string(row.stacks));
        Cell(c, row.open_boundary ? T(c, "buff.open", "Open boundary") : T(c, "buff.observed", "Observed"));
    }
    c.ui->end_table(c.ui->user);
}

void Official(Context& c, const damage_stats::Encounter& e) {
    const auto [first, last] = Page(c, c.official_page, e.official.size());
    if (!Table(c, "damage-official", 6)) return;
    Header(c, {{"column.player", "Player"}, {"column.source", "Source"},
               {"column.damage", "Damage"}, {"column.boss", "Boss damage"},
               {"column.healing", "Healing"}, {"column.damage_taken", "Damage taken"}});
    for (auto i = first; i < last; ++i) {
        const auto& row = e.official[i];
        c.ui->table_next_row(c.ui->user);
        Cell(c, row.player); Cell(c, row.unit);
        Cell(c, row.damage ? std::to_string(*row.damage) : "-");
        Cell(c, row.boss_damage ? std::to_string(*row.boss_damage) : "-");
        Cell(c, row.healing ? std::to_string(*row.healing) : "-");
        Cell(c, row.damage_taken ? std::to_string(*row.damage_taken) : "-");
    }
    c.ui->end_table(c.ui->user);
}

void Builds(Context& c, const damage_stats::Encounter& e) {
    if (e.builds.empty()) return;
    c.build = (std::min)(c.build, e.builds.size() - 1);
    if (Button(c, "build.previous", "Previous snapshot", c.build > 0)) --c.build;
    c.ui->same_line(c.ui->user, 0, -1);
    if (Button(c, "build.next", "Next snapshot", c.build + 1 < e.builds.size())) ++c.build;
    const auto& row = e.builds[c.build];
    Text(c, row.player + "  " + Time(row.seconds));
    c.ui->text_wrapped(c.ui->user, StringView(row.data));
}

void Comparison(Context& c, const damage_stats::Encounter& current) {
    c.ui->checkbox(c.ui->user, StringView(T(c, "compare.enable", "Compare encounter")), &c.compare);
    if (!c.compare || c.history.empty()) return;
    c.comparison = (std::min)(c.comparison, c.history.size() - 1);
    if (Button(c, "compare.previous", "Earlier encounter", c.comparison > 0)) --c.comparison;
    c.ui->same_line(c.ui->user, 0, -1);
    if (Button(c, "compare.next", "Later encounter", c.comparison + 1 < c.history.size())) ++c.comparison;
    const auto& document = *c.history[c.comparison];
    Text(c, document.name);
    const auto& other = document.encounter;
    const auto [first, last] = Page(c, c.compare_page, current.players.size());
    if (!Table(c, "damage-comparison", 5)) return;
    Header(c, {{"column.player", "Player"}, {"compare.current", "Current damage"},
               {"compare.other", "Compared damage"}, {"compare.change", "Damage change"}, {"compare.dps", "DPS change"}});
    for (auto i = first; i < last; ++i) {
        const auto& row = current.players[i];
        const auto found = document.player_index.find({row.attributed, row.id});
        const auto* match = row.attributed && found != document.player_index.end() ? found->second : nullptr;
        c.ui->table_next_row(c.ui->user);
        Cell(c, row.name); Cell(c, std::to_string(row.damage));
        Cell(c, match ? std::to_string(match->damage) : "-");
        Cell(c, match ? Number(static_cast<double>(row.damage) - static_cast<double>(match->damage)) : "-");
        Cell(c, match && current.seconds && other.seconds ?
            Number(static_cast<double>(row.damage) / *current.seconds - static_cast<double>(match->damage) / *other.seconds) : "-");
    }
    c.ui->end_table(c.ui->user);
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!c.window.id || !Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        std::int32_t visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct End { Context& c; ~End() { static_cast<void>(c.windows->end(c.windows->user, c.window)); } } end{c};
        if (!visible) return;
        std::shared_ptr<const Document> imported;
        damage_stats::Error error;
        damage_stats::Error export_error;
        bool busy, exported;
        {
            std::scoped_lock lock(c.mutex);
            imported = std::move(c.imported);
            error = c.error;
            busy = c.importing || c.exporting;
            exported = c.exported;
            export_error = c.export_error;
        }
        if (imported) {
            ResetSelection(c);
            if (c.history.size() == 8) {
                c.history.erase(c.history.begin());
                if (c.comparison > 0) --c.comparison;
            }
            c.history.push_back(std::move(imported));
            c.selected = c.history.size() - 1;
        }
        const auto savePaths = [&] { c.save.Queue(Json{{"path", c.path.data()}, {"destination", c.destination.data()}}.dump()); };
        if (c.ui->input_text(c.ui->user, StringView(T(c, "import.path", "Encounter file path")), c.path.data(), c.path.size(), 0))
            savePaths();
        if (Button(c, "import.open", "Import archive", !busy)) RequestImport(c);
        else Failures(c, error);
        if (c.history.empty()) return;
        c.selected = (std::min)(c.selected, c.history.size() - 1);
        if (Button(c, "history.previous", "Previous encounter", c.selected > 0)) { --c.selected; ResetSelection(c); }
        c.ui->same_line(c.ui->user, 0, -1);
        if (Button(c, "history.next", "Next encounter", c.selected + 1 < c.history.size())) { ++c.selected; ResetSelection(c); }
        const auto& document = *c.history[c.selected];
        Text(c, document.name);
        if (c.ui->input_text(c.ui->user, StringView(T(c, "export.path", "Output .azurfight path")),
                             c.destination.data(), c.destination.size(), 0)) savePaths();
        if (Button(c, "export.save", "Export archive", !busy && c.destination[0])) RequestExport(c, document);
        else if (exported) Text(c, T(c, "export.done", "Archive saved"));
        else Failures(c, export_error);
        const auto& e = document.encounter;
        Summary(c, e);
        if (!c.ui->begin_tab_bar(c.ui->user, StringView("damage-tabs"), 0)) return;
        const auto tab = [&](std::string_view key, std::string_view english, auto draw, std::uint32_t flags = 0) {
            if (c.ui->begin_tab_item(c.ui->user, StringView(T(c, key, english)), nullptr, flags, 1)) {
                draw(); c.ui->end_tab_item(c.ui->user);
            }
        };
        tab("tab.players", "Players", [&] { Players(c, e); });
        tab("tab.details", "Damage details", [&] { Details(c, e); },
            std::exchange(c.select_details, false) ? CABBIRD_UI_TAB_ITEM_V1_SET_SELECTED : 0);
        tab("tab.timeline", "Timeline", [&] { Timeline(c, e); });
        tab("tab.buffs", "Buff coverage", [&] { Buffs(c, e); });
        tab("tab.official", "Official totals", [&] { Official(c, e); });
        tab("tab.builds", "Build snapshots", [&] { Builds(c, e); });
        tab("tab.compare", "Comparison", [&] { Comparison(c, e); });
        c.ui->end_tab_bar(c.ui->user);
    } catch (...) { Log(c, "DamageStats window draw failed"); }
}

CabbirdStatusV1 BindConfig(Context& c, const CabbirdHostApiV1* host) {
    const auto* config = Query<CabbirdConfigServiceV1>(host, CABBIRD_CONFIG_SERVICE_V1_ID);
    if (!config || !config->register_schema || !config->read || !config->write_atomic)
        return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
    const auto path_schema = Json{{"type", "string"}, {"maxLength", c.path.size() - 1}};
    const auto schema = Json{{"type", "object"}, {"properties", {{"path", path_schema}, {"destination", path_schema}}},
                             {"required", {"path"}}, {"additionalProperties", false}}.dump();
    CabbirdGenerationHandleV1 handle{};
    const auto registered = config->register_schema(config->user, StringView("damage-stats-settings"), 1,
        {reinterpret_cast<const std::uint8_t*>(schema.data()), schema.size()}, &handle);
    if (!Succeeded(registered)) return registered;
    c.save.Bind(host, config, "damage-stats-settings", 1);
    std::size_t size{};
    std::uint32_t version{};
    const auto status = config->read(config->user, StringView("damage-stats-settings"), &version, {nullptr, 0}, &size);
    if ((Succeeded(status) || status.code == CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) && version == 1 && size && size <= 65536) {
        std::string bytes(size, '\0');
        if (Succeeded(config->read(config->user, StringView("damage-stats-settings"), &version,
            {reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size()}, &size)) && size <= bytes.size()) {
            const auto json = Json::parse(bytes.begin(), bytes.begin() + size, nullptr, false);
            if (json.is_object()) {
                const auto loadPath = [&](auto& data, const char* key) {
                    const auto it = json.find(key);
                    if (it == json.end() || !it->is_string()) return;
                    const auto& path = it->template get_ref<const std::string&>();
                    if (path.size() < data.size()) std::memcpy(data.data(), path.c_str(), path.size() + 1);
                };
                loadPath(c.path, "path"); loadPath(c.destination, "destination");
            }
        }
    }
    return Ok();
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->ui = Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        c->scheduler = Query<CabbirdSchedulerServiceV1>(host, CABBIRD_SCHEDULER_SERVICE_V1_ID);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        if (!c->ui || !c->ui->text || !c->ui->input_text || !c->ui->button || !c->ui->button_enabled ||
            !c->ui->same_line || !c->ui->checkbox || !c->ui->begin_table || !c->ui->end_table ||
            !c->ui->table_next_column || !c->ui->table_next_row || !c->ui->begin_tab_bar || !c->ui->end_tab_bar ||
            !c->ui->begin_tab_item || !c->ui->end_tab_item || !c->ui->text_wrapped ||
            !c->windows || !c->windows->register_window || !c->windows->release_window ||
            !c->windows->state || !c->windows->begin || !c->windows->end ||
            !c->scheduler || !c->scheduler->schedule) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const auto status = BindConfig(*c, host);
        if (!Succeeded(status)) return status;
        *output = c.release();
        return Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        c.stopping = false;
        const auto title = T(c, "window.title", "Damage Replay Viewer");
        CabbirdWindowSpecV1 spec{};
        spec.struct_size = sizeof(spec);
        spec.id = StringView("damage-stats"); spec.title = StringView(title);
        spec.initial_width = 860; spec.initial_height = 600;
        spec.minimum_width = 420; spec.minimum_height = 240;
        spec.maximum_width = 8192; spec.maximum_height = 8192; spec.default_open = 1;
        return c.windows->register_window(c.windows->user, &spec, &c.window);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        c.stopping = true;
        {
            std::scoped_lock lock(c.mutex);
            c.pending_path.clear();
            c.export_path.clear();
            c.importing = false;
            c.exporting = false;
        }
        auto status = c.save.Flush() ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
        if (c.window.id) {
            const auto released = c.windows->release_window(c.windows->user, c.window);
            if (Succeeded(released) || released.code == CABBIRD_STATUS_V1_NOT_FOUND) c.window = {};
            else status = released;
        }
        return status;
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

void CABBIRD_CALL Unload(void* raw) noexcept { try { delete static_cast<Context*>(raw); } catch (...) {} }
} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* d) {
    if (!d || d->struct_size < sizeof(*d) || d->api_major != CABBIRD_PLUGIN_API_V1_MAJOR)
        return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *d = {sizeof(*d), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
          StringView("carolbcsi.damage-stats"), StringView("Damage Replay Viewer"), StringView("CarolBicsi"), StringView("0.1.0"),
          Load, Start, Stop, Unload, nullptr, Draw};
    return Ok();
}
