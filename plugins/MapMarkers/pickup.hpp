#pragma once

bool BagFingerprint(NativeRuntime& runtime, Bag& bag) {
    try {
        cabbird::plugins::native::Root manager(runtime, runtime.Invoke(runtime.Method(
            "Lens.Gameplay.Modules.Azur.AzurWorld", "get_BagMgr",
            "Azur.Gameplay.PlayerModule.BagManager", {}, true)));
        if (!manager.Get()) return false;
        cabbird::plugins::native::Root items(runtime, runtime.Invoke(runtime.Method(
            "Azur.Gameplay.PlayerModule.BagManager", "getAllItem",
            "System.Collections.Generic.Dictionary<System.Int32,Azur.Gameplay.PlayerModule.BagManager.BagItemData>"),
            manager.Get()));
        if (!items.Get()) return false;
        Bag next{0, 0};
        for (auto* item : runtime.Items(items.Get())) {
            if (!item) return false;
            const auto count = runtime.Read<std::int32_t>(item, "itemNum", "System.Int32");
            next.total += count;
            ++next.kinds;
        }
        if (next.total < 0) return false;
        bag = next;
        return true;
    } catch (...) { return false; }
}

void PickupLog(Context& c, const std::string& detail) {
    if (c.core && c.core->log)
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView("MapMarkers: " + detail));
}

// Each diagnostic stage is emitted at most once for a target, even if the
// game's readiness alternates while its entities and interaction probes load.
void PickupLogOnce(Context& c, std::uint32_t stage, const std::string& detail) {
    const auto mask = std::uint32_t{1} << stage;
    if (c.pickup.diagnosticStages & mask) return;
    c.pickup.diagnosticStages |= mask;
    PickupLog(c, detail);
}

void LogChestButton(Context& c, const Egg& chest, const ChestButtonResult& result) {
    std::string distance;
    CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
    if (result.stage != ChestButtonStage::Accepted &&
        Succeeded(c.player->snapshot(c.player->user, &player)) && (player.flags & CABBIRD_UNITY_PLAYER_V1_VALID)) {
        const Vector3 position{static_cast<float>(player.position[0]), static_cast<float>(player.position[1]),
            static_cast<float>(player.position[2])};
        distance = ", distance=" + std::to_string(std::sqrt(DistanceSquared(position, chest.position)));
    }
    PickupLogOnce(c, static_cast<std::uint32_t>(result.stage),
        "chest " + std::to_string(chest.objectId) + ", scene=" + std::to_string(chest.sceneId) + ": " + result.detail + distance);
}

void TickBagWatch(NativeRuntime& runtime, Context& c) {
    if (c.elapsed < c.bagNextPoll) return;
    c.bagNextPoll = c.elapsed + 1.0;
    Bag bag;
    if (!BagFingerprint(runtime, bag)) return;
    c.bagSampleAt = c.elapsed;
    if (bag == c.bagLast) return;
    PickupLog(c, "bag items=" + std::to_string(bag.total) + " kinds=" + std::to_string(bag.kinds) +
        (c.bagLast.total >= 0 ? " delta=" + std::to_string(bag.total - c.bagLast.total) : ""));
    c.bagLast = bag;
}

struct PickupReply {
    std::int32_t code{};
    std::string detail;
};

enum class ReplyOutcome { Pending, Accepted, Rejected };

ReplyOutcome ClassifyReply(const PickupReply& reply, bool chest) {
    if (reply.code != 0) return ReplyOutcome::Rejected;
    return chest && reply.detail.empty() ? ReplyOutcome::Pending : ReplyOutcome::Accepted;
}

// Reply payloads can be protocol objects or the game's existing XLua value
// tables. This only reads those values; the request and queue live in C++.
std::vector<Object*> PickupList(NativeRuntime& runtime, cabbird::plugins::xlua::Values* values,
    Object* list) {
    if (!list) return {};
    if (!values || !values->IsTable(list)) return runtime.Items(list);
    std::vector<Object*> result;
    const auto count = values->Length(list);
    for (std::int32_t index = 1; index <= count; ++index)
        result.push_back(values->Get(list, values->Box(index)));
    return result;
}

