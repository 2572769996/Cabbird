#pragma once

struct Egg {
    std::int32_t id{}, objectId{}, sceneId{}, groupId{}, spawnerId{}, refreshPosId{}, lastObjectId{};
    std::string name;
    Vector3 position{};
    bool hasPosition{}, active{}, complete{}, serverKnown{}, live{};
};

struct EggScanState {
    std::map<std::int32_t, std::vector<Egg>> rebornGroups;
    std::set<std::int32_t> sceneIds;
    bool groupsRead{};
    std::string failure;
};
