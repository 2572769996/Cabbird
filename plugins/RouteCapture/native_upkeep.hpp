// Release and card crafting for the route plugin, executed natively.
//
// The rules are the ones the Lua state machine carried, kept rule for rule:
//   * only pets that entered the warehouse after this run began are candidates;
//   * a pet is kept when it is locked, marked not releasable by the game, special
//     (flash / colour / astral), a rare species, bound to a character, at work
//     (homestead / ranch / display stand / mount wheel), fed a fruit, or has any
//     aptitude of S or above;
//   * a pet whose aptitude has not been read yet waits instead of being released;
//   * one group of at most ten is sent at a time and only one request is in flight;
//   * the reward window the game shows after a release is muted while the request
//     is in flight and for a moment after it.
#pragma once

#include "cabbird/plugin_support/native_reply.hpp"
#include "cabbird/plugin_support/native_runtime.hpp"
#include "cabbird/plugin_support/xlua_values.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace route_capture {

// Why a pet is not released. An empty key means it may be released.
struct KeepReason {
    std::string_view key;      // locale key for the reason
    std::string_view english;  // English fallback for the locale key
    bool waits{};              // the data is not there yet, so decide on a later pass
};

struct Kept {
    std::string name;
    std::string_view key;
    std::string_view english;
};

class Upkeep final {
public:
    using Clock = std::chrono::steady_clock;
    using Runtime = cabbird::plugins::native::Runtime;
    using Object = cabbird::plugins::native::Object;
    using Values = cabbird::plugins::xlua::Values;

    static constexpr std::size_t kGroup = 10;
    static constexpr double kSettleSeconds = 2.0;
    static constexpr double kAptitudeWaitSeconds = 30.0;
    static constexpr double kTimeoutSeconds = 10.0;
    static constexpr int kTries = 3;
    static constexpr int kSRank = 7;
    static constexpr int kRareMin = 8;
    static constexpr double kRewardMuteSeconds = 2.0;
    static constexpr double kCraftGapSeconds = 5.0;
    static constexpr double kCraftTimeoutSeconds = 8.0;

    // One pet as the game describes it, reduced to what the rules read.
    struct Pet {
        std::uint64_t guid{};
        std::int64_t petId{};
        std::string name;
        bool locked{}, notReleasable{}, special{}, bound{}, atWork{}, fedFruit{};
        int bestAptitude{};
        bool aptitudeRead{};
    };

    // What a pass decided, for the log and for the preview.
    struct Outcome {
        std::vector<std::uint64_t> release;                          // guids decided for release
        std::vector<Kept> kept;
        std::size_t waiting{};
        std::size_t crafted{};
        std::string note_key;        // empty when there is nothing to say
        std::string note_english;
        std::vector<std::string> note_args;
        bool busy{};                 // more work remains for a later pass
    };

    void Begin(Values& x) {
        baseline_.clear();
        for (const auto& pet : Read(x)) baseline_.insert(pet.guid);
        started_ = true;
        kept_.clear(); seen_.clear(); tries_.clear(); names_.clear();
        group_ = kGroup; inflight_ = false; craft_inflight_ = false;
        released_ = crafted_ = 0;
        next_release_ = next_craft_ = {};
    }
    bool Started() const noexcept { return started_; }

    // A pass over the warehouse. `dry_run` decides and reports without sending anything.
    Outcome Step(Runtime& r, Values& x, bool want_release, bool want_craft,
                 std::int64_t craft_item, int craft_below, bool dry_run, Clock::time_point now) {
        Outcome out;
        if (!started_) Begin(x);
        if (want_release) StepRelease(r, x, dry_run, now, out);
        if (want_craft) StepCraft(r, x, craft_item, craft_below, dry_run, now, out);
        out.busy = inflight_ || craft_inflight_ || out.waiting > 0;
        return out;
    }

    // True while a release request has not been answered, and for a moment after it.
    bool Muting(Clock::time_point now) const noexcept { return inflight_ || now < mute_until_; }
    bool ReleaseBusy() const noexcept { return inflight_; }
    std::uint64_t Released() const noexcept { return released_; }
    std::uint64_t Crafted() const noexcept { return crafted_; }
    std::size_t GroupSize() const noexcept { return group_; }