Object* PickupProperty(NativeRuntime& runtime, cabbird::plugins::xlua::Values* values,
    Object* object, std::string_view name, std::string_view type = "@ref") {
    if (!object) return nullptr;
    if (values && values->IsTable(object)) return values->Get(object, name);
    auto* cls = runtime.Api().v1.il2cpp_object_get_class(object);
    if (const auto* method = runtime.TryMethod(cls, "get_" + std::string(name), type))
        return runtime.Invoke(method, object);
    if (auto* field = runtime.TryField(cls, name, type)) return runtime.Read<Object*>(object, field);
    return nullptr;
}

Object* PickupResponseData(NativeRuntime& runtime, Object* response, std::int32_t objectId) {
    if (!response || runtime.TypeName(response) != "Protocal.Cs.SCWorldMapObjInteract") return response;
    auto* rows = PickupProperty(runtime, nullptr, response, "objs");
    for (auto* row : PickupList(runtime, nullptr, rows)) {
        auto* object = PickupProperty(runtime, nullptr, row, "obj", "Protocal.Cs.WorldObj");
        if (object && runtime.Value<std::uint32_t>(runtime.Invoke(runtime.Method(
                "Protocal.Cs.WorldObj", "get_objId", "System.UInt32"), object)) == static_cast<std::uint32_t>(objectId))
            return row;
    }
    return nullptr;
}

bool ReadPickupReply(NativeRuntime& runtime, Context& c, PickupReply& reply) {
    const auto result = c.pickupReply.Poll(runtime);
    if (!result) return false;
    reply = {result->code, {}};
    if (result->code != 0 || !result->payload) return true;
    auto* payload = PickupResponseData(runtime, result->payload, c.pickupReplyObjectId);
    if (!payload) return false;
    std::optional<cabbird::plugins::xlua::Values> values;
    if (runtime.TypeName(payload) == "XLua.LuaTable") values.emplace(runtime);
    auto* tables = values ? &*values : nullptr;
    const auto append = [&](std::string text) {
        if (!reply.detail.empty()) reply.detail += ", ";
        reply.detail += std::move(text);
    };
    // Reward details are diagnostic. Their absence must not turn an empty
    // success reply into proof that a chest actually awarded anything.
    try {
        auto* rewards = PickupProperty(runtime, tables, payload, "rewards");
        for (auto* item : PickupList(runtime, tables, PickupProperty(runtime, tables, rewards, "rewards"))) {
            std::uint64_t count{}, id{}, type{};
            if (tables && tables->IsTable(item)) {
                count = tables->Integer(tables->Get(item, "itemNum"));
                id = tables->Integer(tables->Get(item, "itemId"));
                type = tables->Integer(tables->Get(item, "itemType"));
            } else if (item && runtime.TypeName(item) == "Protocal.Cs.CommonItem") {
                const auto read = [&](const char* name) {
                    return runtime.Value<std::uint32_t>(runtime.Invoke(runtime.Method(
                        "Protocal.Cs.CommonItem", name, "System.UInt32"), item));
                };
                count = read("get_itemnum"); id = read("get_itemid"); type = read("get_itemtype");
            }
            if (count) append("item " + std::to_string(id) + " type " + std::to_string(type) + " x " + std::to_string(count));
        }
        for (auto* item : PickupList(runtime, tables, PickupProperty(runtime, tables, payload, "dropIds"))) {
            const auto id = tables ? tables->Integer(item) : runtime.Value<std::uint32_t>(item);
            if (id) append("drop " + std::to_string(id));
        }
    } catch (...) {}
    return true;
}

