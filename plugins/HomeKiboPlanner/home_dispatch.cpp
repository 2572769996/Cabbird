#include "home_dispatch.hpp"

#include "home_data.hpp"
#include "home_native.hpp"

#include <charconv>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace home_kibo {
namespace {
std::string FarmProductKey(const Pet& pet) {
    auto products = pet.farmProducts;
    std::sort(products.begin(), products.end());
    products.erase(std::unique(products.begin(), products.end()), products.end());
    std::string key;
    for (const auto& product : products) {
        if (!key.empty()) key.push_back('|');
        key += product;
    }
    return key;
}

bool ValidGuid(std::string_view guid) {
    std::uint64_t value{};
    if (guid.empty()) return false;
    const auto end = guid.data() + guid.size();
    const auto parsed = std::from_chars(guid.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end && value != 0;
}

}  // namespace

std::optional<std::vector<DispatchStep>> BuildClearSteps(const Snapshot& snapshot) {
    if (!snapshot.ok || !snapshot.hubMembers || !snapshot.ranchesKnown) return std::nullopt;

    std::vector<DispatchStep> steps;
    const auto addRanchSlot = [&](const Ranch& ranch, int slot, const std::string& guid) {
        if (guid == "0") return;
        DispatchStep step;
        step.petGuid = guid;
        step.expectedGuid = guid;
        step.slot = slot == 0 ? "ranch-manager" : "pasture";
        step.ranch = true;
        step.ranchBlock = ranch.block;
        step.ranchSlot = slot;
        step.sourceRanchBlock = ranch.block;
        step.sourceRanchSlot = slot;
        step.releaseRanch = true;
        step.ranchReleaseOnly = true;
        steps.push_back(std::move(step));
    };
    for (const auto& ranch : snapshot.ranches) {
        if (ranch.block <= 0 || !ranch.slotsKnown || ranch.harvest.empty())
            return std::nullopt;
        for (const auto& slot : ranch.slots) {
            if (slot.pet.empty()) return std::nullopt;
            addRanchSlot(ranch, slot.index, slot.pet);
        }
    }

    std::unordered_set<std::string> queued;
    for (const auto& guid : *snapshot.hubMembers) {
        if (!queued.insert(guid).second) continue;
        DispatchStep step;
        step.petGuid = guid;
        step.slot = "hub";
        step.exitHubOnly = true;
        steps.push_back(std::move(step));
    }
    // Check the manager slots after the hub exits. A slot that the hub exit
    // already emptied is skipped by the slot read-back before writing.
    for (const auto& ranch : snapshot.ranches)
        addRanchSlot(ranch, 0, ranch.harvest);
    return steps;
}

std::vector<DispatchStep> BuildDispatchSteps(const Snapshot& snapshot) {
    std::vector<DispatchStep> steps;
    if (!snapshot.ok || snapshot.stationed < 0) return steps;
    std::unordered_set<std::string> available;
    for (const auto& pet : snapshot.pets)
        if (!pet.guid.empty()) available.insert(pet.guid);

    std::unordered_set<std::string> plannedHomeWorkers;
    for (const auto& row : snapshot.rows)
        if (row.slot != "pasture" && !row.bestGuid.empty())
            plannedHomeWorkers.insert(row.bestGuid);

    std::unordered_set<std::string> ranchReleased;
    std::unordered_set<std::string> currentReleased;
    std::unordered_set<std::string> targetReleased;
    for (const auto& withdrawal : snapshot.withdrawals) {
        if (withdrawal.buildGuidValue == 0 ||
            !targetReleased.insert(withdrawal.petGuid).second) continue;
        DispatchStep step;
        step.petGuid = withdrawal.petGuid;
        step.buildGuid = withdrawal.buildGuid;
        step.buildGuidValue = withdrawal.buildGuidValue;
        step.slot = withdrawal.slot;
        step.releaseCurrentOnly = true;
        step.leaveVacant = true;
        step.placementIndex = kIndependentWithdrawal;
        steps.push_back(std::move(step));
    }
    std::vector<DispatchStep> ranchReleases;
    std::vector<DispatchStep> workSteps;
    std::vector<DispatchStep> currentReleases;
    std::vector<DispatchStep> currentExits;
    std::vector<DispatchStep> pastureSteps;
    std::vector<const PlanRow*> orderedRows;
    for (const auto& row : snapshot.rows)
        if (row.slot != "pasture") orderedRows.push_back(&row);
    for (const auto& row : snapshot.rows)
        if (row.slot == "pasture") orderedRows.push_back(&row);
    for (const auto* rowPointer : orderedRows) {
        const auto& row = *rowPointer;
        if ((row.slot != "pasture" && row.slot != "ranch-manager") || row.currentGuid.empty() ||
            row.bestGuid.empty() || row.currentGuid == row.bestGuid || SamePastureOutput(row) ||
            ranchReleased.contains(row.currentGuid))
            continue;
        const auto current = std::find_if(snapshot.pets.begin(), snapshot.pets.end(),
            [&](const Pet& pet) { return pet.guid == row.currentGuid; });
        if (current == snapshot.pets.end() || current->status != 6) continue;
        for (const auto& ranch : snapshot.ranches) {
            if (ranch.harvest == row.currentGuid) {
                DispatchStep release;
                release.petGuid = current->guid;
                release.expectedGuid = current->guid;
                release.petName = current->name;
                release.petStatus = current->status;
                release.slot = "ranch-manager";
                release.ranch = true;
                release.ranchBlock = ranch.block;
                release.ranchSlot = 0;
                release.releaseRanch = true;
                release.ranchReleaseOnly = true;
                release.sourceRanchBlock = ranch.block;
                release.sourceRanchSlot = 0;
                ranchReleases.push_back(std::move(release));
                ranchReleased.insert(row.currentGuid);
                break;
            }
            const auto source = std::find_if(ranch.slots.begin(), ranch.slots.end(),
                [&](const RanchSlot& slot) { return slot.pet == row.currentGuid; });
            if (source == ranch.slots.end()) continue;
            DispatchStep release;
            release.petGuid = current->guid;
            release.expectedGuid = current->guid;
            release.petName = current->name;
            release.petStatus = current->status;
            release.slot = "pasture";
            release.ranch = true;
            release.ranchBlock = ranch.block;
            release.ranchSlot = source->index;
            release.releaseRanch = true;
            release.ranchReleaseOnly = true;
            release.sourceRanchBlock = ranch.block;
            release.sourceRanchSlot = source->index;
            ranchReleases.push_back(std::move(release));
            ranchReleased.insert(row.currentGuid);
            break;
        }
    }

    // Reserve the globally matched home workers before consuming any Kibo for
    // grazing. The final request order alone is insufficient because target
    // GUIDs are removed from `available` while this list is being built.
    for (const auto* rowPointer : orderedRows) {
        const auto& row = *rowPointer;
        if (row.preserved || row.labor <= 0 || row.bestGuid.empty() || IsOptimal(row)) continue;
        const bool ranch = row.slot == "ranch-manager" || row.slot == "pasture";
        const bool gather = row.slot == "collect" && HasGatherPlacement(row.buildId);
        const bool crop = row.slot == "plant" || row.slot == "water" || row.slot == "harvest";
        const bool hubOnly = false;
        const bool collect = row.slot == "collect";
        if (!ranch && !gather && !crop && !collect && row.slot != "station" &&
            row.slot != "hatch") continue;
        if (ranch ? row.block <= 0 : row.buildGuidValue == 0) continue;
        const bool replace = !row.currentGuid.empty();
        if (!replace && !row.vacancyConfirmed) continue;
        const std::string& targetGuid = replace ? row.bestGuid : row.fillGuid;
        if (targetGuid.empty() || available.erase(targetGuid) == 0) continue;
        const auto pet = std::find_if(snapshot.pets.begin(), snapshot.pets.end(),
                                      [&](const Pet& item) { return item.guid == targetGuid; });
        if (pet == snapshot.pets.end()) continue;
        const bool releasedFirst = ranchReleased.contains(targetGuid);
        const bool releaseRanch = pet->status == 6 && !releasedFirst;
        if (pet->status != 0 && pet->status != 1 && pet->status != 2 &&
            pet->status != 5 && pet->status != 6 && pet->status != 7) continue;
        int sourceRanchBlock = 0;
        int sourceRanchSlot = 0;
        if (releaseRanch) {
            for (const auto& source : snapshot.ranches) {
                if (source.harvest == targetGuid) {
                    sourceRanchBlock = source.block;
                    sourceRanchSlot = 0;
                    break;
                }
                const auto found = std::find_if(source.slots.begin(), source.slots.end(),
                    [&](const RanchSlot& slot) { return slot.pet == targetGuid; });
                if (found == source.slots.end()) continue;
                sourceRanchBlock = source.block;
                sourceRanchSlot = found->index;
                break;
            }
            if (sourceRanchBlock <= 0) continue;
        }
        const bool releaseTarget = row.slot != "pasture" &&
                                   (pet->status == 1 || pet->status == 2 || pet->status == 5);
        if (releaseTarget && targetReleased.insert(targetGuid).second) {
            DispatchStep exit;
            exit.petGuid = targetGuid;
            exit.petName = pet->name;
            exit.petStatus = pet->status;
            exit.slot = row.slot;
            exit.buildGuid = row.buildGuid;
            exit.buildGuidValue = row.buildGuidValue;
            exit.exitHubOnly = true;
            currentExits.push_back(std::move(exit));
        }
        DispatchStep step;
        step.petGuid = targetGuid;
        step.expectedGuid = row.currentGuid;
        step.petName = row.bestName;
        step.homeLimit = snapshot.limit;
        step.buildGuid = row.buildGuid;
        step.buildGuidValue = row.buildGuidValue;
        step.labor = row.labor;
        step.petStatus = (releasedFirst || targetReleased.contains(targetGuid)) ? 0 : pet->status;
        step.slot = row.slot;
        step.buildName = row.buildName;
        step.ranch = ranch;
        step.gather = gather;
        step.crop = crop;
        step.hubOnly = hubOnly;
        step.releaseRanch = releaseRanch;
        step.sourceRanchBlock = sourceRanchBlock;
        step.sourceRanchSlot = sourceRanchSlot;
        step.ranchSlot = row.ranchSlot;
        step.preserveRanch = snapshot.preserveRanch;
        step.ranchBlock = row.block;
        step.replace = replace;
        step.cropLabor = row.slot == "plant" ? 1001 : row.slot == "water" ? 1002
                        : row.slot == "harvest" ? 1003 : 0;
        if (ranch && row.ranchSlot == 0) step.buildGuidValue = static_cast<unsigned>(row.block);
        if (replace && !ranch &&
            currentReleased.insert(row.currentGuid).second) {
            const auto old = std::find_if(snapshot.pets.begin(), snapshot.pets.end(),
                [&](const Pet& item) { return item.guid == row.currentGuid; });
            if (old != snapshot.pets.end() &&
                (old->status == 1 || old->status == 2 || old->status == 5)) {
                DispatchStep releaseCurrent;
                releaseCurrent.petGuid = old->guid;
                releaseCurrent.expectedGuid = old->guid;
                releaseCurrent.petName = old->name;
                releaseCurrent.homeLimit = snapshot.limit;
                releaseCurrent.buildGuid = row.buildGuid;
                releaseCurrent.buildGuidValue = row.buildGuidValue;
                releaseCurrent.petStatus = old->status;
                releaseCurrent.slot = row.slot;
                releaseCurrent.buildName = row.buildName;
                releaseCurrent.crop = crop;
                releaseCurrent.releaseCurrentOnly = true;
                currentReleases.push_back(std::move(releaseCurrent));
            } else if (old != snapshot.pets.end() && old->status == 7 &&
                       !plannedHomeWorkers.contains(old->guid)) {
                DispatchStep exit;
                exit.petGuid = old->guid;
                exit.petName = old->name;
                exit.petStatus = 7;
                exit.slot = row.slot;
                exit.buildGuid = row.buildGuid;
                exit.buildGuidValue = row.buildGuidValue;
                exit.exitHubOnly = true;
                currentExits.push_back(std::move(exit));
            }
        }
        if (ranch && row.ranchSlot > 0)
            pastureSteps.push_back(std::move(step));
        else
            workSteps.push_back(std::move(step));
    }
    // A swap can identify the same Kibo as both an old occupant and an
    // incoming worker. The source-slot withdrawal already verifies storage.
    std::erase_if(currentExits, [&](const DispatchStep& exit) {
        return std::any_of(currentReleases.begin(), currentReleases.end(),
                           [&](const DispatchStep& release) { return release.petGuid == exit.petGuid; });
    });
    const auto releaseUnplanned = [&](auto& releases) {
        for (auto& release : releases) {
            if (release.petGuid.empty() || plannedHomeWorkers.contains(release.petGuid)) continue;
            release.placementIndex = kIndependentWithdrawal;
            steps.push_back(std::move(release));
            release.petGuid.clear();
        }
    };
    // Earlier warehouse placements may consume capacity even when the hub
    // starts below its limit.
    releaseUnplanned(currentReleases);
    releaseUnplanned(currentExits);
    auto appendPlacement = [&](DispatchStep& place) {
        const auto firstRelease = steps.size();
        const auto appendReleases = [&](auto& releases) {
            for (auto& release : releases) {
                if (release.petGuid.empty() ||
                    (release.petGuid != place.petGuid && release.petGuid != place.expectedGuid))
                    continue;
                steps.push_back(std::move(release));
                release.petGuid.clear();
            }
        };
        appendReleases(ranchReleases);
        appendReleases(currentReleases);
        appendReleases(currentExits);
        for (auto index = firstRelease; index < steps.size(); ++index)
            steps[index].placementIndex = steps.size();
        steps.push_back(std::move(place));
    };
    for (auto& work : workSteps) appendPlacement(work);
    for (auto& pasture : pastureSteps) appendPlacement(pasture);
    return steps;
}

bool Dispatch(const CabbirdIl2CppApiV2& api, NativeState& state, const DispatchStep& step,
              std::string& output, std::string& error) {
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        auto pet = game::Guid(step.petGuid);
        game::Require(step.buildGuidValue != 0, "step");
        auto* manager = r.Invoke(r.Method(game::World, "get_petMgr", "Azur.Gameplay.PlayerModule.PetManager", {}, true));
        game::Require(manager != nullptr, "no-manager");
        std::uint32_t type = step.gather ? 2 : 1, build = step.buildGuidValue, source = 0;
        bool outHub = false;
        auto* callback = game::BeginRequest(r, state);
        game::Call(r, manager, "ReqPetStation", "System.Void",
            {"System.UInt64", "System.UInt32", "System.UInt32", "System.UInt32", "System.Boolean", game::Callback},
            {&pet, &type, &build, &source, &outHub, callback});
        game::Json result{{"ok", true}, {"petExact", true}, {"call", "PetManager.ReqPetStation"}};
        game::Reply(r, state, result);
        return result;
    });
}

