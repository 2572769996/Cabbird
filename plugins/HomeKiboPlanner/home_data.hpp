#pragma once
#include <nlohmann/json.hpp>
#include <map>
#include <array>
#include <optional>
#include <string>
#include <vector>

namespace home_kibo {

enum class Field { Time, Gather, Water, SeedRecycle, SeedHarvest, Pasture, Hatch };

struct SlotSpec {
    const char* key;
    int labor;
    Field field;
};
struct BuildSpec {
    int buildId;
    std::array<SlotSpec, 3> slots;
};

struct Labor {
    int id{};
    int grade{};
};
struct TalentEffect {
    int id{};
    int buff{};
    std::string name;
    double percent{};
    double seconds{};
};
struct Pet {
    std::string guid;
    int petId{};
    std::string name;
    int lv{};
    int status{-1};
    int satiety{};
    std::string buildGuid;
    std::vector<Labor> labor;
    std::vector<int> talents;
    std::vector<std::string> farmProducts;
    // The Kibo's home size type (1..4). A facility only accepts the sizes its
    // own template lists, and the server refuses the placement otherwise.
    int sizeType{};
};
struct Build {
    std::string guid;
    int buildId{};
    std::string name;
    std::vector<std::string> pets;
    bool vacant{};
    // The game keeps each station's occupant in a different field.
    std::string plant;
    std::string water;
    std::string harvest;
    bool plantKnown{};
    bool waterKnown{};
    bool harvestKnown{};
    std::string collect;
    int buildType{};
    std::string ranchHarvest;
    std::vector<std::string> ranchProducts;
    // Home size types this building accepts, parsed from its template (for
    // example "1|2"). Empty means the scan carried no size restriction.
    std::vector<int> petSizes;
    // The production channel of the building template (熔炼铺 5, 制革铺 10,
    // 纺织铺 11, 磨坊 19 ...). Unused by the client request, kept because it is
    // the building's own statement of what it produces.
    int productType{};
};
struct RanchSlot {
    int index{};
    std::string pet;
};
struct Ranch {
    int block{};
    // The ranch has one manager slot (harvest) plus one slot per grazing Kibo.
    std::string harvest;
    std::vector<std::string> products;
    bool slotsKnown{};
    // An absent grazing slot is vacant when the slot map was read successfully.
    std::vector<RanchSlot> slots;
};
struct ScoreRow {
    int time{};
    int gather{};
    int water{};
    int seedRecycle{};
    int seedHarvest{};
    int pasture{};
    int eggTime{};
};
struct PlanRow {
    int buildId{};
    int block{};
    // 0 for a manager slot, the grazing slot number otherwise.
    int ranchSlot{};
    std::string buildName;
    std::string slot;
    int labor{};
    std::string currentNames;
    std::string bestName;
    double bestEfficiency{};
    double currentEfficiency{};
    double bestRefundPercent{};
    double currentRefundPercent{};
    bool refundPriority{};
    bool empty{};
    bool vacancyConfirmed{};
    bool preserved{};
    // Dispatchable rows carry the identifiers the game request needs: the
    // building guid as the game reports it (a 32-bit id) and the Kibo guid as an
    // exact decimal string, because 64-bit ids do not survive a double.
    std::string buildGuid;
    unsigned buildGuidValue{};
    std::string bestGuid;
    std::string fillGuid;
    std::string fillName;
    std::string currentGuid;
    std::string bestFarmProducts;
    std::string currentFarmProducts;
    // The weighted score the assignment solved for, kept so the recommendation
    // can be checked against the number it was chosen by.
    double bestScore{};
    // The talent's product keyword and the station name it was matched against.
    std::string specialty;
    std::string product;
};

inline bool SamePastureOutput(const PlanRow& row) {
    return row.slot == "pasture" && !row.currentGuid.empty() &&
           !row.currentFarmProducts.empty() && row.currentFarmProducts == row.bestFarmProducts;
}

inline constexpr double kEfficiencyTolerance = 1e-9;

inline bool IsOptimal(const PlanRow& row) {
    if (row.preserved) return false;
    return (!row.currentGuid.empty() && row.currentGuid == row.bestGuid) || SamePastureOutput(row);
}

struct PlanOptions {
    int lean{};
    int mill{};
    int hatch{};
    int preferRefund{};
    int preserveRanch{1};
    bool operator==(const PlanOptions&) const = default;
};

struct SlotWithdrawal {
    std::string petGuid;
    std::string buildGuid;
    unsigned buildGuidValue{};
    std::string slot;
};

struct Snapshot {
    bool ok{};
    std::string error;
    std::vector<Pet> pets;
    std::vector<Build> builds;
    std::vector<Ranch> ranches;
    bool ranchesKnown{};
    std::optional<std::vector<std::string>> hubMembers;
    std::map<int, ScoreRow> scores;
    std::map<int, TalentEffect> talents;
    int stationed{-1};
    int limit{};
    // Grazing slots the home level unlocks; the manager slot is separate.
    int pastureLimit{};
    bool preserveRanch{};
    std::vector<PlanRow> rows;
    std::vector<SlotWithdrawal> withdrawals;
    int matchedBuilds{};
};

// Facility template IDs whose gathering requests and stored occupants were
// confirmed in the client. The altar and feeding point use other paths.
constexpr bool HasGatherPlacement(int buildId) {
    return buildId == 130011 || buildId == 130021 || buildId == 130031 ||
           buildId == 130111 || buildId == 130121 || buildId == 130131;
}

Snapshot Parse(const std::string& json);
void Plan(Snapshot& snapshot, PlanOptions options = {});

}  // namespace home_kibo
