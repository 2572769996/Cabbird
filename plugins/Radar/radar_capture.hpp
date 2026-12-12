// SPDX-License-Identifier: AGPL-3.0-only
#pragma once

#include "radar_data.hpp"
#include "replay_catalog.hpp"

#include <istream>
#include <optional>
#include <set>
#include <utility>

namespace radar {
namespace capture {
// AzurPromilia_PacketParser stream v1 and the published mainland protobuf schema.
// This reader consumes saved capture files and does not connect to a capture provider.
[[noreturn]] inline void Invalid() { throw std::runtime_error("Radar capture contains an invalid frame"); }

inline std::uint64_t Varint(std::string_view& bytes) {
    std::uint64_t value{};
    for (unsigned shift = 0; shift <= 63 && !bytes.empty(); shift += 7) {
        const auto octet = static_cast<std::uint8_t>(bytes.front());
        bytes.remove_prefix(1);
        if (shift == 63 && octet > 1) break;
        value |= static_cast<std::uint64_t>(octet & 0x7f) << shift;
        if (octet < 0x80) return value;
    }
    Invalid();
}

class Message {
public:
    explicit Message(std::string_view bytes = {}) : bytes_(bytes) {}

    template<class Visit>
    void Fields(Visit visit) const {
        auto rest = bytes_;
        while (!rest.empty()) {
            const auto tag = Varint(rest);
            if (tag < 8 || tag > UINT32_MAX) Invalid();
            const auto field = static_cast<unsigned>(tag >> 3);
            const auto wire = static_cast<unsigned>(tag & 7);
            if (wire == 0) {
                visit(field, wire, Varint(rest), std::string_view{});
                continue;
            }
            if (wire != 1 && wire != 2 && wire != 5) Invalid();
            const auto size = wire == 2 ? Varint(rest) : wire == 1 ? 8U : 4U;
            if (size > rest.size()) Invalid();
            visit(field, wire, std::uint64_t{}, rest.substr(0, static_cast<std::size_t>(size)));
            rest.remove_prefix(static_cast<std::size_t>(size));
        }
    }

    std::optional<std::uint64_t> Number(unsigned key) const {
        std::optional<std::uint64_t> result;
        Fields([&](unsigned field, unsigned wire, auto number, auto) {
            if (field == key && wire == 0) result = number;
        });
        return result;
    }

    std::uint64_t Get(unsigned key) const { return Number(key).value_or(0); }

    std::optional<Message> Child(unsigned key) const {
        std::optional<Message> result;
        Each(key, [&](Message child) { result = child; });
        return result;
    }

    Message GetChild(unsigned key) const { return Child(key).value_or(Message{}); }

    template<class Visit>
    void Each(unsigned key, Visit visit) const {
        Fields([&](unsigned field, unsigned wire, auto, std::string_view bytes) {
            if (field == key && wire == 2) visit(Message(bytes));
        });
    }

    template<class Visit>
    void Numbers(unsigned key, Visit visit) const {
        Fields([&](unsigned field, unsigned wire, auto number, std::string_view bytes) {
            if (field != key) return;
            if (wire == 0) visit(number);
            if (wire == 2) while (!bytes.empty()) visit(Varint(bytes));
        });
    }

private:
    std::string_view bytes_;
};

using Point = std::array<double, 3>;

inline std::optional<Point> Position(std::optional<Message> message) {
    if (!message) return {};
    Point point{};
    for (unsigned axis = 0; axis < point.size(); ++axis) {
        const auto wire = message->Get(axis + 1);
        if (wire > UINT32_MAX) Invalid();
        const auto magnitude = static_cast<std::int64_t>(wire >> 1);
        // Packet positions are centimeters; the Cabbird radar consumes meters.
        point[axis] = static_cast<double>(wire & 1 ? -magnitude - 1 : magnitude) / 100.0;
    }
    return point;
}

struct Motion {
    std::optional<Point> point;
    std::uint64_t stamp{};

    void Update(std::optional<Point> next, std::uint64_t time = 0) {
        if (!next || (time && time < stamp)) return;
        point = next;
        if (time) stamp = time;
    }

