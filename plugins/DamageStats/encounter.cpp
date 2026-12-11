// SPDX-License-Identifier: AGPL-3.0-only
#include "encounter.hpp"

#include <miniz.h>
#include <nlohmann/json.hpp>
#include <Windows.h>
#include <io.h>
#include <share.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <fcntl.h>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace damage_stats {
namespace {
using Json = nlohmann::json;
constexpr std::uint64_t kMaximumFile = 256ULL * 1024 * 1024;
constexpr std::uint64_t kMaximumRecord = 16ULL * 1024 * 1024;
constexpr std::size_t kMaximumRows = 1'000'000;

struct Reader {
    Cancelled cancelled;
    const void* user;
    void Check() const {
        if (cancelled && cancelled(user)) throw Error::Cancelled;
    }
};

const Json& Field(const Json& row, std::string_view key) {
    static const Json missing;
    if (const auto it = row.find(key); it != row.end()) return *it;
    return missing;
}

std::string Text(const Json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_integer()) return value.dump();
    return {};
}

std::string Text(const Json& row, std::string_view key) { return Text(Field(row, key)); }

std::optional<std::uint64_t> Number(const Json& row, std::string_view key) {
    const auto& value = Field(row, key);
    if (value.is_number_unsigned()) return value.get<std::uint64_t>();
    if (value.is_number_integer()) {
        const auto number = value.get<std::int64_t>();
        if (number >= 0) return static_cast<std::uint64_t>(number);
    }
    if (const auto* str = value.get_ptr<const std::string*>(); str && !str->empty()) {
        std::uint64_t number{};
        const auto end = str->data() + str->size();
        const auto result = std::from_chars(str->data(), end, number);
        if (result.ec == std::errc{} && result.ptr == end) return number;
    }
    return {};
}

struct Zip {
    mz_zip_archive value{};
    ~Zip() { if (value.m_pState) mz_zip_reader_end(&value); }

    std::string Entry(const char* name, std::uint64_t limit) {
        const int index = mz_zip_reader_locate_file(&value, name, nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
        mz_zip_archive_file_stat info{};
        if (index < 0 || !mz_zip_reader_file_stat(&value, static_cast<mz_uint>(index), &info))
            throw Error::Invalid;
        if (info.m_uncomp_size > limit) throw Error::TooLarge;
        std::string bytes(static_cast<std::size_t>(info.m_uncomp_size), '\0');
        if (!mz_zip_reader_extract_to_mem(&value, static_cast<mz_uint>(index), bytes.data(), bytes.size(), 0))
            throw Error::Invalid;
        return bytes;
    }
};

struct Archive {
    Json manifest;
    std::string events;
    std::string builds;
};

template<typename Consume>
void Rows(const Reader& reader, std::string_view bytes, Consume consume, bool journal = false) {
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    std::size_t rows{};
    while (!bytes.empty()) {
        reader.Check();
        const auto split = bytes.find('\n');
        const auto line = bytes.substr(0, split);
        if (line.size() > kMaximumRecord || ++rows > kMaximumRows) throw Error::TooLarge;
        if (line.find_first_not_of(" \t\r") != std::string_view::npos) {
            auto row = Json::parse(line, nullptr, false);
            if (!row.is_object()) {
                if (journal && split == std::string_view::npos) break;
                throw Error::Invalid;
            }
            consume(row, line);
        }
        if (split == std::string_view::npos) break;
        bytes.remove_prefix(split + 1);
    }
}

void ValidateManifest(const Json& manifest) {
    const auto key = Text(manifest, "id");
    if (Number(manifest, "version") != 1 || key.size() != 32 ||
        key.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) throw Error::Invalid;
}

Archive ReadArchive(const Reader& reader, const std::filesystem::path& path) {
    reader.Check();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) throw Error::File;
    if (size > kMaximumFile) throw Error::TooLarge;
    const std::unique_ptr<std::FILE, decltype(&std::fclose)> file(
        _wfsopen(path.c_str(), L"rb", _SH_DENYNO), std::fclose);
    if (!file) throw Error::File;
    Archive result;
    if (_wcsicmp(path.extension().c_str(), L".partial") == 0) {
        std::string bytes(static_cast<std::size_t>(size), '\0');
        if (std::fread(bytes.data(), 1, bytes.size(), file.get()) != bytes.size()) throw Error::File;
        Rows(reader, bytes, [&](const Json& row, std::string_view line) {
            const auto kind = Text(row, "kind");
            if (result.manifest.is_null()) {
                if (kind != "header") throw Error::Invalid;
                ValidateManifest(row);
                result.manifest = row;
            } else if (kind == "summary") {
                if (Text(row, "id") != Text(result.manifest, "id")) throw Error::Invalid;
                result.manifest.update(row);
            } else {
                auto& destination = kind == "build" ? result.builds : result.events;
                destination.append(line);
                destination.push_back('\n');
            }
        }, true);
        if (!result.manifest.is_object()) throw Error::Invalid;
        result.manifest.erase("kind");
        result.manifest["partial"] = true;
    } else {
        Zip zip;
        if (!mz_zip_reader_init_cfile(&zip.value, file.get(), size, 0)) throw Error::Invalid;
        result.manifest = Json::parse(zip.Entry("manifest.json", kMaximumRecord), nullptr, false);
        if (!result.manifest.is_object()) throw Error::Invalid;
        ValidateManifest(result.manifest);
        result.events = zip.Entry("events.jsonl", kMaximumFile);
        reader.Check();
        result.builds = zip.Entry("builds.jsonl", kMaximumFile);
    }
    return result;
}