bool Verify(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned build,
            const std::string& petGuid, bool& found, bool& vacant,
            std::string& output, std::string& error) {
    found = vacant = false;
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        const auto pet = game::Guid(petGuid);
        game::Require(build != 0, "step");
        const auto occupants = game::Occupants(r, game::Build(r, build));
        auto* data = game::Pet(r, pet);
        found = occupants.assigned.contains(petGuid);
        vacant = occupants.vacant;
        game::Json result{{"ok", true}, {"found", found}, {"vacant", vacant}, {"assigned", occupants.assigned},
            {"petStatus", std::to_string(r.Read<std::int32_t>(data, "workStatus", "@enum32"))},
            {"petBuild", std::to_string(r.Read<std::uint32_t>(data, "workBuild", "System.UInt32"))}};
        game::Reply(r, state, result);
        return result;
    });
}

bool HomeHub(const CabbirdIl2CppApiV2& api, NativeState& state, const DispatchStep& step,
             std::string& output, std::string& error) {
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        auto pet = game::Guid(step.petGuid);
        const auto status = r.Read<std::int32_t>(game::Pet(r, pet), "workStatus", "@enum32");
        if (status == 7) return game::Json{{"ok", true}, {"inHub", true}, {"sent", false}, {"status", status}};
        game::Require(status == 0 || status == 1 || status == 2 || status == 5, "pet-status");
        auto* store = game::Store(r);
        const auto members = game::Hub(r, store);
        game::Require(step.homeLimit > 0, "capacity-unavailable");
        game::Require(status != 0 || members.size() < static_cast<std::size_t>(step.homeLimit), "capacity-full");
        auto* callback = game::BeginRequest(r, state);
        game::Call(r, store, "ReqPetStationHomeHub", "System.Void", {"System.UInt64", game::Callback}, {&pet, callback});
        game::Json result{{"ok", true}, {"sent", true}, {"status", status}};
        game::Reply(r, state, result);
        return result;
    });
}