    void Read(Message move) { Update(Position(move.Child(1)), move.Get(9)); }
};

struct Slot {
    std::uint64_t object{};
    std::uint32_t index{};
    auto operator<=>(const Slot&) const = default;
};

struct Unit {
    std::uint64_t id{}, agent{}, species{};
    CategoryId category{CategoryId::monster};
    Motion motion;
    std::uint32_t trait{};
    bool wild{};
};

template<std::size_t N>
inline const catalog::Mapping* Lookup(const catalog::Mapping (&rows)[N], std::uint64_t id) {
    if (!id) return nullptr;
    const auto it = std::lower_bound(std::begin(rows), std::end(rows), id,
        [](const auto& row, auto key) { return row.id < key; });
    return it != std::end(rows) && it->id == id ? it : nullptr;
}

inline void Identify(Unit& unit, std::uint64_t enemy, std::uint64_t pack) {
    const auto* type = Lookup(catalog::enemyPets, enemy);
    const auto* group = Lookup(catalog::packPets, pack);
    if (type || group) unit.species = (type ? type : group)->pet;
    if (pack) unit.wild = group && group->wild;
    else if (type) unit.wild = true;
}

template<std::size_t N>
inline std::uint32_t SlotSpecies(const catalog::Roster (&rows)[N], std::uint32_t scene,
                                std::uint64_t object, std::uint32_t index) {
    if (!object || object > UINT32_MAX) return 0;
    const auto key = std::pair{scene, static_cast<std::uint32_t>(object)};
    const auto it = std::lower_bound(std::begin(rows), std::end(rows), key, [](const auto& row, auto k) {
        return std::pair{row.scene, row.id} < k;
    });
    if (it == std::end(rows) || it->scene != scene || it->id != object) return 0;
    const auto* pets = catalog::pets + it->offset;
    if (index == UINT32_MAX && it->size &&
        std::all_of(pets, pets + it->size, [&](auto id) { return id == pets[0]; })) return pets[0];
    return index < it->size ? pets[index] : 0;
}

class World {
public:
    [[nodiscard]] std::int32_t SceneId() const { return scene_; }
    [[nodiscard]] std::uint32_t Epoch() const { return epoch_; }

    void Lose() {
        scene_ = 0;
        owner_ = line_ = local_ = pending_ = 0;
        ClearScene();
        marks_.clear();
    }

    bool Apply(unsigned direction, unsigned route, Message body) {
        if (direction == 1) {
            if (route == 9100) { pending_ = body.Get(1); search_ = false; return true; }
            if (route == 11073) return Move(body.GetChild(1), true);
            if (route == 11077) { const auto kind = body.Get(1); search_ = kind == 2 || kind == 3; }
            return false;
        }
        switch (route) {
            case 9103: return Map(body.GetChild(6), body);
            case 9104: return Map(body, Message{});
            case 9126: body.Each(4, [&](Message mark) { Mark(mark); }); break;
            case 10009:
                body.Each(1, [&](Message info) {
                    const auto alive = info.Get(6);
                    if (alive == 1 || alive == 2 || info.Number(3) == 0) Retire(info.Get(1));
                });
                break;
            case 10714: if (body.Get(2)) Retire(body.Get(1)); break;
            case 11052: Switch(body); break;
            case 11063: Appear(body); break;
            case 11064: case 11078: case 11149: body.Each(1, [&](Message object) { Appear(object); }); break;
            case 11065: body.Each(1, [&](Message object) { Disappear(object.Get(3)); }); break;
            case 11066: Disappear(body.Get(3)); break;
            case 11074: return Move(body.GetChild(1), false);
            case 11077:
                if (search_ && scene_ && !pending_) body.Each(1, [&](Message result) { Search(result); });
                search_ = false;
                break;
            default: return false;
        }
        return scene_ != 0;
    }

