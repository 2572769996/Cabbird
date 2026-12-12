// SPDX-License-Identifier: AGPL-3.0-only
#include "radar_capture.hpp"
#include "cabbird/plugin_support/chart_surface.hpp"
#include "radar_view.hpp"
#include "radar_picker.hpp"
#include "radar_world.hpp"
#include "game_map.hpp"

#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/sdk/plugin.h"
#include "cabbird/sdk/services/ui_resources.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace {
using namespace cabbird::plugins;
namespace sdk = cabbird::sdk;
using radar::CategoryId;
using Clock = std::chrono::steady_clock;
constexpr auto kRefresh = std::chrono::milliseconds(125);
constexpr auto kExpiry = std::chrono::milliseconds(400);
constexpr std::size_t kPageSize = 24;
constexpr std::size_t kMarkers = 96;
constexpr float kMinRange = 150, kMaxRange = 500, kMaxDistance = 5000;

struct Category {
    const char* key;
    const char* name;
    std::uint32_t color;
};
constexpr std::array<Category, static_cast<std::size_t>(CategoryId::count)> kCategories{{
    {"category.other", "Unclassified", 0xffb4bcbc},
    {"category.player", "Players", 0xff9aef64},
    {"category.monster", "Monsters", 0xff7588ff},
    {"category.npc", "NPCs", 0xff66e6ff},
    {"category.world", "World objects", 0xfffdcf68},
    {"category.special", "Special Kibos", 0xff70c0ff},
    {"category.egg", "Wild eggs", 0xff7ce0a1},
    {"category.daily", "Daily chests", 0xffff99c6},
    {"category.chest", "Treasure chests", 0xff72e5ff},
    {"category.astraxiom", "Astraxioms", 0xffffe970},
    {"category.puzzle", "Kibo puzzles", 0xffdbc5ff},
    {"category.repair", "Repair puzzles", 0xff7dedbc},
    {"category.wumi", "Wumi puzzles", 0xffe6a8ff},
    {"category.challenge", "Challenges", 0xff93b8ff},
    {"category.book", "Books to collect", 0xffc19bff},
    {"category.tracked", "Watched creatures", 0xfff6d589},
    {"category.transfer", "Star veins", 0xffdfa866},
    {"category.sub_transfer", "Secondary waypoints", 0xfffff07e},
    {"category.reborn_door", "Rebirth gates", 0xffc8f3fb},
    {"category.crossing", "Map passages", 0xffc2b188},
    {"category.area_level", "Area levels", 0xffd7c7ff},
    {"category.buff", "Field buff stations", 0xff79ec99},
    {"category.building", "Bonus facilities", 0xff96abfe},
    {"category.elite", "Elite challenges", 0xff8c6cff},
    {"category.boss", "Bosses", 0xff5855fa},
    {"category.monster_boss", "Monster bosses", 0xff739af8},
    {"category.mythical", "Mythical Kibos", 0xffe788ff},
    {"category.swarm", "Kibo outbreaks", 0xffcf89f8},
    {"category.habitat", "Watched habitats", 0xffb9e984},
    {"category.duel_group", "Kibo duel groups", 0xfffff880},
    {"category.duel", "Kibo duels", 0xff7acea3},
    {"category.arena", "Duel arenas", 0xffbf90eb},
    {"category.dungeon", "Dungeons", 0xffea9a9b},
    {"category.dynamic_dungeon", "Dynamic dungeons", 0xffc6a6f6},
    {"category.dungeon_boss", "Dungeon bosses", 0xff6275cc},
    {"category.task", "Quest targets", 0xff6adbff},
    {"category.task_npc", "Quest NPCs", 0xff97f9fc},
    {"category.entrust", "Commission NPCs", 0xffadb1ff},
    {"category.journey", "Journey points", 0xfffff3ac},
    {"category.photo", "Photo spots", 0xffffb49d},
    {"category.fishing", "Fishing spots", 0xfff2d568},
    {"category.wood", "Timber", 0xff79aeec},
    {"category.ore", "Ore", 0xffd79a8c},
    {"category.stone", "Stone", 0xffddd9d5},
    {"category.gem", "Gems", 0xfffff47f},
    {"category.fibre", "Fibres", 0xffaef3ca},
    {"category.berry", "Berries", 0xff9c7eff},
    {"category.herb", "Medicinal herbs", 0xff79e699},
    {"category.flower", "Flowers", 0xfffeb6ff},
    {"category.food", "Food ingredients", 0xff6cb0ff},
    {"category.other_material", "Other materials", 0xff8cdbc3},
    {"category.gather", "Map resources", 0xff99db8b},
    {"category.own_pin", "Personal markers", 0xfffafafa},
}};
constexpr auto kBaseCategories = static_cast<std::size_t>(CategoryId::special);
constexpr auto kRecordPath = "radar-replay.json";
enum class RecordState { idle, recording, stop, saving };

struct Settings {
    int minimap{1}, labels{}, self{1}, interests{1}, follow_map{1};
    float range{300}; // Recording playback zoom, independent from the live game map.
    float radius_m{500}, icon_percent{100};
    int rim{1}, big_map{1}, all_distances{1}, only_pin{};
    std::array<float, kCategories.size()> category_m{};
    std::string search, watch;
    std::array<int, kCategories.size()> categories{0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Settings, minimap, labels, range, search, watch, categories, self, interests, follow_map, radius_m, rim, category_m, big_map, all_distances, only_pin, icon_percent)

// The first 16 slots are the original on-disk and replay IDs. Append new defaults
// without changing the user's switches, distance overrides or other settings.
constexpr auto kOriginalCount = static_cast<std::size_t>(CategoryId::transfer);
Settings ReadSettings(Json value) {
    const Settings defaults{};
    for (const auto key : {"categories", "category_m"}) {
        auto it = value.find(key);
        if (it == value.end() || !it->is_array() || it->size() < kOriginalCount) continue;
        while (it->size() < kCategories.size()) {
            const auto index = it->size();
            if (key == std::string_view("categories")) it->push_back(defaults.categories[index]);
            else it->push_back(0.f);
        }
    }
    return value.get<Settings>();
}

std::uint64_t CatalogMask(const Settings& settings) {
    static_assert(kCategories.size() <= 64);
    std::uint64_t mask{};
    for (auto i = kOriginalCount; i < kCategories.size(); ++i)
        if (settings.categories[i]) mask |= std::uint64_t{1} << i;
    return mask;
}

struct SpeciesPreferences {
    std::set<std::uint32_t> ids;
    std::string search;
    int element{-1}, selected_only{};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SpeciesPreferences, ids, search, element, selected_only)

Json Schema() {
    auto schema = ObjectSchema({{"minimap", ToggleSchema()}, {"labels", ToggleSchema()},
        {"range", NumberSchema(kMinRange, kMaxRange)},
        {"search", {{"type", "string"}, {"maxLength", 127}}},
        {"watch", {{"type", "string"}, {"maxLength", 511}}},
        {"categories", ArraySchema(kCategories.size(), ToggleSchema())}});
    // Live map settings are optional for existing watchlists.
    schema["properties"]["radius_m"] = NumberSchema(10, kMaxDistance);
    schema["properties"]["rim"] = ToggleSchema();
    schema["properties"]["big_map"] = ToggleSchema();
    schema["properties"]["icon_percent"] = NumberSchema(70, 200);
    schema["properties"]["all_distances"] = ToggleSchema();
    schema["properties"]["only_pin"] = ToggleSchema();
    schema["properties"]["category_m"] = ArraySchema(kCategories.size(), NumberSchema(0, kMaxDistance));
    for (auto key : {"category_m", "categories"}) schema["properties"][key]["minItems"] = kOriginalCount;
    schema["properties"]["follow_map"] = ToggleSchema();
    schema["properties"]["self"] = ToggleSchema();
    schema["properties"]["interests"] = ToggleSchema();
    return schema;
}

constexpr bool Interest(std::size_t kind) {
    return (kind >= static_cast<std::size_t>(CategoryId::chest) && kind <= static_cast<std::size_t>(CategoryId::challenge)) ||
        kind == static_cast<std::size_t>(CategoryId::photo);
}

struct Selection {
    std::int32_t scene{};
    std::uint32_t epoch{};
    CategoryId category{};
    std::uint64_t id{}, live{};
    std::uint32_t member{};
    std::array<double, 3> fixed_position{};
    bool operator==(const Selection&) const = default;
};

struct Target {
    std::size_t category{};
    double x{}, z{}, distance{}, world_x{}, world_y{}, world_z{};
    std::string name;
    bool estimated{}, unplaced{};
    std::uint32_t trait{};
    std::uint32_t species{};
    Selection key;
};

struct Snapshot {
    Clock::time_point sampled;
    std::vector<Target> targets;
    std::int32_t scene{};
    std::array<double,3> origin{};
    std::array<std::size_t, kCategories.size()> totals{};
    bool origin_known{};
    std::map<std::uint32_t, std::size_t> species_counts;
};

struct LiveEntry {
    radar::SpeciesReader::Live details;
    Clock::time_point sampled{}, seen{};
};

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    ConfigStore config, species_config;
    const CabbirdCoreServiceV1* core{};
    const CabbirdInputServiceV1* input{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdUnityPlayerServiceV1* player{};
    const CabbirdUnityEntitiesServiceV1* entities{};
    const CabbirdIl2CppServiceV2* runtime{};
    const CabbirdStorageServiceV1* storage{};
    const CabbirdSchedulerServiceV1* scheduler{};
    CabbirdGenerationHandleV1 window{};
    Settings settings;
    bool show_list{};
    std::array<std::uint64_t, 2> reported_marks{};
    std::array<const Target*, kCategories.size()> closest{}; // Owned by filtered_source
    float icon_scale{};
    Clock::time_point last_scale{};
    std::string watch_summary;
    bool show_filters{}, show_replay{}, select_self{};
    std::optional<Selection> selected;
    const Target* highlighted{}; // Owned by filtered_source
    std::array<char, 128> search{};
    std::array<char, 512> watch{};
    SpeciesPreferences species_preferences;
    std::array<char, 128> species_search{};
    std::optional<std::set<std::uint32_t>> editing_species;
    radar::SpeciesPicker picker;
    std::string map_query;
    std::set<std::uint32_t> matching_species;
    std::size_t category_page{};
    std::atomic<std::uint64_t> catalog_mask{};
    std::size_t species_page{};
    std::shared_ptr<const std::vector<radar::Species>> bundled_species;
    std::atomic<bool> load_species{};
    std::atomic<std::shared_ptr<const std::vector<radar::Species>>> species_catalog;
    radar::SpeciesReader species_reader;
    Clock::time_point species_retry{};
    std::unordered_map<std::uint64_t, LiveEntry> live_species;
    std::size_t live_cursor{};
    std::int32_t live_scene{};
    radar::WorldReader world;
    radar::GameMapReader map_reader;
    Clock::time_point next_map{};
    std::atomic_bool follow_map{true};
    std::atomic<std::shared_ptr<const radar::GameMap>> map;
    std::string map_status;
    std::string world_error;
    std::string ecology_error, catalog_error, catalog_status;
    Clock::time_point next_progress{};
    Clock::time_point next_world{}, world_retry{}, next_frame{}, record_origin{};
    radar::Recording recording;
    std::atomic<std::shared_ptr<const radar::Recording>> pending_recording, replay;
    std::atomic<RecordState> record_state{};
    std::atomic<bool> replay_loading{};
    std::atomic<int> replay_error{};
    std::array<char, 4096> capture_path{};
    std::mutex replay_request;
    std::string pending_capture_path;
    std::shared_ptr<const radar::Recording> replay_choice;
    std::shared_ptr<const Snapshot> replay_snapshot;
    std::uint32_t replay_ms{}, last_replay_ms{UINT32_MAX};
    Clock::time_point replay_origin{};
    bool play{};
    std::shared_ptr<const Snapshot> filtered_source;
    std::vector<const Target*> filtered_targets, full_targets;
    std::size_t page{};
    Clock::time_point next_sample{};
    std::atomic<Clock::time_point> last_draw{};
    std::atomic<bool> want_labels{};
    std::atomic<std::shared_ptr<const radar::Watchlist>> watchlist;
    std::atomic<std::shared_ptr<const Snapshot>> snapshot;
};

void Log(const Context& c, std::string_view message) noexcept {
    if (c.core && c.core->log)
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_ERROR, StringView(message));
}

