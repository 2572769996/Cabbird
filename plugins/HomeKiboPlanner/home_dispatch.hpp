#pragma once

#include <optional>

#include "home_scan.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace home_kibo {

struct Snapshot;
inline constexpr std::size_t kIndependentWithdrawal = static_cast<std::size_t>(-1);

// One station request: which Kibo, which labor, which building.
struct DispatchStep {
    std::string petGuid;
    std::string expectedGuid;
    std::string petName;
    std::string buildGuid;
    unsigned buildGuidValue{};
    int labor{};
    int petStatus{-1};
    int homeLimit{};
    std::string slot;
    std::string buildName;
    // A ranch slot: the request goes through ReqSetProductPet(block, slot, pet).
    // `ranchSlot` is 0 for the manager slot and the grazing slot number
    // otherwise. Re-sending a Kibo to the slot it already holds is the game's
    // release path, so a step is only ever built for a vacant slot.
    bool ranch{};
    bool gather{};
    int ranchSlot{};
    bool preserveRanch{};
    bool ranchReleaseOnly{};
    bool releaseCurrentOnly{};
    bool leaveVacant{};
    bool exitHubOnly{};
    // Ranch requests address the block, not a building guid.
    int ranchBlock{};
    bool releaseRanch{};
    int sourceRanchSlot{};
    int sourceRanchBlock{};
    // A farmhouse (planting hut) slot. The game has no facility request for it:
    // the submission goes through the same object the farmhouse panel uses,
    // HomeBuildAutoData.Req_ChoosePet sender, and its wire work type is
    // 1001 plant / 1002 water / 1003 harvest.
    bool crop{};
    bool hubOnly{};
    bool replace{};
    int cropLabor{};
    // For a withdrawal, the index of the placement that needs it.
    std::size_t placementIndex{};
};
std::vector<DispatchStep> BuildDispatchSteps(const Snapshot& snapshot);
std::optional<std::vector<DispatchStep>> BuildClearSteps(const Snapshot& snapshot);

// Game domain only: sends one placement request through the real
// Azur.Gameplay.PlayerModule.PetManager instance held by AzurWorld, and reports
// what the game did with it. `output` is the native operation's JSON result.
bool Dispatch(const CabbirdIl2CppApiV2& api, NativeState& state, const DispatchStep& step,
              std::string& output, std::string& error);
// Game domain only: reads back whether `petGuid` now occupies `build`. `output`
// is the native JSON read-back, kept for the diagnostic file.
bool Verify(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned build, const std::string& petGuid, bool& found,
            bool& vacant, std::string& output, std::string& error);

// Game domain only: brings `petGuid` into the home hub when it is still in the
// warehouse. A Kibo has to be stationed in the hub before it can be assigned to
// a facility, which is why a direct facility request for a warehouse Kibo is
// answered with "invalid argument". `output` reports the work status seen and
// whether a hub request was sent.
bool HomeHub(const CabbirdIl2CppApiV2& api, NativeState& state, const DispatchStep& step, std::string& output,
             std::string& error);
bool HomeExit(const CabbirdIl2CppApiV2& api, NativeState& state, const std::string& petGuid,
              std::string& output, std::string& error);
// Game domain only: reads one Kibo's work status. 7 means stationed in the home
// hub, which is the precondition for a facility request.
bool PetStatus(const CabbirdIl2CppApiV2& api, NativeState& state, const std::string& petGuid, std::string& output,
               std::string& error);
// Game domain only: places one Kibo on a ranch slot. `slot` 0 is the manager
// slot, a positive number is a grazing slot. The server treats a request that
// repeats the current occupant as a release, so callers must only target a slot
// the Kibo does not already hold.
bool RanchPlace(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned block, int slot, const std::string& petGuid,
                std::string& output, std::string& error);
// Rechecks all grazing slots before linked withdrawals and again before placing.
bool RanchPlacementPreflight(const CabbirdIl2CppApiV2& api, NativeState& state,
                             const DispatchStep& step, bool& alreadyPlaced,
                             std::string& error);
// Game domain only: reads back one ranch block's manager and grazing slots.
bool RanchVerify(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned block, int slot,
                 const std::string& petGuid, bool& found, bool& vacant, std::string& output, std::string& error);

// Game domain only: swaps one Kibo on a planting-hut slot. The panel's own
// submission path is HomeBuildAutoData.Req_ChoosePet. ReqPetStation and the
// ranch requests never reach this slot.
// The method is found by its IL2CPP parameter shape rather than a hardcoded
// address, so the call survives a game update that moves code.
bool CropPlace(const CabbirdIl2CppApiV2& api, NativeState& state, const DispatchStep& step, std::string& output,
               std::string& error);
// Game domain only: reads one planting-hut slot's occupant from
// HomeBuildData.auto (plantPetGuid / waterPetGuid / harvestPetGuid).
bool CropVerify(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned build, std::string_view slot,
                const std::string& petGuid, bool& found, bool& vacant, std::string& output,
                std::string& error);

}  // namespace home_kibo