    Frame Snapshot(std::uint32_t ms) const {
        Frame frame;
        frame.ms = ms;
        frame.scene = scene_;
        frame.world_epoch = epoch_;
        const auto local = players_.find(local_);
        const auto origin = local == players_.end() ? outbound_.point : local->second.motion.point;
        frame.origin_known = origin.has_value();
        if (origin) frame.origin = *origin;
        const auto append = [&](Slot slot, const Unit& unit, bool estimate) {
            if (frame.targets.size() == Recording::kTargetLimit) return;
            const auto point = unit.motion.point.value_or(Point{});
            const auto label = unit.species ? unit.species : slot.object;
            frame.targets.push_back({unit.category, unit.id ? unit.id : slot.object, slot.index,
                point[0], point[1], point[2], "#" + std::to_string(label), estimate, !unit.motion.point, unit.trait,
                (unit.wild || unit.category == CategoryId::special) && unit.species <= UINT32_MAX ?
                    static_cast<std::uint32_t>(unit.species) : 0});
        };
        auto mark = marks_.lower_bound({scene_, {}});
        for (; mark != marks_.end() && mark->first.first == scene_; ++mark) {
            const auto slot = mark->first.second;
            const auto unit = units_.find(slot);
            if (!retired_.contains(slot) && (unit == units_.end() || !unit->second.motion.point))
                append(slot, mark->second, true);
        }
        for (const auto& [slot, unit] : units_) {
            if (unit.category == CategoryId::special && (unit.motion.point || !marks_.contains({scene_, slot})))
                append(slot, unit, false);
        }
        for (const auto& [id, player] : players_) {
            if (id != local_ && player.motion.point) append({id, 0}, player, false);
        }
        for (const auto& [slot, unit] : units_) {
            if (unit.category != CategoryId::special) append(slot, unit, false);
        }
        return frame;
    }

private:
    static constexpr std::size_t kWorldLimit = 16384;
    std::int32_t scene_{};
    std::uint32_t epoch_{};
    std::uint64_t owner_{}, line_{}, local_{}, pending_{}, control_{};
    bool search_{}, entered_{};
    Motion outbound_;
    std::map<std::uint64_t, Unit> players_;
    std::map<Slot, Unit> units_;
    std::map<std::uint64_t, Slot> entities_;
    std::set<Slot> retired_;
    std::map<std::pair<std::int32_t, Slot>, Unit> marks_;

    static std::uint32_t Trait(std::uint64_t kind) { return kind <= 5 ? static_cast<std::uint32_t>(kind) : 0; }

    void ClearScene() {
        ++epoch_;
        control_ = 0;
        outbound_ = {};
        search_ = false;
        entered_ = false;
        players_.clear();
        units_.clear();
        entities_.clear();
        retired_.clear();
    }

    bool Map(Message map, Message notify) {
        const auto inner = map.Get(2), outer = notify.Get(3);
        if (inner && outer && inner != outer) return false;
        const auto id = inner ? inner : outer;
        if (!id || id > INT32_MAX) return false;
        const auto entrant = notify.Get(5), command = notify.Get(1);
        const bool entered = command == 256 && entrant && (!local_ || local_ == entrant);
        if (scene_ && id != static_cast<std::uint64_t>(scene_) && !entered && id != pending_) return false;
        const auto owner = map.Number(1).value_or(notify.Get(2));
        const auto line = map.Number(13).value_or(notify.Get(14));
        const bool new_world = (owner_ && owner && owner_ != owner) || (line_ && line && line_ != line);
        const bool reentered = entered && entered_ && scene_ == static_cast<std::int32_t>(id);
        if (new_world) marks_.clear();
        else if (reentered)
            std::erase_if(marks_, [id](const auto& row) { return row.first.first == static_cast<std::int32_t>(id); });
        if (id != static_cast<std::uint64_t>(scene_) || new_world || reentered) ClearScene();
        scene_ = static_cast<std::int32_t>(id);
        if (owner) owner_ = owner;
        if (line) line_ = line;
        if (id == pending_) pending_ = 0;
        if (entered || (!local_ && entrant && command != 6)) local_ = entrant;
        entered_ |= entered;
        map.Each(4, [&](Message player) { Player(player.Get(1), player); });
        if (command == 6 && entrant != local_) players_.erase(entrant);
        map.Each(9, [&](Message object) {
            const auto object_id = object.Get(1);
            if (!object_id) return;
            if (object.Number(2) == 0 || object.Get(3)) { RemoveObject(object_id); return; }
            const auto expansion = object.GetChild(6);
            Group(object_id, expansion.GetChild(1), 1, object.Child(9));
            Group(object_id, expansion.GetChild(3), 3, object.Child(9));
        });
        map.Numbers(11, [&](auto id_to_remove) { RemoveObject(id_to_remove); });
        return true;
    }

