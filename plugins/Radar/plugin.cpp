// SPDX-License-Identifier: AGPL-3.0-only
#include "radar_view.hpp"
#include "radar_world.hpp"

#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/sdk/plugin.h"
#include "cabbird/sdk/services/ui_resources.h"

#include <chrono>
#include <limits>

namespace {
using namespace cabbird::plugins;
namespace sdk = cabbird::sdk;
using radar::CategoryId;
using Clock = std::chrono::steady_clock;
constexpr auto kRefresh = std::chrono::milliseconds(125);
constexpr auto kExpiry = std::chrono::milliseconds(400);
constexpr std::size_t kPageSize = 24;
constexpr std::size_t kMarkers = 96;
constexpr float kMinRange = 150, kMaxRange = 500;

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
    {"category.special", "Special Kibos", 0xffff90e6},
    {"category.egg", "Wild eggs", 0xfff0d5b0},
    {"category.daily", "Daily chests", 0xff7bc9fa},
    {"category.chest", "Treasure chests", 0xff72e5ff},
    {"category.astraxiom", "Astraxioms", 0xffffe970},
    {"category.puzzle", "Kibo puzzles", 0xffdbc5ff},
    {"category.repair", "Repair puzzles", 0xff7dedbc},
    {"category.wumi", "Wumi puzzles", 0xffe6a8ff},
    {"category.challenge", "Challenges", 0xff93b8ff},
    {"category.book", "Books to collect", 0xffdeed97},
    {"category.tracked", "Watched creatures", 0xff88ff87},
}};
constexpr auto kBaseCategories = static_cast<std::size_t>(CategoryId::special);
constexpr auto kRecordPath = "radar-replay.json";
enum class RecordState { idle, recording, stop, saving };

bool Watched(std::string_view list, std::string_view name) {
    if (name.empty()) return false;
    while (!list.empty()) {
        const auto end = list.find(',');
        auto entry = list.substr(0, end);
        const auto first = entry.find_first_not_of(" \t");
        if (first != entry.npos) {
            entry.remove_prefix(first);
            entry.remove_suffix(entry.size() - entry.find_last_not_of(" \t") - 1);
            if (entry == name) return true;
        }
        if (end == list.npos) break;
        list.remove_prefix(end + 1);
    }
    return false;
}

struct Settings {
    int minimap{}, labels{};
    float range{300};
    std::string search, watch;
    std::array<int, kCategories.size()> categories{0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Settings, minimap, labels, range, search, watch, categories)

Json Schema() {
    return ObjectSchema({{"minimap", ToggleSchema()}, {"labels", ToggleSchema()},
        {"range", NumberSchema(kMinRange, kMaxRange)},
        {"search", {{"type", "string"}, {"maxLength", 127}}},
        {"watch", {{"type", "string"}, {"maxLength", 511}}},
        {"categories", ArraySchema(kCategories.size(), ToggleSchema())}});
}

struct Target {
    std::size_t category{};
    double x{}, z{}, distance{}, world_x{}, world_z{};
    std::string name;
    bool estimated{}, unplaced{};
};

struct Snapshot {
    Clock::time_point sampled;
    std::vector<Target> targets;
};

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    ConfigStore config;
    const CabbirdCoreServiceV1* core{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdUnityPlayerServiceV1* player{};
    const CabbirdUnityEntitiesServiceV1* entities{};
    const CabbirdIl2CppServiceV2* runtime{};
    const CabbirdStorageServiceV1* storage{};
    const CabbirdSchedulerServiceV1* scheduler{};
    CabbirdGenerationHandleV1 window{};
    Settings settings;
    std::array<char, 128> search{};
    std::array<char, 512> watch{};
    radar::WorldReader world;
    std::string world_error;
    Clock::time_point next_world{}, world_retry{}, next_frame{}, record_origin{};
    radar::Recording recording;
    std::atomic<std::shared_ptr<const radar::Recording>> pending_recording, replay;
    std::atomic<RecordState> record_state{};
    std::atomic<bool> replay_loading{};
    std::atomic<int> replay_error{};
    std::shared_ptr<const radar::Recording> replay_choice;
    std::shared_ptr<const Snapshot> replay_snapshot;
    std::uint32_t replay_ms{}, last_replay_ms{UINT32_MAX};
    Clock::time_point replay_origin{};
    bool play{};
    std::shared_ptr<const Snapshot> filtered_source;
    std::vector<const Target*> filtered_targets;
    std::size_t page{};
    Clock::time_point next_sample{};
    std::atomic<Clock::time_point> last_draw{};
    std::atomic<bool> want_labels{};
    std::atomic<std::shared_ptr<const std::string>> watchlist;
    std::atomic<std::shared_ptr<const Snapshot>> snapshot;
};

void Log(const Context& c, std::string_view message) noexcept {
    if (c.core && c.core->log)
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_ERROR, StringView(message));
}