bool StartObjectInteraction(NativeRuntime& runtime, Context& c, const Egg& egg, bool withPlace,
    std::string& result) {
    try {
        auto* world = runtime.Invoke(runtime.Method("Lens.Gameplay.Modules.Azur.AzurWorld",
            "get_Instance", "Lens.Gameplay.Modules.Azur.AzurWorld", {}, true));
        if (!world || runtime.Value<std::int32_t>(runtime.Invoke(runtime.Method(
                "Lens.Gameplay.Modules.Azur.AzurWorld", "get_CurWorldId", "System.Int32"), world)) != egg.sceneId)
            return false;
        auto* service = runtime.Invoke(runtime.Method("Lens.Gameplay.Modules.Azur.AzurWorld",
            "get_service", "Azur.Gameplay.World.Service.SceneService", {}, true));
        auto* map = service ? runtime.Ref(service, "map", "Azur.Gameplay.World.Service.Map.MapService") : nullptr;
        if (!map || egg.objectId <= 0) return false;
        // MapService dispatches WorldObjStore's world-object interaction packet.
        // Its recycling policy is client metadata, not the C++ GC handle count.
        const auto protocol = runtime.Enum("Protocal.ProtoID.CSProtoIDType", "CSProtoWorldObjInteract");
        cabbird::plugins::native::RequireUnpooledReply(runtime, protocol);
        c.pickupReply.Reset(runtime);
        c.pickupReply.Create(runtime);
        c.pickupReplyObjectId = egg.objectId;
        auto* callback = c.pickupReply.Callback(runtime);
        auto normal = runtime.Enum("Protocal.Cs.WorldObjInteractType", "InteractNormal");
        std::int32_t zero{};
        std::uint32_t zeroUnsigned{};
        bool off{};
        auto id = egg.objectId, spawner = egg.spawnerId;
        if (withPlace) {
            auto* position = runtime.New("UnityEngine.Vector3", false);
            runtime.Set(position, runtime.Field("UnityEngine.Vector3", "x", "System.Single"), egg.position.x);
            runtime.Set(position, runtime.Field("UnityEngine.Vector3", "y", "System.Single"), egg.position.y);
            runtime.Set(position, runtime.Field("UnityEngine.Vector3", "z", "System.Single"), egg.position.z);
            runtime.Invoke(runtime.Method("Azur.Gameplay.World.Service.Map.MapService", "TryInteractObjectAtPosition",
                "System.Void", {"System.Int32", "System.Int32", "UnityEngine.Vector3",
                "Azur.Gameplay.Core.Net.OnNetMsgCallback", "Protocal.Cs.ExtWorldContext", "System.Int32",
                "System.Boolean", "Protocal.Cs.WorldObjInteractType", "System.Boolean", "System.Int32",
                "System.Int32", "System.UInt32", "System.UInt32"}), map,
                {&id, &spawner, runtime.Payload(position, sizeof(Vector3)), callback, nullptr, &zero,
                &off, &normal, &off, &zero, &zero, &zeroUnsigned, &zeroUnsigned});
        } else {
            runtime.Invoke(runtime.Method("Azur.Gameplay.World.Service.Map.MapService", "TryInteractObject",
                "System.Void", {"System.Int32", "System.Int32", "System.Boolean", "Protocal.Cs.WorldObjInteractType",
                "System.Boolean", "Azur.Gameplay.Core.Net.OnNetMsgCallback", "System.Int32", "System.Int32",
                "Protocal.Cs.ExtWorldContext", "System.UInt32", "System.UInt32"}), map,
                {&id, &zero, &off, &normal, &off, callback, &zero, &zero, nullptr, &zeroUnsigned, &zeroUnsigned});
        }
        return true;
    } catch (const std::exception& error) { result = error.what(); return false; }
}

void ClearEggInteraction(NativeRuntime& runtime, Context& c) {
    c.pickupReply.Reset(runtime);
    c.pickupReplyObjectId = 0;
}

void StartPickup(Context& c, std::int32_t requested) {
    PickupState next;
    std::set<std::pair<std::int32_t, std::int32_t>> objects;
    std::scoped_lock lock(c.settingsMutex);
    for (const auto& egg : c.eggs_) {
        if ((requested < 0 || egg.id == requested) && EggInWorld(egg) && !egg.complete &&
            c.worldId_ > 0 && egg.sceneId == c.worldId_ &&
            Visible(c.settings, egg.sceneId, kEggKind, egg.complete, c.worldId_) &&
            objects.emplace(egg.sceneId, egg.objectId).second)
            next.queue.push_back(egg);
    }
    next.active = !next.queue.empty();
    next.started = c.elapsed;
    c.pickup = std::move(next);
}

void StartChestPickup(Context& c, std::int32_t requested, std::int32_t mapId) {
    PickupState next;
    std::set<std::pair<std::int32_t, std::int32_t>> objects;
    std::scoped_lock lock(c.settingsMutex);
    next.chests = true;
    for (const auto& marker : c.markers_) {
        if (marker.kind != kChestKind || marker.id <= 0 || marker.daily || !OpenableChest(marker.objectType) ||
            marker.complete || !marker.hasPosition ||
            !Visible(c.settings, marker.mapId, marker.kind, marker.complete, c.worldId_) ||
            (requested >= 0 && (marker.id != requested || marker.mapId != mapId)) ||
            !objects.emplace(marker.mapId, marker.id).second)
            continue;

        Egg chest;
        chest.id = chest.objectId = marker.id;
        chest.sceneId = marker.mapId;
        chest.objectType = marker.objectType;
        chest.spawnerId = marker.spawnerId;
        chest.position = marker.position;
        chest.hasPosition = true;
        chest.live = true;
        next.queue.push_back(std::move(chest));
        if (requested >= 0) break;
    }
    next.active = !next.queue.empty();
    next.started = c.elapsed;
    c.pickup = std::move(next);
}