// Only identities explicitly present in the saved archive are attributed.
std::string Owner(const Json& actors, std::string id) {
    std::set<std::string> visited;
    while (!id.empty() && id != "0" && visited.insert(id).second) {
        const auto& actor = Field(actors, id);
        auto owner = Text(actor, "player");
        if (!owner.empty() && owner != "0") return owner;
        auto canonical = Text(actor, "canonical_id");
        if (!canonical.empty() && canonical != "0" && canonical != id) id = std::move(canonical);
        else id = Text(actor, "summoner_id");
    }
    return {};
}

std::string Actor(const Json& actors, const std::string& id) {
    if (id.empty() || id == "0") return {};
    const auto& actor = Field(actors, id);
    auto name = Text(actor, "custom_name");
    if (name.empty()) name = Text(actor, "name");
    return name.empty() ? id : name;
}

void Add(Total& dest, std::uint64_t value) {
    if (value > (std::numeric_limits<std::uint64_t>::max)() - dest.damage) throw Error::Invalid;
    dest.damage += value;
    ++dest.hits;
}

std::optional<double> RelativeTime(const Json& row, std::uint64_t start) {
    const auto time = Number(row, "time_ns").value_or(0);
    if (!start || time < start) return {};
    return static_cast<double>(time - start) / 1e9;
}

std::string Skill(const Json& row) {
    auto skill = Text(row, "execution_label");
    if (skill.empty()) skill = Text(row, "label");
    if (skill.empty()) skill = Text(row, "execution_skill");
    if (skill.empty() || skill == "0") skill = Text(row, "skill");
    if (skill.empty() || skill == "0") skill = Text(row, "buff_id");
    return skill == "0" ? std::string{} : skill;
}

enum class BuffOp { Gap, Baseline, Add, Change, Remove };
struct BuffEvent {
    std::uint64_t time{};
    BuffOp op{};
    std::string target, source, id, instance;
    std::uint64_t stacks{};
};

void ReadBuffEvent(std::vector<BuffEvent>& events, const Json& row, std::string_view kind,
                   std::uint64_t time, bool decoded) {
    if (!time) return;
    if (kind == "gap") { events.push_back({time, BuffOp::Gap}); return; }
    const auto route = Number(row, "route").value_or(0);
    if (!decoded && (kind == "buff_baseline" || route == 10705 || route == 10706)) return;
    const auto op = Text(row, "op");
    BuffOp operation;
    if (kind == "buff_baseline") operation = BuffOp::Baseline;
    else if (op == "BuffOpe_Del" || op == "BuffOpe_RemoteDel" || op == "2" || op == "12") operation = BuffOp::Remove;
    else if (op == "BuffOpe_Add" || op == "BuffOpe_RemoteAdd" || op == "1" || op == "10") operation = BuffOp::Add;
    else if (op == "BuffOpe_Chg" || op == "BuffOpe_Combine" || op == "3" || op == "7") operation = BuffOp::Change;
    else return;
    auto target = Text(row, "target"), instance = Text(row, "instance");
    if (target.empty() || target == "0" || instance.empty() || instance == "0") return;
    events.push_back({time, operation, std::move(target), Text(row, "source"), Text(row, "buff_id"),
                      std::move(instance), (std::max)(1ULL, Number(row, "stacks").value_or(1))});
}