bool HomeExit(const CabbirdIl2CppApiV2& api, NativeState& state, const std::string& petGuid,
              std::string& output, std::string& error) {
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        auto pet = game::Guid(petGuid);
        auto* callback = game::BeginRequest(r, state);
        game::Call(r, game::Store(r), "ReqPetExitHomeHub", "System.Void", {"System.UInt64", game::Callback}, {&pet, callback});
        game::Json result{{"ok", true}};
        game::Reply(r, state, result);
        return result;
    });
}

bool PetStatus(const CabbirdIl2CppApiV2& api, NativeState& state, const std::string& petGuid,
               std::string& output, std::string& error) {
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        const auto pet = game::Guid(petGuid);
        auto* data = game::Pet(r, pet);
        const auto members = game::Hub(r, game::Store(r));
        const bool inHub = std::find(members.begin(), members.end(), game::Json(petGuid)) != members.end();
        game::Json result{{"ok", true},
            {"status", std::to_string(r.Read<std::int32_t>(data, "workStatus", "@enum32"))},
            {"build", std::to_string(r.Read<std::uint32_t>(data, "workBuild", "System.UInt32"))}, {"inHub", inHub}};
        game::Reply(r, state, result);
        return result;
    });
}

bool RanchPlace(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned block, int slot,
                const std::string& petGuid, std::string& output, std::string& error) {
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        auto pet = game::Guid(petGuid);
        game::Require(block && slot >= 0, "step");
        auto* store = game::Store(r);
        auto* callback = game::BeginRequest(r, state);
        if (slot == 0) {
            bool outHub = false;
            game::Call(r, store, "ReqSetGatherPet", "System.Void",
                {"System.UInt32", "System.UInt64", game::Callback, "System.Boolean"}, {&block, &pet, callback, &outHub});
        } else {
            auto index = static_cast<std::uint32_t>(slot);
            game::Call(r, store, "ReqSetProductPet", "System.Void",
                {"System.UInt32", "System.UInt32", "System.UInt64", game::Callback}, {&block, &index, &pet, callback});
        }
        game::Json result{{"ok", true}, {"block", block}, {"slot", slot}, {"pet", petGuid}};
        game::Reply(r, state, result);
        return result;
    });
}