std::shared_ptr<const Snapshot> MakeSnapshot(const radar::Frame& frame, Clock::time_point now,
                                             std::map<std::uint32_t, std::size_t> species_counts = {},
                                             const radar::Watchlist* replayWatch = nullptr,
                                             std::span<const std::uint64_t> liveIds = {}) {
    auto snapshot = std::make_shared<Snapshot>();
    snapshot->sampled = now;
    snapshot->origin_known = frame.origin_known;
    snapshot->scene = frame.scene;
    snapshot->origin = frame.origin;
    snapshot->species_counts = std::move(species_counts);
    snapshot->targets.reserve(frame.targets.size());
    for (const auto& mark : frame.targets) {
        const auto x = mark.x - frame.origin[0];
        const auto z = mark.z - frame.origin[2];
        const double distance = mark.unplaced || !frame.origin_known ?
            std::numeric_limits<double>::infinity() : std::hypot(x, mark.y - frame.origin[1], z);
        auto category = mark.category;
        const bool creature = category == CategoryId::monster || category == CategoryId::tracked ||
            category == CategoryId::special;
        const auto species = mark.species ? mark.species : creature && !mark.id ? mark.member : 0;
        auto name = mark.name;
        if (species && (name.empty() || name.starts_with('#'))) {
            if (const auto* entry = radar::Aliases(species)) name = entry->chinese;
        }
        if (replayWatch && creature && !mark.unplaced && frame.origin_known && std::hypot(x,z) <= 300 && !mark.estimated) {
            if (species) ++snapshot->species_counts[species];
            if (category != CategoryId::special && (species || !name.empty()))
                category = replayWatch->Matches(species, name) ? CategoryId::tracked : CategoryId::monster;
        }
        ++snapshot->totals[static_cast<std::size_t>(category)];
        Selection key{frame.scene, frame.world_epoch, category, mark.id, 0, mark.member};
        const auto index = snapshot->targets.size();
        if (index < liveIds.size()) key.live = liveIds[index];
        if (!key.live && !key.id) key.fixed_position = {mark.x, mark.y, mark.z};
        snapshot->targets.push_back({static_cast<std::size_t>(category), x, z, distance,
            mark.x, mark.y, mark.z, std::move(name), mark.estimated, mark.unplaced, mark.trait, species, key});
    }
    std::stable_sort(snapshot->targets.begin(), snapshot->targets.end(),
        [](const Target& a, const Target& b) { return a.distance < b.distance; });
    return snapshot;
}

void ReadGameMap(Context& c, const CabbirdIl2CppApiV2& api) {
    if (!c.follow_map.load() || !c.world.scene) {
        c.map.store(nullptr);
        return;
    }
    const auto now = Clock::now();
    if (now < c.next_map) return;
    c.next_map = now + std::chrono::milliseconds(32);
    const auto player = ReadPlayer(c.player);
    if (!PlayerValid(player)) return;
    radar::GameMap frame;
    bool available = false;
    try {
        available = c.map_reader.Read(api, c.world.scene, player.position, frame);
        if (!available) c.next_map = now + std::chrono::milliseconds(300);
    } catch (const std::exception& e) {
        c.map_reader.state = e.what();
        c.next_map = now + std::chrono::seconds(2);
    }
    c.map.store(available ? std::make_shared<const radar::GameMap>(frame) : nullptr);
    const auto& status = c.map_reader.state;
    if (c.map_status != status && !status.empty()) {
        c.map_status = status;
        if (c.core && c.core->log)
            c.core->log(c.core->user, available ? CABBIRD_CORE_LOG_LEVEL_V1_INFO : CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                StringView("Radar: " + status));
    }
}

CabbirdStatusV1 CABBIRD_CALL ReadWorld(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (!api) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
    try {
        c.world.Step(*api, Clock::now(), c.catalog_mask.load(), c.watchlist.load().get());
        const auto& catalog = c.world.catalog;
        if (c.catalog_error != catalog.error) {
            c.catalog_error = catalog.error;
            if (!catalog.error.empty()) Log(c, catalog.error);
        }
        if (c.catalog_status != catalog.status) {
            c.catalog_status = catalog.status;
            if (!catalog.status.empty() && c.core && c.core->log)
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(catalog.status));
        }
        if (catalog.status.empty() && c.world.scene && c.core && c.core->log && Clock::now() >= c.next_progress) {
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(c.world.Progress()));
            c.next_progress = Clock::now() + std::chrono::seconds(8);
        }
        ReadGameMap(c, *api);
        if (c.ecology_error != c.world.ecology_error) {
            c.ecology_error = c.world.ecology_error;
            if (!c.ecology_error.empty()) Log(c, c.ecology_error);
        }
        c.world_error.clear();
        return sdk::Ok();
    } catch (const std::exception& e) {
        try {
            if (c.world_error != e.what()) { c.world_error = e.what(); Log(c, c.world_error); }
            c.world.Reset(0);
        } catch (...) {}
        c.world_retry = Clock::now() + std::chrono::seconds(2);
    } catch (...) {}
    return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
}

CabbirdStatusV1 CABBIRD_CALL ReadSpeciesCatalog(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (!api) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
    try {
        if (auto catalog = c.species_reader.ReadCatalog(*api)) c.species_catalog.store(std::move(catalog));
        return sdk::Ok();
    } catch (const std::exception& error) {
        Log(c, error.what());
    } catch (...) {}
    c.species_retry = Clock::now() + std::chrono::seconds(5);
    return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
}

struct LiveQuery { std::uint64_t id, address; std::size_t index; };
struct LiveWork { Context& context; std::span<const LiveQuery> targets; Clock::time_point now; };

