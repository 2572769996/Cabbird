#pragma once
#include "cabbird/plugin_support/automation.hpp"
#include <map>

namespace wild_kibo {
using namespace cabbird::plugins::automation;
struct KiboScan {
    struct Gene {
        std::string name;
        std::uint32_t id{}, level{};
    };
    struct Aptitude {
        std::uint32_t attribute{}, rank{};
        std::int32_t value{};
        bool hasValue{};
        std::string name;
    };
    std::vector<Gene> genes;
    std::vector<Aptitude> aptitudes;
};

class Reader {
  public:
    std::uint64_t Identify(const Runtime& r, Object* data) {
        const auto name = metadata_.Name(r, data);
        if (name != "Lens.Gameplay.Modules.BigWorld.PetData" &&
            name != "Lens.Gameplay.Modules.BigWorld.KiBoMonsterData" &&
            name != "Lens.Gameplay.Modules.BigWorld.MonsterData")
            return 0;
        return metadata_.Field<std::uint64_t>(r, data, "UUID", "System.UInt64");
    }
    void ReadScan(const Runtime& r, std::uint64_t uuid, KiboScan& result) {
        constexpr auto manager = "Lens.Gameplay.Modules.Azur.ScanManager";
        constexpr auto info = "Protocal.Cs.CatchPetInfo";
        Root scan(
            r, metadata_.Invoke(r, metadata_.Resolve(r, metadata_.Find(r, "Lens.Gameplay.Modules.Azur.AzurWorld"),
                                                     "get_ScanMgr", manager, {}, true)));
        if (!scan.get()) return;
        void* args[]{&uuid};
        Root pet(
            r, metadata_.Invoke(r, metadata_.Member(r, scan.get(), "OnGetScanMonsterNews", info, {"System.UInt64"}),
                                scan.get(), args));
        if (!pet.get() || metadata_.Value<std::uint64_t>(r, pet.get(), "get_uuid", "System.UInt64") != uuid) return;
        const auto list = [&](const char* method, const char* element) {
            const auto type = std::string("System.Collections.Generic.List<") + element + ">";
            return metadata_.List(
                r, metadata_.Invoke(r, metadata_.Member(r, pet.get(), method, type.c_str()), pet.get()), element);
        };
        for (const auto& gene : list("get_geneInfos", "Protocal.Cs.NewGeneInfo")) {
            if (!gene.get()) continue;
            const auto id = metadata_.Value<std::uint32_t>(r, gene.get(), "get_geneId", "System.UInt32");
            if (!id || id > static_cast<std::uint32_t>(INT32_MAX)) continue;
            auto found = geneNames_.find(id);
            if (found == geneNames_.end()) {
                auto key = static_cast<std::int32_t>(id);
                void* nameArgs[]{&key};
                Root name(r, metadata_.Invoke(
                                 r,
                                 metadata_.Resolve(
                                     r, metadata_.Find(r, "Lens.Gameplay.UI.WorldMapLvDifficultyContentUtil"),
                                     "GetGeneDisplayName", "System.String", {"System.Int32"}, true),
                                 nullptr, nameArgs));
                const auto label = r.ReadString(name.get()).value_or(std::string{});
                if (!label.empty()) found = geneNames_.emplace(id, label).first;
            }
            result.genes.push_back({found == geneNames_.end() ? std::string{} : found->second, id,
                                    metadata_.Value<std::uint32_t>(r, gene.get(), "get_geneLv", "System.UInt32")});
        }
        for (const auto& attribute : list("get_comprehensions", "Protocal.Cs.Comprehension")) {
            if (!attribute.get()) continue;
            auto* item = attribute.get();
            const auto id = metadata_.Value<std::uint32_t>(r, item, "get_attrId", "System.UInt32");
            const auto rank = metadata_.Value<std::uint32_t>(r, item, "get_level", "System.UInt32");
            const bool hasValue = metadata_.Value<bool>(r, item, "ShouldSerializeValue", "System.Boolean");
            if (id && (rank || hasValue))
                result.aptitudes.push_back(
                    {id, rank, hasValue ? metadata_.Value<std::int32_t>(r, item, "get_value", "System.Int32") : 0,
                     hasValue, AptitudeName(r, id)});
        }
    }

  private:
    const std::string& AptitudeName(const Runtime& r, std::uint32_t id) {
        if (const auto found = aptitudeNames_.find(id); found != aptitudeNames_.end()) return found->second;
        std::string name;
        try {
            constexpr auto rowType = "Azur.Gameplay.Table.TDBattleInfo";
            auto key = static_cast<std::int32_t>(id);
            if (id <= static_cast<std::uint32_t>(INT32_MAX)) {
                auto* table = metadata_.Find(r, "Azur.Gameplay.Table.TDBattleInfoTable");
                void* args[]{&key};
                Root row(
                    r, metadata_.Invoke(r, metadata_.Resolve(r, table, "GetData", rowType, {"System.Int32"}, true),
                                        nullptr, args));
                if (row.get() &&
                    metadata_.Value<std::int32_t>(r, row.get(), "get_attrVal", "System.Int32") == key) {
                    Root localized(
                        r, metadata_.Invoke(r,
                                            metadata_.Member(r, row.get(), "get_name",
                                                             "Lens.Gameplay.Modules.BigWorld.Config.LangString"),
                                            row.get()));
                    if (localized.get()) {
                        Root value(r, metadata_.Invoke(
                                          r, metadata_.Member(r, localized.get(), "get_value", "System.String"),
                                          localized.get()));
                        name = r.ReadString(value.get()).value_or(std::string{});
                        if (name == "-") name.clear();
                    }
                }
            }
        } catch (const std::exception&) {
            // Older profiles can still show the scanned rank and value by ID.
        }
        return aptitudeNames_.emplace(id, std::move(name)).first->second;
    }
    Metadata metadata_;
    std::map<std::uint32_t, std::string> geneNames_;
    std::map<std::uint32_t, std::string> aptitudeNames_;
};
} // namespace wild_kibo
