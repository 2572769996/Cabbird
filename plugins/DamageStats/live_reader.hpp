// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "live_meter.hpp"
#include "cabbird/plugin_support/automation.hpp"

namespace damage_stats {
namespace managed = cabbird::plugins::automation;
class LiveReader {
    using Runtime = managed::Runtime;
    using Object = managed::Object;
    using Root = managed::Root;
    using Clock = Meter::Clock;
    struct Target {
        HitWindow ring;
        bool initialized{};
        int frame{-1}, tail{-1};
        Clock::time_point seen{};
    };
    managed::Metadata m;
    std::map<std::uint64_t, Target> targets;
    std::size_t cursor{};
    int scene{};
    Clock::time_point next{};
    Meter meter;
    struct PlayerLabel {
        std::string name;
        Clock::time_point nextLookup{};
    };
    std::map<int, PlayerLabel> names;
    std::string PlayerName(const Runtime& r, int player) {
        constexpr auto world = "Lens.Gameplay.Modules.Azur.AzurWorld";
        Root manager(r, m.Invoke(r, m.Resolve(r, m.Find(r, world), "get_playerMgr",
            "Azur.Gameplay.PlayerModule.PlayerManager", {}, true)));
        if (!manager.get()) return {};
        auto id = static_cast<std::uint32_t>(player);
        if (id == m.Value<std::uint32_t>(r, manager.get(), "get_myPlayerId", "System.UInt32"))
            return selfLabel;
        void* args[]{&id};
        Root peer(r, m.Invoke(r, m.Member(r, manager.get(), "GetOtherPlayerData",
            "Azur.Gameplay.PlayerModule.OtherPlayerData", {"System.UInt32"}), manager.get(), args));
        if (!peer.get()) return {};
        auto name = Get(r, peer.get(), "get_playerName", "System.String");
        return r.ReadString(name.get(), 256).value_or("");
    }
    unsigned passTargets{}, passProps{}, passSlots{}, newHits{}, owned{};