std::shared_ptr<const Snapshot> MakeSnapshot(const radar::Frame& frame, Clock::time_point now) {
    auto snapshot = std::make_shared<Snapshot>();
    snapshot->sampled = now;
    snapshot->targets.reserve(frame.targets.size());
    for (const auto& mark : frame.targets) {
        const auto x = mark.x - frame.origin[0];
        const auto z = mark.z - frame.origin[2];
        snapshot->targets.push_back({static_cast<std::size_t>(mark.category), x, z,
            mark.unplaced ? std::numeric_limits<double>::infinity() : std::hypot(x, z),
            mark.x, mark.z, mark.name, mark.estimated, mark.unplaced});
    }
    std::stable_sort(snapshot->targets.begin(), snapshot->targets.end(),
        [](const Target& a, const Target& b) { return a.distance < b.distance; });
    return snapshot;
}

CabbirdStatusV1 CABBIRD_CALL ReadWorld(void* raw, const CabbirdIl2CppApiV2* api) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (!api) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
    try {
        c.world.Step(*api, Clock::now());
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
    try {
        std::size_t length{};
        auto status = c.storage->read(c.storage->user, StringView(kRecordPath), {}, &length);
        if ((!Succeeded(status) && status.code != CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) ||
            length == 0 || length > radar::Recording::kByteLimit) throw std::runtime_error("Radar replay unavailable");
        std::string bytes(length, '\0');
        status = c.storage->read(c.storage->user, StringView(kRecordPath),
            {reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size()}, &length);
        if (!Succeeded(status) || length != bytes.size()) throw std::runtime_error("Radar replay not read");
        c.replay.store(std::make_shared<radar::Recording>(radar::Recording::Parse(bytes)));
        c.replay_error.store(0);
    } catch (const std::exception& e) { c.replay_error.store(1); Log(c, e.what()); }
    catch (...) { c.replay_error.store(1); }
    c.replay_loading.store(false);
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
            return;
        }
        radar::Frame frame;
        frame.scene = c.world.scene;
        std::copy_n(player.position, 3, frame.origin.begin());
        frame.targets = c.world.ready;
        const auto count = c.entities ? c.entities->entity_count(c.entities->user) : 0;
        const auto watchlist = c.watchlist.load();
        frame.targets.reserve(frame.targets.size() + count);
        for (std::uint32_t i = 0; i < count; ++i) {
            CabbirdUnityEntityV1 entity{sizeof(entity)};
            if (!Succeeded(c.entities->entity_at(c.entities->user, i, &entity)) ||
                !(entity.flags & CABBIRD_UNITY_ENTITY_V1_VALID) ||
                (entity.flags & (CABBIRD_UNITY_ENTITY_V1_LOCAL_PLAYER | CABBIRD_UNITY_ENTITY_V1_STALE)) ||
                entity.entity_id == player.entity_id || !ValidVector(entity.bounds_center)) continue;
            auto category = entity.kind < kBaseCategories ? static_cast<CategoryId>(entity.kind) : CategoryId::other;
            std::string name;
            if (entity.label && entity.label_size <= 512) name.assign(entity.label, entity.label_size);
            if (category == CategoryId::monster && watchlist && Watched(*watchlist, name) &&
                std::hypot(entity.bounds_center[0] - frame.origin[0], entity.bounds_center[2] - frame.origin[2]) <= 300)
                category = CategoryId::tracked;
            frame.targets.push_back({category, 0, 0, entity.bounds_center[0], entity.bounds_center[1],
                entity.bounds_center[2], std::move(name)});
        }
        c.snapshot.store(MakeSnapshot(frame, now));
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

