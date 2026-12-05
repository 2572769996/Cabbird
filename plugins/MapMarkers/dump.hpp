#pragma once

void LogFailure(Context& c, const std::string& message) {
    if (c.core && c.core->log)
        c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView("MapMarkers: " + message));
}

void CABBIRD_CALL WriteDump(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        for (;;) {
            std::string document;
            {
                std::scoped_lock lock(c.dumpMutex);
                document.swap(c.pendingDump);
                if (document.empty()) { c.dumpScheduled = false; return; }
            }
            std::ofstream output(c.dumpPath, std::ios::binary | std::ios::trunc);
            output << document;
            output.close();
            if (!output) LogFailure(c, "map-markers-dump.json could not be written");
        }
    } catch (...) {
        std::scoped_lock lock(c.dumpMutex);
        c.dumpScheduled = false;
    }
}

void QueueDump(Context& c) {
    if (c.dumpPath.empty() || !c.scheduler) return;
    Json dump = c.probeJson;
    dump["markers"] = Json::array();
    for (const auto& marker : c.markers_) {
        dump["markers"].push_back({{"kind", marker.kind}, {"id", marker.id}, {"param", marker.param},
            {"mapId", marker.mapId}, {"sceneId", marker.sceneId}, {"worldMapId", marker.worldMapId},
            {"name", marker.name}, {"markId", marker.markId}, {"nodeClass", marker.nodeClass},
            {"cityId", marker.cityId}, {"entityId", marker.entityId}, {"bossType", marker.bossType},
            {"objectType", marker.objectType}, {"daily", marker.daily},
            {"spawnerId", marker.spawnerId}, {"expandId", marker.expandId},
            {"mapNodeId", marker.mapNodeId}, {"hideNode", marker.hideNode}, {"sprite", marker.sprite},
            {"mapArea", marker.area}, {"complete", marker.complete}, {"hasProgress", marker.hasProgress},
            {"unlocked", marker.unlocked}, {"shown", marker.shown},
            {"position", {marker.position.x, marker.position.y, marker.position.z}}});
    }
    dump["eggs"] = Json::array();
    for (const auto& egg : c.eggs_) {
        dump["eggs"].push_back({{"id", egg.id}, {"objectId", egg.objectId}, {"sceneId", egg.sceneId},
            {"refreshPosId", egg.refreshPosId}, {"mapName", MapName(c.text, c.mapNames_, egg.sceneId)},
            {"groupId", egg.groupId}, {"spawnerId", egg.spawnerId}, {"live", egg.live},
            {"serverKnown", egg.serverKnown}, {"hasPosition", egg.hasPosition},
            {"complete", egg.complete}, {"active", egg.active},
            {"pickable", egg.live && egg.objectId > 0 && egg.hasPosition && !egg.complete},
            {"position", {egg.position.x, egg.position.y, egg.position.z}}});
    }
    dump["dailyChests"] = Json::array();
    for (const auto& chest : c.dailyChests_)
        dump["dailyChests"].push_back({{"placeId", chest.refreshPosId}, {"objectId", chest.objectId},
            {"sceneId", chest.sceneId}, {"objectType", chest.objectType}, {"live", chest.live},
            {"serverKnown", chest.serverKnown}, {"complete", chest.complete},
            {"active", chest.active}, {"position", {chest.position.x, chest.position.y, chest.position.z}}});
    std::scoped_lock lock(c.dumpMutex);
    c.pendingDump = dump.dump(2);
    if (c.dumpScheduled) return;
    CabbirdGenerationHandleV1 handle{};
    c.dumpScheduled = Succeeded(c.scheduler->schedule(c.scheduler->user, 0, WriteDump, &c, &handle)) && handle.id;
    if (!c.dumpScheduled) LogFailure(c, "the dump writer could not be scheduled");
}