bool RanchPlacementPreflight(const CabbirdIl2CppApiV2& api, NativeState& state,
                             const DispatchStep& step, bool& alreadyPlaced,
                             std::string& error) {
    std::string output;
    alreadyPlaced = false;
    const bool read = game::Run(api, state, output, error, [&](game::Runtime& r) {
        const auto pet = game::Guid(step.petGuid);
        game::Require(step.ranchBlock > 0 && step.ranchSlot >= 0, "step");
        auto* store = game::Store(r);
        auto* ranches = game::Call(r, store, "get_HomeRanchDataDic",
            "System.Collections.Generic.Dictionary<System.UInt32,Lens.Gameplay.UI.Home.HomeRanchData>");
        game::Require(ranches != nullptr, "ranch-read");

        std::string target;
        bool targetRanchFound = false;
        bool grazingElsewhere = false;
        for (auto* ranch : r.Items(ranches, 4096)) {
            const auto block = r.Read<std::uint32_t>(ranch, "blockId", "System.UInt32");
            if (block == static_cast<unsigned>(step.ranchBlock)) {
                targetRanchFound = true;
                target = "0";
            }
            const auto slots = game::RanchSlots(r, ranch);
            game::Require(slots.has_value(), "ranch-read");
            for (const auto& entry : *slots) {
                const auto index = entry["i"].get<int>();
                const auto occupant = entry["pet"].get<std::string>();
                if (block == static_cast<unsigned>(step.ranchBlock) && index == step.ranchSlot)
                    target = occupant;
                else if (occupant == step.petGuid)
                    grazingElsewhere = true;
            }
        }

        game::Require(targetRanchFound, "ranch-read");
        if (step.ranchSlot > 0 && target == step.petGuid) {
            alreadyPlaced = true;
            return game::Json{{"ok", true}, {"alreadyPlaced", true}};
        }
        game::Require(!grazingElsewhere, "already-grazing");
        if (step.ranchSlot > 0)
            game::Require(target == "0" || target == step.expectedGuid, "vacancy");
        return game::Json{{"ok", true}};
    });
    return read;
}