CabbirdStatusV1 CABBIRD_CALL ReadLiveSpecies(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
    const auto& work = *static_cast<LiveWork*>(raw);
    auto& c = work.context;
    if (!api || work.targets.empty()) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
    try {
        const auto deadline = Clock::now() + std::chrono::microseconds(650);
        const auto count = work.targets.size();
        for (std::size_t step{}; step < std::min<std::size_t>(count, 16); ++step) {
            if (step && Clock::now() >= deadline) break;
            const auto& target = work.targets[c.live_cursor++ % count];
            auto& entry = c.live_species.at(target.id);
            if (work.now - entry.sampled < std::chrono::milliseconds(300)) continue;
            entry.sampled = work.now;
            try { entry.details = c.species_reader.Inspect(*api, target.address); }
            catch (const std::exception&) { entry.details = {}; }
        }
        return sdk::Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

void CABBIRD_CALL SaveReplay(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    auto recording = c.pending_recording.exchange(nullptr);
    try {
        if (recording) {
            const auto bytes = recording->Encode();
            if (!Succeeded(c.storage->write_atomic(c.storage->user, StringView(kRecordPath),
                    {reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()})))
                throw std::runtime_error("Radar could not save replay");
        }
    } catch (...) { c.replay_error.store(2); Log(c, "Radar could not save replay"); }
    c.record_state.store(RecordState::idle);
}

void CABBIRD_CALL LoadReplay(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    bool importing = false;
    try {
        std::string capture;
        {
            const std::lock_guard lock(c.replay_request);
            capture.swap(c.pending_capture_path);
        }
        importing = !capture.empty();
        if (importing) {
            const auto path = std::filesystem::path(std::u8string(capture.begin(), capture.end()));
            if (!std::filesystem::is_regular_file(path)) throw std::runtime_error("Radar capture is not a file");
            std::ifstream file(path, std::ios::binary);
            c.replay.store(std::make_shared<radar::Recording>(radar::ReadPacketCapture(file)));
        } else {
            std::size_t length{};
            auto status = c.storage->read(c.storage->user, StringView(kRecordPath), {}, &length);
            if ((!Succeeded(status) && status.code != CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) ||
                length == 0 || length > radar::Recording::kByteLimit) throw std::runtime_error("Radar replay unavailable");
            std::string bytes(length, '\0');
            status = c.storage->read(c.storage->user, StringView(kRecordPath),
                {reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size()}, &length);
            if (!Succeeded(status) || length != bytes.size()) throw std::runtime_error("Radar replay not read");
            c.replay.store(std::make_shared<radar::Recording>(radar::Recording::Parse(bytes)));
        }
        c.replay_error.store(0);
    } catch (const std::exception& e) { c.replay_error.store(importing ? 3 : 1); Log(c, e.what()); }
    catch (...) { c.replay_error.store(importing ? 3 : 1); }
    c.replay_loading.store(false);
}

void QueueReplay(Context& c, std::string_view capture = {}) {
    {
        const std::lock_guard lock(c.replay_request);
        c.pending_capture_path = capture;
    }
    c.replay_loading.store(true);
    c.replay_error.store(0);
    CabbirdGenerationHandleV1 task{};
    if (!Succeeded(c.scheduler->schedule(c.scheduler->user, 0, LoadReplay, &c, &task))) {
        c.replay_loading.store(false);
        c.replay_error.store(capture.empty() ? 1 : 3);
    }
}

void FinishRecording(Context& c) {
    c.record_state.store(RecordState::saving);
    c.record_origin = {};
    c.next_frame = {};
    if (c.recording.frames.empty()) { c.record_state.store(RecordState::idle); return; }
    std::shared_ptr<radar::Recording> recording;
    try { recording = std::make_shared<radar::Recording>(std::exchange(c.recording, {})); }
    catch (...) { c.record_state.store(RecordState::idle); c.replay_error.store(2); return; }
    c.pending_recording.store(std::move(recording));
    CabbirdGenerationHandleV1 task{};
    if (!Succeeded(c.scheduler->schedule(c.scheduler->user, 0, SaveReplay, &c, &task))) {
        c.pending_recording.store(nullptr);
        c.record_state.store(RecordState::idle);
        c.replay_error.store(2);
        Log(c, "Radar could not schedule replay save");
    }
}

void CABBIRD_CALL Update(void* raw, double) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        const auto now = Clock::now();
        const auto state = c.record_state.load();
        const bool recording = state == RecordState::recording;
        if (state == RecordState::stop) FinishRecording(c);
        if (recording && c.record_origin != Clock::time_point{} && now - c.record_origin > std::chrono::minutes(10)) {
            FinishRecording(c);
            return;
        }
        if (c.load_species.load() && c.runtime && !c.replay.load() && !c.species_catalog.load() && now >= c.species_retry)
            c.runtime->with_runtime_v2(c.runtime->user, ReadSpeciesCatalog, &c);
        if (!c.player) return;
        if (!recording && (c.replay.load() || now - c.last_draw.load(std::memory_order_relaxed) > kExpiry)) return;
        if (c.runtime && now >= c.world_retry && now >= c.next_world) {
            c.next_world = now + std::chrono::milliseconds(20);
            if (!Succeeded(c.runtime->with_runtime_v2(c.runtime->user, ReadWorld, &c))) c.world.Reset(0);
        }
        if (now < c.next_sample) return;
        c.next_sample = now + kRefresh;
        if (c.entities && (recording || c.want_labels.load(std::memory_order_relaxed)) && c.entities->set_want_labels)
            c.entities->set_want_labels(c.entities->user, 1);
        const auto player = ReadPlayer(c.player);
        if (!PlayerValid(player)) {
            c.snapshot.store(nullptr);
            c.live_species.clear();
            return;
        }
        radar::Frame frame;
        frame.scene = c.world.scene;
        std::copy_n(player.position, 3, frame.origin.begin());
        frame.targets = c.world.ready;
        const auto count = c.entities ? c.entities->entity_count(c.entities->user) : 0;
        const auto watchlist = c.watchlist.load();
        if (c.live_scene != frame.scene) {
            c.live_scene = frame.scene;
            c.live_species.clear();
        }
        std::vector<LiveQuery> live_queries;
        std::map<std::uint32_t, std::size_t> species_counts;
        frame.targets.reserve(frame.targets.size() + count);
        // Keep transient entity identities out of saved recordings.
        std::vector<std::uint64_t> liveIds(frame.targets.size());
        liveIds.reserve(frame.targets.capacity());
        for (std::uint32_t i = 0; i < count; ++i) {
            CabbirdUnityEntityV1 entity{sizeof(entity)};
            if (!Succeeded(c.entities->entity_at(c.entities->user, i, &entity)) ||
                !(entity.flags & CABBIRD_UNITY_ENTITY_V1_VALID) ||
                (entity.flags & (CABBIRD_UNITY_ENTITY_V1_LOCAL_PLAYER | CABBIRD_UNITY_ENTITY_V1_STALE)) ||
                entity.entity_id == player.entity_id || !ValidVector(entity.bounds_center)) continue;
            auto category = entity.kind < kBaseCategories ? static_cast<CategoryId>(entity.kind) : CategoryId::other;
            std::string name;
            if (entity.label && entity.label_size <= 512) name.assign(entity.label, entity.label_size);
            const auto dx = entity.bounds_center[0] - frame.origin[0];
            const auto dz = entity.bounds_center[2] - frame.origin[2];
            if (category == CategoryId::monster && dx*dx + dz*dz <= 300.0 * 300.0) {
                const bool data_available = entity.struct_size >= sizeof(entity) && entity.entity_data && entity.entity_id;
                if (c.runtime && data_available) {
                    c.live_species[entity.entity_id].seen = now;
                    live_queries.push_back({entity.entity_id, entity.entity_data, frame.targets.size()});
                }
                if (watchlist && watchlist->Matches(0, name)) category = CategoryId::tracked;
            }
            liveIds.push_back(entity.entity_id);
            frame.targets.push_back({category, 0, 0, entity.bounds_center[0], entity.bounds_center[1],
                entity.bounds_center[2], std::move(name)});
        }
        std::erase_if(c.live_species, [&](const auto& item) { return item.second.seen != now; });
        if (!live_queries.empty()) {
            LiveWork work{c, live_queries, now};
            c.runtime->with_runtime_v2(c.runtime->user, ReadLiveSpecies, &work);
            for (const auto& query : live_queries) {
                const auto live = c.live_species.at(query.id).details;
                if (!live.species) continue;
                auto& target = frame.targets[query.index];
                target.member = live.species;
                target.species = live.species;
                target.trait = live.trait;
                ++species_counts[live.species];
                if (live.trait) target.category = CategoryId::special;
                else if (watchlist && watchlist->Matches(live.species, target.name)) target.category = CategoryId::tracked;
            }
        }
        // Keep live observations first when a dense resource layer exceeds the recording limit.
        const auto& catalog = c.world.catalog;
        frame.targets.reserve(frame.targets.size() + catalog.points.size() + catalog.materials.size());
        frame.targets.insert(frame.targets.end(), catalog.points.begin(), catalog.points.end());
        frame.targets.insert(frame.targets.end(), catalog.materials.begin(), catalog.materials.end());
        c.snapshot.store(MakeSnapshot(frame, now, std::move(species_counts), nullptr, liveIds));
        if (recording && now >= c.next_frame) {
            if (c.record_origin == Clock::time_point{}) c.record_origin = now;
            frame.ms = static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - c.record_origin).count());
            c.recording.Add(std::move(frame));
            c.next_frame = now + std::chrono::seconds(2);
            if (c.recording.frames.size() == radar::Recording::kFrameLimit) FinishRecording(c);
        }
    } catch (...) {
        c.snapshot.store(nullptr);
    }
}

void UpdateMapQuery(Context& c) {
    std::string_view query = c.settings.search;
    constexpr std::string_view space = "\xe3\x80\x80"; // U+3000
    constexpr std::string_view ascii = " \t\r\n";
    while (!query.empty()) {
        if (query.starts_with(space)) query.remove_prefix(space.size());
        else if (ascii.find(query.front()) != ascii.npos) query.remove_prefix(1);
        else if (query.ends_with(space)) query.remove_suffix(space.size());
        else if (ascii.find(query.back()) != ascii.npos) query.remove_suffix(1);
        else break;
    }
    if (c.map_query == query) return;
    c.map_query = query;
    c.matching_species.clear();
    if (query.empty() || !c.bundled_species) return;
    // Apply the picker's bilingual and kana matching once per edit, never
    // once per map marker. Leave an open picker's selection and results alone.
    radar::SpeciesPicker matches;
    matches.Filter(c.bundled_species, query, -1, false, {}, [](const auto&) { return false; });
    for (const auto* item : matches.results) c.matching_species.insert(item->id);
}

bool Match(const Context& c, const CabbirdUiServiceV1& ui, const Target& target) {
    if (!c.settings.categories[target.category]) return false;
    if (!c.settings.interests && Interest(target.category)) return false;
    const auto& search = c.map_query;
    if (!search.empty() && target.species && (c.matching_species.contains(target.species) ||
        (!radar::Aliases(target.species) && std::to_string(target.species).find(search) != search.npos))) return true;
    return search.empty() || (!target.name.empty() &&
        (ui.filter_match ? ui.filter_match(ui.user, StringView(search), StringView(target.name)) != 0
                         : target.name.find(search) != std::string::npos));
}

std::string TraitLabel(const cabbird::sdk::Localizer& text, std::uint32_t trait) {
    switch (trait) {
        case 1: return text.Text("rarity.color", "Color");
        case 2: return text.Text("rarity.flash", "Flash");
        case 3: return text.Text("rarity.flash_color", "Flash color");
        case 4: return text.Text("rarity.star", "Star");
        case 5: return text.Text("rarity.star_flash", "Star flash");
        default: return {};
    }
}

void RefreshFilter(Context& c, const CabbirdUiServiceV1& ui, std::shared_ptr<const Snapshot> snapshot,
                   bool filter_changed = false) {
    if (!filter_changed && c.filtered_source == snapshot) return;
    c.filtered_targets.clear();
    c.full_targets.clear();
    c.closest.fill(nullptr);
    c.highlighted = nullptr;
    c.filtered_source = std::move(snapshot);
    if (!c.filtered_source) return;
    UpdateMapQuery(c);
    const bool replay = c.replay.load() != nullptr;
    for (const auto& target : c.filtered_source->targets) {
        if (!Match(c, ui, target)) continue;
        c.full_targets.push_back(&target);
        const float category = c.settings.category_m[target.category];
        const double limit = category > 0 ? category : c.settings.radius_m;
        if (replay || target.unplaced || target.x * target.x + target.z * target.z <= limit * limit)
            c.filtered_targets.push_back(&target);
        if (c.selected == target.key && !target.unplaced) c.highlighted = &target;
    }
    if (!c.highlighted) c.selected.reset();
    // A crowded resource layer must not consume every minimap slot. Keep
    // the list in distance order and pick one representative per category
    // in the horizontal plane, only when the snapshot or filters change.
    if (!replay && c.filtered_targets.size() >= kMarkers) {
        const auto radius2 = [](const Target& t) { return t.x * t.x + t.z * t.z; };
        for (auto* mark : c.filtered_targets) {
            if (mark->unplaced) continue;
            auto& nearest = c.closest[mark->category];
            if (!nearest || radius2(*mark) < radius2(*nearest)) nearest = mark;
        }
    }
}