    bool ReleaseHandles(const CabbirdIl2CppServiceV2* service) noexcept { return inbox_.Release(service); }
    void Reset() noexcept {
        baseline_.clear(); kept_.clear(); seen_.clear(); tries_.clear(); names_.clear();
        inflight_ = craft_inflight_ = false; started_ = false;
        released_ = crafted_ = 0;
        mute_until_ = {};
    }

private:
    // ---- Value readers that never throw, matching the Lua `tonumber(x) or 0` / `x == true` rules.
    static std::string Kind(Values& x, Object* value) {
        if (!value) return {};
        try { return x.Type(value); } catch (...) { return {}; }
    }
    static bool Flag(Values& x, Object* value) {
        if (!value) return false;
        const auto type = Kind(x, value);
        try {
            if (type == "System.Boolean") return x.Boolean(value);
            if (type == "System.String") { const auto text = x.Text(value); return text == "true" || text == "1"; }
            if (!type.empty()) return x.Number(value) != 0;
        } catch (...) {}
        return false;
    }
    static double Num(Values& x, Object* value) {
        if (!value) return 0;
        try { return x.Number(value); } catch (...) {}
        try {
            if (Kind(x, value) == "System.String") return std::stod(x.Text(value));
        } catch (...) {}
        return 0;
    }
    static std::uint64_t Int(Values& x, Object* value) {
        if (!value) return 0;
        try { return x.Integer(value); } catch (...) {}
        return 0;
    }
    static std::string Str(Values& x, Object* value) {
        if (!value) return {};
        try { if (Kind(x, value) == "System.String") return x.Text(value); } catch (...) {}
        try { return std::to_string(static_cast<long long>(x.Number(value))); } catch (...) {}
        return {};
    }
    // The Lua rule: `p.hero_id ~= nil and tostring(p.hero_id) ~= "0"`.
    static bool Bound(Values& x, Object* value) {
        if (!value) return false;
        const auto type = Kind(x, value);
        try {
            if (type == "System.String") return x.Text(value) != "0";
            if (type == "System.Boolean") return x.Boolean(value);
            if (!type.empty()) return x.Number(value) != 0;
        } catch (...) {}
        return false;
    }
    // A field of a Lua table entry.
    static Object* Field(Values& x, Object* entry, std::string_view name) {
        if (!entry || !x.IsTable(entry)) return nullptr;
        try { return x.Get(entry, name); } catch (...) { return nullptr; }
    }
    // The Lua rule: `store[fn](store, p)` returns true.
    static bool StoreFlag(Values& x, Object* store, Object* pet, std::initializer_list<std::string_view> names) {
        if (!store || !x.IsTable(store)) return false;
        for (const auto name : names) {
            try {
                if (!x.IsFunction(x.Get(store, name))) continue;
                const auto values = x.CallMethod(store, name, {pet});
                if (values.empty() || !values.front()) continue;
                if (Kind(x, values.front()) == "System.Boolean" && x.Boolean(values.front())) return true;
            } catch (...) {}
        }
        return false;
    }

    static std::vector<Pet> Read(Values& x) {
        std::vector<Pet> pets;
        auto* store = x.GetGlobal("L_PetStore");
        if (!store || !x.IsTable(store)) return pets;
        std::vector<Object*> values;
        try { values = x.CallMethod(store, "getPetList"); } catch (...) { return pets; }
        if (values.empty() || !values.front() || !x.IsTable(values.front())) return pets;
        auto* list = values.front();
        for (auto* key : x.Keys(list)) {
            auto* entry = x.Get(list, key);
            if (!entry || !x.IsTable(entry)) continue;
            Pet pet;
            pet.guid = Int(x, Field(x, entry, "guid"));
            if (!pet.guid) continue;
            pet.petId = static_cast<std::int64_t>(Int(x, Field(x, entry, "petId")));
            if (pet.petId <= 0) pet.petId = static_cast<std::int64_t>(Int(x, Field(x, entry, "id")));
            pet.name = Str(x, Field(x, entry, "pet_name"));
            pet.locked = Flag(x, Field(x, entry, "is_lock"));
            pet.notReleasable = Flag(x, Field(x, entry, "canNotRelease"));
            pet.special = Num(x, Field(x, entry, "special")) > 0 || Num(x, Field(x, entry, "color")) > 0;
            if (!pet.special) pet.special = StoreFlag(x, store, entry, {"getIsFlash", "getIsColor", "getIsSpecial"});
            pet.bound = Bound(x, Field(x, entry, "hero_id"));
            pet.atWork = Num(x, Field(x, entry, "work_status")) != 0 || Num(x, Field(x, entry, "work_build")) != 0 ||
                Num(x, Field(x, entry, "show_build_guid")) != 0 || Num(x, Field(x, entry, "roulette_pos")) != 0;
            if (auto* aptitudes = Field(x, entry, "comprehension"); aptitudes && x.IsTable(aptitudes)) {
                std::size_t count{};
                for (auto* aptitude_key : x.Keys(aptitudes)) {
                    auto* aptitude = x.Get(aptitudes, aptitude_key);
                    if (!aptitude || !x.IsTable(aptitude)) continue;
                    ++count;
                    if (Flag(x, Field(x, aptitude, "feed_fruit"))) pet.fedFruit = true;
                    const auto level = Num(x, Field(x, aptitude, "level"));
                    const auto initial = Num(x, Field(x, aptitude, "init_level"));
                    pet.bestAptitude = std::max(pet.bestAptitude,
                        static_cast<int>(std::max(level, initial)));
                }
                pet.aptitudeRead = count > 0;
            }
            pets.push_back(std::move(pet));
        }
        return pets;
    }