using BuffKey = std::tuple<std::string, std::string, std::string>;
struct BuffInterval { std::uint64_t start{}, end{}, stacks{}; bool open_boundary{}; };

std::map<BuffKey, std::vector<BuffInterval>> BuffIntervals(
    const Reader& reader, std::vector<BuffEvent>& events, std::uint64_t start, std::uint64_t end) {
    std::map<std::pair<std::string, std::string>, BuffEvent> active;
    std::map<BuffKey, std::vector<BuffInterval>> ranges;
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    const auto close = [&](const BuffEvent& event, std::uint64_t timestamp, bool open) {
        const auto left = (std::max)(event.time, start), right = (std::min)(timestamp, end);
        if (right <= left) return;
        ranges[{event.target, event.source, event.id}].push_back(
            {left, right, event.stacks, open || event.op == BuffOp::Baseline || event.op == BuffOp::Change});
    };
    for (auto& event : events) {
        reader.Check();
        if (event.time > end) break;
        if (event.op == BuffOp::Gap) {
            for (const auto& [key, effect] : active) close(effect, event.time, true);
            active.clear();
            continue;
        }
        const auto key = std::pair{event.target, event.instance};
        if (const auto found = active.find(key); found != active.end()) {
            const auto& previous = found->second;
            if (event.id.empty() && event.op == BuffOp::Change) event.id = previous.id;
            if (event.source.empty() && event.op == BuffOp::Change) event.source = previous.source;
            close(previous, event.time, false);
            if (event.op == BuffOp::Change && event.id == previous.id) event.op = previous.op;
            active.erase(found);
        }
        if (event.op != BuffOp::Remove && !event.id.empty() && event.id != "0") active.emplace(key, std::move(event));
    }
    for (const auto& [key, effect] : active) close(effect, end, true);
    return ranges;
}