    void Player(std::uint64_t id, Message body, std::uint64_t agent = 0) {
        if (!id || (players_.size() == kWorldLimit && !players_.contains(id))) return;
        auto& unit = players_[id];
        unit.category = CategoryId::player;
        if (agent) unit.agent = agent;
        if (const auto control = body.GetChild(8).Get(2)) unit.id = control;
        if (local_ == id && unit.id) control_ = unit.id;
        body.Each(2, [&](Message move) { unit.motion.Read(move); });
    }

    bool Move(Message message, bool outbound) {
        const auto scene = message.Get(2);
        if (!scene || scene > INT32_MAX) return false;
        if (scene != static_cast<std::uint64_t>(scene_)) {
            if (scene_ && (!outbound || scene != pending_)) return false;
            ClearScene();
            scene_ = static_cast<std::int32_t>(scene);
            if (scene == pending_) pending_ = 0;
        }
        std::uint64_t single{}, hero{};
        bool many = false, many_heroes = false;
        if (outbound && !control_) {
            message.Each(1, [&](Message move) {
                const auto id = move.Get(2);
                if (!id || !move.GetChild(1).Child(1)) return;
                if (single && single != id) many = true;
                single = id;
                if ((id >> 48) != 0x0100) return;
                if (hero && hero != id) many_heroes = true;
                hero = id;
            });
            if (hero && !many_heroes) control_ = hero;
            else if (!many && single >> 48 != 0x0200) control_ = single;
            for (const auto& [id, unit] : players_) {
                if (!local_ && control_ && unit.id == control_) { local_ = id; break; }
            }
        }
        message.Each(1, [&](Message item) {
            const auto id = item.Get(2);
            if (!id) return;
            const auto move = item.GetChild(1);
            if (id == control_) {
                if (local_) players_[local_].motion.Read(move);
                else outbound_.Read(move);
                return;
            }
            if (const auto slot = entities_.find(id); slot != entities_.end()) units_.at(slot->second).motion.Read(move);
            for (auto& [_, unit] : players_) {
                if (unit.id == id) { unit.motion.Read(move); break; }
            }
        });
        return true;
    }

    void Switch(Message body) {
        const auto id = body.Get(3), previous = body.Get(2);
        if (!id) return;
        const auto player = body.GetChild(6).Get(1);
        if ((player && player == local_) || (control_ && previous == control_)) {
            control_ = id;
            if (local_) { players_[local_].id = id; players_[local_].motion.Update(Position(body.Child(4))); }
            else outbound_.Update(Position(body.Child(4)));
        } else if (player && scene_) {
            Player(player, body.GetChild(6).GetChild(2));
            if (const auto unit = players_.find(player); unit != players_.end()) {
                unit->second.id = id;
                unit->second.motion.Update(Position(body.Child(4)));
            }
        }
    }

    Unit* Put(Slot slot, std::uint64_t unit_id) {
        if ((units_.size() == kWorldLimit && !units_.contains(slot)) || retired_.contains(slot)) return nullptr;
        if (unit_id) {
            if (const auto old = entities_.find(unit_id); old != entities_.end() && old->second != slot) units_.erase(old->second);
        }
        auto& unit = units_[slot];
        if (unit_id && unit.id != unit_id) {
            if (unit.id) entities_.erase(unit.id);
            unit.id = unit_id;
            entities_[unit_id] = slot;
        }
        return &unit;
    }