    // The rules, in the order the Lua state machine applied them.
    static KeepReason Decide(const Pet& pet, bool rare) {
        if (pet.locked) return {"upkeep.keep.locked", "Locked", false};
        if (pet.notReleasable) return {"upkeep.keep.not_releasable", "The game marks it as not releasable", false};
        if (pet.special) return {"upkeep.keep.special", "Flash / colour variant / astral", false};
        if (rare) return {"upkeep.keep.rare", "Rare species", false};
        if (pet.bound) return {"upkeep.keep.bound", "Bound to a character", false};
        if (pet.atWork) return {"upkeep.keep.at_work", "At work", false};
        if (pet.fedFruit) return {"upkeep.keep.fed_fruit", "Fed a fruit", false};
        if (!pet.aptitudeRead) return {"upkeep.keep.aptitude_pending", "Aptitude not read yet", true};
        if (pet.bestAptitude >= kSRank) return {"upkeep.keep.high_aptitude", "Has an aptitude of S or above", false};
        return {};
    }

    bool Rare(Runtime& r, std::int64_t petId) {
        if (petId <= 0) return false;
        const auto cached = rare_.find(petId);
        if (cached != rare_.end()) return cached->second;
        auto id = static_cast<std::int32_t>(petId);
        bool silent = false;
        bool rare = false;
        try {
            auto* row = r.Invoke(r.Method("Azur.Gameplay.Table.TDPetTable", "GetData", "Azur.Gameplay.Table.TDPet",
                {"System.Int32", "System.Boolean"}, true), nullptr, {&id, &silent});
            rare = row && r.Value<std::int32_t>(r.Invoke(r.Method("Azur.Gameplay.Table.TDPet", "get_petrare",
                "System.Int32"), row)) >= kRareMin;
        } catch (...) { rare = false; }
        rare_.emplace(petId, rare);
        return rare;
    }

    void Note(Outcome& out, std::string_view key, std::string_view english, std::vector<std::string> args = {}) {
        out.note_key = std::string(key);
        out.note_english = std::string(english);
        out.note_args = std::move(args);
    }

