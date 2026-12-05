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
    const auto text = runtime.ReadString(value, 64);
    if (!text) return false;
    resultText = *text;
    return true;
}

bool StartEggInteraction(const Runtime& runtime, std::int32_t objectId) {
    const auto id = std::to_string(objectId);
    const std::string source =
        "local key='cabbird_pick_code'\n"
        "local function G(k) local v=rawget(_G,k); if v~=nil then return v end; "
        "local ok,r=pcall(function() return _G[k] end); return ok and r or nil end\n"
        "local W=G('AzurWorld') or (CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules "
        "and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld)\n"
        "if not W or not W.Instance or (tonumber(W.Instance.CurWorldId) or 0)<=0 then return 'wait' end\n"
        "local map=W.service and W.service.map; if not map then return 'wait' end\n"
        "local E=CS.Protocal and CS.Protocal.Cs and CS.Protocal.Cs.WorldObjInteractType\n"
        "local itNormal=(E and E.InteractNormal) or 0\n"
        "rawset(_G,key,-1)\n"
        "map:TryInteractObject(" + id +
        ",0,false,itNormal,false,function(code) rawset(_G,key,code) end,0,0,nil,0,0)\n"
        "return 'started'\n";
    std::string result;
    return RunPickupLua(runtime, source, result) && result == "started";
}

bool EggInteractionFinished(const Runtime& runtime) {
    std::string result;
    return RunPickupLua(runtime,
        "local code=rawget(_G,'cabbird_pick_code'); "
        "if code==nil or code==-1 then return '-1' end; return tostring(code)", result) &&
        result != "-1";
}

void ClearEggInteraction(const Runtime& runtime) {
    std::string ignored;
    RunPickupLua(runtime, "rawset(_G,'cabbird_pick_code',nil); return 'ok'", ignored);
}

void StartPickup(Context& c, std::int32_t requested) {
    PickupState next;
    for (const auto& egg : c.eggs_) {
        if ((requested < 0 || egg.id == requested) && egg.id > 0 && egg.hasPosition && !egg.complete)
            next.queue.push_back(egg);
    }
    next.active = !next.queue.empty();
    next.started = c.elapsed;
    c.pickup = std::move(next);
}

void StartChestPickup(Context& c, std::int32_t requested, std::int32_t mapId) {
    PickupState next;
    next.chests = true;
    for (const auto& marker : c.markers_) {
        if (marker.kind != kChestKind || !OpenableChest(marker.objectType) ||
            marker.complete || !marker.hasPosition ||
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
    if (success) ++c.pickup.success;
    else ++c.pickup.skipped;
    ++c.pickup.index;
    c.pickup.attempts = 0;
    c.pickup.phase = PickupPhase::Travel;
    c.pickup.started = c.elapsed;
    c.pickup.lastMove = 0;
    c.pickup.interacted = 0;
    c.pickup.moveSequence = 0;
    c.pickup.transferRequested = false;
    c.pickup.teleportRequested = false;
    c.pickup.arrivalPending = false;
    c.pickup.interactionRequested = false;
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

    auto& egg = pickup.queue[pickup.index];
    if (c.elapsed - pickup.started > 30.0) {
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
        pickup.phase = PickupPhase::Move;
        pickup.started = c.elapsed;
        pickup.teleportRequested = false;
        pickup.transferRequested = false;
    }

    RefreshEgg(runtime, c, egg);
    MarkChestComplete(c, egg);
    if (egg.complete) {
        ClearEggInteraction(runtime);
        AdvancePickup(c, true);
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
            StartEggInteraction(runtime, egg.objectId);
            pickup.interactionRequested = true;
            pickup.interacted = c.elapsed;
            ++pickup.attempts;
            return;
        }
        static_cast<void>(EggInteractionFinished(runtime));
        if (c.elapsed - pickup.interacted < 2.5) return;

        RefreshEgg(runtime, c, egg);
        MarkChestComplete(c, egg);
        if (egg.complete) {
            ClearEggInteraction(runtime);
            AdvancePickup(c, true);
        } else if (pickup.attempts < 3) {
            pickup.phase = PickupPhase::Move;
            pickup.started = c.elapsed;
            pickup.teleportRequested = false;
            pickup.interactionRequested = false;
        } else {
            ClearEggInteraction(runtime);
            AdvancePickup(c, false);
        }
        FinishPickupIfDone(runtime, c);
    }
}