    void Group(std::uint64_t object, Message group, unsigned base, std::optional<Message> anchor) {
        std::vector<std::uint64_t> indices;
        group.Numbers(base + 1, [&](auto index) { if (indices.size() < kWorldLimit) indices.push_back(index); });
        const auto special_index = group.Get(base + 2);
        const auto special_kind = Trait(group.Get(base + 3));
        unsigned selections{};
        std::uint64_t chosen{};
        if (base == 3) group.Each(1, [&](Message row) {
            ++selections;
            if (!row.Get(1)) chosen = row.Get(2);
        });
        const auto fallback = [&](Slot slot) -> std::uint32_t {
            if (base == 1) return SlotSpecies(catalog::fixedSlots, scene_, slot.object, slot.index);
            return selections == 1 ? SlotSpecies(catalog::randomGroupSlots, 0, chosen, slot.index) : 0;
        };
        std::size_t count{};
        group.Each(base, [&](Message) { ++count; });
        const bool matched_roster = indices.size() == count;
        std::size_t order = 0;
        group.Each(base, [&](Message monster) {
            const auto key = monster.Child(6);
            const auto number = order++;
            if (!key && !matched_roster) return;
            const auto index = key ? key->Get(2) : indices[number];
            const auto key_object = key ? key->Get(1) : 0;
            const auto object_id = key_object ? key_object : object;
            const auto id = monster.Get(1);
            if (index > UINT32_MAX) return;
            const Slot slot{object_id, static_cast<std::uint32_t>(index)};
            auto* unit = Put(slot, id);
            if (!unit) return;
            if (monster.Number(9) == 0) { Retire(id); return; }
            Identify(*unit, monster.Get(4), monster.Get(7));
            const auto marked = marks_.find({scene_, slot});
            if (const auto trait = Trait(monster.Get(14))) unit->trait = trait;
            else if (special_kind && object_id == object && index == special_index) unit->trait = special_kind;
            else if (marked != marks_.end()) unit->trait = marked->second.trait;
            if (unit->trait || marked != marks_.end()) unit->category = CategoryId::special;
            if (!unit->species && marked != marks_.end()) unit->species = marked->second.species;
            if (!unit->species && unit->trait && !monster.Get(4)) unit->species = fallback(slot);
            unit->motion.Read(monster.GetChild(13));
            if (!unit->motion.point && unit->trait) PutMark(scene_, slot, unit->species, Position(anchor), unit->trait);
        });
        if (!special_kind || special_index > UINT32_MAX ||
            (!indices.empty() && std::ranges::find(indices, special_index) == indices.end())) return;
        const Slot slot{object, static_cast<std::uint32_t>(special_index)};
        if (retired_.contains(slot)) return;
        if (const auto unit = units_.find(slot); unit != units_.end()) {
            unit->second.category = CategoryId::special;
            if (!unit->second.trait) unit->second.trait = special_kind;
        } else {
            const auto known = marks_.find({scene_, slot});
            PutMark(scene_, slot, known != marks_.end() && known->second.species ? 0 : fallback(slot),
                    Position(anchor), special_kind);
        }
    }

    void Appear(Message body) {
        if (!scene_) return;
        const auto agent = body.Get(4);
        const auto player = body.GetChild(7);
        const auto info = player.GetChild(2);
        Player(player.Number(1).value_or(info.Get(1)), info, agent);
        const auto object = body.GetChild(6);
        const auto object_id = object.Get(1), type = object.Get(2);
        if (!object_id) return;
        object.Each(3, [&](Message item) {
            const auto data = item.GetChild(2);
            const auto id = data.Get(1), index = item.Get(1);
            if (!id || index > UINT32_MAX) return;
            const Slot slot{object_id, static_cast<std::uint32_t>(index)};
            auto* unit = Put(slot, id);
            if (!unit) return;
            const auto base = data.GetChild(9);
            if (base.Number(2) == 0) { Retire(id); return; }
            unit->agent = agent;
            Identify(*unit, 0, data.GetChild(10).Get(4));
            if (const auto mark = marks_.find({scene_, slot}); mark != marks_.end()) {
                unit->category = CategoryId::special;
                if (!unit->species) unit->species = mark->second.species;
                if (!unit->trait) unit->trait = mark->second.trait;
            }
            else if (unit->category != CategoryId::special && (type == 6 || type == 26 || type == 29))
                unit->category = CategoryId::world;
            unit->motion.Read(base.GetChild(4));
        });
    }

