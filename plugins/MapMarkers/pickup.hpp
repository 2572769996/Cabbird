#pragma once

bool RunPickupLua(const Runtime& runtime, const std::string& source, std::string& resultText) {
    auto* luaManager = runtime.FindClassAnyImage("Lens.Framework.Managers", "LuaManager");
    bool started{};
    if (!Value(runtime, Static(runtime, luaManager, "IsLuaStarted", {}, "System.Boolean"),
            nullptr, nullptr, started) || !started) return false;

    Object* script = runtime.Functions().il2cpp_string_new(source.c_str());
    if (!script) return false;
    void* arguments[]{script};
    Object* result{};
    if (!Invoke(runtime, Static(runtime, luaManager, "DoString", {"System.String"},
            "System.Object[]"), nullptr, arguments, result) || !result ||
        runtime.Functions().il2cpp_array_length(result) == 0) return false;

    Object* value{};
    if (!runtime.ArrayReferenceAt(result, 0, &value) || !value) return false;
    const auto text = runtime.ReadString(value, std::numeric_limits<std::int32_t>::max());
    if (!text) return false;
    resultText = *text;
    return true;
}

bool ParseBag(std::string_view text, Bag& bag) {
    const auto separator = text.find('|');
    if (separator == text.npos) return false;
    Bag parsed;
    const auto total = std::from_chars(text.data(), text.data() + separator, parsed.total);
    const auto kinds = std::from_chars(text.data() + separator + 1, text.data() + text.size(), parsed.kinds);
    if (total.ec != std::errc{} || total.ptr != text.data() + separator ||
        kinds.ec != std::errc{} || kinds.ptr != text.data() + text.size() ||
        parsed.total < 0 || parsed.kinds < 0) return false;
    bag = parsed;
    return true;
}

bool BagFingerprint(const Runtime& runtime, Bag& bag) {
    std::string result;
    return RunPickupLua(runtime,
        "local ok,r=pcall(function()\n"
        " local b=rawget(_G,'C_BagMgr'); if not b then return 'unavailable' end\n"
        " local all=b:getAllItem(); if not all then return 'unavailable' end\n"
        " local total,kinds=0,0\n"
        " for _,v in pairs(all) do total=total+(tonumber(v.itemNum) or 0); kinds=kinds+1 end\n"
        " return string.format('%.0f|%.0f',total,kinds)\n"
        "end); return ok and r or 'unavailable'", result) && ParseBag(result, bag);
}

void PickupLog(Context& c, const std::string& detail) {
    if (c.core && c.core->log)
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView("MapMarkers: " + detail));
}

void TickBagWatch(const Runtime& runtime, Context& c) {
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

bool ParsePickupReply(std::string_view text, PickupReply& reply) {
    const auto separator = text.find('|');
    if (separator == text.npos) return false;
    std::int32_t code{};
    const auto parsed = std::from_chars(text.data(), text.data() + separator, code);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + separator) return false;
    reply = {code, std::string(text.substr(separator + 1))};
    return true;
}

bool ReadPickupReply(const Runtime& runtime, PickupReply& reply) {
    std::string result;
    return RunPickupLua(runtime,
        "local s=rawget(_G,'cabbird_pick_state')\n"
        "if not s or s.code==nil then return 'pending' end\n"
        "local parts={}\n"
        "local function count(t)\n"
        " local ok,n=pcall(function() return t.Count or t.Length end)\n"
        " if ok and n then return tonumber(n),0 end\n"
        " return #t,1\n"
        "end\n"
        "pcall(function()\n"
        " local d=s.data; if not d then return end\n"
        " local list=d.rewards and d.rewards.rewards\n"
        " if list then local n,b=count(list); for i=0,n-1 do local v=list[i+b]\n"
        "  if v and (tonumber(v.itemNum) or 0)>0 then parts[#parts+1]='item '..tostring(v.itemId)..' type '..tostring(v.itemType)..' x '..tostring(v.itemNum) end\n"
        " end end\n"
        " local drops=d.dropIds\n"
        " if drops then local n,b=count(drops); for i=0,n-1 do local id=tonumber(drops[i+b]) or 0\n"
        "  if id>0 then parts[#parts+1]='drop '..tostring(id) end\n"
        " end end\n"
        "end)\n"
        "return tostring(s.code)..'|'..table.concat(parts,', ')", result) && ParsePickupReply(result, reply);
}