void AdvancePickup(Context& c, bool success) {
    if (c.pickup.index < c.pickup.queue.size()) {
        const auto& picked = c.pickup.queue[c.pickup.index];
        if (picked.objectId > 0) c.pickup.visitedObjects.emplace(picked.sceneId, picked.objectId);
    }
    if (success && !c.pickup.chests && c.pickup.index < c.pickup.queue.size()) {
        const auto& picked = c.pickup.queue[c.pickup.index];
        for (auto& egg : c.eggs_)
            if (egg.id == picked.id && egg.sceneId == picked.sceneId) egg.complete = true;
    }
    if (success) ++c.pickup.success;
    else ++c.pickup.skipped;
    ++c.pickup.index;
    c.pickup.attempts = 0;
    c.pickup.phase = PickupPhase::Travel;
    c.pickup.started = c.elapsed;
    c.pickup.lastMove = 0;
    c.pickup.interacted = 0;
    c.pickup.nextPoll = 0;
    c.pickup.moveSequence = 0;
    c.pickup.transferRequested = false;
    c.pickup.teleportRequested = false;
    c.pickup.arrivalPending = false;
    c.pickup.interactionRequested = false;
    c.pickup.bagBefore = {};
    c.pickup.replyReported = false;
    c.pickup.spawnStarted = -1;
    c.pickup.openDeadline = 0;
    c.pickup.holdNext = 0;
    c.pickup.answerPolls = 0;
    c.pickup.diagnosticStages = 0;
}

void FinishPickupIfDone(NativeRuntime& native, Context& c) {
    if (c.pickup.index >= c.pickup.queue.size()) {
        c.pickup.active = false;
        ClearEggInteraction(native, c);
    }
}

void MarkChestComplete(Context& c, const Egg& chest) {
    if (!c.pickup.chests || !chest.complete) return;
    const auto marker = std::find_if(c.markers_.begin(), c.markers_.end(), [&](const Marker& item) {
        return item.kind == kChestKind && item.id == (chest.daily ? chest.objectId : chest.id) &&
            item.mapId == chest.sceneId;
    });
    if (marker != c.markers_.end()) {
        marker->complete = true;
        marker->hasProgress = true;
    }
    if (chest.daily)
        for (auto& item : c.dailyChests_)
            if (item.sceneId == chest.sceneId &&
                ((chest.objectId > 0 && item.objectId == chest.objectId) ||
                 (chest.refreshPosId > 0 && item.refreshPosId == chest.refreshPosId))) item.complete = true;
}

void HoldPickupPosition(Context& c, const Egg& target) {
    if (c.elapsed < c.pickup.holdNext) return;
    c.pickup.holdNext = c.elapsed + 0.5;
    CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
    if (!Succeeded(c.player->snapshot(c.player->user, &player)) ||
        !(player.flags & CABBIRD_UNITY_PLAYER_V1_VALID)) return;
    const Vector3 position{static_cast<float>(player.position[0]), static_cast<float>(player.position[1]),
        static_cast<float>(player.position[2])};
    // Let the character land and let its native collision probe become ready.
    // Repeated teleports while already beside the chest keep resetting that state.
    if (DistanceSquared(position, target.position) <= 3.0 * 3.0) return;
    const Vector3 approach{target.position.x + 1.2f, target.position.y + 0.6f,
        target.position.z + 1.2f};
    std::uint64_t ignored{};
    QueuePlayerTeleport(c, approach, ignored, &target.position);
}