    void RemoveObject(std::uint64_t id) {
        auto it = units_.lower_bound({id, 0});
        while (it != units_.end() && it->first.object == id) {
            retired_.insert(it->first);
            entities_.erase(it->second.id);
            it = units_.erase(it);
        }
        auto mark = marks_.lower_bound({scene_, {id, 0}});
        while (mark != marks_.end() && mark->first.first == scene_ && mark->first.second.object == id) {
            retired_.insert(mark->first.second);
            mark = marks_.erase(mark);
        }
    }

    void Retire(std::uint64_t id) {
        if (!id) return;
        auto entity = entities_.find(id);
        if (entity == entities_.end()) {
            const auto unit = std::find_if(units_.begin(), units_.end(), [id](const auto& item) { return item.second.agent == id; });
            if (unit == units_.end() || std::any_of(std::next(unit), units_.end(),
                    [id](const auto& item) { return item.second.agent == id; })) return;
            entity = entities_.find(unit->second.id);
            if (entity == entities_.end()) return;
        }
        const auto slot = entity->second;
        retired_.insert(slot);
        units_.erase(slot);
        marks_.erase({scene_, slot});
        marks_.erase({scene_, {slot.object, UINT32_MAX}});
        entities_.erase(entity);
    }

    void Disappear(std::uint64_t agent) {
        if (!agent) return;
        std::erase_if(players_, [&](const auto& item) { return item.first != local_ && item.second.agent == agent; });
        std::erase_if(units_, [&](const auto& item) {
            const auto& [slot, unit] = item;
            if (unit.agent != agent && (unit.agent || unit.id != agent)) return false;
            if (unit.category == CategoryId::special && unit.motion.point)
                PutMark(scene_, slot, unit.species, unit.motion.point, unit.trait);
            entities_.erase(unit.id);
            return true;
        });
    }

    void PutMark(std::int32_t scene, Slot slot, std::uint64_t species, std::optional<Point> point, std::uint32_t trait) {
        const auto key = std::pair{scene, slot};
        if (marks_.size() == kWorldLimit && !marks_.contains(key)) return;
        auto& mark = marks_[key];
        mark.category = CategoryId::special;
        if (species) mark.species = species;
        if (trait) mark.trait = trait;
        mark.motion.Update(point);
    }

    void Mark(Message mark) {
        const auto scene = mark.Get(1), object = mark.Get(2), index = mark.Get(5);
        if (!scene || scene > INT32_MAX || !object || index > UINT32_MAX) return;
        const Slot slot{object, static_cast<std::uint32_t>(index)};
        const auto trait = Trait(mark.Get(3));
        if (scene == static_cast<std::uint64_t>(scene_)) {
            if (retired_.contains(slot)) return;
            if (const auto known = units_.find(slot); known != units_.end()) {
                known->second.category = CategoryId::special;
                if (!known->second.species) known->second.species = mark.Get(9);
                if (trait) known->second.trait = trait;
            }
            marks_.erase({scene_, {object, UINT32_MAX}});
        }
        PutMark(static_cast<std::int32_t>(scene), slot, mark.Get(9), Position(mark.Child(10)), trait);
    }