    void StepRelease(Runtime& r, Values& x, bool dry_run, Clock::time_point now, Outcome& out) {
        if (inflight_) {
            if (const auto reply = inbox_.Poll(r)) {
                inflight_ = false;
                mute_until_ = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kRewardMuteSeconds));
                if (reply->code == 0) {
                    released_ += flight_.size();
                    Note(out, "upkeep.note.released", "Released {0} kibo", {std::to_string(flight_.size())});
                } else if (reply->code == 10557 && group_ > 1) {
                    // The server takes fewer at once: halve the group and let the pets be tried again.
                    group_ = std::max<std::size_t>(1, group_ / 2);
                    for (const auto guid : flight_) --tries_[guid];
                    Note(out, "upkeep.note.group_reduced", "The server takes fewer at once; now {0} per group",
                         {std::to_string(group_)});
                } else {
                    Note(out, "upkeep.note.rejected", "Release rejected (error {0}); retrying later",
                         {std::to_string(reply->code)});
                }
                inbox_.Reset(r);
                flight_.clear();
            } else if (now - sent_at_ < std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kTimeoutSeconds))) {
                return;
            } else {
                inflight_ = false;
                inbox_.Reset(r);
                flight_.clear();
                Note(out, "upkeep.note.timeout", "No answer to the release request in 10 seconds; retrying later");
            }
        }
        if (now < next_release_) return;
        next_release_ = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0));
        std::vector<Pet> group;
        for (const auto& pet : Read(x)) {
            if (baseline_.contains(pet.guid) || kept_.contains(pet.guid)) continue;
            if (tries_[pet.guid] >= kTries) continue;
            const auto first = seen_.try_emplace(pet.guid, now).first->second;
            const auto age = std::chrono::duration<double>(now - first).count();
            if (age < kSettleSeconds) { ++out.waiting; continue; }
            const auto reason = Decide(pet, Rare(r, pet.petId));
            if (reason.waits && age < kAptitudeWaitSeconds) { ++out.waiting; continue; }
            if (!reason.key.empty()) {
                kept_.emplace(pet.guid, std::string(reason.key));
                out.kept.push_back({pet.name.empty() ? std::to_string(pet.guid) : pet.name, reason.key, reason.english});
                continue;
            }
            if (group.size() < group_) {
                group.push_back(pet);
                names_[pet.guid] = pet.name.empty() ? std::to_string(pet.guid) : pet.name;
            } else {
                ++out.waiting;
            }
        }
        if (group.empty()) return;
        out.release.reserve(group.size());
        for (const auto& pet : group) out.release.push_back(pet.guid);
        if (dry_run) {
            Note(out, "upkeep.preview.release", "Would release {0} kibo", {std::to_string(group.size())});
            return;
        }
        auto* manager = r.Invoke(r.Method("Lens.Gameplay.Modules.Azur.AzurWorld", "get_petMgr",
            "Lens.Gameplay.Modules.Azur.PetManager", {}, true));
        if (!manager) {
            Note(out, "upkeep.note.no_manager", "The game's kibo manager is unavailable, so nothing was released");
            return;
        }
        // The game reads the group as an array: integer keys from one, UInt64 pet ids.
        auto* table = x.NewTable();
        for (std::size_t index = 0; index < group.size(); ++index)
            x.Set(table, x.Box(static_cast<std::int32_t>(index + 1)), x.Box(group[index].guid));
        for (const auto& pet : group) ++tries_[pet.guid];
        inbox_.Create(r);
        flight_.clear();
        for (const auto& pet : group) flight_.push_back(pet.guid);
        inflight_ = true;
        sent_at_ = now;
        try {
            r.Invoke(r.Method("Lens.Gameplay.Modules.Azur.PetManager", "ReqRemovePet", "System.Void",
                {"XLua.LuaTable", "Azur.Gameplay.Core.Net.OnNetMsgCallback"}), manager, {table, inbox_.Callback(r)});
        } catch (...) {
            inflight_ = false;
            inbox_.Reset(r);
            flight_.clear();
            Note(out, "upkeep.note.send_failed", "The release request could not be sent");
        }
    }

    // Call a function of a Lua global table, exactly as the Lua state machine did.
    static std::vector<Object*> LuaCall(Values& x, Object* table, std::string_view name,
                                        std::initializer_list<Object*> arguments) {
        if (!table || !x.IsTable(table)) return {};
        try {
            if (!x.IsFunction(x.Get(table, name))) return {};
            return x.CallMethod(table, name, arguments);
        } catch (...) { return {}; }
    }
    static double LuaNumber(Values& x, const std::vector<Object*>& values) {
        return values.empty() ? 0 : Num(x, values.front());
    }
    static bool LuaFlag(Values& x, const std::vector<Object*>& values) {
        return !values.empty() && Flag(x, values.front());
    }

    void StepCraft(Runtime& r, Values& x, std::int64_t item, int goal, bool dry_run,
                   Clock::time_point now, Outcome& out) {
        if (craft_inflight_) {
            if (now - craft_sent_at_ < std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kCraftTimeoutSeconds)))
                return;
            craft_inflight_ = false;
        }
        if (now < next_craft_) return;
        next_craft_ = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(kCraftGapSeconds));
        if (item <= 0 || goal <= 0) return;
        auto* bag = r.Invoke(r.Method("Lens.Gameplay.Modules.Azur.AzurWorld", "get_BagMgr",
            "Azur.Gameplay.PlayerModule.BagManager", {}, true));
        if (!bag) return;
        auto id = static_cast<std::int32_t>(item);
        double have = 0;
        try {
            have = r.Value<std::int32_t>(r.Invoke(r.Method(r.Api().v1.il2cpp_object_get_class(bag),
                "getItemNumByItemId", "System.Int32", {"System.Int32"}), bag, {&id}));
        } catch (...) { return; }
        if (have >= goal) { craft_warned_ = false; return; }
        auto* manager = x.GetGlobal("L_ProductManager");
        auto* store = x.GetGlobal("L_ProductStore");
        if (!manager || !store || !x.IsTable(manager) || !x.IsTable(store)) return;

        // The quick-production entry for this card: its product id and whether the recipe is unlocked.
        std::int64_t product_id{};
        bool locked = true;
        bool found = false;
        if (const auto list = LuaCall(x, manager, "getQuickProductDataList", {}); !list.empty() && list.front()) {
            auto* entries = list.front();
            if (x.IsTable(entries)) {
                for (auto* key : x.Keys(entries)) {
                    auto* entry = x.Get(entries, key);
                    if (!entry) continue;
                    const auto entry_item = static_cast<std::int64_t>(Int(x, Field(x, entry, "itemId")));
                    const auto entry_product = static_cast<std::int64_t>(Int(x, Field(x, entry, "productId")));
                    if (entry_item != item || entry_product <= 0) continue;
                    product_id = entry_product;
                    locked = Flag(x, Field(x, entry, "isLock"));
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            if (!craft_warned_) {
                craft_warned_ = true;
                Note(out, "upkeep.craft.no_recipe", "This star knot card cannot be quick-produced; auto crafting skipped");
            }
            return;
        }
        if (locked) {
            if (!craft_warned_) {
                craft_warned_ = true;
                Note(out, "upkeep.craft.locked", "This star knot card's recipe is not unlocked; auto crafting skipped");
            }
            return;
        }
        if (!LuaFlag(x, LuaCall(x, manager, "onIsHadIdleQueueWithFastProduct", {}))) return;  // the queue is full
        auto product = static_cast<std::int32_t>(product_id);
        const auto making = LuaNumber(x, LuaCall(x, manager, "onGetInFastProductCount", {x.Box(product)}));
        const auto need = goal - have - making;
        if (need <= 0) return;
        const auto most = LuaNumber(x, LuaCall(x, manager, "getMaxCanProductNum", {x.Box(product)}));
        if (most <= 0) {
            if (!craft_warned_) {
                craft_warned_ = true;
                Note(out, "upkeep.craft.no_material", "Not enough materials for this star knot card; auto crafting paused");
            }
            return;
        }
        craft_warned_ = false;
        const auto amount = static_cast<std::int32_t>(std::min(need, most));
        out.crafted = static_cast<std::size_t>(amount);
        if (dry_run) {
            Note(out, "upkeep.preview.craft", "Would craft {0} cards", {std::to_string(amount)});
            return;
        }
        craft_inflight_ = true;
        craft_sent_at_ = now;
        // The game takes the callback as a Lua function; the native pass relies on the
        // idle-queue check and the in-progress count instead, so nothing is passed here.
        const auto sent = LuaCall(x, store, "req_CSProtoSimpleProductStart",
            {x.Box(product), x.Box(amount), nullptr, nullptr});
        (void)sent;
        crafted_ += static_cast<std::uint64_t>(amount);
        Note(out, "upkeep.craft.started", "Star knot cards: {0} in the bag, below {1}; crafting {2}",
             {std::to_string(static_cast<int>(have)), std::to_string(goal), std::to_string(amount)});
    }

    std::unordered_map<std::uint64_t, Clock::time_point> seen_;
    std::unordered_map<std::uint64_t, std::string> kept_;
    std::unordered_map<std::uint64_t, int> tries_;
    std::unordered_map<std::uint64_t, std::string> names_;
    std::unordered_map<std::int64_t, bool> rare_;
    std::unordered_set<std::uint64_t> baseline_;
    std::vector<std::uint64_t> flight_;
    cabbird::plugins::native::ReplyInbox inbox_;
    std::size_t group_{kGroup};
    bool inflight_{}, craft_inflight_{}, started_{}, craft_warned_{};
    Clock::time_point sent_at_{}, craft_sent_at_{}, next_release_{}, next_craft_{}, mute_until_{};
    std::uint64_t released_{}, crafted_{};
};

}  // namespace route_capture