bool RanchVerify(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned block, int slot,
                 const std::string& petGuid, bool& found, bool& vacant, std::string& output,
                 std::string& error) {
    found = vacant = false;
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        game::Guid(petGuid);
        game::Require(block && slot >= 0, "step");
        auto* ranch = game::Ranch(r, block);
        const auto manager = std::to_string(r.Read<std::uint64_t>(ranch, "harvestPetGuid", "System.UInt64"));
        auto slots = game::RanchSlots(r, ranch);
        game::Require(slots.has_value(), "Ranch slots are unavailable");
        std::string occupant = slot == 0 ? manager : "0";
        if (slot > 0) for (const auto& item : *slots)
            if (item["i"] == slot) occupant = item["pet"].get<std::string>();
        found = occupant == petGuid;
        vacant = occupant == "0";
        game::Json result{{"ok", true}, {"vacant", vacant}, {"manager", manager}, {"slots", std::move(*slots)}};
        game::Reply(r, state, result);
        return result;
    });
}

bool CropPlace(const CabbirdIl2CppApiV2& api, NativeState& state, const DispatchStep& step,
               std::string& output, std::string& error) {
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        auto pet = game::Guid(step.petGuid);
        const auto* name = step.slot == "plant" ? "PLANT" : step.slot == "water" ? "WATER" : step.slot == "harvest" ? "HARVEST" : nullptr;
        game::Require(name && step.buildGuidValue, "crop-step");
        auto labor = static_cast<std::uint32_t>(r.Enum("Lens.Gameplay.Home.HomeLaborType", name));
        game::Require(step.cropLabor == static_cast<int>(labor), "crop-step");
        auto* automatic = r.Ref(game::Build(r, step.buildGuidValue), "auto", game::AutoData);
        game::Require(automatic != nullptr, "no-auto");
        bool outHub = false;
        std::uint64_t replacement{};
        auto* callback = game::BeginRequest(r, state);
        game::Call(r, automatic, "Req_ChoosePet", "System.Void",
            {"System.UInt64", "System.UInt32", game::Callback, "System.Boolean", "System.UInt64"},
            {&pet, &labor, callback, &outHub, &replacement});
        game::Json result{{"ok", true}, {"build", step.buildGuidValue}, {"labor", labor}, {"pet", step.petGuid}};
        game::Reply(r, state, result);
        return result;
    });
}

