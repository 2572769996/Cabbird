#include "cabbird/plugin_support/spatial.hpp"
#include "wild_scan.hpp"
#include <set>

namespace {
using namespace cabbird::plugins;
using Clock = std::chrono::steady_clock;
using Scan = wild_kibo::KiboScan;
using cabbird::sdk::Ok;
struct Options {
    float range{80}, scale{1};
    int genes{1}, attributes{1}, nearest{1};
    bool operator==(const Options&) const = default;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(Options, range, scale, genes, attributes, nearest)
};
struct Lines {
    std::vector<std::string> talents, values;
};
struct Card {
    float x{}, top{}, bottom{}, distance{};
    std::string name;
    std::shared_ptr<const Lines> lines;
};
using Cards = std::vector<Card>;
struct Box {
    float x, y, w, h;
};
struct CardLayout {
    std::shared_ptr<const Lines> lines;
    std::string name, title;
    float distance{}, scale{}, titleWidth{}, attributesWidth{}, genesWidth{};
};
struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    ConfigStore config;
    const CabbirdCoreServiceV1* core{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdUnityEntitiesServiceV1* entities{};
    const CabbirdIl2CppServiceV1* il{};
    CabbirdGenerationHandleV1 window{};
    wild_kibo::Reader details;
    struct Cache {
        Clock::time_point due;
        std::shared_ptr<const Lines> lines;
    };
    std::map<std::uint64_t, Cache> cache;
    Clock::time_point next{};
    std::size_t cursor{};
    std::atomic<std::shared_ptr<const Cards>> cards;
    // Render only. Positions change independently of the measured text.
    std::vector<CardLayout> layouts;
    std::vector<Box> placed;
    Options options;
    std::atomic<float> range{80};
    std::string error;
    std::size_t lastCount{};
};
Lines Describe(Context& c, const Scan& scan) {
    Lines result;
    auto add = [](auto& group, std::size_t index, std::size_t columns, std::string item) {
        if (index % columns == 0)
            group.push_back(std::move(item));
        else
            group.back() += "    " + item;
    };
    std::size_t index{};
    for (const auto& g : scan.genes) {
        auto name = g.name.empty() ? Format(c.text, "label.gene_id", "Gene #{0}", {std::to_string(g.id)}) : g.name;
        add(result.talents, index++, 2,
            g.level ? Format(c.text, "label.gene_level", "{0} Lv. {1}", {name, std::to_string(g.level)}) : name);
    }
    constexpr std::array ranks{"", "F", "E", "D", "C", "B", "A", "S", "SS", "SSS"};
    index = 0;
    for (const auto& a : scan.aptitudes) {
        auto name = a.name.empty()
                        ? Format(c.text, "label.attribute_id", "Attribute #{0}", {std::to_string(a.attribute)})
                        : a.name;
        const auto rank = a.rank < ranks.size() ? std::string(ranks[a.rank]) : std::to_string(a.rank);
        if (!rank.empty()) name = Format(c.text, "label.aptitude_rank", "{0} {1}", {name, rank});
        add(result.values, index++, 3,
            a.hasValue ? Format(c.text, "label.aptitude_value", "{0}: {1}", {name, std::to_string(a.value)})
                       : name);
    }
    return result;
}
CabbirdStatusV1 CABBIRD_CALL Collect(void* raw, const CabbirdIl2CppApiV1* api) noexcept {
    using namespace cabbird::plugins::automation;
    auto& c = *static_cast<Context*>(raw);
    try {
        if (!ApiAvailable(api)) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const Runtime runtime(*api);
        const auto now = Clock::now();
        double eye[3]{};
        auto& entities = *c.entities;
        if (!Succeeded(entities.camera_position(entities.user, eye))) return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        if (entities.set_want_labels) entities.set_want_labels(entities.user, 1);
        const auto count = std::min<std::size_t>(512, entities.entity_count(entities.user));
        auto next = std::make_shared<Cards>();
        std::set<std::uint64_t> seen;
        unsigned reads{};
        const float range = c.range.load();
        for (std::size_t step = 0; step < count; ++step) {
            CabbirdUnityEntityV1 e{sizeof(e)};
            const auto index = static_cast<std::uint32_t>((step + c.cursor) % count);
            if (!Succeeded(entities.entity_at(entities.user, index, &e)) || !e.entity_data ||
                e.kind == CABBIRD_UNITY_ENTITY_V1_KIND_PLAYER || !(e.flags & CABBIRD_UNITY_ENTITY_V1_VALID) ||
                (e.flags & (CABBIRD_UNITY_ENTITY_V1_STALE | CABBIRD_UNITY_ENTITY_V1_LOCAL_PLAYER)) ||
                !(e.flags & CABBIRD_UNITY_ENTITY_V1_SCREEN_POINTS) || e.screen_point_mask != 0xff)
                continue;
            const double distance =
                std::hypot(e.bounds_center[0] - eye[0], e.bounds_center[1] - eye[1], e.bounds_center[2] - eye[2]);
            if (!std::isfinite(distance) || distance > range) continue;
            Card card;
            card.distance = static_cast<float>(distance);
            card.top = card.bottom = static_cast<float>(e.screen_points[0][1]);
            for (const auto& p : e.screen_points) {
                card.x += static_cast<float>(p[0]) / 8;
                card.top = std::min(card.top, static_cast<float>(p[1]));
                card.bottom = std::max(card.bottom, static_cast<float>(p[1]));
            }
            if (!std::isfinite(card.x) || !std::isfinite(card.top) || !std::isfinite(card.bottom)) continue;
            if (e.label && e.label_size) card.name.assign(e.label, e.label_size);
            Root data(runtime, reinterpret_cast<Object*>(static_cast<std::uintptr_t>(e.entity_data)));
            if (!data.get()) continue;
            const auto id = c.details.Identify(runtime, data.get());
            if (!id || !seen.insert(id).second) continue;
            auto& entry = c.cache[id];
            if (now >= entry.due && reads < 3) {
                ++reads;
                Scan scan;
                c.details.ReadScan(runtime, id, scan);
                if (scan.genes.empty() && scan.aptitudes.empty())
                    entry.lines.reset();
                else
                    entry.lines = std::make_shared<Lines>(Describe(c, scan));
                entry.due = now + std::chrono::milliseconds(entry.lines ? 1500 : 400);
            }
            if (!entry.lines) continue;
            card.lines = entry.lines;
            if (card.name.empty()) card.name = c.text.Text("name", "Wild Kibo");
            next->push_back(std::move(card));
        }
        if (count) c.cursor = (c.cursor + 1) % count;
        std::erase_if(c.cache, [&](const auto& item) { return !seen.contains(item.first); });
        std::ranges::sort(*next, {}, &Card::distance);
        if (c.lastCount != next->size()) {
            c.lastCount = next->size();
            if (c.core && c.core->log)
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                            StringView("WildKibo: matched individuals=" + std::to_string(c.lastCount)));
        }
        c.cards.store(std::move(next));
        c.error.clear();
        return Ok();
    } catch (const std::exception& ex) {
        try {
            if (c.error != ex.what()) {
                c.error = ex.what();
                if (c.core && c.core->log)
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                                StringView("WildKibo: " + c.error));
            }
        } catch (...) {
        }
    } catch (...) {
    }
    return Status(CABBIRD_STATUS_V1_FAILED);
}
void CABBIRD_CALL Update(void* raw, double) noexcept {
    auto& c = *static_cast<Context*>(raw);
    const auto now = Clock::now();
    if (now < c.next) return;
    c.next = now + std::chrono::milliseconds(50);
    if (!Succeeded(c.il->with_runtime(c.il->user, Collect, raw))) c.cards.store({});
}
void Paint(Context& c, const CabbirdUiServiceV1& ui, const Cards& cards) {
    float width{}, height{};
    ui.overlay_viewport_size(ui.user, &width, &height);
    if (width < 220 || height < 140) return;
    const float scale = std::clamp(height / 1080.f, .85f, 1.4f) * c.options.scale;
    const auto measure = [&](std::string_view line) {
        float w{}, h{};
        ui.overlay_measure_text(ui.user, StringView(line), 15 * scale, &w, &h);
        return w;
    };
    auto& placed = c.placed;
    placed.clear();
    std::size_t visible{};
    for (const auto& card : cards) {
        if (card.x < 0 || card.x > width || card.bottom < 0 || card.top > height) continue;
        const auto rows = 1 + (c.options.attributes ? card.lines->values.size() : 0) +
                          (c.options.genes ? card.lines->talents.size() : 0);
        if (rows == 1) continue;
        if (visible == c.layouts.size()) c.layouts.emplace_back();
        auto& layout = c.layouts[visible++];
        const bool resized = layout.scale != scale;
        if (resized || layout.lines != card.lines) {
            layout.attributesWidth = layout.genesWidth = 0;
            for (const auto& line : card.lines->values)
                layout.attributesWidth = std::max(layout.attributesWidth, measure(line));
            for (const auto& line : card.lines->talents)
                layout.genesWidth = std::max(layout.genesWidth, measure(line));
            layout.lines = card.lines;
        }
        if (resized || card.distance != layout.distance || card.name != layout.name) {
            auto title = card.name + "    " + Format(c.text, "distance", "{0} m", {Number(card.distance, 0)});
            if (resized || title != layout.title) layout.titleWidth = measure(title);
            layout.title = std::move(title);
            layout.name = card.name;
            layout.distance = card.distance;
        }
        layout.scale = scale;
        const float widest = std::max({layout.titleWidth, c.options.attributes ? layout.attributesWidth : 0.f,
                                       c.options.genes ? layout.genesWidth : 0.f});
        const float s = scale * std::min({1.f, (width - 12) / (widest + 24 * scale),
                                          (height - 12) / ((16 + 21 * rows) * scale)});
        const float w = (widest / scale + 24) * s, h = (16 + 21 * rows) * s;
        Box b{std::clamp(card.x - w / 2, 5.f, width - w - 5), 0, w, h};
        const auto fits = [&](float y) {
            if (y < 5 || y + h > height - 5) return false;
            for (const auto& r : placed)
                if (b.x < r.x + r.w + 6 && r.x < b.x + w + 6 && y < r.y + r.h + 6 && r.y < y + h + 6) return false;
            b.y = y;
            return true;
        };
        if (!fits(card.top - h - 10 * s) && !fits(card.bottom + 10 * s) &&
            !fits(std::clamp(card.top - h - 10 * s, 5.f, height - h - 5)))
            continue;
        placed.push_back(b);
        ui.overlay_rect_filled(ui.user, b.x, b.y, w, h, 0xe427211bu, 8 * s);
        ui.overlay_rect_filled(ui.user, b.x + 4 * s, b.y + 9 * s, 3 * s, h - 18 * s, 0xffbddf58u, 1 * s);
        float y = b.y + 8 * s;
        const auto draw = [&](std::string_view line, unsigned color) {
            ui.overlay_text(ui.user, b.x + 13 * s, y, StringView(line), color, 15 * s);
            y += 21 * s;
        };
        draw(layout.title, 0xffc6ea82u);
        if (c.options.attributes)
            for (const auto& line : card.lines->values) draw(line, 0xfff8ebe1u);
        if (c.options.genes)
            for (const auto& line : card.lines->talents) draw(line, 0xff87d6ffu);
        if (c.options.nearest) break;
    }
    c.layouts.resize(visible);
}
void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1* ui) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        const auto cards = c.cards.load();
        if (cards && !cards->empty()) Paint(c, *ui, *cards);
        else c.layouts.clear();
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        automation::WindowFrame frame(c.windows, c.window);
        if (!frame) return;
        auto& o = c.options;
        const auto previous = o;
        ui->text_wrapped(
            ui->user,
            StringView(cards && !cards->empty()
                           ? Format(c.text, "scan.count", "Identified: {0}", {std::to_string(cards->size())})
                           : c.text.Text("scan", "Scan a wild Kibo in game to see its aptitudes and talents")));
        ui->checkbox(ui->user, StringView(c.text.Text("attributes", "Six aptitudes")), &o.attributes);
        ui->checkbox(ui->user, StringView(c.text.Text("genes", "Talent levels")), &o.genes);
        ui->checkbox(ui->user, StringView(c.text.Text("nearest", "Only show the closest Kibo")), &o.nearest);
        ui->slider_float(ui->user, StringView(c.text.Text("range", "Distance (m)")), &o.range, 5, 300);
        ui->slider_float(ui->user, StringView(c.text.Text("scale", "Card scale")), &o.scale, .7f, 1.5f);
        if (o != previous) {
            c.range.store(o.range);
            if (!c.config.Queue(Json(o)) && c.core && c.core->log)
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                            StringView("WildKibo: settings queue unavailable"));
        }
    } catch (...) {
    }
}
CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** out) noexcept {
    if (!host || !out) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *out = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        c->entities = Query<CabbirdUnityEntitiesServiceV1>(host, CABBIRD_UNITY_ENTITIES_SERVICE_V1_ID);
        c->il = Query<CabbirdIl2CppServiceV1>(host, CABBIRD_IL2CPP_SERVICE_V1_ID);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        const auto ui = cabbird::sdk::Host(host).Query<CabbirdUiServiceV1>(CABBIRD_UI_SERVICE_V1_ID);
        if (!ui || ui->struct_size < offsetof(CabbirdUiServiceV1, item_hover_fraction) ||
            !ui->overlay_viewport_size || !ui->overlay_text || !ui->overlay_rect_filled ||
            !ui->overlay_measure_text || !ui->slider_float || !ui->checkbox || !ui->text_wrapped || !c->windows ||
            !c->windows->register_window || !c->windows->release_window || !c->windows->state ||
            !c->windows->begin || !c->windows->end || !c->il || !c->il->with_runtime || !c->entities ||
            !c->entities->entity_count || !c->entities->entity_at || !c->entities->camera_position)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const auto status = c->config.Bind(host, "wild-kibo",
                                           ObjectSchema({{"range", NumberSchema(5, 300)},
                                                         {"scale", NumberSchema(.7, 1.5)},
                                                         {"genes", ToggleSchema()},
                                                         {"attributes", ToggleSchema()},
                                                         {"nearest", ToggleSchema()}}));
        if (!Succeeded(status)) return status;
        if (auto json = c->config.Read()) c->options = json->get<Options>();
        c->range.store(c->options.range);
        *out = c.release();
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}
CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        const auto title = c.text.Text("window.title", "Wild Kibo Attributes");
        spec.id = StringView("wild-kibo");
        spec.title = StringView(title);
        spec.initial_width = 390;
        spec.initial_height = 310;
        spec.minimum_width = 250;
        spec.minimum_height = 150;
        spec.default_open = 1;
        return c.windows->register_window(c.windows->user, &spec, &c.window);
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}
CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (c.window.id) {
        auto status = c.windows->release_window(c.windows->user, c.window);
        if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) return status;
        c.window = {};
    }
    return c.config.Stop() ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
}
void CABBIRD_CALL Unload(void* raw) noexcept { delete static_cast<Context*>(raw); }
} // namespace
CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor))
        return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {sizeof(*descriptor),
                   CABBIRD_PLUGIN_API_V1_MAJOR,
                   CABBIRD_PLUGIN_API_V1_MINOR,
                   StringView("carolbicsi.wild-kibo"),
                   StringView("Wild Kibo Attributes"),
                   StringView("CarolBicsi"),
                   StringView("1.0.0"),
                   Load,
                   Start,
                   Stop,
                   Unload,
                   Update,
                   Draw};
    return Ok();
}
