#pragma once

constexpr std::int32_t kMimicObjectType = 52;
constexpr std::int32_t kDailyLookTypes[] = {30, 32, 33, 34, 35, kMimicObjectType};
constexpr double kDailyPlaceRadius = 5.0;

double DistanceSquared(const Vector3& left, const Vector3& right) {
    const double x = left.x - right.x, y = left.y - right.y, z = left.z - right.z;
    return x * x + y * y + z * z;
}

// Reborn IDs name spawn places. Only the dynamic object ID is a server ID.
bool DailyServerState(const Runtime& runtime, Object* map, Egg& chest) {
    chest.serverKnown = chest.active = chest.complete = false;
    if (!chest.objectId) return false;
    Object* server{};
    void* args[]{&chest.objectId};
    if (!Invoke(runtime, Member(runtime, map, "GetServerData", {"System.Int32"},
            "Azur.Gameplay.World.Service.Map.ObjectServerData"), map, args, server) || !server)
        return false;
    Root root(runtime, server);
    chest.serverKnown = ReadBool(runtime, root.get(), "active", chest.active) &&
        ReadBool(runtime, root.get(), "complete", chest.complete);
    return chest.serverKnown;
}

std::int32_t DailyPlaceId(const EggScanState& scan, const Egg& object) {
    std::int32_t found{};
    double best = kDailyPlaceRadius * kDailyPlaceRadius;
    for (const auto& [group, places] : scan.dailyGroups) {
        for (const auto& place : places) {
            if (place.sceneId != object.sceneId || !place.hasPosition) continue;
            if (object.refreshPosId && place.id == object.refreshPosId) return place.id;
            const auto distance = DistanceSquared(place.position, object.position);
            if (distance <= best) { best = distance; found = place.id; }
        }
    }
    return found;
}

std::vector<Egg> ListedDailyObjects(const Runtime& runtime, Context& c, Object* map) {
    std::vector<Egg> objects;
    for (const auto type : kDailyLookTypes) {
        for (const auto id : EggObjectIds(runtime, map, type)) {
            Egg object;
            object.objectId = id;
            object.sceneId = c.worldId_;
            object.objectType = type;
            object.daily = object.live = true;
            if (!EggDynamicData(runtime, map, object) || !object.hasPosition) continue;
            object.id = DailyPlaceId(c.eggScan_, object);
            object.refreshPosId = object.id;
            if (!object.id) object.id = id;
            object.name = MapName(c.text, object.sceneId);
            DailyServerState(runtime, map, object);
            objects.push_back(std::move(object));
        }
    }
    return objects;
}

void ReadDailyChests(const Runtime& runtime, Context& c) {
    c.dailyChests_.clear();
    Root map(runtime, EggMapService(runtime));
    const auto live = map.get() ? ListedDailyObjects(runtime, c, map.get()) : std::vector<Egg>{};
    std::set<std::pair<std::int32_t, std::int32_t>> merged;
    for (const auto& [group, places] : c.eggScan_.dailyGroups) {
        for (auto place : places) {
            const auto found = std::find_if(live.begin(), live.end(), [&](const Egg& object) {
                return object.sceneId == place.sceneId && object.refreshPosId == place.id;
            });
            if (found != live.end()) {
                place = *found;
                merged.emplace(place.sceneId, place.objectId);
            }
            c.dailyChests_.push_back(std::move(place));
        }
    }
    for (const auto& object : live)
        if (!merged.contains({object.sceneId, object.objectId})) c.dailyChests_.push_back(object);
    std::sort(c.dailyChests_.begin(), c.dailyChests_.end(), [&](const Egg& left, const Egg& right) {
        if ((left.sceneId == c.worldId_) != (right.sceneId == c.worldId_)) return left.sceneId == c.worldId_;
        return std::tie(left.sceneId, left.id) < std::tie(right.sceneId, right.id);
    });
    for (const auto& chest : c.dailyChests_) ReadCityName(runtime, c, chest.sceneId);
    c.probeJson["dailyChestPlaces"] = c.dailyChests_.size();
    c.probeJson["dailyChestLive"] = live.size();
}