Encounter Analyze(const Reader& reader, const Json& manifest, const std::string& events,
                  const std::string& builds) {
    Encounter result;
    const auto& partial = Field(manifest, "partial");
    result.partial = Text(manifest, "reason").empty() || (partial.is_boolean() && partial.get<bool>());
    const bool target_policy = Text(manifest, "damage_policy") == "server_per_target";
    const auto start = Number(manifest, "start_ns").value_or(0);
    const auto archived_end = Number(manifest, "end_ns").value_or(0);
    std::uint64_t latest = start;
    auto actors = Field(manifest, "actors");
    if (!actors.is_object()) actors = Json::object();
    std::set<std::string> server_targets;
    bool unstamped_damage{};
    Rows(reader, events, [&](const Json& row, std::string_view) {
        const auto kind = Text(row, "kind");
        latest = (std::max)(latest, Number(row, "time_ns").value_or(0));
        if (kind == "actors" && result.partial) {
            const auto& patch = Field(row, "actors");
            if (patch.is_object()) actors.update(patch);
        } else if (kind == "hit" && Number(row, "route") == 11115) {
            server_targets.insert(Text(row, "target"));
        }
    });
    const auto end = archived_end > start ? archived_end : latest;
    const auto elapsed = start && end > start ? end - start : 0;
    if (elapsed) result.damage_curve.resize(40);
    std::vector<BuffEvent> buff_events;
    const auto& decoded_buffs = Field(manifest, "buff_ids_decoded");
    const bool buffs_decoded = decoded_buffs.is_boolean() && decoded_buffs.get<bool>();
    std::map<std::pair<bool, std::string>, Player> players;
    std::map<std::tuple<bool, std::string, std::string, std::string, std::string>, Detail> details;
    std::map<std::tuple<std::string, std::string, std::string>, Official> records;
    std::map<std::string, std::string> player_names;
    const auto& summary_actor_rows = Field(Field(manifest, "summary"), "actors");
    if (summary_actor_rows.is_array()) {
        for (const auto& row : summary_actor_rows) {
            const auto id = Text(row, "source_id");
            auto name = Text(row, "name");
            if (!id.empty() && id != "0" && !name.empty())
                player_names.insert_or_assign(id, std::move(name));
        }
    }
    Rows(reader, builds, [&](const Json& row, std::string_view) {
        if (Text(row, "kind") != "build") return;
        const auto& snapshots = Field(row, "players");
        const auto seconds = RelativeTime(row, start);
        if (!snapshots.is_object()) return;
        for (const auto& [player, build] : snapshots.items()) {
            reader.Check();
            auto name = Text(build, "name");
            if (!name.empty()) player_names.insert_or_assign(player, std::move(name));
            result.builds.push_back({seconds, player, build.dump(2)});
        }
    });
    const auto player_name = [&](const std::string& id) -> const std::string& {
        const auto found = player_names.find(id);
        return found == player_names.end() ? id : found->second;
    };
    for (auto& row : result.builds) row.player = player_name(row.player);

    Rows(reader, events, [&](const Json& row, std::string_view) {
        const auto kind = Text(row, "kind");
        const auto timestamp = Number(row, "time_ns").value_or(0);
        const auto source = Text(row, "source");
        const auto target = Text(row, "target");
        if (kind == "gap") ++result.gaps;
        if (kind == "hit") {
            const auto value = Number(row, "damage").value_or(0);
            if (!value) return;
            const auto route = Number(row, "route").value_or(0);
            const bool estimate = route == 10705 || route == 10706;
            if (estimate && server_targets.contains(target)) {
                if (target_policy) return;
                result.legacy_mixed_damage = true;
            }
            if (estimate) ++result.estimated_hits;
            unstamped_damage |= timestamp == 0;
            auto player = Owner(actors, source);
            const bool attributed = !player.empty();
            if (!attributed) player = source;
            const auto name = Actor(actors, source);
            auto& totals = players[{attributed, player}];
            totals.id = player;
            totals.name = attributed ? player_name(player) : name;
            totals.attributed = attributed;
            const auto skill = Skill(row);
            auto& detail = details[{attributed, player, source, skill, target}];
            detail.player = player;
            detail.player_name = totals.name;
            detail.attributed = attributed;
            detail.source = name;
            detail.skill = skill;
            detail.target = Actor(actors, target);
            Add(totals, value);
            Add(detail, value);
            Add(result, value);
            if (elapsed && timestamp >= start && timestamp <= end) {
                const auto index = static_cast<std::size_t>(static_cast<double>(timestamp - start) /
                    static_cast<double>(elapsed) * static_cast<double>(result.damage_curve.size()));
                result.damage_curve[(std::min)(index, result.damage_curve.size() - 1)] += value;
            }
        } else if (kind == "official") {
            const auto player = Text(row, "player_id");
            if (player.empty()) return;
            const auto total = Number(row, "sum_dmg");
            const auto boss = Number(row, "boss_dmg");
            if (total || boss) records[{player, {}, {}}] = {player_name(player), {}, total, boss, {}, {}};
            const auto& units = Field(row, "units");
            if (!units.is_array()) return;
            for (const auto& slot : units) {
                for (const auto key_name : {"hero_info", "kibo_info"}) {
                    const auto& unit = Field(slot, key_name);
                    if (!unit.is_object()) continue;
                    auto id = Text(unit, "guid");
                    if (id.empty() || id == "0") id = Text(unit, "config_id");
                    if (id.empty() || id == "0") continue;
                    auto name = Text(unit, "name");
                    if (name.empty()) name = id;
                    records[{player, key_name, id}] = {player_name(player), std::move(name), Number(unit, "dmg"),
                        Number(unit, "boss_dmg"), Number(unit, "heal"), Number(unit, "take_dmg")};
                }
            }
        } else if (kind == "action" || kind == "action_stop" || kind == "release" ||
                   kind == "swap" || kind == "death" || kind == "clear" || kind == "gap" ||
                   kind == "buff" || kind == "buff_baseline") {
            result.timeline.push_back({RelativeTime(row, start), kind, Actor(actors, source),
                                       Skill(row), Actor(actors, target)});
            if (kind == "buff" || kind == "buff_baseline" || kind == "gap")
                ReadBuffEvent(buff_events, row, kind, timestamp, buffs_decoded);
        }
    });
    if (unstamped_damage) result.damage_curve.clear();
    else if (elapsed) result.seconds = static_cast<double>(elapsed) / 1e9;
    if (elapsed) {
        for (auto& [key, items] : BuffIntervals(reader, buff_events, start, end)) {
            reader.Check();
            const auto& [target, source, id] = key;
            std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.start < b.start; });
            auto owner = Owner(actors, target);
            if (owner.empty()) owner = Owner(actors, source);
            Buff summary{id, player_name(owner), Actor(actors, target), Actor(actors, source)};
            auto cursor = start;
            std::uint64_t covered{};
            for (const auto& item : items) {
                const auto next = (std::max)(cursor, item.start);
                if (item.end > next) { covered += item.end - next; cursor = item.end; }
                summary.stacks = (std::max)(summary.stacks, item.stacks);
                summary.open_boundary |= item.open_boundary;
            }
            summary.seconds = static_cast<double>(covered) / 1e9;
            summary.percent = 100.0 * static_cast<double>(covered) / static_cast<double>(elapsed);
            result.buffs.push_back(std::move(summary));
        }
    }

    for (auto& [id, row] : players) result.players.push_back(std::move(row));
    for (auto& [id, row] : details) result.details.push_back(std::move(row));
    for (auto& [id, row] : records) result.official.push_back(std::move(row));
    const auto descending = [](const Total& a, const Total& b) { return a.damage > b.damage; };
    std::stable_sort(result.players.begin(), result.players.end(), descending);
    std::stable_sort(result.details.begin(), result.details.end(), descending);
    std::stable_sort(result.timeline.begin(), result.timeline.end(), [](const auto& a, const auto& b) {
        return a.seconds.value_or(std::numeric_limits<double>::infinity()) <
            b.seconds.value_or(std::numeric_limits<double>::infinity());
    });
    return result;
}
} // namespace