bool Match(const Context& c, const CabbirdUiServiceV1& ui, const Target& target) {
    if (!c.settings.categories[target.category]) return false;
    const auto& search = c.settings.search;
    return search.empty() || (!target.name.empty() &&
        (ui.filter_match ? ui.filter_match(ui.user, StringView(search), StringView(target.name)) != 0
                         : target.name.find(search) != std::string::npos));
}

void RefreshFilter(Context& c, const CabbirdUiServiceV1& ui, std::shared_ptr<const Snapshot> snapshot,
                   bool filter_changed = false) {
    if (!filter_changed && c.filtered_source == snapshot) return;
    c.filtered_targets.clear();
    c.filtered_source = std::move(snapshot);
    if (!c.filtered_source) return;
    for (const auto& target : c.filtered_source->targets)
        if (Match(c, ui, target)) c.filtered_targets.push_back(&target);
}

void DrawMinimap(const Context& c, const CabbirdUiServiceV1& ui) {
    float width{}, height{};
    ui.overlay_viewport_size(ui.user, &width, &height);
    if (width < 240 || height < 240) return;
    const float radius = std::clamp(std::min(width, height) * 0.115f, 82.0f, 145.0f);
    const float x = width - radius - 24, y = 24 + radius;
    CabbirdUiGlassStyleV1 glass{sizeof(glass)};
    glass.rounding = radius;
    glass.opacity = 0.94f;
    ui.overlay_glass(ui.user, x - radius, y - radius, radius * 2, radius * 2, &glass);
    ui.overlay_circle(ui.user, x, y, radius, 0x8affffff, 1.0f);
    ui.overlay_circle(ui.user, x, y, radius / 2, 0x52ffffff, 1.0f);
    ui.overlay_line(ui.user, x, y - radius + 3, x, y - radius + 13, 0xe6ffffff, 2.0f);
    ui.overlay_circle(ui.user, x, y, 3, 0xffffffff, 3.0f);
    std::size_t rendered{};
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
            if (c.settings.labels && !target.name.empty() && rendered < 16)
                ui.overlay_text(ui.user, tx + 4, ty - 6, StringView(target.name), color, 0);
        }
        if (++rendered >= kMarkers) break;
    }
}

struct WindowEnd {
    const Context& context;
    ~WindowEnd() { context.windows->end(context.windows->user, context.window); }
};