bool StartObjectInteraction(const Runtime& runtime, const Egg& egg, bool withPlace,
    std::string& result) {
    const auto id = std::to_string(egg.objectId);
    const std::string source =
        "local key='cabbird_pick_state'\n"
        "local function G(k) local v=rawget(_G,k); if v~=nil then return v end; "
        "local ok,r=pcall(function() return _G[k] end); return ok and r or nil end\n"
        "local W=G('AzurWorld') or (CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules "
        "and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld)\n"
        "if not W or not W.Instance or (tonumber(W.Instance.CurWorldId) or 0)<=0 then return 'wait' end\n"
        "local map=W.service and W.service.map; if not map then return 'wait' end\n"
        "local E=CS.Protocal and CS.Protocal.Cs and CS.Protocal.Cs.WorldObjInteractType\n"
        "local itNormal=(E and E.InteractNormal) or 0\n"
        "local state={}; rawset(_G,key,state)\n"
        "local function answer(code,data) if rawget(_G,key)==state then state.code=code; state.data=data end end\n"
        "local ok,err=pcall(function()\n" +
        (withPlace ?
            "map:TryInteractObjectAtPosition(" + id + "," + std::to_string(egg.spawnerId) +
            ",CS.UnityEngine.Vector3(" + std::to_string(egg.position.x) + "," +
            std::to_string(egg.position.y) + "," + std::to_string(egg.position.z) +
            "),answer,nil,0,false,itNormal,false,0,0,0,0)\n"
            : "map:TryInteractObject(" + id + ",0,false,itNormal,false,answer,0,0,nil,0,0)\n") +
        "end); return ok and 'started' or tostring(err)\n";
    return RunPickupLua(runtime, source, result) && result == "started";
}

void ClearEggInteraction(const Runtime& runtime) {
    std::string ignored;
    RunPickupLua(runtime, "rawset(_G,'cabbird_pick_state',nil); return 'ok'", ignored);
}

void StartPickup(Context& c, std::int32_t requested) {
    PickupState next;
    std::scoped_lock lock(c.settingsMutex);
    for (const auto& egg : c.eggs_) {
        if ((requested < 0 || egg.id == requested) && egg.id > 0 && egg.hasPosition && !egg.complete &&
            Visible(c.settings, egg.sceneId, kEggKind, egg.complete, c.worldId_))
            next.queue.push_back(egg);
    }
    next.active = !next.queue.empty();
    next.started = c.elapsed;
    c.pickup = std::move(next);
}

