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

    std::int32_t pointId{};
    bool found{};
    void* birthArgs[]{&worldId, &pointId};
    const auto* birth = Static(runtime,
        runtime.FindClassAnyImage("Azur.Gameplay.Table", "TDWorldBorthposTable"),
        "QueryCityBirthPos", {"System.Int32", "System.Int32&"}, "System.Boolean");
    if (!Value(runtime, birth, nullptr, birthArgs, found) || !found || !pointId) return false;

    const auto* transfer = Member(runtime, centerRoot.get(), "RequestTransfer",
        {"System.Int32", "System.Int32", "Azur.Gameplay.World.Proxy.ETranslateLoadingType",
         "System.Boolean", "System.Boolean", "System.Int32", "System.Int32",
         "Azur.Gameplay.Core.Net.OnNetMsgCallback"}, "System.Void");
    if (!transfer) return false;
    std::int32_t loading{}, task{}, node{};
    bool stuck{}, keepPlayable{};
    void* arguments[]{&worldId, &pointId, &loading, &stuck, &keepPlayable, &task, &node, nullptr};
    Object* result{};
    return runtime.Invoke(transfer, centerRoot.get(), arguments, &result);
}

Object* TopPage(const Runtime& runtime, std::int32_t group) {
    Object* page{};
    void* args[]{&group};
    Invoke(runtime, Static(runtime, runtime.FindClassAnyImage("Azur.Gameplay.UI", "UIManager"),
        "GetShowedTopPage", {"Azur.Gameplay.EUIGroup"}, "Azur.Gameplay.UI.Page"), nullptr, args, page);
    return page;
}

bool AnswerTransferQuestion(const Runtime& runtime) {
    const auto& api = runtime.Functions();
    for (std::int32_t group{}; group < 4; ++group) {
        Root page(runtime, TopPage(runtime, group));
        if (!page.get() || runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(page.get()))) !=
                "Lens.Gameplay.UI.PageCommonTip") continue;
        Object* options{};
        if (!Invoke(runtime, Member(runtime, page.get(), "get_options", {}, "Azur.Gameplay.UI.UIOptions"),
                page.get(), nullptr, options) || !options) continue;
        Root optionsRoot(runtime, options);
        Root callback(runtime, ReadReference(runtime, optionsRoot.get(), "confirmCallback", "System.Action"));
        Object* target{};
        if (!Invoke(runtime, Member(runtime, callback.get(), "get_Target", {}, "System.Object"),
                callback.get(), nullptr, target) || !target) continue;
        Root targetRoot(runtime, target);
        const auto owner = runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(targetRoot.get())));
        // Confirm only a map-owned prompt created by the pending node transfer.
        if (owner != "Lens.Gameplay.UI.PageBigMap" &&
            !ReadReference(runtime, targetRoot.get(), "<>4__this", "Lens.Gameplay.UI.PageBigMap")) continue;
        Object* ignored{};
        return Invoke(runtime, Member(runtime, page.get(), "OnClick_Confirm", {}, "System.Void"),
            page.get(), nullptr, ignored);
    }
    return false;
}

bool TransferToMapNode(const Runtime& runtime, Context& c, std::int32_t scene, std::int32_t id) {
    for (std::int32_t group{}; group < 4; ++group) {
        Object* candidate = TopPage(runtime, group);
        const auto& api = runtime.Functions();
        if (candidate && runtime.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(candidate))) ==
                "Lens.Gameplay.UI.PageBigMap") {
            // The page stays rooted for the entire transfer call.
            Root pageRoot(runtime, candidate);
            Root manager(runtime, MapManager(runtime, c));
            Object* dictionary{};
            bool bigMap = true;
            void* args[]{&scene, &bigMap};
            if (!Invoke(runtime, Member(runtime, manager.get(), "GetMapNodeDic",
                    {"System.Int32", "System.Boolean"}), manager.get(), args, dictionary) || !dictionary) return false;
            Root dictionaryRoot(runtime, dictionary);
            bool transferred{};
            ForEachIntObjectDictionary(runtime, dictionaryRoot.get(), [&](std::int32_t, Object* list) {
                Root listRoot(runtime, list);
                std::int32_t count{};
                if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"),
                        listRoot.get(), nullptr, count)) return true;
                const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"},
                    "Lens.Gameplay.UI.MapNodeBase");
                for (std::int32_t index{}; index < count; ++index) {
                    Object* node{};
                    void* at[]{&index};
                    if (!Invoke(runtime, item, listRoot.get(), at, node) || !node) continue;
                    Root nodeRoot(runtime, node);
                    Marker marker;
                    if (!ReadNodeGuarded(runtime, nodeRoot.get(), marker) || marker.id != id) continue;
                    bool skipPan{};
                    void* select[]{nodeRoot.get(), &skipPan};
                    void* nodeArgs[]{nodeRoot.get()};
                    Object* ignored{};
                    if (!Invoke(runtime, Member(runtime, pageRoot.get(), "SetCurStaticNode",
                            {"Lens.Gameplay.UI.MapNodeBase", "System.Boolean"}, "System.Void"),
                            pageRoot.get(), select, ignored)) return false;
                    Invoke(runtime, Member(runtime, pageRoot.get(), "ShowNodeDetail",
                        {"Lens.Gameplay.UI.MapNodeBase"}, "System.Void"), pageRoot.get(), nodeArgs, ignored);
                    if (!Invoke(runtime, Member(runtime, pageRoot.get(), "TriggerMapNode",
                            {"Lens.Gameplay.UI.MapNodeBase"}, "System.Void"), pageRoot.get(), nodeArgs, ignored))
                        return false;
                    transferred = Invoke(runtime, Member(runtime, pageRoot.get(), "TeleportNodeLogic", {},
                        "System.Void"), pageRoot.get(), nullptr, ignored);
                    return false;
                }
                return true;
            });
            return transferred;
        }
    }
    return false;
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

bool QueuePlayerTeleport(Context& c, const Vector3& position, std::uint64_t& baseline,
    const Vector3* facing = nullptr) {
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
    if (facing) {
        request.flags |= CABBIRD_UNITY_PLAYER_WRITE_V1_SET_ROTATION;
        request.euler_degrees[1] = std::atan2(facing->x - position.x, facing->z - position.z) *
            180.0 / 3.141592653589793;
    }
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

    if (CurrentWorldId(runtime) != move.sceneId && !move.transferRequested && !move.nodeTransferRequested &&
        move.targetId > 0) move.nodeTransferRequested = TransferToMapNode(runtime, c, move.sceneId, move.targetId);
    if (move.nodeTransferRequested && CurrentWorldId(runtime) != move.sceneId) {
        AnswerTransferQuestion(runtime);
        if (c.elapsed - move.started < 3.0) return;
    }
    const auto travel = PrepareScene(runtime, move.sceneId, move.transferRequested);
    if (travel == TravelResult::Failed) {
        LogFailure(c, "the game rejected the destination map transfer");
        move = {};
        return;
    }
    if (travel != TravelResult::Ready) return;
    c.worldId_ = move.sceneId;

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