float BigMapScale(Context& c, const radar::GameMap& map, Clock::time_point now) {
    const float dpi = std::clamp(map.height / 1080.f, .85f, 2.f);
    const float zoom = std::hypot(map.east.x, map.east.y) / dpi;
    const float target = (c.settings.icon_percent / 100.f) * dpi * std::clamp(1.25f + .48f * std::sqrt(zoom), 1.45f, 2.7f);
    const float seconds = std::chrono::duration<float>(now - c.last_scale).count();
    c.last_scale = now;
    if (c.icon_scale == 0 || seconds > .35f) c.icon_scale = target;
    else c.icon_scale += (target - c.icon_scale) * (1.f - std::exp(-seconds * 16.f));
    return c.icon_scale;
}

// Draw on the game's existing map. Leave the player, compass, mask and map
// background entirely to the game. A rim arrow uses the target bearing at the current zoom.
void DrawMapMarks(Context& c, const CabbirdUiServiceV1& ui, const radar::GameMap& map, float width, float height) {
    const float sx = width / map.width, sy = height / map.height;
    const float scale = map.large ? BigMapScale(c, map, Clock::now()) : std::clamp(map.radius / 100.f, .8f, 2.f);
    const float unit = std::min(sx, sy) * scale;
    const float textSize = map.large ? 15.f * std::clamp(height / 1080.f, .8f, 2.f) : 12.f * unit;
    const float inset = (map.large ? 8 : 9) * scale;
    std::size_t rimCount{};
    std::uint64_t drawnKinds{};
    std::array<unsigned, kCategories.size()> visible{};
    CabbirdInputSnapshotV1 mouse{sizeof(mouse)};
    const bool inspect = map.large && c.input && c.input->snapshot &&
        Succeeded(c.input->snapshot(c.input->user, &mouse));
    const Target* hovered{};
    float hitDistance = 49*unit*unit, hoverX{}, hoverY{};
    using cabbird::plugins::world_hud::Rect;
    std::array<Rect, 48> captions{};
    std::size_t captionCount{};
    const auto paint = [&](const Target& target, bool pinned) {
        const auto p = map.Project(target.world_x, target.world_z, inset);
        if (p.edge && (map.large || (!pinned && !c.settings.rim))) return false;
        float x = (map.center.x + p.x) * sx, y = (map.center.y + p.y) * sy;
        if (map.large && !(x >= inset && x < width-inset && y >= inset && y < height-inset)) return false;
        const auto color = kCategories[target.category].color;
        const auto stroke = [&](float a, float b, float d, float e) {
            ui.overlay_line(ui.user, x+a*unit, y+b*unit, x+d*unit, y+e*unit, 0xe61b110b, 3.1f*unit);
            ui.overlay_line(ui.user, x+a*unit, y+b*unit, x+d*unit, y+e*unit, color, 1.6f*unit);
        };
        if (p.edge) {
            ++rimCount;
            const float dx = p.x / (map.radius - inset), dy = p.y / (map.radius - inset);
            stroke(3*dx,3*dy,-3*dx+3*dy,-3*dy-3*dx);
            stroke(3*dx,3*dy,-3*dx-3*dy,-3*dy+3*dx);
            return true;
        }
        if (!map.large && !pinned && std::hypot(p.x,p.y) < 7*scale) return false;
        ++visible[target.category];
        if (inspect) {
            const float dx = mouse.mouse_x-x, dy = mouse.mouse_y-y;
            const float distance = dx*dx+dy*dy;
            if (distance <= hitDistance) {
                hitDistance = distance;
                hovered = &target;
                hoverX = x;
                hoverY = y;
            }
        }
        switch (static_cast<CategoryId>(target.category)) {
        case CategoryId::special:
            stroke(0,-5,0,5); stroke(-5,0,5,0); stroke(-3,-3,3,3); stroke(-3,3,3,-3);
            break;
        case CategoryId::egg:
            stroke(-3,0,0,-5); stroke(0,-5,3,0); stroke(3,0,2,4); stroke(2,4,-2,4); stroke(-2,4,-3,0);
            break;
        case CategoryId::daily: case CategoryId::chest:
            stroke(-4,-3,4,-3); stroke(-4,3,4,3); stroke(-4,-3,-4,3); stroke(4,-3,4,3); stroke(-4,0,4,0);
            break;
        case CategoryId::book:
            stroke(-5,-4,0,-2); stroke(0,-2,5,-4); stroke(-5,-4,-5,2); stroke(5,-4,5,2);
            stroke(-5,2,0,4); stroke(0,4,5,2); stroke(0,-2,0,4);
            break;
        case CategoryId::astraxiom:
            stroke(0,-5,2,-1); stroke(2,-1,5,0); stroke(5,0,1,2); stroke(1,2,0,5);
            stroke(0,5,-1,2); stroke(-1,2,-5,0); stroke(-5,0,-2,-1); stroke(-2,-1,0,-5);
            break;
        case CategoryId::repair:
            stroke(-4,-4,4,4); stroke(-4,4,4,-4); stroke(2,-5,5,-2);
            break;
        case CategoryId::photo:
            stroke(-5,-2,5,-2); stroke(-5,4,5,4); stroke(-5,-2,-5,4); stroke(5,-2,5,4); stroke(-2,-4,1,-4);
            ui.overlay_circle(ui.user,x,y+unit,1.55f*unit,color,1.1f*unit);
            break;
        case CategoryId::wood:
            stroke(0,-5,-4,2); stroke(0,-5,4,2); stroke(-4,2,4,2); stroke(0,2,0,5);
            break;
        case CategoryId::food: case CategoryId::fibre: case CategoryId::herb: case CategoryId::berry:
        case CategoryId::flower: case CategoryId::otherMaterial: case CategoryId::gather:
            stroke(-4,5,2,-1); stroke(-2,3,-3,-2); stroke(-3,-2,4,-5); stroke(4,-5,3,2); stroke(3,2,-2,3);
            break;
        case CategoryId::ore: case CategoryId::stone: case CategoryId::gem:
            stroke(-4,-1,-2,-4); stroke(-2,-4,2,-4); stroke(2,-4,4,-1);
            stroke(-4,-1,4,-1); stroke(-4,-1,0,5); stroke(4,-1,0,5);
            break;
        case CategoryId::transfer: case CategoryId::subTransfer: case CategoryId::crossing: case CategoryId::rebornDoor:
            stroke(0,-5,4,0); stroke(4,0,0,4); stroke(0,4,-4,0); stroke(-4,0,0,-5); stroke(-4,5,4,5);
            break;
        case CategoryId::boss: case CategoryId::monsterBoss: case CategoryId::dungeonBoss: case CategoryId::elite:
            stroke(-5,-4,-4,3); stroke(-4,3,4,3); stroke(4,3,5,-4); stroke(-5,-4,-2,0);
            stroke(-2,0,0,-4); stroke(0,-4,2,0); stroke(2,0,5,-4);
            break;
        case CategoryId::habitat: case CategoryId::mythical: case CategoryId::swarm:
            ui.overlay_circle(ui.user,x,y+2*unit,2.8f*unit,0xe61b110b,3*unit);
            ui.overlay_circle(ui.user,x,y+2*unit,2.8f*unit,color,1.35f*unit);
            stroke(-4,-2,-4,-1); stroke(0,-5,0,-4); stroke(4,-2,4,-1);
            break;
        case CategoryId::task: case CategoryId::taskNpc: case CategoryId::entrust:
            stroke(0,-5,0,1); stroke(0,4,0,4.5f);
            break;
        case CategoryId::dungeon: case CategoryId::dynamicDungeon: case CategoryId::building:
            stroke(-4,4,-4,-2); stroke(-4,-2,0,-5); stroke(0,-5,4,-2); stroke(4,-2,4,4); stroke(-4,4,4,4);
            break;
        case CategoryId::duel: case CategoryId::duelGroup: case CategoryId::arena:
        case CategoryId::ownPin: case CategoryId::journey: case CategoryId::challenge:
            stroke(-3,5,-3,-5); stroke(-3,-5,5,-2); stroke(5,-2,-3,1);
            break;
        case CategoryId::puzzle: case CategoryId::wumi:
            stroke(-3,-3,0,-5); stroke(0,-5,3,-3); stroke(3,-3,3,-1); stroke(3,-1,0,1); stroke(0,3,0,4);
            break;
        case CategoryId::tracked:
            stroke(0,-5,4,0); stroke(4,0,0,5); stroke(0,5,-4,0); stroke(-4,0,0,-5);
            break;
        default:
            ui.overlay_circle(ui.user,x,y,3.4f*unit,0xe61b110b,3.6f*unit);
            ui.overlay_circle(ui.user,x,y,3.4f*unit,color,target.estimated?1.2f*unit:2.6f*unit);
            break;
        }
        if (pinned) {
            const float pulse = ChartSurface::Phase(1.6);
            ui.overlay_circle(ui.user,x,y,(6.f + 2*pulse)*unit,0xffffffffu,1.5f*unit);
        }
        if ((!p.edge || pinned) && (c.settings.labels || (pinned && map.large)) &&
            !target.name.empty() && (pinned || captionCount < (map.large ? captions.size() : 8))) {
            const auto name = StringView(target.name);
            float w{}, h{};
            ui.overlay_measure_text(ui.user, name, textSize, &w, &h);
            const float dx = p.x > 0 ? -w-6*unit : 6*unit;
            const float cx = map.center.x*sx, cy = map.center.y*sy;
            const float maxX = std::max(std::abs(x+dx-cx),std::abs(x+dx+w-cx));
            const float maxY = std::abs(y-cy)+h*.5f;
            const bool fits = map.large ? maxX < map.half.x*sx && maxY < map.half.y*sy :
                std::hypot(maxX,maxY) < map.radius*std::min(sx,sy) &&
                (std::abs(y-cy) > h || x+dx > cx+8*unit || x+dx+w < cx-8*unit);
            const Rect label{x+dx-2,y-h*.5f-1,w+4,h+2};
            if (fits && (pinned || std::none_of(captions.begin(), captions.begin()+captionCount,
                        [&](const Rect& box) { return Overlap(box, label); }))) {
                if (!pinned) captions[captionCount++] = label;
                ui.overlay_text(ui.user,x+dx+1,y-h*.5f+1,name,0xff140f09u,textSize);
                ui.overlay_text(ui.user,x+dx,y-h*.5f,name,color,textSize);
            }
        }
        return true;
    };
    std::size_t drawn{};
    const auto& targets = map.large && c.settings.all_distances ? c.full_targets : c.filtered_targets;
    // A pin is transient. On reload, map change or collection, keep normal filters
    // visible until the next pin instead of leaving the map entirely empty.
    const bool onlyPinned = map.large && c.settings.only_pin && c.highlighted;
    const auto draw = [&](const Target* mark, bool pinned) {
        if (paint(*mark, pinned)) {
            ++drawn;
            drawnKinds |= std::uint64_t{1} << mark->category;
        }
    };
    if (!onlyPinned) {
        const bool dense = !map.large && targets.size() >= kMarkers;
        const auto budget = kMarkers - (c.highlighted ? 1u : 0u);
        if (dense) {
            static_assert(kCategories.size() < kMarkers);
            for (auto* mark : c.closest)
                if (mark && mark != c.highlighted) draw(mark, false);
        }
        for (const auto* t : targets) {
            if (t == c.highlighted || t->unplaced || (dense && t == c.closest[t->category])) continue;
            draw(t, false);
            if (dense && drawn >= budget) break;
        }
    }
    if (c.highlighted) draw(c.highlighted, true);
    if (hovered) {
        const auto& cat = kCategories[hovered->category];
        const auto heading = [&](const Target& mark) {
            const auto& kind = kCategories[mark.category];
            auto label = c.text.Text(kind.key, kind.name);
            auto name = mark.name;
            if (mark.species)
                if (const auto* aliases = radar::Aliases(mark.species))
                    name = c.text.Locale().starts_with("ja") ? aliases->japanese : aliases->chinese;
            if (auto trait = TraitLabel(c.text, mark.trait); !trait.empty())
                label = Format(c.text, "list.special", "{0} · {1}", {label, trait});
            return name.empty() || name == label ? label :
                Format(c.text, "list.special", "{0} · {1}", {label, name});
        };
        const auto distance = hovered->estimated ?
            Format(c.text, "list.approximate", "Approx. {0} m", {Number(hovered->distance, 1)}) :
            Format(c.text, "list.distance", "{0} m", {Number(hovered->distance, 1)});
        auto details = Format(c.text, "map.detail", "{0}    {1}", {heading(*hovered), distance});
        if (!onlyPinned) {
            unsigned extra{};
            for (auto* t : targets) {
                if (t == hovered || t->unplaced || t->world_x != hovered->world_x || t->world_z != hovered->world_z) continue;
                if (++extra <= 4) details += "\n" + heading(*t);
            }
            if (extra > 4) details += "\n" + Format(c.text, "map.more", "{0} more here", {std::to_string(extra - 4)});
        }
        float w{},h{};
        ui.overlay_measure_text(ui.user,StringView(details),textSize,&w,&h);
        const float left = std::clamp(hoverX - w*.5f, 12.f, std::max(12.f,width-w-12));
        const float top = std::clamp(hoverY-h-10*unit > 6 ? hoverY-h-10*unit : hoverY+10*unit,
                                     6.f, std::max(6.f, height-h-6));
        ui.overlay_circle(ui.user,hoverX,hoverY,7*unit,0xfffbfcff,2);
        ui.overlay_rect_filled(ui.user,left-9,top-5,w+18,h+10,0xf2291b10u,5);
        ui.overlay_text(ui.user,left,top,StringView(details),cat.color,textSize);
    }
    // Layers arrive asynchronously. Log each newly drawn category once,
    // without logging coordinates or writing a line for every pan/zoom.
    auto& reported = c.reported_marks[map.large];
    if ((drawnKinds & ~reported) && c.core && c.core->log) {
        char line[160];
        std::snprintf(line, sizeof(line), "Radar: %s visible=%zu rim=%zu candidates=%zu default_m=%.0f",
            map.large ? "big map" : "game minimap", drawn-rimCount, rimCount, targets.size(), c.settings.radius_m);
        std::string report(line);
        for (std::size_t i = 0; i < visible.size(); ++i) {
            if (visible[i]) report += " " + std::string(kCategories[i].key) + "=" + std::to_string(visible[i]);
        }
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(report));
        reported |= drawnKinds;
    }
}