    Root Get(const Runtime& r, Object* obj, const char* method, const char* type) {
        return Root(r, m.Invoke(r, m.Member(r, obj, method, type), obj));
    }
    void Add(const Runtime& r, Object* rec, Clock::time_point now, const std::string& target,
             std::uint64_t targetId) {
        constexpr auto unit = "Lens.Framework.Utility.ICombatNumericalUnit";
        constexpr auto playerId = "Lens.Framework.Utility.ICombatNumericalUnit.get_playerId";
        auto actor = Get(r, rec, "Lens.Framework.Utility.IDamageRecord.get_attacker", unit);
        if (!actor.get()) return;
        const auto type = m.Name(r, actor.get());
        const auto kind = type == "Lens.Gameplay.Modules.BigWorld.HeroEntity" ? SourceKind::Hero :
            type == "Lens.Gameplay.Modules.BigWorld.PetEntity" || type == "Lens.Gameplay.Modules.BigWorld.KiBoEntity"
            ? SourceKind::Pet : SourceKind::Unknown;
        auto player = m.Value<int>(r, actor.get(), playerId, "System.Int32");
        if (player <= 0) {
            auto owner = Get(r, actor.get(), "Lens.Framework.Utility.ICombatNumericalUnit.get_owner", unit);
            if (!owner.get()) return;
            player = m.Value<int>(r, owner.get(), playerId, "System.Int32");
            if (player <= 0) return;
        }
        auto name = Get(r, actor.get(), "Lens.Framework.Utility.ICombatNumericalUnit.get_configName", "System.String");
        auto damage = m.Field<float>(r, rec, "RealDamage", "System.Single");
        if (damage <= 0) damage = m.Field<float>(r, rec, "damage", "System.Single");
        if (std::isfinite(damage) && damage > 0) ++owned;
        auto& label = names[player];
        if (label.name.empty() && now >= label.nextLookup) {
            // Peer information can arrive after the first hit. Do not query
            // the same unavailable name on every hit in a burst.
            label.nextLookup = now + std::chrono::seconds(1);
            try { label.name = PlayerName(r, player); }
            catch (...) { /* A missing peer label must not drop the hit. */ }
        }
        meter.Record(now, player, name.get() ? r.ReadString(name.get()).value_or("") : "",
                     m.Field<int>(r, rec, "dmgSkillId", "System.Int32"), damage, target, kind, label.name, targetId);
    }
    void Inspect(const Runtime& r, const CabbirdUnityEntityV1& row, Clock::time_point now) {
        ++passTargets;
        Root data(r, reinterpret_cast<Object*>(static_cast<std::uintptr_t>(row.entity_data)));
        auto prop = Get(r, data.get(), "get_damageRecordProperty", "Lens.Gameplay.Modules.BigWorld.DamageRecordProperty");
        auto& target = targets[row.entity_id];
        target.seen = now;
        if (!prop.get()) { target.ring.Update({}); return; }
        ++passProps;
        const int frame = m.Value<int>(r, prop.get(), "get_latestDamagedFrame", "System.Int32");
        const int tail = m.Value<int>(r, prop.get(), "get_recordsTail", "System.Int32");
        if (target.frame == frame && target.tail == tail && target.initialized) return;
        auto array = Get(r, prop.get(), "get_attackerRecords", "Lens.Gameplay.Modules.BigWorld.DamageRecord[]");
        std::vector<HitKey> keys;
        std::vector<Root> records;
        if (array.get()) {
            const auto length = r.Functions().il2cpp_array_length(array.get());
            const auto* get = m.Resolve(r, m.Find(r, "System.Array"), "GetValue", "System.Object", {"System.Int32"});
            for (int i = 0; static_cast<std::size_t>(i) < length; ++i) {
                void* args[]{&i};
                Root rec(r, m.Invoke(r, get, array.get(), args));
                if (!rec.get()) continue;
                managed::Require(m.Name(r, rec.get()) == "Lens.Gameplay.Modules.BigWorld.DamageRecord",
                                 "Unexpected damage record type");
                keys.push_back({m.Field<std::uint64_t>(r, rec.get(), "uniqueId", "System.UInt64"),
                                m.Value<int>(r, rec.get(), "get_version", "System.Int32"),
                                m.Value<std::uint32_t>(r, rec.get(), "get_objIndex", "System.UInt32")});
                records.push_back(std::move(rec));
            }
        }
        auto fresh = target.ring.Update(keys);
        passSlots += static_cast<unsigned>(keys.size());
        newHits += static_cast<unsigned>(fresh.size());
        target.initialized = true;
        target.frame = frame;
        target.tail = tail;
        if (!fresh.empty()) {
            const auto label = row.label && row.label_size ? std::string(row.label, row.label_size) : std::string{};
            for (auto i : fresh) Add(r, records[i].get(), now, label, row.entity_id);
        }
        dirty |= !fresh.empty();
    }
public:
    std::string selfLabel;
    struct Stats {
        int world{};
        unsigned entities{}, monsters{}, props{}, readSlots{}, hits{}, attributed{};
    } stats;
    Clock::time_point report{};
    bool dirty{};
    auto Snapshot() const { return meter.History(); }
    bool DiscardExpired() { return meter.DiscardExpired(std::chrono::system_clock::now()); }
    auto Take() { return meter.Take(); }
    void Close(const char* reason) { meter.Finish(reason); }
    void Reset(bool clearHistory = true) {
        passTargets = passProps = passSlots = newHits = owned = 0;
        stats = {};
        report = {};
        targets.clear();
        names.clear();
        if (clearHistory) {
            meter = {};
            scene = 0;
        }
        cursor = 0;
        next = {};
        dirty = true;
    }
    void Poll(const Runtime& r, const CabbirdUnityEntitiesServiceV1& entities) {
        const auto now = Clock::now();
        if (now < next) return;
        meter.Expire(now);
        constexpr auto type = "Lens.Gameplay.Modules.Azur.AzurWorld";
        Root world(r, m.Invoke(r, m.Resolve(r, m.Find(r, type), "get_Instance", type, {}, true)));
        const auto id = world.get() && m.Value<bool>(r, world.get(), "get_inGame", "System.Boolean")
            ? m.Value<int>(r, world.get(), "get_CurWorldId", "System.Int32") : 0;
        if (id != scene) {
            Reset(false);
            scene = id;
            meter.Scene(id);
        }
        if (!scene) { next = now + std::chrono::milliseconds(500); return; }
        if (entities.set_want_labels) entities.set_want_labels(entities.user, 1);
        const auto count = entities.entity_count(entities.user);
        const auto deadline = now + std::chrono::microseconds(750);
        while (cursor < count) {
            CabbirdUnityEntityV1 row{sizeof(row)};
            if (cabbird::sdk::Succeeded(entities.entity_at(entities.user, static_cast<std::uint32_t>(cursor++), &row))
                && row.kind == CABBIRD_UNITY_ENTITY_V1_KIND_MONSTER && row.entity_data
                && (row.flags & CABBIRD_UNITY_ENTITY_V1_VALID) && !(row.flags & CABBIRD_UNITY_ENTITY_V1_STALE))
                Inspect(r, row, now);
            if (Clock::now() >= deadline) break;
        }
        if (cursor >= count) {
            stats = {scene, count, passTargets, passProps, passSlots, newHits, owned};
            passTargets = passProps = passSlots = 0;
            cursor = 0;
            next = now + std::chrono::milliseconds(80);
            std::erase_if(targets, [&](const auto& item) { return now - item.second.seen > std::chrono::seconds(5); });
        }
    }
};
} // namespace damage_stats