void DrawReplayControls(Context& c, const CabbirdUiServiceV1& ui, std::shared_ptr<const Snapshot>& snapshot) {
    if (!c.storage || !c.scheduler) return;
    const auto state = c.record_state.load();
    const bool recording = state == RecordState::recording;
    const auto archive = c.replay.load();
    if (archive) {
        if (ui.button_enabled(ui.user, StringView(c.text.Text("replay.live", "Return to live radar")), 0, 0, 1)) {
            c.replay.store(nullptr);
            c.replay_choice.reset();
            c.replay_snapshot.reset();
            c.play = false;
            return;
        }
        if (c.replay_choice != archive) {
            c.replay_choice = archive;
            c.replay_ms = archive->frames.front().ms;
            c.last_replay_ms = UINT32_MAX;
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
        if (c.play) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - c.replay_origin).count();
            c.replay_ms = static_cast<std::uint32_t>(std::clamp<std::int64_t>(elapsed, 0, duration));
            if (c.replay_ms == duration) c.play = false;
        }
        float seconds = static_cast<float>(c.replay_ms) * 0.001f;
        if (duration > 0 && ui.slider_float(ui.user, StringView(c.text.Text("replay.timeline", "Replay time (s)")),
                &seconds, 0, static_cast<float>(duration) * 0.001f)) {
            c.replay_ms = static_cast<std::uint32_t>(seconds * 1000);
            c.replay_origin = now - std::chrono::milliseconds(c.replay_ms);
        }
        const auto& frame = archive->At(c.replay_ms);
        if (frame.ms != c.last_replay_ms) {
            c.last_replay_ms = frame.ms;
            c.replay_snapshot = MakeSnapshot(frame, now);
        }
        snapshot = c.replay_snapshot;
        return;
    }
    const auto label = recording ? c.text.Text("replay.save", "Stop and save recording") :
        c.text.Text("replay.record", "Record radar");
    if (ui.button_enabled(ui.user, StringView(label), 0, 0, recording ||
            (snapshot && state == RecordState::idle && !c.replay_loading.load()))) {
        c.replay_error.store(0);
        auto expected = state;
        c.record_state.compare_exchange_strong(expected, recording ? RecordState::stop : RecordState::recording);
    }
    ui.same_line(ui.user, 0, -1);
    if (ui.button_enabled(ui.user, StringView(c.text.Text("replay.open", "Open last recording")), 0, 0,
            c.record_state.load() == RecordState::idle && !c.replay_loading.load())) {
        c.replay_loading.store(true);
        c.replay_error.store(0);
        CabbirdGenerationHandleV1 task{};
        if (!Succeeded(c.scheduler->schedule(c.scheduler->user, 0, LoadReplay, &c, &task))) {
            c.replay_loading.store(false);
            c.replay_error.store(1);
        }
    }
    const auto error = c.replay_error.load();
    if (error) ui.text(ui.user, StringView(error == 2 ? c.text.Text("replay.save_error", "Could not save the recording") :
        c.text.Text("replay.error", "No saved recording could be opened")));
}