void StartChestPickup(Context& c, std::int32_t requested, std::int32_t mapId) {
    PickupState next;
    std::scoped_lock lock(c.settingsMutex);
    next.chests = true;
    for (const auto& marker : c.markers_) {
        if (marker.kind != kChestKind || !OpenableChest(marker.objectType) ||
            marker.complete || !marker.hasPosition ||
            !Visible(c.settings, marker.mapId, marker.kind, marker.complete, c.worldId_) ||
            (requested >= 0 && (marker.id != requested || marker.mapId != mapId)))
            continue;

        Egg chest;
        chest.id = chest.objectId = marker.id;
        chest.sceneId = marker.mapId;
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
}

void FinishPickupIfDone(const Runtime& runtime, Context& c) {
    if (c.pickup.index >= c.pickup.queue.size()) {
        c.pickup.active = false;
        ClearEggInteraction(runtime);
    }
}

void MarkChestComplete(Context& c, const Egg& chest) {
    if (!c.pickup.chests || !chest.complete) return;
    const auto marker = std::find_if(c.markers_.begin(), c.markers_.end(), [&](const Marker& item) {
        return item.kind == kChestKind && item.id == chest.id && item.mapId == chest.sceneId;
    });
    if (marker != c.markers_.end()) {
        marker->complete = true;
        marker->hasProgress = true;
    }
}

void TickPickup(const Runtime& runtime, Context& c) {
    auto& pickup = c.pickup;
    if (pickup.cancellationRequested) {
        ClearEggInteraction(runtime);
        pickup = {};
        return;
    }
    if (!pickup.active) return;
    if (pickup.index >= pickup.queue.size()) {
        pickup.active = false;
        ClearEggInteraction(runtime);
        return;
    }

    if (c.elapsed < pickup.nextPoll) return;
    pickup.nextPoll = c.elapsed + 0.25;

    auto& egg = pickup.queue[pickup.index];
    if (c.elapsed - pickup.started > (pickup.chests && pickup.phase == PickupPhase::Result ? 45.0 : 30.0)) {
        PickupLog(c, "object " + std::to_string(egg.objectId) + ": timed out waiting for the game");
        AdvancePickup(c, false);
        FinishPickupIfDone(runtime, c);
        return;
    }

    if (pickup.phase == PickupPhase::Travel) {
        const auto travel = PrepareScene(runtime, egg.sceneId, pickup.transferRequested);
        if (travel == TravelResult::Failed) {
            AdvancePickup(c, false);
            FinishPickupIfDone(runtime, c);
            return;
        }
        if (travel != TravelResult::Ready) return;
        c.worldId_ = egg.sceneId;
        pickup.phase = PickupPhase::Move;
        pickup.started = c.elapsed;
        pickup.teleportRequested = false;
        pickup.transferRequested = false;
    }

    RefreshEgg(runtime, c, egg);
    MarkChestComplete(c, egg);
    if (egg.complete && (!pickup.chests || !pickup.interactionRequested)) {
        // An object completed before this request is skipped, not a new reward.
        const bool takenByRequest = pickup.interactionRequested;
        ClearEggInteraction(runtime);
        AdvancePickup(c, takenByRequest);
        FinishPickupIfDone(runtime, c);
        return;
    }
    if (!egg.live || egg.objectId <= 0 || !egg.hasPosition) {
        AdvancePickup(c, false);
        FinishPickupIfDone(runtime, c);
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
            if (!QueuePlayerTeleport(c, approach, pickup.moveSequence)) {
                AdvancePickup(c, false);
                FinishPickupIfDone(runtime, c);
                return;
            }
            pickup.teleportRequested = true;
            return;
        }

        const auto moved = PollPlayerTeleport(c, pickup.moveSequence);
        if (moved == TeleportResult::Waiting) return;
        if (moved == TeleportResult::Failed) {
            AdvancePickup(c, false);
            FinishPickupIfDone(runtime, c);
            return;
        }
        pickup.teleportRequested = false;
        pickup.lastMove = c.elapsed;
        pickup.arrivalPending = true;
        return;
    }

    if (pickup.phase == PickupPhase::Result) {
        if (!pickup.interactionRequested) {
            std::string detail;
            ClearEggInteraction(runtime);
            pickup.bagBefore = {};
            pickup.replyReported = false;
            if (pickup.chests && BagFingerprint(runtime, pickup.bagBefore)) {
                c.bagLast = pickup.bagBefore;
                c.bagSampleAt = c.elapsed;
            }
            const bool native = pickup.chests && PressChestButton(runtime, egg.objectId);
            const bool accepted = native || StartObjectInteraction(runtime, egg, pickup.chests, detail);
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
        const bool answered = ReadPickupReply(runtime, reply);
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
            ClearEggInteraction(runtime);
            AdvancePickup(c, outcome == ReplyOutcome::Accepted);
        } else if (pickup.chests) {
            // Native graph actions do not expose the Lua callback. Require both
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
            ClearEggInteraction(runtime);
            AdvancePickup(c, false);
        }
        FinishPickupIfDone(runtime, c);
    }
}