void TickDailyPickup(const Runtime& runtime, NativeRuntime& native, Context& c) {
    auto& pickup = c.pickup;
    Root map(runtime, EggMapService(runtime));
    if (!map.get()) {
        PickupLogOnce(c, 9, "daily chest: current-scene map service unavailable");
        return;
    }
    auto& target = pickup.queue[pickup.index];
    if (target.objectType == kMimicObjectType) {
        AdvancePickup(c, false);
        FinishPickupIfDone(native, c);
        return;
    }
    if (!target.objectId) {
        if (pickup.spawnStarted < 0) pickup.spawnStarted = c.elapsed;
        const auto live = ListedDailyObjects(runtime, c, map.get());
        const auto there = FindDailyChest(target, live, pickup.dailyListedScenes.contains(target.sceneId));
        if (there == DailyThere::Wait && c.elapsed - pickup.spawnStarted < 10.0) {
            PickupLogOnce(c, 10, "daily chest place " + std::to_string(target.id) +
                ", scene=" + std::to_string(target.sceneId) + ": no matching dynamic object yet");
            return;
        }
        if (there != DailyThere::Chest) {
            PickupLog(c, "daily chest place " + std::to_string(target.id) +
                (there == DailyThere::Mimic ? ": mimic skipped" : ": no unopened chest"));
            AdvancePickup(c, false);
            FinishPickupIfDone(native, c);
            return;
        }
    }
    if (pickup.visitedObjects.contains({target.sceneId, target.objectId})) {
        AdvancePickup(c, false);
        FinishPickupIfDone(native, c);
        return;
    }
    // Local completion can precede the server response. Daily chests are
    // counted only after the server confirms the dynamic object is complete.
    DailyServerState(runtime, map.get(), target);
    if (WorldCreatePosition(runtime, target.objectId, target.position)) target.hasPosition = true;
    if (target.serverKnown && target.complete) {
        const bool taken = pickup.attempts > 0;
        MarkChestComplete(c, target);
        PickupLog(c, "daily chest " + std::to_string(target.objectId) +
            (taken ? ": server confirmed opened" : ": already opened") +
            (taken && pickup.bagBefore.total >= 0 && c.bagSampleAt > pickup.interacted ?
                ", bag delta=" + std::to_string(c.bagLast.total - pickup.bagBefore.total) : ""));
        AdvancePickup(c, taken);
        FinishPickupIfDone(native, c);
        return;
    }
    if (!pickup.openDeadline) {
        pickup.openDeadline = c.elapsed + 45.0;
        BagFingerprint(native, pickup.bagBefore);
        c.bagNextPoll = c.elapsed;
    }
    if (!pickup.interactionRequested) {
        // Never use TryInteractObject[AtPosition] for daily chests: it can
        // remove the local object without the server giving a reward.
        const auto pressed = PressChestButton(runtime, native, target);
        LogChestButton(c, target, pressed);
        if (pressed.stage != ChestButtonStage::Accepted) {
            pickup.nextPoll = c.elapsed + 1.0;
            if (c.elapsed < pickup.openDeadline) return;
            PickupLog(c, "daily chest " + std::to_string(target.objectId) + ": no interaction was accepted before timeout");
            AdvancePickup(c, false);
            FinishPickupIfDone(native, c);
            return;
        } else {
            pickup.interactionRequested = true;
            pickup.interacted = c.elapsed;
            ++pickup.attempts;
            PickupLogOnce(c, 11, "daily chest " + std::to_string(target.objectId) + ": waiting for server completion");
            return;
        }
    } else if (c.elapsed - pickup.interacted < 3.0) {
        return;
    } else {
        bool active{};
        void* args[]{&target.objectId};
        Value(runtime, Member(runtime, map.get(), "IsObjectActive", {"System.Int32"}, "System.Boolean"),
            map.get(), args, active);
        if (active && pickup.attempts < 5 && c.elapsed < pickup.openDeadline) {
            pickup.interactionRequested = false;
            return;
        }
        if (++pickup.answerPolls < 6 && c.elapsed < pickup.openDeadline) {
            pickup.interacted = c.elapsed;
            return;
        }
    }
    PickupLog(c, "daily chest " + std::to_string(target.objectId) + ": server did not confirm opening");
    AdvancePickup(c, false);
    FinishPickupIfDone(native, c);
}