void DrawMinimap(Context& c, const CabbirdUiServiceV1& ui) {
    if (!c.filtered_source || !c.filtered_source->origin_known) return;
    float width{}, height{};
    ui.overlay_viewport_size(ui.user, &width, &height);
    if (width < 240 || height < 240) return;
    if (!c.replay.load()) {
        const auto map = c.map.load();
        if (map && (map->large ? c.settings.big_map : c.settings.follow_map) &&
            map->scene == c.filtered_source->scene && Clock::now() - map->sampled < kExpiry)
            DrawMapMarks(c, ui, *map, width, height);
        return;
    }
    const float radius = std::clamp(std::min(width, height) * 0.115f, 82.0f, 145.0f);
    const float x = width - radius - 24, y = 24 + radius;
    ui.overlay_rect_filled(ui.user, x - radius, y - radius, radius * 2, radius * 2, 0xde29190fu, radius);
    ui.overlay_line(ui.user, x-radius+6, y, x+radius-6, y, 0x25ffffff, 1);
    ui.overlay_line(ui.user, x, y-radius+6, x, y+radius-6, 0x25ffffff, 1);
    ui.overlay_circle(ui.user, x, y, radius, 0xc6c6e954, 1.0f);
    ui.overlay_circle(ui.user, x, y, radius / 2, 0x688abd99, 1.0f);
    ui.overlay_line(ui.user, x, y - radius + 3, x, y - radius + 13, 0xffc6e954, 3.0f);
    for (const auto& [dx,dy] : {std::pair{1.f,0.f},std::pair{0.f,1.f},std::pair{-1.f,0.f},
            std::pair{.7071f,.7071f},std::pair{-.7071f,.7071f},std::pair{-.7071f,-.7071f},std::pair{.7071f,-.7071f}})
        ui.overlay_line(ui.user,x+dx*(radius-3),y+dy*(radius-3),x+dx*(radius-9),y+dy*(radius-9),0xafefd2ad,1.5f);
    if (ui.overlay_ring_sector) {
        const float a=ChartSurface::Phase(5.0)*6.283185307f;
        for (int n=0;n<6;++n)
            ui.overlay_ring_sector(ui.user,x,y,8,radius-8,a-.08f*(n+1),a-.08f*n,
                0x00c6e954u|(static_cast<unsigned>(6-n)<<26));
        ui.overlay_line(ui.user,x+8*std::cos(a),y+8*std::sin(a),
            x+(radius-8)*std::cos(a),y+(radius-8)*std::sin(a),0x75c6e954,1.f);
    }
    if (c.settings.self) {
        ui.overlay_circle(ui.user, x, y, 7, 0x83cfe67b, 1.f);
        ui.overlay_circle(ui.user, x, y, 3, 0xffcfe67b, 3.0f);
    }
    std::size_t rendered{};
    struct Label { float x, y, w, h; };
    std::array<Label, 16> labels{};
    std::size_t used{};
    for (const auto* item : c.filtered_targets) {
        const auto& target = *item;
        if (target.unplaced) continue;
        const auto p = radar::Project(target.x, target.z, c.settings.range, radius - 8);
        const auto color = kCategories[target.category].color;
        const float tx = x + p.x, ty = y + p.y;
        if (p.edge) {
            const float ux = p.x / (radius - 8), uy = p.y / (radius - 8);
            ui.overlay_line(ui.user, tx, ty, tx - 8 * ux + 4 * uy, ty - 8 * uy - 4 * ux, color, 2);
            ui.overlay_line(ui.user, tx, ty, tx - 8 * ux - 4 * uy, ty - 8 * uy + 4 * ux, color, 2);
        } else {
            ui.overlay_circle(ui.user, tx, ty, target.estimated ? 4.0f : 2.5f, color, target.estimated ? 1.0f : 3.0f);
            if (c.settings.labels && !target.name.empty() && used < labels.size()) {
                const auto text = StringView(target.name);
                float w{}, h{};
                ui.overlay_measure_text(ui.user, text, 14, &w, &h);
                if (w < radius * 2 - 10) for (float side : {1.f, -1.f}) {
                    const float left = side > 0 ? tx + 6 : tx - w - 6;
                    const float top = ty - h / 2;
                    if (left < x-radius+2 || left+w > x+radius-2 || top < y-radius || top+h > y+radius) continue;
                    if (left < x+6 && left+w > x-6 && top < y+6 && top+h > y-6) continue;
                    if (std::any_of(labels.begin(), labels.begin()+used, [&](const Label& r) {
                        return left < r.x+r.w+6 && r.x < left+w+6 && top < r.y+r.h+4 && r.y < top+h+4;
                    })) continue;
                    labels[used++] = {left,top,w,h};
                    ui.overlay_rect_filled(ui.user,left-2,top-1,w+4,h+2,0xdb221c16,3);
                    ui.overlay_text(ui.user, left, top, text, color, 14);
                    break;
                }
            }
        }
        if (++rendered >= kMarkers) break;
    }
    if (c.highlighted) {
        const auto p = radar::Project(c.highlighted->x, c.highlighted->z, c.settings.range, radius - 8);
        ui.overlay_circle(ui.user, x + p.x, y + p.y, 7, 0xffffffff, 2);
    } else if (c.settings.self && c.select_self) {
        ui.overlay_circle(ui.user, x, y, 8, 0xffffffff, 2);
    }
}

struct WindowEnd {
    const Context& context;
    ~WindowEnd() { context.windows->end(context.windows->user, context.window); }
};

void AdvanceReplay(Context& c, const std::shared_ptr<const radar::Recording>& archive, Clock::time_point now) {
    if (c.replay_choice != archive) {
        c.selected.reset();
        c.select_self = false;
        c.replay_choice = archive;
        c.replay_ms = archive->frames.front().ms;
        c.last_replay_ms = UINT32_MAX;
        c.play = false;
    }
    if (c.play) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - c.replay_origin).count();
        const auto duration = archive->frames.back().ms;
        c.replay_ms = static_cast<std::uint32_t>(std::clamp<std::int64_t>(elapsed, 0, duration));
        if (c.replay_ms == duration) c.play = false;
    }
    const auto& frame = archive->At(c.replay_ms);
    if (!c.replay_snapshot || frame.ms != c.last_replay_ms) {
        c.replay_snapshot = MakeSnapshot(frame, now, {}, c.watchlist.load().get());
        c.last_replay_ms = frame.ms;
    }
}

