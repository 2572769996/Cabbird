#pragma once

enum class TravelResult { Waiting, Ready, Failed };
enum class TeleportResult { Waiting, Applied, Failed };

std::int32_t CurrentWorldId(const Runtime& runtime) {
    auto* worldClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    const auto* getProxyCenter = Static(runtime, worldClass, "get_proxyCenter", {},
        "Azur.Gameplay.World.Proxy.ProxyManager");
    Object* proxyCenter{};
    if (!Invoke(runtime, getProxyCenter, nullptr, nullptr, proxyCenter) || !proxyCenter) return 0;

    Root root(runtime, proxyCenter);
    std::int32_t worldId{};
    return Value(runtime, Member(runtime, root.get(), "get_curWorldId", {}, "System.Int32"),
        root.get(), nullptr, worldId) ? worldId : 0;
}

bool RequestWorldTransfer(const Runtime& runtime, std::int32_t worldId) {
    auto* worldClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    Object* proxyCenter{};
    if (!Invoke(runtime, Static(runtime, worldClass, "get_proxyCenter", {},
            "Azur.Gameplay.World.Proxy.ProxyManager"), nullptr, nullptr, proxyCenter) || !proxyCenter)
        return false;
    Root centerRoot(runtime, proxyCenter);

    const auto& api = runtime.Functions();
    const Method* transfer{};
    for (auto* klass = api.il2cpp_object_get_class(centerRoot.get()); klass;
         klass = api.il2cpp_class_get_parent(klass)) {
        void* iterator{};
        while (const auto* method = api.il2cpp_class_get_methods(klass, &iterator)) {
            const auto* name = api.il2cpp_method_get_name(method);
            if (!name || std::strcmp(name, "RequestTransfer") != 0 ||
                api.il2cpp_method_get_param_count(method) != 8 ||
                (api.il2cpp_method_get_flags(method, nullptr) & 0x10u)) continue;

            if (runtime.TypeName(api.il2cpp_method_get_param(method, 0)) != "System.Int32") continue;
            if (transfer) return false;
            transfer = method;
        }
    }
    if (!transfer) return false;

    struct ParameterStorage {
        alignas(std::max_align_t) std::array<std::byte, 64> bytes{};
    };
    std::array<ParameterStorage, 8> storage{};
    std::array<void*, 8> arguments{};
    std::memcpy(storage[0].bytes.data(), &worldId, sizeof(worldId));
    for (std::size_t index = 0; index < arguments.size(); ++index)
        arguments[index] = storage[index].bytes.data();

    Object* result{};
    return runtime.Invoke(transfer, centerRoot.get(), arguments.data(), &result);
}

bool ScenePrepared(const Runtime& runtime) {
    Root map(runtime, EggMapService(runtime));
    bool prepared{};
    return map.get() && Value(runtime,
        Member(runtime, map.get(), "get_IsScenePrepared", {}, "System.Boolean"),
        map.get(), nullptr, prepared) && prepared;
}

TravelResult PrepareScene(const Runtime& runtime, std::int32_t worldId, bool& requested) {
    const auto current = CurrentWorldId(runtime);
    if (worldId > 0 && current != worldId) {
        if (current <= 0) return TravelResult::Waiting;
        if (!requested) {
            if (!RequestWorldTransfer(runtime, worldId)) return TravelResult::Failed;
            requested = true;
        }
        return TravelResult::Waiting;
    }
    return ScenePrepared(runtime) ? TravelResult::Ready : TravelResult::Waiting;
}

bool QueuePlayerTeleport(Context& c, const Vector3& position, std::uint64_t& baseline) {
    CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
    if (!Succeeded(c.player->snapshot(c.player->user, &player)) ||
        !(player.flags & CABBIRD_UNITY_PLAYER_V1_VALID) || !player.entity_id) return false;

    CabbirdUnityPlayerWriteResultV1 previous{sizeof(previous)};
    baseline = Succeeded(c.teleport->state(c.teleport->user, &previous))
        ? previous.request_sequence : 0;

    CabbirdUnityPlayerWriteRequestV1 request{sizeof(request)};
    request.entity_id = player.entity_id;
    request.position[0] = position.x;
    request.position[1] = position.y;
    request.position[2] = position.z;
    return Succeeded(c.teleport->teleport(c.teleport->user, &request));
}

TeleportResult PollPlayerTeleport(Context& c, std::uint64_t baseline) {
    CabbirdUnityPlayerWriteResultV1 result{sizeof(result)};
    const auto status = c.teleport->state(c.teleport->user, &result);
    if (!Succeeded(status) || result.request_sequence == baseline ||
        result.result_code == CABBIRD_UNITY_PLAYER_WRITE_V1_RESULT_PENDING)
        return TeleportResult::Waiting;
    return result.result_code == CABBIRD_UNITY_PLAYER_WRITE_V1_RESULT_OK
        ? TeleportResult::Applied : TeleportResult::Failed;
}

void TickManualMove(const Runtime& runtime, Context& c) {
    auto& move = c.manualMove;
    if (!move.active) return;
    if (c.elapsed - move.started > 30.0) {
        LogFailure(c, "the destination map did not become ready within 30 seconds");
        move = {};
        return;
    }

    const auto travel = PrepareScene(runtime, move.sceneId, move.transferRequested);
    if (travel == TravelResult::Failed) {
        LogFailure(c, "the game rejected the destination map transfer");
        move = {};
        return;
    }
    if (travel != TravelResult::Ready) return;

    if (!move.teleportRequested) {
        if (!QueuePlayerTeleport(c, move.position, move.requestSequence)) {
            LogFailure(c, "the player teleport request could not be queued");
            move = {};
            return;
        }
        move.teleportRequested = true;
        return;
    }

    const auto result = PollPlayerTeleport(c, move.requestSequence);
    if (result == TeleportResult::Waiting) return;
    if (result == TeleportResult::Failed)
        LogFailure(c, "the game did not confirm the player teleport");
    move = {};
}