    void Search(Message result) {
        const auto object = result.Get(1), kind = result.Get(3);
        const auto trait = Trait(result.Get(4));
        if (!object || (kind && kind != 2) || !trait) return;
        const auto retired = retired_.lower_bound({object, 0});
        if (retired != retired_.end() && retired->object == object) return;
        std::set<Slot> known;
        for (auto it = units_.lower_bound({object, 0}); it != units_.end() && it->first.object == object; ++it)
            if (it->second.category == CategoryId::special) known.insert(it->first);
        for (auto it = marks_.lower_bound({scene_, {object, 0}});
             it != marks_.end() && it->first.first == scene_ && it->first.second.object == object; ++it)
            if (it->first.second.index != UINT32_MAX) known.insert(it->first.second);
        if (known.size() > 1) return;
        const auto point = Position(result.Child(2));
        if (!point && known.empty()) return;
        const auto slot = known.empty() ? Slot{object, UINT32_MAX} : *known.begin();
        const auto pet = result.Get(5);
        PutMark(scene_, slot, pet ? pet : SlotSpecies(catalog::fixedSlots, scene_, object, slot.index), point, trait);
    }
};

inline std::uint64_t LE(std::string_view bytes) {
    std::uint64_t value{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        value |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(bytes[i])) << (8 * i);
    return value;
}
} // namespace capture

inline Recording ReadPacketCapture(std::istream& stream) {
    constexpr std::size_t header_size = 32, body_limit = 8U << 20, file_limit = 128U << 20;
    capture::World world;
    Recording replay;
    std::array<char, header_size> header{};
    std::string body;
    std::optional<std::uint64_t> first;
    std::uint64_t previous{};
    std::uint32_t time{}, spacing{};
    std::size_t read{};
    bool found_world{}, lost{};
    const auto sample = [&](bool force) {
        auto& frames = replay.frames;
        if (!frames.empty() && frames.back().ms == time) { frames.back() = world.Snapshot(time); return; }
        if (!force && !frames.empty() && time - frames.back().ms < spacing) return;
        if (frames.size() == Recording::kFrameLimit) {
            auto epoch = frames.front().world_epoch;
            std::size_t kept = 1;
            for (std::size_t i = 1; i < frames.size(); ++i) {
                const bool transition = epoch != frames[i].world_epoch;
                epoch = frames[i].world_epoch;
                if (!transition && i % 2 != 0) continue;
                if (kept != i) frames[kept] = std::move(frames[i]);
                ++kept;
            }
            if (kept == frames.size()) frames.erase(std::next(frames.begin()));
            else frames.resize(kept);
            spacing = spacing ? std::min(spacing, UINT32_MAX / 2) * 2 : 100;
        }
        frames.push_back(world.Snapshot(time));
    };
    while (stream.read(header.data(), header.size()) || stream.gcount()) {
        if (stream.gcount() != header_size) capture::Invalid();
        const auto bytes = std::string_view(header.data(), header.size());
        const auto size = capture::LE(bytes.substr(0, 4)), sequence = capture::LE(bytes.substr(8, 8));
        const auto stamp = capture::LE(bytes.substr(16, 8));
        const auto route = static_cast<unsigned>(capture::LE(bytes.substr(24, 4)));
        const auto kind = static_cast<unsigned>(bytes[6]), direction = static_cast<unsigned>(bytes[7]);
        if (size < header_size || size > header_size + body_limit || capture::LE(bytes.substr(4, 2)) != 1 ||
                capture::LE(bytes.substr(28, 4)) || size > file_limit - read) capture::Invalid();
        read += static_cast<std::size_t>(size);
        if (kind == 1) {
            if ((direction != 1 && direction != 2) || !route || sequence <= previous) capture::Invalid();
            if (sequence - previous > 1) lost = true;
            previous = sequence;
            body.resize(static_cast<std::size_t>(size) - header_size);
            if (!stream.read(body.data(), static_cast<std::streamsize>(body.size()))) capture::Invalid();
            if (!first) first = stamp;
            if (stamp >= *first) time = std::max(time, static_cast<std::uint32_t>(
                std::min<std::uint64_t>((stamp - *first) / 1000000, UINT32_MAX - 1)));
            const bool discontinuity = std::exchange(lost, false);
            const auto previous_epoch = world.Epoch();
            if (discontinuity) { world.Lose(); replay.incomplete = true; }
            const bool changed = world.Apply(direction, route, capture::Message(body));
            found_world |= changed && world.SceneId() != 0;
            if (changed || discontinuity) sample(previous_epoch != world.Epoch());
        } else if (kind == 2 || kind == 3) {
            if (size != header_size || direction || route || stamp || (kind == 3 ? sequence != 0 : sequence < previous))
                capture::Invalid();
            if (kind == 3) lost = true;
            else if (sequence > previous) { lost = true; previous = sequence; }
        } else capture::Invalid();
    }
    if (stream.bad() || !found_world) capture::Invalid();
    if (lost) {
        replay.incomplete = true;
        world.Lose();
        // Loss notices have no timestamp. Keep the last observed packet selectable.
        ++time;
    }
    sample(true);
    return replay;
}
} // namespace radar