void DrawReplayControls(Context& c, const CabbirdUiServiceV1& ui, std::shared_ptr<const Snapshot>& snapshot) {
    if (!c.scheduler) return;
    const auto state = c.record_state.load();
    const bool recording = state == RecordState::recording;
    const auto archive = c.replay.load();
    if (archive) {
        if (ui.button_enabled(ui.user, StringView(c.text.Text("replay.live", "Return to live radar")), 0, 0, 1)) {
            c.replay.store(nullptr);
            c.replay_choice.reset();
            c.selected.reset();
            c.select_self = false;
            c.replay_snapshot.reset();
            c.play = false;
            snapshot.reset();
            c.page = 0;
            return;
        }
        const auto now = Clock::now();
        const auto duration = archive->frames.back().ms;
        ui.same_line(ui.user, 0, -1);
        const auto label = c.play ? c.text.Text("replay.pause", "Pause") : c.text.Text("replay.play", "Play");
        if (ui.button_enabled(ui.user, StringView(label), 0, 0, duration > 0)) {
            c.play = !c.play;
            if (c.play && c.replay_ms == duration) c.replay_ms = 0;
            c.replay_origin = now - std::chrono::milliseconds(c.replay_ms);
        }
        float seconds = static_cast<float>(c.replay_ms) * 0.001f;
        if (duration > 0 && ui.slider_float(ui.user, StringView(c.text.Text("replay.timeline", "Replay time (s)")),
                &seconds, 0, static_cast<float>(duration) * 0.001f)) {
            c.replay_ms = static_cast<std::uint32_t>(seconds * 1000);
            c.replay_origin = now - std::chrono::milliseconds(c.replay_ms);
        }
        AdvanceReplay(c, archive, now);
        if (archive->incomplete)
            ui.text(ui.user, StringView(c.text.Text("replay.incomplete", "Recording contains gaps")));
        snapshot = c.replay_snapshot;
        return;
    }
    const auto available = state == RecordState::idle && !c.replay_loading.load();
    if (c.storage) {
        const auto label = recording ? c.text.Text("replay.save", "Stop and save recording") :
            c.text.Text("replay.record", "Record radar");
        if (ui.button_enabled(ui.user, StringView(label), 0, 0, recording || (snapshot && available))) {
            c.replay_error.store(0);
            auto expected = state;
            c.record_state.compare_exchange_strong(expected, recording ? RecordState::stop : RecordState::recording);
        }
        ui.same_line(ui.user, 0, -1);
        if (ui.button_enabled(ui.user, StringView(c.text.Text("replay.open", "Open last recording")), 0, 0,
                c.record_state.load() == RecordState::idle && !c.replay_loading.load())) QueueReplay(c);
    }
    ui.input_text(ui.user, StringView(c.text.Text("replay.capture_path", "Path to .capture file")),
        c.capture_path.data(), c.capture_path.size(), 0);
    ui.same_line(ui.user, 0, -1);
    if (ui.button_enabled(ui.user, StringView(c.text.Text("replay.import", "Import capture")), 0, 0,
            c.capture_path[0] && c.record_state.load() == RecordState::idle && !c.replay_loading.load()))
        QueueReplay(c, c.capture_path.data());
    const auto error = c.replay_error.load();
    if (error) ui.text(ui.user, StringView(error == 2 ? c.text.Text("replay.save_error", "Could not save the recording") :
        error == 3 ? c.text.Text("replay.import_error", "Could not open this capture file") :
        c.text.Text("replay.error", "No saved recording could be opened")));
}

const std::set<std::uint32_t>& WatchedSpecies(const Context& c) {
    return c.editing_species ? *c.editing_species : c.species_preferences.ids;
}

void PublishWatchlist(Context& c) {
    const auto& ids = WatchedSpecies(c);
    c.watchlist.store(std::make_shared<const radar::Watchlist>(c.settings.watch, ids));
    c.watch_summary = c.settings.watch;
    const bool japanese = c.text.Locale().starts_with("ja");
    const auto count = ids.size();
    if (count > 5) c.watch_summary.clear();
    else for (const auto id : ids) {
        if (!c.watch_summary.empty()) c.watch_summary += ", ";
        const auto* entry = radar::Aliases(id);
        if (entry) c.watch_summary += japanese ? entry->japanese : entry->chinese;
        else c.watch_summary += std::to_string(id);
    }
    c.last_replay_ms = UINT32_MAX;
}

constexpr std::array<std::pair<const char*, const char*>, 10> kElements{{
    {"element.neutral", "Neutral"}, {"element.fire", "Fire"}, {"element.wind", "Wind"},
    {"element.earth", "Earth"}, {"element.wood", "Wood"}, {"element.ice", "Ice"},
    {"element.water", "Water"}, {"element.lightning", "Lightning"}, {"element.light", "Light"},
    {"element.dark", "Dark"},
}};

std::string Element(const Context& c, int id) {
    if (id < 0 || id >= static_cast<int>(kElements.size())) return c.text.Text("element.all", "All elements");
    const auto [key, text] = kElements[static_cast<std::size_t>(id)];
    return c.text.Text(key, text);
}

void DrawSpecies(Context& c, const CabbirdUiServiceV1& ui, const Snapshot* sample) {
    const bool toggle = ui.button_enabled(ui.user, StringView(c.text.Text("watch.species", "Watch Kibo species")),
        0, 0, ui.begin_menu && ui.end_menu) != 0;
    auto& prefs = c.species_preferences;
    if (c.editing_species) {
        ui.same_line(ui.user, 0, -1);
        const bool apply = toggle || ui.button_enabled(ui.user, StringView(c.text.Text("watch.apply", "Apply")), 0, 0, 1);
        ui.same_line(ui.user, 0, -1);
        const bool cancel = ui.button_enabled(ui.user, StringView(c.text.Text("watch.cancel", "Cancel")), 0, 0, 1) != 0;
        if (apply || cancel) {
            if (apply && *c.editing_species != prefs.ids) {
                prefs.ids = std::move(*c.editing_species);
                if (!c.species_config.Queue(Json(prefs))) Log(c, "Radar: could not save watch species");
            }
            c.editing_species.reset();
            c.load_species.store(false);
            if (!apply) PublishWatchlist(c);
            return;
        }
    } else {
        if (!toggle) return;
        c.editing_species = prefs.ids;
        c.picker.dirty = true;
        c.load_species.store(true);
        c.species_page = 0;
    }
    auto& ids = *c.editing_species;
    auto catalog = c.species_catalog.load();
    if (!catalog || catalog->empty()) catalog = c.bundled_species;
    if (!catalog) return;

    bool changed = ui.input_text(ui.user, StringView(c.text.Text("watch.search", "Chinese or Japanese name / ID")),
        c.species_search.data(), c.species_search.size(), 0) != 0;
    if (changed) prefs.search = c.species_search.data();
    const auto element_label = Element(c, prefs.element) + "###radar-kibo-element";
    if (ui.begin_menu(ui.user, StringView(element_label), 1)) {
        for (int id = -1; id < static_cast<int>(kElements.size()); ++id) {
            if (ui.button_enabled(ui.user, StringView(Element(c, id)), 0, 0, id != prefs.element)) {
                prefs.element = id;
                changed = true;
            }
        }
        ui.end_menu(ui.user);
    }
    changed |= ui.checkbox(ui.user, StringView(c.text.Text("watch.selected", "Watched species only")), &prefs.selected_only) != 0;
    if (changed) c.species_page = 0;
    if (changed || c.picker.dirty || c.picker.catalog != catalog) {
        c.picker.Filter(catalog, prefs.search, prefs.element, prefs.selected_only != 0, ids, [&](const auto& name) {
            return ui.filter_match && ui.filter_match(ui.user, StringView(prefs.search), StringView(name));
        });
    }
    const auto& filtered = c.picker.results;
    constexpr std::size_t rows_per_page = 12;
    const auto pages = std::max<std::size_t>(1, (filtered.size() + rows_per_page - 1) / rows_per_page);
    c.species_page = std::min(c.species_page, pages - 1);
    if (pages > 1) {
        const auto previous = c.text.Text("list.previous", "Previous") + "##radar-species";
        const auto next = c.text.Text("list.next", "Next") + "##radar-species";
        if (ui.button_enabled(ui.user, StringView(previous), 0, 0, c.species_page > 0)) --c.species_page;
        ui.same_line(ui.user, 0, -1);
        if (ui.button_enabled(ui.user, StringView(next), 0, 0, c.species_page + 1 < pages)) ++c.species_page;
    }
    ui.text(ui.user, StringView(Format(c.text, "watch.count", "{0} watched / Page {1} of {2}",
        {std::to_string(ids.size()), std::to_string(c.species_page + 1), std::to_string(pages)})));
    const auto end = std::min(filtered.size(), (c.species_page + 1) * rows_per_page);
    bool selection_changed = false;
    if (ui.button_enabled(ui.user, StringView(c.text.Text("watch.add", "Watch filtered")), 0, 0, !filtered.empty()))
        for (const auto* row : filtered) selection_changed |= ids.insert(row->id).second;
    ui.same_line(ui.user, 0, -1);
    if (ui.button_enabled(ui.user, StringView(c.text.Text("watch.remove", "Unwatch filtered")), 0, 0,
                          !ids.empty() && !filtered.empty()))
        for (const auto* row : filtered) selection_changed |= ids.erase(row->id) != 0;
    if (!filtered.empty() && ui.begin_table(ui.user, StringView("radar-kibo-picker"), 3, 0, 0, 0)) {
        ui.table_next_row(ui.user);
        const auto cell = [&](std::string_view text) {
            ui.table_next_column(ui.user);
            ui.text(ui.user, StringView(text));
        };
        cell(c.text.Text("watch.name", "Kibo"));
        cell(c.text.Text("watch.element", "Element"));
        cell(c.text.Text("watch.detected", "Within 300 m"));
        for (auto index = c.species_page * rows_per_page; index < end; ++index) {
            const auto& row = *filtered[index];
            std::int32_t watched = ids.contains(row.id);
            ui.table_next_row(ui.user);
            ui.table_next_column(ui.user);
            const auto label = row.name + "###radar-species-" + std::to_string(row.id);
            if (ui.checkbox(ui.user, StringView(label), &watched)) {
                if (watched) ids.insert(row.id);
                else ids.erase(row.id);
                selection_changed = true;
            }
            std::string elements;
            for (const auto id : row.elements) {
                if (id < 0 || id >= static_cast<int>(kElements.size())) continue;
                if (!elements.empty()) elements += " / ";
                elements += Element(c, id);
            }
            cell(elements.empty() ? "-" : elements);
            if (sample) {
                const auto count = sample->species_counts.find(row.id);
                cell(std::to_string(count == sample->species_counts.end() ? 0 : count->second));
            } else cell("-");
        }
        ui.end_table(ui.user);
    }
    if (selection_changed) {
        PublishWatchlist(c);
        c.picker.dirty = true;
    }
    if (changed && !c.species_config.Queue(Json(prefs)))
        Log(c, "Radar: could not save watch species");
}