void StartDailyPickup(Context& c, std::int32_t requested, std::int32_t scene) {
    PickupState next;
    next.chests = next.daily = true;
    next.all = requested < 0;
    for (const auto& chest : c.dailyChests_)
        if (chest.objectId > 0) next.dailyListedScenes.insert(chest.sceneId);
    const bool listed = !next.dailyListedScenes.empty();
    std::scoped_lock lock(c.settingsMutex);
    for (const auto& chest : c.dailyChests_) {
        if (!chest.hasPosition || chest.complete || chest.objectType == kMimicObjectType ||
            !Visible(c.settings, chest.sceneId, kChestKind, chest.complete, c.worldId_) ||
            (scene > 0 && chest.sceneId != scene) ||
            (requested >= 0 && chest.objectId != requested && chest.id != requested) ||
            (!c.scanMapIds_.empty() && std::find(c.scanMapIds_.begin(), c.scanMapIds_.end(),
                chest.sceneId) == c.scanMapIds_.end()) ||
            (listed && !chest.live)) continue;
        next.queue.push_back(chest);
        if (requested >= 0) break;
    }
    next.active = !next.queue.empty();
    next.started = c.elapsed;
    c.pickup = std::move(next);
}

// Once the map lists this round's objects, replace its pending coordinates
// before moving. Only the completed prefix and other maps remain queued.
bool RebuildDailyQueue(Context& c, const std::vector<Egg>& live, std::int32_t scene) {
    auto& pickup = c.pickup;
    if (!pickup.daily || pickup.index >= pickup.queue.size()) return false;
    if (std::none_of(live.begin(), live.end(), [scene](const Egg& object) {
            return object.sceneId == scene;
        })) return false;
    pickup.dailyListedScenes.insert(scene);
    auto& current = pickup.queue[pickup.index];
    for (const auto& object : live)
        if (object.sceneId == current.sceneId &&
            (object.objectId == current.objectId ||
             (object.refreshPosId && object.refreshPosId == current.refreshPosId))) {
            current = object;
            break;
        }
    if (!pickup.all) return true;
    std::vector<Egg> queue(pickup.queue.begin(), pickup.queue.begin() + pickup.index);
    std::set<std::pair<std::int32_t, std::int32_t>> seen;
    for (const auto& item : queue)
        if (item.objectId > 0) seen.emplace(item.sceneId, item.objectId);
    for (const auto& object : live) {
        if (object.sceneId != scene || object.complete || !OpenableChest(object.objectType) ||
            !seen.emplace(object.sceneId, object.objectId).second) continue;
        queue.push_back(object);
    }
    for (auto i = pickup.index; i < pickup.queue.size(); ++i)
        if (pickup.queue[i].sceneId != scene) queue.push_back(pickup.queue[i]);
    PickupState next;
    next.queue = std::move(queue);
    next.index = pickup.index;
    next.success = pickup.success;
    next.skipped = pickup.skipped;
    next.chests = next.daily = next.all = true;
    next.active = next.index < next.queue.size();
    next.started = c.elapsed;
    next.dailyListedScenes = std::move(pickup.dailyListedScenes);
    pickup = std::move(next);
    return true;
}

enum class DailyThere { Chest, Mimic, Done, Empty, Wait };

DailyThere FindDailyChest(Egg& target, const std::vector<Egg>& live, bool listed) {
    const Egg* found{};
    double best = kDailyPlaceRadius * kDailyPlaceRadius;
    for (const auto& object : live) {
        if (object.sceneId != target.sceneId) continue;
        if (target.objectId && object.objectId == target.objectId) { found = &object; break; }
        const auto distance = DistanceSquared(object.position, target.position);
        if (distance <= best) { found = &object; best = distance; }
    }
    if (!found) return listed ? DailyThere::Empty : DailyThere::Wait;
    target = *found;
    if (target.objectType == kMimicObjectType) return DailyThere::Mimic;
    if (target.serverKnown && target.complete) return DailyThere::Done;
    return DailyThere::Chest;
}