bool CropVerify(const CabbirdIl2CppApiV2& api, NativeState& state, unsigned build, std::string_view slot,
                const std::string& petGuid, bool& found, bool& vacant, std::string& output,
                std::string& error) {
    found = vacant = false;
    return game::Run(api, state, output, error, [&](game::Runtime& r) {
        game::Guid(petGuid);
        game::Require(build && (slot == "plant" || slot == "water" || slot == "harvest" || slot == "any"), "step");
        auto* automatic = r.Ref(game::Build(r, build), "auto", game::AutoData);
        game::Require(automatic != nullptr, "no-auto");
        std::array<std::string, 3> pets;
        constexpr std::array<std::string_view, 3> fields{"plantPetGuid", "waterPetGuid", "harvestPetGuid"};
        for (std::size_t i{}; i < pets.size(); ++i)
            pets[i] = std::to_string(r.Read<std::uint64_t>(automatic, fields[i], "System.UInt64"));
        const auto index = slot == "plant" ? 0 : slot == "water" ? 1 : 2;
        found = slot == "any" ? std::find(pets.begin(), pets.end(), petGuid) != pets.end() : pets[index] == petGuid;
        vacant = slot == "any" ? std::all_of(pets.begin(), pets.end(), [](const auto& value) { return value == "0"; }) : pets[index] == "0";
        game::Json result{{"ok", true}, {"found", found}, {"vacant", vacant}};
        if (slot != "any") { result["slot"] = slot; result["pet"] = pets[index]; }
        game::Reply(r, state, result);
        return result;
    });
}

}  // namespace home_kibo