Result ReadEncounter(const std::filesystem::path& path, Cancelled cancelled, const void* user) {
    try {
        const Reader reader{cancelled, user};
        const auto archive = ReadArchive(reader, path);
        return {Error::None, Analyze(reader, archive.manifest, archive.events, archive.builds)};
    } catch (Error error) {
        return {error};
    } catch (const std::bad_alloc&) {
        return {Error::TooLarge};
    } catch (const Json::exception&) {
        return {Error::Invalid};
    }
}

Error ExportEncounter(const std::filesystem::path& source, const std::filesystem::path& output,
                      Cancelled cancelled, const void* user) {
    try {
        if (_wcsicmp(output.extension().c_str(), L".azurfight") != 0) return Error::Invalid;
        const Reader reader{cancelled, user};
        auto archive = ReadArchive(reader, source);
        archive.manifest.erase("pid");
        const auto manifest = archive.manifest.dump();
        auto temporary = output;
        temporary += L"." + std::to_wstring(std::random_device{}()) + L".tmp";
        const auto handle = CreateFileW(temporary.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr,
                                       CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return Error::File;
        const struct RemoveTemp {
            const std::filesystem::path& path;
            ~RemoveTemp() { DeleteFileW(path.c_str()); }
        } remove{temporary};
        const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_BINARY | _O_RDWR);
        if (fd < 0) { CloseHandle(handle); return Error::File; }
        std::unique_ptr<std::FILE, decltype(&std::fclose)> file(_fdopen(fd, "w+b"), std::fclose);
        if (!file) { _close(fd); return Error::File; }
        {
            struct ZipWriter {
                mz_zip_archive value{};
                ~ZipWriter() { if (value.m_pState) mz_zip_writer_end(&value); }
            } writer;
            if (!mz_zip_writer_init_cfile(&writer.value, file.get(), 0)) return Error::File;
            const auto add = [&](const char* name, const std::string& bytes) {
                reader.Check();
                return mz_zip_writer_add_mem(&writer.value, name, bytes.data(), bytes.size(), MZ_DEFAULT_LEVEL) != 0;
            };
            if (!add("manifest.json", manifest) || !add("events.jsonl", archive.events) ||
                !add("builds.jsonl", archive.builds) || !mz_zip_writer_finalize_archive(&writer.value)) return Error::File;
        }
        if (std::fflush(file.get()) != 0 || _commit(fd) != 0) return Error::File;
        // The file must close before an atomic same-directory rename on Windows.
        if (std::fclose(file.release()) != 0) return Error::File;
        reader.Check();
        if (!MoveFileExW(temporary.c_str(), output.c_str(), MOVEFILE_WRITE_THROUGH)) {
            const auto error = GetLastError();
            return error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS ? Error::Exists : Error::File;
        }
        return Error::None;
    } catch (Error error) {
        return error;
    } catch (const std::bad_alloc&) {
        return Error::TooLarge;
    } catch (const Json::exception&) {
        return Error::Invalid;
    } catch (...) {
        return Error::File;
    }
}

} // namespace damage_stats