std::string Coordinate(double value) {
    auto text = Number(value, 3);
    while (text.back() == '0') text.pop_back();
    if (text.back() == '.') text.pop_back();
    return text;
}

bool DrawSettingsAndList(Context& c, const CabbirdUiServiceV1& ui, std::shared_ptr<const Snapshot>& snapshot) {
    CabbirdWindowStateV1 state{sizeof(state)};
    if (!Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return false;
    std::int32_t visible{};
    if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return false;
    const WindowEnd end{c};
    if (!visible) return false;

    auto& s = c.settings;
    if (WatchedSpecies(c).size() > 5) {
        ui.text(ui.user, StringView(Format(c.text, "watch.total", "Tracking {0} species",
            {std::to_string(WatchedSpecies(c).size())})));
    } else if (!c.watch_summary.empty()) {
        const auto summary = Format(c.text, "watch.summary", "Tracking {0}", {c.watch_summary});
        (ui.text_wrapped ? ui.text_wrapped : ui.text)(ui.user, StringView(summary));
    }
    if (ui.button_enabled(ui.user, StringView(c.text.Text("settings.filters", "Filters")), 0, 0, 1))
        c.show_filters = !c.show_filters;
    if (c.scheduler && !c.replay.load()) {
        ui.same_line(ui.user, 0, -1);
        if (ui.button_enabled(ui.user, StringView(c.text.Text("settings.replay", "Recordings")), 0, 0, 1))
            c.show_replay = !c.show_replay;
    }
    ui.same_line(ui.user, 0, -1);
    DrawSpecies(c, ui, snapshot && snapshot->origin_known ? snapshot.get() : nullptr);
    if (c.show_replay || c.replay.load() || c.record_state.load() != RecordState::idle || c.replay_error.load())
        DrawReplayControls(c, ui, snapshot);
    bool changed = false, filter_changed = false;
    if (c.replay.load()) {
        changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.minimap", "Show replay minimap")), &s.minimap) != 0;
        changed |= ui.slider_float(ui.user, StringView(c.text.Text("settings.range", "Replay radius (m)")),
            &s.range, kMinRange, kMaxRange) != 0;
    } else {
        changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.follow_map", "Show on game minimap")), &s.follow_map) != 0;
        ui.same_line(ui.user, 0, -1);
        changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.rim", "Far targets on rim")), &s.rim) != 0;
        filter_changed |= ui.slider_float(ui.user, StringView(c.text.Text("settings.radius", "Default range (m)")),
            &s.radius_m, 10, kMaxDistance) != 0;
        changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.big", "World map")), &s.big_map) != 0;
        if (s.big_map) {
            ui.same_line(ui.user, 0, -1);
            changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.all", "All distances")), &s.all_distances) != 0;
            ui.same_line(ui.user, 0, -1);
            changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.solo", "Pinned target only")), &s.only_pin) != 0;
            changed |= ui.slider_float(ui.user, StringView(c.text.Text("settings.icon_percent", "World map icon size (%)")),
                &s.icon_percent, 70, 200) != 0;
        }
    }
    changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.labels", "Show names on minimap")), &s.labels) != 0;
    ui.same_line(ui.user, 0, -1);
    filter_changed |= ui.checkbox(ui.user, StringView(c.text.Text("category.interests", "Points of interest")), &s.interests) != 0;
    if (c.show_filters) {
        filter_changed |= ui.input_text(ui.user, StringView(c.text.Text("settings.search", "Filter by game name")),
            c.search.data(), c.search.size(), 0) != 0;
        if (filter_changed) s.search = c.search.data();
        if (ui.input_text(ui.user, StringView(c.text.Text("settings.watch", "Watch exact names, separated by commas")),
                c.watch.data(), c.watch.size(), 0)) {
            s.watch = c.watch.data();
            PublishWatchlist(c);
            changed = true;
        }
    }
    constexpr std::array<std::pair<const char*, const char*>,4> categoryPages{{
        {"group.basic", "Exploration"}, {"group.map", "Places"},
        {"group.creatures", "Kibos & bosses"}, {"group.items", "Resources"},
    }};
    for (std::size_t i = 0; i < categoryPages.size(); ++i) {
        if (i) ui.same_line(ui.user, 0, -1);
        const auto label = c.text.Text(categoryPages[i].first, categoryPages[i].second);
        if (ui.button_selected ? ui.button_selected(ui.user, StringView(label), 0, 0, i == c.category_page, 1)
                               : ui.button_enabled(ui.user, StringView(label), 0, 0, i != c.category_page))
            c.category_page = i;
    }
    if (ui.begin_table(ui.user, StringView("radar-categories"), 2, 0, 0, 0)) {
        ui.table_next_row(ui.user);
        ui.table_next_column(ui.user);
        ui.text(ui.user, StringView(c.text.Text("settings.category", "Category / known")));
        ui.table_next_column(ui.user);
        ui.text(ui.user, StringView(c.text.Text("settings.override", "Range (m), 0 = default")));
        constexpr std::array order{CategoryId::special, CategoryId::tracked, CategoryId::egg, CategoryId::daily,
            CategoryId::book, CategoryId::chest, CategoryId::astraxiom, CategoryId::puzzle, CategoryId::repair,
            CategoryId::wumi, CategoryId::challenge, CategoryId::player, CategoryId::monster, CategoryId::npc,
            CategoryId::world, CategoryId::other,
            CategoryId::transfer, CategoryId::subTransfer, CategoryId::rebornDoor, CategoryId::crossing,
            CategoryId::areaLevel, CategoryId::buff, CategoryId::building, CategoryId::elite,
            CategoryId::boss, CategoryId::monsterBoss, CategoryId::mythical, CategoryId::swarm,
            CategoryId::habitat, CategoryId::duelGroup, CategoryId::duel, CategoryId::arena,
            CategoryId::dungeon, CategoryId::dynamicDungeon, CategoryId::dungeonBoss, CategoryId::task,
            CategoryId::taskNpc, CategoryId::entrust, CategoryId::journey, CategoryId::photo,
            CategoryId::fishing, CategoryId::wood, CategoryId::ore, CategoryId::stone,
            CategoryId::gem, CategoryId::fibre, CategoryId::berry, CategoryId::herb,
            CategoryId::flower, CategoryId::food, CategoryId::otherMaterial, CategoryId::gather,
            CategoryId::ownPin};
        static_assert(order.size() == kCategories.size());
        for (auto kind : order) {
            const unsigned page = kind < CategoryId::transfer ? 0 :
                kind >= CategoryId::elite && kind <= CategoryId::arena ? 2 :
                kind >= CategoryId::fishing && kind <= CategoryId::gather ? 3 : 1;
            if (page != c.category_page) continue;
            const auto slot = static_cast<std::size_t>(kind);
            const auto& cat = kCategories[slot];
            ui.table_next_row(ui.user);
            ui.table_next_column(ui.user);
            auto label = c.text.Text(cat.key, cat.name);
            if (snapshot) label = Format(c.text, "settings.known", "{0}  ({1})", {label, std::to_string(snapshot->totals[slot])});
            label += "###radar-category-" + std::to_string(slot);
            filter_changed |= ui.checkbox(ui.user, StringView(label), &s.categories[slot]) != 0;
            ui.table_next_column(ui.user);
            const auto id = "##radar-distance-" + std::to_string(slot);
            filter_changed |= ui.slider_float(ui.user, StringView(id), &s.category_m[slot], 0, kMaxDistance) != 0;
        }
        ui.end_table(ui.user);
    }
    if (ui.button_enabled(ui.user, StringView(c.text.Text("settings.inherit", "Reset category ranges")), 0, 0, 1)) {
        s.category_m.fill(0);
        filter_changed = true;
    }
    ui.same_line(ui.user, 0, -1);
    if (ui.button_enabled(ui.user, StringView(c.text.Text("settings.pick", "Select target")), 0, 0, 1))
        c.show_list = !c.show_list;
    if (c.show_list || c.replay.load()) {
        ui.same_line(ui.user, 0, -1);
        changed |= ui.checkbox(ui.user, StringView(c.text.Text("list.self", "You")), &s.self) != 0;
    }
    if (filter_changed) { c.catalog_mask.store(CatalogMask(s)); c.page = 0; c.reported_marks = {}; }
    RefreshFilter(c, ui, snapshot, filter_changed);
    if ((changed || filter_changed) && !c.config.Queue(Json(s))) Log(c, "Radar: could not queue settings save");
    if (!snapshot || !c.show_list) return true;

    if (const auto* t=c.highlighted) {
        const auto label=Format(c.text,"chart.target","{0}    {1} m    Height {2} m",
            {t->name, Number(t->distance,1),Number(t->world_y-snapshot->origin[1],1)});
        ui.text(ui.user, StringView(label));
    }
    const auto& targets = c.settings.big_map && c.settings.all_distances ? c.full_targets : c.filtered_targets;
    const auto count = targets.size();
    const auto pages = std::max<std::size_t>(1, (count + kPageSize - 1) / kPageSize);
    c.page = std::min(c.page, pages - 1);
    if (pages > 1) {
        if (ui.button_enabled(ui.user, StringView(c.text.Text("list.previous", "Previous")), 0, 0, c.page > 0)) --c.page;
        ui.same_line(ui.user, 0, -1);
        if (ui.button_enabled(ui.user, StringView(c.text.Text("list.next", "Next")), 0, 0, c.page + 1 < pages)) ++c.page;
    }
    ui.text(ui.user, StringView(Format(c.text, "list.count", "{0} targets / Page {1} of {2}",
        {std::to_string(count), std::to_string(c.page + 1), std::to_string(pages)})));
    if (!ui.begin_table(ui.user, StringView("radar-targets"), 5, 0, 0, 0)) return true;
    struct EndTable {
        const CabbirdUiServiceV1& ui;
        ~EndTable() { ui.end_table(ui.user); }
    } table{ui};
    const auto row = [&](std::string_view name, std::string_view x, std::string_view y, std::string_view z,
                         std::string_view distance, const Target* target = nullptr, bool self = false) {
        ui.table_next_row(ui.user);
        ui.table_next_column(ui.user);
        if ((target && !target->unplaced) || self) {
            const bool selected = self ? c.select_self : c.highlighted == target;
            auto label = std::string(name) + "###radar-row-" +
                (self ? "self" : std::to_string(target - snapshot->targets.data()));
            const bool clicked = ui.struct_size >= offsetof(CabbirdUiServiceV1, item_hover_fraction) && ui.button_selected
                ? ui.button_selected(ui.user, StringView(label), 0, 0, selected, 1)
                : ui.button_enabled(ui.user, StringView(label), 0, 0, 1);
            if (clicked) {
                c.select_self = self && !selected;
                c.highlighted = selected ? nullptr : target;
                c.selected = c.highlighted ? std::optional(c.highlighted->key) : std::nullopt;
            }
        } else ui.text(ui.user, StringView(name));
        for (const auto value : {x, y, z, distance}) {
            ui.table_next_column(ui.user);
            ui.text(ui.user, StringView(value));
        }
    };
    row(c.text.Text("list.name", "Target"), "X", "Y", "Z", c.text.Text("list.range", "Distance"));
    if (snapshot->origin_known && s.self)
        row(c.text.Text("list.self", "You"), Coordinate(snapshot->origin[0]), Coordinate(snapshot->origin[1]),
            Coordinate(snapshot->origin[2]), "-", nullptr, true);
    const auto page_end = std::min(count, (c.page + 1) * kPageSize);
    for (auto index = c.page * kPageSize; index < page_end; ++index) {
        const auto& target = *targets[index];
        const auto name = target.name.empty() ? c.text.Text("list.unnamed", "Unnamed") : target.name;
        const auto& category = kCategories[target.category];
        const auto categoryKind = c.text.Text(category.key, category.name);
        const auto trait = TraitLabel(c.text, target.trait);
        const auto kind = trait.empty() ? categoryKind : Format(c.text, "list.special", "{0} · {1}",
            {categoryKind, trait});
        const auto title = name + "\n" + kind;
        if (target.unplaced) {
            row(title, "-", "-", "-", c.text.Text("list.unknown", "Unknown"));
            continue;
        }
        auto distance = !snapshot->origin_known ? "-" : target.estimated ?
            Format(c.text, "list.approximate", "Approx. {0} m", {Number(target.distance, 1)}) :
            Format(c.text, "list.distance", "{0} m", {Number(target.distance, 1)});
        const auto delta = radar::Elevation(target.world_y - snapshot->origin[1]);
        if (snapshot->origin_known && delta)
            distance = delta > 0 ? Format(c.text, "list.higher", "{0} up", {distance}) :
                Format(c.text, "list.lower", "{0} down", {distance});
        row(title, Coordinate(target.world_x), Coordinate(target.world_y), Coordinate(target.world_z), distance, &target);
    }
    return true;
}

bool UiSupported(const CabbirdUiServiceV1* ui) noexcept {
    return ui && ui->text && ui->checkbox && ui->slider_float && ui->input_text && ui->same_line &&
        ui->begin_table && ui->table_next_column && ui->table_next_row && ui->end_table &&
        ui->button_enabled && ui->overlay_viewport_size && ui->overlay_rect_filled &&
        ui->overlay_measure_text && ui->overlay_circle &&
        ui->overlay_line && ui->overlay_text;
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1* ui) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        if (!UiSupported(ui)) return;
        const auto now = Clock::now();
        auto sample = c.snapshot.load();
        if (sample && now - sample->sampled >= kExpiry) sample.reset();
        if (const auto archive = c.replay.load()) {
            AdvanceReplay(c, archive, now);
            sample = c.replay_snapshot;
        }
        const bool visible = DrawSettingsAndList(c, *ui, sample);
        const bool attached = (c.settings.follow_map || c.settings.big_map) && !c.replay.load();
        const bool draw_map = attached || (c.replay.load() && c.settings.minimap);
        c.follow_map.store(attached);
        c.want_labels.store(visible || (draw_map && (c.settings.labels || !c.settings.search.empty() || !c.settings.watch.empty())),
            std::memory_order_relaxed);
        if (visible || draw_map) c.last_draw.store(now, std::memory_order_relaxed);
        if (draw_map && sample) {
            RefreshFilter(c, *ui, std::move(sample));
            DrawMinimap(c, *ui);
        } else if (!visible) {
            RefreshFilter(c, *ui, nullptr);
        }
    } catch (...) {}
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->input = Query<CabbirdInputServiceV1>(host, CABBIRD_INPUT_SERVICE_V1_ID);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        const auto ui = sdk::Host(host).Query<CabbirdUiServiceV1>(CABBIRD_UI_SERVICE_V1_ID);
        if (!ui || ui->struct_size < offsetof(CabbirdUiServiceV1, overlay_glass_ring_sector) ||
            !UiSupported(ui.get()) || !c->windows ||
            !c->windows->register_window || !c->windows->release_window || !c->windows->begin || !c->windows->end ||
            !c->windows->state)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        c->player = Query<CabbirdUnityPlayerServiceV1>(host, CABBIRD_UNITY_PLAYER_SERVICE_V1_ID);
        c->entities = Query<CabbirdUnityEntitiesServiceV1>(host, CABBIRD_UNITY_ENTITIES_SERVICE_V1_ID);
        const auto runtime = sdk::Host(host).Query<CabbirdIl2CppServiceV2>(CABBIRD_IL2CPP_SERVICE_V2_ID, 2);
        if (runtime && runtime->struct_size >= sizeof(*runtime.get()) && runtime->with_runtime_v2) c->runtime = runtime.get();
        c->storage = Query<CabbirdStorageServiceV1>(host, CABBIRD_STORAGE_SERVICE_V1_ID);
        if (c->storage && (!c->storage->read || !c->storage->write_atomic)) c->storage = nullptr;
        c->scheduler = Query<CabbirdSchedulerServiceV1>(host, CABBIRD_SCHEDULER_SERVICE_V1_ID);
        if (c->scheduler && !c->scheduler->schedule) c->scheduler = nullptr;
        if (c->entities && (!c->entities->entity_count || !c->entities->entity_at)) c->entities = nullptr;
        if (c->player && !c->player->snapshot) c->player = nullptr;
        if (!c->player || !c->entities)
            Log(*c, "Radar: player or entity snapshot service unavailable");
        const auto status = c->config.Bind(host, "radar-settings", Schema());
        if (!Succeeded(status)) return status;
        try {
            if (const auto value = c->config.Read()) {
                const auto saved = ReadSettings(*value);
                if (Toggle(saved.minimap) && Toggle(saved.follow_map) && Toggle(saved.labels) && Toggle(saved.self) && Toggle(saved.interests) &&
                    Range(saved.range, kMinRange, kMaxRange) && Toggle(saved.rim) &&
                    Toggle(saved.big_map) && Toggle(saved.all_distances) && Toggle(saved.only_pin) &&
                    Range(saved.radius_m, 10, kMaxDistance) && Range(saved.icon_percent, 70, 200) &&
                    std::all_of(saved.category_m.begin(), saved.category_m.end(), [](float m) { return Range(m, 0, kMaxDistance); }) &&
                    std::all_of(saved.categories.begin(), saved.categories.end(), Toggle) && saved.search.size() < c->search.size() &&
                    saved.watch.size() < c->watch.size())
                    c->settings = saved;
            }
        } catch (...) { Log(*c, "Radar: could not restore settings"); }
        c->catalog_mask.store(CatalogMask(c->settings));
        c->follow_map.store(c->settings.follow_map || c->settings.big_map);
        std::copy(c->settings.search.begin(), c->settings.search.end(), c->search.begin());
        std::copy(c->settings.watch.begin(), c->settings.watch.end(), c->watch.begin());
        const auto species_status = c->species_config.Bind(host, "radar-watch-species", ObjectSchema({
            {"ids", {{"type", "array"}, {"maxItems", 8192}, {"items", {{"type", "integer"}, {"minimum", 1}, {"maximum", INT32_MAX}}}}},
            {"search", {{"type", "string"}, {"maxLength", 127}}},
            {"element", {{"type", "integer"}, {"minimum", -1}, {"maximum", kElements.size() - 1}}},
            {"selected_only", ToggleSchema()}}));
        if (!Succeeded(species_status)) return species_status;
        try {
            if (const auto value = c->species_config.Read())
                c->species_preferences = value->get<SpeciesPreferences>();
        } catch (...) { Log(*c, "Radar: could not restore watch species"); }
        if (c->species_preferences.search.size() >= c->species_search.size()) c->species_preferences.search.clear();
        std::copy(c->species_preferences.search.begin(), c->species_preferences.search.end(), c->species_search.begin());
        c->bundled_species = std::make_shared<const std::vector<radar::Species>>(
            radar::BundledSpecies(c->text.Locale().starts_with("ja")));
        PublishWatchlist(*c);
        *output = c.release();
        return cabbird::sdk::Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        const auto title = c.text.Text("window.title", "Radar");
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("radar");
        spec.title = StringView(title);
        spec.initial_width = 660;
        spec.initial_height = 760;
        spec.minimum_width = 310;
        spec.minimum_height = 215;
        spec.maximum_width = 8192;
        spec.maximum_height = 8192;
        spec.default_open = 0;
        return c.windows->register_window(c.windows->user, &spec, &c.window);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (c.window.id) {
        const auto status = c.windows->release_window(c.windows->user, c.window);
        if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) return status;
    }
    const bool settings_saved = c.config.Stop();
    const bool species_saved = c.species_config.Stop();
    if (!settings_saved || !species_saved) {
        Log(c, "Radar: could not save settings");
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
    return cabbird::sdk::Ok();
}

void CABBIRD_CALL Unload(void* raw) noexcept { delete static_cast<Context*>(raw); }
} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor)) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *descriptor = {sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
        StringView("carolbicsi.radar"), StringView("Radar"), StringView("CarolBicsi"), StringView("1.0.0"),
        Load, Start, Stop, Unload, Update, Draw};
    return cabbird::sdk::Ok();
}