bool DrawSettingsAndList(Context& c, const CabbirdUiServiceV1& ui, std::shared_ptr<const Snapshot>& snapshot) {
    CabbirdWindowStateV1 state{sizeof(state)};
    if (!Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return false;
    std::int32_t visible{};
    if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return false;
    const WindowEnd end{c};
    if (!visible) return false;

    auto& s = c.settings;
    bool changed = ui.checkbox(ui.user, StringView(c.text.Text("settings.minimap", "Show minimap")), &s.minimap) != 0;
    changed |= ui.checkbox(ui.user, StringView(c.text.Text("settings.labels", "Show names on minimap")), &s.labels) != 0;
    changed |= ui.slider_float(ui.user, StringView(c.text.Text("settings.range", "Display range (m)")),
        &s.range, kMinRange, kMaxRange) != 0;
    bool filter_changed = ui.input_text(ui.user, StringView(c.text.Text("settings.search", "Filter by game name")),
        c.search.data(), c.search.size(), 0) != 0;
    if (filter_changed)
        s.search = c.search.data();
    if (ui.input_text(ui.user, StringView(c.text.Text("settings.watch", "Watch exact names, separated by commas")),
            c.watch.data(), c.watch.size(), 0)) {
        s.watch = c.watch.data();
        c.watchlist.store(std::make_shared<const std::string>(s.watch));
        changed = true;
    }
    for (std::size_t i = 0; i < kCategories.size(); ++i) {
        if (i && i % 3) ui.same_line(ui.user, 0, -1);
        filter_changed |= ui.checkbox(ui.user, StringView(c.text.Text(kCategories[i].key, kCategories[i].name)),
            &s.categories[i]) != 0;
    }
    if (filter_changed) c.page = 0;
    if ((changed || filter_changed) && !c.config.Queue(Json(s))) Log(c, "Radar: could not queue settings save");
    DrawReplayControls(c, ui, snapshot);
    RefreshFilter(c, ui, snapshot, filter_changed);
    if (!snapshot) return true;

    const auto& targets = c.filtered_targets;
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
    const auto page_end = std::min(count, (c.page + 1) * kPageSize);
    for (auto index = c.page * kPageSize; index < page_end; ++index) {
        const auto& target = *targets[index];
        const auto name = target.name.empty() ? c.text.Text("list.unnamed", "Unnamed") : target.name;
        const auto& category = kCategories[target.category];
        const auto kind = c.text.Text(category.key, category.name);
        if (target.unplaced) {
            ui.text(ui.user, StringView(Format(c.text, "list.unplaced", "{0}  ·  {1}  ·  Position unknown", {name, kind})));
        } else {
            const auto distance = Number(target.distance, 0);
            const auto x = Number(target.world_x, 0);
            const auto z = Number(target.world_z, 0);
            const auto position = target.estimated ? Format(c.text, "list.approximate", "Approx. {0} m", {distance}) :
                Format(c.text, "list.distance", "{0} m", {distance});
            ui.text(ui.user, StringView(Format(c.text, "list.target", "{0}  ·  {1}  ·  {2}  ·  X {3}, Z {4}",
                {name, kind, position, x, z})));
        }
    }
    return true;
}

bool UiSupported(const CabbirdUiServiceV1* ui) noexcept {
    return ui && ui->text && ui->checkbox && ui->slider_float && ui->input_text && ui->same_line &&
        ui->button_enabled && ui->overlay_viewport_size && ui->overlay_glass && ui->overlay_circle &&
        ui->overlay_line && ui->overlay_text;
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1* ui) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        if (!UiSupported(ui)) return;
        const auto now = Clock::now();
        auto sample = c.snapshot.load();
        if (sample && now - sample->sampled >= kExpiry) sample.reset();
        if (c.replay.load() && c.replay_snapshot) sample = c.replay_snapshot;
        const bool visible = DrawSettingsAndList(c, *ui, sample);
        c.want_labels.store(visible || (c.settings.minimap && (c.settings.labels || !c.settings.search.empty() || !c.settings.watch.empty())),
            std::memory_order_relaxed);
        if (visible || c.settings.minimap) c.last_draw.store(now, std::memory_order_relaxed);
        if (c.settings.minimap && sample) {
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
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        if (!UiSupported(Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID)) || !c->windows ||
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
                const auto saved = value->get<Settings>();
                if (Toggle(saved.minimap) && Toggle(saved.labels) && Range(saved.range, kMinRange, kMaxRange) &&
                    std::all_of(saved.categories.begin(), saved.categories.end(), Toggle) && saved.search.size() < c->search.size() &&
                    saved.watch.size() < c->watch.size())
                    c->settings = saved;
            }
        } catch (...) { Log(*c, "Radar: could not restore settings"); }
        std::copy(c->settings.search.begin(), c->settings.search.end(), c->search.begin());
        std::copy(c->settings.watch.begin(), c->settings.watch.end(), c->watch.begin());
        c->watchlist.store(std::make_shared<const std::string>(c->settings.watch));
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
        spec.initial_width = 480;
        spec.initial_height = 600;
        spec.minimum_width = 310;
        spec.minimum_height = 215;
        spec.maximum_width = 8192;
        spec.maximum_height = 8192;
        spec.default_open = 1;
        return c.windows->register_window(c.windows->user, &spec, &c.window);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (c.window.id) {
        const auto status = c.windows->release_window(c.windows->user, c.window);
        if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) return status;
    }
    if (!c.config.Stop()) {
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