void TickPickup(const Runtime& runtime, NativeRuntime& native, Context& c) {
    auto& pickup = c.pickup;
    if (pickup.cancellationRequested) {
        ClearEggInteraction(native, c);
        pickup = {};
        return;
    }
    if (!pickup.active) return;
    if (pickup.index >= pickup.queue.size()) {
        pickup.active = false;
        ClearEggInteraction(native, c);
        return;
    }

    auto& egg = pickup.queue[pickup.index];
    // A previous world's reply or an interrupted map transfer cannot confirm
    // this target, nor may the position hold pull the new player back.
    if ((pickup.phase != PickupPhase::Travel || !pickup.chests) &&
        CurrentWorldId(runtime) != egg.sceneId) {
        ClearEggInteraction(native, c);
        PickupLog(c, "object " + std::to_string(egg.objectId) + ": map changed while collecting");
        AdvancePickup(c, false);
        FinishPickupIfDone(native, c);
        return;
    }
    if (pickup.phase != PickupPhase::Travel && !ScenePrepared(runtime)) {
        PickupLogOnce(c, 12, "chest scene data is not prepared, scene=" + std::to_string(egg.sceneId));
        if (c.elapsed - pickup.started <= 65.0) return;
        PickupLog(c, "object " + std::to_string(egg.objectId) + ": scene data preparation timed out");
        AdvancePickup(c, false);
        FinishPickupIfDone(native, c);
        return;
    }
    if (pickup.phase == PickupPhase::Result && !pickup.interactionRequested) HoldPickupPosition(c, egg);
    if (c.elapsed < pickup.nextPoll) return;
    pickup.nextPoll = c.elapsed + 0.25;

    if (c.elapsed - pickup.started > (pickup.chests && pickup.phase == PickupPhase::Result ? 65.0 : 30.0)) {
        if (pickup.daily && pickup.phase == PickupPhase::Travel &&
            !pickup.dailyListedScenes.contains(egg.sceneId)) {
            PickupLog(c, (pickup.diagnosticStages & (std::uint32_t{1} << 13))
                ? "daily chest: current-scene ServerMap has no chest objects after 30 seconds; collection stopped"
                : "daily chest: scene preparation timed out after 30 seconds; collection stopped");
            pickup.active = false;
            ClearEggInteraction(native, c);
            return;
        }
        PickupLog(c, "object " + std::to_string(egg.objectId) + ": timed out waiting for the game");
        AdvancePickup(c, false);
        FinishPickupIfDone(native, c);
        return;
    }

    if (pickup.phase == PickupPhase::Travel) {
        const auto travel = PrepareScene(runtime, egg.sceneId, pickup.transferRequested);
        if (travel == TravelResult::Failed) {
            AdvancePickup(c, false);
            FinishPickupIfDone(native, c);
            return;
        }
        if (travel != TravelResult::Ready) {
            if (pickup.daily) PickupLogOnce(c, 12,
                "daily chest: waiting for scene preparation, target=" + std::to_string(egg.sceneId) +
                ", current=" + std::to_string(CurrentWorldId(runtime)));
            return;
        }
        c.worldId_ = egg.sceneId;
        if (pickup.daily && !pickup.dailyListedScenes.contains(egg.sceneId)) {
            Root map(runtime, EggMapService(runtime));
            if (!map.get()) {
                PickupLogOnce(c, 9, "daily chest: current-scene map service unavailable");
                return;
            }
            const auto objects = ListedDailyObjects(runtime, c, map.get());
            if (objects.empty()) {
                PickupLogOnce(c, 13, "daily chest: scene prepared but ServerMap has no chest objects, scene=" +
                    std::to_string(egg.sceneId));
                return;
            }
            PickupLog(c, "daily chest: current-scene ServerMap objects=" + std::to_string(objects.size()) +
                ", scene=" + std::to_string(egg.sceneId));
            RebuildDailyQueue(c, objects, egg.sceneId);
            return; // Rebuilding the queue invalidates the target reference.
        }
        pickup.phase = PickupPhase::Move;
        pickup.started = c.elapsed;
        pickup.teleportRequested = false;
        pickup.transferRequested = false;
    }

    if (!pickup.daily) RefreshEgg(runtime, c, egg);
    if (!pickup.daily) MarkChestComplete(c, egg);
    if (!pickup.daily && egg.complete && (!pickup.chests || !pickup.interactionRequested)) {
        // An object completed before this request is skipped, not a new reward.
        const bool takenByRequest = pickup.interactionRequested;
        ClearEggInteraction(native, c);
        AdvancePickup(c, takenByRequest);
        FinishPickupIfDone(native, c);
        return;
    }
    if (!egg.hasPosition || (!pickup.daily && (!egg.live || egg.objectId <= 0))) {
        AdvancePickup(c, false);
        FinishPickupIfDone(native, c);
        return;
    }

    if (pickup.phase == PickupPhase::Move) {
        if (pickup.arrivalPending) {
            if (c.elapsed - pickup.lastMove < 0.45) return;
            pickup.arrivalPending = false;
            pickup.phase = PickupPhase::Result;
            pickup.started = c.elapsed;
        }
    }

    if (pickup.phase == PickupPhase::Move) {
        if (!pickup.teleportRequested) {
            const Vector3 approach{
                egg.position.x + 1.2f,
                egg.position.y + 0.6f,
                egg.position.z + 1.2f,
            };
            if (!QueuePlayerTeleport(c, approach, pickup.moveSequence, &egg.position)) {
                AdvancePickup(c, false);
                FinishPickupIfDone(native, c);
                return;
            }
            pickup.teleportRequested = true;
            return;
        }

        const auto moved = PollPlayerTeleport(c, pickup.moveSequence);
        if (moved == TeleportResult::Waiting) return;
        if (moved == TeleportResult::Failed) {
            AdvancePickup(c, false);
            FinishPickupIfDone(native, c);
            return;
        }
        pickup.teleportRequested = false;
        pickup.lastMove = c.elapsed;
        pickup.arrivalPending = true;
        return;
    }

    if (pickup.phase == PickupPhase::Result) {
        if (pickup.daily) {
            TickDailyPickup(runtime, native, c);
            return;
        }
        if (!pickup.interactionRequested) {
            std::string detail;
            ClearEggInteraction(native, c);
            pickup.bagBefore = {};
            pickup.replyReported = false;
            if (pickup.chests && BagFingerprint(native, pickup.bagBefore)) {
                c.bagLast = pickup.bagBefore;
                c.bagSampleAt = c.elapsed;
            }
            bool chestPressed{};
            if (pickup.chests) {
                const auto pressed = PressChestButton(runtime, native, egg);
                LogChestButton(c, egg, pressed);
                chestPressed = pressed.stage == ChestButtonStage::Accepted;
            }
            const bool accepted = pickup.chests ? chestPressed : StartObjectInteraction(native, c, egg, false, detail);
            if (!accepted) {
                if (!detail.empty() && detail != "wait")
                    PickupLog(c, "object " + std::to_string(egg.objectId) + ": " + detail);
                return;
            }
            pickup.interactionRequested = true;
            pickup.interacted = c.elapsed;
            ++pickup.attempts;
            return;
        }
        if (c.elapsed - pickup.interacted < (pickup.chests ? 3.0 : 2.5)) return;

        PickupReply reply;
        const bool answered = !pickup.chests && c.pickupReplyObjectId == egg.objectId &&
            ReadPickupReply(native, c, reply);
        const auto outcome = answered ? ClassifyReply(reply, pickup.chests) : ReplyOutcome::Pending;
        if (answered && !pickup.replyReported) {
            PickupLog(c, "object " + std::to_string(egg.objectId) + ": server code=" +
                std::to_string(reply.code) + (reply.detail.empty() ? " (no reward details)" : " " + reply.detail));
            pickup.replyReported = true;
        }
        if (outcome != ReplyOutcome::Pending) {
            if (outcome == ReplyOutcome::Accepted) {
                egg.complete = true;
                MarkChestComplete(c, egg);
            }
            ClearEggInteraction(native, c);
            AdvancePickup(c, outcome == ReplyOutcome::Accepted);
        } else if (pickup.chests) {
            // Native graph actions do not expose a reply. Require both
            // completion and an observed bag increase before counting a reward.
            if (egg.complete && pickup.bagBefore.total >= 0 && c.bagSampleAt > pickup.interacted &&
                c.bagLast.total > pickup.bagBefore.total) {
                PickupLog(c, "chest " + std::to_string(egg.objectId) + ": completed, bag delta=" +
                    std::to_string(c.bagLast.total - pickup.bagBefore.total));
                AdvancePickup(c, true);
            }
            // An accepted chest request is not sent again while its reward is pending.
        } else if (pickup.attempts < 3u) {
            pickup.interactionRequested = false;
        } else {
            ClearEggInteraction(native, c);
            AdvancePickup(c, false);
        }
        FinishPickupIfDone(native, c);
    }
}
