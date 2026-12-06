#pragma once

struct Egg {
    std::int32_t id{}, objectId{}, sceneId{}, groupId{}, spawnerId{}, refreshPosId{}, lastObjectId{};
    std::string name;
    Vector3 position{};
    bool hasPosition{}, active{}, complete{}, serverKnown{}, live{};
    std::int32_t objectType{};
    bool daily{};
};

struct EggScanState {
    std::map<std::int32_t, std::vector<Egg>> rebornGroups;
    std::map<std::int32_t, std::vector<Egg>> dailyGroups;
    std::set<std::int32_t> sceneIds;
    bool groupsRead{};
    std::string failure;
};
